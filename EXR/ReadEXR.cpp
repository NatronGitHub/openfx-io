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
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <stdexcept>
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
#include <ImfFloatAttribute.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfInputFile.h>
#include <ImfPixelType.h>
#include <ImfRgbaFile.h> // Imf::RgbaInputFile: luminance/chroma files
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
// 1.2: luminance/chroma channels converted to RGB, luminance alone read as grey (#641)
// 1.3: a sequence read before its files exist is frame varying
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 3 // Increment this when you have fixed a bug, made it faster, or added a compatible feature.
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

    // the proxy scale in the header of the file (of its first part), as WriteEXR and WriteOIIO write it
    virtual bool getFileProxyScale(const string& filename, OfxTime time, OfxPointD* scale) OVERRIDE FINAL;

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

// Luminance/chroma channels (#641), as OpenEXR's RgbaInputFile reads them (OpenEXR 3.5.5 ImfRgbaFile.cpp:69-89
// rgbaChannels(), :827-881 FromYca::setFrameBuffer()): the luminance prefix + "Y", and the chroma prefix + "RY" and
// prefix + "BY", subsampled 2x2 (a missing one is 0). RgbaInputFile reconstructs the chroma and converts them, with A,
// to RGBA (ImfRgbaYca.h), as OpenImageIO's reader on OpenEXR's C++ API does (exrinput.cpp:913-931, :1149-1157).
// OpenEXR has no subsampled channels in tiled files, so these are scanline files.

// Whether the channel of this name is chroma subsampled 2x2
static bool
isSubsampledChroma(const Imf_::Header& header,
                   const string& name)
{
    const Imf_::Channel* chan = header.channels().findChannel(name);

    return chan && (chan->xSampling == 2) && (chan->ySampling == 2);
}

// If yName is the luminance of luminance/chroma channels that RgbaInputFile converts: their prefix, "" for Y,
// "diffuse." for diffuse.Y (the layer name and a dot, as RgbaInputFile's layerName adds it). Not if the prefix also has
// R, G or B (a color group, which mapChannels() reads instead), nor for a layer named as the default view of a
// multi-view file (left.Y when left is the first view): RgbaInputFile reads the channels without a prefix for it
// (ImfRgbaFile.cpp:91-102 prefixFromLayerName()), so its channels are read as they are (Y as R, RY as G, BY as B).
static std::optional<string>
lumaChromaPrefix(const Imf_::Header& header,
                 const string& yName)
{
    const size_t n = yName.size();
    if ((n == 0) || (yName[n - 1] != 'Y') || ((n > 1) && (yName[n - 2] != '.')) || !header.channels().findChannel(yName)) {
        return std::nullopt;
    }
    const string prefix = yName.substr(0, n - 1);
    const string ry = prefix + "RY";
    const string by = prefix + "BY";
    const bool hasRY = header.channels().findChannel(ry) != nullptr;
    const bool hasBY = header.channels().findChannel(by) != nullptr;
    // chroma, each subsampled 2x2 (RgbaInputFile reads them so, and fails on another sampling)
    if ((!hasRY && !hasBY) || (hasRY && !isSubsampledChroma(header, ry)) || (hasBY && !isSubsampledChroma(header, by))) {
        return std::nullopt;
    }
    for (const char* c : { "R", "G", "B" }) {
        if (header.channels().findChannel(prefix + c)) {
            return std::nullopt;
        }
    }
    if (!prefix.empty() && Imf_::hasMultiView(header)) {
        const Imf_::StringVector views = Imf_::multiView(header);
        if (!views.empty() && (views[0] + '.' == prefix)) {
            return std::nullopt;
        }
    }

    return prefix;
}

// Whether the channel of this name is the chroma (RY or BY) of luminance/chroma channels that RgbaInputFile converts
static bool
isConvertedChroma(const Imf_::Header& header,
                  const string& name)
{
    const size_t n = name.size();

    return (n >= 2) && ((name.compare(n - 2, 2, "RY") == 0) || (name.compare(n - 2, 2, "BY") == 0))
        && lumaChromaPrefix(header, name.substr(0, n - 2) + "Y").has_value();
}

// The channels, views and name of the file, as ReadOIIO gets them (a multi-part file: its first part, the one
// that Imf::InputFile reads), and its luminance channels that are converted to RGB with their chroma. The chroma is
// not a channel of its own: it is in the color of its luminance (a file of Y, RY and BY has only the color layer, as
// with OpenImageIO's reader on OpenEXR's C++ API).
struct Part
    : ImagePartChannels {
    std::set<string> lumas; // the converted luminance channels (Y, diffuse.Y)
};

static Part
partChannels(const Imf_::Header& header)
{
    Part part;
    part.channelNames = oiioChannelOrder(header.channels());
    part.channelNames.erase(std::remove_if(part.channelNames.begin(), part.channelNames.end(),
                                           [&header](const string& name) { return isConvertedChroma(header, name); }),
                            part.channelNames.end());
    for (const string& name : part.channelNames) {
        if (lumaChromaPrefix(header, name)) {
            part.lumas.insert(name);
        }
    }
    if (Imf_::hasMultiView(header)) {
        part.multiView = Imf_::multiView(header); // (ImfStandardAttributes.h:728)
    }
    if (header.hasName()) {
        part.name = header.name();
    }

    return part;
}

// A layer of luminance/chroma channels (its converted Y, and the A of its prefix if any): an RGB(A) layer, whose
// channels R, G and B are the Y channel (decodeView() reads them converted, see readLumaChroma())
static void
lumaLayerToRgb(const Part& part,
               LayerChannelIndexes* layer)
{
    const vector<int>& idx = layer->channelIndexes;
    if (idx.empty() || (idx.size() > 2)) {
        return;
    }
    for (int i : idx) {
        if ((i < 0) || (i >= (int)part.channelNames.size())) {
            return;
        }
    }
    // the luminance, and the alpha of its prefix if the layer has it (in any order)
    const int yPos = part.lumas.count(part.channelNames[idx[0]]) ? 0 : 1;
    if ((yPos >= (int)idx.size()) || !part.lumas.count(part.channelNames[idx[yPos]])) {
        return;
    }
    const string& y = part.channelNames[idx[yPos]];
    if ((idx.size() == 2) && (part.channelNames[idx[1 - yPos]] != y.substr(0, y.size() - 1) + "A")) {
        return; // (another channel: not converted)
    }
    vector<int> rgb(3, idx[yPos]);
    vector<string> names = { "R", "G", "B" };
    if (idx.size() == 2) {
        rgb.push_back(idx[1 - yPos]);
        names.push_back("A");
    }
    layer->channelIndexes = rgb;
    layer->channelNames = names;
}

// The layers of the file, by view, and of all its views, as ReadOIIO gets them (see getImageLayers()). The converted
// chroma is not a layer (see partChannels()), and a layer of converted luminance is RGB(A) (lumaLayerToRgb()).
static void
getLayers(const Part& part,
          ViewsLayersMap* layersMap,
          LayersUnionVect* layersUnion)
{
    getImageLayers(vector<ImagePartChannels>(1, part), layersMap, layersUnion);
    for (ViewsLayersMap::iterator view = layersMap->begin(); view != layersMap->end(); ++view) {
        for (LayersMap::iterator layer = view->second.begin(); layer != view->second.end(); ++layer) {
            lumaLayerToRgb(part, &layer->second);
        }
    }
    if (layersUnion) {
        for (LayersUnionVect::iterator layer = layersUnion->begin(); layer != layersUnion->end(); ++layer) {
            lumaLayerToRgb(part, &layer->second.layer);
        }
    }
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

// An OpenEXR file (Imf::InputFile, or Imf::RgbaInputFile for luminance/chroma channels), open for a single use:
// reading the header, or one render. An Imf::InputFile can not be shared by concurrent renders (the plug-in is
// kOfxImageEffectRenderFullySafe): setFrameBuffer() and readPixels() are two calls, and OpenEXR does not support
// concurrent calls on one InputFile. Opening the file only reads its header and its offset table, which is cheap
// compared to decoding the pixels. args are the arguments of F's constructor after the file (RgbaInputFile: the layer).
template <class F>
class OpenFile {
public:
    template <class... Args>
    explicit OpenFile(const string& filename, const Args&... args)
    {
#if (defined(_WIN32) || defined(__WIN32__) || defined(WIN32)) && !defined(__MINGW32__)
        _inputStr = std::make_unique<std::ifstream>(s2ws(filename), std::ios_base::binary);
        _inputStdStream = std::make_unique<Imf_::StdIFStream>(*_inputStr, filename.c_str());
        _file = std::make_unique<F>(*_inputStdStream, args...);
#else
        _file = std::make_unique<F>(filename.c_str(), args...);
#endif
    }

    OpenFile(const OpenFile&) = delete;
    OpenFile& operator=(const OpenFile&) = delete;

    F& get() { return *_file; }

private:
    // (declared in this order, destroyed in the reverse order: the file before its streams)
#if (defined(_WIN32) || defined(__WIN32__) || defined(WIN32)) && !defined(__MINGW32__)
    std::unique_ptr<std::ifstream> _inputStr;
    std::unique_ptr<Imf_::StdIFStream> _inputStdStream;
#endif
    std::unique_ptr<F> _file;
};

typedef OpenFile<Imf_::InputFile> InputFile;

// What getFrameBounds(), guessParamsFromFilename() and restoreStateFromParams() need to know about a file, read from
// its header. The file is not kept open: decode() opens it again (see InputFile).
struct File {
    File()
        : channel_map()
        , part()
        , displayWindow()
        , dataWindow()
        , pixelAspectRatio(1.)
        , proxyScale()
    {
    }

    explicit File(const Imf_::Header& header);

    bool operator==(const File& other) const
    {
        return channel_map == other.channel_map && part.channelNames == other.part.channelNames && part.multiView == other.part.multiView
            && part.name == other.part.name && part.lumas == other.part.lumas && sameRect(displayWindow, other.displayWindow) && sameRect(dataWindow, other.dataWindow)
            && pixelAspectRatio == other.pixelAspectRatio && proxyScale == other.proxyScale;
    }

    bool operator!=(const File& other) const { return !(*this == other); }

    ChannelsMap channel_map; // the color plane of the default view
    Part part; // the channels, views, name and converted luminances (see partChannels())
    OfxRectI displayWindow;
    OfxRectI dataWindow;
    float pixelAspectRatio;
    std::optional<double> proxyScale; // the proxy scale that the file holds (kIOProxyScaleAttribute), if any

private:
    static bool sameRect(const OfxRectI& a, const OfxRectI& b) { return a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2; }
};

File::File(const Imf_::Header& header)
    : channel_map()
    , part(partChannels(header))
    , displayWindow()
    , dataWindow()
    , pixelAspectRatio(1.)
    , proxyScale()
{
    ViewsLayersMap layersMap;
    getLayers(part, &layersMap, nullptr);
    mapViewChannels(header, part, layersMap, layersMap.begin(), &channel_map);
    getWindows(header, &displayWindow, &dataWindow);
    pixelAspectRatio = header.pixelAspectRatio();
    if (const Imf_::FloatAttribute* a = header.findTypedAttribute<Imf_::FloatAttribute>(kIOProxyScaleAttribute)) {
        proxyScale = proxyScaleFromFloat(a->value());
    }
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

// The OFX pixels that a render writes: pixelData holds the image of the given bounds, nComps floats per pixel, with
// rowBytes bytes per line
struct ImageView {
    float* pixelData;
    OfxRectI bounds;
    int nComps;
    int rowBytes;
};

// The number of lines that a reader decodes at once, at most: the largest OpenEXR chunk (DWAB), so that a chunk is
// decompressed once when the blocks are aligned on the top of the data window
constexpr int kBlockLines = 256;

// Reads luminance/chroma channels of this prefix (lumaChromaPrefix()) as RGB(A), converted by RgbaInputFile, into the
// OFX pixels `read` of the data window of `header` (the header that the render read) in the image (the first 3 or 4 of
// its components; there are 3 at least). RgbaInputFile's RGBA are half; A is 1 if the prefix has none. A UINT A
// (which RgbaInputFile reads as a number, not normalized) is read separately and normalized, as in decodeView().
static void
readLumaChroma(const string& filename,
               const Imf_::Header& header,
               const string& prefix,
               const OfxRectI& read,
               const ImageView& image)
{
    assert(image.nComps >= 3);
    // (the layer name is the prefix without its dot)
    OpenFile<Imf_::RgbaInputFile> in(filename, prefix.empty() ? prefix : prefix.substr(0, prefix.size() - 1));
    Imf_::RgbaInputFile& file = in.get();
    const Imath::Box2i& dispwin = header.displayWindow();
    const Imath::Box2i& datawin = header.dataWindow();
    if ((file.displayWindow() != dispwin) || (file.dataWindow() != datawin)) {
        throw std::runtime_error("the file changed while it was read");
    }
    const string alphaName = prefix + "A";
    const Imf_::Channel* alphaChan = header.channels().findChannel(alphaName);
    const bool uintAlpha = (image.nComps == 4) && alphaChan && (alphaChan->type == Imf_::UINT);
    std::unique_ptr<InputFile> alphaIn;
    if (uintAlpha) {
        alphaIn = std::make_unique<InputFile>(filename);
    }
    // the EXR lines of the OFX lines read.y2 - 1..read.y1, in blocks of kBlockLines lines aligned on the top of the
    // data window (RgbaInputFile also decodes the lines around a block that its chroma filter needs)
    const int exrY1 = dispwin.max.y - (read.y2 - 1);
    const int exrY2 = dispwin.max.y - read.y1;
    const int dataWidth = datawin.max.x - datawin.min.x + 1;
    const ptrdiff_t pixelBytes = (ptrdiff_t)image.nComps * sizeof(float);
    vector<Imf_::Rgba> buffer((size_t)dataWidth * (std::min)(kBlockLines, exrY2 - exrY1 + 1));
    vector<float> alpha(uintAlpha ? buffer.size() : 0);
    for (int blockY1 = exrY1; blockY1 <= exrY2;) {
        const int blockY2 = (std::min)(exrY2, datawin.min.y + ((blockY1 - datawin.min.y) / kBlockLines + 1) * kBlockLines - 1);
        // EXR pixel (x, y) is buffer[(y - blockY1) * dataWidth + x - datawin.min.x]
        const ptrdiff_t origin = -(ptrdiff_t)datawin.min.x - (ptrdiff_t)blockY1 * dataWidth;
        file.setFrameBuffer(&buffer[0] + origin, 1, (size_t)dataWidth);
        file.readPixels(blockY1, blockY2);
        if (uintAlpha) {
            Imf_::FrameBuffer fbuf;
            fbuf.insert(alphaName.c_str(), Imf_::Slice(Imf_::FLOAT, (char*)(&alpha[0] + origin), sizeof(float), (size_t)dataWidth * sizeof(float)));
            alphaIn->get().setFrameBuffer(fbuf);
            alphaIn->get().readPixels(blockY1, blockY2);
        }
        for (int y = blockY1; y <= blockY2; ++y) {
            // (OFX x is EXR x - dispwin.min.x, OFX y is dispwin.max.y - EXR y)
            const size_t first = (size_t)(y - blockY1) * dataWidth + (read.x1 + dispwin.min.x - datawin.min.x);
            const Imf_::Rgba* src = &buffer[first];
            float* dst = (float*)((char*)image.pixelData + (ptrdiff_t)(dispwin.max.y - y - image.bounds.y1) * image.rowBytes + (ptrdiff_t)(read.x1 - image.bounds.x1) * pixelBytes);
            for (int x = read.x1; x < read.x2; ++x, ++src, dst += image.nComps) {
                dst[0] = src->r;
                dst[1] = src->g;
                dst[2] = src->b;
                if (image.nComps == 4) {
                    // UINT: 0..2^32-1 -> 0..1
                    dst[3] = uintAlpha ? (float)(alpha[first + (x - read.x1)] * (1. / 4294967295.)) : (float)src->a;
                }
            }
        }
        blockY1 = blockY2 + 1;
    }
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
        const Exr::Part part = Exr::partChannels(header);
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

        // Luminance/chroma channels: converted to RGB(A) by RgbaInputFile (lumaChromaPrefix()), with the A of the same
        // prefix: in the color plane (R is the luminance), and in the RGB(A) plane of a luminance layer (its components
        // R, G and B are the luminance, see lumaLayerToRgb()). A layer that has other channels too (diffuse.Y, A and Z)
        // is not converted: its plane has the luminance as it is in the file, and the other channels.
        if ((nComps >= 3) && !names[0].empty() && part.lumas.count(names[0])
            && (!plane || ((names[1] == names[0]) && (names[2] == names[0])))) {
            if (hasData) {
                const Exr::ImageView image = { pixelData, bounds, nComps, rowBytes };
                Exr::readLumaChroma(filename, header, names[0].substr(0, names[0].size() - 1), read, image);
            }

            return;
        }
        // Luminance without chroma in the color plane (no other color channel): grey, R = G = B = Y, as in ReadOIIO
        // (test-oiio-one-channel) and OpenEXR's RgbaInputFile (ImfRgbaFile.cpp:1358-1380). (A layer of luminance
        // alone, e.g. diffuse.Y, is a one-channel plane.)
        const bool grey = !plane && names[Exr::Channel_green].empty() && names[Exr::Channel_blue].empty()
            && !names[Exr::Channel_red].empty() && (Exr::ChannelExtractor(names[Exr::Channel_red], part.multiView)._chan == "Y");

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
            using Exr::kBlockLines;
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
                    // subsampled channel (not converted chroma: e.g. RY and BY without Y) is written as before #123:
                    // its samples side by side from the left of the data window, on the lines that have samples
                    // (datawin.min.x, and the x and y of the samples, are multiples of the sampling rates; so are
                    // blockY1 - datawin.min.y).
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
                    if (grey) {
                        for (float* p = dst; p < dst + (size_t)(readX2 - readX1) * nComps; p += nComps) {
                            p[Exr::Channel_green] = p[Exr::Channel_blue] = p[Exr::Channel_red];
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
        persistentErrorAndThrow(*this, Exr::openEXRErrorMessage(filename, error));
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

bool
ReadEXRPlugin::getFileProxyScale(const string& filename,
                                 OfxTime /*time*/,
                                 OfxPointD* scale)
{
    std::optional<double> proxyScale;
    try {
        proxyScale = Exr::FileManager::s_readerManager.get(filename).proxyScale;
    } catch (const std::exception&) {
        // getFrameBounds() reports the error (detectProxyScale() reads the bounds first)
        return false;
    }
    if (!proxyScale) {
        return false;
    }
    scale->x = scale->y = *proxyScale;

    return true;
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
    desc.setPluginDescription("Read EXR images using OpenEXR. Only the first part of a multi-part file is read: use ReadOIIO to read all of them. "
                              "Luminance/chroma images (Y, RY, BY) are converted to RGB as OpenEXR's RGBA interface converts them, and luminance alone (Y) "
                              "is read as grey. A layer of luminance/chroma channels (e.g. diffuse.Y, diffuse.RY, diffuse.BY) is an RGB layer, converted "
                              "the same way.");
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
