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

#ifndef IO_OCIOPluginBase_h
#define IO_OCIOPluginBase_h

#include <optional>
#include <stdexcept>
#include <string>

#include "GenericOCIO.h"
#include "IOUtility.h"
#include "ofxsImageEffect.h"
#include "ofxsMaskMix.h" // MaskClampEnum, PremultRuleEnum

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

// The tiles support of the OCIO plug-ins' descriptors and of their clips (OCIOPluginBase::describeInContextClips())
#define kOCIOPluginSupportsTiles 1

// What the render of an OCIO plug-in does with alpha (#723)
enum class OCIOAlphaEnum {
    eAlphaProcessed, // OCIO processes the RGBA pixels (a transform may change alpha), also in the OpenGL render
    eAlphaKept, // OCIO sees an alpha of 1 (GenericOCIO's OCIOProcessor::setKeepAlpha(), and the keepAlpha shader of
                // GenericOCIO::applyGL()), and the output alpha is the source's (bit for bit on the CPU)
};

// The alpha of an instance whose major version is major, for a plug-in whose first major version that keeps alpha is
// firstKeptMajor: eAlphaKept from that major version on, eAlphaProcessed before it (the released versions, so that old
// projects render as before; the rules of ofxsMaskClampFromMajor(), ofxsMaskMix.h).
constexpr OCIOAlphaEnum
ocioAlphaFromMajor(unsigned int major,
                   unsigned int firstKeptMajor)
{
    return (major >= firstKeptMajor) ? OCIOAlphaEnum::eAlphaKept : OCIOAlphaEnum::eAlphaProcessed;
}

// The colorspace that a new instance whose major version is major gives its colorspace params (#720), for a plug-in
// whose first major version that defaults to the role scene_linear is firstSceneLinearMajor: from that major on, the
// role scene_linear, as the reference host's OCIO nodes (black-box runs with configs with and without the roles
// reference and scene_linear, 2026-12-19), or the config's default role, else its first colorspace, if the config has
// no scene_linear (where the reference host's node fails); before it, the role reference, the declared default of the
// version that Natron 2.5.0 shipped, so that its projects, which didn't save a colorspace left at that default, load as
// before with a config that has that role. (With a config without it, 2.5.0's default was another unresolved role
// name, scene_linear or default, the first role of canonicalizeColorSpace() that the config lacks; the name reference
// is kept, unresolved too, as before this version.)
inline OCIONewColorspace
ocioNewColorspaceFromMajor(unsigned int major,
                           unsigned int firstSceneLinearMajor)
{
    return (major >= firstSceneLinearMajor) ? OCIONewColorspace { "scene_linear", true } : OCIONewColorspace { "reference", false };
}

// The working space of OCIOCDLTransform and OCIOFileTransform (GenericOCIO::describeInContextWorkingSpace()), as the
// reference host's nodes have it (its docs: "Sets the color space in which the file is applied. The input is
// transformed from scene linear to the specified working space, the file color transform is applied, and then the
// result is transformed back to scene linear",
// https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociofiletransform.html and ociocdltransform.html)
#define kOCIOParamWorkingSpaceLabel "Working Space"
#define kOCIOParamWorkingSpaceHint                                                                                  \
    "The colorspace in which the transform is applied: the image is converted from the role scene_linear to the "   \
    "working space, the transform is applied, and the result is converted back to scene_linear. With scene_linear " \
    "(the default), the transform is applied to the image as it is."

// true if workingSpace is empty, the role scene_linear or its colorspace in config: the transform is then applied to
// the image as it is (also with a config without that role)
bool ocioWorkingSpaceIsSceneLinear(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& workingSpace);

// transform in workingSpace (see kOCIOParamWorkingSpaceHint): a group of the conversion from the role scene_linear of
// config to workingSpace, transform, and the conversion back; transform itself if ocioWorkingSpaceIsSceneLinear(). A
// workingSpace that is not in the config, or a config without scene_linear, makes the processor fail.
OCIO_NAMESPACE::ConstTransformRcPtr ocioInWorkingSpace(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                                                       const std::string& workingSpace,
                                                       const OCIO_NAMESPACE::ConstTransformRcPtr& transform);

// The config and the Working Space of OCIOCDLTransform and OCIOFileTransform at time: the config of ocio, or
// OCIO::GetCurrentConfig() if it has none (it throws the error of $OCIO), and the input colorspace param of ocio ("" if
// the effect doesn't have it, e.g. in version 1). Then apply ocioInWorkingSpace(config, name, transform).
struct OCIOWorkingSpace {
    OCIO_NAMESPACE::ConstConfigRcPtr config;
    std::string name;
};
OCIOWorkingSpace ocioWorkingSpaceAtTime(const GenericOCIO& ocio, double time);

// The sentence that the description of a version with eAlphaKept ends with
#define kOCIOPluginDescriptionAlphaKept "\n\nThe alpha channel is left unchanged: the transform sees an alpha of 1."

// The base of the OCIO plug-ins (OCIOCDLTransform, OCIOColorSpace, OCIODisplay, OCIOFileTransform, OCIOLogConvert,
// OCIOLookTransform, OCIONamedTransform). It owns their clips, the premult, mix and mask params, and their render: the
// source is unpremultiplied (if premult is checked) into a temporary image, the processor of getProcessor() is applied
// there, and the result is premultiplied, masked and mixed with the source into the output (with eAlphaKept, the
// output alpha is then the source's); or, with OpenGL, the processor is applied by GenericOCIO::applyGL().
class OCIOPluginBase : public ImageEffect {
public:
    // Defines the clips of describeInContext(): the Source and Output clips, RGBA or RGB, and with maskMix the Mask
    // clip (Brush in the paint context, where it is not optional), all with tiles.
    static void describeInContextClips(ImageEffectDescriptor& desc, ContextEnum context, bool maskMix);

    // Defines the params of the base, last in |page|: with enableGPU, the enableGPU param (defineEnableGPUParam());
    // the premult params and the secret premultSet param (was the premult checkbox set by the user?, see
    // changedSrcClip()), with the Invert param if premultInvert and the hint of premultRule
    // (ofxsPremultDescribeParams()); with maskMix, the params of ofxsMaskMixDescribeParams().
    static void describeInContextParams(ImageEffectDescriptor& desc, PageParamDescriptor* page, bool maskMix, bool enableGPU, bool premultInvert, PremultRuleEnum premultRule);

    // Defines the enableGPU param in |desc| and adds it as a child of |page| (every OCIO plug-in has it: OCIODisplay
    // defines it earlier in its page, the others through describeInContextParams()).
    static void defineEnableGPUParam(ImageEffectDescriptor& desc, PageParamDescriptor* page);

    virtual void render(const RenderArguments& args) OVERRIDE FINAL;

    // sets the premult checkbox from the source (see changedSrcClip()), and the OpenGL render support from the mask
    virtual void changedClip(const InstanceChangedArgs& args, const std::string& clipName) OVERRIDE FINAL;

    // The params of the base, then changedOCIOParam(): clears the persistent message and sets that of configMessage()
    // again at the end (ChangedParamMessages), records a user edit of the premult checkbox, and sets the OpenGL render
    // support after a change of a param that it depends on. Nothing while instanceIsReady() is false.
    virtual void changedParam(const InstanceChangedArgs& args, const std::string& paramName) OVERRIDE FINAL;

protected:
    // maskMix: the plug-in has a Mask clip (Brush in the paint context) and the params of ofxsMaskMixDescribeParams().
    // maskClamp: the clamp of the mask weight (ofxsMaskMix.h): eMaskClampWeight in the versions that clamp it, the
    // released versions keep eMaskClampNone, so that old projects render as before (eMaskClampNone without maskMix).
    // alpha: see OCIOAlphaEnum.
    // premultRule: the rule of the (un)premult (PremultRuleEnum, ofxsMaskMix.h): ePremultRuleReference in the versions
    // that use it (the multiplication by the source's alpha, which is kept bit for bit, and the Invert param of
    // ofxsPremultDescribeParams() if the plug-in defines it), the released versions keep ePremultRuleLegacy, so that
    // old projects render as before.
    OCIOPluginBase(OfxImageEffectHandle handle, bool maskMix, MaskClampEnum maskClamp, OCIOAlphaEnum alpha,
                   PremultRuleEnum premultRule);
    virtual ~OCIOPluginBase() override;

    // A param changed (see changedParam()): messages is its ChangedParamMessages.
    class ChangedParamMessages;
    virtual void changedOCIOParam(const InstanceChangedArgs& args, const std::string& paramName, ChangedParamMessages& messages) = 0;

    // false while changedParam() must ignore the changes: a host may report a change of a param that the constructor
    // of the effect makes during kOfxActionCreateInstance (#549), beyond the spec ("kOfxActionCreateInstance has been
    // called on the instance handle", ofxCore.h), before the effect is complete.
    virtual bool instanceIsReady() const { return true; }

    // The processor that render() applies at time, or a null pointer if the transform is the identity there (the
    // source is then copied). On error, sets a persistent message and throws kOfxStatFailed. Called on render threads.
    virtual OCIO_NAMESPACE::ConstProcessorRcPtr getProcessor(double time) = 0;

    // What the render does after the processor of getProcessor(time) (on render threads): eOverlayNone by default;
    // OCIODisplay's Matte overlay channel view (OCIOOverlayEnum, GenericOCIO.h), on the CPU and in the OpenGL render.
    virtual OCIOOverlayEnum overlayAtTime(double /*time*/) { return OCIOOverlayEnum::eOverlayNone; }

    // The identity of isIdentity() that comes from the mix and the mask (always false without maskMix): mix 0, or a
    // mask that is not inverted and doesn't intersect the render window. Sets identityClip to the source then.
    bool isMaskMixIdentity(const IsIdentityArguments& args, Clip*& identityClip) const;

    // A persistent message: its type, and its text ("": none)
    struct PersistentMessage {
        Message::MessageTypeEnum type = Message::eMessageError;
        std::string text;
    };

    // The message of an OCIO config that doesn't load: an error, or a warning if the plug-in renders with another
    // config; none (the default) if it loaded, or for the plug-ins that use the current config, which always loads.
    // OCIOCDLTransform, which uses the current config, gives the error of its CDL file instead (#755).
    // Called on the main thread.
    virtual PersistentMessage configMessage() const { return PersistentMessage(); }

    // Made by changedParam() first: clears the persistent message (else Nuke doesn't call render() after an error),
    // and sets the message of configMessage() again when it goes out of scope, after any param change (also one that
    // doesn't make the host render again, such as a Help button, #728).
    class ChangedParamMessages {
    public:
        explicit ChangedParamMessages(OCIOPluginBase& effect);
        ~ChangedParamMessages();
        ChangedParamMessages(const ChangedParamMessages&) = delete;
        ChangedParamMessages& operator=(const ChangedParamMessages&) = delete;

        // send: if the host doesn't take the persistent message (an OFX 1.4 host without OfxMessageSuiteV2, or one
        // that refuses it), the destructor sends it instead (sendMessage(), a modal dialog in Natron); off by default
        void sendIfNotPersistent(bool send) { _send = send; }

    private:
        OCIOPluginBase& _effect;
        bool _send = false;
    };

    // The processor that makeProcessor() returns, or, if it throws a std::runtime_error (an OCIO::Exception is one;
    // not OFX::Exception::Suite), persistentErrorAndThrow() with its message.
    template <typename F>
    auto processorOrFail(F&& makeProcessor) -> decltype(makeProcessor())
    {
        try {
            return makeProcessor();
        } catch (const std::runtime_error& e) {
            persistentErrorAndThrow(*this, e.what());
        }
    }

    // the Source clip (nullptr in the generator context)
    Clip* srcClip() const { return _srcClip; }

private:
    // do not need to delete these, the ImageEffect is managing them for us
    Clip* _srcClip; // (nullptr in the generator context)
    Clip* _dstClip;
    Clip* _maskClip; // (nullptr without maskMix)
    DoubleParam* _mix; // (nullptr without maskMix)
    BooleanParam* _maskApply; // (nullptr without maskMix, or if the host has no kParamMaskApply)
    BooleanParam* _maskInvert; // (nullptr without maskMix)
    const MaskClampEnum _maskClamp;
    const OCIOAlphaEnum _alpha;
    const PremultRuleEnum _premultRule;

    void getPremultAndPremultChannelAtTime(double time, bool& premult, int& premultChannel);

    // Returns true if |paramName| is the name of a parameter that influences the
    // value of the SupportsOpenGLRender & SupportsTiles properties.
    static bool paramEffectsOpenGLAndTileSupport(const std::string& paramName);

    // Sets SupportsOpenGLRender & SupportsTiles properties based on the
    // values of premult and enableGPU parameters, the mix and the mask (renderGPU() applies neither).
    void setSupportsOpenGLAndTileInfo();
    void setSupportsOpenGLAndTileInfoAtTime(double time);

    // Sets the premult checkbox from the premultiplication of the input, unless the user set it (#457).
    void changedSrcClip(Clip* srcClip);

    // Records that the user set the premult checkbox (changedParam()).
    void changedPremultParam(const InstanceChangedArgs& args, const std::string& paramName);

    // The checks of the images of the plug-ins (#494). Each fails the render with persistentErrorAndThrow():
    // kOfxStatFailed and a message, "something wrong, but no error code appropriate, plugin to post message", the code
    // that the OFX spec lists for render (ofxImageEffect.h, kOfxImageEffectActionRender; the plug-ins returned
    // kOfxStatErrFormat or kOfxStatErrValue, and no message).
    // - checkRenderImages(): render() and renderGPU(): checkCopyImage(), checkSameImages() and checkRenderWindow().
    // - checkCopyImage(): a float RGBA, RGB or Alpha image (copyPixelData()).
    // - checkSameImages(): the source and output images have the same depth and components (setupAndCopy()).
    // - checkRenderWindow(): the render window is in the image (bounds).
    // (OCIOProcessor::preProcess() checks that the image that apply() processes is RGBA or RGB.)
    void checkRenderImages(BitDepthEnum srcBitDepth,
                           PixelComponentEnum srcComponents,
                           BitDepthEnum dstBitDepth,
                           PixelComponentEnum dstComponents,
                           const OfxRectI& renderWindow,
                           const OfxRectI& dstBounds);
    void checkCopyImage(BitDepthEnum dstBitDepth, PixelComponentEnum dstComponents);
    void checkSameImages(BitDepthEnum srcBitDepth,
                         PixelComponentEnum srcComponents,
                         BitDepthEnum dstBitDepth,
                         PixelComponentEnum dstComponents);
    void checkRenderWindow(const OfxRectI& renderWindow, const OfxRectI& bounds);

    void setSupportsOpenGLAndTileInfo_internal(bool premult, bool enableGPU, bool maskMix);

    // Is the mask applied (connected, and "Apply mask" checked, if the host has it), at time, or now without a time?
    // keyed: also if "Apply mask" has keys (the OpenGL render support, an instance property, holds at every time).
    bool maskApplied(std::optional<double> time, bool keyed = false) const;
    // Does the render mix with the source (Mix is not 1) or apply the mask? keyed: also if Mix has keys (see maskApplied()).
    bool maskMixActive(std::optional<double> time, bool keyed) const;

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    /* The purpose of this action is to allow a plugin to set up any data it may need
       to do OpenGL rendering in an instance. */
    virtual void* contextAttached(bool createContextData) OVERRIDE FINAL;
    /* The purpose of this action is to allow a plugin to deallocate any resource
       allocated in \ref ::kOfxActionOpenGLContextAttached just before the host
       decouples a plugin from an OpenGL context. */
    virtual void contextDetached(void* contextData) OVERRIDE FINAL;

    void renderGPU(const RenderArguments& args);
#endif

    // Copies the render window of the source to the destination: unpremultiplied (unpremult), or premultiplied
    // (premult) and, if maskMixOrig (the source image) is not nullptr, masked and mixed with it (with the mask and mix
    // params; without them, Mix 1 and no mask), which with ePremultRuleReference gives the alpha of the premult; or as
    // is.
    void copyPixelData(bool unpremult,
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
                       int dstRowBytes);

    // copyPixelData() with Copier<4>, Copier<3> or Copier<1>, for an RGBA, RGB or Alpha destination
    template <template <int> class Copier>
    void copyWith(double time,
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
                  int dstRowBytes);

    // set up and run a copy processor (with the mix and the mask if maskMixOrig is not nullptr)
    void setupAndCopy(PixelProcessorFilterBase& processor,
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
                      int dstRowBytes);

    // applies proc (getProcessor(time)'s, null for the identity), then overlayAtTime(time), to the float image
    // pixelData, in place
    void apply(const OCIO_NAMESPACE::ConstProcessorRcPtr& proc, double time, const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds, PixelComponentEnum pixelComponents, int pixelComponentCount, int rowBytes);

    // OCIOOverlayEnum::eOverlayMatte on the render window of the float RGBA or RGB image pixelData, in place
    static void applyMatteOverlay(const OfxRectI& renderWindow, float* pixelData, const OfxRectI& bounds, int pixelComponentCount, int rowBytes);

    BooleanParam* _premult;
    BooleanParam* _premultSet;
    ChoiceParam* _premultChannel;
    BooleanParam* _premultInvert; // (nullptr in the versions without the Invert param)

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    BooleanParam* _enableGPU;
    OCIOOpenGLContextData* _openGLContextData; // (OpenGL-only) - the single openGL context, in case the host does not support kNatronOfxImageEffectPropOpenGLContextData
#endif
};

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT

#endif // IO_OCIOPluginBase_h
