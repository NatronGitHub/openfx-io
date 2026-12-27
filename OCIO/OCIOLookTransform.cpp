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
    "image in a 'creative' manner (as opposed to a colorspace definition which "   \
    "tends to be technically/mathematically defined).\n\n"                         \
    "Examples of looks may be a neutral grade, to be applied to film scans "       \
    "prior to VFX work, or a per-shot DI grade decided on by the director, "       \
    "to be applied just before the viewing transform.\n\n"                         \
    "OCIOLooks must be predefined in the OpenColorIO configuration before usage, " \
    "and often reference per-shot/sequence LUTs/CCs.\n\n"                          \
    "See the \'Look Combination\' parameter for further syntax details.\n\n"       \
    "In Natron, the bundled configurations (natron, the default, and "             \
    "nuke-default) have no looks. The Filmic contrast looks and the film and "     \
    "camera response looks (Agfa, Kodak, Fujifilm, Eastman, Canon) are in the "    \
    "blender configuration, in the OpenColorIO-Configs-blender zip file at "       \
    "https://github.com/NatronGitHub/OpenColorIO-Configs/releases. To use "        \
    "them in one node, unzip that file and set this node's 'OCIO Config File' "    \
    "to its blender/config.ocio (the node keeps that path: on another "            \
    "machine, the file must be at the same path), then check the node's input "    \
    "and output colorspaces: those that blender doesn't have are reset to its "    \
    "first colorspace, Linear. The other nodes keep their configuration. "         \
    "Using the blender configuration for all nodes instead (Natron's "             \
    "preferences, Color Management, with Custom config set to "                    \
    "blender/config.ocio, or the OCIO environment variable: both apply to "        \
    "every project) makes most colorspaces saved with the natron "                 \
    "configuration unknown, so do it only for projects that use blender "          \
    "throughout.\n\n"                                                              \
    "See opencolorio.org for look configuration customization examples."

#define kPluginIdentifier "fr.inria.openfx.OCIOLookTransform"
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
// Version 2 clamps the weight of the mask to [0, 1] (MaskClampEnum::eMaskClampWeight), leaves alpha as it is
// (OCIOAlphaEnum::eAlphaKept) and (un)premultiplies by the Reference rule (PremultRuleEnum::ePremultRuleReference);
// version 1 (obsolete, kept so that old projects render as before) does none of these.
#define kPluginVersionMinorV1 2 // the minor version of version 1
#define kPluginVersionMajorMaskClamp 2 // the first major version that clamps the weight of the mask (ofxsMaskClampFromMajor)
static_assert(kPluginVersionMajorMaskClamp <= kPluginVersionMajor, "the first major version that clamps the mask weight must exist");
#define kPluginVersionMajorAlphaKept 2 // the first major version that leaves alpha as it is (ocioAlphaFromMajor)
static_assert(kPluginVersionMajorAlphaKept <= kPluginVersionMajor, "the first major version that keeps alpha must exist");
#define kPluginVersionMajorReferencePremult 2 // the first major version with the Reference (un)premult rule (ofxsPremultRuleFromMajor)
static_assert(kPluginVersionMajorReferencePremult <= kPluginVersionMajor, "the first major version with the Reference (un)premult rule must exist");
#define kPluginVersionMajorSceneLinear 2 // the first major version whose colorspaces default to scene_linear (ocioNewColorspaceFromMajor)
static_assert(kPluginVersionMajorSceneLinear <= kPluginVersionMajor, "the first major version that defaults to scene_linear must exist");
#define kPluginVersionMajorLookMenuNotSaved 2 // the first major version whose Look menu is not saved (its Look string param is)
static_assert(kPluginVersionMajorLookMenuNotSaved <= kPluginVersionMajor, "the first major version whose Look menu is not saved must exist");
#define kPluginVersionMajorIgnoreErrors 2 // the first major version with the Ignore Errors param
static_assert(kPluginVersionMajorIgnoreErrors <= kPluginVersionMajor, "the first major version with Ignore Errors must exist");

#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kRenderThreadSafety eRenderFullySafe

#define kParamLook "look"
#define kParamLookLabel "Look"
#define kParamLookHint "Look to apply (if \"Single Look\" is checked) or append to the Look Combination (when the \"Append\" button is pressed)."

// the menu of the Look string param (version 1 saves it, as Natron 2.5.0 did: a project that has no Look string param
// gets the look of its index)
#define kParamLookChoice "lookChoice"
#define kParamLookChoiceLabel kParamLookLabel
#define kParamLookChoiceHint kParamLookHint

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

// (the reference host's "ignore errors": "When enabled, transforms that cannot locate a look defined in the OCIO
// config file are treated as a normal colorspace conversion from the input to the output colorspaces specified",
// https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociolooktransform.html; as the OCIOLookTransform
// node of OpenColorIO 1.1.1's Nuke plug-ins, BSD-3-Clause, which catches only OCIO::ExceptionMissingFile,
// src/nuke/OCIOLookTransform/OCIOLookTransform.cpp:334-345,
// https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v1.1.1/src/nuke/OCIOLookTransform/OCIOLookTransform.cpp#L334-L345)
#define kParamIgnoreErrors "ignoreErrors"
#define kParamIgnoreErrorsLabel "Ignore Errors"
#define kParamIgnoreErrorsHint                                                                                         \
    "When checked, a look whose file is missing is not an error: the look is not applied, and the image is only "      \
    "converted from the input to the output colorspace. Other errors, such as a look that is not in the OCIO config, " \
    "still fail the render."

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
    // lookMenuSaved: the Look menu is saved (version 1)
    OCIOLookTransformPlugin(OfxImageEffectHandle handle, MaskClampEnum maskClamp, OCIOAlphaEnum alpha, PremultRuleEnum premultRule, OCIONewColorspace newColorspace,
                            bool lookMenuSaved);

    virtual ~OCIOLookTransformPlugin();

private:
    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;

    // (OCIOPluginBase::changedParam())
    virtual void changedOCIOParam(const InstanceChangedArgs& args, const string& paramName, ChangedParamMessages& messages) OVERRIDE FINAL;
    // (#549: changedParam() ignores the changes while _ocio is NULL)
    virtual bool instanceIsReady() const OVERRIDE FINAL { return (bool)_ocio; }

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

    // a new instance (or a project that didn't save the look, such as one of version 1 that Natron 2.5.0 saved): the
    // look of index of the instance's config, set by the plug-in, so that the host saves it
    void fillEmptyLook(double time, int index);
    // shows the menu at the look of the string param, if the menu has it, else the string param
    void refreshLookMenu(double time);
    // the menu's entries are the looks of the instance's config
    bool lookMenuIsOk() const;

    // do not need to delete these, the ImageEffect is managing them for us
    StringParam* _look; //< the saved and rendered look (#783)
    ChoiceParam* _lookChoice; //< its menu
    PushButtonParam* _lookAppend;
    BooleanParam* _singleLook;
    StringParam* _lookCombination;
    ChoiceParam* _direction;
    BooleanParam* _ignoreErrors; //< (version 2; NULL in version 1)
    const bool _lookMenuSaved; //< version 1 (see the constructor)

    std::unique_ptr<GenericOCIO> _ocio;

    // everything that the processor depends on
    struct ProcKey {
        OCIOConfigContextKey configContext; // _ocio's config, and the local context (the context params)
        string look;
        string inputSpace;
        string outputSpace;
        int direction = -1;
        bool ignoreErrors = false;

        auto tie() const { return std::tie(configContext, look, inputSpace, outputSpace, direction, ignoreErrors); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache; // (render threads)

};

OCIOLookTransformPlugin::OCIOLookTransformPlugin(OfxImageEffectHandle handle,
                                                 MaskClampEnum maskClamp,
                                                 OCIOAlphaEnum alpha,
                                                 PremultRuleEnum premultRule,
                                                 OCIONewColorspace newColorspace,
                                                 bool lookMenuSaved)
    : OCIOPluginBase(handle, /*maskMix=*/true, maskClamp, alpha, premultRule)
    , _look(NULL)
    , _lookChoice(NULL)
    , _lookAppend(NULL)
    , _singleLook(NULL)
    , _lookCombination(NULL)
    , _direction(NULL)
    , _ignoreErrors(NULL)
    , _lookMenuSaved(lookMenuSaved)
    , _ocio() // (set in the constructor body, #549)
{
    _look = fetchStringParam(kParamLook);
    _lookChoice = fetchChoiceParam(kParamLookChoice);
    _lookAppend = fetchPushButtonParam(kParamLookAppend);
    _singleLook = fetchBooleanParam(kParamSingleLook);
    _lookCombination = fetchStringParam(kParamLookCombination);
    assert(_look && _lookChoice && _lookAppend && _singleLook && _lookCombination);
    GenericOCIO::removeSavedKeys(_look); // (#544)
    GenericOCIO::removeSavedKeys(_lookChoice);
    GenericOCIO::removeSavedKeys(_lookCombination);
    _direction = fetchChoiceParam(kParamDirection);
    assert(_direction);
    if (paramExists(kParamIgnoreErrors)) {
        _ignoreErrors = fetchBooleanParam(kParamIgnoreErrors);
    }

    bool singleLook = _singleLook->getValue();
    _look->setEvaluateOnChange(singleLook);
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
    // (the menu's index: that of a version 1 project saved by Natron 2.5.0, else its default, the first look)
    fillEmptyLook(0., _lookChoice->getValue());
    refreshLookMenu(0.);
}

OCIOLookTransformPlugin::~OCIOLookTransformPlugin()
{
}

bool
OCIOLookTransformPlugin::lookMenuIsOk() const
{
    // (Natron rebuilds the menu from the instance's config; another host keeps that of $OCIO, the default config file)
    return _ocio->getConfig() && (gHostIsNatron || _ocio->configIsDefault());
}

void
OCIOLookTransformPlugin::fillEmptyLook(double time,
                                       int index)
{
    AutoSetAndRestoreThreadLocale locale;
    const OCIO::ConstConfigRcPtr config = _ocio->getConfig();
    if (!config || GenericOCIO::stringHasExpression(_look)) {
        return;
    }
    string look;
    _look->getValueAtTime(time, look);
    const char* name = config->getLookNameByIndex(index); // ("" out of range)
    if (look.empty() && name && *name) {
        _look->setValue(string(name));
    }
}

void
OCIOLookTransformPlugin::refreshLookMenu(double time)
{
    int index = -1;
    if (lookMenuIsOk()) {
        AutoSetAndRestoreThreadLocale locale;
        const OCIO::ConstConfigRcPtr config = _ocio->getConfig();
        string look;
        _look->getValueAtTime(time, look);
        for (int i = 0; i < config->getNumLooks(); ++i) {
            if (look == config->getLookNameByIndex(i)) {
                index = i;
                break;
            }
        }
    }
    // (only if it differs: to avoid an infinite loop on hosts that report the plug-in's edits as user edits)
    if ((index >= 0) && (_lookChoice->getValueAtTime(time) != index)) {
        _lookChoice->setValue(index);
    }
    // the menu if it shows the look, else the string param (no config, a menu of another config, a look that is not
    // in the config)
    _look->setIsSecretAndDisabled(index >= 0);
    if (lookMenuIsOk()) {
        _lookChoice->setIsSecretAndDisabled(index < 0);
    }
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
    string error;
    const OCIO::ConstConfigRcPtr config = _ocio->getConfig(&error);
    if (!config) {
        persistentErrorAndThrow(*this, error); // (the error of the file of this config, as configMessage())
    }

    string inputSpace;
    _ocio->getInputColorspaceAtTime(time, inputSpace);
    string look;
    if (singleLook) {
        if (_lookMenuSaved && (_lookChoice->getNumKeys() > 0) && !GenericOCIO::stringHasExpression(_look)) {
            // version 1, a menu that varies (an expression of a Natron 2.5.0 project, which Natron reports as keys,
            // Engine/OfxParamInstance.cpp getOfxKeyFrames(); or keys that the host kept): the look of its index at
            // time, as version 1 rendered it (a link to a menu without keys has none: the Look string set at load)
            const char* name = config->getLookNameByIndex(_lookChoice->getValueAtTime(time)); // ("" out of range)
            look = name ? name : "";
        } else {
            _look->getValueAtTime(time, look);
        }
        // (no look selected, or a saved index out of range: an error rather than no look, if the config has looks)
        if (look.empty() && (config->getNumLooks() > 0)) {
            persistentErrorAndThrow(*this, "No OCIO look is selected, or the look is not in the OCIO config.");
        }
    } else {
        look = lookCombination;
    }
    const int directioni = _direction->getValueAtTime(time);
    // (the render fails on a Choice value out of range, rather than apply another option)
    checkChoiceValue(*this, *_direction, directioni);
    string outputSpace;
    _ocio->getOutputColorspaceAtTime(time, outputSpace);
    const bool ignoreErrors = _ignoreErrors && _ignoreErrors->getValueAtTime(time);
    return processorOrFail([&] {
        const OCIO::ConstContextRcPtr context = _ocio->getLocalContext(config, time);
        const ProcKey key { OCIOConfigContextKey(config, context), look, inputSpace, outputSpace, directioni, ignoreErrors };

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
            try {
                return config->getProcessor(context, transform, direction);
            } catch (const OCIO::ExceptionMissingFile&) {
                if (!ignoreErrors) {
                    throw;
                }
                // (see kParamIgnoreErrors; whatever the direction, as the reference's docs say)
                return config->getProcessor(context, inputSpace.c_str(), outputSpace.c_str());
            }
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
                identityClip = srcClip();

                return true;
            }
        }
    }

    return isMaskMixIdentity(args, identityClip);
}

void
OCIOLookTransformPlugin::changedOCIOParam(const InstanceChangedArgs& args,
                                          const string& paramName,
                                          ChangedParamMessages& /*messages*/)
{
    if (paramName == kParamLookAppend) {
        AutoSetAndRestoreThreadLocale locale;
        OCIO::ConstConfigRcPtr config = _ocio->getConfig();
        if (!config) {
            // no OCIO config (no $OCIO, or it failed to load): no look to append (it crashed)
            return;
        }
        string lookCombination;
        string look;
        _lookCombination->getValueAtTime(args.time, lookCombination);
        _look->getValueAtTime(args.time, look);
        if (!look.empty()) {
            if (lookCombination.empty()) {
                lookCombination = look;
            } else {
                lookCombination += ", ";
                lookCombination += look;
            }
            _lookCombination->setValue(lookCombination);
        }
    } else if ((paramName == kParamLookChoice) && (args.reason == eChangeUserEdit)) {
        // the user chose an entry of the menu: its look, if the menu has the instance's looks (not if the string param
        // has an expression)
        AutoSetAndRestoreThreadLocale locale;
        const OCIO::ConstConfigRcPtr config = _ocio->getConfig();
        if (lookMenuIsOk() && !GenericOCIO::stringHasExpression(_look)) {
            const char* name = config->getLookNameByIndex(_lookChoice->getValueAtTime(args.time)); // ("" out of range)
            string old;
            _look->getValueAtTime(args.time, old);
            if (name && *name && (old != name)) {
                _look->setValue(string(name));
            }
        }
        refreshLookMenu(args.time);
    } else if (paramName == kParamLook) {
        // (reset to its empty default: the first look, as a new instance)
        fillEmptyLook(args.time, 0);
        refreshLookMenu(args.time);
    } else if ((paramName == kParamSingleLook) && (args.reason == eChangeUserEdit)) {
        bool singleLook;
        _singleLook->getValueAtTime(args.time, singleLook);
        _look->setEvaluateOnChange(singleLook);
        _lookCombination->setEnabled(!singleLook);
        _lookCombination->setEvaluateOnChange(!singleLook);
    } else {
        _ocio->changedParam(args, paramName);
    }
    // this must be done after handling by GenericOCIO (to make sure the new config is loaded)
    if ((paramName == kOCIOParamConfigFile) && (args.reason != eChangeTime)) {
        if (gHostIsNatron) {
            // the choice menu can only be modified in Natron
            // Natron supports changing the entries in a choiceparam
            // Nuke (at least up to 8.0v3) does not
            // (also back to the default config: before, the menu kept the looks of the previous config, #783)
            AutoSetAndRestoreThreadLocale locale;
            OCIO::ConstConfigRcPtr config = _ocio->getConfig();
            buildLookChoiceMenu(config, _lookChoice);
            if (config) {
                // (an instance created without a config has them hidden, see the constructor; refreshLookMenu() shows
                // the menu)
                _lookAppend->setIsSecretAndDisabled(false);
                _singleLook->setIsSecretAndDisabled(false);
            }
        } else if (!_ocio->configIsDefault()) {
            // (the menu has the looks of $OCIO, not those of the node's config: only Single Look, with the string
            // param)
            _lookChoice->setIsSecretAndDisabled(true);
            _lookAppend->setIsSecretAndDisabled(true);
            _singleLook->setValue(true);
            _singleLook->setIsSecretAndDisabled(true);
        } else if (_ocio->getConfig()) {
            // back to the default config, whose looks the menu has (refreshLookMenu() shows it): Append and Single
            // Look again (Single Look keeps its value, which the user may uncheck)
            _lookAppend->setIsSecretAndDisabled(false);
            _singleLook->setIsSecretAndDisabled(false);
        }
        // (an empty look, e.g. of an instance created without a config: the first look of the new one)
        fillEmptyLook(args.time, 0);
        refreshLookMenu(args.time);
    }
} // OCIOLookTransformPlugin::changedOCIOParam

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

    desc.setSupportsTiles(kOCIOPluginSupportsTiles);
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
    OCIOPluginBase::describeInContextClips(desc, context, /*maskMix=*/true);

    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");
    // insert OCIO parameters
    // (no default: the colorspaces of a new instance, ocioNewColorspaceFromMajor(), are always saved, #720)
    const OCIONewColorspace newColorspace = ocioNewColorspaceFromMajor(majorVersion, kPluginVersionMajorSceneLinear);
    GenericOCIO::describeInContextInput(desc, context, page, newColorspace);
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = OCIO::GetCurrentConfig();
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamSingleLook);
        param->setLabel(kParamSingleLookLabel);
        param->setHint(kParamSingleLookHint);
        // (not a default that depends on whether $OCIO has a config, #783: without one, the constructor disables it)
        param->setDefault(true);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamLook);
        param->setLabel(kParamLookLabel);
        param->setHint(kParamLookHint);
        // no default (empty): a new instance gets the first look of its config from the plug-in (fillEmptyLook()), so
        // that the name, which depends on the config, is always saved: a host saves a param only if it differs from
        // its default (#783)
        param->setAnimates(false); // (a look of the config, like the colorspaces, #544)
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
        param->setEvaluateOnChange(false); // evaluate only when the StringParam is changed
        // (version 1: saved by index, as Natron 2.5.0 did, for its projects, which have no Look string param)
        param->setIsPersistent(majorVersion < kPluginVersionMajorLookMenuNotSaved);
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
    GenericOCIO::describeInContextOutput(desc, context, page, newColorspace);
    if (majorVersion >= kPluginVersionMajorIgnoreErrors) {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamIgnoreErrors);
        param->setLabel(kParamIgnoreErrorsLabel);
        param->setHint(kParamIgnoreErrorsHint);
        param->setDefault(false);
        if (page) {
            page->addChild(*param);
        }
    }
    GenericOCIO::describeInContextContext(desc, context, page);
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kOCIOHelpLooksButton);
        param->setLabel(kOCIOHelpButtonLabel);
        param->setHint(kOCIOHelpButtonHint);
        if (page) {
            page->addChild(*param);
        }
    }

    // (the Invert param with the Reference rule only: the released versions have none)
    const PremultRuleEnum premultRule = ofxsPremultRuleFromMajor(majorVersion, kPluginVersionMajorReferencePremult);
    OCIOPluginBase::describeInContextParams(desc, page, /*maskMix=*/true, /*enableGPU=*/true,
                                            /*premultInvert=*/premultRule == PremultRuleEnum::ePremultRuleReference, premultRule);
} // OCIOLookTransformPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
template <unsigned int majorVersion>
ImageEffect*
OCIOLookTransformPluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                             ContextEnum /*context*/)
{
    return new OCIOLookTransformPlugin(handle, ofxsMaskClampFromMajor(this->getMajorVersion(), kPluginVersionMajorMaskClamp),
                                       ocioAlphaFromMajor(this->getMajorVersion(), kPluginVersionMajorAlphaKept),
                                       ofxsPremultRuleFromMajor(this->getMajorVersion(), kPluginVersionMajorReferencePremult),
                                       ocioNewColorspaceFromMajor(this->getMajorVersion(), kPluginVersionMajorSceneLinear),
                                       this->getMajorVersion() < kPluginVersionMajorLookMenuNotSaved);
}

static OCIOLookTransformPluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static OCIOLookTransformPluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
