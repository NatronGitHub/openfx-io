/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2023 The Natron Developers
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

#include "OCIOPluginBase.h"

#include "IOUtility.h"
#include "ofxsImageEffect.h"
#include "ofxsMaskMix.h"

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

// was the premult checkbox set by the user? (then the input does not change it: some hosts connect the input of a loaded
// project with a user edit, not a plug-in edit as kOfxActionCreateInstance in ofxCore.h asks, #457)
#define kParamPremultSet "premultSet"

#if defined(OFX_SUPPORTS_OPENGLRENDER)
#define kParamEnableGPU "enableGPU"
#define kParamEnableGPULabel "Enable GPU Render"
#define kParamEnableGPUHint                                                                                                                                                              \
    "Enable GPU-based OpenGL render (only available when \"(Un)premult\" is not checked).\n"                                                                                             \
    "If the checkbox is checked but is not enabled (i.e. it cannot be unchecked), GPU render can not be enabled or disabled from the plugin and is probably part of the host options.\n" \
    "If the checkbox is not checked and is not enabled (i.e. it cannot be checked), GPU render is not available on this host."
#endif

OCIOPluginBase::OCIOPluginBase(OfxImageEffectHandle handle)
    : ImageEffect(handle)
    , _premult(fetchBooleanParam(kParamPremult))
    , _premultSet(fetchBooleanParam(kParamPremultSet))
    , _premultChannel(fetchChoiceParam(kParamPremultChannel))
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    , _enableGPU(fetchBooleanParam(kParamEnableGPU))
#endif
{
    assert(_premult && _premultSet && _premultChannel);
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    assert(_enableGPU);
#endif
}

OCIOPluginBase::~OCIOPluginBase() { }

static std::string
imageDescription(BitDepthEnum bitDepth,
                 PixelComponentEnum components)
{
    return std::string(mapBitDepthEnumToStr(bitDepth)) + ' ' + mapPixelComponentEnumToStr(components);
}

void
OCIOPluginBase::checkRenderImages(BitDepthEnum srcBitDepth,
                                  PixelComponentEnum srcComponents,
                                  BitDepthEnum dstBitDepth,
                                  PixelComponentEnum dstComponents,
                                  const OfxRectI& renderWindow,
                                  const OfxRectI& dstBounds)
{
    checkCopyImage(dstBitDepth, dstComponents);
    checkSameImages(srcBitDepth, srcComponents, dstBitDepth, dstComponents);
    checkRenderWindow(renderWindow, dstBounds);
}

void
OCIOPluginBase::checkCopyImage(BitDepthEnum dstBitDepth,
                               PixelComponentEnum dstComponents)
{
    if ((dstBitDepth != eBitDepthFloat)
        || ((dstComponents != ePixelComponentRGBA) && (dstComponents != ePixelComponentRGB) && (dstComponents != ePixelComponentAlpha))) {
        persistentErrorAndThrow(*this, "The image must be a 32-bit float RGBA, RGB or Alpha image (" + imageDescription(dstBitDepth, dstComponents) + ").");
    }
}

void
OCIOPluginBase::checkSameImages(BitDepthEnum srcBitDepth,
                                PixelComponentEnum srcComponents,
                                BitDepthEnum dstBitDepth,
                                PixelComponentEnum dstComponents)
{
    if ((srcBitDepth != dstBitDepth) || (srcComponents != dstComponents)) {
        persistentErrorAndThrow(*this, "The source and output images must have the same bit depth and components (source: "
                                    + imageDescription(srcBitDepth, srcComponents) + ", output: " + imageDescription(dstBitDepth, dstComponents) + ").");
    }
}

void
OCIOPluginBase::checkRenderWindow(const OfxRectI& renderWindow,
                                  const OfxRectI& bounds)
{
    if ((renderWindow.x1 < bounds.x1) || (renderWindow.x1 >= bounds.x2) || (renderWindow.y1 < bounds.y1) || (renderWindow.y1 >= bounds.y2)
        || (renderWindow.x2 <= bounds.x1) || (renderWindow.x2 > bounds.x2) || (renderWindow.y2 <= bounds.y1) || (renderWindow.y2 > bounds.y2)) {
        persistentErrorAndThrow(*this, "The render window is not in the image.");
    }
}

void
OCIOPluginBase::checkProcessorComponents(PixelComponentEnum components)
{
    if ((components != ePixelComponentRGBA) && (components != ePixelComponentRGB)) {
        persistentErrorAndThrow(*this, std::string("OCIO: invalid components (only RGB and RGBA are supported): ") + mapPixelComponentEnumToStr(components));
    }
}

// static
void
OCIOPluginBase::defineEnableGPUParam(ImageEffectDescriptor& desc, PageParamDescriptor* page)
{
    BooleanParamDescriptor* param = desc.defineBooleanParam(kParamEnableGPU);
    param->setLabel(kParamEnableGPULabel);
    param->setHint(kParamEnableGPUHint);
    const ImageEffectHostDescription& gHostDescription = *getImageEffectHostDescription();
    // Resolve advertises OpenGL support in its host description, but never calls render with OpenGL enabled
    if (gHostDescription.supportsOpenGLRender && (gHostDescription.hostName.compare(0, 14, "DaVinciResolve") != 0)) {
        // off by default: the CPU render is the reference, and the GPU render is opt-in
        param->setDefault(false);
        if (gHostDescription.APIVersionMajor * 100 + gHostDescription.APIVersionMinor < 104) {
            // Switching OpenGL render from the plugin was introduced in OFX 1.4
            param->setEnabled(false);
        }
    } else {
        param->setDefault(false);
        param->setEnabled(false);
    }

    if (page) {
        page->addChild(*param);
    }
}

// static
void
OCIOPluginBase::definePremultSetParam(ImageEffectDescriptor& desc, PageParamDescriptor* page)
{
    BooleanParamDescriptor* param = desc.defineBooleanParam(kParamPremultSet);
    param->setEvaluateOnChange(false);
    param->setAnimates(false);
    param->setIsSecretAndDisabled(true);
    param->setDefault(false);
    if (page) {
        page->addChild(*param);
    }
}

void
OCIOPluginBase::getPremultAndPremultChannelAtTime(double time, bool& premult, int& premultChannel)
{
    _premult->getValueAtTime(time, premult);
    _premultChannel->getValueAtTime(time, premultChannel);
}

bool
OCIOPluginBase::paramEffectsOpenGLAndTileSupport(const std::string& paramName)
{
    return paramName == kParamEnableGPU || paramName == kParamPremult;
}

void
OCIOPluginBase::setSupportsOpenGLAndTileInfo()
{
    setSupportsOpenGLAndTileInfo_internal(_premult->getValue(), _enableGPU->getValue());
}

void
OCIOPluginBase::setSupportsOpenGLAndTileInfoAtTime(double time)
{
    setSupportsOpenGLAndTileInfo_internal(_premult->getValueAtTime(time), _enableGPU->getValueAtTime(time));
}

void
OCIOPluginBase::setSupportsOpenGLAndTileInfo_internal(bool premult, bool enableGPU)
{
    _enableGPU->setEnabled(getImageEffectHostDescription()->supportsOpenGLRender && !premult);
    const bool supportsGL = !premult && enableGPU;
    setSupportsOpenGLRender(supportsGL);
    setSupportsTiles(!supportsGL);
}

void
OCIOPluginBase::changedSrcClip(Clip* srcClip)
{
    if (_premultSet->getValue()) {
        return;
    }
    if (srcClip->getPixelComponents() != ePixelComponentRGBA) {
        _premult->setValue(false);
    } else {
        switch (srcClip->getPreMultiplication()) {
        case eImageOpaque:
            _premult->setValue(false);
            break;
        case eImagePreMultiplied:
            _premult->setValue(true);
            break;
        case eImageUnPreMultiplied:
            _premult->setValue(false);
            break;
        }
    }
}

void
OCIOPluginBase::changedPremultParam(const InstanceChangedArgs& args, const std::string& paramName)
{
    // not when changedSrcClip() sets it (a plug-in edit). kOfxChangeUserEdited "includes undo/redos, resets and loading
    // values from files or presets" (ofxCore.h): an undo or a reset sets the flag too, and in a host that reports each
    // loaded param so, every loaded project keeps its premult checkbox.
    if ((paramName == kParamPremult) && (args.reason == eChangeUserEdit)) {
        _premultSet->setValue(true);
    }
}

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT
