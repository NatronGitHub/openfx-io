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
 * OCIOLogConvert plugin.
 * Use OpenColorIO to convert from SCENE_LINEAR to COMPOSITING_LOG (or back).
 */

#ifdef OFX_IO_USING_OCIO

#include <cstdlib>
#include <stdexcept> // std::runtime_error
#include <tuple> // std::tie
#include <utility> // std::swap
#ifdef DEBUG
#endif
#include "GenericOCIO.h"
#include "IOUtility.h"
#include "OCIOPluginBase.h"
#include "ofxsMaskMix.h"
#include "OCIOProcessorCache.h"
#include "ofxNatron.h"
#include "ofxsMacros.h"
#include "ofxsThreadSuite.h"

namespace OCIO = OCIO_NAMESPACE;

using namespace OFX;
using namespace IO;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "OCIOLogConvertOFX"
#define kPluginGrouping "Color/OCIO"
#define kPluginDescription "Use OpenColorIO to convert from SCENE_LINEAR to COMPOSITING_LOG (or back)."

#define kPluginIdentifier "fr.inria.openfx.OCIOLogConvert"
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
// Version 2 clamps the weight of the mask to [0, 1] (MaskClampEnum::eMaskClampWeight) and leaves alpha as it is
// (OCIOAlphaEnum::eAlphaKept); version 1 (obsolete, kept so that old projects render as before) does neither.
#define kPluginVersionMinorV1 2 // the minor version of version 1
#define kPluginVersionMajorMaskClamp 2 // the first major version that clamps the weight of the mask (ofxsMaskClampFromMajor)
static_assert(kPluginVersionMajorMaskClamp <= kPluginVersionMajor, "the first major version that clamps the mask weight must exist");
#define kPluginVersionMajorAlphaKept 2 // the first major version that leaves alpha as it is (ocioAlphaFromMajor)
static_assert(kPluginVersionMajorAlphaKept <= kPluginVersionMajor, "the first major version that keeps alpha must exist");

#define kSupportsTiles 1
#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kRenderThreadSafety eRenderFullySafe

#define kParamOperation "operation"
#define kParamOperationLabel "Operation"
#define kParamOperationHint "Operation to perform. Lin is the SCENE_LINEAR profile and Log is the COMPOSITING_LOG profile of the OCIO configuration."
#define kParamOperationOptionLogToLin "Log to Lin", "", "log2lin"
#define kParamOperationOptionLinToLog "Lin to Log", "", "lin2log"

static bool gWasOCIOEnvVarFound = false;

class OCIOLogConvertPlugin
    : public OCIOPluginBase {
public:
    OCIOLogConvertPlugin(OfxImageEffectHandle handle, MaskClampEnum maskClamp, OCIOAlphaEnum alpha);

    virtual ~OCIOLogConvertPlugin();

private:
    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;

    /* override changedParam */
    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;


    // override the rod call
    // virtual bool getRegionOfDefinition(const RegionOfDefinitionArguments &args, OfxRectD &rod) OVERRIDE FINAL;

    // override the roi call
    // virtual void getRegionsOfInterest(const RegionsOfInterestArguments &args, RegionOfInterestSetter &rois) OVERRIDE FINAL;

    virtual OCIO::ConstProcessorRcPtr getProcessor(OfxTime time) OVERRIDE FINAL;

    void loadConfig(double time);

    // the error of the last config load ("" if it loaded), a warning: the render then uses the current config (#728)
    virtual PersistentMessage configMessage() const OVERRIDE FINAL { return { Message::eMessageWarning, _configError }; }

private:
    // do not need to delete these, the ImageEffect is managing them for us
    string _ocioConfigFileName;
    string _configError; // (main thread)
    StringParam* _ocioConfigFile; //< filepath of the OCIO config file
    ChoiceParam* _mode;

    // Thread safety: render() runs concurrently in several threads (eRenderFullySafe), and concurrently with
    // changedParam() (main thread), which loads a new config. _ocioConfigFileName is only used by the main thread.
    // _config and _procCache have their own mutexes; the two are never held at the same time.
    OCIOSharedConfig _config;

    // everything that the processor depends on
    struct ProcKey {
        OCIOConfigContextKey configContext; // _config, its current context
        int mode = -1;

        auto tie() const { return std::tie(configContext, mode); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache; // (render threads)

};

OCIOLogConvertPlugin::OCIOLogConvertPlugin(OfxImageEffectHandle handle,
                                           MaskClampEnum maskClamp,
                                           OCIOAlphaEnum alpha)
    : OCIOPluginBase(handle, /*maskMix=*/true, maskClamp, alpha)
    , _ocioConfigFileName()
    , _ocioConfigFile(NULL)
    , _mode(NULL)
{
    _ocioConfigFile = fetchStringParam(kOCIOParamConfigFile);
    assert(_ocioConfigFile);
    _mode = fetchChoiceParam(kParamOperation);
    assert(_mode);

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    setSupportsOpenGLAndTileInfo();
#endif

    loadConfig(0.);
}

OCIOLogConvertPlugin::~OCIOLogConvertPlugin()
{
}

void
OCIOLogConvertPlugin::loadConfig(double time)
{
    string filename;

    _ocioConfigFile->getValueAtTime(time, filename);

    if (filename == _ocioConfigFileName) {
        return;
    }

    // the new config is built without the lock, then swapped in (render threads use the old one meanwhile)
    OCIO::ConstConfigRcPtr config;
    AutoSetAndRestoreThreadLocale locale;
    try {
        _ocioConfigFileName = filename;
        config = OCIO::Config::CreateFromFile(_ocioConfigFileName.c_str());
        _mode->setEnabled(true);
        _configError.clear();
        clearPersistentMessage();
    } catch (OCIO::Exception& e) {
        _ocioConfigFileName.clear();
        _mode->setEnabled(false);
        // (a warning, not an error: the render uses the current config, and a host such as Nuke doesn't render after
        // an error)
        _configError = string(e.what()) + " (using the current config)";
        setPersistentMessage(Message::eMessageWarning, "", _configError);
        config = OCIO::GetCurrentConfig();
    }
    // the old config is released here, without the lock (its processors are not used again: the key of _procCache
    // compares the config)
    (void)_config.exchange(std::move(config));
}

OCIO::ConstProcessorRcPtr
OCIOLogConvertPlugin::getProcessor(OfxTime time)
{
    // (the render fails on a Choice value out of range, rather than apply another option)
    const int mode_i = _mode->getValueAtTime(time);
    checkChoiceValue(*this, *_mode, mode_i);

    const OCIO::ConstConfigRcPtr config = _config.get();
    if (!config) {
        persistentErrorAndThrow(*this, "No OCIO config");
    }

    return processorOrFail([&] {
        const ProcKey key { OCIOConfigContextKey(config), mode_i };

        return _procCache.get(key, [&] {
            const char* src = 0;
            const char* dst = 0;

            if (mode_i == 0) {
                src = OCIO::ROLE_COMPOSITING_LOG;
                dst = OCIO::ROLE_SCENE_LINEAR;
            } else {
                src = OCIO::ROLE_SCENE_LINEAR;
                dst = OCIO::ROLE_COMPOSITING_LOG;
            }

            AutoSetAndRestoreThreadLocale locale;

            return config->getProcessor(src, dst);
        });
    });
} // getProcessor

bool
OCIOLogConvertPlugin::isIdentity(const IsIdentityArguments& args,
                                 Clip*& identityClip,
                                 double& /*identityTime*/
                                 ,
                                 int& /*view*/, std::string& /*plane*/)
{
    return isMaskMixIdentity(args, identityClip);
}

void
OCIOLogConvertPlugin::changedParam(const InstanceChangedArgs& args,
                                   const string& paramName)
{
    // clears the persistent message, and sets the config error again at the end (#728)
    const ChangedParamMessages messages(*this);
    changedPremultParam(args, paramName); // (#457)
    if (paramName == kOCIOParamConfigFile) {
        loadConfig(args.time); // re-load the new OCIO config
        if (!_config.get() && (args.reason == eChangeUserEdit)) {
            string filename;
            _ocioConfigFile->getValue(filename);
            sendMessage(Message::eMessageError, "", string("Cannot load OCIO config file \"") + filename + '"');
        }
    } else if (paramName == kOCIOHelpButton) {
        string msg = "OpenColorIO Help\n"
                     "The OCIO configuration file can be set using the \"OCIO\" environment variable, which should contain the full path to the .ocio file.\n"
                     "OpenColorIO version (compiled with / running with): " OCIO_VERSION "/";
        msg += OCIO::GetVersion();
        msg += '\n';
        if (const OCIO::ConstConfigRcPtr config = _config.get()) {
            const char* configdesc = config->getDescription();
            int configdesclen = std::strlen(configdesc);
            if (configdesclen > 0) {
                msg += "\nThis OCIO configuration is ";
                msg += configdesc;
                if (configdesc[configdesclen - 1] != '\n') {
                    msg += '\n';
                }
            }
            msg += '\n';

            {
                int csidx = config->getIndexForColorSpace(OCIO::ROLE_SCENE_LINEAR);
                const char* csname = config->getColorSpaceNameByIndex(csidx);
                ;
                msg += "SCENE_LINEAR colorspace: ";
                msg += csname;
                OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(csname);
                string csdesc = cs ? cs->getDescription() : "(no colorspace)";
                csdesc.erase(csdesc.find_last_not_of(" \n\r\t") + 1);
                int csdesclen = csdesc.size();
                if (csdesclen > 0) {
                    msg += " (";
                    msg += csdesc;
                    msg += ")\n";
                } else {
                    msg += '\n';
                }
            }
            msg += '\n';
            {
                int csidx = config->getIndexForColorSpace(OCIO::ROLE_COMPOSITING_LOG);
                const char* csname = config->getColorSpaceNameByIndex(csidx);
                ;
                msg += "COMPOSITING_LOG colorspace: ";
                msg += csname;
                OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(csname);
                string csdesc = cs ? cs->getDescription() : "(no colorspace)";
                csdesc.erase(csdesc.find_last_not_of(" \n\r\t") + 1);
                int csdesclen = csdesc.size();
                if (csdesclen > 0) {
                    msg += " (";
                    msg += csdesc;
                    msg += ")\n";
                } else {
                    msg += '\n';
                }
            }
        }
        sendMessage(Message::eMessageMessage, "", msg);
#ifdef OFX_SUPPORTS_OPENGLRENDER
    } else if (paramEffectsOpenGLAndTileSupport(paramName)) {
        setSupportsOpenGLAndTileInfoAtTime(args.time);
#endif
    }
} // OCIOLogConvertPlugin::changedParam

mDeclarePluginFactoryVersioned(OCIOLogConvertPluginFactory, { ofxsThreadSuiteCheck(); }, {});

/** @brief The basic describe function, passed a plugin descriptor */
template <unsigned int majorVersion>
void
OCIOLogConvertPluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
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
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
template <unsigned int majorVersion>
void
OCIOLogConvertPluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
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

    char* file = std::getenv("OCIO");
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config;
    if (file != NULL) {
        try {
            config = OCIO::Config::CreateFromFile(file);
            gWasOCIOEnvVarFound = true;
        } catch (OCIO::Exception& e) {
        }
    }

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");

    ////////// OCIO config file
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamConfigFile);
        param->setLabelAndHint(kOCIOParamConfigFileLabel);
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(true);
        // the OCIO config can only be set in a portable fashion using the environment variable.
        // Nuke, for example, doesn't support changing the entries in a ChoiceParam outside of describeInContext.
        // disable it, and set the default from the env variable.
        assert(getImageEffectHostDescription());
        // param->setEnabled(false); // done in constructor
        if (file == NULL) {
            param->setDefault("WARNING: Open an OCIO config file, or set the OCIO environnement variable");
        } else if (!config) {
            string s("ERROR: Invalid OCIO configuration '");
            s += file;
            s += '\'';
            param->setDefault(s);
        } else {
            param->setDefault(file);
        }
        param->setAnimates(false);
        desc.addClipPreferencesSlaveParam(*param);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kOCIOHelpButton);
        param->setLabel(kOCIOHelpButtonLabel);
        param->setHint(kOCIOHelpButtonHint);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamOperation);
        param->setLabel(kParamOperationLabel);
        param->setHint(kParamOperationHint);
        param->appendOption(kParamOperationOptionLogToLin);
        param->appendOption(kParamOperationOptionLinToLog);
        if (!config) {
            // param->setEnabled(false); // done in constructor
        }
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

#ifdef OFX_SUPPORTS_OPENGLRENDER
    desc.setSupportsOpenGLRender(true);
#endif
} // OCIOLogConvertPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
template <unsigned int majorVersion>
ImageEffect*
OCIOLogConvertPluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                          ContextEnum /*context*/)
{
    return new OCIOLogConvertPlugin(handle, ofxsMaskClampFromMajor(this->getMajorVersion(), kPluginVersionMajorMaskClamp),
                                    ocioAlphaFromMajor(this->getMajorVersion(), kPluginVersionMajorAlphaKept));
}

static OCIOLogConvertPluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static OCIOLogConvertPluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
