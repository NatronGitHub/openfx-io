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
 * OCIOColorSpace plugin.
 * Convert from one colorspace to another.
 */

#ifdef OFX_IO_USING_OCIO

// #include <iostream>
#include <memory>
#ifdef DEBUG
#endif

#include "GenericOCIO.h"

#include "IOUtility.h"
#include "OCIOPluginBase.h"
#include "ofxsMaskMix.h"
#include "ofxsMacros.h"
#include "ofxsThreadSuite.h"

using namespace OFX;
using namespace OFX::IO;
namespace OCIO = OCIO_NAMESPACE;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "OCIOColorSpaceOFX"
#define kPluginGrouping "Color/OCIO"
#define kPluginDescription "ColorSpace transformation using OpenColorIO configuration file."
#define kPluginIdentifier "fr.inria.openfx.OCIOColorSpace"
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
// Version 2 clamps the weight of the mask to [0, 1] (MaskClampEnum::eMaskClampWeight), leaves alpha as it is
// (OCIOAlphaEnum::eAlphaKept) and (un)premultiplies by the Reference rule (PremultRuleEnum::ePremultRuleReference);
// version 1 (obsolete, kept so that old projects render as before) does none of these.
#define kPluginVersionMinorV1 4 // the minor version of version 1
#define kPluginVersionMajorMaskClamp 2 // the first major version that clamps the weight of the mask (ofxsMaskClampFromMajor)
static_assert(kPluginVersionMajorMaskClamp <= kPluginVersionMajor, "the first major version that clamps the mask weight must exist");
#define kPluginVersionMajorAlphaKept 2 // the first major version that leaves alpha as it is (ocioAlphaFromMajor)
static_assert(kPluginVersionMajorAlphaKept <= kPluginVersionMajor, "the first major version that keeps alpha must exist");
#define kPluginVersionMajorReferencePremult 2 // the first major version with the Reference (un)premult rule (ofxsPremultRuleFromMajor)
static_assert(kPluginVersionMajorReferencePremult <= kPluginVersionMajor, "the first major version with the Reference (un)premult rule must exist");
#define kPluginVersionMajorSceneLinear 2 // the first major version whose colorspaces default to scene_linear (ocioNewColorspaceFromMajor)
static_assert(kPluginVersionMajorSceneLinear <= kPluginVersionMajor, "the first major version that defaults to scene_linear must exist");

// the entries of the colorspace menus (of the GenericOCIO and of its descriptors): with the named transforms (since
// version 1.4, #354), which the processor, a ColorSpaceTransform, applies
constexpr OCIOColorspaceMenu kColorspaceMenu = OCIOColorspaceMenu::withNamedTransforms;

#define kSupportsMultiResolution 1
#define kSupportsRenderScale 1
#define kRenderThreadSafety eRenderFullySafe

class OCIOColorSpacePlugin
    : public OCIOPluginBase {
public:
    OCIOColorSpacePlugin(OfxImageEffectHandle handle, MaskClampEnum maskClamp, OCIOAlphaEnum alpha, PremultRuleEnum premultRule, OCIONewColorspace newColorspace);

    virtual ~OCIOColorSpacePlugin();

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

    // the processor of _ocio, or NULL if it is the identity (GenericOCIO::isIdentity())
    virtual OCIO::ConstProcessorRcPtr getProcessor(OfxTime time) OVERRIDE FINAL;

    std::unique_ptr<GenericOCIO> _ocio;
};

OCIOColorSpacePlugin::OCIOColorSpacePlugin(OfxImageEffectHandle handle,
                                           MaskClampEnum maskClamp,
                                           OCIOAlphaEnum alpha,
                                           PremultRuleEnum premultRule,
                                           OCIONewColorspace newColorspace)
    : OCIOPluginBase(handle, /*maskMix=*/true, maskClamp, alpha, premultRule)
    , _ocio() // (set in the constructor body, #549)
{
    // assigned only once constructed: its constructor sets the colorspace menus, and a host may send instanceChanged
    // for them during kOfxActionCreateInstance (#549), which changedParam() ignores while _ocio is NULL
    _ocio.reset(new GenericOCIO(this, kColorspaceMenu, newColorspace));
}

OCIOColorSpacePlugin::~OCIOColorSpacePlugin()
{
}

OCIO::ConstProcessorRcPtr
OCIOColorSpacePlugin::getProcessor(OfxTime time)
{
    if (_ocio->isIdentity(time)) {
        return OCIO::ConstProcessorRcPtr();
    }
    // (an OCIO exception, e.g. from a config replaced since isIdentity(), fails the render with its message)
    OCIO::ConstProcessorRcPtr proc = processorOrFail([&] { return _ocio->getOrCreateProcessor(time); });
    if (!proc) {
        persistentErrorAndThrow(*this, "Cannot create OCIO processor");
    }

    return proc;
}

bool
OCIOColorSpacePlugin::isIdentity(const IsIdentityArguments& args,
                                 Clip*& identityClip,
                                 double& /*identityTime*/
                                 ,
                                 int& /*view*/, std::string& /*plane*/)
{
    if (_ocio->isIdentity(args.time)) {
        identityClip = srcClip();

        return true;
    }

    return isMaskMixIdentity(args, identityClip);
}

void
OCIOColorSpacePlugin::changedOCIOParam(const InstanceChangedArgs& args,
                                       const string& paramName,
                                       ChangedParamMessages& /*messages*/)
{
    if (paramName == kOCIOParamSwapColorspaces) {
        _ocio->swapColorspaces(args.time);
        return;
    }

    return _ocio->changedParam(args, paramName);
}

mDeclarePluginFactoryVersioned(OCIOColorSpacePluginFactory, { ofxsThreadSuiteCheck(); }, {});

/** @brief The basic describe function, passed a plugin descriptor */
template <unsigned int majorVersion>
void
OCIOColorSpacePluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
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
OCIOColorSpacePluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
                                                             ContextEnum context)
{
    OCIOPluginBase::describeInContextClips(desc, context, /*maskMix=*/true);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");
    // insert OCIO parameters
    // (no default: the colorspaces of a new instance, ocioNewColorspaceFromMajor(), are always saved, #720)
    const OCIONewColorspace newColorspace = ocioNewColorspaceFromMajor(majorVersion, kPluginVersionMajorSceneLinear);
    GenericOCIO::describeInContextInput(desc, context, page, newColorspace, kOCIOParamInputSpaceLabel, kColorspaceMenu);
    GenericOCIO::describeInContextOutput(desc, context, page, newColorspace, kOCIOParamOutputSpaceLabel, kColorspaceMenu);
    GenericOCIO::describeInContextInverseAndSwap(desc, context, page);
    GenericOCIO::describeInContextContext(desc, context, page);
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kOCIOHelpButton);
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
} // OCIOColorSpacePluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
template <unsigned int majorVersion>
ImageEffect*
OCIOColorSpacePluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                          ContextEnum /*context*/)
{
    return new OCIOColorSpacePlugin(handle, ofxsMaskClampFromMajor(this->getMajorVersion(), kPluginVersionMajorMaskClamp),
                                    ocioAlphaFromMajor(this->getMajorVersion(), kPluginVersionMajorAlphaKept),
                                    ofxsPremultRuleFromMajor(this->getMajorVersion(), kPluginVersionMajorReferencePremult),
                                    ocioNewColorspaceFromMajor(this->getMajorVersion(), kPluginVersionMajorSceneLinear));
}

static OCIOColorSpacePluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static OCIOColorSpacePluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
