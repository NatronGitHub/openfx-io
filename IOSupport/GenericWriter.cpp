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
 * OFX GenericWriter plugin.
 * A base class for all OpenFX-based encoders.
 */

#include "GenericWriter.h"

#include <algorithm>
#include <cfloat> // DBL_MAX
#include <climits> // INT_MIN, INT_MAX
#include <cstdint> // uint64_t
#include <cstring> // memset
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <sys/types.h>
#include <sys/stat.h> // stat, _wstat64

#include "ofxsCoords.h"
#include "ofxsCopier.h"
#include "ofxsFileOpen.h"
#include "ofxsLog.h"

#include "ofxsMultiPlane.h"
#include "ofxsRGBAProcessing.h" // ofxsPremultDescribeParamChanged

#ifdef OFX_EXTENSIONS_TUTTLE
#include <tuttle/ofxReadWrite.h>
#endif
#include "ofxsFormatResolution.h"

#include "SequenceParsing/SequenceParsing.h"
#ifdef OFX_IO_USING_OCIO
#include "GenericOCIO.h"
#endif

#ifdef OFX_IO_USING_OCIO
namespace OCIO = OCIO_NAMESPACE;
#endif

using std::map;
using std::size_t;
using std::string;
using std::stringstream;
using std::vector;

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

#define kPluginGrouping "Image/Writers"

#define kSupportsTiles 0
#define kSupportsMultiResolution 1

// in the Writer context, the script name must be kOfxImageEffectFileParamName, @see kOfxImageEffectContextWriter
#define kParamFilename kOfxImageEffectFileParamName
#define kParamFilenameLabel "File"
#define kParamFilenameHint                                                                                          \
    "The output image sequence/video stream file(s). "                                                              \
    "For an image sequence, the file name has the form path/sequenceName###.ext, where the number of "              \
    "# (hashes) gives the minimum number of digits of the frame number, padded with zeros. "                        \
    "For example path/mySequence###.jpg gives the files "                                                           \
    "path/mySequence000.jpg, path/mySequence001.jpg, etc. "                                                         \
    "The printf-style notation %0Nd (e.g. %03d) can also be used instead of the hashes, "                           \
    "for example path/mySequence%03d.jpg gives the same file names as the example above (%d gives no padding). "    \
    "With Overwrite checked, if the file name contains neither # nor %d, every frame is written to the same file: " \
    "an image file is rewritten at each frame, a video file gets all the frames. "                                  \
    "With Overwrite unchecked, an existing image file is kept. "                                                    \
    "In the file name, %V is replaced by the view name and %v by its first letter (e.g. L or R)."

// The name of the proxy file param of the reader and writer contexts (kOfxImageEffectProxyParamName, a Tuttle extension
// in openfx's ofxImageEffect.h, not in upstream OFX: "The parameter name to use in reader and writer contexts for the
// proxy file name"), as GenericReader's Proxy File
#define kParamProxy kOfxImageEffectProxyParamName
#define kParamProxyLabel "Proxy File"
#define kParamProxyHint                                                                                              \
    "The output file(s) of the renders at the Proxy Scale (e.g. a render in proxy mode), instead of File, which "      \
    "keeps the full-size images. "                                                                                    \
    "It takes the same frame number and view patterns as File (###, %03d, %V, %v), and must have the extension of "   \
    "File, which gives the format of both. It must not be File. "                                                     \
    "If it is empty, a render at a reduced scale fails, and File is not changed. "                                    \
    "At a render scale of 1, it is not used."

// The scale of the proxy files. On the reference host, the Write node has only a proxy file knob: the scale is the
// project's proxy setting, and the Write node renders at the active scale (its public reference guide, Write node);
// its Read node has a proxy format, to decide when it reads its proxy file. OFX has no project proxy setting, so the
// writers carry the scale on the node: every proxy file of a sequence then has the same, known scale, which ReadOIIO
// reads back (kIOProxyScaleAttribute).
#define kParamProxyScale "proxyScale"
#define kParamProxyScaleLabel "Proxy Scale"
#define kParamProxyScaleHint                                                                                       \
    "The scale at which Proxy File is written. A render at a reduced scale (a render scale other than 1) must be " \
    "at this scale, or it fails, so that every proxy file of a sequence has the same, known scale. Between 0 and " \
    "1 (excluded). At a render scale of 1, it is not used."
#define kParamProxyScaleDefault 0.5 // (the reference host's default project proxy scale)

#define kParamOverwrite "overwrite"
#define kParamOverwriteLabelAndHint "Overwrite", "Overwrite existing files when rendering. When unchecked, the frames whose image file exists are not rendered, and if the movie file exists, the render fails, and the movie is not changed."

#define kParamOutputFormat kNatronParamFormatChoice
#define kParamOutputFormatLabel "Format"
#define kParamOutputFormatHint \
    "The output format to render"

#define kParamFormatType "formatType"
#define kParamFormatTypeLabel "Format Type"
#define kParamFormatTypeHint \
    "Determines which rectangle of pixels will be written in output."
#define kParamFormatTypeOptionInput "Input Format", "Renders the pixels included in the input format", "input"
#define kParamFormatTypeOptionProject "Project Format", "Renders the pixels included in the project format", "project"
#define kParamFormatTypeOptionFixed "Fixed Format", "Renders the pixels included in the format indicated by the " kParamOutputFormatLabel " parameter.", "fixed"
enum FormatTypeEnum {
    eFormatTypeInput = 0,
    eFormatTypeProject,
    eFormatTypeFixed,
};

#define kParamFormatSize kNatronParamFormatSize

#define kParamFormatPar kNatronParamFormatPar

#define kParamFrameRange "frameRange"
#define kParamFrameRangeLabel "Frame Range"
#define kParamFrameRangeHint \
    "What frame range should be rendered."
#define kParamFrameRangeOptionUnion "Union of input ranges", "The union of all inputs frame ranges will be rendered.", "union"
#define kParamFrameRangeOptionBounds "Project frame range", "The frame range delimited by the frame range of the project will be rendered.", "project"
#define kParamFrameRangeOptionManual "Manual", "The frame range will be the one defined by the first frame and last frame parameters.", "manual"

#define kParamFirstFrame "firstFrame"
#define kParamFirstFrameLabel "First Frame"

#define kParamLastFrame "lastFrame"
#define kParamLastFrameLabel "Last Frame"

#define kParamInputPremult "inputPremult"
#define kParamInputPremultLabel "Input Premult"
#define kParamInputPremultHint                                                                                 \
    "Input is considered to have this premultiplication state.\n"                                              \
    "A premultiplied input is divided by its alpha before the colorspace conversion and, for a file format with " \
    "alpha that stores premultiplied colors, multiplied again after it; an unpremultiplied input is multiplied by " \
    "its alpha for a file format with alpha that stores premultiplied colors. A file format without alpha that "   \
    "stores premultiplied colors gets the RGB of the input as it is, converted, whether the input is premultiplied " \
    "or not.\n"                                                                                                  \
    "The color is divided and multiplied only where the alpha is between 0 and 1: where the alpha is 1 or more, "   \
    "infinite or NaN, the color is left as it is, and where it is 0 or less, the premultiplied color is black. The "   \
    "alpha is not changed.\n"                                                                                     \
    "This is set automatically from the input stream information, but can be adjusted if this information is wrong."
#define kParamInputPremultOptionOpaqueHint "The image is opaque and so has no premultiplication state, as if the alpha component in all pixels were set to the white point.", "opaque"
#define kParamInputPremultOptionPreMultipliedHint "The image is premultiplied by its alpha (also called \"associated alpha\").", "premult"
#define kParamInputPremultOptionUnPreMultipliedHint "The image is unpremultiplied (also called \"unassociated alpha\").", "unpremult"

#define kParamClipInfo "clipInfo"
#define kParamClipInfoLabel "Clip Info..."
#define kParamClipInfoHint "Display information about the inputs"

#define kParamOutputSpaceLabel "File Colorspace"

#define kParamClipToRoDLabel "Clip To RoD"
#define kParamClipToRoDHint "When checked, the portion of the image written will be the region of definition of the image in input and not the format " \
                            "selected by the Output Format parameter.\n"                                                                                \
                            "For the EXR file format, this will distinguish the data window (size of the image in input) from the display window (the format specified by Output Format)."

#define kParamProcessHint "When checked, this channel of the layer will be written to the file otherwise it will be skipped. Most file formats will " \
                          "pack the channels into the first N channels of the file. If for some reason it's not possible, the channel will be filled with 0."

#define kParamOutputComponents "outputComponents"
#define kParamOutputComponentsLabel "Output Components"
#define kParamOutputComponentsHint "Map the input layer to this type of components before writing it to the output file."

#define kParamGuessedParams "ParamExistingInstance" // was guessParamsFromFilename already successfully called once on this instance

#define kParamInputPremultSet "inputPremultSet" // was the Input Premult set by the user? (then the input does not change it, #457)

#ifdef OFX_IO_USING_OCIO
#define kParamOutputSpaceSet "ocioOutputSpaceSet" // was the output colorspace set by user?
#endif

static bool gHostIsNatron = false;
static bool gHostIsNatronVersion3OrGreater = false;
static bool gHostIsMultiPlanar = false;
static bool gHostIsMultiView = false;

template <typename T>
static inline void
unused(const T&)
{
}

GenericWriterPlugin::GenericWriterPlugin(OfxImageEffectHandle handle,
                                         const vector<string>& extensions,
                                         bool supportsRGBA,
                                         bool supportsRGB,
                                         bool supportsXY,
                                         bool supportsAlpha)
    : MultiPlane::MultiPlaneEffect(handle)
    , _inputClip(NULL)
    , _outputClip(NULL)
    , _fileParam(NULL)
    , _proxyFileParam(NULL)
    , _proxyScaleParam(NULL)
    , _overwrite(NULL)
    , _frameRange(NULL)
    , _firstFrame(NULL)
    , _lastFrame(NULL)
    , _outputFormatType(NULL)
    , _outputFormat(NULL)
    , _outputFormatSize(NULL)
    , _outputFormatPar(NULL)
    , _premult(NULL)
    , _clipToRoD(NULL)
    , _sublabel(NULL)
    , _processChannels()
    , _outputComponents(NULL)
    , _guessedParams(NULL)
    , _inputPremultSet(NULL)
#ifdef OFX_IO_USING_OCIO
    , _outputSpaceSet(NULL)
    , _ocio() // (set at the end of the constructor, #531)
#endif
    , _extensions(extensions)
    , _supportsRGBA(supportsRGBA)
    , _supportsRGB(supportsRGB)
    , _supportsXY(supportsXY)
    , _supportsAlpha(supportsAlpha)
    , _outputComponentsTable()
{
    _inputClip = fetchClip(kOfxImageEffectSimpleSourceClipName);
    _outputClip = fetchClip(kOfxImageEffectOutputClipName);

    _fileParam = fetchStringParam(kParamFilename);
    _proxyFileParam = fetchStringParam(kParamProxy);
    _proxyScaleParam = fetchDoubleParam(kParamProxyScale);
    _overwrite = fetchBooleanParam(kParamOverwrite);
    _frameRange = fetchChoiceParam(kParamFrameRange);
    _firstFrame = fetchIntParam(kParamFirstFrame);
    _lastFrame = fetchIntParam(kParamLastFrame);

    _outputFormatType = fetchChoiceParam(kParamFormatType);
    _outputFormat = fetchChoiceParam(kParamOutputFormat);
    _outputFormatSize = fetchInt2DParam(kParamFormatSize);
    _outputFormatPar = fetchDoubleParam(kParamFormatPar);

    _premult = fetchChoiceParam(kParamInputPremult);

    /// Param does not necessarily exist for all IO plugins
    if (paramExists(kParamClipToRoD)) {
        _clipToRoD = fetchBooleanParam(kParamClipToRoD);
    }

    if (gHostIsNatron) {
        _sublabel = fetchStringParam(kNatronOfxParamStringSublabelName);
        assert(_sublabel);
    }

    _processChannels[0] = fetchBooleanParam(kNatronOfxParamProcessR);
    _processChannels[1] = fetchBooleanParam(kNatronOfxParamProcessG);
    _processChannels[2] = fetchBooleanParam(kNatronOfxParamProcessB);
    _processChannels[3] = fetchBooleanParam(kNatronOfxParamProcessA);
    _outputComponents = fetchChoiceParam(kParamOutputComponents);
    assert(_processChannels[0] && _processChannels[1] && _processChannels[2] && _processChannels[3] && _outputComponents);

    _guessedParams = fetchBooleanParam(kParamGuessedParams);
    _inputPremultSet = fetchBooleanParam(kParamInputPremultSet);

#ifdef OFX_IO_USING_OCIO
    _outputSpaceSet = fetchBooleanParam(kParamOutputSpaceSet);
#endif

    int frameRangeChoice;
    _frameRange->getValue(frameRangeChoice);
    if (frameRangeChoice == 2) {
        _firstFrame->setIsSecretAndDisabled(false);
        _lastFrame->setIsSecretAndDisabled(false);
    } else {
        _firstFrame->setIsSecretAndDisabled(true);
        _lastFrame->setIsSecretAndDisabled(true);
    }
    // (the default, for a value out of range)
    const FormatTypeEnum outputFormat = ofxsChoiceToEnum(_outputFormatType->getValue(), eFormatTypeFixed).value_or(eFormatTypeProject);
    {
        string filename;
        _fileParam->getValue(filename);
        refreshClipToRoDVisibility(filename);
    }
    if ((outputFormat == eFormatTypeInput) || (outputFormat == eFormatTypeProject)) {
        _outputFormat->setIsSecretAndDisabled(true);
    } else {
        _outputFormat->setIsSecretAndDisabled(false);
    }

    // must be in sync with GenericWriterDescribeInContextBegin
    if (supportsAlpha) {
        _outputComponentsTable.push_back(ePixelComponentAlpha);
    }
    if (supportsRGB) {
        _outputComponentsTable.push_back(ePixelComponentRGB);
    }
    if (supportsRGBA) {
        _outputComponentsTable.push_back(ePixelComponentRGBA);
    }
#ifdef OFX_IO_USING_OCIO
    // last, and assigned only once constructed: its constructor sets params, and a host may send instanceChanged for
    // them during kOfxActionCreateInstance (#531), which changedParam() ignores while _ocio is NULL
    _ocio.reset(new GenericOCIO(this));
#endif
}

GenericWriterPlugin::~GenericWriterPlugin()
{
}

/**
 * @brief Restore any state from the parameters set
 * Called from createInstance() and changedParam() (via outputFileChanged()), must restore the
 * state of the Reader, such as Choice param options, data members and non-persistent param values.
 * We don't do this in the ctor of the plug-in since we can't call virtuals yet.
 * Any derived implementation must call GenericWriterPlugin::restoreStateFromParams() first
 **/
void
GenericWriterPlugin::restoreStateFromParams()
{
    // Natron explicitly set the value of filename before instantiating a Writer.
    // We need to know if all parameters were setup already and we are just loading a project
    // or if we are creating a new Writer from scratch and need toa djust parameters.
    bool writerExisted = _guessedParams->getValue();

    outputFileChanged(eChangePluginEdit, writerExisted, false);
    if (!writerExisted) {
        _guessedParams->setValue(true);
    }
}

bool
GenericWriterPlugin::checkExtension(const string& ext)
{
    if (ext.empty()) {
        // no extension
        return false;
    }

    return std::find(_extensions.begin(), _extensions.end(), ext) != _extensions.end();
}

bool
GenericWriterPlugin::isIdentity(const IsIdentityArguments& /*args*/,
                                Clip*& /*identityClip*/,
                                double& /*identityTime*/
                                ,
                                int& /*view*/, std::string& /*plane*/)
{
    // A writer is never an identity, at any render scale: this action fetches no image, and failing here without a
    // message would hide the render's error message (#194), e.g. that of an interactive render at a render scale
    // other than 1 (isReducedInteractiveRender(): this action has no kOfxImageEffectPropInteractiveRenderStatus, see
    // the inArgs of kOfxImageEffectActionIsIdentity in ofxImageEffect.h).
    return false;
}

GenericWriterPlugin::InputImagesHolder::InputImagesHolder()
{
}

void
GenericWriterPlugin::InputImagesHolder::addImage(const Image* img)
{
    _imgs.push_back(img);
}

void
GenericWriterPlugin::InputImagesHolder::addMemory(ImageMemory* mem)
{
    _mems.push_back(mem);
}

GenericWriterPlugin::InputImagesHolder::~InputImagesHolder()
{
    for (std::list<const Image*>::iterator it = _imgs.begin(); it != _imgs.end(); ++it) {
        delete *it;
    }
    for (std::list<ImageMemory*>::iterator it = _mems.begin(); it != _mems.end(); ++it) {
        delete *it;
    }
}

// The row bytes of packed float pixels with nComps components over rect (every buffer of the writer is float)
static int
packedRowBytes(const OfxRectI& rect,
               int nComps)
{
    return (rect.x2 - rect.x1) * nComps * getComponentBytes(eBitDepthFloat);
}

float*
GenericWriterPlugin::allocatePacked(InputImagesHolder* holder,
                                    const OfxRectI& rect,
                                    int rowBytes)
{
    // owned until holder owns it (addMemory() may throw)
    std::unique_ptr<ImageMemory> mem(new ImageMemory((size_t)(rect.y2 - rect.y1) * (size_t)rowBytes, this));
    holder->addMemory(mem.get());
    float* data = (float*)mem.release()->lock();
    if (!data) {
        throwSuiteStatusException(kOfxStatErrMemory);
    }

    return data;
}

static int
getPixelsComponentsCount(const string& rawComponents,
                         PixelComponentEnum* mappedComponents)
{
    string layer, pairedLayer;

    MultiPlane::ImagePlaneDesc plane, pairedPlane;
    MultiPlane::ImagePlaneDesc::mapOFXComponentsTypeStringToPlanes(rawComponents, &plane, &pairedPlane);
    switch (plane.getNumComponents()) {
    case 0:
        *mappedComponents = ePixelComponentNone;
        break;
    case 1:
        *mappedComponents = ePixelComponentAlpha;
        break;
    case 2:
        *mappedComponents = ePixelComponentXY;
        break;
    case 3:
        *mappedComponents = ePixelComponentRGB;
        break;
    case 4:
        *mappedComponents = ePixelComponentRGBA;
        break;
    default:
        assert(false);
        break;
    }

    return (int)plane.getNumComponents();
}

// The label of a plane (an OFX plane string) for the messages; the colour plane's is that of colourComponentCount
// components
static string
planeLabel(const string& plane,
           int colourComponentCount)
{
    if (plane == kFnOfxImagePlaneColour) {
        return MultiPlane::ImagePlaneDesc::mapNCompsToColorPlane(colourComponentCount).getPlaneLabel();
    }

    return MultiPlane::ImagePlaneDesc::mapOFXPlaneStringToPlane(plane).getPlaneLabel();
}

// The index of the alpha channel of an RGBA pixel
constexpr int kRGBAAlphaIndex = 3;

// The channels that copyInputToOutput() copies from an input of components src (srcCount channels) to an output of
// other components dst (dstCount channels), as Natron converts them (Image::convertToFormat(), Engine/ImageConvert.cpp
// on RB-2.6, with alpha to colour black): alpha to alpha, colour (or XY) to colour. RGBA in Alpha copies its alpha, RGB
// or XY in Alpha nothing (0); Alpha in RGBA copies to its alpha, in RGB or XY nothing (colour 0); otherwise the colour
// channels of both (the counts differ, so at most 3: alpha is never copied there).
struct ChannelCopy
{
    int srcStart;
    int dstStart;
    int count;
};

static ChannelCopy
channelCopy(PixelComponentEnum src,
            int srcCount,
            PixelComponentEnum dst,
            int dstCount)
{
    if (dst == ePixelComponentAlpha) {
        return (src == ePixelComponentRGBA) ? ChannelCopy { kRGBAAlphaIndex, 0, 1 } : ChannelCopy { 0, 0, 0 };
    }
    if (src == ePixelComponentAlpha) {
        return (dst == ePixelComponentRGBA) ? ChannelCopy { 0, kRGBAAlphaIndex, 1 } : ChannelCopy { 0, 0, 0 };
    }

    return ChannelCopy { 0, 0, (std::min)(srcCount, dstCount) };
}

bool
GenericWriterPlugin::copyInputToOutput(const Image* srcImg,
                                       const string& plane,
                                       int view,
                                       double time,
                                       const OfxRectI& renderWindow,
                                       const OfxPointD& renderScale)
{
    if (!_outputClip || !_outputClip->isConnected()) {
        return true;
    }
    std::unique_ptr<Image> dstImg(_outputClip->fetchImagePlane(time, view, plane.c_str()));
    if (!dstImg.get()) {
        if (abort()) {
            return false;
        }
        persistentErrorAndThrow(*this, "Output image could not be fetched");
    }
    const void* srcPixelData = nullptr;
    OfxRectI srcBounds {};
    PixelComponentEnum srcPixelComponents = ePixelComponentNone;
    BitDepthEnum srcBitDepth = eBitDepthNone;
    int srcRowBytes = 0;
    if (srcImg) {
        getImageData(srcImg, &srcPixelData, &srcBounds, &srcPixelComponents, &srcBitDepth, &srcRowBytes);
    }
    OfxRectI renderWindowClipped;
    if (!srcImg || !intersect(renderWindow, srcBounds, &renderWindowClipped)) {
        fillBlack(*this, renderWindow, renderScale, dstImg.get());

        return true;
    }
    if (srcBitDepth != eBitDepthFloat) {
        persistentErrorAndThrow(*this, "The input image is not 32-bit float");
    }
    PixelComponentEnum srcMappedComponents;
    const int srcMappedComponentsCount = getPixelsComponentsCount(srcImg->getPixelComponentsProperty(), &srcMappedComponents);
    PixelComponentEnum dstMappedComponents;
    const int dstMappedComponentsCount = getPixelsComponentsCount(dstImg->getPixelComponentsProperty(), &dstMappedComponents);
    if (srcMappedComponentsCount == dstMappedComponentsCount) {
        copyPixelData(renderWindow, renderScale, srcPixelData, srcBounds, srcPixelComponents, srcMappedComponentsCount, srcBitDepth, srcRowBytes, dstImg.get());
    } else {
        void* dstPixelData = nullptr;
        OfxRectI dstBounds {};
        PixelComponentEnum dstPixelComponents = ePixelComponentNone;
        BitDepthEnum dstBitDepth = eBitDepthNone;
        int dstRowBytes = 0;

        getImageData(dstImg.get(), &dstPixelData, &dstBounds, &dstPixelComponents, &dstBitDepth, &dstRowBytes);
        // The colour plane of the output has other components than that of the input: a host keeps its own output
        // components, since a plug-in can't remap them outside the general context (ofxClipPreferences.rst, "nor can
        // the output"). They are converted as the host converts components (channelCopy()); the channels that the
        // input lacks are 0, an RGB or XY input in an RGBA output is opaque, and the output out of the input image is
        // black (it would otherwise keep the host's buffer).
        fillBlack(*this, renderWindow, renderScale, dstImg.get());
        const ChannelCopy channels = channelCopy(srcMappedComponents, srcMappedComponentsCount, dstMappedComponents, dstMappedComponentsCount);
        if (channels.count > 0) {
            assert(channels.srcStart + channels.count <= srcMappedComponentsCount);
            assert(channels.dstStart + channels.count <= dstMappedComponentsCount);
            interleavePixelBuffers(renderWindowClipped, renderScale,
                                   srcPixelData,
                                   srcBounds,
                                   srcPixelComponents,
                                   srcMappedComponentsCount,
                                   channels.srcStart, // srcNCompsStartIndex
                                   channels.count, // desiredSrcNComps
                                   srcBitDepth,
                                   srcRowBytes,
                                   dstBounds,
                                   dstPixelComponents,
                                   channels.dstStart, // dstPixelComponentStartIndex
                                   dstMappedComponentsCount,
                                   dstRowBytes,
                                   dstPixelData);
        }
        const bool opaqueInRGBA = ((srcMappedComponents == ePixelComponentRGB) || (srcMappedComponents == ePixelComponentXY)) &&
                                  (dstMappedComponents == ePixelComponentRGBA);
        if (opaqueInRGBA && (dstBitDepth == eBitDepthFloat)) {
            for (int y = renderWindowClipped.y1; y < renderWindowClipped.y2; ++y) {
                float* dstPix = reinterpret_cast<float*>(static_cast<char*>(dstPixelData) + (std::ptrdiff_t)(y - dstBounds.y1) * dstRowBytes) + (std::size_t)(renderWindowClipped.x1 - dstBounds.x1) * 4;
                for (int x = renderWindowClipped.x1; x < renderWindowClipped.x2; ++x, dstPix += 4) {
                    dstPix[kRGBAAlphaIndex] = 1.f;
                }
            }
        }
    }

    return true;
}

std::optional<int>
GenericWriterPlugin::passThroughView(int renderView) const
{
    const int viewToRender = getViewToRender();
    if (viewToRender == kGenericWriterViewAll) {
        // the render of view 0 writes every view, that of another view outputs its own input view (#742)
        if (renderView != 0) {
            return renderView;
        }
    } else if ((viewToRender >= 0) && (viewToRender != renderView)) {
        // the render of the selected view writes it, that of another view outputs the selected view's input, without
        // an error, as the reference host does (#757)
        return viewToRender;
    }

    return std::nullopt;
}

void
GenericWriterPlugin::fetchPlaneConvertAndCopy(const string& plane,
                                              bool failIfNoSrcImg,
                                              int view,
                                              int renderRequestedView,
                                              double time,
                                              const OfxRectI& renderWindow,
                                              const OfxPointD& renderScale,
                                              FieldEnum /*fieldToRender*/,
                                              PreMultiplicationEnum pluginExpectedPremult,
                                              PreMultiplicationEnum userPremult,
                                              const bool isOCIOIdentity,
                                              const bool doAnyPacking,
                                              const bool packingContiguous,
                                              const vector<int>& packingMapping,
                                              const bool alphaOK,
                                              InputImagesHolder* srcImgsHolder, // must be deleted by caller
                                              OfxRectI* bounds,
                                              const Image** inputImage, // owned by srcImgsHolder
                                              float** tmpMemPtr, // owned by srcImgsHolder
                                              int* rowBytes,
                                              PixelComponentEnum* mappedComponents,
                                              int* mappedComponentsCount)
{
    *inputImage = 0;
    *tmpMemPtr = 0;
    *mappedComponentsCount = 0;

    const void* srcPixelData = 0;
    PixelComponentEnum pixelComponents;
    BitDepthEnum bitDepth;
    int srcRowBytes;
    OfxRectD inputBounds;
    double inputPar = _inputClip->getPixelAspectRatio();
    Coords::toCanonical(renderWindow, renderScale, inputPar, &inputBounds);
    const Image* srcImg = _inputClip->fetchImagePlane(time, view, plane.c_str(), inputBounds);
    *inputImage = srcImg;
    if (!srcImg) {
        if (failIfNoSrcImg) {
            stringstream ss;
            ss << "Input layer " << planeLabel(plane, _inputClip->getPixelComponentCount()) << " could not be fetched";

            persistentErrorAndThrow(*this, ss.str());
        }

        return;
    } else {
        /// Add it to the holder so we are sure it gets released if an exception occurs below
        srcImgsHolder->addImage(srcImg);
    }

    /*
    // the following will break on Resolve, Fusion, and maybe others
    if ( (srcImg->getRenderScale().x != renderScale.x) ||
         ( srcImg->getRenderScale().y != renderScale.y) ||
         ( srcImg->getField() != fieldToRender) ) {
        persistentErrorAndThrow(*this, "OFX Host gave image with wrong scale or field properties");
    }
    */

    getImageData(srcImg, &srcPixelData, bounds, &pixelComponents, &bitDepth, &srcRowBytes);

    if (bitDepth != eBitDepthFloat) {
        persistentErrorAndThrow(*this, "The input image is not 32-bit float");
    }

    // premultiplication/unpremultiplication is only useful for RGBA data
    bool noPremult = (pixelComponents != ePixelComponentRGBA) || (userPremult == eImageOpaque);
    PixelComponentEnum srcMappedComponents;
    const int srcMappedComponentsCount = getPixelsComponentsCount(srcImg->getPixelComponentsProperty(), &srcMappedComponents);

    *mappedComponents = srcMappedComponents;
    *mappedComponentsCount = srcMappedComponentsCount;
    assert(srcMappedComponentsCount != 0 && srcMappedComponents != ePixelComponentNone);

    bool renderWindowIsBounds = renderWindow.x1 == bounds->x1 && renderWindow.y1 == bounds->y1 && renderWindow.x2 == bounds->x2 && renderWindow.y2 == bounds->y2;
    // encode() and encodePart() take packed bottom-up rows (GenericWriter.h): a host may give padded rows, or top-down
    // rows with a negative rowBytes ("row bytes can be negative", ofxImageEffect.h kOfxImagePropRowBytes, #456)
    const bool srcRowsPacked = srcRowBytes == packedRowBytes(*bounds, srcMappedComponentsCount);
    // an Opaque input with an alpha channel: the copy below forces alpha to 1 (copyPixelsOpaque), so the input image
    // can't be used as is
    const bool forceOpaqueAlpha = (userPremult == eImageOpaque) && ((srcMappedComponents == ePixelComponentRGBA) || (srcMappedComponents == ePixelComponentAlpha));

    if (renderWindowIsBounds && srcRowsPacked && !forceOpaqueAlpha && isOCIOIdentity && (noPremult || (userPremult == pluginExpectedPremult))) {
        // Render window is of the same size as the input image, its rows are packed, its alpha needs no change, and we
        // don't need to apply colorspace conversion or premultiplication operations.

        *tmpMemPtr = (float*)srcPixelData;
        *rowBytes = srcRowBytes;
    } else {
        // generic case: some conversions are needed.

        // allocate
        const int tmpRowBytes = packedRowBytes(renderWindow, srcMappedComponentsCount);
        *tmpMemPtr = allocatePacked(srcImgsHolder, renderWindow, tmpRowBytes);
        *rowBytes = tmpRowBytes;

        float* tmpPixelData = *tmpMemPtr;

        // Set to black and transparent so that outside the portion defined by the image there's nothing.
        if (!renderWindowIsBounds) {
            std::memset(tmpPixelData, 0, (size_t)(renderWindow.y2 - renderWindow.y1) * (size_t)tmpRowBytes);
        }

        // Clip the render window to the bounds of the source image.
        OfxRectI renderWindowClipped;
        const bool overlaps = intersect(renderWindow, *bounds, &renderWindowClipped);
        if (overlaps) {
            if (isOCIOIdentity) {
                // bypass OCIO

                if (noPremult || (userPremult == pluginExpectedPremult)) {
                    if (forceOpaqueAlpha) {
                        // Opaque: force the alpha channel to 1
                        copyPixelsOpaque(*this, renderWindowClipped, renderScale,
                                         srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes,
                                         tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    } else {
                        // copy the whole raw src image
                        copyPixels(*this, renderWindowClipped, renderScale,
                                   srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes,
                                   tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    }
                } else if (userPremult == eImagePreMultiplied) {
                    assert(pluginExpectedPremult == eImageUnPreMultiplied);
                    if (pluginExpectedPremult == eImageUnPreMultiplied) {
                        unPremultPixelData(renderWindowClipped, renderScale, srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes, tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    } else {
                        copyPixels(*this, renderWindowClipped, renderScale,
                                   srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes,
                                   tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    }
                } else {
                    assert(userPremult == eImageUnPreMultiplied);
                    assert(pluginExpectedPremult == eImagePreMultiplied);
                    if (alphaOK) {
                        premultPixelData(renderWindowClipped, renderScale, srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes, tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    } else {
                        // a format without alpha gets the RGB as it is, as with a colour conversion (the table below:
                        // "false | U | P | no | NO"): premultiplying would merge it over black only without a conversion
                        copyPixels(*this, renderWindowClipped, renderScale,
                                   srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes,
                                   tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    }
                }
            } else {
                assert(!isOCIOIdentity);
                //
                // We should NEVER premult in a nonlinear colorspace if the output format doesn't support
                // alpha. https://github.com/NatronGitHub/Natron/issues/582
                // If the output format doesn't support Alpha, we just do the OCIO colorspace conversion on
                // premultiplied values.
                // It corresponds to merging over solid black.
                // Note that linear OCIO colorspaces do not need the unpremult/premult operations at all,
                // and could go in the if (isOCIOIdentity) branch above, if we were able to figure out that
                // they are linear.
                //
                // The decision to unpremult/premult before/after OCIO conversion is done this way:
                // alphaOK | userPremult | pluginExpectedPremult | doUnpremultBeforeOCIO | doPremultAfterOCIO
                //   true  |      U      |            U          |           no          |         no
                //   true  |      U      |            P          |           no          |        yes
                //   true  |      P      |            U          |          yes          |         no
                //   true  |      P      |            P          |          yes          |        yes
                //  false  |      U      |            U          |           no          |         no
                //  false  |      U      |            P          |           no          |         NO
                //  false  |      P      |            U          |          yes          |         no
                //  false  |      P      |            P          |           NO          |         NO (2)
                // Note the last line: it says that when saving to a format that doesn't handle alpha (eg jpg),
                // users prefer just considering the image as opaque and dropping alpha before color conversion.

                // OCIO expects unpremultiplied input
                if (noPremult || (userPremult == eImageUnPreMultiplied)) {
                    if (forceOpaqueAlpha) {
                        // Opaque: force the alpha channel to 1
                        copyPixelsOpaque(*this, renderWindowClipped, renderScale,
                                         srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes,
                                         tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    } else {
                        // copy the whole raw src image
                        copyPixels(*this, renderWindowClipped, renderScale,
                                   srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes,
                                   tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    }
                } else {
                    assert(userPremult == eImagePreMultiplied);
                    // see https://github.com/NatronGitHub/Natron/issues/582#issuecomment-792465844
                    if (alphaOK || pluginExpectedPremult == eImageUnPreMultiplied) {
                        // unpremult before colorspace conversion, only if the plugin expects unpremult data (eg WritePNG)
                        unPremultPixelData(renderWindowClipped, renderScale, srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes, tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    } else {
                        copyPixels(*this, renderWindowClipped, renderScale,
                                   srcPixelData, *bounds, srcMappedComponents, srcMappedComponentsCount, bitDepth, srcRowBytes,
                                   tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                    }
                }
#ifdef OFX_IO_USING_OCIO
                // do the color-space conversion
                if ((srcMappedComponents == ePixelComponentRGB) || (srcMappedComponents == ePixelComponentRGBA)) {
                    _ocio->apply(time, renderWindowClipped, renderScale, tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, tmpRowBytes);
                }
#endif

                // If needed, re-premult the image for the plugin to work correctly
                // ... but only if output format supports alpha (alphaOK)
                // see https://github.com/NatronGitHub/Natron/issues/582#issuecomment-792465844
                if (alphaOK && (pluginExpectedPremult == eImagePreMultiplied) && (srcMappedComponents == ePixelComponentRGBA)) {
                    premultPixelData(renderWindowClipped, renderScale, tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes, tmpPixelData, renderWindow, srcMappedComponents, srcMappedComponentsCount, bitDepth, tmpRowBytes);
                }
            } // if (isOCIOIdentity) {
        } // if (overlaps)
        // From now on, the data is the temporary buffer, which covers the render window,
        // and it still has to go through packing below (even if nothing was copied).
        *bounds = renderWindow;
    } // if (renderWindowIsBounds && srcRowsPacked && !forceOpaqueAlpha && isOCIOIdentity && (noPremult || userPremult == pluginExpectedPremult))

    // copy the source image to the output image (the writer is a no-op), converted if their components differ: black
    // if the render window does not intersect it
    if ((renderRequestedView == view) && !copyInputToOutput(srcImg, plane, view, time, renderWindow, renderScale)) {
        // no data: the callers write nothing when aborted (they check abort() before encoding)
        *tmpMemPtr = 0;

        return;
    }

    // Pack unless the selected channels are exactly the source channels, in order: a contiguous selection
    // that does not start at the first channel (e.g. G,B,A of an RGB source) must be packed too (#90).
    // A single-channel source is the exception: packPixelBuffer() takes its only channel whatever the
    // selected checkbox, so the selection is the source itself.
    const bool packingIsIdentity = doAnyPacking && packingContiguous && ((int)packingMapping.size() == srcMappedComponentsCount) &&
                                   ((packingMapping[0] == 0) || (srcMappedComponentsCount == 1));
    if (doAnyPacking && !packingIsIdentity) {
        const int tmpRowBytes = packedRowBytes(renderWindow, (int)packingMapping.size());
        float* packingBufferData = allocatePacked(srcImgsHolder, renderWindow, tmpRowBytes);

        packPixelBuffer(renderWindow, renderScale, *tmpMemPtr, *bounds, bitDepth, *rowBytes, srcMappedComponents, packingMapping, tmpRowBytes, packingBufferData);

        *tmpMemPtr = packingBufferData;
        *rowBytes = tmpRowBytes;
        *bounds = renderWindow;
        *mappedComponentsCount = packingMapping.size();
        switch (packingMapping.size()) {
        case 1:
            *mappedComponents = ePixelComponentAlpha;
            break;
        case 2:
            *mappedComponents = ePixelComponentXY;
            break;
        case 3:
            *mappedComponents = ePixelComponentRGB;
            break;
        case 4:
            *mappedComponents = ePixelComponentRGBA;
            break;
        default:
            assert(false);
            break;
        }
    }
} // GenericWriterPlugin::fetchPlaneConvertAndCopy

struct ImageData {
    float* srcPixelData;
    int rowBytes;
    OfxRectI bounds;
    PixelComponentEnum pixelComponents;
    int pixelComponentsCount;
    string plane; // (the multi-part paths)
};

// A plane of the first view of a multi-part file, from which beginEncodeParts() declares the parts and channels
struct PlaneLayout {
    string plane;
    PixelComponentEnum components;
    int componentCount;
};

static vector<PlaneLayout>
planeLayouts(const vector<ImageData>& datas)
{
    vector<PlaneLayout> layouts;
    for (const ImageData& data : datas) {
        layouts.push_back(PlaneLayout { data.plane, data.pixelComponents, data.pixelComponentsCount });
    }

    return layouts;
}

static std::list<string>
planeNames(const vector<PlaneLayout>& layouts)
{
    std::list<string> names;
    for (const PlaneLayout& layout : layouts) {
        names.push_back(layout.plane);
    }

    return names;
}

void
GenericWriterPlugin::getPackingOptions(bool* allCheckboxHidden,
                                       vector<int>* packingMapping) const
{
    bool processChannels[4] = { true, true, true, true };
    bool processCheckboxSecret[4];

    *allCheckboxHidden = true;
    for (int i = 0; i < 4; ++i) {
        processCheckboxSecret[i] = _processChannels[i]->getIsSecret();
        if (!processCheckboxSecret[i]) {
            *allCheckboxHidden = false;
        }
    }
    if (!*allCheckboxHidden) {
        for (int i = 0; i < 4; ++i) {
            if (!processCheckboxSecret[i]) {
                _processChannels[i]->getValue(processChannels[i]);
            } else {
                processChannels[i] = false;
            }
            if (processChannels[i]) {
                packingMapping->push_back(i);
            }
        }
    }
}

namespace {
// #458: removes the write permission of the group and the others from filename, if this render wrote it with a umask
// of 000 (see removeWritePermissionOfAllFromNewFile()): if its stamp changed since before, the same test as render()'s
// for a file to remove after a failure. Not only a new inode: a writer may truncate the file in place, and a file
// system may give a new file the inode number of the one just removed (ext4, XFS). A file that the render left as it
// was keeps its mode (e.g. an existing image file, which a render with
// "Overwrite" unchecked keeps). The cost: an existing file of mode 0666 that a render rewrites becomes 0644, under a
// umask that makes every new file 0666 anyway.
void
removeWritePermissionOfAll(const string& filename,
                           const FileStamp& before)
{
    const FileStamp after = fileStamp(filename);
    if (after.exists && (after != before)) {
        removeWritePermissionOfAllFromNewFile(filename);
    }
}
} // namespace

// In the Writer context, writers render at any uniform render scale (Natron#2413, a render to disk at a proxy scale):
// the file holds the image that the host renders, the output RoD at the render scale (Coords::toPixelEnclosing(), as
// beginSequenceRender() gives it to beginEncode()), and a display window (WriteOIIO) is the format at that scale (see
// checkRenderScale() for the General context and non-uniform scales). OFX has no property that declares render-scale
// support: a host that probes it calls getRegionOfDefinition at another scale, which succeeds in the Writer context
// (the RoD is in canonical coordinates, the same at every scale). Natron 2.5 and RB-2.6 never probe a writer: they
// set "no render scale" for the Writer context (Engine/OfxEffectInstance.cpp), and render writers at scale 1 only.
// Natron's render-scale branch for Natron#2413 probes writers as the other effects, and renders a writer at another
// scale only in its own render to disk.

namespace {
// Whether a render (or sequence render) is interactive and at a render scale other than 1: it fails with an error
// message and writes nothing (reducedInteractiveRenderError()), so that a writer never writes a proxy file as a side
// effect of the user's work at a proxy scale (the renders at a reduced scale never write File: outputFile()). This is
// the conservative choice: writing Proxy File would also be safe, and passing the input through without writing would
// let a host take a file that was never written for a rendered one.
// kOfxImageEffectPropInteractiveRenderStatus (ofxImageEffect.h, inArgs of the begin and end sequence render
// and render actions): "This property is set to 1 on all render calls that have been triggered because a user is
// actively modifying an effect (or up stream effect) in an interactive session. This typically means that the effect is
// not being rendered as a part of a sequence, but as a single frame." A host that does not set it (it appeared in OFX
// 1.2) renders as before: the Support library reads it as 0, a render that is not interactive. The flag does not
// cover playback, which is not interactive (status 0): a host must not ask a writer for a render at a reduced scale
// outside its own render to disk, since the writer writes the file of every render that is not interactive (Natron's
// render-scale branch renders a writer that another render pulls at scale 1, where it passes its input through
// without writing).
bool
isReducedInteractiveRender(bool interactiveRenderStatus,
                           const OfxPointD& renderScale)
{
    return interactiveRenderStatus && ((renderScale.x != 1.) || (renderScale.y != 1.));
}

// Whether the instance is in the Writer context (a Tuttle extension), in which the host knows that it writes files
bool
isWriterContext(const ImageEffect& effect)
{
#ifdef OFX_EXTENSIONS_TUTTLE
    return effect.getContext() == eContextWriter;
#else
    unused(effect);

    return false;
#endif
}

[[noreturn]] void
reducedInteractiveRenderError(ImageEffect& effect,
                              const OfxPointD& renderScale)
{
    stringstream ss;
    ss << "Writers write no file in an interactive render at a render scale other than 1 (the host asked for "
       << renderScale.x << " x " << renderScale.y << "): render to disk to write the file at a proxy scale.";
    persistentErrorAndThrow(effect, ss.str());
}
} // namespace

void
GenericWriterPlugin::checkRenderScale(const OfxPointD& renderScale)
{
    if ((renderScale.x == 1.) && (renderScale.y == 1.)) {
        return;
    }
    // In the General context, a host treats a writer as any other effect, and may render it at a proxy scale in a
    // viewer, a playback or the render of another effect, with kOfxImageEffectPropInteractiveRenderStatus 0: the
    // writer would write proxy files whenever the user works at a proxy scale. Only the Writer context, in which the
    // host knows that the effect writes files, renders at a render scale other than 1, into Proxy File (outputFile());
    // the General context keeps #438 (Proxy File and Proxy Scale are secret there).
    if (!isWriterContext(*this)) {
        renderScaleError(*this, "Writers in the General context render", renderScale);
    }
    // A non-uniform scale gives pixels of another aspect ratio (the PAR times y / x) than the PAR that the file holds
    if (renderScale.x != renderScale.y) {
        stringstream ss;
        ss << "Writers render at a uniform render scale only, but the host asked for a render scale of " << renderScale.x
           << " x " << renderScale.y << '.';
        persistentErrorAndThrow(*this, ss.str());
    }
}

string
GenericWriterPlugin::outputFile(const string& filename,
                                double time,
                                const OfxPointD& renderScale,
                                string* file) const
{
    if ((renderScale.x == 1.) && (renderScale.y == 1.)) {
        *file = filename;

        return string();
    }
    // Proxy File is written at Proxy Scale only (kParamProxyScaleHint)
    const double proxyScale = _proxyScaleParam->getValueAtTime(time);
    if (!((0. < proxyScale) && (proxyScale < 1.))) {
        stringstream ss;
        ss << "Proxy Scale is " << proxyScale << ": set it between 0 and 1 (excluded) to render at a reduced scale.";

        return ss.str();
    }
    const auto atProxyScale = [proxyScale](double scale) { return std::fabs(scale - proxyScale) <= proxyScale * kIOProxyScaleRelativeTolerance; };
    if (!atProxyScale(renderScale.x) || !atProxyScale(renderScale.y)) {
        stringstream ss;
        ss << "The host asked for a render scale of " << renderScale.x << " x " << renderScale.y << ", but Proxy Scale is "
           << proxyScale << ": render at the Proxy Scale, or change it. Nothing was written.";

        return ss.str();
    }
    // (the host gives Proxy File with its frame number and view patterns replaced, as File)
    string proxy;
    _proxyFileParam->getValueAtTime(time, proxy);
    if (proxy.empty()) {
        stringstream ss;
        // (as the reference host's Write node in its proxy mode: "You must specify a proxy file name to write to.")
        ss << "Proxy File is empty: specify a proxy file name to write to, to render at a reduced scale (the host asked "
           << "for a render scale of " << renderScale.x << " x " << renderScale.y << "). File holds the full-size images, "
           << "and was not changed.";

        return ss.str();
    }
    // The format comes from File (its extension, or the params that the plug-in guessed from it, e.g. WriteFFmpeg's
    // Format and Codec), and so does the choice between an image file and a movie (isImageFile()): the proxy must be
    // a file of the same kind.
    if (extension(proxy) != extension(filename)) {
        return string("Proxy File \"") + proxy + "\" must have the extension of File \"" + filename + "\", which gives the format of both.";
    }
    if (sameFileUtf8(proxy, filename)) {
        return string("Proxy File \"") + proxy + "\" is File: set Proxy File to another file, so that the renders at a reduced scale do not write over the full-size images.";
    }
    *file = proxy;

    return string();
}

string
GenericWriterPlugin::outputFileOrFail(const string& filename,
                                      double time,
                                      const OfxPointD& renderScale)
{
    string file;
    const string error = outputFile(filename, time, renderScale, &file);
    if (!error.empty()) {
        persistentErrorAndThrow(*this, error);
    }

    return file;
}

namespace {
// Whether a writer that fails with status posts a persistent error with it (#527): kOfxStatFailed ("plugin to post
// message", ofxImageEffect.h; persistentErrorAndThrow()), or kOfxStatErrMemory (WritePNG posts "not enough memory")
bool
hasPersistentError(OfxStatus status)
{
    return (status == kOfxStatFailed) || (status == kOfxStatErrMemory);
}
} // namespace

PixelComponentEnum
GenericWriterPlugin::outputComponentsOption(int index) const
{
    assert( !_outputComponentsTable.empty() );
    if ( (index < 0) || ( index >= static_cast<int>( _outputComponentsTable.size() ) ) ) {
        return _outputComponentsTable.back(); // (the default option)
    }

    return _outputComponentsTable[index];
}

void
GenericWriterPlugin::checkChoiceParams(std::optional<double> time)
{
    checkChoiceValue(*this, *_outputFormatType, _outputFormatType->getValue());
    if (time) {
        checkChoiceValue(*this, *_premult, _premult->getValueAtTime(*time)); // (renderFile())
    }
    // (a hidden Output Components, e.g. WriteFFmpeg's, selects nothing: getClipPreferences() ignores it)
    if ( !_outputComponents->getIsSecret() ) {
        checkChoiceValue(*this, *_outputComponents, _outputComponents->getValue());
    }
}

void
GenericWriterPlugin::render(const RenderArguments& args)
{
    // An image file is written by this render: if the render fails (e.g. the disk is full) or is aborted, remove the
    // file that the plug-in left, because with "Overwrite" unchecked the next render would take it for a written frame
    // and skip it (renderFile(), getRegionsOfInterest()) (#251). An aborted render may return without an error after
    // writing part of the file (e.g. the first view of a multi-part file, in renderFile()): its file is never known to
    // be complete. Only remove a file that this render created or modified: a render that fails before the plug-in
    // writes the file, e.g. on a parameter error, leaves the previous file as it is. An exception has destroyed the
    // locals of renderFile() first, so the plug-in has closed the file (MS Windows can't remove an open file).
    // A movie (!isImageFile()) is opened by beginEncode() and holds all the frames: it is kept, since the frames
    // written before the error may still be played.
    // Thread safety: the stamps are locals, and nothing is shared with the renders of other frames on other threads
    // but the file system. Two concurrent renders of the same file (a file name without a frame number) already race
    // in the writers, which remove and create it; if one fails, it may then remove the file of the other one.
    string filename;
    _fileParam->getValueAtTime(args.time, filename);
    // The file that this render writes: File, or Proxy File at a render scale other than 1 (Natron#2413)
    string written;
    const string writtenError = outputFile(filename, args.time, args.renderScale, &written);
    // A render that writes no file (it passes an input view through, renderFile()) leaves the file as it is: it does
    // not remove it after a failure or an abort, nor change its mode, since the render of the view that writes it may
    // run at the same time, with the same file name (#757).
    if (passThroughView(args.renderView)) {
        try {
            renderFile(args, writtenError.empty() ? written : filename);
        } catch (const OFX::Exception::Suite& e) {
            if (hasPersistentError(e.status())) {
                _errorPending = true;
            }
            throw;
        }

        return;
    }
    // An interactive render at a render scale other than 1 fails if it would write the file, before anything is
    // written: it leaves the file as it is, and does not mark an active movie render as failed. The renders that write
    // no file at any scale do not fail: a view that is passed through (above), and an existing image file that
    // "Overwrite" unchecked keeps (renderFile()), since a host can't take a file for one that this render wrote.
    if (isReducedInteractiveRender(args.interactiveRenderStatus, args.renderScale) && !(writtenError.empty() && keepsExistingFile(written))) {
        _errorPending = true;
        checkRenderScale(args.renderScale); // (the message of a scale that the writer never renders comes first)
        reducedInteractiveRenderError(*this, args.renderScale);
    }
    // A render at a render scale other than 1 without a Proxy File that it can write fails before anything is written:
    // File keeps the full-size images.
    if (!writtenError.empty()) {
        _errorPending = true;
        checkRenderScale(args.renderScale);
        persistentErrorAndThrow(*this, writtenError);
    }
    filename = written;
    const bool movie = !isImageFile(extension(filename));
    FileStamp before;
    if (movie) {
        _sequenceRenderRan = true;
    } else {
        before = fileStamp(filename);
    }
    // after a failed or aborted render: the sequence render of a movie failed; an image file is removed if this render
    // changed it (nothing better to do if that fails: the render failed anyway)
    auto onFailure = [&]() {
        if (movie) {
            _sequenceRenderFailed = true;

            return;
        }
        const FileStamp after = fileStamp(filename);
        if (after.exists && (after != before)) {
            (void)remove_utf8(filename.c_str());
        }
    };
    try {
        renderFile(args, filename);
    } catch (const OFX::Exception::Suite& e) {
        if (hasPersistentError(e.status())) {
            _errorPending = true;
        }
        onFailure();
        throw;
    } catch (...) {
        onFailure();
        throw;
    }
    if (abort()) {
        onFailure();
    } else if (!movie) {
        removeWritePermissionOfAll(filename, before);
    }
}

void
GenericWriterPlugin::renderFile(const RenderArguments& args,
                                const string& filename)
{
    const double time = args.time;

    // A reversed render window (x1 > x2 or y1 > y2) can only come from a host bug: the buffer sizes below would be
    // negative, and the encoder would get bounds of a negative size (#545, see renderWindowInBounds()). Only the order
    // is checked: a window larger than the input is valid (the writer writes black out of the input).
    if ((args.renderWindow.x1 > args.renderWindow.x2) || (args.renderWindow.y1 > args.renderWindow.y2)) {
        persistentErrorAndThrow(*this, "The render window is reversed (x1 > x2 or y1 > y2).");
    }
    checkRenderScale(args.renderScale);

    if (!_inputClip) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    {
        string ext = extension(filename);
        if (!checkExtension(ext)) {
            persistentErrorAndThrow(*this, string("Unsupported file extension: ") + ext);
        }
    }
    checkChoiceParams(time);

    // If "Overwrite" is not checked, and the image file already exists, render does nothing (and outputs a black
    // image). A movie: beginSequenceRender failed instead (#470).
    if (keepsExistingFile(filename)) {
        if (_outputClip && _outputClip->isConnected()) {
            std::unique_ptr<Image> dstImg(_outputClip->fetchImage(time));
            // fill output with black
            fillBlack(*this, args.renderWindow, args.renderScale, dstImg.get());
        }
        // nothing else to do!

        return;
    }

    double pixelAspectRatio;
    getOutputRoD(time, args.renderView, 0, &pixelAspectRatio);

    /// This is automatically the same generally as inputClip premultiplication but can differ is the user changed it.
    const PreMultiplicationEnum userPremult = ofxsChoiceToEnum(_premult->getValueAtTime(time), eImageUnPreMultiplied).value_or(eImagePreMultiplied); // (checked above)

    /// This is what the plug-in expects to be passed to the encode function.
    PreMultiplicationEnum pluginExpectedPremult = getExpectedInputPremultiplication();

    /// This is the mapping of destination channels onto source channels if packing happens
    vector<int> packingMapping;
    bool allCheckboxHidden;
    getPackingOptions(&allCheckboxHidden, &packingMapping);

    const bool doAnyPacking = args.planes.size() == 1 && !allCheckboxHidden;

    // Packing is required if channels are not contiguous, e.g: the user unchecked G but left R,B,A checked
    bool packingContiguous = true;

    if (doAnyPacking) {
        PixelComponentEnum clipComps = _inputClip->getPixelComponents();

        if (packingMapping.empty()) {
            persistentErrorAndThrow(*this, "Nothing to render: At least 1 channel checkbox must be checked");
        }
        if ((clipComps == ePixelComponentAlpha) && (packingMapping.size() != 1)) {
            persistentErrorAndThrow(*this, "Output Components selected is Alpha: select only one single channel checkbox");
        }

        if ((packingMapping.size() == 1) && !_supportsAlpha) {
            if (_supportsXY) {
                packingMapping.push_back(-1);
            } else if (_supportsRGB) {
                for (int i = 0; i < 2; ++i) {
                    packingMapping.push_back(-1);
                }
            } else if (_supportsRGBA) {
                for (int i = 0; i < 3; ++i) {
                    packingMapping.push_back(-1);
                }
            } else {
                persistentErrorAndThrow(*this, "Plug-in does not know how to render single-channel images");
            }
        } else if ((packingMapping.size() == 2) && !_supportsXY) {
            if (_supportsRGB) {
                packingMapping.push_back(-1);
            } else if (_supportsRGBA) {
                for (int i = 0; i < 2; ++i) {
                    packingMapping.push_back(-1);
                }
            } else {
                persistentErrorAndThrow(*this, "Plug-in does not know how to render 2-channel images");
            }
        } else if ((packingMapping.size() == 3) && !_supportsRGB) {
            if (_supportsRGBA) {
                packingMapping.push_back(-1);
            } else {
                persistentErrorAndThrow(*this, "Plug-in does not know how to render 3-channel images");
            }
        } else if ((packingMapping.size() == 4) && !_supportsRGBA) {
            persistentErrorAndThrow(*this, "Plug-in does not know how to render 4-channel images");
        }
        int prevChannel = -1;
        for (std::size_t i = 0; i < packingMapping.size(); ++i) {
            if (i > 0) {
                if (packingMapping[i] != prevChannel + 1) {
                    packingContiguous = false;
                    break;
                }
            }
            prevChannel = packingMapping[i];
        }
    }
    // Whether fetchPlaneConvertAndCopy() packs the selected channels (see packingIsIdentity there): the
    // multi-part paths must then tell beginEncodeParts() that the data holds the selected channels only (#90).
    bool packingRequired = false;
    if (doAnyPacking) {
        const string& plane = args.planes.front();
        const int planeNComps = (plane == kFnOfxImagePlaneColour) ? _inputClip->getPixelComponentCount()
                                                                    : MultiPlane::ImagePlaneDesc::mapOFXPlaneStringToPlane(plane).getNumComponents();
        packingRequired = !(packingContiguous && ((int)packingMapping.size() == planeNComps) && ((packingMapping[0] == 0) || (planeNComps == 1)));
    }

    // The following (commented out) code is not fully-safe, because the same instance may be have
    // two threads running on the same area of the same frame, and the apply()
    // calls both read and write dstImg.
    // This results in colorspace conversion being applied several times.
    //
    // if (dstImg.get()) {
    //// do the color-space conversion on dstImg
    // getImageData(dstImg.get(), &pixelData, &bounds, &pixelComponents, &rowBytes);
    //_ocio->apply(time, args.renderWindow, pixelData, bounds, pixelComponents, rowBytes);
    // encode(filename, time, pixelData, bounds, pixelComponents, rowBytes);
    // }
    //
    //  The only viable solution (below) is to do the conversion in a temporary space,
    //  and finally copy the result.
    //

#ifdef OFX_IO_USING_OCIO
    bool isOCIOIdentity = _ocio->isIdentity(time);
#else
    bool isOCIOIdentity = true;
#endif

    // The host required that we render all views into 1 file. This is for now only supported by EXR.

    bool doDefaultView = false;
    map<int, string> viewNames;
    const int viewToRender = getViewToRender();

    // The renders that write no file pass an input view through (getFrameViewsNeeded() asks for it)
    if (const std::optional<int> inputView = passThroughView(args.renderView)) {
        OfxRectD inputBounds;
        Coords::toCanonical(args.renderWindow, args.renderScale, _inputClip->getPixelAspectRatio(), &inputBounds);
        for (const string& plane : args.planes) {
            const std::unique_ptr<const Image> srcImg(_inputClip->fetchImagePlane(time, *inputView, plane.c_str(), inputBounds));
            if (abort() || !copyInputToOutput(srcImg.get(), plane, args.renderView, time, args.renderWindow, args.renderScale)) {
                return;
            }
        }

        return;
    }

    // A movie holds frames of the size that beginEncode() opened it with, the output RoD at the render scale of its
    // sequence render: a frame at another scale would not fit it.
    if (!isImageFile(extension(filename))) {
        bool active;
        SequenceArgs activeArgs {};
        {
            IOAutoMutex lock(_sequenceArgsMutex);
            active = _sequenceRenderActive;
            activeArgs = _activeArgs;
        }
        if (active && ((activeArgs.renderScaleX != args.renderScale.x) || (activeArgs.renderScaleY != args.renderScale.y))) {
            stringstream ss;
            ss << "The frame is rendered at a render scale of " << args.renderScale.x << " x " << args.renderScale.y
               << ", but the movie was opened at " << activeArgs.renderScaleX << " x " << activeArgs.renderScaleY
               << " by the start of the sequence render: a movie is written at a single render scale.";
            persistentErrorAndThrow(*this, ss.str());
        }
    }

    if (viewToRender == kGenericWriterViewAll) {
        int nViews = getViewCount();
        for (int v = 0; v < nViews; ++v) {
            string view = getViewName(v);
            viewNames[v] = view;
        }
    } else if (viewToRender == kGenericWriterViewDefault) {
        doDefaultView = true;
    } else {
        // (the selected view, which is being rendered)
        viewNames[viewToRender] = getViewName(viewToRender);
    }

    if (viewNames.empty() || doDefaultView) {
        string view;
        if (gHostIsMultiView) {
            view = getViewName(args.renderView);
        } else {
            view = "Main";
        }
        viewNames[args.renderView] = view;
    }
    assert(!viewNames.empty());

    // The window of each view. args.renderWindow is that of the render view, but in "All" mode the render of view 0
    // writes every view, and the RoD of a view (with Clip To RoD, the RoD of its input) is that of the view: "get the
    // rod on the given clip at the given time for the given view" (the plane suite V2, clipGetRegionOfDefinition in
    // nuke/fnOfxExtensions.h; without it, Clip::getRegionOfDefinition(t, view) gives the RoD of the clip, the same for
    // every view). A part per view holds the window of its view, and a part that holds all the views the union of
    // their windows (#593). A view with an empty or infinite RoD gets the render window, as before.
    map<int, OfxRectI> viewWindows;
    OfxRectI allViewsWindow = args.renderWindow;
    for (map<int, string>::const_iterator view = viewNames.begin(); view != viewNames.end(); ++view) {
        OfxRectI window = args.renderWindow;
        if (view->first != args.renderView) {
            OfxRectD rod;
            getOutputRoD(time, view->first, &rod, 0);
            OfxRectI rodPixel;
            Coords::toPixelEnclosing(rod, args.renderScale, pixelAspectRatio, &rodPixel);
            if (!Coords::rectIsEmpty(rodPixel) && !Coords::rectIsInfinite(rod)) {
                window = rodPixel;
            }
        }
        viewWindows[view->first] = window;
        Coords::rectBoundingBox(allViewsWindow, window, &allViewsWindow);
    }

    // This controls how we split into parts
    LayerViewsPartsEnum partsSplit = getPartsSplittingPreference();

    bool alphaOK = supportsAlpha(filename);
    if ((viewNames.size() == 1) && (args.planes.size() == 1)) {
        // Regular case, just do a simple part
        int viewIndex = viewNames.begin()->first;
        InputImagesHolder dataHolder; // owns srcImg and the temporary buffers
        const Image* srcImg; // owned by dataHolder, no need to delete
        ImageData data;
        // NOTE: failIfNoSrcImg=true causes the writer to fail if the src RoD is empty, see https://github.com/MrKepzie/Natron/issues/1617
        fetchPlaneConvertAndCopy(args.planes.front(), /*failIfNoSrcImg=*/false, viewIndex, args.renderView, time, args.renderWindow, args.renderScale, args.fieldToRender, pluginExpectedPremult, userPremult, isOCIOIdentity, doAnyPacking, packingContiguous, packingMapping, alphaOK, &dataHolder, &data.bounds, &srcImg, &data.srcPixelData, &data.rowBytes, &data.pixelComponents, &data.pixelComponentsCount);

        int dstNComps = doAnyPacking ? packingMapping.size() : data.pixelComponentsCount;
        int dstNCompsStartIndex = 0; // fetchPlaneConvertAndCopy() packed the selected channels at the start of each pixel (#90)

        if (!data.srcPixelData) {
            // The input image could not be fetched, e.g. because the render window does not
            // intersect the input RoD (a Crop outside of the output format, see
            // https://github.com/NatronGitHub/openfx-io/issues/79). The OFX spec says that in
            // this case "the plugin should continue operation, but assume the image was
            // black and transparent": encode a black image the size of the render window,
            // instead of passing a NULL pointer and an uninitialized rowBytes to encode().
            // This applies whatever the input RoD is: hosts also return kOfxStatFailed for a time outside of the
            // input's frame range, or for a gap in a timeline, while the RoD is that of the project. (When an
            // upstream node fails, Natron gives an empty RoD.) But don't write over a file if the render was
            // aborted.
            if (abort()) {
                return;
            }
            const string& plane = args.planes.front();
            if (doAnyPacking) {
                dstNComps = (int)packingMapping.size();
            } else if (plane == kFnOfxImagePlaneColour) {
                dstNComps = _inputClip->getPixelComponentCount();
            } else {
                dstNComps = MultiPlane::ImagePlaneDesc::mapOFXPlaneStringToPlane(plane).getNumComponents();
            }
            dstNCompsStartIndex = 0;
            if ((dstNComps < 1) || (dstNComps > 4)) {
                persistentErrorAndThrow(*this, "Input image could not be fetched");
            }
            data.bounds = args.renderWindow;
            data.pixelComponentsCount = dstNComps;
            data.rowBytes = packedRowBytes(args.renderWindow, dstNComps);
            data.srcPixelData = allocatePacked(&dataHolder, args.renderWindow, data.rowBytes);
            std::memset(data.srcPixelData, 0, (size_t)(args.renderWindow.y2 - args.renderWindow.y1) * (size_t)data.rowBytes);

            // the writer is a no-op: the output image is black too
            if (!copyInputToOutput(nullptr, plane, args.renderView, time, args.renderWindow, args.renderScale)) {
                return;
            }
        }

        // don't write over the file if the render was aborted meanwhile (e.g. while fetching the images)
        if (abort()) {
            return;
        }
        // a file that holds a single view (a movie) only encodes the view of the sequence render, whatever the
        // order of the renders (#116, #129)
        if (encodesSequenceViewOnly() && (viewIndex != _sequenceView)) {
            return;
        }
        encode(filename, time, viewNames.begin()->second, data.srcPixelData, args.renderWindow, args.renderScale, pixelAspectRatio, data.pixelComponentsCount, dstNCompsStartIndex, dstNComps, data.rowBytes);
    } else {
        /*
           Use the beginEncodeParts/encodePart/endEncodeParts API when there are multiple views/planes to render
           Note that the number of times that we call encodePart depends on the LayerViewsPartsEnum value
         */
        assert(gHostIsMultiPlanar);
        EncodePlanesLocalData_RAII encodeData(this);

        // The planes of a view (in the multi-part paths). For the first view (firstViewLayouts null), those of args.planes
        // that the host gives: beginEncodeParts() declares the parts and channels of the file from them
        // (planeLayouts()). A later view fetches the same planes (firstViewLayouts): one that it lacks (the host gives no
        // image of it) is black, with the components it had in the first view, so that the planes after it keep
        // their parts and channels (#680: it was skipped, and the next plane was written into its part, past the end
        // of its buffer if the part had more channels, and the last part was not written); one that has other
        // components fails the render. A plane that the view of the render lacks is black in the output too, as in
        // the single-part path. When the render is aborted, it returns the planes fetched so far: the caller checks
        // abort().
        const auto fetchViewPlanes = [&](int view, const OfxRectI& viewWindow, InputImagesHolder* dataHolder, const vector<PlaneLayout>* firstViewLayouts) {
            vector<ImageData> datas;
            const std::list<string> planesToFetch = firstViewLayouts ? planeNames(*firstViewLayouts) : args.planes;
            for (std::list<string>::const_iterator plane = planesToFetch.begin(); plane != planesToFetch.end(); ++plane) {
                const Image* srcImg = nullptr; // owned by dataHolder, no need to delete
                ImageData data {};
                data.plane = *plane;
                fetchPlaneConvertAndCopy(*plane, /*failIfNoSrcImg=*/false, view, args.renderView, time, viewWindow, args.renderScale, args.fieldToRender, pluginExpectedPremult, userPremult, isOCIOIdentity, doAnyPacking, packingContiguous, packingMapping, alphaOK, dataHolder, &data.bounds, &srcImg, &data.srcPixelData, &data.rowBytes, &data.pixelComponents, &data.pixelComponentsCount);
                if (!data.srcPixelData) {
                    if (abort()) { // (no image because the host is aborting the render)
                        return datas;
                    }
                    if ((view == args.renderView) && !copyInputToOutput(nullptr, *plane, view, time, args.renderWindow, args.renderScale)) {
                        return datas;
                    }
                    if (!firstViewLayouts) {
                        continue;
                    }
                    const PlaneLayout& layout = (*firstViewLayouts)[datas.size()];
                    data.pixelComponents = layout.components;
                    data.pixelComponentsCount = layout.componentCount;
                    data.bounds = viewWindow;
                    data.rowBytes = packedRowBytes(viewWindow, data.pixelComponentsCount);
                    data.srcPixelData = allocatePacked(dataHolder, viewWindow, data.rowBytes);
                    std::memset(data.srcPixelData, 0, (size_t)(viewWindow.y2 - viewWindow.y1) * (size_t)data.rowBytes);
                } else if (firstViewLayouts && (data.pixelComponentsCount != (*firstViewLayouts)[datas.size()].componentCount)) {
                    stringstream ss;
                    ss << "The layer " << planeLabel(*plane, _inputClip->getPixelComponentCount()) << " of the view " << viewNames.at(view) << " has " << data.pixelComponentsCount
                       << " channels, and " << (*firstViewLayouts)[datas.size()].componentCount << " in the view " << viewNames.begin()->second;
                    persistentErrorAndThrow(*this, ss.str());
                }
                assert(data.pixelComponentsCount != 0 && data.pixelComponents != ePixelComponentNone);
                datas.push_back(data);
            }

            return datas;
        };

        if ((partsSplit == eLayerViewsSplitViews) && (args.planes.size() == 1)) {
            /*
               Splitting views but only a single layer per view is equivalent to split views/layers: code path is shorter in later case
             */
            partsSplit = eLayerViewsSplitViewsLayers;
        }

        switch (partsSplit) {
        case eLayerViewsSinglePart: {
            /*
               We have to aggregate all views/layers into a single buffer and write it all at once.
             */
            int nChannels = 0;
            InputImagesHolder dataHolder; // owns all srcImg and the temporary buffers
            std::list<ImageData> planesData;
            vector<PlaneLayout> layouts; // (the planes of the first view)

            for (map<int, string>::const_iterator view = viewNames.begin(); view != viewNames.end(); ++view) {
                const bool firstView = (view == viewNames.begin());
                const vector<ImageData> datas = fetchViewPlanes(view->first, viewWindows.at(view->first), &dataHolder, firstView ? nullptr : &layouts);
                if (abort()) { // not an error: the host is aborting the render
                    return;
                }
                if (firstView) {
                    layouts = planeLayouts(datas);
                }
                for (const ImageData& data : datas) {
                    planesData.push_back(data);
                    int dstNComps = doAnyPacking ? packingMapping.size() : data.pixelComponentsCount;
                    nChannels += dstNComps;
                } // for each plane
            } // for each view
            if (nChannels == 0) {
                if (abort()) { // not an error: the host is aborting the render
                    return;
                }
                persistentErrorAndThrow(*this, "Failed to fetch input layers");
            }
            const int tmpRowBytes = packedRowBytes(allViewsWindow, nChannels);
            float* tmpMemPtr = allocatePacked(&dataHolder, allViewsWindow, tmpRowBytes);

            /// Set to 0 everywhere since the render window might be bigger than the src img bounds
            std::memset(tmpMemPtr, 0, (size_t)(allViewsWindow.y2 - allViewsWindow.y1) * (size_t)tmpRowBytes);

            int interleaveIndex = 0;
            for (std::list<ImageData>::iterator it = planesData.begin(); it != planesData.end(); ++it) {
                assert(interleaveIndex < nChannels);

                int dstNComps = doAnyPacking ? packingMapping.size() : it->pixelComponentsCount;
                int dstNCompsStartIndex = 0; // fetchPlaneConvertAndCopy() packed the selected channels at the start of each pixel (#90)
                OfxRectI intersection;
                if (Coords::rectIntersection(allViewsWindow, it->bounds, &intersection)) {
                    assert((/*dstPixelComponentStartIndex=*/interleaveIndex + /*desiredSrcNComps=*/dstNComps) <= /*dstPixelComponentCount=*/nChannels);
                    interleavePixelBuffers(intersection,
                                           args.renderScale,
                                           it->srcPixelData,
                                           it->bounds,
                                           it->pixelComponents,
                                           it->pixelComponentsCount,
                                           dstNCompsStartIndex, // srcNCompsStartIndex
                                           dstNComps, // desiredSrcNComps
                                           eBitDepthFloat,
                                           it->rowBytes,
                                           allViewsWindow, // dstBounds
                                           ePixelComponentNone, // dstPixelComponents
                                           interleaveIndex, // dstPixelComponentStartIndex
                                           nChannels, // dstPixelComponentCount
                                           tmpRowBytes, // dstRowBytes
                                           tmpMemPtr); // dstPixelData
                }
                interleaveIndex += dstNComps;
            }

            if (abort()) { // don't write over the file if the render was aborted
                return;
            }
            // (the part holds every view in the union of their windows)
            map<int, OfxRectI> allViewsWindows;
            for (map<int, string>::const_iterator view = viewNames.begin(); view != viewNames.end(); ++view) {
                allViewsWindows[view->first] = allViewsWindow;
            }
            beginEncodeParts(encodeData.getData(), filename, time, args.renderScale, pixelAspectRatio, partsSplit, viewNames, planeNames(layouts), packingRequired, packingMapping, allViewsWindows);
            encodePart(encodeData.getData(), filename, tmpMemPtr, nChannels, 0, tmpRowBytes);

            break;
        }
        case eLayerViewsSplitViews: {
            /*
               Write each view into a single part but aggregate all layers for each view
             */
            vector<PlaneLayout> layouts; // (the planes of the first view)
            int partIndex = 0;
            for (map<int, string>::const_iterator view = viewNames.begin(); view != viewNames.end(); ++view) {
                const OfxRectI& viewWindow = viewWindows.at(view->first);
                int nChannels = 0;
                InputImagesHolder dataHolder; // owns all srcImg and the temporary buffers

                const bool firstView = (view == viewNames.begin());
                const vector<ImageData> datas = fetchViewPlanes(view->first, viewWindow, &dataHolder, firstView ? nullptr : &layouts);
                if (abort()) { // not an error: the host is aborting the render
                    return;
                }
                if (firstView) {
                    layouts = planeLayouts(datas);
                }
                std::list<ImageData> planesData;
                for (const ImageData& data : datas) {
                    planesData.push_back(data);

                    int dstNComps = doAnyPacking ? packingMapping.size() : data.pixelComponentsCount;
                    nChannels += dstNComps;
                }
                if (nChannels == 0) {
                    if (abort()) { // not an error: the host is aborting the render
                        return;
                    }
                    persistentErrorAndThrow(*this, "Failed to fetch input layers");
                }
                const int tmpRowBytes = packedRowBytes(viewWindow, nChannels);
                float* tmpMemPtr = allocatePacked(&dataHolder, viewWindow, tmpRowBytes);

                /// Set to 0 everywhere since the render window might be bigger than the src img bounds
                std::memset(tmpMemPtr, 0, (size_t)(viewWindow.y2 - viewWindow.y1) * (size_t)tmpRowBytes);

                int interleaveIndex = 0;
                for (std::list<ImageData>::iterator it = planesData.begin(); it != planesData.end(); ++it) {
                    assert(interleaveIndex < nChannels);

                    OfxRectI intersection;
                    int dstNComps = doAnyPacking ? packingMapping.size() : it->pixelComponentsCount;
                    int dstNCompsStartIndex = 0; // fetchPlaneConvertAndCopy() packed the selected channels at the start of each pixel (#90)
                    if (Coords::rectIntersection(viewWindow, it->bounds, &intersection)) {
                        assert((/*dstPixelComponentStartIndex=*/interleaveIndex + /*desiredSrcNComps=*/dstNComps) <= /*dstPixelComponentCount=*/nChannels);
                        interleavePixelBuffers(intersection,
                                               args.renderScale,
                                               it->srcPixelData,
                                               it->bounds,
                                               it->pixelComponents,
                                               it->pixelComponentsCount,
                                               dstNCompsStartIndex, // srcNCompsStartIndex
                                               dstNComps, // desiredSrcNComps
                                               eBitDepthFloat,
                                               it->rowBytes,
                                               viewWindow,
                                               ePixelComponentNone, // dstPixelComponents
                                               interleaveIndex, // dstPixelComponentStartIndex
                                               nChannels, // dstPixelComponentCount
                                               tmpRowBytes,
                                               tmpMemPtr);
                    }
                    interleaveIndex += dstNComps;
                }

                if (abort()) { // don't write over the file if the render was aborted
                    return;
                }
                if (firstView) {
                    beginEncodeParts(encodeData.getData(), filename, time, args.renderScale, pixelAspectRatio, partsSplit, viewNames, planeNames(layouts), packingRequired, packingMapping, viewWindows);
                }

                encodePart(encodeData.getData(), filename, tmpMemPtr, nChannels, partIndex, tmpRowBytes);

                ++partIndex;
            } // for each view

            break;
        }
        case eLayerViewsSplitViewsLayers: {
            /*
               Write each layer of each view in an independent part
             */
            vector<PlaneLayout> layouts; // (the planes of the first view)
            // (part viewIndex * layouts.size() + planeIndex, in the order of beginEncodeParts())
            int partIndex = 0;
            for (map<int, string>::const_iterator view = viewNames.begin(); view != viewNames.end(); ++view) {
                const OfxRectI& viewWindow = viewWindows.at(view->first);
                InputImagesHolder dataHolder; // owns all srcImg and the temporary buffers
                const bool firstView = (view == viewNames.begin());
                const vector<ImageData> datas = fetchViewPlanes(view->first, viewWindow, &dataHolder, firstView ? nullptr : &layouts);

                if (abort()) { // don't write over the file if the render was aborted
                    return;
                }
                if (firstView) {
                    layouts = planeLayouts(datas);
                    beginEncodeParts(encodeData.getData(), filename, time, args.renderScale, pixelAspectRatio, partsSplit, viewNames, planeNames(layouts), packingRequired, packingMapping, viewWindows);
                }
                for (vector<ImageData>::const_iterator it = datas.begin(); it != datas.end(); ++it) {
                    if (abort()) {
                        return;
                    }
                    encodePart(encodeData.getData(), filename, it->srcPixelData, it->pixelComponentsCount, partIndex, it->rowBytes);
                    ++partIndex;
                }
            } // for each view

            break;
        }
        } // switch
        ;

        endEncodeParts(encodeData.getData());
    }

    clearPersistentMessage();
    _errorPending = false;
} // GenericWriterPlugin::renderFile

bool
GenericWriterPlugin::existsWithoutOverwrite(const string& filename) const
{
    // getValue(): the param does not animate (setAnimates(false)), and the time of beginSequenceRender may be anything
    // (e.g. NaN). exists_utf8(), not fopen(): a file that can not be read exists too, and the writers remove an
    // existing file.
    return !_overwrite->getValue() && OFX::exists_utf8(filename.c_str());
}

bool
GenericWriterPlugin::keepsExistingFile(const string& filename) const
{
    // a movie: beginSequenceRender fails if it exists and "Overwrite" is unchecked, and otherwise beginEncode() created
    // the file, which this render writes (#470)
    return isImageFile(extension(filename)) && existsWithoutOverwrite(filename);
}

class PackPixelsProcessorBase
    : public PixelProcessorFilterBase {
protected:
    vector<int> _mapping;

public:
    PackPixelsProcessorBase(ImageEffect& instance)
        : PixelProcessorFilterBase(instance)
        , _mapping()
    {
    }

    void setMapping(const vector<int>& mapping)
    {
        _mapping = mapping;
    }
};

template <typename PIX, int maxValue, int srcNComps>
class PackPixelsProcessor
    : public PackPixelsProcessorBase {
public:
    PackPixelsProcessor(ImageEffect& instance)
        : PackPixelsProcessorBase(instance)
    {
    }

    virtual void multiThreadProcessImages(const OfxRectI& procWindow, const OfxPointD& rs) OVERRIDE FINAL
    {
        unused(rs);
        assert(rs.x == 1. && rs.y == 1.);
        assert(_srcBounds.x1 < _srcBounds.x2 && _srcBounds.y1 < _srcBounds.y2);
        assert((int)_mapping.size() == _dstPixelComponentCount);

        PIX* dstPix = (PIX*)getDstPixelAddress(procWindow.x1, procWindow.y1);
        assert(dstPix);

        const PIX* srcPix = (const PIX*)getSrcPixelAddress(procWindow.x1, procWindow.y1);
        assert(srcPix);

        const int srcRowElements = _srcRowBytes / (int)sizeof(PIX); // (signed: rowBytes may be negative)
        const int dstRowElements = _dstRowBytes / (int)sizeof(PIX);
        const int procWidth = procWindow.x2 - procWindow.x1;

        for (int y = procWindow.y1; y < procWindow.y2; ++y,
                 srcPix += (srcRowElements - procWidth * srcNComps), // Move to next row and subtract what was done on last iteration
                                                       dstPix += (dstRowElements - procWidth * _dstPixelComponentCount)) {
            if ((y % 100 == 0) && _effect.abort()) {
                // check for abort only every 100 lines
                break;
            }

            for (int x = procWindow.x1; x < procWindow.x2; ++x,
                     srcPix += srcNComps,
                     dstPix += _dstPixelComponentCount) {
                assert(srcPix == ((const PIX*)getSrcPixelAddress(x, y)));
                for (int c = 0; c < _dstPixelComponentCount; ++c) {
                    int srcCol = _mapping[c];
                    if (srcCol == -1) {
                        dstPix[c] = c != 3 ? 0 : maxValue;
                    } else {
                        if (srcCol < srcNComps) {
                            dstPix[c] = srcPix[srcCol];
                        } else {
                            if (srcNComps == 1) {
                                dstPix[c] = *srcPix;
                            } else {
                                // a channel that the source doesn't have: a missing alpha (srcCol 3) is opaque,
                                // other missing channels are black (#90)
                                dstPix[c] = srcCol != 3 ? 0 : maxValue;
                            }
                        }
                    }
                }
            }
        }
    }
};

template <typename PIX, int maxValue>
void
packPixelBufferForDepth(ImageEffect* instance,
                        const OfxRectI& renderWindow,
                        const OfxPointD& renderScale,
                        const void* srcPixelData,
                        const OfxRectI& bounds,
                        BitDepthEnum bitDepth,
                        int srcRowBytes,
                        PixelComponentEnum srcPixelComponents,
                        const vector<int>& channelsMapping,
                        int dstRowBytes,
                        void* dstPixelData)
{
    assert(channelsMapping.size() <= 4);
    std::unique_ptr<PackPixelsProcessorBase> p;
    int srcNComps = 0;
    switch (srcPixelComponents) {
    case ePixelComponentAlpha:
        p.reset(new PackPixelsProcessor<PIX, maxValue, 1>(*instance));
        srcNComps = 1;
        break;
    case ePixelComponentXY:
        p.reset(new PackPixelsProcessor<PIX, maxValue, 2>(*instance));
        srcNComps = 2;
        break;
    case ePixelComponentRGB:
        p.reset(new PackPixelsProcessor<PIX, maxValue, 3>(*instance));
        srcNComps = 3;
        break;
    case ePixelComponentRGBA:
        p.reset(new PackPixelsProcessor<PIX, maxValue, 4>(*instance));
        srcNComps = 4;
        break;
    default:
        // Unsupported components: GenericWriter passes 1 to 4 components
        assert(false);
        persistentErrorAndThrow(*instance, "unsupported pixel format");
    };

    p->setSrcImg(srcPixelData, bounds, srcPixelComponents, srcNComps, bitDepth, srcRowBytes, 0);
    p->setDstImg(dstPixelData, bounds, srcPixelComponents /*this argument is meaningless*/, channelsMapping.size(), bitDepth, dstRowBytes);
    p->setRenderWindow(renderWindow, renderScale);

    p->setMapping(channelsMapping);

    p->process();
}

void
GenericWriterPlugin::packPixelBuffer(const OfxRectI& renderWindow,
                                     const OfxPointD& renderScale,
                                     const void* srcPixelData,
                                     const OfxRectI& bounds,
                                     BitDepthEnum bitDepth,
                                     int srcRowBytes,
                                     PixelComponentEnum srcPixelComponents,
                                     const vector<int>& channelsMapping, // maps dst channels to input channels
                                     int dstRowBytes,
                                     void* dstPixelData)
{
    assert(renderWindow.x1 >= bounds.x1 && renderWindow.x2 <= bounds.x2 && renderWindow.y1 >= bounds.y1 && renderWindow.y2 <= bounds.y2);
    switch (bitDepth) {
    case eBitDepthFloat:
        packPixelBufferForDepth<float, 1>(this, renderWindow, renderScale, (const float*)srcPixelData, bounds, bitDepth, srcRowBytes, srcPixelComponents, channelsMapping, dstRowBytes, (float*)dstPixelData);
        break;
    case eBitDepthUByte:
        packPixelBufferForDepth<unsigned char, 255>(this, renderWindow, renderScale, (const unsigned char*)srcPixelData, bounds, bitDepth, srcRowBytes, srcPixelComponents, channelsMapping, dstRowBytes, (unsigned char*)dstPixelData);
        break;
    case eBitDepthUShort:
        packPixelBufferForDepth<unsigned short, 65535>(this, renderWindow, renderScale, (const unsigned short*)srcPixelData, bounds, bitDepth, srcRowBytes, srcPixelComponents, channelsMapping, dstRowBytes, (unsigned short*)dstPixelData);
        break;
    default:
        // unknown pixel depth: GenericWriter passes float only
        assert(false);
        persistentErrorAndThrow(*this, "unsupported pixel format");
    }
}

class InterleaveProcessorBase
    : public PixelProcessorFilterBase {
protected:
    int _dstStartIndex;
    int _desiredSrcNComps;
    int _srcNCompsStartIndex;

public:
    InterleaveProcessorBase(ImageEffect& instance)
        : PixelProcessorFilterBase(instance)
        , _dstStartIndex(-1)
        , _desiredSrcNComps(-1)
        , _srcNCompsStartIndex(0)
    {
    }

    void setValues(int dstStartIndex,
                   int desiredSrcNComps,
                   int srcNCompsStartIndex)
    {
        _dstStartIndex = dstStartIndex;
        _desiredSrcNComps = desiredSrcNComps;
        _srcNCompsStartIndex = srcNCompsStartIndex;
    }
};

template <typename PIX, int maxValue, int srcNComps>
class InterleaveProcessor
    : public InterleaveProcessorBase {
public:
    InterleaveProcessor(ImageEffect& instance)
        : InterleaveProcessorBase(instance)
    {
    }

    virtual void multiThreadProcessImages(const OfxRectI& procWindow, const OfxPointD& rs) OVERRIDE FINAL
    {
        assert(rs.x == 1. && rs.y == 1.);
        unused(rs);
        assert(_srcBounds.x1 < _srcBounds.x2 && _srcBounds.y1 < _srcBounds.y2);
        assert(_dstStartIndex >= 0);
        assert(_dstStartIndex + _desiredSrcNComps <= _dstPixelComponentCount); // inner loop must not overrun dstPix
        PIX* dstPix = (PIX*)getDstPixelAddress(procWindow.x1, procWindow.y1);
        assert(dstPix);
        dstPix += _dstStartIndex;

        const PIX* srcPix = (const PIX*)getSrcPixelAddress(procWindow.x1, procWindow.y1);
        assert(srcPix);

        const int srcRowElements = _srcRowBytes / (int)sizeof(PIX); // (signed: rowBytes may be negative)
        const int dstRowElements = _dstRowBytes / (int)sizeof(PIX);
        const int procWidth = procWindow.x2 - procWindow.x1;

        for (int y = procWindow.y1; y < procWindow.y2; ++y,
                 srcPix += (srcRowElements - procWidth * srcNComps), // Move to next row and subtract what was done on last iteration
                                                       dstPix += (dstRowElements - procWidth * _dstPixelComponentCount)) {
            if ((y % 10 == 0) && _effect.abort()) {
                // check for abort only every 10 lines
                break;
            }

            for (int x = procWindow.x1; x < procWindow.x2; ++x,
                     srcPix += srcNComps,
                     dstPix += _dstPixelComponentCount) {
                assert(dstPix == ((PIX*)getDstPixelAddress(x, y)) + _dstStartIndex);
                assert(srcPix == ((const PIX*)getSrcPixelAddress(x, y)));

                for (int c = 0; c < _desiredSrcNComps; ++c) {
                    dstPix[c] = srcPix[c + _srcNCompsStartIndex];
                }
            }
        }
    }
};

template <typename PIX, int maxValue>
void
interleavePixelBuffersForDepth(ImageEffect* instance,
                               const OfxRectI& renderWindow,
                               const OfxPointD& renderScale,
                               const PIX* srcPixelData,
                               const OfxRectI& bounds,
                               const PixelComponentEnum srcPixelComponents,
                               const int srcPixelComponentCount,
                               const int srcNCompsStartIndex,
                               const int desiredSrcNComps,
                               const BitDepthEnum bitDepth,
                               const int srcRowBytes,
                               const OfxRectI& dstBounds,
                               const PixelComponentEnum dstPixelComponents, // ignored, may be ePixelComponentNone
                               const int dstPixelComponentStartIndex,
                               const int dstPixelComponentCount,
                               const int dstRowBytes,
                               PIX* dstPixelData)
{
    assert((dstPixelComponentStartIndex + desiredSrcNComps) <= dstPixelComponentCount);
    std::unique_ptr<InterleaveProcessorBase> p;
    switch (srcPixelComponentCount) {
    case 1:
        p.reset(new InterleaveProcessor<PIX, maxValue, 1>(*instance));
        break;
    case 2:
        p.reset(new InterleaveProcessor<PIX, maxValue, 2>(*instance));
        break;
    case 3:
        p.reset(new InterleaveProcessor<PIX, maxValue, 3>(*instance));
        break;
    case 4:
        p.reset(new InterleaveProcessor<PIX, maxValue, 4>(*instance));
        break;
    default:
        // Unsupported components: GenericWriter passes 1 to 4 components
        assert(false);
        persistentErrorAndThrow(*instance, "unsupported pixel format");
    };
    p->setSrcImg(srcPixelData, bounds, srcPixelComponents, srcPixelComponentCount, bitDepth, srcRowBytes, 0);
    p->setDstImg(dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, bitDepth, dstRowBytes);
    p->setRenderWindow(renderWindow, renderScale);
    p->setValues(dstPixelComponentStartIndex, desiredSrcNComps, srcNCompsStartIndex);

    p->process();
}

void
GenericWriterPlugin::interleavePixelBuffers(const OfxRectI& renderWindow,
                                            const OfxPointD& renderScale,
                                            const void* srcPixelData,
                                            const OfxRectI& bounds,
                                            const PixelComponentEnum srcPixelComponents,
                                            const int srcPixelComponentCount,
                                            const int srcNCompsStartIndex,
                                            const int desiredSrcNComps,
                                            const BitDepthEnum bitDepth,
                                            const int srcRowBytes,
                                            const OfxRectI& dstBounds,
                                            const PixelComponentEnum dstPixelComponents, // ignored, may be ePixelComponentNone
                                            const int dstPixelComponentStartIndex,
                                            const int dstPixelComponentCount,
                                            const int dstRowBytes,
                                            void* dstPixelData)
{
    assert((dstPixelComponentStartIndex + desiredSrcNComps) <= dstPixelComponentCount);
    assert(renderWindow.x1 >= bounds.x1 && renderWindow.x2 <= bounds.x2 && renderWindow.y1 >= bounds.y1 && renderWindow.y2 <= bounds.y2);
    assert(renderWindow.x1 >= dstBounds.x1 && renderWindow.x2 <= dstBounds.x2 && renderWindow.y1 >= dstBounds.y1 && renderWindow.y2 <= dstBounds.y2);
    switch (bitDepth) {
    case eBitDepthFloat:
        interleavePixelBuffersForDepth<float, 1>(this, renderWindow, renderScale, (const float*)srcPixelData, bounds, srcPixelComponents, srcPixelComponentCount, srcNCompsStartIndex, desiredSrcNComps, bitDepth, srcRowBytes, dstBounds, dstPixelComponents, dstPixelComponentStartIndex, dstPixelComponentCount, dstRowBytes, (float*)dstPixelData);
        break;
    case eBitDepthUByte:
        interleavePixelBuffersForDepth<unsigned char, 255>(this, renderWindow, renderScale, (const unsigned char*)srcPixelData, bounds, srcPixelComponents, srcPixelComponentCount, srcNCompsStartIndex, desiredSrcNComps, bitDepth, srcRowBytes, dstBounds, dstPixelComponents, dstPixelComponentStartIndex, dstPixelComponentCount, dstRowBytes, (unsigned char*)dstPixelData);
        break;
    case eBitDepthUShort:
        interleavePixelBuffersForDepth<unsigned short, 65535>(this, renderWindow, renderScale, (const unsigned short*)srcPixelData, bounds, srcPixelComponents, srcPixelComponentCount, srcNCompsStartIndex, desiredSrcNComps, bitDepth, srcRowBytes, dstBounds, dstPixelComponents, dstPixelComponentStartIndex, dstPixelComponentCount, dstRowBytes, (unsigned short*)dstPixelData);
        break;
    default:
        // unknown pixel depth: GenericWriter passes float only
        assert(false);
        persistentErrorAndThrow(*this, "unsupported pixel format");
    }
}

void
GenericWriterPlugin::beginSequenceRender(const BeginSequenceRenderArguments& args)
{
    // #507: a beginSequenceRender that fails while the sequence render of a movie is active (one that overlaps it, or
    // an interactive one at a render scale other than 1) may be followed by its own endSequenceRender (Natron 2.6 sends
    // none), which must not end the active render. OFX gives no id that matches an end with its begin, and the spec
    // does not say whether a host ends a rejected begin (the \post of kOfxImageEffectActionBeginSequenceRender
    // describes a successful one), so the end is matched by its arguments (see _activeArgs), whichever the host does.
    const SequenceArgs sequenceArgs { args.renderScale.x, args.renderScale.y, args.isInteractive, args.interactiveRenderStatus, args.frameRange, args.frameStep };
    bool claimed = false; // this sequence render is the active one
    try {
        checkRenderScale(args.renderScale);

        // A NaN or an infinity is no frame: refused, with its message, before File is read at the first frame (in a
        // debug build, the Support library refuses a NaN time with kOfxStatErrValue and no message, ofxsParams.cpp
        // getValueAtTime). OFX::IsNaN() and OFX::IsInfinite() test the bits, which -ffinite-math-only keeps
        // (ofxsCore.h).
        if (OFX::IsNaN(args.frameRange.min) || OFX::IsInfinite(args.frameRange.min) || OFX::IsNaN(args.frameRange.max) ||
            OFX::IsInfinite(args.frameRange.max)) {
            stringstream ss;
            ss << "The frame range " << args.frameRange.min << " to " << args.frameRange.max << " is out of the range of frame numbers";
            persistentErrorAndThrow(*this, ss.str());
        }

        // File at the first frame, as Proxy File below (outputFileOrFail()) and the renders read them (at their time:
        // the host gives each frame's file name, with its frame number), so that the two names compared are those of
        // one frame
        string filename;
        _fileParam->getValueAtTime(args.frameRange.min, filename);
        const string ext = extension(filename);
        if (!checkExtension(ext)) {
            persistentErrorAndThrow(*this, string("Unsupported file extension: ") + ext);
        }
        // An interactive sequence render of a movie at a render scale other than 1 fails before beginEncode(), which
        // would create the movie (e.g. WriteFFmpeg's); a rejected begin (#507). That of an image file writes nothing:
        // its renders decide (render()).
        if (isReducedInteractiveRender(args.interactiveRenderStatus, args.renderScale) && !isImageFile(ext)) {
            reducedInteractiveRenderError(*this, args.renderScale);
        }
        // At a render scale other than 1, the file is Proxy File, which must be valid (Natron#2413, outputFile()): a
        // movie before beginEncode() creates it, an image sequence before its first frame (each render checks its own
        // frame's file again, render()).
        filename = outputFileOrFail(filename, args.frameRange.min, args.renderScale);
        checkChoiceParams(std::nullopt);

        // A movie holds all the frames of one sequence render: one at a time on an instance, and an overlapping one
        // must fail before it changes the state of the active one (_sequenceView...). Released by the
        // endSequenceRender of the active one, or below if this beginSequenceRender fails. Not for image files: a host
        // calls beginSequenceRender(t, t) and endSequenceRender around each frame of a writer that is not sequential,
        // and may render frames concurrently (Natron does), so these sequence renders overlap.
        const bool movie = !isImageFile(ext);
        bool overlaps = false;
        if (movie) {
            IOAutoMutex lock(_sequenceArgsMutex);
            overlaps = _sequenceRenderActive.exchange(true);
            if (!overlaps) {
                _activeArgs = sequenceArgs;
            }
        }
        if (overlaps) {
            persistentErrorAndThrow(*this, "Another render is currently active");
        }
        claimed = movie;
        ScopeExit clearActive([this, movie] {
            if (movie) {
                _sequenceRenderActive = false;
            }
        }); // released once beginEncode() succeeded

        // #470: with "Overwrite" unchecked, a sequence render of an existing movie fails, before beginEncode(), which
        // removes or truncates the file it opens (e.g. WriteFFmpeg's): the file is not changed. Unlike an image
        // sequence, a movie can't be completed frame by frame, so the render fails rather than doing nothing.
        if (movie && existsWithoutOverwrite(filename)) {
            persistentErrorAndThrow(*this, string("The movie file \"") + filename + "\" exists and \"Overwrite\" is unchecked: nothing was rendered, and the file was not changed. Check \"Overwrite\" to replace it.");
        }

        OfxRectD rod;
        double par;
        getOutputRoD(args.frameRange.min, args.view, &rod, &par);

        // The writer does not support tiles: the output image is the RoD, at the render scale
        OfxRectI rodPixel;
        Coords::toPixelEnclosing(rod, args.renderScale, par, &rodPixel);

        const FileStamp before = movie ? fileStamp(filename) : FileStamp();
        beginEncode(filename, rodPixel, par, args);
        clearActive.release();
        if (movie) {
            IOAutoMutex lock(_sequenceArgsMutex);
            _movieFile = filename;
            _movieStamp = before;
        }
    } catch (const OFX::Exception::Suite& e) {
        noteFailedBegin(claimed, sequenceArgs, e.status());
        throw;
    } catch (...) {
        noteFailedBegin(claimed, sequenceArgs, kOfxStatErrUnknown);
        throw;
    }
    // only once a sequence render has started: a beginSequenceRender that beginEncode() rejects (e.g. an
    // interactive one, or one while another render is active) must not change the view of the active render
    _sequenceView = args.view;
    _sequenceRenderRan = false;
    _sequenceRenderFailed = false;
}

void
GenericWriterPlugin::endSequenceRender(const EndSequenceRenderArguments& args)
{
    // The next sequence render of a movie may begin when this one has ended, whatever happens here. Released
    // unconditionally, not from the file name: the file may have changed since beginSequenceRender (e.g. from a movie
    // to an image file, which would leave the flag set). That is safe, because only a movie sets the flag, and the
    // writer of a movie (WriteFFmpeg) is sequential: no image-file sequence render runs alongside its movie render.
    // The end of a rejected begin does not end the active movie render (#507, see _rejected).
    {
        const SequenceArgs sequenceArgs { args.renderScale.x, args.renderScale.y, args.isInteractive, args.interactiveRenderStatus, args.frameRange, args.frameStep };
        IOAutoMutex lock(_sequenceArgsMutex);
        const bool active = _sequenceRenderActive;
        if (!active || !sequenceArgs.mayEnd(_activeArgs)) {
            const auto it = std::find_if(_rejected.begin(), _rejected.end(),
                                         [&sequenceArgs](const SequenceArgs& begin) { return sequenceArgs.mayEnd(begin); });
            if (it != _rejected.end()) {
                _rejected.erase(it);
                if (active) {
                    return;
                }
                // (no render is active: endEncode() below ends nothing, as before)
            }
        }
    }
    const ScopeExit clearActive([this] { _sequenceRenderActive = false; });
    // #458: the movie of the render that ends, taken now, so that a later end can't find it again: once endEncode(),
    // which may write the movie or rename a temporary file to it, has returned or thrown, the write permission of
    // all is removed from it (if it is a movie that this render wrote, see removeWritePermissionOfAll())
    string movieFile;
    FileStamp movieStamp;
    {
        IOAutoMutex lock(_sequenceArgsMutex);
        movieFile.swap(_movieFile);
        movieStamp = _movieStamp;
    }
    const ScopeExit fixMovieMode([&movieFile, &movieStamp] {
        if (!movieFile.empty()) {
            removeWritePermissionOfAll(movieFile, movieStamp);
        }
    });

    // Any render scale: this action fetches no image (as isIdentity, #194), and endEncode() frees the resources of the
    // sequence render (e.g. WriteFFmpeg's open movie, or those of a begin that failed in beginEncode()), which a
    // failure here would keep until the next begin. (An end at another render scale than the active movie render's
    // is not its end, above.) ("It is
    // there to allow an effect to free resources after a long sequence of frame renders", ofxImageEffect.h,
    // kOfxImageEffectActionEndSequenceRender.)
    endEncode(args);
}

void
GenericWriterPlugin::noteFailedBegin(bool claimed,
                                     const SequenceArgs& sequenceArgs,
                                     OfxStatus status)
{
    if (hasPersistentError(status)) {
        _errorPending = true;
    }
    if (claimed) {
        // (beginSequenceRender()'s ScopeExit cleared the flag: no render is active, and its end calls endEncode(), as
        // before, #289)
        return;
    }
    IOAutoMutex lock(_sequenceArgsMutex);
    if (_rejected.size() >= kMaxRejected) {
        _rejected.erase(_rejected.begin()); // (a host that does not end the rejected begins)
    }
    _rejected.push_back(sequenceArgs);
}

void
GenericWriterPlugin::setEndOfSequenceWarning(const string& warning)
{
    // (the persistent message is replaced: a warning would hide the error, which says why a frame is missing)
    if (!warning.empty() && !_errorPending) {
        setPersistentMessage(Message::eMessageWarning, "", warning);
    }
}

////////////////////////////////////////////////////////////////////////////////
/** @brief render for the filter */

////////////////////////////////////////////////////////////////////////////////
// basic plugin render function, just a skelington to instantiate templates from

static void
setupAndProcess(PixelProcessorFilterBase& processor,
                int premultChannel,
                const OfxRectI& renderWindow,
                const OfxPointD& renderScale,
                const void* srcPixelData,
                const OfxRectI& srcBounds,
                PixelComponentEnum srcPixelComponents,
                int srcPixelComponentCount,
                BitDepthEnum srcPixelDepth,
                int srcRowBytes,
                void* dstPixelData,
                const OfxRectI& dstBounds,
                PixelComponentEnum dstPixelComponents,
                int dstPixelComponentCount,
                BitDepthEnum dstPixelDepth,
                int dstRowBytes)
{
    assert(srcPixelData && dstPixelData);

    // unPremultPixelData() and premultPixelData() checked that the bit depths and components are the same
    assert((srcPixelDepth == dstPixelDepth) && (srcPixelComponents == dstPixelComponents));

    // set the images
    processor.setDstImg(dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstPixelDepth, dstRowBytes);
    processor.setSrcImg(srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcPixelDepth, srcRowBytes, 0);

    // set the render window
    processor.setRenderWindow(renderWindow, renderScale);

    // The Reference rule (ofxsMaskMix.h, PremultRuleEnum), as the reference host's Read and Write do around their
    // colour conversion (black box, SupportExt#414): the colour is divided by every alpha 0 < a < 1 (no FLT_EPSILON
    // threshold), left as it is where a >= 1, +inf or NaN, and black after the premult where a <= 0; the alpha is
    // kept bit for bit. The premult multiplies by the alpha of its source: after an unpremult and the colour
    // conversion, which leaves alpha as it is, the alpha that the unpremult divided by, so that the colour comes back
    // within rounding. The reference host converts no straight file to premultiplied or back: for the premult alone
    // (a straight file or input) and the unpremult alone (a straight format), the rule is the inverse of the measured
    // unpremult, so that a straight image round-trips at every a > 0, and the premult is openfx-misc's Premult with
    // Clamp Alpha, its default (no multiply at a >= 1).
    processor.setPremultMaskMix(true, premultChannel, 1., /*premultInvert=*/false, PremultRuleEnum::ePremultRuleReference);

    // Call the base class process member, this will call the derived templated process code
    processor.process();
}

void
GenericWriterPlugin::unPremultPixelData(const OfxRectI& renderWindow,
                                        const OfxPointD& renderScale,
                                        const void* srcPixelData,
                                        const OfxRectI& srcBounds,
                                        PixelComponentEnum srcPixelComponents,
                                        int srcPixelComponentCount,
                                        BitDepthEnum srcPixelDepth,
                                        int srcRowBytes,
                                        void* dstPixelData,
                                        const OfxRectI& dstBounds,
                                        PixelComponentEnum dstPixelComponents,
                                        int dstPixelComponentCount,
                                        BitDepthEnum dstBitDepth,
                                        int dstRowBytes)
{
    assert(srcPixelData && dstPixelData);

    checkPremultImages(*this, "Unpremultiplying", /*rgbaSupported=*/true, srcPixelComponents, srcPixelDepth, dstPixelComponents, dstBitDepth);
    PixelCopierUnPremult<float, 4, 1, float, 4, 1> fred(*this);
    setupAndProcess(fred, 3, renderWindow, renderScale, srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcPixelDepth, srcRowBytes, dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
}

void
GenericWriterPlugin::premultPixelData(const OfxRectI& renderWindow,
                                      const OfxPointD& renderScale,
                                      const void* srcPixelData,
                                      const OfxRectI& srcBounds,
                                      PixelComponentEnum srcPixelComponents,
                                      int srcPixelComponentCount,
                                      BitDepthEnum srcPixelDepth,
                                      int srcRowBytes,
                                      void* dstPixelData,
                                      const OfxRectI& dstBounds,
                                      PixelComponentEnum dstPixelComponents,
                                      int dstPixelComponentCount,
                                      BitDepthEnum dstBitDepth,
                                      int dstRowBytes)
{
    assert(srcPixelData && dstPixelData);

    checkPremultImages(*this, "Premultiplying", /*rgbaSupported=*/true, srcPixelComponents, srcPixelDepth, dstPixelComponents, dstBitDepth);
    PixelCopierPremult<float, 4, 1, float, 4, 1> fred(*this);
    setupAndProcess(fred, 3, renderWindow, renderScale, srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcPixelDepth, srcRowBytes, dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
}

void
GenericWriterPlugin::getSelectedOutputFormat(OfxTime time,
                                             int view,
                                             OfxRectI* format,
                                             double* par)
{
    // (the default, for a value out of range: checkChoiceParams())
    const FormatTypeEnum formatType = ofxsChoiceToEnum(_outputFormatType->getValue(), eFormatTypeFixed).value_or(eFormatTypeProject);

    switch (formatType) {
    case eFormatTypeInput: {
        // union RoD across all views
        OfxRectI inputFormat;
        _inputClip->getFormat(inputFormat);
        double inputPar = _inputClip->getPixelAspectRatio();
        if ( (inputFormat.x2 <= inputFormat.x1) || (inputFormat.y2 <= inputFormat.y1) ) {
            // no kOfxImageClipPropFormat (a Natron extension, e.g. in an OFX 1.4 host): the format of the input is
            // its RoD
            const OfxRectD inputRoD = _inputClip->getRegionOfDefinition(time, view);
            const OfxPointD renderScale = { 1., 1. };
            Coords::toPixelEnclosing(inputRoD, renderScale, validPixelAspectRatio(inputPar), &inputFormat);
        }
        format->x1 = inputFormat.x1;
        format->x2 = inputFormat.x2;
        format->y1 = inputFormat.y1;
        format->y2 = inputFormat.y2;
        *par = inputPar;
        break;
    }
    case eFormatTypeProject: {
        OfxPointD size = getProjectSize();
        OfxPointD offset = getProjectOffset();
        double projectPar = getProjectPixelAspectRatio();
        if (projectPar <= 0.) {
            // invalid (the formula below divides by it)
            projectPar = 1.;
        }
        *par = projectPar;
        // the project size and offset are in canonical coordinates (a PAL SD project is 768x576, 720x576 pixels),
        // clamped to the range of int: a huge project, or a tiny PAR, would overflow it (#184)
        format->x1 = Coords::pixelToIntClamped(std::floor(offset.x / projectPar + 0.5), kOfxFlagInfiniteMin);
        format->y1 = Coords::pixelToIntClamped(offset.y, kOfxFlagInfiniteMin);
        format->x2 = Coords::pixelToIntClamped(std::floor((offset.x + size.x) / projectPar + 0.5), kOfxFlagInfiniteMax);
        format->y2 = Coords::pixelToIntClamped(offset.y + size.y, kOfxFlagInfiniteMax);
        break;
    }
    case eFormatTypeFixed: {
        int w, h;
        _outputFormatSize->getValue(w, h);
        _outputFormatPar->getValue(*par);
        format->x1 = format->y1 = 0;
        format->x2 = w;
        format->y2 = h;
        break;
    }
    }
    // the PAR is divided by (Coords::toPixelEnclosing()): a PAR of 0 or less (the range of the Fixed format's
    // PAR param starts at 0) is invalid
    *par = validPixelAspectRatio(*par);
} // getSelectedOutputFormat

// Clip To RoD is shown in a file format that holds a display window, with any format type: the same rule when the
// instance is created (which showed it only with the project format, until the file name was set) and when the format
// type or the file changes.
void
GenericWriterPlugin::refreshClipToRoDVisibility(const string& filename)
{
    if (_clipToRoD) {
        _clipToRoD->setIsSecretAndDisabled(!displayWindowSupportedByFormat(filename));
    }
}

void
GenericWriterPlugin::getOutputRoD(OfxTime time,
                                  int view,
                                  OfxRectD* rod,
                                  double* par)
{
    assert(rod || par);

    bool clipToRoD = false;
    if (_clipToRoD && !_clipToRoD->getIsSecret()) {
        _clipToRoD->getValue(clipToRoD);
    }
    // user wants RoD written, don't care parameters
    if (clipToRoD) {
        if (rod) {
            *rod = _inputClip->getRegionOfDefinition(time, view);
        }
        if (par) {
            // (a PAR of 0 or less from the host is invalid, as in getSelectedOutputFormat())
            *par = validPixelAspectRatio(_inputClip->getPixelAspectRatio());
        }
    } else {
        OfxRectI format;
        double formatPar;
        getSelectedOutputFormat(time, view, &format, &formatPar);
        if (rod) {
            OfxPointD renderScale = { 1., 1. };
            Coords::toCanonical(format, renderScale, formatPar, rod);
        }
        if (par) {
            *par = formatPar;
        }
    }
}

bool
GenericWriterPlugin::getRegionOfDefinition(const RegionOfDefinitionArguments& args,
                                           OfxRectD& rod)
{
    // Any render scale that the writer renders (the RoD is in canonical coordinates); in the General context, a scale
    // other than 1 fails without a message, as a host may call this action at another scale to find out whether the
    // plug-in supports render scales (checkRenderScale())
    if ((args.renderScale.x != 1.) || (args.renderScale.y != 1.)) {
        if (!isWriterContext(*this)) {
            throwSuiteStatusException(kOfxStatFailed);

            return false;
        }
    }
    // with one view selected, the other views output its image (renderFile()), and have its RoD, as in the reference
    // host (#757)
    const int viewToRender = getViewToRender();
    getOutputRoD(args.time, (gHostIsMultiView && (viewToRender >= 0)) ? viewToRender : args.view, &rod, 0);

    return true;
}

void
GenericWriterPlugin::getRegionsOfInterest(const OFX::RegionsOfInterestArguments& args,
                                          OFX::RegionOfInterestSetter& rois)
{
    const double time = args.time;

    // A writer does not support tiled rendering, but still does not ask for the full
    // RoD of its inputs. We just ask for the renderwindow.

    // If "Overwrite" is not checked, and the image file already exists, render does nothing (and outputs a black
    // image). A movie: beginSequenceRender failed instead (#470).
    string filename;
    _fileParam->getValueAtTime(time, filename);
    string written; // (none if the render will fail, outputFile())
    if (!outputFile(filename, time, args.renderScale, &written).empty() || !keepsExistingFile(written)) { // as in render()
        // set the RoI, since the default is the full input RoD
        OfxRectD roi = args.regionOfInterest;
        if (gHostIsMultiView && (getViewToRender() == kGenericWriterViewAll) && (args.view == 0)) {
            // the render of view 0 fetches every view, each in its own window (renderFile(), #593)
            const int nViews = getViewCount();
            for (int v = 1; v < nViews; ++v) {
                OfxRectD rod;
                getOutputRoD(time, v, &rod, 0);
                if (!Coords::rectIsInfinite(rod)) { // (as in renderFile())
                    Coords::rectBoundingBox(roi, rod, &roi);
                }
            }
        }
        rois.setRegionOfInterest(*_inputClip, roi);
    } else {
        // file exists, do not ask for anything on input
        const OfxRectD emptyRoI = { 0., 0., 0., 0. };
        rois.setRegionOfInterest(*_inputClip, emptyRoI);
    }
}

void
GenericWriterPlugin::encode(const string& /*filename*/,
                            const OfxTime /*time*/,
                            const string& /*viewName*/,
                            const float* /*pixelData*/,
                            const OfxRectI& /*bounds*/,
                            const OfxPointD& /*renderScale*/,
                            const float /*pixelAspectRatio*/,
                            const int /*pixelDataNComps*/,
                            const int /*dstNCompsStartIndex*/,
                            const int /*dstNComps*/,
                            const int /*rowBytes*/)
{
    /// Does nothing
}

void
GenericWriterPlugin::beginEncodeParts(void* /*user_data*/,
                                      const string& /*filename*/,
                                      OfxTime /*time*/,
                                      const OfxPointD& /*renderScale*/,
                                      float /*pixelAspectRatio*/,
                                      LayerViewsPartsEnum /*partsSplitting*/,
                                      const map<int, string>& /*viewsToRender*/,
                                      const std::list<string>& /*planes*/,
                                      const bool /*packingRequired*/,
                                      const vector<int>& /*packingMapping*/,
                                      const map<int, OfxRectI>& /*viewsBounds*/)
{
    /// Does nothing
}

void
GenericWriterPlugin::encodePart(void* /*user_data*/,
                                const string& /*filename*/,
                                const float* /*pixelData*/,
                                int /*pixelDataNComps*/,
                                int /*planeIndex*/,
                                int /*rowBytes*/)
{
    /// Does nothing
}

bool
GenericWriterPlugin::getTimeLineBounds(double* first,
                                       double* last)
{
    // the TimeLine suite is optional ("This is an optional suite in the Image Effect API", ofxTimeLine.h): without
    // it, the bounds are the frame range of the input (an OFX 1.0 clip property). Not the output's: the host derives
    // it from the writer's time domain.
    if (getImageEffectHostDescription()->supportsTimeLineSuite) {
        timeLineGetBounds(*first, *last);

        return true;
    }
    if ( !_inputClip || !_inputClip->isConnected() ) {
        return false;
    }
    const OfxRangeD r = _inputClip->getFrameRange();
    *first = r.min;
    *last = r.max;

    return true;
}

// A frame number as an int. The bounds of the frame range may be infinite ("infinite if there are no non optional
// input clips", kOfxImageEffectPropFrameRange) or NaN: they are clamped to +-INT_MAX/2, and a NaN, which fails every
// comparison, gives 0. This is not a NaN test: the comparisons are in clampToInt()'s order, so that with
// -ffinite-math-only (which may fold them) a NaN still gives a bound, never the conversion.
static int
frameToInt(double frame)
{
    const int kMax = INT_MAX / 2;
    if (frame >= kMax) {
        return kMax;
    }
    if (frame > -kMax) {
        return (int)frame; // -kMax < frame < kMax
    }
    if (frame <= -kMax) {
        return -kMax;
    }

    return 0; // NaN
}

bool
GenericWriterPlugin::getTimeDomain(OfxRangeD& range)
{
    int choice;

    _frameRange->getValue(choice);
    if (choice == 0) {
        /// let the default be applied
        return false;
    } else if (choice != 2) {
        // 1, the time line bounds (also the default, for a value out of range); without the TimeLine suite and an
        // input, the default applies
        return getTimeLineBounds(&range.min, &range.max);
    } else {
        int first;
        _firstFrame->getValue(first);
        range.min = first;

        int last;
        _lastFrame->getValue(last);
        range.max = last;

        return true;
    }
}

static string
imageFormatString(PixelComponentEnum components,
                  BitDepthEnum bitDepth)
{
    string s;

    switch (components) {
    case ePixelComponentRGBA:
        s += "RGBA";
        break;
    case ePixelComponentRGB:
        s += "RGB";
        break;
    case ePixelComponentAlpha:
        s += "Alpha";
        break;
    case ePixelComponentCustom:
        s += "Custom";
        break;
    case ePixelComponentNone:
        s += "None";
        break;
    default:
        s += "[unknown components]";
        break;
    }
    switch (bitDepth) {
    case eBitDepthUByte:
        s += "8u";
        break;
    case eBitDepthUShort:
        s += "16u";
        break;
    case eBitDepthFloat:
        s += "32f";
        break;
    case eBitDepthCustom:
        s += "x";
        break;
    case eBitDepthNone:
        s += "0";
        break;
    default:
        s += "[unknown bit depth]";
        break;
    }

    return s;
}

static string
premultString(PreMultiplicationEnum e)
{
    switch (e) {
    case eImageOpaque:

        return "Opaque";
    case eImagePreMultiplied:

        return "PreMultiplied";
    case eImageUnPreMultiplied:

        return "UnPreMultiplied";
    }

    return "Unknown";
}

void
GenericWriterPlugin::setOutputComponentsParam(PixelComponentEnum components)
{
    assert(components == ePixelComponentRGB || components == ePixelComponentRGBA || components == ePixelComponentAlpha);
}

void
GenericWriterPlugin::outputFileChanged(InstanceChangeReason reason,
                                       bool restoreExistingWriter,
                                       bool throwErrors)
{
    string filename;

    _fileParam->getValue(filename);

    if (filename.empty()) {
        // if the file name is set to an empty string,
        // reset so that values are automatically set on next call to outputFileChanged().
        // (not resetToDefault(), which calls paramDeleteAllKeys: the param doesn't animate, and this is also called
        // from createInstance, where a new instance has the default value already)
        if (_guessedParams->getValue()) {
            _guessedParams->setValue(false);
        }

        return;
    }

    // only set perstistent params if not restoring
    // bool setPersistentValues = !restoreExistingWriter && (reason == eChangeUserEdit);
    unused(restoreExistingWriter);

    {
        string ext = extension(filename);
        if (!checkExtension(ext)) {
            if (throwErrors) {
                if (reason == eChangeUserEdit) {
                    sendMessage(Message::eMessageError, "", string("Unsupported file extension: ") + ext);
                } else {
                    setPersistentMessage(Message::eMessageError, "", string("Unsupported file extension: ") + ext);
                }
                throwSuiteStatusException(kOfxStatFailed);
            } else {
                return;
            }
        }
    }
    bool setColorSpace = true;
#ifdef OFX_IO_USING_OCIO
    // if outputSpaceSet == true (output space was manually set by user) then setColorSpace = false
    if (_outputSpaceSet->getValue()) {
        setColorSpace = false;
    }
    // We should always try to parse from string first,
    // following recommendations from http://opencolorio.org/configurations/spi_pipeline.html
    // (OCIO Config::getColorSpaceFromFilepath(), then only if that colorspace name is right before the extension,
    // see below)
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr ocioConfig = _ocio->getConfig();
    if (setColorSpace && ocioConfig) {
        string name = filename;
        (void)SequenceParsing::removePath(name); // only use the file NAME
        const char* colorSpaceStr = ocioConfig->getColorSpaceFromFilepath(name.c_str());
        size_t colorSpaceStrLen = colorSpaceStr ? std::strlen(colorSpaceStr) : 0;
        if (colorSpaceStrLen == 0) {
            colorSpaceStr = NULL;
        }
        if (colorSpaceStr) {
            // Only use this colorspace name if it is the last thing before the extension name,
            // and it is preceded by '_' or '-' or ' ' or '.' (we exclude '/' and '\\'),
            // as in http://opencolorio.org/configurations/spi_pipeline.html
            // https://github.com/imageworks/OpenColorIO/pull/413
            size_t pos = name.find_last_of('.');
            if (pos == string::npos || pos < (colorSpaceStrLen + 1)) { // +1 for the delimiter
                // no dot, or the colorspace name and the delimiter cannot hold before the dot
                colorSpaceStr = NULL;
                colorSpaceStrLen = 0;
            } else if ((name.compare(pos - colorSpaceStrLen, colorSpaceStrLen, colorSpaceStr) != 0) || ((name[pos - colorSpaceStrLen - 1] != '_') && (name[pos - colorSpaceStrLen - 1] != '-') && (name[pos - colorSpaceStrLen - 1] != ' ') && (name[pos - colorSpaceStrLen - 1] != '.'))) {
                // the colorspace name is not before the last dot or is not preceded by a valid delimiter
                colorSpaceStr = NULL;
                colorSpaceStrLen = 0;
            }
        }
        if (colorSpaceStr && colorSpaceStrLen > 0) {
            assert(_ocio->hasColorspace(colorSpaceStr)); // getColorSpaceFromFilepath() always returns an existing colorspace
            // we're lucky
            _ocio->setOutputColorspace(colorSpaceStr);
            setColorSpace = false;
        }
    }
#endif

    // give the derived class a chance to initialize any data structure it may need
    onOutputFileChanged(filename, setColorSpace);
#ifdef OFX_IO_USING_OCIO
    _ocio->refreshInputAndOutputState(0);
#endif

    refreshClipToRoDVisibility(filename);

    if (reason == eChangeUserEdit) {
        // mark that most parameters should not be set automagically if the filename is changed
        // (the user must keep control over what happens)
        _guessedParams->setValue(true);
    }
} // GenericWriterPlugin::outputFileChanged

void
GenericWriterPlugin::changedParam(const InstanceChangedArgs& args,
                                  const string& paramName)
{
#ifdef OFX_IO_USING_OCIO
    if (!_ocio) {
        // #531: a host sent kOfxActionInstanceChanged for a setValue of the GenericOCIO constructor (see the end of
        // the constructor), during kOfxActionCreateInstance, which is beyond the spec ("kOfxActionCreateInstance has
        // been called on the instance handle", ofxCore.h): the factory's createInstance() restores the state from the
        // params afterwards (restoreStateFromParams())
        return;
    }
    // (caches hasExpressionKeys(), see GenericOCIO::InstanceChanged)
    GenericOCIO::InstanceChanged ocioInstanceChanged(_ocio.get());
    bool colorspaceSetByUser = false;
#endif
    // must clear persistent message, or render() is not called by Nuke after an error
    clearPersistentMessage();
    _errorPending = false;
    if (paramName == kParamFrameRange) {
        int choice;
        double first, last;
        const bool hasBounds = getTimeLineBounds(&first, &last);
        _frameRange->getValue(choice);
        if (choice == 2) {
            _firstFrame->setIsSecretAndDisabled(false);
            int curFirstFrame;
            _firstFrame->getValue(curFirstFrame);
            // if first-frame has never been set by the user, set it
            if ( hasBounds && (curFirstFrame == 0) && (frameToInt(first) != curFirstFrame) ) {
                _firstFrame->setValue( frameToInt(first) );
            }
            _lastFrame->setIsSecretAndDisabled(false);
            int curLastFrame;
            _lastFrame->getValue(curLastFrame);
            // if last-frame has never been set by the user, set it
            if ( hasBounds && (curLastFrame == 0) && (frameToInt(last) != curLastFrame) ) {
                _lastFrame->setValue( frameToInt(last) );
            }
        } else {
            _firstFrame->setIsSecretAndDisabled(true);
            _lastFrame->setIsSecretAndDisabled(true);
        }
    } else if (paramName == kParamFilename) {
        outputFileChanged(args.reason, _guessedParams->getValue(), true);
    } else if ((paramName == kParamInputPremult) && (args.reason == eChangeUserEdit)) {
        // not when changedClip() sets it from the input (a plug-in edit) (#457). kOfxChangeUserEdited "includes
        // undo/redos, resets and loading values from files or presets" (ofxCore.h): an undo or a reset sets the flag
        // too, and in a host that reports each loaded param so, every loaded project keeps its Input Premult (as
        // ocioOutputSpaceSet keeps the output colorspace).
        _inputPremultSet->setValue(true);
    } else if (paramName == kParamFormatType) {
        // (the default, for a value out of range)
        const FormatTypeEnum type = ofxsChoiceToEnum(_outputFormatType->getValue(), eFormatTypeFixed).value_or(eFormatTypeProject);
        {
            string filename;
            _fileParam->getValue(filename);
            refreshClipToRoDVisibility(filename);
        }
        if ((type == eFormatTypeInput) || (type == eFormatTypeProject)) {
            _outputFormat->setIsSecretAndDisabled(true);
        } else {
            _outputFormat->setIsSecretAndDisabled(false);
        }
    } else if (paramName == kParamOutputFormat) {
        // the host does not handle the format itself, do it ourselves
        // (a value out of range sets nothing: the Fixed format keeps its size and PAR)
        setFormatSizeAndPar(_outputFormat->getValue(), *_outputFormatSize, *_outputFormatPar);
    } else if ((paramName == kParamClipInfo) && (args.reason == eChangeUserEdit)) {
        string msg;
        msg += "Input: ";
        if (!_inputClip) {
            msg += "N/A";
        } else {
            msg += imageFormatString(_inputClip->getPixelComponents(), _inputClip->getPixelDepth());
            msg += " ";
            msg += premultString(_inputClip->getPreMultiplication());
        }
        msg += "\n";
        msg += "Output: ";
        if (!_outputClip) {
            msg += "N/A";
        } else {
            msg += imageFormatString(_outputClip->getPixelComponents(), _outputClip->getPixelDepth());
            msg += " ";
            msg += premultString(_outputClip->getPreMultiplication());
        }
        msg += "\n";
        sendMessage(Message::eMessageMessage, "", msg);
#ifdef OFX_IO_USING_OCIO
    } else if (_ocio->isUserOutputColorspaceEdit(args, paramName)) {
        // set the outputSpaceSet param to true https://github.com/MrKepzie/Natron/issues/1492
        colorspaceSetByUser = true;
#endif
    }

#ifdef OFX_IO_USING_OCIO
    _ocio->changedParam(args, paramName);
    // (after GenericOCIO handled the edit: Natron reports the change of a param before setValue() returns)
    if (colorspaceSetByUser) {
        _outputSpaceSet->setValue(true);
    }
#endif

    MultiPlaneEffect::changedParam(args, paramName);
} // GenericWriterPlugin::changedParam

void
GenericWriterPlugin::changedClip(const InstanceChangedArgs& args,
                                 const string& clipName)
{
    // must clear persistent message, or render() is not called by Nuke after an error
    clearPersistentMessage();
    _errorPending = false;
    MultiPlaneEffect::changedClip(args, clipName);
    if ((clipName == kOfxImageEffectSimpleSourceClipName) && _inputClip && (args.reason == eChangeUserEdit)) {
        PreMultiplicationEnum premult = _inputClip->getPreMultiplication();
#ifdef DEBUG
        if (_inputClip->isConnected()) {
            PixelComponentEnum components = _inputClip->getPixelComponents();
            assert((components == ePixelComponentAlpha && premult != eImageOpaque) || (components == ePixelComponentRGB && premult == eImageOpaque) || (components == ePixelComponentRGBA) || ((components == ePixelComponentCustom || components == ePixelComponentMotionVectors || components == ePixelComponentStereoDisparity) && gHostIsMultiPlanar));

            int index = -1;
            for (std::size_t i = 0; i < _outputComponentsTable.size(); ++i) {
                if (_outputComponentsTable[i] == components) {
                    index = i;
                    break;
                }
            }
            // (the asserts only: setting Output Components here would replace the saved value of a project whose
            // input a host connects with a user edit, see #457, in DEBUG builds only, #522)
            assert(index != -1);
            (void)index;
        }
#endif
        // #457: some hosts connect the input of a loaded project with a user edit (not a plug-in edit, as
        // kOfxActionCreateInstance in ofxCore.h asks): a value that the user set is kept
        if (!_inputPremultSet->getValue()) {
            _premult->setValue(premult);
        }

        double fps = _inputClip->getFrameRate();
        setOutputFrameRate(fps);
    } else if (clipName == kOfxImageEffectOutputClipName) {
        // Natron 3 calls changedClip on the output clip when metadata are changed. This is because
        // the getClipPreferences action is used to pull values its results are cached.
        refreshRGBAParamsFromOutputComponents();
    }
}

void
GenericWriterPlugin::refreshRGBAParamsFromOutputComponents()
{
    const PixelComponentEnum comps = outputComponentsOption(_outputComponents->getValue());

    vector<string> checkboxesLabels;
    if (comps == ePixelComponentAlpha) {
        checkboxesLabels.push_back("A");
    } else if (comps == ePixelComponentRGB) {
        checkboxesLabels.push_back("R");
        checkboxesLabels.push_back("G");
        checkboxesLabels.push_back("B");
    } else if (comps == ePixelComponentRGBA) {
        checkboxesLabels.push_back("R");
        checkboxesLabels.push_back("G");
        checkboxesLabels.push_back("B");
        checkboxesLabels.push_back("A");
    }

    if (checkboxesLabels.size() == 1) {
        for (int i = 0; i < 3; ++i) {
            _processChannels[i]->setIsSecretAndDisabled(true);
        }
        _processChannels[3]->setIsSecretAndDisabled(false);
        _processChannels[3]->setLabel(checkboxesLabels[0]);
    } else {
        for (int i = 0; i < 4; ++i) {
            if (i < (int)checkboxesLabels.size()) {
                _processChannels[i]->setIsSecretAndDisabled(false);
                _processChannels[i]->setLabel(checkboxesLabels[i]);
            } else {
                _processChannels[i]->setIsSecretAndDisabled(true);
            }
        }
    }

} // refreshRGBAParamsFromOutputComponents

void
GenericWriterPlugin::getClipPreferences(ClipPreferencesSetter& clipPreferences)
{
    MultiPlaneEffect::getClipPreferences(clipPreferences);
    // after the plane menus are rebuilt, and before Output Components is read (#536)
    refreshOutputComponentsVisibility();
    if (!_outputComponents->getIsSecret()) {
        const PixelComponentEnum comps = outputComponentsOption(_outputComponents->getValue());

        if (!gHostIsNatronVersion3OrGreater) {
            refreshRGBAParamsFromOutputComponents();
        }

        // Set output pixel components to match what will be output if the choice is not All.
        // A deviation from the spec in every context but General, kept for Natron, which creates writers in the Writer
        // context and relies on it for Output Components (#538): "In all contexts, except for the general context,
        // mandated input clips cannot have their component types remapped, nor can the output"
        // (ofxClipPreferences.rst). A host that ignores the remap gives the input's components, which render()'s
        // packing (the Process checkboxes) handles for a single plane.
        clipPreferences.setClipComponents(*_inputClip, comps);
        clipPreferences.setClipComponents(*_outputClip, comps);
        PreMultiplicationEnum premult = _inputClip->getPreMultiplication();
        switch (comps) {
        case ePixelComponentAlpha:
            premult = eImageUnPreMultiplied;
            break;
        case ePixelComponentXY:
            premult = eImageOpaque;
            break;
        case ePixelComponentRGB:
            premult = eImageOpaque;
            break;
        default:
            break;
        }

        clipPreferences.setOutputPremultiplication(premult);
    }
} // GenericWriterPlugin::getClipPreferences

void
GenericWriterPlugin::getFrameViewsNeeded(const FrameViewsNeededArguments& args,
                                         FrameViewsNeededSetter& frameViews)
{
    OfxRangeD r;

    r.min = r.max = args.time;

    if (!gHostIsMultiView) {
        // As what's requested
        frameViews.addFrameViewsNeeded(*_inputClip, r, args.view);
    } else {
        int viewsToRender = getViewToRender();
        if (viewsToRender == kGenericWriterViewAll) {
            if (args.view != 0) {
                // any view other than view 0 writes nothing, and its output is its input view (renderFile(), #742)
                frameViews.addFrameViewsNeeded(*_inputClip, r, args.view);

                return;
            }
            // rendering view 0 requires all views, and writes them to file
            int nViews = getViewCount();
            for (int i = 0; i < nViews; ++i) {
                frameViews.addFrameViewsNeeded(*_inputClip, r, i);
            }
        } else {
            // default behavior; with one view selected, every view requires it (the other views output it, renderFile(),
            // #757)
            if (viewsToRender == kGenericWriterViewDefault) {
                viewsToRender = args.view;
            }
            frameViews.addFrameViewsNeeded(*_inputClip, r, viewsToRender);
        }
    }
}

void
GenericWriterPlugin::purgeCaches()
{
    clearAnyCache();
#ifdef OFX_IO_USING_OCIO
    _ocio->purgeCaches();
#endif
}

using namespace OFX;

/**
 * @brief Override this to describe the writer.
 * You should call the base-class version at the end like this:
 * GenericWriterPluginFactory<YOUR_FACTORY>::describe(desc);
 **/
void
GenericWriterDescribe(ImageEffectDescriptor& desc,
                      RenderSafetyEnum safety,
                      const vector<string>& extensions, // list of supported extensions
                      int evaluation, // plugin quality from 0 (bad) to 100 (perfect) or -1 if not evaluated
                      bool isMultiPlanar,
                      bool isMultiView)
{
    desc.setPluginGrouping(kPluginGrouping);

#ifdef OFX_EXTENSIONS_TUTTLE
    desc.addSupportedContext(eContextWriter);
    desc.addSupportedExtensions(extensions);
    desc.setPluginEvaluation(evaluation);
#endif
    desc.addSupportedContext(eContextGeneral);

    // OCIO is only supported for float images.
    // desc.addSupportedBitDepth(eBitDepthUByte);
    // desc.addSupportedBitDepth(eBitDepthUShort);
    desc.addSupportedBitDepth(eBitDepthFloat);

    // set a few flags
    desc.setSingleInstance(false);
    desc.setHostFrameThreading(false);
    desc.setSupportsMultiResolution(kSupportsMultiResolution);
    desc.setSupportsTiles(kSupportsTiles);
    desc.setTemporalClipAccess(false); // say we will be doing random time access on clips
    desc.setRenderTwiceAlways(false);
    desc.setSupportsMultipleClipPARs(false);
    desc.setRenderThreadSafety(safety);

#ifdef OFX_EXTENSIONS_NUKE
    if (getImageEffectHostDescription()
        && getImageEffectHostDescription()->isMultiPlanar) {
        desc.setIsMultiPlanar(isMultiPlanar);
        if (isMultiPlanar) {
            gHostIsMultiPlanar = true;
            // We let all un-rendered planes pass-through so that they can be retrieved below by a shuffle node
            desc.setPassThroughForNotProcessedPlanes(ePassThroughLevelPassThroughNonRenderedPlanes);
        }
    }
    if (isMultiView && fetchSuite(kFnOfxImageEffectPlaneSuite, 2, true)) {
        gHostIsMultiView = true;
        desc.setIsViewAware(true);
        desc.setIsViewInvariant(eViewInvarianceAllViewsVariant);
    }
#endif

#ifdef OFX_EXTENSIONS_NATRON
    desc.setChannelSelector(ePixelComponentNone); // we have our own channel selector
#endif
}

/**
 * @brief Override this to describe in context the writer.
 * You should call the base-class version at the end like this:
 * GenericWriterPluginFactory<YOUR_FACTORY>::describeInContext(desc,context);
 **/
PageParamDescriptor*
GenericWriterDescribeInContextBegin(ImageEffectDescriptor& desc,
                                    ContextEnum context,
                                    bool supportsRGBA,
                                    bool supportsRGB,
                                    bool supportsXY,
                                    bool supportsAlpha,
                                    const char* newInputSpace,
                                    const char* newOutputSpace,
                                    bool supportsDisplayWindow)
{
    gHostIsNatron = (getImageEffectHostDescription()->isNatron);
    gHostIsNatronVersion3OrGreater = gHostIsNatron && getImageEffectHostDescription()->versionMajor >= 3;

    // create the mandated source clip
    ClipDescriptor* srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName);
    if (supportsRGBA) {
        srcClip->addSupportedComponent(ePixelComponentRGBA);
    }
    if (supportsRGB) {
        srcClip->addSupportedComponent(ePixelComponentRGB);
    }
    if (supportsAlpha) {
        srcClip->addSupportedComponent(ePixelComponentAlpha);
    }
#ifdef OFX_EXTENSIONS_NATRON
    if (supportsXY && gHostIsNatron) {
        srcClip->addSupportedComponent(ePixelComponentXY);
    }
#endif
    srcClip->setSupportsTiles(kSupportsTiles);
    // A writer writes whole images: with interlaced material, both fields of each frame ("kOfxImageFieldBoth - fetch a
    // full frame interlaced image", kOfxImageClipPropFieldExtraction in ofxImageEffect.h), not the default
    // kOfxImageFieldDoubled ("fetch a single field, but doubling each line"). WriteFFmpeg writes interlaced movies
    // (openfx-io#332). Natron does not read this property: it always gives whole frames.
    srcClip->setFieldExtraction(eFieldExtractBoth);

    // create the mandated output clip
    ClipDescriptor* dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
    if (supportsRGBA) {
        dstClip->addSupportedComponent(ePixelComponentRGBA);
    }
    if (supportsRGB) {
        dstClip->addSupportedComponent(ePixelComponentRGB);
    }
    if (supportsAlpha) {
        dstClip->addSupportedComponent(ePixelComponentAlpha);
    }
#ifdef OFX_EXTENSIONS_NATRON
    if (supportsXY && gHostIsNatron) {
        dstClip->addSupportedComponent(ePixelComponentXY);
    }
#endif
    dstClip->setSupportsTiles(kSupportsTiles); //< we don't support tiles in output!

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamOutputComponents);
        param->setLabel(kParamOutputComponentsLabel);
        param->setHint(kParamOutputComponentsHint);
        // must be in sync with the end of the plugin construction
        if (supportsAlpha) {
            param->appendOption("Alpha");
        }
        if (supportsRGB) {
            param->appendOption("RGB");
        }
        if (supportsRGBA) {
            param->appendOption("RGBA");
        }
        param->setLayoutHint(eLayoutHintNoNewLine);
        param->setDefault(param->getNOptions() - 1);
        desc.addClipPreferencesSlaveParam(*param);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessR);
        param->setLabel(kNatronOfxParamProcessRLabel);
        param->setHint(kParamProcessHint);
        param->setDefault(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessG);
        param->setLabel(kNatronOfxParamProcessGLabel);
        param->setHint(kParamProcessHint);
        param->setDefault(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessB);
        param->setLabel(kNatronOfxParamProcessBLabel);
        param->setHint(kParamProcessHint);
        param->setDefault(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kNatronOfxParamProcessA);
        param->setLabel(kNatronOfxParamProcessALabel);
        param->setHint(kParamProcessHint);
        param->setDefault(true);
        if (page) {
            page->addChild(*param);
        }
    }

    //////////Output file
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamFilename);
        param->setLabel(kParamFilenameLabel);
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(false);
        param->setHint(kParamFilenameHint);
        // in the Writer context, the script name should be kOfxImageEffectFileParamName, for consistency with the reader nodes @see kOfxImageEffectContextReader
        param->setScriptName(kParamFilename);
        param->setAnimates(false);
        desc.addClipPreferencesSlaveParam(*param);
        if (page) {
            page->addChild(*param);
        }
    }

    //////////Proxy file and scale, used in the Writer context only (checkRenderScale())
#ifdef OFX_EXTENSIONS_TUTTLE
    const bool writerContext = (context == eContextWriter);
#else
    const bool writerContext = false;
#endif
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamProxy);
        param->setLabel(kParamProxyLabel);
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(false);
        param->setHint(kParamProxyHint);
        param->setScriptName(kParamProxy);
        param->setAnimates(false);
        if (!writerContext) {
            param->setIsSecretAndDisabled(true); // (a reduced scale is refused outside the Writer context, #438)
        }
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamProxyScale);
        param->setLabel(kParamProxyScaleLabel);
        param->setHint(kParamProxyScaleHint);
        param->setDefault(kParamProxyScaleDefault);
        param->setRange(0., 1.); // (0 and 1 excluded: outputFile())
        param->setDisplayRange(0., 1.);
        param->setAnimates(false);
        if (!writerContext) {
            param->setIsSecretAndDisabled(true);
        }
        if (page) {
            page->addChild(*param);
        }
    }

    //////////Overwrite
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamOverwrite);
        param->setLabelAndHint(kParamOverwriteLabelAndHint);
        param->setDefault(true);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }

    //////////// Output type
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamFormatType);
        param->setLabel(kParamFormatTypeLabel);
        assert(param->getNOptions() == (int)eFormatTypeInput);
        param->appendOption(kParamFormatTypeOptionInput);
        assert(param->getNOptions() == (int)eFormatTypeProject);
        param->appendOption(kParamFormatTypeOptionProject);
        assert(param->getNOptions() == (int)eFormatTypeFixed);
        param->appendOption(kParamFormatTypeOptionFixed);
        param->setDefault((int)eFormatTypeProject);
        param->setAnimates(false);
        param->setHint(kParamFormatTypeHint);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }

    //////////// Output format
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamOutputFormat);
        param->setLabel(kParamOutputFormatLabel);
        param->setAnimates(true);
        // param->setIsSecret(true); // done in the plugin constructor
        param->setHint(kParamOutputFormatHint);
        assert(param->getNOptions() == eParamFormatPCVideo);
        param->appendOption(kParamFormatPCVideoLabel, "", kParamFormatPCVideo);
        assert(param->getNOptions() == eParamFormatNTSC);
        param->appendOption(kParamFormatNTSCLabel, "", kParamFormatNTSC);
        assert(param->getNOptions() == eParamFormatPAL);
        param->appendOption(kParamFormatPALLabel, "", kParamFormatPAL);
        assert(param->getNOptions() == eParamFormatNTSC169);
        param->appendOption(kParamFormatNTSC169Label, "", kParamFormatNTSC169);
        assert(param->getNOptions() == eParamFormatPAL169);
        param->appendOption(kParamFormatPAL169Label, "", kParamFormatPAL169);
        assert(param->getNOptions() == eParamFormatHD720);
        param->appendOption(kParamFormatHD720Label, "", kParamFormatHD720);
        assert(param->getNOptions() == eParamFormatHD);
        param->appendOption(kParamFormatHDLabel, "", kParamFormatHD);
        assert(param->getNOptions() == eParamFormatUHD4K);
        param->appendOption(kParamFormatUHD4KLabel, "", kParamFormatUHD4K);
        assert(param->getNOptions() == eParamFormat1kSuper35);
        param->appendOption(kParamFormat1kSuper35Label, "", kParamFormat1kSuper35);
        assert(param->getNOptions() == eParamFormat1kCinemascope);
        param->appendOption(kParamFormat1kCinemascopeLabel, "", kParamFormat1kCinemascope);
        assert(param->getNOptions() == eParamFormat2kSuper35);
        param->appendOption(kParamFormat2kSuper35Label, "", kParamFormat2kSuper35);
        assert(param->getNOptions() == eParamFormat2kCinemascope);
        param->appendOption(kParamFormat2kCinemascopeLabel, "", kParamFormat2kCinemascope);
        assert(param->getNOptions() == eParamFormat2kDCP);
        param->appendOption(kParamFormat2kDCPLabel, "", kParamFormat2kDCP);
        assert(param->getNOptions() == eParamFormat4kSuper35);
        param->appendOption(kParamFormat4kSuper35Label, "", kParamFormat4kSuper35);
        assert(param->getNOptions() == eParamFormat4kCinemascope);
        param->appendOption(kParamFormat4kCinemascopeLabel, "", kParamFormat4kCinemascope);
        assert(param->getNOptions() == eParamFormat4kDCP);
        param->appendOption(kParamFormat4kDCPLabel, "", kParamFormat4kDCP);
        assert(param->getNOptions() == eParamFormatSquare256);
        param->appendOption(kParamFormatSquare256Label, "", kParamFormatSquare256);
        assert(param->getNOptions() == eParamFormatSquare512);
        param->appendOption(kParamFormatSquare512Label, "", kParamFormatSquare512);
        assert(param->getNOptions() == eParamFormatSquare1k);
        param->appendOption(kParamFormatSquare1kLabel, "", kParamFormatSquare1k);
        assert(param->getNOptions() == eParamFormatSquare2k);
        param->appendOption(kParamFormatSquare2kLabel, "", kParamFormatSquare2k);
        param->setDefault(eParamFormatHD);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        // secret parameters to handle custom formats
        int w = 0, h = 0;
        double par = -1;
        getFormatResolution(eParamFormatHD, &w, &h, &par);
        assert(par != -1);
        {
            Int2DParamDescriptor* param = desc.defineInt2DParam(kParamFormatSize);
            param->setIsSecretAndDisabled(true);
            param->setDefault(w, h);
            if (page) {
                page->addChild(*param);
            }
        }

        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamFormatPar);
            param->setIsSecretAndDisabled(true);
            param->setRange(0., DBL_MAX);
            param->setDisplayRange(0.5, 2.);
            param->setDefault(par);
            if (page) {
                page->addChild(*param);
            }
        }
    }

    /////////// Clip to project
    if (supportsDisplayWindow) {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamClipToRoD);
        param->setLabel(kParamClipToRoDLabel);
        param->setHint(kParamClipToRoDHint);
        param->setDefault(true);
        if (page) {
            page->addChild(*param);
        }
    }

#ifdef OFX_IO_USING_OCIO
    // insert OCIO parameters
    GenericOCIO::describeInContextInput(desc, context, page, OCIONewColorspace { newInputSpace, false, /*inParam=*/true });
    GenericOCIO::describeInContextOutput(desc, context, page, OCIONewColorspace { newOutputSpace, false, /*inParam=*/true }, kParamOutputSpaceLabel);
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamOutputSpaceSet);
        param->setEvaluateOnChange(false);
        param->setAnimates(false);
        param->setIsSecretAndDisabled(true);
        param->setDefault(false);
        if (page) {
            page->addChild(*param);
        }
    }
    GenericOCIO::describeInContextContext(desc, context, page);
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kOCIOHelpButton);
        param->setLabel(kOCIOHelpButtonLabel);
        param->setHint(kOCIOHelpButtonHint);
        if (page) {
            page->addChild(*param);
        }
    }
#endif

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamInputPremult);
        param->setLabel(kParamInputPremultLabel);
        param->setAnimates(true);
        param->setHint(kParamInputPremultHint);
        assert(param->getNOptions() == eImageOpaque);
        param->appendOption(premultString(eImageOpaque), kParamInputPremultOptionOpaqueHint);
        assert(param->getNOptions() == eImagePreMultiplied);
        param->appendOption(premultString(eImagePreMultiplied), kParamInputPremultOptionPreMultipliedHint);
        assert(param->getNOptions() == eImageUnPreMultiplied);
        param->appendOption(premultString(eImageUnPreMultiplied), kParamInputPremultOptionUnPreMultipliedHint);
        param->setDefault(eImagePreMultiplied); // images should be premultiplied in a compositing context
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ofxsPremultDescribeParamChanged(desc, kParamInputPremultSet, page);
    }

    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamClipInfo);
        param->setLabel(kParamClipInfoLabel);
        param->setHint(kParamClipInfoHint);
        if (page) {
            page->addChild(*param);
        }
    }

    ///////////Frame range choosal
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamFrameRange);
        param->setLabel(kParamFrameRangeLabel);
        param->setHint(kParamFrameRangeHint);
        param->appendOption(kParamFrameRangeOptionUnion);
        param->appendOption(kParamFrameRangeOptionBounds);
        param->appendOption(kParamFrameRangeOptionManual);
        param->setAnimates(true);
        param->setDefault(1);
        if (page) {
            page->addChild(*param);
        }
    }

    /////////////First frame
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamFirstFrame);
        param->setLabel(kParamFirstFrameLabel);
        // param->setIsSecretAndDisabled(true); // done in the plugin constructor
        param->setAnimates(true);
        if (page) {
            page->addChild(*param);
        }
    }

    ////////////Last frame
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamLastFrame);
        param->setLabel(kParamLastFrameLabel);
        // param->setIsSecretAndDisabled(true); // done in the plugin constructor
        param->setAnimates(true);
        if (page) {
            page->addChild(*param);
        }
    }

    // sublabel
    if (gHostIsNatron) {
        StringParamDescriptor* param = desc.defineStringParam(kNatronOfxParamStringSublabelName);
        param->setIsSecretAndDisabled(true); // always secret
        param->setIsPersistent(false);
        param->setEvaluateOnChange(false);
        // param->setDefault();
        if (page) {
            page->addChild(*param);
        }
    }

    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamGuessedParams);
        param->setEvaluateOnChange(false);
        param->setAnimates(false);
        param->setIsSecretAndDisabled(true);
        param->setDefault(false);
        if (page) {
            page->addChild(*param);
        }
    }

    return page;
} // GenericWriterDescribeInContextBegin

void
GenericWriterDescribeInContextEnd(ImageEffectDescriptor& /*desc*/,
                                  ContextEnum /*context*/,
                                  PageParamDescriptor* /*page*/)
{
}

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT
