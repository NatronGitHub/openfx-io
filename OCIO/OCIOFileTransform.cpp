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
 * OCIOFileTransform plugin.
 * Apply a LUT conversion loaded from file.
 */

#ifdef OFX_IO_USING_OCIO

// #include <stdio.h> // for snprintf & _snprintf
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#include <windows.h>
#if defined(_MSC_VER) && _MSC_VER < 1900
#define snprintf _snprintf
#endif
#endif // defined(_WIN32) || defined(__WIN32__) || defined(WIN32)

#ifdef DEBUG
#include <cstdio>
#endif
#include <memory> // std::unique_ptr
#include <stdexcept> // std::runtime_error
#include <tuple> // std::tie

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
using namespace OFX::IO;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "OCIOFileTransformOFX"
#define kPluginGrouping "Color/OCIO"
#define kPluginDescription "Use OpenColorIO to apply a transform loaded from the given "       \
                           "file.\n\n"                                                         \
                           "This is usually a 1D or 3D LUT file, but can be other file-based " \
                           "transform, for example an ASC ColorCorrection XML file.\n\n"       \
                           "Note that the file's transform is applied with no special "        \
                           "input/output colorspace handling - so if the file expects "        \
                           "log-encoded pixels, but you apply the node to a linear "           \
                           "image, you will get incorrect results."
// (version 2 has the Working Space param, which does that handling)
#define kPluginDescriptionWorkingSpace "\n\nThe Working Space param applies the file's transform in another colorspace."

#define kPluginIdentifier "fr.inria.openfx.OCIOFileTransform"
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
#define kPluginVersionMajorWorkingSpace 2 // the first major version with the Working Space param
static_assert(kPluginVersionMajorWorkingSpace <= kPluginVersionMajor, "the first major version with a working space must exist");

#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kRenderThreadSafety eRenderFullySafe

#define kParamFile "file"
#define kParamFileLabel "File"
#define kParamFileHint "File containing the transform."

// Reload button, and hidden "version" knob to invalidate cache on reload
#define kParamReload "reload"
#define kParamReloadLabel "Reload"
#define kParamReloadHint "Reloads specified files"
#define kParamVersion "version"

#define kParamCCCID "cccId"
#define kParamCCCIDLabel "CCC Id"
#define kParamCCCIDHint "If the source file is an ASC CDL CCC (color correction collection), " \
                        "this specifies the id to lookup. OpenColorIO::Contexts (envvars) are obeyed."
#define kParamCCCIDChoice "cccIdIndex"

#define kParamDirection "direction"
#define kParamDirectionLabel "Direction"
#define kParamDirectionHint "Transform direction."
#define kParamDirectionOptionForward "Forward", "", "forward"
#define kParamDirectionOptionInverse "Inverse", "", "inverse"

#define kParamInterpolation "interpolation"
#define kParamInterpolationLabel "Interpolation"
#define kParamInterpolationHint "Interpolation method. For files that are not LUTs (mtx, etc) this is ignored."
#define kParamInterpolationOptionNearest "Nearest", "", "nearest"
#define kParamInterpolationOptionLinear "Linear", "", "linear"
#define kParamInterpolationOptionTetrahedral "Tetrahedral", "", "tetrahedral"
#define kParamInterpolationOptionBest "Best", "", "best"

static bool gHostIsNatron = false; // TODO: generate a CCCId choice param kParamCCCIDChoice from available IDs

class OCIOFileTransformPlugin
    : public OCIOPluginBase {
public:
    OCIOFileTransformPlugin(OfxImageEffectHandle handle, MaskClampEnum maskClamp, OCIOAlphaEnum alpha, PremultRuleEnum premultRule);

    virtual ~OCIOFileTransformPlugin();

private:
    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;

    // (OCIOPluginBase::changedParam())
    virtual void changedOCIOParam(const InstanceChangedArgs& args, const string& paramName, ChangedParamMessages& messages) OVERRIDE FINAL;
    // (#549: changedParam() ignores the changes while _ocio is NULL)
    virtual bool instanceIsReady() const OVERRIDE FINAL { return (bool)_ocio; }
    // the host purges its caches: the LUT files of the working space are read again (GenericOCIO::purgeCaches())
    virtual void purgeCaches() OVERRIDE FINAL { _ocio->purgeCaches(); }

    // override the rod call
    // virtual bool getRegionOfDefinition(const RegionOfDefinitionArguments &args, OfxRectD &rod) OVERRIDE FINAL;

    // override the roi call
    // virtual void getRegionsOfInterest(const RegionsOfInterestArguments &args, RegionOfInterestSetter &rois) OVERRIDE FINAL;

    virtual OCIO::ConstProcessorRcPtr getProcessor(OfxTime time) OVERRIDE FINAL;

    void updateCCCId();

private:
    // do not need to delete these, the ImageEffect is managing them for us
    StringParam* _file;
    IntParam* _version;
    StringParam* _cccid;
    ChoiceParam* _direction;
    ChoiceParam* _interpolation;
    // the Working Space param (version 2, GenericOCIO::describeInContextWorkingSpace(); none in version 1), and the
    // current config, in which it is (always set, once constructed)
    std::unique_ptr<GenericOCIO> _ocio;

    // everything that the processor depends on
    struct ProcKey {
        OCIOConfigContextKey configContext; // the current config of _ocio, its current context (search path)
        string file;
        string cccid;
        int version = -1; // the hidden "version" param, which Reload increments
        OCIO::TransformDirection direction = OCIO::TRANSFORM_DIR_FORWARD;
        OCIO::Interpolation interpolation = OCIO::INTERP_UNKNOWN;
        string workingSpace;

        auto tie() const { return std::tie(configContext, file, cccid, version, direction, interpolation, workingSpace); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache; // (render threads)

};

OCIOFileTransformPlugin::OCIOFileTransformPlugin(OfxImageEffectHandle handle,
                                                 MaskClampEnum maskClamp,
                                                 OCIOAlphaEnum alpha,
                                                 PremultRuleEnum premultRule)
    : OCIOPluginBase(handle, /*maskMix=*/true, maskClamp, alpha, premultRule)
    , _file(NULL)
    , _version(NULL)
    , _cccid(NULL)
    , _direction(NULL)
    , _interpolation(NULL)
    , _ocio()
{
    _file = fetchStringParam(kParamFile);
    _version = fetchIntParam(kParamVersion);
    _cccid = fetchStringParam(kParamCCCID);
    _direction = fetchChoiceParam(kParamDirection);
    _interpolation = fetchChoiceParam(kParamInterpolation);
    assert(_file && _version && _cccid && _direction && _interpolation);

    updateCCCId();
    // assigned only once constructed: its constructor sets the working space and its menu, and a host may send
    // instanceChanged for them during kOfxActionCreateInstance (#549), which changedParam() ignores while _ocio is NULL
    _ocio.reset(new GenericOCIO(this, OCIOColorspaceMenu::colorspaces, OCIONewColorspace { OCIO::ROLE_SCENE_LINEAR }));
}

OCIOFileTransformPlugin::~OCIOFileTransformPlugin()
{
}

OCIO::ConstProcessorRcPtr
OCIOFileTransformPlugin::getProcessor(OfxTime time)
{
    string file;

    _file->getValueAtTime(time, file);
    if (file.empty()) {
        // the identity (see isIdentity()): a host may render anyway, or render on the GPU
        return OCIO::ConstProcessorRcPtr();
    }
    string cccid;
    _cccid->getValueAtTime(time, cccid);
    const int version = _version->getValueAtTime(time);
    // (the render fails on a Choice value out of range, rather than apply another option)
    const int direction_i = _direction->getValueAtTime(time);
    checkChoiceValue(*this, *_direction, direction_i);
    const int interpolation_i = _interpolation->getValueAtTime(time);
    checkChoiceValue(*this, *_interpolation, interpolation_i);
    const OCIO::TransformDirection direction = (direction_i == 0) ? OCIO::TRANSFORM_DIR_FORWARD : OCIO::TRANSFORM_DIR_INVERSE;
    OCIO::Interpolation interpolation;
    switch (interpolation_i) {
    case 0:
        interpolation = OCIO::INTERP_NEAREST;
        break;
    case 1:
        interpolation = OCIO::INTERP_LINEAR;
        break;
    case 2:
        interpolation = OCIO::INTERP_TETRAHEDRAL;
        break;
    case 3:
        interpolation = OCIO::INTERP_BEST;
        break;
    default:
        // (never: checked above)
        assert(false);
        interpolation = OCIO::INTERP_LINEAR;
        break;
    }

    return processorOrFail([&] {
        AutoSetAndRestoreThreadLocale locale;
        const OCIOWorkingSpace ws = ocioWorkingSpaceAtTime(*_ocio, time);
        const OCIO::ConstConfigRcPtr& config = ws.config;
        const string& workingSpace = ws.name;
        const ProcKey key { OCIOConfigContextKey(config), file, cccid, version, direction, interpolation, workingSpace };

        return _procCache.get(key, [&] {
            OCIO::FileTransformRcPtr transform = OCIO::FileTransform::Create();
            transform->setSrc(file.c_str());
            transform->setCCCId(cccid.c_str());
            transform->setDirection(direction);
            transform->setInterpolation(interpolation);

            // Bypass the processor cache of the config: its key is the transform's arguments, not the contents of
            // the file, and OCIO::ClearAllCaches() (Reload) "does not apply to instance-specific caches such as the
            // Processor cache in a Config instance" (OpenColorIO.h). The shared current config is const, and its
            // clearProcessorCache() isn't, so build in an editable copy: the copy's processor cache starts empty
            // (Config::Impl::operator=), so it always builds; the default flags keep the processor's CPU/GPU caches.
            // (_procCache keeps the processor; the LUT itself is in OCIO's file cache, which Reload clears.)
            OCIO::ConfigRcPtr copy = config->createEditableCopy();

            return copy->getProcessor(ocioInWorkingSpace(copy, workingSpace, transform), OCIO::TRANSFORM_DIR_FORWARD);
        });
    });
} // getProcessor

bool
OCIOFileTransformPlugin::isIdentity(const IsIdentityArguments& args,
                                    Clip*& identityClip,
                                    double& /*identityTime*/
                                    ,
                                    int& /*view*/, std::string& /*plane*/)
{
    string file;
    _file->getValueAtTime(args.time, file);
    if (file.empty()) {
        identityClip = srcClip();

        return true;
    }

    return isMaskMixIdentity(args, identityClip);
}

void
OCIOFileTransformPlugin::updateCCCId()
{
    // The CCC Id selects a correction of a .cdl, .cc or .ccc file (OCIO's FileTransform: "Load the CDL from the src
    // .cdl, .cc, or .ccc file"). The extension is the part after the last '.', in lowercase.
    // TODO: Could this be queried from the processor?
    string srcstring;

    _file->getValue(srcstring);
    const string ext = extension(srcstring);
    _cccid->setIsSecretAndDisabled( !( (ext == "cc") || (ext == "ccc") || (ext == "cdl") ) );
}

void
OCIOFileTransformPlugin::changedOCIOParam(const InstanceChangedArgs& args,
                                          const string& paramName,
                                          ChangedParamMessages& /*messages*/)
{
    // Only show the cccid knob when loading a .cdl/.cc/.ccc file. Set
    // hidden state when the src is changed, or the node properties
    // are shown
    if (paramName == kParamFile) {
        updateCCCId();
    } else if ((paramName == kOCIOParamInputSpace) || (paramName == kOCIOParamInputSpaceChoice)) {
        _ocio->changedParam(args, paramName); // (the working space)
    } else if ((paramName == kParamReload) && (args.reason == eChangeUserEdit)) {
        // clear OCIO's file caches before the version change, which invalidates the host's and _procCache: a render
        // in between would cache the old file contents under the new version (and a copy of the config, whose processor
        // cache is empty, for the LUT files of the working space)
        _ocio->purgeCaches();
        _version->setValue(_version->getValue() + 1); // invalidate the node cache
    }
}

mDeclarePluginFactoryVersioned(OCIOFileTransformPluginFactory, { ofxsThreadSuiteCheck(); }, {});
static string
supportedFormats()
{
    string s = "Supported formats:\n";

    for (int i = 0; i < OCIO::FileTransform::GetNumFormats(); ++i) {
        const char* name = OCIO::FileTransform::GetFormatNameByIndex(i);
        const char* exten = OCIO::FileTransform::GetFormatExtensionByIndex(i);
        s += string("\n.") + exten + " (" + name + ")";
    }

    return s;
}

/** @brief The basic describe function, passed a plugin descriptor */
template <unsigned int majorVersion>
void
OCIOFileTransformPluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
{
    desc.setIsObsolete(majorVersion < kPluginVersionMajor);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginGrouping(kPluginGrouping);
    desc.setPluginDescription(string(kPluginDescription) + ((majorVersion >= kPluginVersionMajorWorkingSpace) ? kPluginDescriptionWorkingSpace : "")
                              + ((majorVersion >= kPluginVersionMajorAlphaKept) ? kOCIOPluginDescriptionAlphaKept : "") + "\n\n" + supportedFormats());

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
OCIOFileTransformPluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
                                                                ContextEnum context)
{
    gHostIsNatron = (getImageEffectHostDescription()->isNatron);
    OCIOPluginBase::describeInContextClips(desc, context, /*maskMix=*/true);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");

    {
        StringParamDescriptor* param = desc.defineStringParam(kParamFile);
        param->setLabel(kParamFileLabel);
        param->setHint(string(kParamFileHint) + "\n\n" + supportedFormats());
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(true);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamReload);
        param->setLabel(kParamReloadLabel);
        param->setHint(kParamReloadHint);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamVersion);
        param->setDisplayRange(1, 100);
        param->setIsSecretAndDisabled(true); // always secret
        param->setDefault(1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamCCCID);
        param->setLabel(kParamCCCIDLabel);
        param->setHint(kParamCCCIDHint);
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
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamInterpolation);
        param->setLabel(kParamInterpolationLabel);
        param->setHint(kParamInterpolationHint);
        param->appendOption(kParamInterpolationOptionNearest);
        param->appendOption(kParamInterpolationOptionLinear);
        param->appendOption(kParamInterpolationOptionTetrahedral);
        param->appendOption(kParamInterpolationOptionBest);
        param->setDefault(1);
        if (page) {
            page->addChild(*param);
        }
    }
    if (majorVersion >= kPluginVersionMajorWorkingSpace) {
        // (no default: a new instance gets the role scene_linear, and the param is always saved, #720)
        GenericOCIO::describeInContextWorkingSpace(desc, context, page, kOCIOParamWorkingSpaceLabel, kOCIOParamWorkingSpaceHint);
    }

    // (the Invert param with the Reference rule only: the released versions have none)
    const PremultRuleEnum premultRule = ofxsPremultRuleFromMajor(majorVersion, kPluginVersionMajorReferencePremult);
    OCIOPluginBase::describeInContextParams(desc, page, /*maskMix=*/true, /*enableGPU=*/true,
                                            /*premultInvert=*/premultRule == PremultRuleEnum::ePremultRuleReference, premultRule);
} // OCIOFileTransformPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
template <unsigned int majorVersion>
ImageEffect*
OCIOFileTransformPluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                             ContextEnum /*context*/)
{
    return new OCIOFileTransformPlugin(handle, ofxsMaskClampFromMajor(this->getMajorVersion(), kPluginVersionMajorMaskClamp),
                                       ocioAlphaFromMajor(this->getMajorVersion(), kPluginVersionMajorAlphaKept),
                                       ofxsPremultRuleFromMajor(this->getMajorVersion(), kPluginVersionMajorReferencePremult));
}

static OCIOFileTransformPluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static OCIOFileTransformPluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
