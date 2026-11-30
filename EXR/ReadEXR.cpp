/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2021 The Natron Developers
 * (C) 2013-2018 INRIA
 *
 * openfx-io is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * openfx-io is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with openfx-io.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

/*
 * OFX exr Reader plugin.
 * Reads a an input image using the OpenEXR library.
 */

#include <algorithm>
#include <cctype> // std::isdigit, std::isalnum
#include <mutex>
#include <new>
#include <set>
#ifdef DEBUG
#include <iostream>
#endif

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#include <fstream>
#include <string>
#include <windows.h>
#ifndef __MINGW32__
#include <ImfStdIO.h>
#endif
#endif

#include "ofxsMacros.h"

GCC_DIAG_OFF(deprecated)
#include <ImathBox.h>
#include <ImfChannelList.h>
#include <ImfCompression.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfInputFile.h>
#include <ImfPixelType.h>
#include <ImfStandardAttributes.h> // Imf::hasMultiView(), Imf::multiView()
GCC_DIAG_ON(deprecated)

#include "ofxsMultiPlane.h"

#include "GenericOCIO.h"
#include "GenericReader.h"
#include "ExrThreads.h"

using namespace OFX;
using namespace OFX::IO;
#ifdef OFX_IO_USING_OCIO
namespace OCIO = OCIO_NAMESPACE;
#endif

using std::make_pair;
using std::map;
using std::pair;
using std::string;
using std::vector;
using std::wstring;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "ReadEXR"
#define kPluginGrouping "Image/Readers"
#define kPluginDescription "Read images using OpenEXR."
#define kPluginIdentifier "fr.inria.openfx.ReadEXR"
// 1.1: multi-planar (the layers of the file), and view-aware (the views of a multi-view file); 1.0 projects still load
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 1 // Increment this when you have fixed a bug, made it faster, or added a compatible feature.
#define kPluginEvaluation 10

#ifndef OPENEXR_IMF_NAMESPACE
#define OPENEXR_IMF_NAMESPACE Imf
#endif
namespace Imf_ = OPENEXR_IMF_NAMESPACE;

#define kSupportsRGBA true
#define kSupportsRGB false
#define kSupportsXY false
#define kSupportsAlpha false
#define kSupportsTiles false

class ReadEXRPlugin
    : public GenericReaderPlugin {
    // counts this instance among the users of OpenEXR's global thread pool: the first one starts it, the last one
    // stops it on MS Windows (ExrThreads.h). (A member of this class: the base class doesn't use the pool.)
    ExrThreadsUser _exrThreads;

public:
    ReadEXRPlugin(OfxImageEffectHandle handle, const vector<string>& extensions);

    virtual ~ReadEXRPlugin();

    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;

    // the planes of the layers of the file (multi-planar hosts only)
    virtual OfxStatus getClipComponents(const ClipComponentsArguments& args, ClipComponentsSetter& clipComponents) OVERRIDE FINAL;

    // reads the layers of the first frame's file, for getClipComponents()
    virtual void restoreStateFromParams() OVERRIDE FINAL;

private:
    virtual bool isVideoStream(const string& /*filename*/) OVERRIDE FINAL { return false; }

    // the purge caches action: forget the headers of the files read
    virtual void clearAnyCache() OVERRIDE FINAL;

    // the color plane of the view
    virtual void decode(const string& filename, OfxTime time, int view, const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds, PixelComponentEnum pixelComponents, int pixelComponentCount, int rowBytes) OVERRIDE FINAL;

    // a plane of the view: the color plane, or a layer of the file
    virtual void decodePlane(const string& filename, OfxTime time, int view, const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds,
                             PixelComponentEnum pixelComponents, PixelComponentEnum remappedComponents, int pixelComponentCount, const string& rawComponents, int rowBytes) OVERRIDE FINAL;

    // decode() and decodePlane(): the color plane if plane is NULL, else the layer plane->getPlaneID()
    void decodeView(const string& filename, int view, const MultiPlane::ImagePlaneDesc* plane, const OfxRectI& renderWindow, float* pixelData, const OfxRectI& bounds, int pixelComponentCount, int rowBytes);

    virtual bool getFrameBounds(const string& /*filename*/, OfxTime time, int view, OfxRectI* bounds, OfxRectI* format, double* par, string* error, int* tile_width, int* tile_height) OVERRIDE FINAL;

    // the render window is in the host's RoD but out of the cached frame bounds: read the header again (the file may
    // have changed)
    virtual bool refreshFrameBounds(const string& filename, OfxTime time, int view) OVERRIDE FINAL;

    /**
     * @brief Called when the input image/video file changed.
     *
     * returns true if file exists and parameters successfully guessed, false in case of error.
     *
     * This function is only called once: when the filename is first set.
     *
     * Besides returning colorspace, premult, components, and componentcount, if it returns true
     * this function may also set extra format-specific parameters using Param::setValue.
     * The parameters must not be animated, since their value must remain the same for a whole sequence.
     *
     * You shouldn't do any strong processing as this is called on the main thread and
     * the getRegionOfDefinition() and  decode() should open the file in a separate thread.
     *
     * The colorspace may be set if available, else a default colorspace is used.
     *
     * You must also return the premultiplication state and pixel components of the image.
     * When reading an image sequence, this is called only for the first image when the user actually selects the new sequence.
     **/
    virtual bool guessParamsFromFilename(const string& newFile, string* colorspace, PreMultiplicationEnum* filePremult, PixelComponentEnum* components, int* componentCount) OVERRIDE FINAL;

    // _layersMutex guards _layers, the layers of the file of the first frame (of all its views), whose planes
    // getClipComponents() returns. restoreStateFromParams() writes it, on the main thread (createInstance,
    // instanceChanged), and getClipComponents(), which may run on a render thread, copies it; both hold the lock.
    // Nothing else is done while it is held: no file is read, no host function is called, and no other mutex is
    // taken. Renders don't use it: decode() and
    // decodePlane() get the layers from the header of the file that they read.
    std::mutex _layersMutex;
    LayersUnionVect _layers;
};

namespace Exr {
////@enum A small enum to map exr components to Openfx. We can't support more as the openfx standard is limited to R,G,B and A.
enum Channel {
    Channel_red = 0,
    Channel_green,
    Channel_blue,
    Channel_alpha,
    Channel_none
};

static Channel
fromExrChannel(const string& from)
{
    if ((from == "R") || (from == "r") || (from == "Red") || (from == "RED") || (from == "red") || (from == "y") || (from == "Y")) {
        return Channel_red;
    }
    if ((from == "G") || (from == "g") || (from == "Green") || (from == "GREEN") || (from == "green") || (from == "ry") || (from == "RY")) {
        return Channel_green;
    }
    if ((from == "B") || (from == "b") || (from == "Blue") || (from == "BLUE") || (from == "blue") || (from == "by") || (from == "BY")) {
        return Channel_blue;
    }
    if ((from == "A") || (from == "a") || (from == "Alpha") || (from == "ALPHA") || (from == "alpha")) {
        return Channel_alpha;
    }
    throw std::invalid_argument("OpenFX doesn't support the channel " + from);

    return Channel_alpha;
}

// The layer and the channel of a channel name: the components of the name, separated by '.', without the view
// (as in getImageLayers(): the second-to-last component if it is one of the views of the file, layer.view.channel,
// else the first one if it is, view.layer.channel), with their leading digits
// removed and their other non-alphanumeric characters replaced by '_'; the layer is all of them but the last one,
// joined by '_', and the channel is the last one, mapped to R, G, B or A.
class ChannelExtractor {
public:
    ChannelExtractor(const string& name,
                     const vector<string>& views)
        : _mappedChannel(Channel_none)
        , _valid(false)
        , _exact(false)
    {
        _valid = extractExrChannelName(name, views);
    }

    Channel _mappedChannel;
    bool _valid;
    bool _exact; // the name without the view is the bare channel name: "R" or "right.R", not "1R" or "R.1"
    string _chan;
    string _layer;

    bool isValid() const { return _valid; }

private:
    static vector<string> split(const string& str,
                                char splitChar)
    {
        vector<string> out;
        size_t i = str.find(splitChar);
        size_t offset = 0;
        while (i != str.npos) {
            out.push_back(str.substr(offset, i - offset));
            offset = i + 1;
            i = str.find(splitChar, offset);
        }
        out.push_back(str.substr(offset));

        return out;
    }

    static string removePrependingDigits(const string& str)
    {
        string ret;
        unsigned int i = 0;

        while (i < str.size() && std::isdigit((unsigned char)str[i])) { // (<cctype> on a negative char is UB)
            ++i;
        }
        for (; i < str.size(); ++i) {
            ret.push_back(str[i]);
        }

        return ret;
    }

    static string removeNonAlphaCharacters(const string& str)
    {
        string ret;

        for (unsigned int i = 0; i < str.size(); i++) {
            if (!std::isalnum((unsigned char)str[i])) {
                ret.push_back('_');
            } else {
                ret.push_back(str[i]);
            }
        }

        return ret;
    }

    static bool isView(const string& name,
                       const vector<string>& views)
    {
        for (size_t i = 0; i < views.size(); ++i) {
            if (iequals(views[i], name)) {
                return true;
            }
        }

        return false;
    }

    bool extractExrChannelName(const string& channelname,
                               const vector<string>& views)
    {
        _chan.clear();
        _layer.clear();

        vector<string> splits = split(channelname, '.');
        // the view, if any (as in getImageLayers()): layer.view.channel (or view.channel), else view.layer.channel
        if (splits.size() >= 2) {
            if (isView(splits[splits.size() - 2], views)) {
                splits.erase(splits.end() - 2);
            } else if (isView(splits[0], views)) {
                splits.erase(splits.begin());
            }
        }
        vector<string> newSplits;
        // remove prepending digits
        for (size_t i = 0; i < splits.size(); ++i) {
            string s = removePrependingDigits(splits[i]);
            if (!s.empty()) {
                newSplits.push_back(removeNonAlphaCharacters(s));
            }
        }

        // A name made only of digits and dots ("1", "2.3", "..") leaves nothing: it is not R, G, B or A.
        if (newSplits.empty()) {
            return false;
        }
        if (newSplits.size() > 1) {
            for (size_t i = 0; i < (newSplits.size() - 1); ++i) {
                if (!_layer.empty()) {
                    _layer += '_';
                }
                _layer += newSplits[i];
            }
        }
        _chan = newSplits.back();
        _exact = (splits.size() == 1) && (splits[0] == _chan);

        try {
            _mappedChannel = fromExrChannel(_chan);
        } catch (const std::exception& e) {
#ifdef DEBUG
            std::cout << "Error while reading EXR file"
                      << ": " << e.what() << std::endl;
#endif

            return false;
        }

        return true;
    }
};

typedef map<Channel, string> ChannelsMap;

// The channels of the file that map to R, G, B and A, matched on their bare names, all from one group, so that an
// image is never made of several layers (#358):
// - the channels without a layer, if any matches: the ones named exactly R, G, B or A (or Red, Y...) first, then
//   "1R" or "R.1";
// - else the layer with the most of them, the first one in the channel list on a tie ("diffuse.R"...).
// A channel that the group doesn't have stays absent, and the first match of each wins, in the order of the channel
// list. The map holds the file's full channel name: decode() inserts a FrameBuffer slice under it, and OpenEXR fills
// a slice whose name is not in the file with its fillValue (ImfFrameBuffer.h, Slice::fillValue), so the bare name
// ("R" for "diffuse.R") would read zeros.
// Layers are keyed on the sanitized layer name, so "1diffuse.R" and "diffuse.G", or "a.b.R" and "a_b.G", are one
// layer; and within a layer, an exact name doesn't win over a "1R"-style one. Both are contrived.
// In a multi-view file, only the channels of the view (inView, if not NULL) are considered, and the view is not
// part of the layer name ("right.R" is the channel R without a layer of the view "right").
static void
mapChannels(const Imf_::Header& header,
            const vector<string>& views,
            const std::set<string>* inView,
            ChannelsMap* channels)
{
    channels->clear();
    const Imf_::ChannelList& imfchannels = header.channels();
    ChannelsMap qualified; // the channels without a layer whose name is not the bare name ("1R", "R.1")
    vector<pair<string, ChannelsMap> > layers; // in the order of their first channel

    for (Imf_::ChannelList::ConstIterator chan = imfchannels.begin(); chan != imfchannels.end(); ++chan) {
        const string chanName(chan.name());

        /// empty channel, or not in the view: discard it
        if (chanName.empty() || (inView && !inView->count(chanName))) {
            continue;
        }

        /// convert the channel to ours
        ChannelExtractor exrExctractor(chanName, views);

        if (!exrExctractor.isValid()) {
#ifdef DEBUG
            std::cout << "Cannot decode channel " << chanName << std::endl;
#endif
            continue;
        }
        const pair<Channel, string> mapped(exrExctractor._mappedChannel, chanName);
        if (!exrExctractor._layer.empty()) {
            vector<pair<string, ChannelsMap> >::iterator layer = layers.begin();
            while (layer != layers.end() && layer->first != exrExctractor._layer) {
                ++layer;
            }
            if (layer == layers.end()) {
                layer = layers.insert(layers.end(), make_pair(exrExctractor._layer, ChannelsMap()));
            }
            layer->second.insert(mapped);
        } else if (exrExctractor._exact) {
            channels->insert(mapped);
        } else {
            qualified.insert(mapped);
        }
    }
    channels->insert(qualified.begin(), qualified.end()); // (does not replace the channels already there)
    if (channels->empty()) {
        const ChannelsMap* best = nullptr;
        for (size_t i = 0; i < layers.size(); ++i) {
            if (!best || (layers[i].second.size() > best->size())) {
                best = &layers[i].second;
            }
        }
        if (best) {
            *channels = *best;
        }
    }
}

// The channels of the header in the order in which OpenImageIO presents them, so that the layers and their
// channels are those of ReadOIIO: sorted by layer (the name up to its last '.'), and in each layer R, G, B, A, Z...
// first, or R, G, B, X, Y, Z... if the layer has X and Y or Z, then by name (OpenImageIO v3.1.17, OpenEXR core
// library reader: src/openexr.imageio/exrinput_c.cpp:849-930 CChanNameHolder, :941-997 query_channels(); the other
// reader, exrinput.cpp:750-921, sorts them the same way).
static vector<string>
oiioChannelOrder(const Imf_::ChannelList& imfchannels)
{
    struct Chan {
        string name, layer, suffix;
        int special;
    };
    vector<Chan> chans;
    for (Imf_::ChannelList::ConstIterator it = imfchannels.begin(); it != imfchannels.end(); ++it) {
        Chan c;
        c.name = it.name();
        const size_t dot = c.name.find_last_of('.');
        c.layer = (dot == string::npos) ? string() : c.name.substr(0, dot + 1);
        c.suffix = (dot == string::npos) ? c.name : c.name.substr(dot + 1);
        c.special = 10000;
        chans.push_back(c);
    }
    static const char* const special[] = { "R", "Red", "G", "Green", "B", "Blue", "Y", "real", "imag", "A", "Alpha", "AR", "RA", "AG",
                                           "GA", "AB", "BA", "Z", "Depth", "Zback", nullptr };
    static const char* const specialXYZ[] = { "R", "Red", "G", "Green", "B", "Blue", "X", "Y", "Z", "real", "imag", "A", "Alpha", "AR",
                                              "RA", "AG", "GA", "AB", "BA", "Depth", "Zback", nullptr };
    // by layer first: the channels of a layer are not contiguous in the ChannelList, which is sorted by name (P.X,
    // P.Xa.R, P.Y), and the sort order of a layer depends on all of its channels (OpenImageIO's compare_layer)
    std::stable_sort(chans.begin(), chans.end(), [](const Chan& a, const Chan& b) { return a.layer < b.layer; });
    for (size_t b = 0; b < chans.size();) {
        size_t e = b + 1;
        while (e < chans.size() && chans[e].layer == chans[b].layer) {
            ++e;
        }
        bool hasX = false, hasYZ = false;
        for (size_t i = b; i < e; ++i) {
            hasX = hasX || iequals(chans[i].suffix, "X");
            hasYZ = hasYZ || iequals(chans[i].suffix, "Y") || iequals(chans[i].suffix, "Z");
        }
        const char* const* order = (hasX && hasYZ) ? specialXYZ : special;
        for (size_t i = b; i < e; ++i) {
            for (int k = 0; order[k]; ++k) {
                if (iequals(chans[i].suffix, order[k])) {
                    chans[i].special = k;
                    break;
                }
            }
        }
        b = e;
    }
    std::sort(chans.begin(), chans.end(), [](const Chan& a, const Chan& b) {
        if (a.layer != b.layer) {
            return a.layer < b.layer;
        }
        if (a.special != b.special) {
            return a.special < b.special;
        }
        return a.suffix < b.suffix;
    });
    vector<string> names;
    for (size_t i = 0; i < chans.size(); ++i) {
        names.push_back(chans[i].name);
    }

    return names;
}

// The channels, views and name of the file, as ReadOIIO gets them (a multi-part file: its first part, the one
// that Imf::InputFile reads).
static ImagePartChannels
partChannels(const Imf_::Header& header)
{
    ImagePartChannels part;
    part.channelNames = oiioChannelOrder(header.channels());
    if (Imf_::hasMultiView(header)) {
        part.multiView = Imf_::multiView(header); // (ImfStandardAttributes.h:728)
    }
    if (header.hasName()) {
        part.name = header.name();
    }

    return part;
}

// The layers of the file, by view, and of all its views, as ReadOIIO gets them (see getImageLayers()). A
// luminance/chroma file (Y, RY, BY) has the layers Color (Y), RY and BY, as with OpenImageIO's OpenEXR core library
// reader (exrinput_c.cpp), its default with OpenEXR >= 3.1.10 (src/libOpenImageIO/CMakeLists.txt:100-109); its
// other reader converts it to RGB, a color layer only (exrinput.cpp:851-871, :926-951).
static void
getLayers(const ImagePartChannels& part,
          ViewsLayersMap* layersMap,
          LayersUnionVect* layersUnion)
{
    getImageLayers(vector<ImagePartChannels>(1, part), layersMap, layersUnion);
}

// The channels of the file in the layers of a view (all of them, in a file without views)
static std::set<string>
channelsOfView(const ImagePartChannels& part,
               const LayersMap& layers)
{
    std::set<string> names;
    for (LayersMap::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        for (size_t i = 0; i < it->second.channelIndexes.size(); ++i) {
            const int c = it->second.channelIndexes[i];
            if ((c >= 0) && (c < (int)part.channelNames.size())) {
                names.insert(part.channelNames[c]);
            }
        }
    }

    return names;
}

// The channels of the color plane of a view of the file (see mapChannels()). In a file without views, the view
// doesn't matter, and these are all the channels of the file.
static void
mapViewChannels(const Imf_::Header& header,
                const ImagePartChannels& part,
                const ViewsLayersMap& layersMap,
                ViewsLayersMap::const_iterator view,
                ChannelsMap* channels)
{
    if (part.multiView.empty()) {
        mapChannels(header, part.multiView, nullptr, channels);

        return;
    }
    vector<string> views;
    for (ViewsLayersMap::const_iterator it = layersMap.begin(); it != layersMap.end(); ++it) {
        views.push_back(it->first);
    }
    const std::set<string> inView = channelsOfView(part, view->second);
    mapChannels(header, views, &inView, channels);
}

// The data window of the file, in OFX pixel coordinates (x2 and y2 exclusive, y up), without the black border of
// getWindows(). OpenEXR windows are inclusive, with y down: EXR pixel (x, y) is OFX pixel (x - dispwin.min.x,
// dispwin.max.y - y): the display window is moved to (0,0), and y is flipped.
static OfxRectI
dataWindowPixels(const Imf_::Header& header)
{
    const Imath::Box2i& datawin = header.dataWindow();
    const Imath::Box2i& dispwin = header.displayWindow();
    // Shift both to get dispwindow over to 0,0.
    const int dataOffset = -dispwin.min.x;
    OfxRectI dataWindow;
    dataWindow.x1 = datawin.min.x + dataOffset;
    dataWindow.x2 = datawin.max.x + dataOffset + 1;
    dataWindow.y1 = dispwin.max.y - datawin.max.y;
    dataWindow.y2 = dispwin.max.y - datawin.min.y + 1;

    return dataWindow;
}

// The display window (the format) and the data window (the RoD) of the file, in OFX pixel coordinates (x2 and y2
// exclusive, y up): the display window is moved to (0,0), and y is flipped. When the windows differ, the RoD is the
// data window grown by 1 pixel, which is black (as in ReadOIIO, with Edge Pixels: Auto).
static void
getWindows(const Imf_::Header& header,
           OfxRectI* displayWindow,
           OfxRectI* dataWindow)
{
    const Imath::Box2i& datawin = header.dataWindow();
    const Imath::Box2i& dispwin = header.displayWindow();

    displayWindow->x1 = 0;
    displayWindow->y1 = 0;
    displayWindow->x2 = dispwin.max.x - dispwin.min.x + 1;
    displayWindow->y2 = dispwin.max.y - dispwin.min.y + 1;

    *dataWindow = dataWindowPixels(header);
    if ((datawin.min.x != dispwin.min.x) || (datawin.max.x != dispwin.max.x) || (datawin.min.y != dispwin.min.y) || (datawin.max.y != dispwin.max.y)) {
        --dataWindow->x1;
        --dataWindow->y1;
        ++dataWindow->x2;
        ++dataWindow->y2;
    }
}

#if (defined(_WIN32) || defined(__WIN32__) || defined(WIN32)) && !defined(__MINGW32__)
static wstring
s2ws(const string& s)
{
    int len;
    int slength = (int)s.length() + 1;

    len = MultiByteToWideChar(CP_ACP, 0, s.c_str(), slength, 0, 0);
    wchar_t* buf = new wchar_t[len];
    MultiByteToWideChar(CP_ACP, 0, s.c_str(), slength, buf, len);
    wstring r(buf);
    delete[] buf;

    return r;
}
#endif

// An Imf::InputFile, open for a single use: reading the header, or one render. An Imf::InputFile can not be shared
// by concurrent renders (the plug-in is kOfxImageEffectRenderFullySafe): setFrameBuffer() and readPixels() are two
// calls, and OpenEXR does not support concurrent calls on one InputFile. Opening the file only reads its header and
// its offset table, which is cheap compared to decoding the pixels.
class InputFile {
public:
    explicit InputFile(const string& filename);

    ~InputFile();

    Imf_::InputFile& get() { return *_file; }

private:
    InputFile(const InputFile&); // noncopyable
    InputFile& operator=(const InputFile&);

#if (defined(_WIN32) || defined(__WIN32__) || defined(WIN32)) && !defined(__MINGW32__)
    std::ifstream* _inputStr;
    Imf_::StdIFStream* _inputStdStream;
#endif
    Imf_::InputFile* _file;
};

InputFile::InputFile(const string& filename)
    :
#if (defined(_WIN32) || defined(__WIN32__) || defined(WIN32)) && !defined(__MINGW32__)
    _inputStr(NULL)
    , _inputStdStream(NULL)
    ,
#endif
    _file(NULL)
{
#if (defined(_WIN32) || defined(__WIN32__) || defined(WIN32)) && !defined(__MINGW32__)
    try {
        _inputStr = new std::ifstream(s2ws(filename), std::ios_base::binary);
        _inputStdStream = new Imf_::StdIFStream(*_inputStr, filename.c_str());
        _file = new Imf_::InputFile(*_inputStdStream);
    } catch (...) {
        delete _inputStdStream;
        delete _inputStr;
        throw;
    }
#else
    _file = new Imf_::InputFile(filename.c_str());
#endif
}

InputFile::~InputFile()
{
    delete _file;
#if (defined(_WIN32) || defined(__WIN32__) || defined(WIN32)) && !defined(__MINGW32__)
    delete _inputStdStream;
    delete _inputStr;
#endif
}

// What getFrameBounds(), guessParamsFromFilename() and restoreStateFromParams() need to know about a file, read from
// its header. The file is not kept open: decode() opens it again (see InputFile).
struct File {
    File()
        : channel_map()
        , part()
        , displayWindow()
        , dataWindow()
        , pixelAspectRatio(1.)
    {
    }

    explicit File(const Imf_::Header& header);

    bool operator==(const File& other) const
    {
        return channel_map == other.channel_map && part.channelNames == other.part.channelNames && part.multiView == other.part.multiView
            && part.name == other.part.name && sameRect(displayWindow, other.displayWindow) && sameRect(dataWindow, other.dataWindow)
            && pixelAspectRatio == other.pixelAspectRatio;
    }

    bool operator!=(const File& other) const { return !(*this == other); }

    ChannelsMap channel_map; // the color plane of the default view
    ImagePartChannels part; // the channels, views and name (see partChannels())
    OfxRectI displayWindow;
    OfxRectI dataWindow;
    float pixelAspectRatio;

private:
    static bool sameRect(const OfxRectI& a, const OfxRectI& b) { return a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2; }
};

File::File(const Imf_::Header& header)
    : channel_map()
    , part(partChannels(header))
    , displayWindow()
    , dataWindow()
    , pixelAspectRatio(1.)
{
    ViewsLayersMap layersMap;
    getLayers(part, &layersMap, nullptr);
    mapViewChannels(header, part, layersMap, layersMap.begin(), &channel_map);
    getWindows(header, &displayWindow, &dataWindow);
    pixelAspectRatio = header.pixelAspectRatio();
}

// The header information of the files read, by file name (one small entry per file name, until the purge caches
// action).
// It is not invalidated when a file changes on disk: decode() reads the header again, and updates the entry, so
// that the next getRegionOfDefinition gets the new RoD. The last update wins: without the modification times,
// there is no telling which header is the newest, e.g. if a render that opened the file before it was replaced
// (renamed over) finishes after one that opened the new file. The next render that opens the file fixes it.
class FileManager {
    typedef map<string, File> FilesMap;

    FilesMap _files;
    std::mutex _lock; // locks _files (concurrent renders, getRegionOfDefinition...)

public:
    // singleton
    static FileManager s_readerManager;

    FileManager()
        : _files()
        , _lock()
    {
    }

    // The information about a file: reads its header if it is not cached yet (throws if it can not be read)
    File get(const string& filename);

    // Inserts or replaces the information about a file, from a header that was just read. Returns true if the
    // cache changed.
    bool update(const string& filename, const File& file);

    // Empties the cache
    void clear();
};

FileManager FileManager::s_readerManager;

File
FileManager::get(const string& filename)
{
    {
        std::lock_guard<std::mutex> g(_lock);
        FilesMap::const_iterator it = _files.find(filename);
        if (it != _files.end()) {
            return it->second;
        }
    }
    // Read the header without holding the lock (this may be slow, e.g. on a network file system). If another
    // thread did the same in the meantime, keep its entry.
    File file;
    {
        InputFile in(filename); // (may throw)
        file = File(in.get().header());
    }
    std::lock_guard<std::mutex> g(_lock);

    return _files.insert(make_pair(filename, file)).first->second;
}

bool
FileManager::update(const string& filename,
                    const File& file)
{
    std::lock_guard<std::mutex> g(_lock);
    FilesMap::iterator it = _files.find(filename);
    if (it == _files.end()) {
        _files.insert(make_pair(filename, file));

        return true;
    } else if (it->second != file) {
        it->second = file;

        return true;
    }

    return false;
}

void
FileManager::clear()
{
    std::lock_guard<std::mutex> g(_lock);
    _files.clear();
}

// The messages of the errors of OpenEXR (std::exception) and of std::bad_alloc, for a file
static string
outOfMemoryMessage(const string& filename)
{
    return filename + ": out of memory";
}

static string
openEXRErrorMessage(const string& filename,
                    const string& what)
{
    return filename + ": OpenEXR error: " + what;
}
} // namespace Exr

ReadEXRPlugin::ReadEXRPlugin(OfxImageEffectHandle handle,
                             const vector<string>& extensions)
    : GenericReaderPlugin(handle, extensions, kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha, kSupportsTiles,
#ifdef OFX_EXTENSIONS_NUKE
                          getImageEffectHostDescription() && getImageEffectHostDescription()->isMultiPlanar
#else
                          false
#endif
                          )
    , _layersMutex()
    , _layers()
{
}

ReadEXRPlugin::~ReadEXRPlugin()
{
}

void
ReadEXRPlugin::clearAnyCache()
{
    Exr::FileManager::s_readerManager.clear();
}

void
ReadEXRPlugin::changedParam(const InstanceChangedArgs& args,
                            const string& paramName)
{
    GenericReaderPlugin::changedParam(args, paramName);
}

void
ReadEXRPlugin::restoreStateFromParams()
{
    GenericReaderPlugin::restoreStateFromParams();

    if (!isMultiPlanar()) {
        return;
    }
    // the layers of the file of the first frame (as ReadOIIO), read before taking the lock
    LayersUnionVect layers;
    string filename;
    _fileParam->getValueAtTime(_firstFrame->getValue(), filename); // the time in _fileParam is the *file* time
    if (!filename.empty()) {
        try {
            const Exr::File file = Exr::FileManager::s_readerManager.get(filename);
            ViewsLayersMap layersMap;
            Exr::getLayers(file.part, &layersMap, &layers);
        } catch (const std::exception&) {
            // no layers (getFrameBounds() and decode() report the error)
            layers.clear();
        }
    }
    std::lock_guard<std::mutex> lock(_layersMutex);
    _layers.swap(layers);
}

OfxStatus
ReadEXRPlugin::getClipComponents(const ClipComponentsArguments& args,
                                 ClipComponentsSetter& clipComponents)
{
    // (a copy: setClipPlanes() calls the host, without the lock)
    LayersUnionVect layers;
    {
        std::lock_guard<std::mutex> lock(_layersMutex);
        layers = _layers;
    }
    setClipPlanes(args, clipComponents, layers);

    return kOfxStatOK;
}

void
ReadEXRPlugin::decode(const string& filename,
                      OfxTime /*time*/,
                      int view,
                      const OfxRectI& renderWindow,
                      const OfxPointD& renderScale,
                      float* pixelData,
                      const OfxRectI& bounds,
                      PixelComponentEnum pixelComponents,
                      int pixelComponentCount,
                      int rowBytes)
{
    // renderWindow and bounds are in the pixels of the file, at full resolution: GenericReader scales the image
    // afterwards if the render scale is not 1 (or reads a proxy file), and renderScale is always (1,1)
    unused(renderScale);
    /// we only support RGBA output clip (a failure posts a message and returns kOfxStatFailed: the OFX spec lists no
    /// other code for it in render, #494)
    if ((pixelComponents != ePixelComponentRGBA) || (pixelComponentCount != 4)) {
        persistentErrorAndThrow(*this, "ReadEXR: can only read RGBA images");
    }
    decodeView(filename, view, nullptr, renderWindow, pixelData, bounds, pixelComponentCount, rowBytes);
}

void
ReadEXRPlugin::decodePlane(const string& filename,
                           OfxTime time,
                           int view,
                           const OfxRectI& renderWindow,
                           const OfxPointD& renderScale,
                           float* pixelData,
                           const OfxRectI& bounds,
                           PixelComponentEnum pixelComponents,
                           PixelComponentEnum /*remappedComponents*/,
                           int pixelComponentCount,
                           const string& rawComponents,
                           int rowBytes)
{
    if (pixelComponents != ePixelComponentCustom) {
        // the color plane
        decode(filename, time, view, renderWindow, renderScale, pixelData, bounds, pixelComponents, pixelComponentCount, rowBytes);

        return;
    }
    // a layer of the file (getClipComponents())
    MultiPlane::ImagePlaneDesc plane, pairedPlane;
    MultiPlane::ImagePlaneDesc::mapOFXComponentsTypeStringToPlanes(rawComponents, &plane, &pairedPlane);
    if ((pixelComponentCount < 1) || (pixelComponentCount > 4) || (plane.getNumComponents() != pixelComponentCount)) {
        persistentErrorAndThrow(*this, "ReadEXR: the image of the layer " + rawComponents + " does not have the components of the layer");
    }
    decodeView(filename, view, &plane, renderWindow, pixelData, bounds, pixelComponentCount, rowBytes);
}

void
ReadEXRPlugin::decodeView(const string& filename,
                          int view,
                          const MultiPlane::ImagePlaneDesc* plane,
                          const OfxRectI& renderWindow,
                          float* pixelData,
                          const OfxRectI& bounds,
                          int nComps,
                          int rowBytes)
{
    // pixelData holds the image of the given bounds: write the render window, clipped to these bounds. The render
    // window is usually the whole RoD (tiles are not supported: the host provides full RoD images), but it may be
    // smaller, and the RoD is the one getFrameBounds() returned, from a header that may be older than the file.
    const int x1 = (std::max)(renderWindow.x1, bounds.x1);
    const int x2 = (std::min)(renderWindow.x2, bounds.x2);
    const int y1 = (std::max)(renderWindow.y1, bounds.y1);
    const int y2 = (std::min)(renderWindow.y2, bounds.y2);
    if ((x1 >= x2) || (y1 >= y2)) {
        return;
    }
    assert(nComps >= 1 && nComps <= 4);
    const ptrdiff_t pixelBytes = (ptrdiff_t)nComps * sizeof(float);
    // the view of a multi-view file is the one of this name (as in ReadOIIO), else the one of this index
    // (getViewName() is "Main" for the view 0 of a host without views)
    const string viewName = getViewName(view);

    bool outOfMemory = false;
    bool failed = false;
    string error;
    try {
        // this render's own InputFile (see Exr::InputFile), and its header (not the one getFrameBounds() read, in
        // case the file changed since: the image is written within the render window and the bounds anyway)
        Exr::InputFile in(filename);
        Imf_::InputFile& file = in.get();
        const Imf_::Header& header = file.header();
        // if the file changed since its header was cached: update the cache, for the next getRegionOfDefinition
        Exr::FileManager::s_readerManager.update(filename, Exr::File(header));

        // the layers of the view (see Exr::getLayers())
        const ImagePartChannels part = Exr::partChannels(header);
        ViewsLayersMap layersMap;
        Exr::getLayers(part, &layersMap, nullptr);
        const ViewsLayersMap::const_iterator foundView = findImageView(layersMap, viewName, view);

        // the channel of the file read in each component ("" if none), and the value of the components that have
        // none
        vector<string> names(nComps);
        vector<float> constants(nComps, 0.f);
        if (!plane) {
            Exr::ChannelsMap channels;
            Exr::mapViewChannels(header, part, layersMap, foundView, &channels);
            for (Exr::ChannelsMap::const_iterator it = channels.begin(); it != channels.end(); ++it) {
                names[(int)it->first] = it->second;
            }
            // a color plane without alpha (R, G or B, no A: e.g. in one view only) has alpha 1, as the layers without
            // alpha below (#384 doesn't take alpha from another group; GenericReader also sets it to 1 for an Opaque
            // file)
            if (names[Exr::Channel_alpha].empty() && !channels.empty()) {
                constants[Exr::Channel_alpha] = 1.f;
            }
        } else {
            // the channels of the layer, in order, and alpha 1 if it has none (as ReadOIIO). The layer may be missing
            // from this view (it is in another view), or from the file (that changed since getClipComponents): the
            // plane is black.
            for (LayersMap::const_iterator it = foundView->second.begin(); it != foundView->second.end(); ++it) {
                if (it->first == plane->getPlaneID()) {
                    const vector<int>& indexes = it->second.channelIndexes;
                    for (int c = 0; c < nComps; ++c) {
                        if (c < (int)indexes.size()) {
                            names[c] = part.channelNames[indexes[c]];
                        } else if (c == 3) {
                            constants[c] = 1.f;
                        }
                    }
                    break;
                }
            }
        }

        // OpenEXR windows are inclusive, with y down. EXR pixel (x, y) is OFX pixel (x + dataOffset, dispwin.max.y - y)
        // (see Exr::dataWindowPixels()): the display window is moved to (0,0), and y is flipped.
        const Imath::Box2i& dispwin = header.displayWindow();
        const Imath::Box2i& datawin = header.dataWindow();
        const int dataOffset = -dispwin.min.x;
        // the data window, in OFX pixel coordinates (x2 and y2 exclusive)
        const OfxRectI dataWindow = Exr::dataWindowPixels(header);
        const int dataX1 = dataWindow.x1;
        const int dataX2 = dataWindow.x2;
        // the part of the image that comes from the file (read); the rest of the render window (the 1-pixel border
        // that getFrameBounds adds when the data and display windows differ, or anything else out of the data window)
        // is black. For an Opaque file, render() sets alpha = 1 in the whole render window, as in the rest of the RoD
        // (setDecodedWindow()).
        OfxRectI read;
        const bool hasData = clipToFile(renderWindow, dataWindow, pixelData, bounds, nComps, eBitDepthFloat, rowBytes, &read);
        setDecodedWindow(renderWindow);
        const int readX1 = read.x1;
        const int readX2 = read.x2;
        const int readY1 = read.y1;
        const int readY2 = read.y2;

        // Does the file write every component at every pixel (no channel missing, none subsampled)? UINT channels
        // are normalized, as in ReadOIIO.
        bool complete = true;
        vector<int> uintChannels;
        for (int c = 0; c < nComps; ++c) {
            const Imf_::Channel* chan = names[c].empty() ? nullptr : header.channels().findChannel(names[c]);
            if (!chan || (chan->xSampling != 1) || (chan->ySampling != 1)) {
                complete = false;
            }
            if (chan && (chan->type == Imf_::UINT)) {
                uintChannels.push_back(c);
            }
        }
        // the pixels where the file writes nothing in the data window: the constants (0, or 1 for the alpha of a
        // layer without one)
        auto fillConstants = [&constants, nComps](float* dst, size_t nPixels) {
            for (size_t i = 0; i < nPixels; ++i) {
                std::copy(constants.begin(), constants.end(), dst + i * nComps);
            }
        };

        // the constants in the data window if the file doesn't write every channel of every pixel (clipToFile()
        // wrote black out of it)
        if (hasData && !complete) {
            for (int y = readY1; y < readY2; ++y) {
                fillConstants((float*)((char*)pixelData + (ptrdiff_t)(y - bounds.y1) * rowBytes + (ptrdiff_t)(readX1 - bounds.x1) * pixelBytes), (size_t)(readX2 - readX1));
            }
        }

        // Nothing to read if no component has a channel (a layer that this view doesn't have): the image is the
        // constants written above. (Some OpenEXR builds throw "No frame buffer specified as pixel data destination"
        // on readPixels() with an empty frame buffer.)
        const bool hasChannels = std::find_if(names.begin(), names.end(), [](const string& n) { return !n.empty(); }) != names.end();
        if (hasData && hasChannels) {
            // The EXR lines exrY1..exrY2 (inclusive) are the OFX lines readY2 - 1..readY1. They are read into a frame
            // buffer where EXR pixel (x, y) is at base + x * pixelBytes + y * yStride:
            // - straight into pixelData (yStride < 0: y is flipped), with a single readPixels() call (so that OpenEXR
            //   decompresses each chunk of 1 to 256 lines once, and may use its threads), if each line of the data
            //   window fits in the render window (always, unless the render window or the bounds are narrower);
            // - else into a buffer of kBlockLines lines of the data window at most (32 MB for an 8K-wide RGBA image),
            //   in blocks aligned on the chunks (a multiple of 256 lines from the top of the data window: each chunk
            //   is decompressed once), from which the part in the render window is copied.
            const int kBlockLines = 256;
            const int exrY1 = dispwin.max.y - (readY2 - 1);
            const int exrY2 = dispwin.max.y - readY1;
            const bool direct = (readX1 == dataX1) && (readX2 == dataX2);
            const int dataWidth = datawin.max.x - datawin.min.x + 1;
            vector<float> buffer;
            for (int blockY1 = exrY1; blockY1 <= exrY2;) {
                const int blockY2 = direct ? exrY2 : (std::min)(exrY2, datawin.min.y + ((blockY1 - datawin.min.y) / kBlockLines + 1) * kBlockLines - 1);
                char* base;
                ptrdiff_t yStride;
                if (direct) {
                    yStride = -(ptrdiff_t)rowBytes;
                    base = (char*)pixelData + (ptrdiff_t)(dispwin.max.y - bounds.y1) * rowBytes + (ptrdiff_t)(dataOffset - bounds.x1) * pixelBytes;
                } else {
                    buffer.resize((size_t)dataWidth * (blockY2 - blockY1 + 1) * nComps);
                    fillConstants(&buffer[0], (size_t)dataWidth * (blockY2 - blockY1 + 1));
                    yStride = (ptrdiff_t)dataWidth * pixelBytes;
                    base = (char*)&buffer[0] - (ptrdiff_t)datawin.min.x * pixelBytes - (ptrdiff_t)blockY1 * yStride;
                }
                Imf_::FrameBuffer fbuf;
                for (int c = 0; c < nComps; ++c) {
                    if (names[c].empty()) {
                        continue;
                    }
                    const Imf_::Channel* chan = header.channels().findChannel(names[c]);
                    const int xs = chan ? chan->xSampling : 1;
                    const int ys = chan ? chan->ySampling : 1;
                    // The sample of a Slice at (x, y) is at base + (x / xs) * xStride + (y / ys) * yStride. A
                    // subsampled channel (RY, BY: not converted) is written as before #123: its samples side by
                    // side from the left of the data window, on the lines that have samples (datawin.min.x, and the
                    // x and y of the samples, are multiples of the sampling rates; so are blockY1 - datawin.min.y).
                    char* chanBase = base + (ptrdiff_t)c * sizeof(float) + (ptrdiff_t)(datawin.min.x - datawin.min.x / xs) * pixelBytes;
                    fbuf.insert(names[c].c_str(), Imf_::Slice(Imf_::FLOAT, chanBase, pixelBytes, ys * yStride, xs, ys));
                }
                file.setFrameBuffer(fbuf);
                file.readPixels(blockY1, blockY2);

                // the OFX lines of this block
                for (int y = dispwin.max.y - blockY2; y <= dispwin.max.y - blockY1; ++y) {
                    float* dst = (float*)((char*)pixelData + (ptrdiff_t)(y - bounds.y1) * rowBytes + (ptrdiff_t)(readX1 - bounds.x1) * pixelBytes);
                    if (!direct) {
                        const float* src = &buffer[((size_t)(dispwin.max.y - y - blockY1) * dataWidth + (readX1 - dataX1)) * nComps];
                        std::copy(src, src + (size_t)(readX2 - readX1) * nComps, dst);
                    }
                    // UINT: 0..2^32-1 -> 0..1
                    for (size_t k = 0; k < uintChannels.size(); ++k) {
                        for (float* p = dst + uintChannels[k]; p < dst + (size_t)(readX2 - readX1) * nComps; p += nComps) {
                            *p = (float)(*p * (1. / 4294967295.));
                        }
                    }
                }
                blockY1 = blockY2 + 1;
            }
        }
    } catch (const std::bad_alloc&) {
        outOfMemory = true;
    } catch (const std::exception& e) {
        failed = true;
        error = e.what();
    }
    if (outOfMemory) {
        setPersistentMessage(Message::eMessageError, "", Exr::outOfMemoryMessage(filename));
        throwSuiteStatusException(kOfxStatErrMemory);
    }
    if (failed) {
        // the image is incomplete: the render fails
        setPersistentMessage(Message::eMessageError, "", Exr::openEXRErrorMessage(filename, error));
        throwSuiteStatusException(kOfxStatFailed);
    }
} // ReadEXRPlugin::decodeView

/**
 * @brief Called when the input image/video file changed.
 *
 * returns true if file exists and parameters successfully guessed, false in case of error.
 *
 * This function is only called once: when the filename is first set.
 *
 * Besides returning colorspace, premult, components, and componentcount, if it returns true
 * this function may also set extra format-specific parameters using Param::setValue.
 * The parameters must not be animated, since their value must remain the same for a whole sequence.
 *
 * You shouldn't do any strong processing as this is called on the main thread and
 * the getRegionOfDefinition() and  decode() should open the file in a separate thread.
 *
 * The colorspace may be set if available, else a default colorspace is used.
 *
 * You must also return the premultiplication state and pixel components of the image.
 * When reading an image sequence, this is called only for the first image when the user actually selects the new sequence.
 **/
bool
ReadEXRPlugin::guessParamsFromFilename(const string& newFile,
                                       string* colorspace,
                                       PreMultiplicationEnum* filePremult,
                                       PixelComponentEnum* components,
                                       int* componentCount)
{
    assert(colorspace && filePremult && components && componentCount);

    if (newFile.empty()) {
        return false;
    }
    Exr::File info;
    try {
        info = Exr::FileManager::s_readerManager.get(newFile);
    } catch (const std::bad_alloc&) {
        setPersistentMessage(Message::eMessageError, "", Exr::outOfMemoryMessage(newFile));

        return false;
    } catch (const std::exception& e) {
        setPersistentMessage(Message::eMessageError, "", Exr::openEXRErrorMessage(newFile, e.what()));

        return false;
    }
    const Exr::File* file = &info;

#ifdef OFX_IO_USING_OCIO
    // Unless otherwise specified, exr files are assumed to be linear.
    *colorspace = OCIO::ROLE_SCENE_LINEAR;
#endif

    bool hasRed = file->channel_map.find(Exr::Channel_red) != file->channel_map.end();
    bool hasGreen = file->channel_map.find(Exr::Channel_green) != file->channel_map.end();
    bool hasBlue = file->channel_map.find(Exr::Channel_blue) != file->channel_map.end();
    bool hasAlpha = file->channel_map.find(Exr::Channel_alpha) != file->channel_map.end();

    if (hasAlpha) {
        // if any color channel is present, let it be RGBA
        if (hasRed || hasGreen || hasBlue) {
            *components = ePixelComponentRGBA;
            *componentCount = 4;
        } else {
            *components = ePixelComponentAlpha;
            *componentCount = 1;
        }
    } else {
        // if any color channel is present, let it be RGB
        if (hasRed || hasGreen || hasBlue) {
            *components = ePixelComponentRGB;
            *componentCount = 3;
        } else {
            *components = ePixelComponentNone;
            *componentCount = 0;
        }
    }
    /*
       OpenEXR is always stored premultiplied.

       See page five of the Technical Introduction PDF at http://www.openexr.com/documentation.html.

       "alpha/opacity: 0.0 means the pixel is transparent; 1.0 means the pixel is
       opaque. By convention, all color channels are premultiplied by alpha, so that
       "foreground + (1-alpha) × background" performs a correct "over" operation."
     */
    if ((*components != ePixelComponentRGBA) && (*components != ePixelComponentAlpha)) {
        *filePremult = eImageOpaque;
    } else {
        *filePremult = eImagePreMultiplied;
    }

    return true; // success
}

bool
ReadEXRPlugin::getFrameBounds(const string& filename,
                              OfxTime /*time*/,
                              int /*view*/,
                              OfxRectI* bounds,
                              OfxRectI* format,
                              double* par,
                              string* error,
                              int* tile_width,
                              int* tile_height)
{
    assert(bounds && par);
    Exr::File info;
    try {
        info = Exr::FileManager::s_readerManager.get(filename);
    } catch (const std::bad_alloc&) {
        if (error) {
            *error = Exr::outOfMemoryMessage(filename);
        }

        return false;
    } catch (const std::exception& e) {
        if (error) {
            *error = Exr::openEXRErrorMessage(filename, e.what());
        }

        return false;
    }
    const Exr::File* file = &info;
    bounds->x1 = file->dataWindow.x1;
    bounds->x2 = file->dataWindow.x2;
    bounds->y1 = file->dataWindow.y1;
    bounds->y2 = file->dataWindow.y2;
    format->x1 = file->displayWindow.x1;
    format->y1 = file->displayWindow.y1;
    format->x2 = file->displayWindow.x2;
    format->y2 = file->displayWindow.y2;
    *par = file->pixelAspectRatio;
    *tile_width = *tile_height = 0;

    return true;
}

bool
ReadEXRPlugin::refreshFrameBounds(const string& filename,
                                  OfxTime /*time*/,
                                  int /*view*/)
{
    // e.g. the file was rewritten with other windows, then reverted to the header that the host got the RoD from,
    // while the cache still has the other one (the cache is updated by decode(), when it reads the file)
    try {
        Exr::InputFile in(filename);

        return Exr::FileManager::s_readerManager.update(filename, Exr::File(in.get().header()));
    } catch (const std::exception&) {
        // getFrameBounds() or decode() report the error
        return false;
    }
}

mDeclareReaderPluginFactory(ReadEXRPluginFactory, ;, false);
void
ReadEXRPluginFactory::unload()
{
    // The header cache is global data, destroyed at unload (kOfxActionUnload): the binary may stay in memory, and be
    // loaded again later, after the files changed.
    // OpenEXR's global thread pool is started by the first of its users' instances (this plug-in, WriteEXR and the
    // OIIO plug-ins), and stopped on MS Windows by the destruction of the last one (ExrThreads.h, #250, #132), and
    // here, on MS Windows, if no instance of its users is alive: OpenImageIO may have started it outside of any
    // instance, and its threads must not be joined while the binary is unloaded.
    Exr::FileManager::s_readerManager.clear();
    stopUnusedExrThreads();
}

void
ReadEXRPluginFactory::load()
{
    _extensions.clear();
    _extensions.push_back("exr");
}

/** @brief The basic describe function, passed a plugin descriptor */
void
ReadEXRPluginFactory::describe(ImageEffectDescriptor& desc)
{
    // multi-planar: the layers of the file are planes (kFnOfxImageEffectPropMultiPlanar, in hosts that support it)
    GenericReaderDescribe(desc, _extensions, kPluginEvaluation, kSupportsTiles, true);
    // basic labels
    desc.setLabel("ReadEXROFX");
    desc.setPluginDescription("Read EXR images using OpenEXR. Only the first part of a multi-part file is read: use ReadOIIO to read all of them.");
    // (GenericReaderDescribe() declares eRenderFullySafe: see Exr::FileManager and Exr::InputFile)

    desc.setIsObsolete(true); // This plugin was superseded by ReadOIIO
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
ReadEXRPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                        ContextEnum context)
{
    // make some pages and to things in
    PageParamDescriptor* page = GenericReaderDescribeInContextBegin(desc, context, isVideoStreamPlugin(),
                                                                    kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha, kSupportsTiles, true);

    GenericReaderDescribeInContextEnd(desc, context, page, "scene_linear", "scene_linear");
}

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
ReadEXRPluginFactory::createInstance(OfxImageEffectHandle handle,
                                     ContextEnum /*context*/)
{
    ReadEXRPlugin* ret = new ReadEXRPlugin(handle, _extensions);

    ret->restoreStateFromParams();

    return ret;
}

static ReadEXRPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
