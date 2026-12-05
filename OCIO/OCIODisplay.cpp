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
#include <cstdio> // printf
#endif

#include "GenericOCIO.h"
#include "IOUtility.h"
#include "OCIOPluginBase.h"
#include "OCIOProcessorCache.h"
#include "ofxsCoords.h"
#include "ofxsCopier.h"
#include "ofxsMacros.h"
#include "ofxsProcessing.H"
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
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 3 // Increment this when you have fixed a bug or made it faster.

#define kSupportsTiles 1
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

#define kParamChannelSelector "channelSelector"
#define kParamChannelSelectorLabel "Channel View"
#define kParamChannelSelectorHint "Specify which channels to view (prior to the display transform)."
#define kParamChannelSelectorOptionRGB "RGB", "Color.", "rgb"
#define kParamChannelSelectorOptionR "R", "Red.", "r"
#define kParamChannelSelectorOptionG "G", "Green.", "g"
#define kParamChannelSelectorOptionB "B", "Blue.", "b"
#define kParamChannelSelectorOptionA "A", "Alpha.", "a"
#define kParamChannelSelectorOptionLuminance "Luminance", "Luma", "l"
#define kParamChannelSelectorOptionMatteOverlay "Matte overlay", "Channel overlay mode. Do RGB, and then swizzle later.", "m"
enum ChannelSelectorEnum {
    eChannelSelectorRGB,
    eChannelSelectorR,
    eChannelSelectorG,
    eChannelSelectorB,
    eChannelSelectorA,
    eChannelSelectorLuminance,
    // eChannelSelectorMatteOverlay,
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
    OCIODisplayPlugin(OfxImageEffectHandle handle);

    virtual ~OCIODisplayPlugin();

private:
    /* Override the render */
    virtual void render(const RenderArguments& args) OVERRIDE FINAL;

    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& /*args*/,
                            Clip*& /*identityClip*/,
                            double& /*identityTime*/
                            ,
                            int& /*view*/, std::string& /*plane*/) OVERRIDE FINAL
    {
        return false;
    }

    /* override changedParam */
    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;

    /* override changed clip */
    virtual void changedClip(const InstanceChangedArgs& args, const string& clipName) OVERRIDE FINAL;

    // the host purges its caches: read the LUT files of the config again (#402)
    virtual void purgeCaches() OVERRIDE FINAL { _ocio->purgeCaches(); }

    // override the rod call
    // virtual bool getRegionOfDefinition(const RegionOfDefinitionArguments &args, OfxRectD &rod) OVERRIDE FINAL;

    // override the roi call
    // virtual void getRegionsOfInterest(const RegionsOfInterestArguments &args, RegionOfInterestSetter &rois) OVERRIDE FINAL;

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

    void displayCheck(double time);
    void viewCheck(double time, bool setDefaultIfInvalid = false);
    // the views of the display param for the input colorspace, at time (the config must be valid)
    DisplayViews viewsAtTime(const OCIO::ConstConfigRcPtr& config, double time) const;
    // rebuild the View menu (Natron only) from the display and the input colorspace at time, then viewCheck()
    void refreshViewMenu(double time, bool setDefaultIfInvalid);
    // show the Display and View string params instead of their menus (no valid config)
    void showStringParams();

    void apply(double time, const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds, PixelComponentEnum pixelComponents, int pixelComponentCount, int rowBytes);

    OCIO::ConstProcessorRcPtr getProcessor(OfxTime time);

    void copyPixelData(bool unpremult,
                       bool premult,
                       int premultChannel,
                       double time,
                       const OfxRectI& renderWindow,
                       const OfxPointD& renderScale,
                       const void* srcPixelData,
                       const OfxRectI& srcBounds,
                       PixelComponentEnum srcPixelComponents,
                       int srcPixelComponentCount,
                       BitDepthEnum srcBitDepth,
                       int srcRowBytes,
                       Image* dstImg)
    {
        void* dstPixelData;
        OfxRectI dstBounds;
        PixelComponentEnum dstPixelComponents;
        BitDepthEnum dstBitDepth;
        int dstRowBytes;

        getImageData(dstImg, &dstPixelData, &dstBounds, &dstPixelComponents, &dstBitDepth, &dstRowBytes);
        int dstPixelComponentCount = dstImg->getPixelComponentCount();
        copyPixelData(unpremult,
                      premult,
                      premultChannel,
                      time,
                      renderWindow, renderScale,
                      srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                      dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    }

    void copyPixelData(bool unpremult,
                       bool premult,
                       int premultChannel,
                       double time,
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
                       BitDepthEnum dstBitDepth,
                       int dstRowBytes);

    void setupAndCopy(PixelProcessorFilterBase& processor,
                      double time,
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

    // do not need to delete these, the ImageEffect is managing them for us
    Clip* _dstClip;
    Clip* _srcClip;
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

        auto tie() const { return std::tie(configContext, inputSpace, channel, display, view, gain, gamma); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache; // (render threads)

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    OCIOOpenGLContextData* _openGLContextData; // (OpenGL-only) - the single openGL context, in case the host does not support kNatronOfxImageEffectPropOpenGLContextData
#endif
};

OCIODisplayPlugin::OCIODisplayPlugin(OfxImageEffectHandle handle)
    : OCIOPluginBase(handle)
    , _dstClip(NULL)
    , _srcClip(NULL)
    , _display(NULL)
    , _view(NULL)
    , _displayChoice(NULL)
    , _viewChoice(NULL)
    , _gain(NULL)
    , _gamma(NULL)
    , _channel(NULL)
    , _ocio() // (set in the constructor body, #549)
#if defined(OFX_SUPPORTS_OPENGLRENDER)
    , _openGLContextData(NULL)
#endif
{
    _dstClip = fetchClip(kOfxImageEffectOutputClipName);
    assert(_dstClip && (!_dstClip->isConnected() || _dstClip->getPixelComponents() == ePixelComponentRGBA || _dstClip->getPixelComponents() == ePixelComponentRGB));
    _srcClip = getContext() == eContextGenerator ? NULL : fetchClip(kOfxImageEffectSimpleSourceClipName);
    assert((!_srcClip && getContext() == eContextGenerator) || (_srcClip && (!_srcClip->isConnected() || _srcClip->getPixelComponents() == ePixelComponentRGBA || _srcClip->getPixelComponents() == ePixelComponentRGB)));
    _display = fetchStringParam(kParamDisplay);
    _view = fetchStringParam(kParamView);

    _gain = fetchDoubleParam(kParamGain);
    _gamma = fetchDoubleParam(kParamGamma);
    _channel = fetchChoiceParam(kParamChannelSelector);
    assert(_display && _view && _gain && _gamma && _channel);
    // (#544; before _ocio is set, so that changedParam() ignores the changes that a host may report, #549)
    GenericOCIO::removeSavedKeys(_view);
    if (gHostIsNatron) {
        _displayChoice = fetchChoiceParam(kParamDisplayChoice);
        _viewChoice = fetchChoiceParam(kParamViewChoice);
        GenericOCIO::removeSavedKeys(_viewChoice);
    }

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    setSupportsOpenGLAndTileInfo();
#endif

    // assigned only once constructed: its constructor sets the colorspace menus, and a host may send instanceChanged
    // for them during kOfxActionCreateInstance (#549), which changedParam() ignores while _ocio is NULL (not last: the
    // code below uses it)
    _ocio.reset(new GenericOCIO(this));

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

/* set up and run a copy processor */
void
OCIODisplayPlugin::setupAndCopy(PixelProcessorFilterBase& processor,
                                double time,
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

    // set the images
    assert(dstPixelData && srcPixelData);
    processor.setDstImg(dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstPixelDepth, dstRowBytes);
    processor.setSrcImg(srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcPixelDepth, srcRowBytes, 0);

    // set the render window
    processor.setRenderWindow(renderWindow, renderScale);

    bool premult;
    int premultChannel;
    getPremultAndPremultChannelAtTime(time, premult, premultChannel);
    processor.setPremultMaskMix(premult, premultChannel, 1.);

    // Call the base class process member, this will call the derived templated process code
    processor.process();
}

void
OCIODisplayPlugin::copyPixelData(bool unpremult,
                                 bool premult,
                                 int premultChannel,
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
    // do the rendering
    checkCopyImage(dstBitDepth, dstPixelComponents);
    if (((!unpremult && !premult) || (unpremult && premult))) {
        copyPixels(*this, renderWindow, renderScale,
                   srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                   dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
    } else if (unpremult && !premult) {
        if (dstPixelComponents == ePixelComponentRGBA) {
            PixelCopierUnPremult<float, 4, 1, float, 4, 1> fred(*this);
            fred.setPremultMaskMix(true, premultChannel, 1.);
            setupAndCopy(fred, time, renderWindow, renderScale,
                         srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                         dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        } else if (dstPixelComponents == ePixelComponentRGB) {
            PixelCopierUnPremult<float, 3, 1, float, 3, 1> fred(*this);
            fred.setPremultMaskMix(true, premultChannel, 1.);
            setupAndCopy(fred, time, renderWindow, renderScale,
                         srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                         dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        } else if (dstPixelComponents == ePixelComponentAlpha) {
            PixelCopierUnPremult<float, 1, 1, float, 1, 1> fred(*this);
            fred.setPremultMaskMix(true, premultChannel, 1.);
            setupAndCopy(fred, time, renderWindow, renderScale,
                         srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                         dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        } // switch
    } else {
        // !unpremult && premult
        if (dstPixelComponents == ePixelComponentRGBA) {
            PixelCopierPremult<float, 4, 1, float, 4, 1> fred(*this);
            fred.setPremultMaskMix(true, premultChannel, 1.);
            setupAndCopy(fred, time, renderWindow, renderScale,
                         srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                         dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        } else if (dstPixelComponents == ePixelComponentRGB) {
            PixelCopierPremult<float, 3, 1, float, 3, 1> fred(*this);
            fred.setPremultMaskMix(true, premultChannel, 1.);
            setupAndCopy(fred, time, renderWindow, renderScale,
                         srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                         dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        } else if (dstPixelComponents == ePixelComponentAlpha) {
            PixelCopierPremult<float, 1, 1, float, 1, 1> fred(*this);
            fred.setPremultMaskMix(true, premultChannel, 1.);
            setupAndCopy(fred, time, renderWindow, renderScale,
                         srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                         dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        } // switch
    }
}

OCIO::ConstProcessorRcPtr
OCIODisplayPlugin::getProcessor(OfxTime time)
{
    string inputSpace;

    _ocio->getInputColorspaceAtTime(time, inputSpace);
    // (the render fails on a Choice value out of range, rather than apply another option)
    ChannelSelectorEnum channel = eChannelSelectorRGB;
    const int channel_i = _channel->getValueAtTime(time);
    checkChoiceValue(*this, *_channel, channel_i);
    (void)ofxsChoiceToEnum(channel_i, eChannelSelectorLuminance, &channel);
    string display;
    _display->getValueAtTime(time, display);
    string view;
    _view->getValueAtTime(time, view);
    double gain = _gain->getValueAtTime(time);
    double gamma = _gamma->getValueAtTime(time);

    AutoSetAndRestoreThreadLocale locale;
    const OCIO::ConstConfigRcPtr config = _ocio->getConfig();
    if (!config) {
        persistentErrorAndThrow(*this, "No OCIO config");
    }

    return processorOrFail([&] {
        const OCIO::ConstContextRcPtr context = _ocio->getLocalContext(config, time);
        const ProcKey key { OCIOConfigContextKey(config, context), inputSpace, channel, display, view, gain, gamma };

        return _procCache.get(key, [&]() -> OCIO::ConstProcessorRcPtr {
            auto displayViewTransform = OCIO::DisplayViewTransform::Create();
            displayViewTransform->setSrc(inputSpace.c_str());

            displayViewTransform->setDisplay(display.c_str());

            displayViewTransform->setView(view.c_str());

            auto transform = OCIO::LegacyViewingPipeline::Create();
            transform->setDisplayViewTransform(displayViewTransform);

            // Specify an (optional) linear color correction
            if (gain != 1.) {
                double m44[16];
                double offset4[4];
                const double slope4d[] = { gain, gain, gain, gain };
                OCIO::MatrixTransform::Scale(m44, offset4, slope4d);

                OCIO::MatrixTransformRcPtr mtx = OCIO::MatrixTransform::Create();
                mtx->setMatrix(m44);
                mtx->setOffset(offset4);

                transform->setLinearCC(mtx);
            }

            // Specify an (optional) post-display transform.
            if (gamma != 1.) {
                double exponent = 1.0 / (std::max)(1e-8, gamma);
                const double exponent4d[] = { exponent, exponent, exponent, exponent };
                OCIO::ExponentTransformRcPtr cc = OCIO::ExponentTransform::Create();
                cc->setValue(exponent4d);
                transform->setDisplayCC(cc);
            }

            // Add Channel swizzling
            if (channel != eChannelSelectorRGB) {
                int channelHot[4] = { 0, 0, 0, 0 };

                switch (channel) {
                case eChannelSelectorLuminance: // Luma
                    channelHot[0] = 1;
                    channelHot[1] = 1;
                    channelHot[2] = 1;
                    break;
                // case eChannelSelectorMatteOverlay: //  Channel overlay mode. Do rgb, and then swizzle later
                //     channelHot[0] = 1;
                //     channelHot[1] = 1;
                //     channelHot[2] = 1;
                //     channelHot[3] = 1;
                //     break;
                case eChannelSelectorRGB: // RGB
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
                OCIO::MatrixTransformRcPtr swizzle = OCIO::MatrixTransform::Create();
                swizzle->setMatrix(m44);
                swizzle->setOffset(offset);
                transform->setChannelView(swizzle);
            }

            return transform->getProcessor(config, context);
        });
    });
} // OCIODisplayPlugin::getProcessor

void
OCIODisplayPlugin::apply(double time,
                         const OfxRectI& renderWindow,
                         const OfxPointD& renderScale,
                         float* pixelData,
                         const OfxRectI& bounds,
                         PixelComponentEnum pixelComponents,
                         int pixelComponentCount,
                         int rowBytes)
{
    checkRenderWindow(renderWindow, bounds);
    checkProcessorComponents(pixelComponents);

    OCIOProcessor processor(*this);
    // set the images
    processor.setDstImg(pixelData, bounds, pixelComponents, pixelComponentCount, eBitDepthFloat, rowBytes);

    processor.setProcessor(getProcessor(time));

    // set the render window
    processor.setRenderWindow(renderWindow, renderScale);

    // Call the base class process member, this will call the derived templated process code
    processor.process();

    // Hack to emulate Channel overlay mode
    // if (channel == eChannelSelectorMatteOverlay) {
    //    for (int i = 0; i < rowWidth; ++i) {
    //        rOut[i] = rOut[i] + (1.0f - rOut[i]) * (0.5f * aOut[i]);
    //        gOut[i] = gOut[i] - gOut[i] * (0.5f * aOut[i]);
    //        bOut[i] = bOut[i] - bOut[i] * (0.5f * aOut[i]);
    //    }
    //}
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
OCIODisplayPlugin::contextAttached(bool createContextData)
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
            contextDetached(NULL);
        }
        _openGLContextData = new OCIOOpenGLContextData;
    }

    return NULL;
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
OCIODisplayPlugin::contextDetached(void* contextData)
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
        _openGLContextData = NULL;
    }
}

void
OCIODisplayPlugin::renderGPU(const RenderArguments& args)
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

    OCIOOpenGLContextData* contextData = NULL;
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

    OCIO::ConstProcessorRcPtr proc = getProcessor(args.time);
    assert(proc);

    GenericOCIO::applyGL(srcImg.get(), proc, contextData);
} // renderGPU

#endif // defined(OFX_SUPPORTS_OPENGLRENDER)

/* Override the render */
void
OCIODisplayPlugin::render(const RenderArguments& args)
{
    if (!_srcClip) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    if (!_dstClip) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    assert(_srcClip && _dstClip);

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

    const void* srcPixelData = NULL;
    OfxRectI bounds;
    PixelComponentEnum pixelComponents;
    BitDepthEnum bitDepth;
    int srcRowBytes;
    getImageData(srcImg.get(), &srcPixelData, &bounds, &pixelComponents, &bitDepth, &srcRowBytes);
    int pixelComponentCount = srcImg->getPixelComponentCount();

    // allocate temporary image
    int pixelBytes = pixelComponentCount * getComponentBytes(srcBitDepth);
    int tmpRowBytes = (args.renderWindow.x2 - args.renderWindow.x1) * pixelBytes;
    size_t memSize = (size_t)(args.renderWindow.y2 - args.renderWindow.y1) * (size_t)tmpRowBytes;
    ImageMemory mem(memSize, this);
    float* tmpPixelData = (float*)mem.lock();
    bool premult;
    int premultChannel;
    getPremultAndPremultChannelAtTime(args.time, premult, premultChannel);

    // copy renderWindow to the temporary image
    copyPixelData(premult, false, premultChannel, args.time, args.renderWindow, args.renderScale, srcPixelData, bounds, pixelComponents, pixelComponentCount, bitDepth, srcRowBytes, tmpPixelData, args.renderWindow, pixelComponents, pixelComponentCount, bitDepth, tmpRowBytes);

    /// do the color-space conversion
    apply(args.time, args.renderWindow, args.renderScale, tmpPixelData, args.renderWindow, pixelComponents, pixelComponentCount, tmpRowBytes);

    // copy the color-converted window and apply masking
    copyPixelData(false, premult, premultChannel, args.time, args.renderWindow, args.renderScale, tmpPixelData, args.renderWindow, pixelComponents, pixelComponentCount, bitDepth, tmpRowBytes, dstImg.get());
} // OCIODisplayPlugin::render

void
OCIODisplayPlugin::changedParam(const InstanceChangedArgs& args,
                                const string& paramName)
{
    if (!_ocio) {
        // #549: a host sent kOfxActionInstanceChanged for a setValue of the GenericOCIO constructor, during
        // kOfxActionCreateInstance, which is beyond the spec ("kOfxActionCreateInstance has been called on the
        // instance handle", ofxCore.h). Nothing is lost: GenericOCIO::changedParam() ignores its own setValues of the
        // menus (SettingColorspaces), and the constructor refreshes the display and view menus after it
        return;
    }

    // must clear persistent message, or render() is not called by Nuke after an error
    clearPersistentMessage();
    changedPremultParam(args, paramName); // (#457)

    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = _ocio->getConfig();

    if (!config || (paramName == kOCIOParamConfigFile)) {
        _ocio->changedParam(args, paramName);
        if ((paramName == kOCIOParamConfigFile) && (args.reason != eChangeTime) && _displayChoice) {
            // the menus of the new config (GenericOCIO only rebuilds the colorspace menus); as GenericOCIO does for
            // the colorspaces, a display that is not in the new config gets its default display, and then a view
            // that is not a view of the display the default view (a view that the viewing rules only leave out of
            // the menu is kept, as after any change that is not a user edit)
            const OCIO::ConstConfigRcPtr newConfig = _ocio->getConfig();
            buildDisplayMenu(newConfig, _displayChoice);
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
            displayCheck(args.time);
            refreshViewMenu(args.time, !hasView(newConfig, display, view));
        }

        return;
    }
    // the other parameters assume there is a valid config
    if (paramName == kParamDisplay) {
        assert(_display);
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
#ifdef OFX_SUPPORTS_OPENGLRENDER
    } else if (paramEffectsOpenGLAndTileSupport(paramName)) {
        setSupportsOpenGLAndTileInfoAtTime(args.time);
#endif
    } else {
        _ocio->changedParam(args, paramName);
        if ((paramName == kOCIOParamInputSpace) || (paramName == kOCIOParamInputSpaceChoice)) {
            // the viewing rules of the new input colorspace: after a user edit, an invalid view gets the default
            // view of the colorspace, as after a change of display
            refreshViewMenu(args.time, _ocio->isUserInputColorspaceEdit(args, paramName));
        }
    }
} // OCIODisplayPlugin::changedParam

void
OCIODisplayPlugin::changedClip(const InstanceChangedArgs& args,
                               const string& clipName)
{
    if ((clipName == kOfxImageEffectSimpleSourceClipName) && _srcClip && (args.reason == eChangeUserEdit)) {
        changedSrcClip(_srcClip);
    }
}

mDeclarePluginFactory(OCIODisplayPluginFactory, { ofxsThreadSuiteCheck(); }, {});

/** @brief The basic describe function, passed a plugin descriptor */
void
OCIODisplayPluginFactory::describe(ImageEffectDescriptor& desc)
{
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

    desc.setSupportsTiles(kSupportsTiles);
    desc.setSupportsMultiResolution(kSupportsMultiResolution);
    desc.setRenderThreadSafety(kRenderThreadSafety);

#ifdef OFX_SUPPORTS_OPENGLRENDER
    desc.setSupportsOpenGLRender(true);
#endif
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
OCIODisplayPluginFactory::describeInContext(ImageEffectDescriptor& desc,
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

    gHostIsNatron = (getImageEffectHostDescription()->isNatron);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");
    // insert OCIO parameters
    GenericOCIO::describeInContextInput(desc, context, page, OCIO::ROLE_REFERENCE);
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config = OCIO::GetCurrentConfig();
    const char* display = config ? config->getDefaultDisplay() : NULL;
    const char* view = display ? config->getDefaultView(display) : NULL;

    // display device
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamDisplay);
        param->setLabel(kParamDisplayLabel);
        param->setHint(kParamDisplayHint);
        param->setAnimates(false);
        if (display) {
            param->setDefault(display);
        }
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
        if (display) {
            param->setDefault(view);
        }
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
        param->setHint(kParamChannelSelectorHint);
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
        // assert(param->getNOptions() == eChannelSelectorMatteOverlay);
        // param->appendOption(kParamChannelSelectorOptionMatteOverlay);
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

    ofxsPremultDescribeParams(desc, page);
    OCIOPluginBase::definePremultSetParam(desc, page);
} // OCIODisplayPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
OCIODisplayPluginFactory::createInstance(OfxImageEffectHandle handle,
                                         ContextEnum /*context*/)
{
    return new OCIODisplayPlugin(handle);
}

static OCIODisplayPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
