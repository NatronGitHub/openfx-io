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

#include <algorithm> // std::max, std::min
#include <cstddef> // std::ptrdiff_t
#include <cstdio> // printf
#include <cstring> // std::memcpy
#include <memory> // std::unique_ptr

#include "IOUtility.h"
#include "ofxsCoords.h"
#include "ofxsCopier.h"
#include "ofxsImageEffect.h"
#include "ofxsMaskMix.h"
#include "ofxsRGBAProcessing.h" // ofxsPremultDescribeParamChanged

namespace OCIO = OCIO_NAMESPACE;

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

bool
ocioWorkingSpaceIsSceneLinear(const OCIO::ConstConfigRcPtr& config,
                              const std::string& workingSpace)
{
    if (workingSpace.empty() || (workingSpace == OCIO::ROLE_SCENE_LINEAR)) {
        return true;
    }
    const OCIO::ConstColorSpaceRcPtr ws = config->getColorSpace(workingSpace.c_str());
    const OCIO::ConstColorSpaceRcPtr sceneLinear = config->getColorSpace(OCIO::ROLE_SCENE_LINEAR);

    return ws && sceneLinear && !std::strcmp(ws->getName(), sceneLinear->getName());
}

OCIOWorkingSpace
ocioWorkingSpaceAtTime(const GenericOCIO& ocio,
                       double time)
{
    OCIOWorkingSpace ws;
    if (ocio.hasInputColorspace()) {
        ocio.getInputColorspaceAtTime(time, ws.name);
    }
    ws.config = ocio.getConfig();
    if (!ws.config) {
        ws.config = OCIO::GetCurrentConfig(); // ($OCIO doesn't load: throws its error)
    }

    return ws;
}

OCIO::ConstTransformRcPtr
ocioInWorkingSpace(const OCIO::ConstConfigRcPtr& config,
                   const std::string& workingSpace,
                   const OCIO::ConstTransformRcPtr& transform)
{
    if (ocioWorkingSpaceIsSceneLinear(config, workingSpace)) {
        return transform;
    }
    OCIO::ColorSpaceTransformRcPtr toWorkingSpace = OCIO::ColorSpaceTransform::Create();
    toWorkingSpace->setSrc(OCIO::ROLE_SCENE_LINEAR);
    toWorkingSpace->setDst(workingSpace.c_str());
    OCIO::ColorSpaceTransformRcPtr fromWorkingSpace = OCIO::ColorSpaceTransform::Create();
    fromWorkingSpace->setSrc(workingSpace.c_str());
    fromWorkingSpace->setDst(OCIO::ROLE_SCENE_LINEAR);
    OCIO::GroupTransformRcPtr group = OCIO::GroupTransform::Create();
    group->appendTransform(toWorkingSpace);
    group->appendTransform(transform->createEditableCopy());
    group->appendTransform(fromWorkingSpace);

    return group;
}

// was the premult checkbox set by the user? (then the input does not change it: some hosts connect the input of a loaded
// project with a user edit, not a plug-in edit as kOfxActionCreateInstance in ofxCore.h asks, #457)
#define kParamPremultSet "premultSet"

#if defined(OFX_SUPPORTS_OPENGLRENDER)
#define kParamEnableGPU "enableGPU"
#define kParamEnableGPULabel "Enable GPU Render"
#define kParamEnableGPUHint                                                                                                                                                              \
    "Enable GPU-based OpenGL render (not available when \"(Un)premult\" is checked; the CPU renders while Mix is not 1 or a Mask is applied).\n"                                    \
    "If the checkbox is checked but is not enabled (i.e. it cannot be unchecked), GPU render can not be enabled or disabled from the plugin and is probably part of the host options.\n" \
    "If the checkbox is not checked and is not enabled (i.e. it cannot be checked), GPU render is not available on this host."
#endif

OCIOPluginBase::OCIOPluginBase(OfxImageEffectHandle handle,
                               bool maskMix,
                               MaskClampEnum maskClamp,
                               OCIOAlphaEnum alpha,
                               PremultRuleEnum premultRule)
    : ImageEffect(handle)
    , _srcClip(nullptr)
    , _dstClip(nullptr)
    , _maskClip(nullptr)
    , _mix(nullptr)
    , _maskApply(nullptr)
    , _maskInvert(nullptr)
    , _maskClamp(maskClamp)
    , _alpha(alpha)
    , _premultRule(premultRule)
    , _premult(fetchBooleanParam(kParamPremult))
    , _premultSet(fetchBooleanParam(kParamPremultSet))
    , _premultChannel(fetchChoiceParam(kParamPremultChannel))
    , _premultInvert(paramExists(kParamPremultInvert) ? fetchBooleanParam(kParamPremultInvert) : nullptr)
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    , _enableGPU(fetchBooleanParam(kParamEnableGPU))
    , _openGLContextData(nullptr)
#endif
{
    assert(_premult && _premultSet && _premultChannel);
    _dstClip = fetchClip(kOfxImageEffectOutputClipName);
    assert(_dstClip && (!_dstClip->isConnected() || _dstClip->getPixelComponents() == ePixelComponentRGBA || _dstClip->getPixelComponents() == ePixelComponentRGB));
    _srcClip = getContext() == eContextGenerator ? nullptr : fetchClip(kOfxImageEffectSimpleSourceClipName);
    assert((!_srcClip && getContext() == eContextGenerator) || (_srcClip && (!_srcClip->isConnected() || _srcClip->getPixelComponents() == ePixelComponentRGBA || _srcClip->getPixelComponents() == ePixelComponentRGB)));
    if (maskMix) {
        _maskClip = fetchClip(getContext() == eContextPaint ? "Brush" : "Mask");
        assert(!_maskClip || !_maskClip->isConnected() || _maskClip->getPixelComponents() == ePixelComponentAlpha);
        _mix = fetchDoubleParam(kParamMix);
        _maskApply = paramExists(kParamMaskApply) ? fetchBooleanParam(kParamMaskApply) : nullptr;
        _maskInvert = fetchBooleanParam(kParamMaskInvert);
        assert(_mix && _maskInvert);
    }
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    setSupportsOpenGLAndTileInfo();
#endif
}

OCIOPluginBase::~OCIOPluginBase() { }

// Copies the alpha of the float RGBA image src to the float RGBA image dst over window (in dst's bounds), bit for bit
// (memcpy: a NaN keeps its bits); 0 where src has no pixel (outside its bounds, as copyPixels() renders it). One
// address per row and image (the pixels of a row are contiguous, whatever the sign of the row bytes).
static void
copyAlpha(const Image& src,
          Image& dst,
          const OfxRectI& window)
{
    const OfxRectI& sb = src.getBounds();
    const int sx1 = std::max(window.x1, sb.x1);
    const int sx2 = std::min(window.x2, sb.x2);
    for (int y = window.y1; y < window.y2; ++y) {
        float* d = static_cast<float*>(dst.getPixelAddress(window.x1, y));
        if (!d) {
            continue;
        }
        const bool srcRow = (sb.y1 <= y) && (y < sb.y2) && (sx1 < sx2);
        const float* s = srcRow ? static_cast<const float*>(src.getPixelAddress(sx1, y)) : nullptr;
        for (int x = window.x1; x < window.x2; ++x, d += 4) {
            if (s && (sx1 <= x) && (x < sx2)) {
                std::memcpy(&d[3], &s[4 * (x - sx1) + 3], sizeof(float));
            } else {
                d[3] = 0.f;
            }
        }
    }
}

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
    if (!renderWindowInBounds(renderWindow, bounds)) {
        persistentErrorAndThrow(*this, "The render window is not in the image.");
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
OCIOPluginBase::describeInContextClips(ImageEffectDescriptor& desc,
                                       ContextEnum context,
                                       bool maskMix)
{
    ClipDescriptor* srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName);
    srcClip->addSupportedComponent(ePixelComponentRGBA);
    srcClip->addSupportedComponent(ePixelComponentRGB);
    srcClip->setTemporalClipAccess(false);
    srcClip->setSupportsTiles(kOCIOPluginSupportsTiles);
    srcClip->setIsMask(false);

    ClipDescriptor* dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
    dstClip->addSupportedComponent(ePixelComponentRGBA);
    dstClip->addSupportedComponent(ePixelComponentRGB);
    dstClip->setSupportsTiles(kOCIOPluginSupportsTiles);

    if (maskMix) {
        ClipDescriptor* maskClip = (context == eContextPaint) ? desc.defineClip("Brush") : desc.defineClip("Mask");
        maskClip->addSupportedComponent(ePixelComponentAlpha);
        maskClip->setTemporalClipAccess(false);
        if (context != eContextPaint) {
            maskClip->setOptional(true);
        }
        maskClip->setSupportsTiles(kOCIOPluginSupportsTiles);
        maskClip->setIsMask(true);
    }
}

// static
void
OCIOPluginBase::describeInContextParams(ImageEffectDescriptor& desc,
                                        PageParamDescriptor* page,
                                        bool maskMix,
                                        bool enableGPU,
                                        bool premultInvert,
                                        PremultRuleEnum premultRule)
{
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    if (enableGPU) {
        defineEnableGPUParam(desc, page);
    }
#else
    (void)enableGPU;
#endif
    ofxsPremultDescribeParams(desc, page, premultInvert, premultRule);
    ofxsPremultDescribeParamChanged(desc, kParamPremultSet, page);
    if (maskMix) {
        ofxsMaskMixDescribeParams(desc, page);
    }
}

void
OCIOPluginBase::getPremultAndPremultChannelAtTime(double time, bool& premult, int& premultChannel)
{
    _premult->getValueAtTime(time, premult);
    _premultChannel->getValueAtTime(time, premultChannel);
    if (premult) {
        // (the render reads this component of each pixel: a value out of range fails it)
        checkChoiceValue(*this, *_premultChannel, premultChannel);
    }
}

bool
OCIOPluginBase::maskApplied(std::optional<double> time,
                            bool keyed) const
{
    if (!_maskClip || !_maskClip->isConnected()) {
        return false;
    }
    if (!_maskApply) {
        return true;
    }

    return (keyed && (_maskApply->getNumKeys() > 0)) || (time ? _maskApply->getValueAtTime(*time) : _maskApply->getValue());
}

bool
OCIOPluginBase::maskMixActive(std::optional<double> time,
                              bool keyed) const
{
    if (!_mix) {
        return false;
    }
    const double mix = time ? _mix->getValueAtTime(*time) : _mix->getValue();

    // the render clamps Mix to [0, 1] (eMixClamp): a Mix above 1 is 1, no mix
    return (keyed && (_mix->getNumKeys() > 0)) || (OFX::ofxsMixClamped(mix, OFX::MixClampEnum::eMixClamp) != 1.) ||
           maskApplied(time, keyed);
}

bool
OCIOPluginBase::isMaskMixIdentity(const IsIdentityArguments& args,
                                  Clip*& identityClip) const
{
    if (!_mix) {
        return false;
    }
    double mix;
    _mix->getValueAtTime(args.time, mix);

    // the render clamps Mix to [0, 1] (eMixClamp): a Mix below 0 is 0, the source
    if (OFX::ofxsMixClamped(mix, OFX::MixClampEnum::eMixClamp) == 0.) {
        identityClip = _srcClip;

        return true;
    }

    if (maskApplied(args.time)) {
        bool maskInvert;
        _maskInvert->getValueAtTime(args.time, maskInvert);
        if (!maskInvert) {
            OfxRectI maskRoD;
            Coords::toPixelEnclosing(_maskClip->getRegionOfDefinition(args.time), args.renderScale, _maskClip->getPixelAspectRatio(), &maskRoD);
            // effect is identity if the renderWindow doesn't intersect the mask RoD
            if (!Coords::rectIntersection<OfxRectI>(args.renderWindow, maskRoD, 0)) {
                identityClip = _srcClip;

                return true;
            }
        }
    }

    return false;
}

void
OCIOPluginBase::changedClip(const InstanceChangedArgs& args,
                            const std::string& clipName)
{
    if ((clipName == kOfxImageEffectSimpleSourceClipName) && _srcClip && (args.reason == eChangeUserEdit)) {
        changedSrcClip(_srcClip);
    }
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    if (_maskClip && (clipName == _maskClip->getName())) {
        setSupportsOpenGLAndTileInfoAtTime(args.time);
    }
#endif
}

void
OCIOPluginBase::changedParam(const InstanceChangedArgs& args,
                             const std::string& paramName)
{
    if (!instanceIsReady()) {
        // (#549: nothing is lost, see instanceIsReady())
        return;
    }
    // clears the persistent message, and sets the config error again at the end (#728)
    ChangedParamMessages messages(*this);
    changedPremultParam(args, paramName); // (#457)
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    if (paramEffectsOpenGLAndTileSupport(paramName)) {
        setSupportsOpenGLAndTileInfoAtTime(args.time);
    }
#endif
    changedOCIOParam(args, paramName, messages);
}

// static
bool
OCIOPluginBase::paramEffectsOpenGLAndTileSupport(const std::string& paramName)
{
    return paramName == kParamEnableGPU || paramName == kParamPremult || paramName == kParamMix || paramName == kParamMaskApply;
}

void
OCIOPluginBase::setSupportsOpenGLAndTileInfo()
{
    // (an animated (Un)premult may be checked at another time: the CPU renders then, as for Mix and Apply Mask)
    setSupportsOpenGLAndTileInfo_internal(_premult->getValue() || (_premult->getNumKeys() > 0), _enableGPU->getValue(), maskMixActive(std::nullopt, /*keyed=*/true));
}

void
OCIOPluginBase::setSupportsOpenGLAndTileInfoAtTime(double time)
{
    setSupportsOpenGLAndTileInfo_internal(_premult->getValueAtTime(time) || (_premult->getNumKeys() > 0), _enableGPU->getValueAtTime(time), maskMixActive(time, /*keyed=*/true));
}

void
OCIOPluginBase::setSupportsOpenGLAndTileInfo_internal(bool premult,
                                                      bool enableGPU,
                                                      bool maskMix)
{
    _enableGPU->setEnabled(getImageEffectHostDescription()->supportsOpenGLRender && !premult);
    // renderGPU() applies neither the mix nor the mask: the CPU renders then
    const bool supportsGL = !premult && enableGPU && !maskMix;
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

OCIOPluginBase::ChangedParamMessages::ChangedParamMessages(OCIOPluginBase& effect)
    : _effect(effect)
{
    _effect.clearPersistentMessage();
}

OCIOPluginBase::ChangedParamMessages::~ChangedParamMessages()
{
    // (a destructor must not throw, C.36: the message is best effort, e.g. if the param suite fails)
    try {
        const PersistentMessage message = _effect.configMessage();
        if (!message.text.empty() && (_effect.setPersistentMessage(message.type, "", message.text) == Message::eMessageReplyFailed) && _send) {
            _effect.sendMessage(message.type, "", message.text);
        }
    } catch (...) {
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

// the copiers of copyPixelData(), by number of components
template <int nComponents>
using UnPremultCopier = PixelCopierUnPremult<float, nComponents, 1, float, nComponents, 1>;
template <int nComponents>
using PremultCopier = PixelCopierPremult<float, nComponents, 1, float, nComponents, 1>;
template <int nComponents>
using MaskMixCopier = PixelCopierMaskMix<float, nComponents, 1, true>;
template <int nComponents>
using PremultMaskMixCopier = PixelCopierPremultMaskMix<float, nComponents, 1, float, nComponents, 1>;

void
OCIOPluginBase::setupAndCopy(PixelProcessorFilterBase& processor,
                             double time,
                             const Image* maskMixOrig,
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

    checkSameImages(srcPixelDepth, srcPixelComponents, dstPixelDepth, dstPixelComponents);

    // the mask, only for the copy that mixes with the source (OCIODisplay has no mask and no mix)
    const bool doMasking = maskMixOrig && maskApplied(time);
    std::unique_ptr<const Image> mask(doMasking ? _maskClip->fetchImage(time) : nullptr);
    if (doMasking) {
        bool maskInvert;
        _maskInvert->getValueAtTime(time, maskInvert);
        processor.doMasking(true);
        processor.setMaskImg(mask.get(), maskInvert, /*maskFringe=*/false, _maskClamp);
    }

    // set the images
    processor.setOrigImg(maskMixOrig);
    processor.setDstImg(dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstPixelDepth, dstRowBytes);
    processor.setSrcImg(srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcPixelDepth, srcRowBytes, 0);

    // set the render window
    processor.setRenderWindow(renderWindow, renderScale);

    bool premult;
    int premultChannel;
    getPremultAndPremultChannelAtTime(time, premult, premultChannel);
    double mix = 1.;
    if (maskMixOrig && _mix) {
        _mix->getValueAtTime(time, mix);
    }
    const bool premultInvert = premult && _premultInvert && _premultInvert->getValueAtTime(time);
    processor.setPremultMaskMix(premult, premultChannel, mix, premultInvert, _premultRule);

    // Call the base class process member, this will call the derived templated process code
    processor.process();
}

template <template <int> class Copier>
void
OCIOPluginBase::copyWith(double time,
                         const Image* maskMixOrig,
                         const OfxRectI& renderWindow,
                         const OfxPointD& renderScale,
                         const void* srcPixelData,
                         const OfxRectI& srcBounds,
                         PixelComponentEnum srcPixelComponents,
                         int srcPixelComponentCount,
                         BitDepthEnum srcBitDepth,
                         int srcRowBytes,
                         void* dstPixelData,
                         const OfxRectI& dstBounds,
                         PixelComponentEnum dstPixelComponents,
                         int dstPixelComponentCount,
                         BitDepthEnum dstBitDepth,
                         int dstRowBytes)
{
    if (dstPixelComponents == ePixelComponentRGBA) {
        Copier<4> fred(*this);
        setupAndCopy(fred, time, maskMixOrig, renderWindow, renderScale,
                     srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                     dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else if (dstPixelComponents == ePixelComponentRGB) {
        Copier<3> fred(*this);
        setupAndCopy(fred, time, maskMixOrig, renderWindow, renderScale,
                     srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                     dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else if (dstPixelComponents == ePixelComponentAlpha) {
        Copier<1> fred(*this);
        setupAndCopy(fred, time, maskMixOrig, renderWindow, renderScale,
                     srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                     dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } // switch
}

void
OCIOPluginBase::copyPixelData(bool unpremult,
                              bool premult,
                              const Image* maskMixOrig,
                              double time,
                              const OfxRectI& renderWindow,
                              const OfxPointD& renderScale,
                              const void* srcPixelData,
                              const OfxRectI& srcBounds,
                              PixelComponentEnum srcPixelComponents,
                              int srcPixelComponentCount,
                              BitDepthEnum srcBitDepth,
                              int srcRowBytes,
                              void* dstPixelData,
                              const OfxRectI& dstBounds,
                              PixelComponentEnum dstPixelComponents,
                              int dstPixelComponentCount,
                              BitDepthEnum dstBitDepth,
                              int dstRowBytes)
{
    assert(srcPixelData && dstPixelData);
    const bool maskmix = (maskMixOrig != nullptr);
    // do the rendering
    checkCopyImage(dstBitDepth, dstPixelComponents);
    if (!unpremult && !premult && !maskmix) {
        copyPixels(*this, renderWindow, renderScale,
                   srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                   dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else if (unpremult && !premult && !maskmix) {
        copyWith<UnPremultCopier>(time, maskMixOrig, renderWindow, renderScale,
                                  srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                                  dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else if (!unpremult && premult && !maskmix) {
        copyWith<PremultCopier>(time, maskMixOrig, renderWindow, renderScale,
                                srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                                dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else if (!unpremult && !premult && maskmix) {
        copyWith<MaskMixCopier>(time, maskMixOrig, renderWindow, renderScale,
                                srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                                dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else if (!unpremult && premult && maskmix) {
        copyWith<PremultMaskMixCopier>(time, maskMixOrig, renderWindow, renderScale,
                                       srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                                       dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else {
        // (render() never asks for both an unpremult and a premult)
        assert(false);
        throwSuiteStatusException(kOfxStatFailed);
    }
} // OCIOPluginBase::copyPixelData

void
OCIOPluginBase::apply(const OCIO::ConstProcessorRcPtr& proc,
                      double time,
                      const OfxRectI& renderWindow,
                      const OfxPointD& renderScale,
                      float* pixelData,
                      const OfxRectI& bounds,
                      PixelComponentEnum pixelComponents,
                      int pixelComponentCount,
                      int rowBytes)
{
    // (render() checked the render window; OCIOProcessor::preProcess() checks the components)
    if (proc) { // (else the identity)
        GenericOCIO::applyProcessor(*this, proc, _alpha == OCIOAlphaEnum::eAlphaKept, renderWindow, renderScale, pixelData, bounds, pixelComponents,
                                    pixelComponentCount, rowBytes);
    }
    if (overlayAtTime(time) == OCIOOverlayEnum::eOverlayMatte) {
        applyMatteOverlay(renderWindow, pixelData, bounds, pixelComponentCount, rowBytes);
    }
}

// The Matte overlay (OCIOOverlayEnum, GenericOCIO.h) of the render window of the float RGBA or RGB image pixelData, in
// place: an RGB image has no alpha, which is taken as 1 (as OCIO's CPU processor takes it, see OCIOProcessor).
void
OCIOPluginBase::applyMatteOverlay(const OfxRectI& renderWindow,
                                  float* pixelData,
                                  const OfxRectI& bounds,
                                  int pixelComponentCount,
                                  int rowBytes)
{
    assert((pixelComponentCount == 3) || (pixelComponentCount == 4));
    for (int y = renderWindow.y1; y < renderWindow.y2; ++y) {
        float* pix = reinterpret_cast<float*>(reinterpret_cast<char*>(pixelData) + (std::ptrdiff_t)(y - bounds.y1) * rowBytes)
            + (std::ptrdiff_t)(renderWindow.x1 - bounds.x1) * pixelComponentCount;
        for (int x = renderWindow.x1; x < renderWindow.x2; ++x, pix += pixelComponentCount) {
            // the lerp form keeps an infinite colour infinite (r + (1 - r) * h is NaN at r = inf, h = 0)
            const float h = 0.5f * ((pixelComponentCount == 4) ? pix[3] : 1.f);
            pix[0] = pix[0] * (1.f - h) + h;
            pix[1] = pix[1] * (1.f - h);
            pix[2] = pix[2] * (1.f - h);
        }
    }
}

#if defined(OFX_SUPPORTS_OPENGLRENDER)

/*
 * Action called when an effect has just been attached to an OpenGL
 * context.
 *
 * The purpose of this action is to allow a plugin to set up any data it may need
 * to do OpenGL rendering in an instance. For example...
 *  - allocate a lookup table on a GPU,
 *  - create an openCL or CUDA context that is bound to the host's OpenGL
 *    context so it can share buffers.
 */
void*
OCIOPluginBase::contextAttached(bool createContextData)
{
#ifdef DEBUG
    if (getImageEffectHostDescription()->isNatron && !createContextData) {
        std::printf("ERROR: Natron did not ask to create context data\n");
    }
#endif
    if (createContextData) {
        // This will load OpenGL functions the first time it is executed (thread-safe)
        return new OCIOOpenGLContextData;
    } else {
        if (_openGLContextData) {
#ifdef DEBUG
            std::printf("ERROR: contextAttached() called but context already attached\n");
#endif
            contextDetached(nullptr);
        }
        _openGLContextData = new OCIOOpenGLContextData;
    }

    return nullptr;
}

/*
 * Action called when an effect is about to be detached from an
 * OpenGL context
 *
 * The purpose of this action is to allow a plugin to deallocate any resource
 * allocated in \ref ::kOfxActionOpenGLContextAttached just before the host
 * decouples a plugin from an OpenGL context.
 * The host must call this with the same OpenGL context active as it
 * called with the corresponding ::kOfxActionOpenGLContextAttached.
 */
void
OCIOPluginBase::contextDetached(void* contextData)
{
    if (contextData) {
        OCIOOpenGLContextData* myData = (OCIOOpenGLContextData*)contextData;
        delete myData;
    } else {
        if (!_openGLContextData) {
#ifdef DEBUG
            std::printf("ERROR: contextDetached() called but no context attached\n");
#endif
        }
        delete _openGLContextData;
        _openGLContextData = nullptr;
    }
}

void
OCIOPluginBase::renderGPU(const RenderArguments& args)
{
    std::unique_ptr<Texture> srcImg(_srcClip->loadTexture(args.time));
    if (!srcImg.get()) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    checkBadRenderScaleOrField(srcImg, args);

    std::unique_ptr<Texture> dstImg(_dstClip->loadTexture(args.time));
    if (!dstImg.get()) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    checkBadRenderScaleOrField(dstImg, args);

    BitDepthEnum srcBitDepth = srcImg->getPixelDepth();
    PixelComponentEnum srcComponents = srcImg->getPixelComponents();
    BitDepthEnum dstBitDepth = dstImg->getPixelDepth();
    PixelComponentEnum dstComponents = dstImg->getPixelComponents();
    OfxRectI dstBounds = dstImg->getBounds();
    checkRenderImages(srcBitDepth, srcComponents, dstBitDepth, dstComponents, args.renderWindow, dstBounds);

    OCIOOpenGLContextData* contextData = nullptr;
    if (getImageEffectHostDescription()->isNatron && !args.openGLContextData) {
#ifdef DEBUG
        std::printf("ERROR: Natron did not provide the contextData pointer to the OpenGL render func.\n");
#endif
    }
    if (args.openGLContextData) {
        // host provided kNatronOfxImageEffectPropOpenGLContextData,
        // which was returned by kOfxActionOpenGLContextAttached
        contextData = (OCIOOpenGLContextData*)args.openGLContextData;
    } else {
        if (!_openGLContextData) {
            // Sony Catalyst Edit never calls kOfxActionOpenGLContextAttached
#ifdef DEBUG
            std::printf(("ERROR: OpenGL render() called without calling contextAttached() first. Calling it now.\n"));
#endif
            contextAttached(false);
            assert(_openGLContextData);
        }
        contextData = _openGLContextData;
    }
    if (!contextData) {
        throwSuiteStatusException(kOfxStatFailed);
    }
    // (setSupportsOpenGLAndTileInfo_internal() turns the OpenGL render off then, also while Mix or Apply Mask has keys:
    // this is the backstop for what the plug-in can't see, e.g. a Natron expression on Mix)
    if (maskMixActive(args.time, /*keyed=*/false)) {
        persistentErrorAndThrow(*this, "The GPU render applies neither the mix nor the mask: uncheck \"Enable GPU Render\", or set Mix to 1 and apply no mask.");
    }
    if (_premult->getValueAtTime(args.time)) {
        persistentErrorAndThrow(*this, "The GPU render does not (un)premultiply: uncheck \"Enable GPU Render\" or \"(Un)premult\".");
    }

    OCIO::ConstProcessorRcPtr proc = getProcessor(args.time);
    if (!proc) {
        // the identity: draw the source as is, as the CPU render copies it
        proc = processorOrFail([] {
            static const OCIO::ConstProcessorRcPtr identity = OCIO::Config::CreateRaw()->getProcessor(OCIO::MatrixTransform::Create());

            return identity;
        });
    }

    GenericOCIO::applyGL(srcImg.get(), proc, contextData, _alpha == OCIOAlphaEnum::eAlphaKept, overlayAtTime(args.time));
} // renderGPU

#endif // defined(OFX_SUPPORTS_OPENGLRENDER)

void
OCIOPluginBase::render(const RenderArguments& args)
{
    if (!_srcClip || !_dstClip) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    if (args.openGLEnabled) {
        renderGPU(args);

        return;
    }
#endif

    std::unique_ptr<const Image> srcImg(_srcClip->fetchImage(args.time));
    if (!srcImg.get()) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    checkBadRenderScaleOrField(srcImg, args);

    BitDepthEnum srcBitDepth = srcImg->getPixelDepth();
    PixelComponentEnum srcComponents = srcImg->getPixelComponents();

    std::unique_ptr<Image> dstImg(_dstClip->fetchImage(args.time));
    if (!dstImg.get()) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    checkBadRenderScaleOrField(dstImg, args);

    BitDepthEnum dstBitDepth = dstImg->getPixelDepth();
    PixelComponentEnum dstComponents = dstImg->getPixelComponents();
    OfxRectI dstBounds = dstImg->getBounds();
    checkRenderImages(srcBitDepth, srcComponents, dstBitDepth, dstComponents, args.renderWindow, dstBounds);

    const void* srcPixelData = nullptr;
    OfxRectI bounds;
    PixelComponentEnum pixelComponents;
    BitDepthEnum bitDepth;
    int srcRowBytes;
    getImageData(srcImg.get(), &srcPixelData, &bounds, &pixelComponents, &bitDepth, &srcRowBytes);
    int pixelComponentCount = srcImg->getPixelComponentCount();

    void* dstPixelData;
    OfxRectI dstImgBounds;
    PixelComponentEnum dstPixelComponents;
    BitDepthEnum dstPixelDepth;
    int dstRowBytes;
    getImageData(dstImg.get(), &dstPixelData, &dstImgBounds, &dstPixelComponents, &dstPixelDepth, &dstRowBytes);
    int dstPixelComponentCount = dstImg->getPixelComponentCount();

    // the processor of the conversion (an OCIO exception fails the render with its message), null for the identity
    const OCIO::ConstProcessorRcPtr proc = getProcessor(args.time);

    // With ePremultRuleReference, an identity transform (no processor, or a no-op one, as OCIOCDLTransform's default
    // grade, which isIdentity() reports too) without an overlay renders the source as it is, whatever (Un)premult, the
    // mask and the mix, as isIdentity() says and as the reference host's OCIO nodes do (black box: OCIOColorSpace from
    // a colorspace to itself, with unpremult, returns every pixel unchanged, those of alpha 0 or less, infinite or NaN
    // included), so that a host that renders anyway gets the same pass-through. The released versions
    // (ePremultRuleLegacy) keep their render, whose premult makes those pixels black.
    if ((_premultRule == PremultRuleEnum::ePremultRuleReference) && (!proc || proc->isNoOp()) && (overlayAtTime(args.time) == OCIOOverlayEnum::eOverlayNone)) {
        copyPixelData(false, false, nullptr, args.time, args.renderWindow, args.renderScale, srcPixelData, bounds, pixelComponents, pixelComponentCount, bitDepth, srcRowBytes, dstPixelData, dstImgBounds, dstPixelComponents, dstPixelComponentCount, dstPixelDepth, dstRowBytes);

        return;
    }

    // allocate temporary image
    int pixelBytes = pixelComponentCount * getComponentBytes(srcBitDepth);
    int tmpRowBytes = (args.renderWindow.x2 - args.renderWindow.x1) * pixelBytes;
    size_t memSize = (size_t)(args.renderWindow.y2 - args.renderWindow.y1) * (size_t)tmpRowBytes;
    ImageMemory mem(memSize, this);
    float* tmpPixelData = (float*)mem.lock();
    bool premult = _premult->getValueAtTime(args.time);

    // copy renderWindow to the temporary image
    copyPixelData(premult, false, nullptr, args.time, args.renderWindow, args.renderScale, srcPixelData, bounds, pixelComponents, pixelComponentCount, bitDepth, srcRowBytes, tmpPixelData, args.renderWindow, pixelComponents, pixelComponentCount, bitDepth, tmpRowBytes);

    /// do the color-space conversion
    apply(proc, args.time, args.renderWindow, args.renderScale, tmpPixelData, args.renderWindow, pixelComponents, pixelComponentCount, tmpRowBytes);

    // copy the color-converted window, and apply the mask and the mix (if the plug-in has them). With
    // ePremultRuleReference, the premult multiplies by the source's alpha and writes it (PixelCopierPremultMaskMix,
    // with the source as its orig image, also without the mask and mix params), not by the alpha that OCIO gave the
    // temporary image (OCIODisplay's gain and gamma apply to alpha).
    const bool premultBySource = premult && (_premultRule == PremultRuleEnum::ePremultRuleReference);
    copyPixelData(false, premult, (_mix || premultBySource) ? srcImg.get() : nullptr, args.time, args.renderWindow, args.renderScale, tmpPixelData, args.renderWindow, pixelComponents, pixelComponentCount, bitDepth, tmpRowBytes, dstPixelData, dstImgBounds, dstPixelComponents, dstPixelComponentCount, dstPixelDepth, dstRowBytes);

    if ((_alpha == OCIOAlphaEnum::eAlphaKept) && (dstPixelComponents == ePixelComponentRGBA)) {
        // the source's alpha, bit for bit: the mix and the (un)premultiplication may round it, and the mix makes a NaN
        // alpha 0 (ofxsMixValue). (The images are float RGBA: checkRenderImages().)
        copyAlpha(*srcImg, *dstImg, args.renderWindow);
    }
} // OCIOPluginBase::render

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT
