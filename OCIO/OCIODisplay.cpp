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
 * OCIODisplay plugin.
 * Use OpenColorIO to convert for a display device.
 */

#ifdef OFX_IO_USING_OCIO
// #include <iostream>
#include <algorithm>
#include <memory>
#include <stdexcept> // std::runtime_error
#include <tuple> // std::tie
#ifdef DEBUG
#endif

#include "GenericOCIO.h"
#include "IOUtility.h"
#include "OCIOPluginBase.h"
#include "ofxsMaskMix.h"
#include "OCIOProcessorCache.h"
#include "ofxsMacros.h"
#include "ofxsThreadSuite.h"

#include <OpenColorIO/OpenColorAppHelpers.h> // LegacyViewingPipeline

using namespace OFX;
using namespace OFX::IO;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "OCIODisplayOFX"
#define kPluginGrouping "Color/OCIO"
#define kPluginDescription "Uses the OpenColorIO library to apply a colorspace conversion to an image sequence, so that it can be accurately represented on a specific display device."
#define kPluginIdentifier "fr.inria.openfx.OCIODisplay"
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
// Version 1 (in Natron 2.5.0) is kept for the projects that use it (its node is created with its own defaults; the
// host lists it as obsolete)
#define kPluginVersionMinorV1 3 // the minor version of version 1
#define kPluginVersionMajorSceneLinear 2 // the first major version whose Input Colorspace defaults to scene_linear (ocioNewColorspaceFromMajor)
static_assert(kPluginVersionMajorSceneLinear <= kPluginVersionMajor, "the first major version that defaults to scene_linear must exist");
#define kPluginVersionMajorViewRules 2 // the first major version whose new View is the default view of the Input Colorspace's viewing rules
static_assert(kPluginVersionMajorViewRules <= kPluginVersionMajor, "the first major version whose new View follows the viewing rules must exist");
#define kPluginVersionMajorFeatures 2 // the first major version with Direction, Saturation and the Matte overlay channel view
static_assert(kPluginVersionMajorFeatures <= kPluginVersionMajor, "the first major version with Direction, Saturation and the Matte overlay channel view must exist");
#define kPluginVersionMajorReferencePremult 2 // the first major version with the Reference (un)premult rule (ofxsPremultRuleFromMajor)
static_assert(kPluginVersionMajorReferencePremult <= kPluginVersionMajor, "the first major version with the Reference (un)premult rule must exist");

#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kRenderThreadSafety eRenderFullySafe

#define kParamDisplay "display"
#define kParamDisplayChoice "displayIndex"
#define kParamDisplayLabel "Display Device"
#define kParamDisplayHint "Specifies the display device that will be used to view the sequence."

#define kParamView "view"
#define kParamViewChoice "viewIndex"
#define kParamViewLabel "View Transform"
#define kParamViewHint "Specifies the display transform to apply to the scene or image. In Natron, the menu has the views that the viewing rules of the OCIO config allow for the input colorspace."

#define kParamGain "gain"
#define kParamGainLabel "Gain"
#define kParamGainHint "Exposure adjustment, in scene-linear, prior to the display transform."

#define kParamGamma "gamma"
#define kParamGammaLabel "Gamma"
#define kParamGammaHint "Gamma correction applied after the display transform."

// (the reference host's "saturation": "Set the amount of saturation adjustment applied before the display transform",
// https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociodisplay.html)
#define kParamSaturation "saturation"
#define kParamSaturationLabel "Saturation"
#define kParamSaturationHint "Saturation adjustment, in scene-linear, prior to the display transform: 0 gives the luma of the image (with the luma coefficients of the OCIO config), 1 leaves it as it is."

// (the reference host's "invert direction": "Select invert direction to invert the transform", same page)
#define kParamDirection "direction"
#define kParamDirectionLabel "Direction"
#define kParamDirectionHint "Transform direction. Inverse converts a display image back to the input colorspace: it undoes the gamma, the display transform, the saturation and the gain, in that order. The render fails if one of them can't be inverted (for example a Gain or a Saturation of 0). The channel view, which can't be undone, is then applied to the result."
#define kParamDirectionOptionForward "Forward", "", "forward"
#define kParamDirectionOptionInverse "Inverse", "", "inverse"
enum DirectionEnum {
    eDirectionForward,
    eDirectionInverse,
};

#define kParamChannelSelector "channelSelector"
#define kParamChannelSelectorLabel "Channel View"
#define kParamChannelSelectorHint "Specify which channels to view (prior to the display transform)."
#define kParamChannelSelectorHintFeatures \
    "Specify which channels to view (prior to the display transform). Matte overlay is applied after the display transform, to the unpremultiplied colours when (Un)premult is checked. In the Inverse direction, every channel view is applied after the inverse."
#define kParamChannelSelectorOptionRGB "RGB", "Color.", "rgb"
#define kParamChannelSelectorOptionR "R", "Red.", "r"
#define kParamChannelSelectorOptionG "G", "Green.", "g"
#define kParamChannelSelectorOptionB "B", "Blue.", "b"
#define kParamChannelSelectorOptionA "A", "Alpha.", "a"
#define kParamChannelSelectorOptionLuminance "Luminance", "Luma", "l"
#define kParamChannelSelectorOptionMatteOverlay "Matte overlay", "Color, tinted red where the alpha is (half the alpha's weight).", "m"
enum ChannelSelectorEnum {
    eChannelSelectorRGB,
    eChannelSelectorR,
    eChannelSelectorG,
    eChannelSelectorB,
    eChannelSelectorA,
    eChannelSelectorLuminance,
    eChannelSelectorMatteOverlay, // (version 2: see OCIOOverlayEnum, GenericOCIO.h)
};

namespace OCIO = OCIO_NAMESPACE;

static bool gHostIsNatron = false;

// the index of the display in the config's displays (and in the Display menu), or -1
static int
displayIndexOf(const OCIO::ConstConfigRcPtr& config,
               const string& display)
{
    for (int i = 0; i < config->getNumDisplays(); ++i) {
        if (display == config->getDisplay(i)) {
            return i;
        }
    }

    return -1;
}

// true if the view is one of the active views of the display, whatever the viewing rules
static bool
hasView(const OCIO::ConstConfigRcPtr& config,
        const string& display,
        const string& view)
{
    for (int i = 0; i < config->getNumViews(display.c_str()); ++i) {
        if (view == config->getView(display.c_str(), i)) {
            return true;
        }
    }

    return false;
}

// ChoiceParamType may be ChoiceParamDescriptor or ChoiceParam
template <typename ChoiceParamType>
static void
buildDisplayMenu(OCIO::ConstConfigRcPtr config,
                 ChoiceParamType* choice)
{
    if (!config) {
        choice->resetOptions();

        return;
    }
    string defaultDisplay = config->getDefaultDisplay();
    std::vector<string> displaysVec(config->getNumDisplays());

    int defIndex = -1;
    for (std::size_t i = 0; i < displaysVec.size(); ++i) {
        string display = config->getDisplay(i);
        displaysVec[i] = display;
        if (display == defaultDisplay) {
            defIndex = static_cast<int>(i);
        }
    }
    choice->resetOptions(displaysVec);

    if (defIndex != -1) {
        choice->setDefault(defIndex);
    }
}

// The views of the display for an image in the colorspace: the active views that the config's viewing rules allow
// for it (OCIO 2's viewing_rules: those of the colorspace, of its encoding, and the views without a rule; all of them
// if the config has no rules), and its default view (#354). They filter only the View menu: the view param may
// still be any view of the display, and is rendered. If the colorspace is not one of the config (e.g. an invalid
// Input Colorspace, or an empty one), all the active views of the display: Config::getNumViews(display, colorspace)
// throws for an unknown colorspace, and it compares the rules with the name it is given, not with a role or an alias
// (OpenColorIO 2.5.1 src/OpenColorIO/Config.cpp:845-907, 3502-3517). If no view passes the rules, the list is empty,
// and OCIO's default view is then the display's first view (Config.cpp:3456-3459, 3519-3552): the View string param
// is shown instead of the menu.
struct DisplayViews {
    std::vector<string> views;
    string defaultView;
};

static DisplayViews
displayViews(const OCIO::ConstConfigRcPtr& config,
             const string& display,
             const string& colorspace)
{
    DisplayViews dv;
    const OCIO::ConstColorSpaceRcPtr cs = colorspace.empty() ? OCIO::ConstColorSpaceRcPtr() : config->getColorSpace(colorspace.c_str());
    if (cs) {
        const char* csname = cs->getName(); // (the colorspace of a role or an alias)
        const int n = config->getNumViews(display.c_str(), csname);
        for (int i = 0; i < n; ++i) {
            dv.views.push_back(config->getView(display.c_str(), csname, i));
        }
        dv.defaultView = config->getDefaultView(display.c_str(), csname);
    } else {
        const int n = config->getNumViews(display.c_str());
        for (int i = 0; i < n; ++i) {
            dv.views.push_back(config->getView(display.c_str(), i));
        }
        dv.defaultView = config->getDefaultView(display.c_str());
    }

    return dv;
}

// ChoiceParamType may be ChoiceParamDescriptor or ChoiceParam
template <typename ChoiceParamType>
static void
buildViewMenu(ChoiceParamType* choice,
              const std::vector<string>& views)
{
    choice->resetOptions();
    for (const string& view : views) {
        choice->appendOption(view);
    }
}

class OCIODisplayPlugin
    : public OCIOPluginBase {
public:
    // viewRules: a new View is the default view of the display for the Input Colorspace (its viewing rules), as the
    // plug-in's other defaults; else the display's default view, the declared default of version 1
    OCIODisplayPlugin(OfxImageEffectHandle handle, OCIONewColorspace newColorspace, bool viewRules, PremultRuleEnum premultRule);

    virtual ~OCIODisplayPlugin();

private:
    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& /*args*/,
                            Clip*& /*identityClip*/,
                            double& /*identityTime*/
                            ,
                            int& /*view*/, std::string& /*plane*/) OVERRIDE FINAL
    {
        return false;
    }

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

    // give an empty Display the config's default display, and then an empty View the display's default view (#720:
    // they have no declared default, so that they are always saved)
    void fillEmptyDisplayAndView(double time);
    void displayCheck(double time);
    void viewCheck(double time, bool setDefaultIfInvalid = false);
    // the views of the display param for the input colorspace, at time (the config must be valid)
    DisplayViews viewsAtTime(const OCIO::ConstConfigRcPtr& config, double time) const;
    // rebuild the View menu (Natron only) from the display and the input colorspace at time, then viewCheck()
    void refreshViewMenu(double time, bool setDefaultIfInvalid);
    // show the Display and View string params instead of their menus (no valid config)
    void showStringParams();

    virtual OCIO::ConstProcessorRcPtr getProcessor(OfxTime time) OVERRIDE FINAL;

    // the Matte overlay channel view
    virtual OCIOOverlayEnum overlayAtTime(double time) OVERRIDE FINAL;

    // the Channel View at time (the render fails on a value out of range, checkChoiceValue())
    ChannelSelectorEnum channelAtTime(double time);

    // do not need to delete these, the ImageEffect is managing them for us
    const bool _viewRules; //< see the constructor
    StringParam* _display;
    StringParam* _view;
    ChoiceParam* _displayChoice;
    ChoiceParam* _viewChoice;
    // the entries of the View menu and the default view, from its last refreshViewMenu() (main thread only): the
    // menu's indices are mapped through them, whatever the input colorspace at the time of the edit
    DisplayViews _viewMenu;
    DoubleParam* _gain;
    DoubleParam* _gamma;
    ChoiceParam* _channel;
    DoubleParam* _saturation; //< (version 2; NULL in version 1)
    ChoiceParam* _direction; //< (version 2; NULL in version 1)

    std::unique_ptr<GenericOCIO> _ocio;

    // everything that the processor depends on
    struct ProcKey {
        OCIOConfigContextKey configContext; // _ocio's config, and the local context (the context params)
        string inputSpace;
        ChannelSelectorEnum channel = eChannelSelectorRGB;
        string display;
        string view;
        double gain = -1.;
        double gamma = -1.;
        double saturation = -1.;
        bool inverse = false;

        auto tie() const { return std::tie(configContext, inputSpace, channel, display, view, gain, gamma, saturation, inverse); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache; // (render threads)

};

OCIODisplayPlugin::OCIODisplayPlugin(OfxImageEffectHandle handle,
                                     OCIONewColorspace newColorspace,
                                     bool viewRules,
                                     PremultRuleEnum premultRule)
    : OCIOPluginBase(handle, /*maskMix=*/false, MaskClampEnum::eMaskClampNone, OCIOAlphaEnum::eAlphaProcessed, premultRule)
    , _viewRules(viewRules)
    , _display(NULL)
    , _view(NULL)
    , _displayChoice(NULL)
    , _viewChoice(NULL)
    , _gain(NULL)
    , _gamma(NULL)
    , _channel(NULL)
    , _saturation(NULL)
    , _direction(NULL)
    , _ocio() // (set in the constructor body, #549)
{
    _display = fetchStringParam(kParamDisplay);
    _view = fetchStringParam(kParamView);

    _gain = fetchDoubleParam(kParamGain);
    _gamma = fetchDoubleParam(kParamGamma);
    _channel = fetchChoiceParam(kParamChannelSelector);
    assert(_display && _view && _gain && _gamma && _channel);
    if (paramExists(kParamSaturation)) {
        _saturation = fetchDoubleParam(kParamSaturation);
        _direction = fetchChoiceParam(kParamDirection);
    }
    // (#544; before _ocio is set, so that changedParam() ignores the changes that a host may report, #549)
    GenericOCIO::removeSavedKeys(_view);
    if (gHostIsNatron) {
        _displayChoice = fetchChoiceParam(kParamDisplayChoice);
        _viewChoice = fetchChoiceParam(kParamViewChoice);
        GenericOCIO::removeSavedKeys(_viewChoice);
    }

    // assigned only once constructed: its constructor sets the colorspace menus, and a host may send instanceChanged
    // for them during kOfxActionCreateInstance (#549), which changedParam() ignores while _ocio is NULL (not last: the
    // code below uses it)
    _ocio.reset(new GenericOCIO(this, OCIOColorspaceMenu::colorspaces, newColorspace));
    // a new instance, or a project that didn't save them (setValue() may be called from createInstance, OFX
    // ofxParameter.rst, "Setting Parameters")
    fillEmptyDisplayAndView(0.);

    if (gHostIsNatron) {
        _display->setIsSecretAndDisabled(true);
        _view->setIsSecretAndDisabled(true);
        // the choice menu can only be modified in Natron
        // Natron supports changing the entries in a choiceparam
        // Nuke (at least up to 8.0v3) does not
        AutoSetAndRestoreThreadLocale locale;
        OCIO::ConstConfigRcPtr config = _ocio->getConfig();
        buildDisplayMenu(config, _displayChoice);
    }
    displayCheck(0.);
    refreshViewMenu(0., false);
}

OCIODisplayPlugin::~OCIODisplayPlugin()
{
}

void
OCIODisplayPlugin::fillEmptyDisplayAndView(double time)
{
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = _ocio->getConfig();
    if (!config) {
        // (a config file that doesn't load: the config of $OCIO, which gave version 1 its declared defaults)
        try {
            config = OCIO::GetCurrentConfig();
        } catch (const OCIO::Exception&) {
        }
    }
    if (!config) {
        return;
    }
    string display;
    _display->getValueAtTime(time, display);
    if (display.empty() && !GenericOCIO::stringHasExpression(_display)) {
        display = config->getDefaultDisplay();
        _display->setValue(display);
    }
    string view;
    _view->getValueAtTime(time, view);
    if (view.empty() && !display.empty() && !GenericOCIO::stringHasExpression(_view)) {
        // version 2: the default view for the Input Colorspace, as displayViews() gives it to viewCheck() and the
        // config change; version 1: the display's, its declared default (from the config of $OCIO)
        string inputSpace;
        _ocio->getInputColorspaceAtTime(time, inputSpace);
        const string ruleView = _viewRules ? displayViews(config, display, inputSpace).defaultView : string();
        _view->setValue(ruleView.empty() ? string(config->getDefaultView(display.c_str())) : ruleView);
    }
}

// sets the correct choice menu item from the display string value
void
OCIODisplayPlugin::displayCheck(double time)
{
    if (!_displayChoice) {
        return;
    }
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = _ocio->getConfig();
    if (!config) {
        return;
    }
    string displayName;
    _display->getValueAtTime(time, displayName);
    const int displayIndex = displayIndexOf(config, displayName);
    if (displayIndex >= 0) {
        int displayIndexOld;
        _displayChoice->getValueAtTime(time, displayIndexOld);
        // avoid an infinite loop on bad hosts (for examples those which don't set args.reason correctly)
        if (displayIndexOld != displayIndex) {
            _displayChoice->setValue(displayIndex);
        }
        _display->setIsSecretAndDisabled(true);
        _displayChoice->setIsSecretAndDisabled(false);
    } else {
        // the input space name is not valid
        _display->setIsSecretAndDisabled(false);
        _displayChoice->setIsSecretAndDisabled(true);
    }
}

// sets the correct choice menu item from the view string value (the menu's entries are _viewMenu)
void
OCIODisplayPlugin::viewCheck(double time,
                             bool setDefaultIfInvalid)
{
    if (!_viewChoice) {
        return;
    }
    string viewName;
    _view->getValueAtTime(time, viewName);
    const std::vector<string>& views = _viewMenu.views;
    const auto it = std::find(views.begin(), views.end(), viewName);
    if (it != views.end()) {
        const int viewIndex = static_cast<int>(it - views.begin());
        int viewIndexOld;
        _viewChoice->getValueAtTime(time, viewIndexOld);
        // avoid an infinite loop on bad hosts (for examples those which don't set args.reason correctly)
        if (viewIndexOld != viewIndex) {
            _viewChoice->setValue(viewIndex);
        }
        _view->setIsSecretAndDisabled(true);
        _viewChoice->setIsSecretAndDisabled(false);
    } else if (setDefaultIfInvalid && !_viewMenu.defaultView.empty() && (_viewMenu.defaultView != viewName)) {
        // the view name is not valid: the default view (a host that reports the change calls viewCheck() again)
        _view->setValue(_viewMenu.defaultView);
        viewCheck(time, false);
    } else {
        // the view name is not valid (or the default view is not in the menu, see displayViews())
        _view->setIsSecretAndDisabled(false);
        _viewChoice->setIsSecretAndDisabled(true);
    }
}

DisplayViews
OCIODisplayPlugin::viewsAtTime(const OCIO::ConstConfigRcPtr& config,
                               double time) const
{
    string display;
    _display->getValueAtTime(time, display);
    string inputSpace;
    _ocio->getInputColorspaceAtTime(time, inputSpace);

    return displayViews(config, display, inputSpace);
}

// (The menu has the views for the input colorspace at the time of the last change of the input colorspace, the
// display or the config. These params don't animate (#544), but one may have an expression: the menu is not rebuilt
// when the time changes, since OFX has no action for that. Its indices always map to its own entries.)
void
OCIODisplayPlugin::refreshViewMenu(double time,
                                   bool setDefaultIfInvalid)
{
    if (!_viewChoice) {
        return;
    }
    AutoSetAndRestoreThreadLocale locale;
    const OCIO::ConstConfigRcPtr config = _ocio->getConfig();
    _viewMenu = config ? viewsAtTime(config, time) : DisplayViews();
    buildViewMenu(_viewChoice, _viewMenu.views);
    if (!config) {
        showStringParams();

        return;
    }
    viewCheck(time, setDefaultIfInvalid);
}

void
OCIODisplayPlugin::showStringParams()
{
    if (_displayChoice) {
        _display->setIsSecretAndDisabled(false);
        _displayChoice->setIsSecretAndDisabled(true);
    }
    if (_viewChoice) {
        _view->setIsSecretAndDisabled(false);
        _viewChoice->setIsSecretAndDisabled(true);
    }
}

OCIO::ConstProcessorRcPtr
OCIODisplayPlugin::getProcessor(OfxTime time)
{
    string inputSpace;

    _ocio->getInputColorspaceAtTime(time, inputSpace);
    // (the Matte overlay views the color: OCIOPluginBase applies it after the processor, overlayAtTime())
    const ChannelSelectorEnum channelView = channelAtTime(time);
    const ChannelSelectorEnum channel = (channelView == eChannelSelectorMatteOverlay) ? eChannelSelectorRGB : channelView;
    string display;
    _display->getValueAtTime(time, display);
    string view;
    _view->getValueAtTime(time, view);
    double gain = _gain->getValueAtTime(time);
    double gamma = _gamma->getValueAtTime(time);
    const double saturation = _saturation ? _saturation->getValueAtTime(time) : 1.;
    bool inverse = false;
    if (_direction) {
        // (the render fails on a Choice value out of range, rather than apply another option)
        const int direction_i = _direction->getValueAtTime(time);
        checkChoiceValue(*this, *_direction, direction_i);
        inverse = (ofxsChoiceToEnum(direction_i, eDirectionInverse) == eDirectionInverse);
    }

    AutoSetAndRestoreThreadLocale locale;
    string error;
    const OCIO::ConstConfigRcPtr config = _ocio->getConfig(&error);
    if (!config) {
        persistentErrorAndThrow(*this, error); // (the error of the file of this config, as configMessage())
    }

    return processorOrFail([&] {
        const OCIO::ConstContextRcPtr context = _ocio->getLocalContext(config, time);
        const ProcKey key { OCIOConfigContextKey(config, context), inputSpace, channel, display, view, gain, gamma, saturation, inverse };

        return _procCache.get(key, [&]() -> OCIO::ConstProcessorRcPtr {
            auto displayViewTransform = OCIO::DisplayViewTransform::Create();
            displayViewTransform->setSrc(inputSpace.c_str());

            displayViewTransform->setDisplay(display.c_str());

            displayViewTransform->setView(view.c_str());

            auto transform = OCIO::LegacyViewingPipeline::Create();
            transform->setDisplayViewTransform(displayViewTransform);

            // Specify an (optional) linear color correction: the gain, then the saturation (the luma of the gain's
            // output, with the config's luma coefficients), in scene_linear (LegacyViewingPipeline's linear CC)
            if ((gain != 1.) || (saturation != 1.)) {
                OCIO::GroupTransformRcPtr linearCC = OCIO::GroupTransform::Create();
                if (gain != 1.) {
                    double m44[16];
                    double offset4[4];
                    const double slope4d[] = { gain, gain, gain, gain };
                    OCIO::MatrixTransform::Scale(m44, offset4, slope4d);

                    OCIO::MatrixTransformRcPtr mtx = OCIO::MatrixTransform::Create();
                    mtx->setMatrix(m44);
                    mtx->setOffset(offset4);
                    linearCC->appendTransform(mtx);
                }
                if (saturation != 1.) {
                    double lumacoef[3];
                    config->getDefaultLumaCoefs(lumacoef);
                    double m44[16];
                    double offset4[4];
                    OCIO::MatrixTransform::Sat(m44, offset4, saturation, lumacoef);

                    OCIO::MatrixTransformRcPtr mtx = OCIO::MatrixTransform::Create();
                    mtx->setMatrix(m44);
                    mtx->setOffset(offset4);
                    linearCC->appendTransform(mtx);
                }

                transform->setLinearCC(linearCC);
            }

            // Specify an (optional) post-display transform.
            if (gamma != 1.) {
                double exponent = 1.0 / (std::max)(1e-8, gamma);
                const double exponent4d[] = { exponent, exponent, exponent, exponent };
                OCIO::ExponentTransformRcPtr cc = OCIO::ExponentTransform::Create();
                cc->setValue(exponent4d);
                transform->setDisplayCC(cc);
            }

            // Add Channel swizzling (inverse: after the inverse of the rest of the pipeline, below)
            OCIO::MatrixTransformRcPtr swizzle;
            if (channel != eChannelSelectorRGB) {
                int channelHot[4] = { 0, 0, 0, 0 };

                switch (channel) {
                case eChannelSelectorLuminance: // Luma
                    channelHot[0] = 1;
                    channelHot[1] = 1;
                    channelHot[2] = 1;
                    break;
                case eChannelSelectorRGB: // RGB (and Matte overlay, see above)
                    channelHot[0] = 1;
                    channelHot[1] = 1;
                    channelHot[2] = 1;
                    channelHot[3] = 1;
                    break;
                case eChannelSelectorR: // R
                    channelHot[0] = 1;
                    break;
                case eChannelSelectorG: // G
                    channelHot[1] = 1;
                    break;
                case eChannelSelectorB: // B
                    channelHot[2] = 1;
                    break;
                case eChannelSelectorA: // A
                    channelHot[3] = 1;
                    break;
                default:
                    break;
                }

                double lumacoef[3];
                config->getDefaultLumaCoefs(lumacoef);
                double m44[16];
                double offset[4];
                OCIO::MatrixTransform::View(m44, offset, channelHot, lumacoef);
                swizzle = OCIO::MatrixTransform::Create();
                swizzle->setMatrix(m44);
                swizzle->setOffset(offset);
                if (!inverse) {
                    transform->setChannelView(swizzle);
                }
            }

            if (!inverse) {
                return transform->getProcessor(config, context);
            }
            // the inverse of the processor's transforms (the colorspaces of the pipeline are resolved in the context),
            // then the channel view, which a matrix of rank 1 (one channel, the luminance) can't undo
            OCIO::GroupTransformRcPtr inverseGroup = transform->getProcessor(config, context)->createGroupTransform();
            inverseGroup->setDirection(OCIO::TRANSFORM_DIR_INVERSE);
            OCIO::GroupTransformRcPtr group = OCIO::GroupTransform::Create();
            group->appendTransform(inverseGroup);
            if (swizzle) {
                group->appendTransform(swizzle);
            }

            return config->getProcessor(context, group, OCIO::TRANSFORM_DIR_FORWARD);
        });
    });
} // OCIODisplayPlugin::getProcessor

ChannelSelectorEnum
OCIODisplayPlugin::channelAtTime(double time)
{
    // (the render fails on a Choice value out of range, rather than apply another option)
    const int channel_i = _channel->getValueAtTime(time);
    checkChoiceValue(*this, *_channel, channel_i);

    return ofxsChoiceToEnum(channel_i, eChannelSelectorMatteOverlay).value_or(eChannelSelectorRGB);
}

OCIOOverlayEnum
OCIODisplayPlugin::overlayAtTime(double time)
{
    return (channelAtTime(time) == eChannelSelectorMatteOverlay) ? OCIOOverlayEnum::eOverlayMatte : OCIOOverlayEnum::eOverlayNone;
}

void
OCIODisplayPlugin::changedOCIOParam(const InstanceChangedArgs& args,
                                    const string& paramName,
                                    ChangedParamMessages& /*messages*/)
{
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = _ocio->getConfig();

    if (!config || (paramName == kOCIOParamConfigFile)) {
        _ocio->changedParam(args, paramName);
        if ((paramName == kOCIOParamConfigFile) && (args.reason != eChangeTime)) {
            // as GenericOCIO does for the colorspaces, in every host: a display that is not in the new config gets
            // its default display, and then a view that is not a view of the display the default view (a view that
            // the viewing rules only leave out of the menu is kept, as after any change that is not a user edit);
            // and, in Natron, the menus of the new config (GenericOCIO only rebuilds the colorspace menus)
            const OCIO::ConstConfigRcPtr newConfig = _ocio->getConfig();
            if (_displayChoice) {
                buildDisplayMenu(newConfig, _displayChoice);
            }
            if (!newConfig) {
                refreshViewMenu(args.time, false); // (shows the string params)

                return;
            }
            string display;
            _display->getValueAtTime(args.time, display);
            if (displayIndexOf(newConfig, display) < 0) {
                display = newConfig->getDefaultDisplay();
                _display->setValue(display);
            }
            string view;
            _view->getValueAtTime(args.time, view);
            const bool viewIsValid = hasView(newConfig, display, view);
            if (_viewChoice) {
                displayCheck(args.time);
                refreshViewMenu(args.time, !viewIsValid);
            } else if (!viewIsValid) {
                // (no menu: the default view of the display for the input colorspace, as viewCheck() gives it)
                const string defaultView = viewsAtTime(newConfig, args.time).defaultView;
                if (!defaultView.empty()) {
                    _view->setValue(defaultView);
                }
            }
        }

        return;
    }
    // the other parameters assume there is a valid config
    if (paramName == kParamDisplay) {
        assert(_display);
        fillEmptyDisplayAndView(args.time); // (reset to its default)
        displayCheck(args.time);
        refreshViewMenu(args.time, true);
    } else if ((paramName == kParamDisplayChoice) && (args.reason == eChangeUserEdit)) {
        assert(_display);
        int displayIndex;
        _displayChoice->getValue(displayIndex);
        string displayOld;
        _display->getValue(displayOld);
        // (the entries of the menu; a value out of range keeps the display)
        if ((displayIndex < 0) || (displayIndex >= config->getNumDisplays())) {
            return;
        }
        string display = config->getDisplay(displayIndex);
        // avoid an infinite loop on bad hosts (for examples those which don't set args.reason correctly)
        if (display != displayOld) {
            _display->setValue(display);
        }
    } else if (paramName == kParamView) {
        assert(_view);
        fillEmptyDisplayAndView(args.time); // (reset to its default)
        viewCheck(args.time);
    } else if ((paramName == kParamViewChoice) && (args.reason == eChangeUserEdit)) {
        assert(_view);
        int viewIndex;
        _viewChoice->getValueAtTime(args.time, viewIndex);
        string viewOld;
        _view->getValueAtTime(args.time, viewOld);
        // (the entries of the menu, see refreshViewMenu())
        if ((viewIndex < 0) || (viewIndex >= static_cast<int>(_viewMenu.views.size()))) {
            return;
        }
        const string view = _viewMenu.views[viewIndex];
        // avoid an infinite loop on bad hosts (for examples those which don't set args.reason correctly)
        if (view != viewOld) {
            _view->setValue(view);
        }
    } else {
        _ocio->changedParam(args, paramName);
        if ((paramName == kOCIOParamInputSpace) || (paramName == kOCIOParamInputSpaceChoice)) {
            // the viewing rules of the new input colorspace: after a user edit, an invalid view gets the default
            // view of the colorspace, as after a change of display
            refreshViewMenu(args.time, _ocio->isUserInputColorspaceEdit(args, paramName));
        }
    }
} // OCIODisplayPlugin::changedOCIOParam

mDeclarePluginFactoryVersioned(OCIODisplayPluginFactory, { ofxsThreadSuiteCheck(); }, {});

/** @brief The basic describe function, passed a plugin descriptor */
template <unsigned int majorVersion>
void
OCIODisplayPluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
{
    desc.setIsObsolete(majorVersion < kPluginVersionMajor);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginGrouping(kPluginGrouping);
    desc.setPluginDescription(kPluginDescription);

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
OCIODisplayPluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
                                            ContextEnum context)
{
    OCIOPluginBase::describeInContextClips(desc, context, /*maskMix=*/false);

    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");
    // insert OCIO parameters
    // (no default: the Input Colorspace of a new instance, ocioNewColorspaceFromMajor(), its Display and its View
    // are always saved, #720)
    GenericOCIO::describeInContextInput(desc, context, page,
                                        ocioNewColorspaceFromMajor(majorVersion, kPluginVersionMajorSceneLinear));
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = OCIO::GetCurrentConfig();

    // display device
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamDisplay);
        param->setLabel(kParamDisplayLabel);
        param->setHint(kParamDisplayHint);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    if (gHostIsNatron) {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamDisplayChoice);
        param->setLabel(kParamDisplayLabel);
        param->setHint(kParamDisplayHint);
        if (config) {
            buildDisplayMenu(config, param);
        } else {
            // param->setEnabled(false); // done in constructor
        }
        param->setAnimates(false);
        param->setIsPersistent(false); // (the display string param is saved: the menu shows it, see displayCheck())
        if (page) {
            page->addChild(*param);
        }
    }

    // view transform
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamView);
        param->setLabel(kParamViewLabel);
        param->setHint(kParamViewHint);
        // (like the input colorspace, #544: the View menu is built for the input colorspace and the display at the time
        // of their last edit, see refreshViewMenu())
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    if (gHostIsNatron) {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamViewChoice);
        param->setLabel(kParamViewLabel);
        param->setHint(kParamViewHint);
        if (config) {
            // (all the views of the default display: the instance's menu has those of its input colorspace)
            buildViewMenu(param, displayViews(config, config->getDefaultDisplay(), string()).views);
        } else {
            // param->setEnabled(false); // done in constructor
        }
        // The view string param is saved and rendered, and the menu shows it (viewCheck()): the menu is not saved,
        // and its entries depend on the input colorspace (#354). (Natron still restores the value, and the keys, of a
        // param saved before it was made non-persistent and non-animating, Engine/Node.cpp loadKnob(), before
        // kOfxActionCreateInstance, whose removeSavedKeys() and viewCheck() then set the menu from the string.)
        param->setAnimates(false);
        param->setIsPersistent(false);
        if (page) {
            page->addChild(*param);
        }
    }

    // direction (version 2)
    if (majorVersion >= kPluginVersionMajorFeatures) {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamDirection);
        param->setLabel(kParamDirectionLabel);
        param->setHint(kParamDirectionHint);
        assert(param->getNOptions() == eDirectionForward);
        param->appendOption(kParamDirectionOptionForward);
        assert(param->getNOptions() == eDirectionInverse);
        param->appendOption(kParamDirectionOptionInverse);
        param->setDefault(eDirectionForward);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }

    // gain
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamGain);
        param->setLabel(kParamGainLabel);
        param->setHint(kParamGainHint);
        param->setRange(0., DBL_MAX);
        param->setDisplayRange(1. / 64., 64.);
        param->setDefault(1.);
        param->setAnimates(true);
        if (page) {
            page->addChild(*param);
        }
    }

    // saturation (version 2)
    if (majorVersion >= kPluginVersionMajorFeatures) {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamSaturation);
        param->setLabel(kParamSaturationLabel);
        param->setHint(kParamSaturationHint);
        param->setRange(0., DBL_MAX);
        param->setDisplayRange(0., 4.);
        param->setDefault(1.);
        param->setAnimates(true);
        if (page) {
            page->addChild(*param);
        }
    }

    // gamma
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamGamma);
        param->setLabel(kParamGammaLabel);
        param->setHint(kParamGammaHint);
        param->setRange(0., DBL_MAX);
        param->setDisplayRange(0., 4.);
        param->setDefault(1.);
        param->setAnimates(true);
        if (page) {
            page->addChild(*param);
        }
    }

    // channel view
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamChannelSelector);
        param->setLabel(kParamChannelSelectorLabel);
        param->setHint((majorVersion >= kPluginVersionMajorFeatures) ? kParamChannelSelectorHintFeatures : kParamChannelSelectorHint);
        assert(param->getNOptions() == eChannelSelectorRGB);
        param->appendOption(kParamChannelSelectorOptionRGB);
        assert(param->getNOptions() == eChannelSelectorR);
        param->appendOption(kParamChannelSelectorOptionR);
        assert(param->getNOptions() == eChannelSelectorG);
        param->appendOption(kParamChannelSelectorOptionG);
        assert(param->getNOptions() == eChannelSelectorB);
        param->appendOption(kParamChannelSelectorOptionB);
        assert(param->getNOptions() == eChannelSelectorA);
        param->appendOption(kParamChannelSelectorOptionA);
        assert(param->getNOptions() == eChannelSelectorLuminance);
        param->appendOption(kParamChannelSelectorOptionLuminance);
        if (majorVersion >= kPluginVersionMajorFeatures) {
            assert(param->getNOptions() == eChannelSelectorMatteOverlay);
            param->appendOption(kParamChannelSelectorOptionMatteOverlay);
        }
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    OCIOPluginBase::defineEnableGPUParam(desc, page);
#endif

    GenericOCIO::describeInContextContext(desc, context, page);
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kOCIOHelpDisplaysButton);
        param->setLabel(kOCIOHelpButtonLabel);
        param->setHint(kOCIOHelpButtonHint);
        if (page) {
            page->addChild(*param);
        }
    }

    // (no Invert param: the reference host's OCIODisplay has no (un)premult at all, and this one follows SupportExt's
    // Reference rule, the rule of its other OCIO nodes)
    OCIOPluginBase::describeInContextParams(desc, page, /*maskMix=*/false, /*enableGPU=*/false, /*premultInvert=*/false,
                                            ofxsPremultRuleFromMajor(majorVersion, kPluginVersionMajorReferencePremult));
} // OCIODisplayPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
template <unsigned int majorVersion>
ImageEffect*
OCIODisplayPluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                       ContextEnum /*context*/)
{
    return new OCIODisplayPlugin(handle, ocioNewColorspaceFromMajor(this->getMajorVersion(), kPluginVersionMajorSceneLinear),
                                 this->getMajorVersion() >= kPluginVersionMajorViewRules,
                                 ofxsPremultRuleFromMajor(this->getMajorVersion(), kPluginVersionMajorReferencePremult));
}

static OCIODisplayPluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static OCIODisplayPluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
