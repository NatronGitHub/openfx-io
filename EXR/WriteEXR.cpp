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
 * OFX exr Writer plugin.
 * Writes a an output image using the OpenEXR library.
 */

#include <iterator> // std::size()
#include <memory>

#include "ofxsFileOpen.h"
#include "ofxsMacros.h"

GCC_DIAG_OFF(deprecated)
#include <ImathBox.h>
#include <ImfArray.h>
#include <ImfChannelList.h>
#include <ImfCompression.h>
#include <ImfFloatAttribute.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfOutputFile.h>
#include <half.h>
GCC_DIAG_ON(deprecated)

#include "GenericOCIO.h"
#include "GenericWriter.h"
#include "ExrThreads.h"

using namespace OFX;
using namespace OFX::IO;
#ifdef OFX_IO_USING_OCIO
namespace OCIO = OCIO_NAMESPACE;
#endif

using std::string;
using std::vector;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "WriteEXR"
#define kPluginGrouping "Image/Writers"
#define kPluginDescription "Write images using OpenEXR."
#define kPluginIdentifier "fr.inria.openfx.WriteEXR"
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 1 // Increment this when you have fixed a bug or made it faster.
#define kPluginEvaluation 10 // plugin quality from 0 (bad) to 100 (perfect) or -1 if not evaluated

#define kParamWriteEXRCompression "compression"
#define kParamWriteEXRDataType "dataType"

#ifndef OPENEXR_IMF_NAMESPACE
#define OPENEXR_IMF_NAMESPACE Imf
#endif

#define kSupportsRGBA true
#define kSupportsRGB true
#define kSupportsAlpha true
#define kSupportsXY false

namespace Imf_ = OPENEXR_IMF_NAMESPACE;

namespace Exr {
static const char* compressionNames[6] = {
    "No compression",
    "Zip (1 scanline)",
    "Zip (16 scanlines)",
    "PIZ Wavelet (32 scanlines)",
    "RLE",
    "B44"
};
static const char* compressionEnums[6] = {
    "no",
    "zips",
    "zip",
    "piz",
    "rle",
    "b44"
};
static Imf_::Compression
stringToCompression(const string& str)
{
    if (str == compressionNames[0]) {
        return Imf_::NO_COMPRESSION;
    } else if (str == compressionNames[1]) {
        return Imf_::ZIPS_COMPRESSION;
    } else if (str == compressionNames[2]) {
        return Imf_::ZIP_COMPRESSION;
    } else if (str == compressionNames[3]) {
        return Imf_::PIZ_COMPRESSION;
    } else if (str == compressionNames[4]) {
        return Imf_::RLE_COMPRESSION;
    } else {
        return Imf_::B44_COMPRESSION;
    }
}

static const char* depthNames[2] = {
    "16 bit half", "32 bit float"
};
static const char* depthEnums[2] = {
    "16f", "32f"
};
static int
depthNameToInt(const string& name)
{
    if (name == depthNames[0]) {
        return 16;
    } else {
        return 32;
    }
}
}

class WriteEXRPlugin
    : public GenericWriterPlugin {
    // counts this instance among the users of OpenEXR's global thread pool: the first one starts it, the last one
    // stops it on MS Windows (ExrThreads.h). (A member of this class: the base class doesn't use the pool.)
    ExrThreadsUser _exrThreads;

public:
    WriteEXRPlugin(OfxImageEffectHandle handle, const vector<string>& extensions);

    virtual ~WriteEXRPlugin();

    // virtual void changedParam(const InstanceChangedArgs &args, const string &paramName);

private:
    virtual void encode(const string& filename,
                        const OfxTime time,
                        const string& viewName,
                        const float* pixelData,
                        const OfxRectI& bounds,
                        const OfxPointD& renderScale,
                        const float pixelAspectRatio,
                        const int pixelDataNComps,
                        const int dstNCompsStartIndex,
                        const int dstNComps,
                        const int rowBytes) OVERRIDE FINAL;
    virtual bool isImageFile(const string& fileExtension) const OVERRIDE FINAL;
    virtual PreMultiplicationEnum getExpectedInputPremultiplication() const OVERRIDE FINAL { return eImagePreMultiplied; }

    virtual void onOutputFileChanged(const string& newFile, bool setColorSpace) OVERRIDE FINAL;
    virtual void checkChoiceParams(std::optional<double> time) OVERRIDE FINAL;

    /**
     * @brief Does the given filename support alpha channel.
     **/
    virtual bool supportsAlpha(const std::string&) const OVERRIDE FINAL { return kSupportsRGBA; }

    ChoiceParam* _compression;
    ChoiceParam* _bitDepth;
};

WriteEXRPlugin::WriteEXRPlugin(OfxImageEffectHandle handle,
                               const vector<string>& extensions)
    : GenericWriterPlugin(handle, extensions, kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha)
    , _compression(NULL)
    , _bitDepth(NULL)
{
    _compression = fetchChoiceParam(kParamWriteEXRCompression);
    _bitDepth = fetchChoiceParam(kParamWriteEXRDataType);
}

WriteEXRPlugin::~WriteEXRPlugin()
{
}

// void WriteEXRPlugin::changedParam(const InstanceChangedArgs &/*args*/, const string &paramName)
//{
// }

void
WriteEXRPlugin::checkChoiceParams(std::optional<double> time)
{
    // (read as encode() reads them)
    checkChoiceValue(*this, *_compression, _compression->getValue());
    checkChoiceValue(*this, *_bitDepth, _bitDepth->getValue());
    GenericWriterPlugin::checkChoiceParams(time);
}

void
WriteEXRPlugin::encode(const string& filename,
                       const OfxTime time,
                       const string& /*viewName*/,
                       const float* pixelData,
                       const OfxRectI& bounds,
                       const OfxPointD& renderScale,
                       const float pixelAspectRatio,
                       const int pixelDataNComps,
                       const int /*dstNCompsStartIndex*/,
                       const int /*dstNComps*/,
                       const int rowBytes)
{
    /// FIXME: WriteEXR should not disregard dstNComps

    if ((pixelDataNComps != 4) && (pixelDataNComps != 3) && (pixelDataNComps != 1)) {
        persistentErrorAndThrow(*this, "EXR: can only write RGBA, RGB, or Alpha components images");
    }

    assert(pixelDataNComps);

    // If the file exists (which means "overwrite" was checked), remove it first.
    // See https://github.com/NatronGitHub/Natron/issues/666
    if (OFX::exists_utf8(filename.c_str())) {
        OFX::remove_utf8(filename.c_str());
    }

    // (checkChoiceParams() checked the values, read the same way; the defaults are for an edit since, on another
    // thread)
    int compressionIndex = _compression->getValue();
    if ( (compressionIndex < 0) || ( compressionIndex >= static_cast<int>( std::size(Exr::compressionNames) ) ) ) {
        compressionIndex = 0;
    }
    int depthIndex = _bitDepth->getValue();
    if ( (depthIndex < 0) || ( depthIndex >= static_cast<int>( std::size(Exr::depthNames) ) ) ) {
        depthIndex = 0;
    }

    try {
        Imf_::Compression compression(Exr::stringToCompression(Exr::compressionNames[compressionIndex]));

        int depth = Exr::depthNameToInt(Exr::depthNames[depthIndex]);
        Imath::Box2i exrDataW;

        exrDataW.min.x = bounds.x1;
        exrDataW.min.y = bounds.y1;
        exrDataW.max.x = bounds.x2 - 1;
        exrDataW.max.y = bounds.y2 - 1;

        Imath::Box2i exrDispW;
        exrDispW.min.x = 0;
        exrDispW.min.y = 0;
        exrDispW.max.x = (bounds.x2 - bounds.x1) - 1; // (an inclusive bound, like exrDataW)
        exrDispW.max.y = (bounds.y2 - bounds.y1) - 1;

        Imf_::Header exrheader(exrDispW, exrDataW, pixelAspectRatio,
                               Imath::V2f(0, 0), 1, Imf_::INCREASING_Y, compression);
        if ((renderScale.x != 1.) || (renderScale.y != 1.)) {
            // A file written at a render scale other than 1 is Proxy File, at Proxy Scale (GenericWriter's
            // outputFile(), Natron#2413), which ReadEXR and ReadOIIO read to detect the scale of a proxy file
            // (kIOProxyScaleAttribute), as WriteOIIO writes it
            exrheader.insert(kIOProxyScaleAttribute, Imf_::FloatAttribute(static_cast<float>(_proxyScaleParam->getValueAtTime(time))));
        }

        Imf_::PixelType pixelType;
        if (depth == 32) {
            pixelType = Imf_::FLOAT;
        } else {
            assert(depth == 16);
            pixelType = Imf_::HALF;
        }

        const char* chanNames[4] = { "R", "G", "B", "A" };
        if (pixelDataNComps == 1) {
            chanNames[0] = chanNames[3];
        }
        for (int chan = 0; chan < pixelDataNComps; ++chan) {
            exrheader.channels().insert(chanNames[chan], Imf_::Channel(pixelType));
        }

        Imf_::OutputFile outputFile(filename.c_str(), exrheader);

        const int width = bounds.x2 - bounds.x1;
        // the half row buffer, reused for each row
        Imf_::Array2D<half> halfwriterow(pixelDataNComps, width);
        // OpenEXR's scan lines are written top to bottom (INCREASING_Y), OFX's rows are bottom to top
        for (int ofxY = bounds.y2 - 1; ofxY >= bounds.y1; --ofxY) {
            const float* src_pixels = (const float*)((const char*)pixelData + (ptrdiff_t)(ofxY - bounds.y1) * (ptrdiff_t)rowBytes);

            /*we create the frame buffer: a Slice's base is the address of pixel (0,0), the data window starts at
              exrDataW.min.x, and the y stride is 0 (one scan line at a time)*/
            Imf_::FrameBuffer fbuf;
            if (depth == 32) {
                const size_t xStride = sizeof(float) * pixelDataNComps;
                for (int chan = 0; chan < pixelDataNComps; ++chan) {
                    fbuf.insert(chanNames[chan],
                                Imf_::Slice(Imf_::FLOAT,
                                            (char*)(src_pixels + chan) - (ptrdiff_t)exrDataW.min.x * (ptrdiff_t)xStride,
                                            xStride, 0));
                }
            } else {
                for (int chan = 0; chan < pixelDataNComps; ++chan) {
                    fbuf.insert(chanNames[chan],
                                Imf_::Slice(Imf_::HALF,
                                            (char*)(&halfwriterow[chan][0] - exrDataW.min.x),
                                            sizeof(halfwriterow[chan][0]), 0));
                    for (int i = 0; i < width; ++i) {
                        halfwriterow[chan][i] = src_pixels[(ptrdiff_t)i * pixelDataNComps + chan];
                    }
                }
            }
            outputFile.setFrameBuffer(fbuf);
            outputFile.writePixels(1);
        }
    } catch (const std::exception& e) {
        persistentErrorAndThrow(*this, string("OpenEXR error") + ": " + e.what());
    }
} // WriteEXRPlugin::encode

bool
WriteEXRPlugin::isImageFile(const string& /*fileExtension*/) const
{
    return true;
}

void
WriteEXRPlugin::onOutputFileChanged(const string& /*filename*/,
                                    bool setColorSpace)
{
    if (setColorSpace) {
#ifdef OFX_IO_USING_OCIO
        // Unless otherwise specified, exr files are assumed to be linear.
        _ocio->setOutputColorspace(OCIO::ROLE_SCENE_LINEAR);
#endif
    }
}

// unload: OpenEXR's global thread pool is stopped on MS Windows if no instance of its users is alive (see
// ReadEXRPluginFactory::unload())
mDeclareWriterPluginFactory(WriteEXRPluginFactory, { stopUnusedExrThreads(); }, false);
void
WriteEXRPluginFactory::load()
{
    _extensions.clear();
    _extensions.push_back("exr");
}

/** @brief The basic describe function, passed a plugin descriptor */
void
WriteEXRPluginFactory::describe(ImageEffectDescriptor& desc)
{
    GenericWriterDescribe(desc, eRenderFullySafe, _extensions, kPluginEvaluation, false, false);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginDescription(kPluginDescription);

    desc.setIsObsolete(true); // This plugin was superseded by WriteOIIO
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
WriteEXRPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                         ContextEnum context)
{
    // make some pages and to things in
    PageParamDescriptor* page = GenericWriterDescribeInContextBegin(desc, context,
                                                                    kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha,
                                                                    "scene_linear", "scene_linear", false);

    /////////Compression
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamWriteEXRCompression);
        param->setAnimates(true);
        for (int i = 0; i < 6; ++i) {
            param->appendOption(Exr::compressionNames[i], "", Exr::compressionEnums[i]);
        }
        param->setDefault(3);
        if (page) {
            page->addChild(*param);
        }
    }

    ////////Data type
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamWriteEXRDataType);
        param->setAnimates(true);
        for (int i = 0; i < 2; ++i) {
            param->appendOption(Exr::depthNames[i], "", Exr::depthEnums[i]);
        }
        param->setDefault(1);
        if (page) {
            page->addChild(*param);
        }
    }

    GenericWriterDescribeInContextEnd(desc, context, page);
}

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
WriteEXRPluginFactory::createInstance(OfxImageEffectHandle handle,
                                      ContextEnum /*context*/)
{
    WriteEXRPlugin* ret = new WriteEXRPlugin(handle, _extensions);

    ret->restoreStateFromParams();

    return ret;
}

static WriteEXRPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
