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
 * OCIOLookTransform plugin.
 * Apply a "look".
 */

#ifdef OFX_IO_USING_OCIO

// #include <iostream>
#include <memory>
#include <stdexcept> // std::runtime_error
#include <tuple> // std::tie
#ifdef DEBUG
#endif

#include "GenericOCIO.h"

#include <ofxNatron.h>
#include <ofxsMacros.h>

#include "IOUtility.h"
#include "OCIOPluginBase.h"
#include "ofxsMaskMix.h"
#include "OCIOProcessorCache.h"

using namespace OFX;
using namespace IO;

OFXS_NAMESPACE_ANONYMOUS_ENTER

using std::string;

#define kPluginName "OCIOLookTransformOFX"
#define kPluginGrouping "Color/OCIO"
#define kPluginDescription                                                         \
    "OpenColorIO LookTransform\n\n"                                                \
    "A 'look' is a named color transform, intended to modify the look of an "      \
    "image in a 'creative' manner (as opposed to a colorspace definion which "     \
    "tends to be technically/mathematically defined).\n\n"                         \
    "Examples of looks may be a neutral grade, to be applied to film scans "       \
    "prior to VFX work, or a per-shot DI grade decided on by the director, "       \
    "to be applied just before the viewing transform.\n\n"                         \
    "OCIOLooks must be predefined in the OpenColorIO configuration before usage, " \
    "and often reference per-shot/sequence LUTs/CCs.\n\n"                          \
    "See the \'Look Combination\' parameter for further syntax details.\n\n"       \
    "See opencolorio.org for look configuration customization examples."

#define kPluginIdentifier "fr.inria.openfx.OCIOLookTransform"
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
// Version 2 clamps the weight of the mask to [0, 1] (MaskClampEnum::eMaskClampWeight) and leaves alpha as it is
// (OCIOAlphaEnum::eAlphaKept); version 1 (obsolete, kept so that old projects render as before) does neither.
#define kPluginVersionMinorV1 2 // the minor version of version 1
#define kPluginVersionMajorMaskClamp 2 // the first major version that clamps the weight of the mask (ofxsMaskClampFromMajor)
static_assert(kPluginVersionMajorMaskClamp <= kPluginVersionMajor, "the first major version that clamps the mask weight must exist");
#define kPluginVersionMajorAlphaKept 2 // the first major version that leaves alpha as it is (ocioAlphaFromMajor)
static_assert(kPluginVersionMajorAlphaKept <= kPluginVersionMajor, "the first major version that keeps alpha must exist");
#define kPluginVersionMajorSceneLinear 2 // the first major version whose colorspaces default to scene_linear (ocioNewColorspaceFromMajor)
static_assert(kPluginVersionMajorSceneLinear <= kPluginVersionMajor, "the first major version that defaults to scene_linear must exist");

#define kSupportsTiles 1
#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kRenderThreadSafety eRenderFullySafe

#define kParamLookChoice "lookChoice"
#define kParamLookChoiceLabel "Look"
#define kParamLookChoiceHint "Look to apply (if \"Single Look\" is checked) or append to the Look Combination (when the \"Append\" button is pressed)."

#define kParamLookAppend "append"
#define kParamLookAppendLabel "Append Look to Combination"
#define kParamLookAppendHint "Append the selected Look to the Look Combination"

#define kParamSingleLook "singleLook"
#define kParamSingleLookLabel "Single Look"
#define kParamSingleLookHint "When checked, only the selected Look is applied. When not checked, the Look Combination is applied."

#define kParamLookCombination "lookCombination"
#define kParamLookCombinationLabel "Look Combination"
#define kParamLookCombinationHint                                                                        \
    "Specify the look(s) to apply.\n"                                                                    \
    "This may be empty, the name of a single look, or a combination of looks using the 'look syntax'.\n" \
    "If it is empty, no look is applied.\n"                                                              \
    "Look Syntax:\n"                                                                                     \
    "Multiple looks are combined with commas: 'firstlook, secondlook'\n"                                 \
    "Direction is specified with +/- prefixes: '+firstlook, -secondlook'\n"                              \
    "Missing look 'fallbacks' specified with |: 'firstlook, -secondlook | -secondlook'"

#define kParamDirection "direction"
#define kParamDirectionLabel "Direction"
#define kParamDirectionHint "Transform direction."
#define kParamDirectionOptionForward "Forward", "", "forward"
#define kParamDirectionOptionInverse "Inverse", "", "inverse"

namespace OCIO = OCIO_NAMESPACE;

static bool gHostIsNatron = false;

// ChoiceParamType may be ChoiceParamDescriptor or ChoiceParam
template <typename ChoiceParamType>
static void
buildLookChoiceMenu(OCIO::ConstConfigRcPtr config,
                    ChoiceParamType* choice)
{
    choice->resetOptions();
    if (!config) {
        return;
    }
    for (int i = 0; i < config->getNumLooks(); ++i) {
        const char *lookName = config->getLookNameByIndex(i);
        auto look = config->getLook(lookName);
        auto lookProcessSpace = std::string(look->getProcessSpace());
        auto optionName = std::string(lookName);
        // Add look process space to the option name if it is not linear.
        // Pre-2.6.0 OCIO config had "Filmic - " prefix for filmic process space.
        if ((lookProcessSpace != "linear") && !((lookProcessSpace == "Filmic Log") && (optionName.rfind("Filmic - ", 0) == 0))) {
            if (lookProcessSpace == "Filmic Log") {
                // To be compatible with pre-2.6.0 configs
                lookProcessSpace = "Filmic";
            }
            optionName = lookProcessSpace + " - " + optionName;
        }
        choice->appendOption(optionName);
    }
}

class OCIOLookTransformPlugin
    : public OCIOPluginBase {
public:
    OCIOLookTransformPlugin(OfxImageEffectHandle handle, MaskClampEnum maskClamp, OCIOAlphaEnum alpha, OCIONewColorspace newColorspace);

    virtual ~OCIOLookTransformPlugin();

private:
    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;

    /* override changedParam */
    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;


    // the host purges its caches: read the LUT files of the config again (#402)
    virtual void purgeCaches() OVERRIDE FINAL { _ocio->purgeCaches(); }

    // the error of the config of _ocio (#728)
    virtual PersistentMessage configMessage() const OVERRIDE FINAL
    {
        return { Message::eMessageError, _ocio ? _ocio->configError() : std::string() };
    }

    // override the rod call
    // virtual bool getRegionOfDefinition(const RegionOfDefinitionArguments &args, OfxRectD &rod) OVERRIDE FINAL;

    // override the roi call
    // virtual void getRegionsOfInterest(const RegionsOfInterestArguments &args, RegionOfInterestSetter &rois) OVERRIDE FINAL;

    // the processor of the look at time, or NULL if it is the identity
    virtual OCIO::ConstProcessorRcPtr getProcessor(OfxTime time) OVERRIDE FINAL;

    // do not need to delete these, the ImageEffect is managing them for us
    ChoiceParam* _lookChoice;
    PushButtonParam* _lookAppend;
    BooleanParam* _singleLook;
    StringParam* _lookCombination;
    ChoiceParam* _direction;

    std::unique_ptr<GenericOCIO> _ocio;

    // everything that the processor depends on
    struct ProcKey {
        OCIOConfigContextKey configContext; // _ocio's config, and the local context (the context params)
        string look;
        string inputSpace;
        string outputSpace;
        int direction = -1;

        auto tie() const { return std::tie(configContext, look, inputSpace, outputSpace, direction); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache; // (render threads)

};

OCIOLookTransformPlugin::OCIOLookTransformPlugin(OfxImageEffectHandle handle,
                                                 MaskClampEnum maskClamp,
                                                 OCIOAlphaEnum alpha,
                                                 OCIONewColorspace newColorspace)
    : OCIOPluginBase(handle, /*maskMix=*/true, maskClamp, alpha)
    , _lookChoice(NULL)
    , _lookAppend(NULL)
    , _singleLook(NULL)
    , _lookCombination(NULL)
    , _direction(NULL)
    , _ocio() // (set in the constructor body, #549)
{
    _lookChoice = fetchChoiceParam(kParamLookChoice);
    _lookAppend = fetchPushButtonParam(kParamLookAppend);
    _singleLook = fetchBooleanParam(kParamSingleLook);
    _lookCombination = fetchStringParam(kParamLookCombination);
    assert(_lookChoice && _lookAppend && _singleLook && _lookCombination);
    GenericOCIO::removeSavedKeys(_lookChoice); // (#544)
    GenericOCIO::removeSavedKeys(_lookCombination);
    _direction = fetchChoiceParam(kParamDirection);
    assert(_direction);

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    setSupportsOpenGLAndTileInfo();
#endif

    bool singleLook = _singleLook->getValue();
    _lookChoice->setEvaluateOnChange(singleLook);
    _lookCombination->setEnabled(!singleLook);
    _lookCombination->setEvaluateOnChange(!singleLook);

    // assigned only once constructed: its constructor sets the colorspace menus, and a host may send instanceChanged
    // for them during kOfxActionCreateInstance (#549), which changedParam() ignores while _ocio is NULL (not last: the
    // code below uses it)
    _ocio.reset(new GenericOCIO(this, OCIOColorspaceMenu::colorspaces, newColorspace));

    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = _ocio->getConfig();
    if (!config) {
        // secret should not be set on the descriptor, unless the parameter should *always* be secret
        _lookChoice->setIsSecretAndDisabled(true);
        _lookAppend->setIsSecretAndDisabled(true);
        _singleLook->setIsSecretAndDisabled(true);
    } else if (!_ocio->configIsDefault()) {
        if (gHostIsNatron) {
            // the choice menu can only be modified in Natron
            // Natron supports changing the entries in a choiceparam
            // Nuke (at least up to 8.0v3) does not
            buildLookChoiceMenu(config, _lookChoice);
        } else {
            _lookChoice->setIsSecretAndDisabled(true);
            _lookAppend->setIsSecretAndDisabled(true);
            _singleLook->setValue(true);
            _singleLook->setIsSecretAndDisabled(true);
        }
    }
}

OCIOLookTransformPlugin::~OCIOLookTransformPlugin()
{
}

OCIO::ConstProcessorRcPtr
OCIOLookTransformPlugin::getProcessor(OfxTime time)
{
    bool singleLook = _singleLook->getValueAtTime(time);
    string lookCombination;
    _lookCombination->getValueAtTime(time, lookCombination);
    if (_ocio->isIdentity(time) && !singleLook && lookCombination.empty()) {
        return OCIO::ConstProcessorRcPtr(); // isIdentity
    }

    AutoSetAndRestoreThreadLocale locale;
    const OCIO::ConstConfigRcPtr config = _ocio->getConfig();
    if (!config) {
        persistentErrorAndThrow(*this, _ocio->configFileError()); // (the text of configMessage())
    }

    string inputSpace;
    _ocio->getInputColorspaceAtTime(time, inputSpace);
    string look;
    // (the render fails on a Choice value out of range, rather than apply another option)
    if (singleLook) {
        const int lookChoice_i = _lookChoice->getValueAtTime(time);
        checkChoiceValue(*this, *_lookChoice, lookChoice_i);
        look = config->getLookNameByIndex(lookChoice_i);
    } else {
        look = lookCombination;
    }
    const int directioni = _direction->getValueAtTime(time);
    checkChoiceValue(*this, *_direction, directioni);
    string outputSpace;
    _ocio->getOutputColorspaceAtTime(time, outputSpace);
    return processorOrFail([&] {
        const OCIO::ConstContextRcPtr context = _ocio->getLocalContext(config, time);
        const ProcKey key { OCIOConfigContextKey(config, context), look, inputSpace, outputSpace, directioni };

        return _procCache.get(key, [&] {
            OCIO::TransformDirection direction;
            OCIO::LookTransformRcPtr transform = OCIO::LookTransform::Create();
            transform->setLooks(look.c_str());

            if (directioni == 0) {
                transform->setSrc(inputSpace.c_str());
                transform->setDst(outputSpace.c_str());
                direction = OCIO::TRANSFORM_DIR_FORWARD;
            } else {
                // The TRANSFORM_DIR_INVERSE applies an inverse for the end-to-end transform,
                // which would otherwise do dst->inv look -> src.
                // This is an unintuitive result for the artist (who would expect in, out to
                // remain unchanged), so we account for that here by flipping src/dst

                transform->setSrc(outputSpace.c_str());
                transform->setDst(inputSpace.c_str());
                direction = OCIO::TRANSFORM_DIR_INVERSE;
            }
            return config->getProcessor(context, transform, direction);
        });
    });
} // getProcessor

bool
OCIOLookTransformPlugin::isIdentity(const IsIdentityArguments& args,
                                    Clip*& identityClip,
                                    double& /*identityTime*/
                                    ,
                                    int& /*view*/, std::string& /*plane*/)
{
    if (_ocio->isIdentity(args.time)) {
        bool singleLook;
        _singleLook->getValueAtTime(args.time, singleLook);
        if (!singleLook) {
            string lookCombination;
            _lookCombination->getValueAtTime(args.time, lookCombination);
            if (lookCombination.empty()) {
                identityClip = _srcClip;

                return true;
            }
        }
    }

    return isMaskMixIdentity(args, identityClip);
}

void
OCIOLookTransformPlugin::changedParam(const InstanceChangedArgs& args,
                                      const string& paramName)
{
    if (!_ocio) {
        // #549: a host sent kOfxActionInstanceChanged for a setValue of the GenericOCIO constructor, during
        // kOfxActionCreateInstance, which is beyond the spec ("kOfxActionCreateInstance has been called on the
        // instance handle", ofxCore.h). Nothing is lost: GenericOCIO::changedParam() ignores its own setValues of the
        // menus (SettingColorspaces)
        return;
    }

    // clears the persistent message, and sets the config error again at the end (#728)
    const ChangedParamMessages messages(*this);
    changedPremultParam(args, paramName); // (#457)
    if (paramName == kParamLookAppend) {
        AutoSetAndRestoreThreadLocale locale;
        OCIO::ConstConfigRcPtr config = _ocio->getConfig();
        if (!config) {
            // no OCIO config (no $OCIO, or it failed to load): no look to append (it crashed)
            return;
        }
        string lookCombination;
        int lookChoice;
        _lookCombination->getValueAtTime(args.time, lookCombination);
        _lookChoice->getValueAtTime(args.time, lookChoice);
        string look = config->getLookNameByIndex(lookChoice);
        if (!look.empty()) {
            if (lookCombination.empty()) {
                lookCombination = look;
            } else {
                lookCombination += ", ";
                lookCombination += look;
            }
            _lookCombination->setValue(lookCombination);
        }
    } else if ((paramName == kParamSingleLook) && (args.reason == eChangeUserEdit)) {
        bool singleLook;
        _singleLook->getValueAtTime(args.time, singleLook);
        _lookChoice->setEvaluateOnChange(singleLook);
        _lookCombination->setEnabled(!singleLook);
        _lookCombination->setEvaluateOnChange(!singleLook);
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    } else if (paramEffectsOpenGLAndTileSupport(paramName)) {
        setSupportsOpenGLAndTileInfoAtTime(args.time);
#endif
    } else {
        _ocio->changedParam(args, paramName);
    }
    // this must be done after handling by GenericOCIO (to make sure the new config is loaded)
    if ((paramName == kOCIOParamConfigFile) && (args.reason == eChangeUserEdit)) {
        if (!_ocio->configIsDefault()) {
            if (gHostIsNatron) {
                // the choice menu can only be modified in Natron
                // Natron supports changing the entries in a choiceparam
                // Nuke (at least up to 8.0v3) does not
                AutoSetAndRestoreThreadLocale locale;
                OCIO::ConstConfigRcPtr config = _ocio->getConfig();
                buildLookChoiceMenu(config, _lookChoice);
            } else {
                _lookChoice->setIsSecretAndDisabled(true);
                _lookAppend->setIsSecretAndDisabled(true);
                _singleLook->setValue(true);
                _singleLook->setIsSecretAndDisabled(true);
            }
        }
    }
} // OCIOLookTransformPlugin::changedParam

mDeclarePluginFactoryVersioned(OCIOLookTransformPluginFactory, { ofxsThreadSuiteCheck(); }, {});

/** @brief The basic describe function, passed a plugin descriptor */
template <unsigned int majorVersion>
void
OCIOLookTransformPluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
{
    desc.setIsObsolete(majorVersion < kPluginVersionMajor);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginGrouping(kPluginGrouping);
    desc.setPluginDescription((majorVersion >= kPluginVersionMajorAlphaKept) ? kPluginDescription kOCIOPluginDescriptionAlphaKept : kPluginDescription);

    // add the supported contexts
    desc.addSupportedContext(eContextGeneral);
    desc.addSupportedContext(eContextFilter);
    desc.addSupportedContext(eContextPaint);

    // add supported pixel depths
    desc.addSupportedBitDepth(eBitDepthFloat);

    desc.setSupportsTiles(kSupportsTiles);
    desc.setSupportsMultiResolution(kSupportsMultiResolution);
    desc.setRenderThreadSafety(kRenderThreadSafety);

#ifdef OFX_SUPPORTS_OPENGLRENDER
    desc.setSupportsOpenGLRender(true);
#endif
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
template <unsigned int majorVersion>
void
OCIOLookTransformPluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
                                                                ContextEnum context)
{
    // Source clip only in the filter context
    // create the mandated source clip
    ClipDescriptor* srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName);

    srcClip->addSupportedComponent(ePixelComponentRGBA);
    srcClip->addSupportedComponent(ePixelComponentRGB);
    srcClip->setTemporalClipAccess(false);
    srcClip->setSupportsTiles(kSupportsTiles);
    srcClip->setIsMask(false);

    // create the mandated output clip
    ClipDescriptor* dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
    dstClip->addSupportedComponent(ePixelComponentRGBA);
    dstClip->addSupportedComponent(ePixelComponentRGB);
    dstClip->setSupportsTiles(kSupportsTiles);

    ClipDescriptor* maskClip = (context == eContextPaint) ? desc.defineClip("Brush") : desc.defineClip("Mask");
    maskClip->addSupportedComponent(ePixelComponentAlpha);
    maskClip->setTemporalClipAccess(false);
    if (context != eContextPaint) {
        maskClip->setOptional(true);
    }
    maskClip->setSupportsTiles(kSupportsTiles);
    maskClip->setIsMask(true);

    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");
    // insert OCIO parameters
    // (no default: the colorspaces of a new instance, ocioNewColorspaceFromMajor(), are always saved, #720)
    const OCIONewColorspace newColorspace = ocioNewColorspaceFromMajor(majorVersion, kPluginVersionMajorSceneLinear);
    GenericOCIO::describeInContextInput(desc, context, page, NULL, kOCIOParamInputSpaceLabel, OCIOColorspaceMenu::colorspaces, newColorspace);
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = OCIO::GetCurrentConfig();
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamSingleLook);
        param->setLabel(kParamSingleLookLabel);
        param->setHint(kParamSingleLookHint);
        if (config) {
            param->setDefault(true);
        } else {
            param->setDefault(false);
            // param->setEnabled(false); // done in constructor
        }
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamLookChoice);
        param->setLabel(kParamLookChoiceLabel);
        param->setHint(kParamLookChoiceHint);
        if (config) {
            buildLookChoiceMenu(config, param);
        } else {
            // param->setEnabled(false); // done in constructor
        }
        param->setAnimates(false); // (a look of the config, like the colorspaces, #544)
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamLookAppend);
        param->setLabel(kParamLookAppendLabel);
        param->setHint(kParamLookAppendHint);
        if (!config) {
            // param->setEnabled(false); // done in constructor
        }
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamLookCombination);
        param->setLabel(kParamLookCombinationLabel);
        param->setHint(kParamLookCombinationHint);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamDirection);
        param->setLabel(kParamDirectionLabel);
        param->setHint(kParamDirectionHint);
        param->appendOption(kParamDirectionOptionForward);
        param->appendOption(kParamDirectionOptionInverse);
        param->setDefault(0);
        if (page) {
            page->addChild(*param);
        }
    }
    GenericOCIO::describeInContextOutput(desc, context, page, NULL, kOCIOParamOutputSpaceLabel, OCIOColorspaceMenu::colorspaces, newColorspace);
    GenericOCIO::describeInContextContext(desc, context, page);
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kOCIOHelpLooksButton);
        param->setLabel(kOCIOHelpButtonLabel);
        param->setHint(kOCIOHelpButtonHint);
        if (page) {
            page->addChild(*param);
        }
    }

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    OCIOPluginBase::defineEnableGPUParam(desc, page);
#endif

    ofxsPremultDescribeParams(desc, page);
    OCIOPluginBase::definePremultSetParam(desc, page);
    ofxsMaskMixDescribeParams(desc, page);
} // OCIOLookTransformPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
template <unsigned int majorVersion>
ImageEffect*
OCIOLookTransformPluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                             ContextEnum /*context*/)
{
    return new OCIOLookTransformPlugin(handle, ofxsMaskClampFromMajor(this->getMajorVersion(), kPluginVersionMajorMaskClamp),
                                       ocioAlphaFromMajor(this->getMajorVersion(), kPluginVersionMajorAlphaKept),
                                       ocioNewColorspaceFromMajor(this->getMajorVersion(), kPluginVersionMajorSceneLinear));
}

static OCIOLookTransformPluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static OCIOLookTransformPluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
