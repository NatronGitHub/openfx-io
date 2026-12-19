/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2026 The Natron Developers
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
 * OCIONamedTransform plugin.
 * Apply a named transform of the OpenColorIO config (OCIO 2) to the RGB channels.
 */

#ifdef OFX_IO_USING_OCIO

#include <cstdlib>
#include <mutex>
#include <stdexcept> // std::runtime_error
#include <string>
#include <tuple> // std::tie

#include "GenericOCIO.h"
#include "IOUtility.h"
#include "OCIOPluginBase.h"
#include "OCIOProcessorCache.h"
#include "ofxsMacros.h"
#include "ofxsMaskMix.h"
#include "ofxsThreadSuite.h"

namespace OCIO = OCIO_NAMESPACE;

using namespace OFX;
using namespace IO;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "OCIONamedTransformOFX"
#define kPluginGrouping "Color/OCIO"
#define kPluginDescription                                                                                                 \
    "OpenColorIO NamedTransform\n\n"                                                                                       \
    "Apply a named transform of the OpenColorIO configuration to the RGB channels of the image. Alpha is kept as it "     \
    "is, and the transform sees it as 1 (a transform whose RGB output depends on alpha computes as for an opaque "        \
    "pixel).\n\n"                                                                                                          \
    "A named transform is a stand-alone transform, with no fixed relationship to a reference space or a process space: " \
    "for example a utility curve that applies a 1D LUT without any conversion to a reference space. Its forward "        \
    "transform is applied (the inverse of its inverse transform if it has only that one).\n\n"                           \
    "Named transforms must first be defined in the named_transforms section of the OCIO configuration: see "             \
    "https://opencolorio.readthedocs.io/en/stable/guides/authoring/transforms.html#named-transforms"

#define kPluginIdentifier "fr.inria.openfx.OCIONamedTransform"
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.

#define kSupportsTiles 1
#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kRenderThreadSafety eRenderFullySafe

// The saved and rendered param is the string; the menu shows it and edits it, and is not saved (the string + index
// pattern of GenericOCIO's colorspace params)
#define kParamNamedTransform "namedTransform"
#define kParamNamedTransformLabel "Named Transform"
#define kParamNamedTransformHint                                                                                     \
    "The named transform to apply: its name, or one of its aliases, in any case (it is then replaced by its name). " \
    "In the menu, the levels are the families of the named transforms, and the items their names."
#define kParamNamedTransformChoice "namedTransformIndex"

// The named transform of config that name selects, or null: OCIO's lookup for menus, the name or an alias, in any
// case, among the active named transforms (Config::getIndexForNamedTransform(), OpenColorIO 2.6
// src/OpenColorIO/Config.cpp:3375-3394, on top of getNamedTransform(), Config.cpp:508-540). An inactive one (in the
// inactive_colorspaces list of the config) is not found, as an unknown name: the render fails, and the name is kept. A
// prefix or a menu label ("family/name") is not a name. (Called with the C locale, see AutoSetAndRestoreThreadLocale.)
OCIO::ConstNamedTransformRcPtr
lookupNamedTransform(const OCIO::ConstConfigRcPtr& config,
                     const string& name)
{
    if (config->getIndexForNamedTransform(name.c_str()) < 0) {
        return OCIO::ConstNamedTransformRcPtr();
    }

    return config->getNamedTransform(name.c_str());
}

// The message of a name that lookupNamedTransform() doesn't find
string
unknownNamedTransformMessage(const OCIO::ConstConfigRcPtr& config,
                             const string& name)
{
    if (config->getNumNamedTransforms() == 0) {
        return "The OCIO config has no named transform.";
    }
    if (name.empty()) {
        return "No named transform selected.";
    }

    return "Named transform \"" + name + "\" is not in the OCIO config, or is inactive.";
}

// The menu of the active named transforms of config, in the config's order, labelled by GenericOCIO::menuLabel(): in a
// host with cascading menus, "family/name" (a family with the config's family separator gives more levels; an empty
// family puts the entry at the top level; a "/" of the name doesn't), else "name"; the option hint is the
// description. ChoiceParamType may be ChoiceParamDescriptor or ChoiceParam.
template <typename ChoiceParamType>
void
buildNamedTransformMenu(const OCIO::ConstConfigRcPtr& config,
                        ChoiceParamType* choice,
                        bool cascading)
{
    choice->resetOptions();
    if (!config) {
        return;
    }
    for (int i = 0; i < config->getNumNamedTransforms(); ++i) {
        const char* name = config->getNamedTransformNameByIndex(i);
        const OCIO::ConstNamedTransformRcPtr nt = config->getNamedTransform(name);
        choice->appendOption(GenericOCIO::menuLabel(nt ? nt->getFamily() : "", config->getFamilySeparator(), name, cascading), nt ? GenericOCIO::oneLine(nt->getDescription()) : string());
    }
}

class OCIONamedTransformPlugin
    : public OCIOPluginBase {
public:
    explicit OCIONamedTransformPlugin(OfxImageEffectHandle handle);

private:
    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;

    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;

    // the host purges its caches: read the LUT files of the config again (as GenericOCIO::purgeCaches())
    virtual void purgeCaches() OVERRIDE FINAL;

    // the processor of the named transform at time, or NULL if it is a no-op
    virtual OCIO::ConstProcessorRcPtr getProcessor(OfxTime time) OVERRIDE FINAL;

    // (the main thread functions below use the config of _config without its lock: only the main thread replaces it)

    // loads the config of the OCIO config file param, if it changed, and rebuilds the menu (in Natron)
    void loadConfig();
    // a new instance (an empty name: a saved name is never empty, since the default is): the first active named
    // transform of the instance's config, set by the plug-in, so that the host saves it (a value that depends on the
    // config is never the default)
    void selectFirstIfEmpty(double time);
    // the error of an empty name with config (that of the render): no config, no active named transform, or none
    // selected
    string emptyNameError(const OCIO::ConstConfigRcPtr& config) const;
    // an empty name at time (e.g. a new instance without a config or without an active named transform): the
    // persistent error of the render, at once (changedParam() clears it, and sets it again while the name is empty)
    void errorIfEmpty(double time);
    // gives the string param the name of the named transform that it selects at time, if it selects one (3.3), and if
    // the string param has no expression or link (as GenericOCIO: its value is that of the expression)
    void canonicalizeName(double time);
    // shows the menu at the named transform of the string param at time, if the menu has it, else the string param
    void refreshMenu(double time);
    // the user chose an entry of the menu: sets the string param to its named transform (not if it has an expression
    // or a link)
    void changedMenu(double time);
    // the error of the last config load ("" if it loaded)
    string configError() const;
    // the error of the last config load (#728)
    virtual PersistentMessage configMessage() const OVERRIDE FINAL { return { Message::eMessageError, configError() }; }

    // do not need to delete these, the ImageEffect is managing them for us
    StringParam* _ocioConfigFile; //< filepath of the OCIO config file
    StringParam* _namedTransform; //< the saved and rendered name
    ChoiceParam* _namedTransformChoice; //< its menu (not saved)
    StringParam* _contextKeys[GenericOCIO::kContextVariables];
    StringParam* _contextValues[GenericOCIO::kContextVariables];

    // Main thread only: the config file of _config, and of the entries of the menu (built by describeInContext() from
    // $OCIO, the default of the config file param; rebuilt in Natron by loadConfig())
    string _ocioConfigFileName;
    string _menuFileName;
    bool _menuIsOk; //< the menu's entries are those of _config

    // Thread safety: render() runs concurrently in several threads (eRenderFullySafe), and concurrently with
    // changedParam() (main thread), which loads a new config. _config, _configError and _procCache have their own
    // mutexes, never held at the same time.
    OCIOSharedConfig _config;
    mutable std::mutex _configErrorMutex; // guards _configError
    string _configError;

    // everything that the processor depends on
    struct ProcKey {
        OCIOConfigContextKey configContext; // _config, and the local context (the context params)
        string name; // the canonical name of the named transform

        auto tie() const { return std::tie(configContext, name); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache; // (render threads)
};

OCIONamedTransformPlugin::OCIONamedTransformPlugin(OfxImageEffectHandle handle)
    // (a new plug-in: the weight of the mask is clamped to [0, 1], ofxsMaskMix.h)
    : OCIOPluginBase(handle, /*maskMix=*/true, MaskClampEnum::eMaskClampWeight, OCIOAlphaEnum::eAlphaKept)
    , _ocioConfigFile(fetchStringParam(kOCIOParamConfigFile))
    , _namedTransform(fetchStringParam(kParamNamedTransform))
    , _namedTransformChoice(fetchChoiceParam(kParamNamedTransformChoice))
    , _contextKeys()
    , _contextValues()
    , _ocioConfigFileName()
    , _menuFileName()
    , _menuIsOk(true)
{
    assert(_ocioConfigFile && _namedTransform && _namedTransformChoice);
    GenericOCIO::fetchContextParams(*this, _contextKeys, _contextValues);
    _ocioConfigFile->getDefault(_menuFileName);

    // a new instance, or a loaded project: the saved name is resolved in the config (setValue() may be called from
    // createInstance, OFX ofxParameter.rst, "Setting Parameters")
    loadConfig();
    const double time = timeLineGetTime();
    selectFirstIfEmpty(time);
    canonicalizeName(time);
    refreshMenu(time);
    errorIfEmpty(time);
}

string
OCIONamedTransformPlugin::emptyNameError(const OCIO::ConstConfigRcPtr& config) const
{
    if (!config) {
        const string error = configError();

        return error.empty() ? string("No OCIO config") : error;
    }

    return unknownNamedTransformMessage(config, string());
}

void
OCIONamedTransformPlugin::errorIfEmpty(double time)
{
    string name;
    _namedTransform->getValueAtTime(time, name);
    if (name.empty()) {
        AutoSetAndRestoreThreadLocale locale;
        setPersistentMessage(Message::eMessageError, "", emptyNameError(_config.getOnMainThread()));
    }
}

void
OCIONamedTransformPlugin::selectFirstIfEmpty(double time)
{
    const OCIO::ConstConfigRcPtr& config = _config.getOnMainThread();
    if (!config || GenericOCIO::stringHasExpression(_namedTransform)) {
        return;
    }
    string name;
    _namedTransform->getValueAtTime(time, name);
    AutoSetAndRestoreThreadLocale locale;
    if (name.empty() && (config->getNumNamedTransforms() > 0)) {
        _namedTransform->setValue(string(config->getNamedTransformNameByIndex(0)));
    }
}

string
OCIONamedTransformPlugin::configError() const
{
    std::lock_guard<std::mutex> guard(_configErrorMutex);

    return _configError;
}

void
OCIONamedTransformPlugin::loadConfig()
{
    string filename;
    _ocioConfigFile->getValue(filename);
    if (filename == _ocioConfigFileName) {
        return;
    }

    // the new config is built without the lock, then swapped in (render threads use the old one meanwhile)
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config;
    string error;
    try {
        config = OCIO::Config::CreateFromFile(filename.c_str());
        _ocioConfigFileName = filename;
    } catch (const OCIO::Exception& e) {
        _ocioConfigFileName.clear();
        error = string("OpenColorIO error: ") + e.what();
        setPersistentMessage(Message::eMessageError, "", error);
    }
    {
        std::lock_guard<std::mutex> guard(_configErrorMutex);
        _configError = error;
    }
    // the old config is released here, without the lock (its processors are not used again: the key of _procCache
    // compares the config)
    (void)_config.exchange(std::move(config));

    if (_config.getOnMainThread()) {
        if (getImageEffectHostDescription()->isNatron) {
            // Natron can change the entries of a choice param of an instance
            buildNamedTransformMenu(_config.getOnMainThread(), _namedTransformChoice, _namedTransformChoice->getIsCascading());
            _menuFileName = _ocioConfigFileName;
        }
        _menuIsOk = (_ocioConfigFileName == _menuFileName);
    }
}

void
OCIONamedTransformPlugin::canonicalizeName(double time)
{
    const OCIO::ConstConfigRcPtr& config = _config.getOnMainThread();
    if (!config || GenericOCIO::stringHasExpression(_namedTransform)) {
        return;
    }
    string name;
    _namedTransform->getValueAtTime(time, name);
    AutoSetAndRestoreThreadLocale locale;
    const OCIO::ConstNamedTransformRcPtr nt = lookupNamedTransform(config, name);
    // (an unknown or inactive name is kept as it is: it works again with a config that has it)
    if (nt && (name != nt->getName())) {
        _namedTransform->setValue(string(nt->getName()));
    }
}

void
OCIONamedTransformPlugin::refreshMenu(double time)
{
    const OCIO::ConstConfigRcPtr& config = _config.getOnMainThread();
    int index = -1;
    if (config && _menuIsOk) {
        string name;
        _namedTransform->getValueAtTime(time, name);
        AutoSetAndRestoreThreadLocale locale;
        index = config->getIndexForNamedTransform(name.c_str());
    }
    if (index >= 0) {
        // (only if it differs: to avoid an infinite loop on hosts that report the plug-in's edits as user edits)
        if (_namedTransformChoice->getValue() != index) {
            _namedTransformChoice->setValue(index);
        }
    }
    // the menu if it shows the name, else the string param (no config, a menu of another config, a name that is not
    // in the menu)
    _namedTransform->setIsSecretAndDisabled(index >= 0);
    _namedTransformChoice->setIsSecretAndDisabled(index < 0);
}

void
OCIONamedTransformPlugin::changedMenu(double time)
{
    const OCIO::ConstConfigRcPtr& config = _config.getOnMainThread();
    if (!config || !_menuIsOk || GenericOCIO::stringHasExpression(_namedTransform)) {
        return;
    }
    const int index = _namedTransformChoice->getValue();
    AutoSetAndRestoreThreadLocale locale;
    const char* name = config->getNamedTransformNameByIndex(index); // ("" out of range)
    if (!name || !*name) {
        return;
    }
    string old;
    _namedTransform->getValueAtTime(time, old);
    if (config->getIndexForNamedTransform(old.c_str()) != index) {
        _namedTransform->setValue(string(name));
    }
}

void
OCIONamedTransformPlugin::purgeCaches()
{
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ClearAllCaches(); // OCIO's file caches: the LUT files are read again
    // and a copy of the config, whose processor cache is empty (see GenericOCIO::purgeCaches()); its address also
    // changes the key of _procCache
    const OCIO::ConstConfigRcPtr config = _config.get();
    if (config) {
        _config.replaceIf(config, config->createEditableCopy());
    }
}

OCIO::ConstProcessorRcPtr
OCIONamedTransformPlugin::getProcessor(OfxTime time)
{
    const OCIO::ConstConfigRcPtr config = _config.get(); // (one copy for the whole call)
    string name;
    _namedTransform->getValueAtTime(time, name);
    if (!config) {
        persistentErrorAndThrow(*this, emptyNameError(config));
    }

    AutoSetAndRestoreThreadLocale locale;
    // resolved first (4.2): OCIO's getProcessor() with an unknown name fails with a misleading message
    const OCIO::ConstNamedTransformRcPtr nt = lookupNamedTransform(config, name);
    if (!nt) {
        persistentErrorAndThrow(*this, unknownNamedTransformMessage(config, name));
    }
    const string canonical = nt->getName();

    const OCIO::ConstProcessorRcPtr proc = processorOrFail([&] {
        const OCIO::ConstContextRcPtr context = GenericOCIO::localContext(config, _contextKeys, _contextValues, time);
        const ProcKey key { OCIOConfigContextKey(config, context), canonical };

        return _procCache.get(key, [&] {
            try {
                // the forward transform: its transform, else the inverse of its inverse transform
                // (NamedTransform::GetTransform(), OpenColorIO 2.6 src/OpenColorIO/NamedTransform.cpp:182-215). A
                // transform that fails to build is an error, even with an inverse transform.
                return config->getProcessor(context, nt, OCIO::TRANSFORM_DIR_FORWARD);
            } catch (const OCIO::Exception& e) {
                throw std::runtime_error("Cannot create the OCIO processor for named transform \"" + canonical + "\": " + e.what());
            }
        });
    });

    return proc->isNoOp() ? OCIO::ConstProcessorRcPtr() : proc;
} // getProcessor

bool
OCIONamedTransformPlugin::isIdentity(const IsIdentityArguments& args,
                                     Clip*& identityClip,
                                     double& /*identityTime*/,
                                     int& /*view*/,
                                     std::string& /*plane*/)
{
    if (isMaskMixIdentity(args, identityClip)) {
        return true;
    }
    // (fails as the render does: an unknown name, or a processor that can't be built)
    if (!getProcessor(args.time)) {
        identityClip = _srcClip;

        return true;
    }

    return false;
}

void
OCIONamedTransformPlugin::changedParam(const InstanceChangedArgs& args,
                                       const string& paramName)
{
    // clears the persistent message, and sets the config error again at the end (#728)
    const ChangedParamMessages messages(*this);
    changedPremultParam(args, paramName); // (#457)
    if (paramName == kOCIOParamConfigFile) {
        loadConfig(); // re-load the new OCIO config, and rebuild the menu
        if (args.reason == eChangeUserEdit) {
            // the user sets up the node: an empty name (e.g. a new instance without a config) gets the first named
            // transform of the new config, as at creation (never in a project load, a plug-in edit)
            selectFirstIfEmpty(args.time);
        }
        // the name stays (it works again with a config that has it), and is resolved in the new config
        canonicalizeName(args.time);
        refreshMenu(args.time);
        if (!_config.getOnMainThread() && (args.reason == eChangeUserEdit)) {
            string filename;
            _ocioConfigFile->getValue(filename);
            sendMessage(Message::eMessageError, "", string("Cannot load OCIO config file \"") + filename + '"');
        }
    } else if (paramName == kParamNamedTransform) {
        // every path (a user or script edit, the plug-in's own edits): the same lookup
        canonicalizeName(args.time);
        refreshMenu(args.time);
    } else if ((paramName == kParamNamedTransformChoice) && (args.reason == eChangeUserEdit)) {
        changedMenu(args.time);
        refreshMenu(args.time);
    } else if (paramName == kOCIOHelpButton) {
        string msg = "OpenColorIO Help\n"
                     "The OCIO configuration file can be set using the \"OCIO\" environment variable, which should contain the full path to the .ocio file.\n"
                     "OpenColorIO version (compiled with / running with): " OCIO_VERSION "/";
        msg += OCIO::GetVersion();
        msg += '\n';
        if (const OCIO::ConstConfigRcPtr& config = _config.getOnMainThread()) {
            AutoSetAndRestoreThreadLocale locale;
            const string configdesc = GenericOCIO::oneLine(config->getDescription());
            if (!configdesc.empty()) {
                msg += "\nThis OCIO configuration is " + configdesc + '\n';
            }
            const int n = config->getNumNamedTransforms(OCIO::NAMEDTRANSFORM_ALL);
            msg += (n == 0) ? "\nNo named transform in this OCIO configuration.\n" : "\nNamed transforms in this OCIO configuration:\n";
            for (int i = 0; i < n; ++i) {
                const char* ntname = config->getNamedTransformNameByIndex(OCIO::NAMEDTRANSFORM_ALL, i);
                const OCIO::ConstNamedTransformRcPtr nt = config->getNamedTransform(ntname);
                const string ntdesc = nt ? GenericOCIO::oneLine(nt->getDescription()) : string();
                msg += "- ";
                msg += ntname;
                if (config->getIndexForNamedTransform(ntname) < 0) {
                    msg += " (inactive)";
                }
                msg += ntdesc.empty() ? string() : (": " + ntdesc);
                msg += '\n';
            }
        }
        sendMessage(Message::eMessageMessage, "", msg);
    }
    // (after any param, since the message was cleared: also one that doesn't make the host render again)
    errorIfEmpty(args.time);
} // OCIONamedTransformPlugin::changedParam

mDeclarePluginFactory(OCIONamedTransformPluginFactory, { ofxsThreadSuiteCheck(); }, {});

void
OCIONamedTransformPluginFactory::describe(ImageEffectDescriptor& desc)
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
}

void
OCIONamedTransformPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                                   ContextEnum context)
{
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

    // the config of $OCIO: the default of the config file param, and the entries of the menu
    const char* file = std::getenv("OCIO");
    AutoSetAndRestoreThreadLocale locale;
    OCIO::ConstConfigRcPtr config;
    if (file != NULL) {
        try {
            config = OCIO::Config::CreateFromFile(file);
        } catch (const OCIO::Exception&) {
        }
    }

    PageParamDescriptor* page = desc.definePageParam("Controls");

    ////////// OCIO config file
    {
        StringParamDescriptor* param = desc.defineStringParam(kOCIOParamConfigFile);
        param->setLabelAndHint(kOCIOParamConfigFileLabel);
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(true);
        // the OCIO config can only be set in a portable fashion using the environment variable (OFX has no project
        // config): its default is $OCIO
        if (file == NULL) {
            param->setDefault("WARNING: Open an OCIO config file, or set the OCIO environment variable");
        } else if (!config) {
            param->setDefault(string("ERROR: Invalid OCIO configuration '") + file + '\'');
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
    ////////// Named transform: the string, then its menu
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamNamedTransform);
        param->setLabelAndHint(kParamNamedTransformLabel, kParamNamedTransformHint);
        // no default (empty): a new instance gets the first active named transform of its config from the plug-in
        // (selectFirstIfEmpty()), so that the name, which depends on the config, is always saved: a host saves a
        // param only if it differs from its default. (A string param, not a StrChoice: the host keeps any saved name,
        // also one that the options of describe, from $OCIO, don't have.)
        param->setAnimates(false); // (as the colorspace params, #544)
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamNamedTransformChoice);
        param->setLabelAndHint(kParamNamedTransformLabel, kParamNamedTransformHint);
        const bool cascading = getImageEffectHostDescription()->supportsCascadingChoices;
        param->setCascading(cascading);
        buildNamedTransformMenu(config, param, cascading);
        param->setAnimates(false);
        param->setEvaluateOnChange(false); // evaluate only when the StringParam is changed
        param->setIsPersistent(false); // don't save/serialize
        if (page) {
            page->addChild(*param);
        }
    }

    // (no enableGPU param: no OpenGL render)

    GenericOCIO::describeInContextContext(desc, context, page);

    ofxsPremultDescribeParams(desc, page);
    OCIOPluginBase::definePremultSetParam(desc, page);
    ofxsMaskMixDescribeParams(desc, page);
} // OCIONamedTransformPluginFactory::describeInContext

ImageEffect*
OCIONamedTransformPluginFactory::createInstance(OfxImageEffectHandle handle,
                                                ContextEnum /*context*/)
{
    return new OCIONamedTransformPlugin(handle);
}

static OCIONamedTransformPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
