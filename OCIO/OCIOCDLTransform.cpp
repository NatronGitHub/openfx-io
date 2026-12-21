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
 * OCIOCDLTransform plugin.
 * Apply an ASC CDL grade.
 */

#ifdef OFX_IO_USING_OCIO

#include <array>
#include <cerrno>
#include <cstdio> // fopen...
#ifdef _WIN32
#include <fcntl.h> // _O_*
#include <io.h> // _wopen
#include <sys/stat.h> // _S_*
#endif
#include <locale>
#include <memory> // std::unique_ptr
#include <optional>
#include <sstream> // std::ostringstream
#include <stdexcept> // std::runtime_error
#include <string>
#include <system_error> // std::error_code
#include <tuple> // std::tie

#include "IOUtility.h"
#include "ofxsFileOpen.h"
#include "ofxNatron.h"
#include "ofxsMacros.h"
#include "ofxsThreadSuite.h"

#include "GenericOCIO.h"
#include "OCIOPluginBase.h"
#include "ofxsMaskMix.h"
#include "OCIOProcessorCache.h"

namespace OCIO = OCIO_NAMESPACE;

using namespace OFX;
using namespace OFX::IO;

using std::string;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "OCIOCDLTransformOFX"
#define kPluginGrouping "Color/OCIO"
#define kPluginDescription                                                                                               \
    "Use OpenColorIO to apply an ASC Color Decision List (CDL) grade.\n"                                                 \
    "The formula applied to each of the R, G and B channels is:\nout = (in * slope + offset)^power.\n"                   \
    "The saturation is then applied to the R, G and B channels using the standard rec709 saturation coefficients:\n"     \
    "luma = 0.2126 * inR + 0.7152 * inG + 0.0722 * inB\n"                                                                \
    "outR = luma + sat * (inR - luma)\n"                                                                                 \
    "outG = luma + sat * (inG - luma)\n"                                                                                 \
    "outB = luma + sat * (inB - luma).\n"                                                                                \
    "How negative values are handled depends on the version of the OCIO config (the OCIO environment variable): with a " \
    "version 1 config, they are clamped to 0 before the power, unless the three powers are 1; with a version 2 config, " \
    "they are not clamped.\n\n"                                                                                          \
    "The grade can be loaded from an ASC .ccc (Color Correction Collection), .cc (Color Correction) or .cdl (Color " \
    "Decision List) file."
// (version 2)
#define kPluginDescriptionWorkingSpace "\n\nThe Working Space param applies the grade in another colorspace."
#define kPluginDescriptionLinks                                                                                                \
    "\n\nSee the CDLTransform of OpenColorIO (https://opencolorio.readthedocs.io/en/latest/api/transforms.html#cdltransform) " \
    "and the ASC CDL (https://en.wikipedia.org/wiki/ASC_CDL)."
//, and saved to a .cc file."

#define kPluginIdentifier "fr.inria.openfx.OCIOCDLTransform"
#define kPluginVersionMajor 2 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 0 // Increment this when you have fixed a bug or made it faster.
// Version 2 clamps the weight of the mask to [0, 1] (MaskClampEnum::eMaskClampWeight), leaves alpha as it is
// (OCIOAlphaEnum::eAlphaKept) and (un)premultiplies by the Reference rule (PremultRuleEnum::ePremultRuleReference);
// version 1 (obsolete, kept so that old projects render as before) does none of these.
#define kPluginVersionMinorV1 3 // the minor version of version 1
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

#define kParamSlope "slope"
#define kParamSlopeLabel "Slope"
#define kParamSlopeHint "ASC CDL slope"
#define kParamSlopeMin 0.
#define kParamSlopeMax 4.

#define kParamOffset "offset"
#define kParamOffsetLabel "Offset"
#define kParamOffsetHint "ASC CDL offset"
#define kParamOffsetMin -0.2
#define kParamOffsetMax 0.2

#define kParamPower "power"
#define kParamPowerLabel "Power"
#define kParamPowerHint "ASC CDL power"
#define kParamPowerMin 0.
#define kParamPowerMax 4.

#define kParamSaturation "saturation"
#define kParamSaturationLabel "Saturation"
#define kParamSaturationHint "ASC CDL saturation"
#define kParamSaturationMin 0.
#define kParamSaturationMax 4.

#define kParamDirection "direction"
#define kParamDirectionLabel "Direction"
#define kParamDirectionHint "Transform direction."
#define kParamDirectionOptionForward "Forward", "", "forward"
#define kParamDirectionOptionInverse "Inverse", "", "inverse"

#define kParamReadFromFile "readFromFile"
#define kParamReadFromFileLabel "Read from file"
#define kParamReadFromFileHint \
    "Load color correction information from the .cdl, .cc or .ccc file."

#define kParamFile "file"
#define kParamFileLabel "File"
#define kParamFileHint                                                   \
    "Specify the src ASC CDL file, on disk, to use for this transform. " \
    "This can be a .cdl, .cc or .ccc file. In a file with several color corrections, CCC Id selects one (the first " \
    "one if CCC Id is empty)."

// Reload button, and hidden "version" knob to invalidate cache on reload
#define kParamReload "reload"
#define kParamReloadLabel "Reload"
#define kParamReloadHint "Reloads specified files"
#define kParamVersion "version"

#define kParamCCCID "cccId"
#define kParamCCCIDLabel "CCC Id"
#define kParamCCCIDHint "If the source file has several color corrections (an ASC CDL .ccc, color correction " \
                        "collection, or a .cdl), this selects one: its id (case-sensitive), or its index as a " \
                        "number, from 0. Empty: the first one."
#define kParamCCCIDChoice "cccIdIndex"

#define kParamExport "export"
#define kParamExportLabel "Export"
#define kParamExportHint "Enter the name of a new file to export this grade as a ColorCorrection XML file (.cc), which can be loaded with the OCIOFileTransform, or using a FileTransform in an OCIO config. The file must not already exist."

static bool gHostIsNatron = false; // TODO: generate a CCCId choice param kParamCCCIDChoice from available IDs

// An ASC CDL grade, in OCIO's order: the slope, offset and power of red, green and blue (SOP), then the saturation
struct CDLGrade {
    std::array<double, 9> sop { { 1., 1., 1., 0., 0., 0., 1., 1., 1. } };
    double saturation = 1.;

    bool operator==(const CDLGrade& other) const { return (sop == other.sop) && (saturation == other.saturation); }
    bool operator!=(const CDLGrade& other) const { return !(*this == other); }
};

// A grade, or (if grade is empty) the reason why it can't be read
struct CDLGradeResult {
    std::optional<CDLGrade> grade;
    string error;
};

// closes a std::FILE (RAII, R.1: https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rr-raii)
struct FileCloser {
    void operator()(std::FILE* f) const noexcept { std::fclose(f); }
};

// Read the grade of a .cc file, or of the id or 0-based index cccid (empty: the first) in a .ccc or .cdl file. It
// makes no OFX call, so it may be called from any action, render included, and it is thread-safe (OCIO's file cache
// has its own lock).
CDLGradeResult
readCDLFile(const string& file,
            const string& cccid)
{
    CDLGradeResult result;
    // OCIO also caches the files that it can't read, until OCIO::ClearAllCaches() (Reload): check first that the file
    // can be opened, so that a file that is missing for a while is read when it appears
    {
        const std::unique_ptr<std::FILE, FileCloser> f(OFX::fopen_utf8(file.c_str(), "rb"));
        if (!f) {
            const std::error_code error(errno, std::generic_category());
            result.error = string("Cannot open the CDL file \"") + file + "\": " + error.message();

            return result;
        }
    }
    try {
        AutoSetAndRestoreThreadLocale locale;
        // OCIO caches the file (OCIO::ClearAllCaches() clears its cache)
        const OCIO::ConstCDLTransformRcPtr transform = OCIO::CDLTransform::CreateFromFile(file.c_str(), cccid.c_str());
        CDLGrade grade;
        transform->getSOP(grade.sop.data());
        grade.saturation = transform->getSat();
        result.grade = grade;
    } catch (const std::exception& e) { // OCIO::Exception is a std::runtime_error
        result.error = string("Cannot read the CDL file: ") + e.what(); // OCIO names the file
    }

    return result;
}

// The OCIO transform of grade, forward if direction is 0, else inverse
OCIO::CDLTransformRcPtr
createCDLTransform(const CDLGrade& grade,
                   int direction)
{
    OCIO::CDLTransformRcPtr cc = OCIO::CDLTransform::Create();
    cc->setSOP(grade.sop.data());
    cc->setSat(grade.saturation); // a double in OCIO 2 (an exported file has 0.7, not 0.699999988079071)
    cc->setDirection((direction == 0) ? OCIO::TRANSFORM_DIR_FORWARD : OCIO::TRANSFORM_DIR_INVERSE);

    return cc;
}

class OCIOCDLTransformPlugin
    : public OCIOPluginBase {
public:
    OCIOCDLTransformPlugin(OfxImageEffectHandle handle, MaskClampEnum maskClamp, OCIOAlphaEnum alpha, PremultRuleEnum premultRule);

    virtual ~OCIOCDLTransformPlugin();

    /* override is identity */
    virtual bool isIdentity(const IsIdentityArguments& args, Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE FINAL;

    // (OCIOPluginBase::changedParam())
    virtual void changedOCIOParam(const InstanceChangedArgs& args, const string& paramName, ChangedParamMessages& messages) OVERRIDE FINAL;
    // (#549: changedParam() ignores the changes while _ocio is NULL)
    virtual bool instanceIsReady() const OVERRIDE FINAL { return (bool)_ocio; }
    // the host purges its caches: the LUT files of the working space are read again (GenericOCIO::purgeCaches())
    virtual void purgeCaches() OVERRIDE FINAL { _ocio->purgeCaches(); }
    void exportCDL(double time, const string& exportName);

    // The error of the CDL file, which a param change must not clear (#755): ChangedParamMessages sets it at the end
    // of changedParam(). Main thread.
    virtual PersistentMessage configMessage() const OVERRIDE FINAL;


    // override the rod call
    // virtual bool getRegionOfDefinition(const RegionOfDefinitionArguments &args, OfxRectD &rod) OVERRIDE FINAL;

    // override the roi call
    // virtual void getRegionsOfInterest(const RegionsOfInterestArguments &args, RegionOfInterestSetter &rois) OVERRIDE FINAL;

private:
    // The processor of the grade at time. On error, sets a persistent message and throws kOfxStatFailed.
    // Render-safe (no paramSetValue).
    virtual OCIO::ConstProcessorRcPtr getProcessor(OfxTime time) OVERRIDE FINAL;

    // The processor of grade in direction directioni, in the working space at time, from _procCache. Throws an
    // OCIO::Exception on error.
    OCIO::ConstProcessorRcPtr processorForGrade(const CDLGrade& grade, int directioni, double time);

    // Enable the grade params, unless they are read from the file. Sets no param value.
    void refreshKnobEnabledState(bool readFromFile);

    // The grade params at time. Render-safe.
    CDLGrade getParamsGradeAtTime(double time) const;

    // The grade of the CDL file at time, through _cdlFileCache. Render-safe (it never sets a param).
    CDLGradeResult getFileGradeAtTime(double time);

    // The grade that is applied at time: the CDL file's if "Read from file" is on, else the params'. Render-safe.
    CDLGradeResult getGradeAtTime(double time);

    // Set the grade params to grade (paramSetValue): only from changedParam(), see the constructor.
    void setGradeParams(const CDLGrade& grade);

    // Load the grade of the CDL file into the grade params (paramSetValue): only from changedParam(), see the
    // constructor. On error, leaves the params unchanged: changedParam()'s ChangedParamMessages reports the error
    // (configMessage()).
    void loadCDLFileIntoParams(double time);

private:
    // Thread safety: render() and isIdentity() may run concurrently in several threads (eRenderFullySafe), and
    // concurrently with the main-thread actions (constructor, changedParam()).
    // - The clip and param pointers are set by the constructor and never changed: they may be read without a lock.
    // - _cdlFileMutex guards _cdlFileCache and _cdlFileError.
    // - _procCache has its own mutex (see OCIOProcessorCache).
    // The two mutexes are never held at the same time.

    // do not need to delete these, the ImageEffect is managing them for us
    RGBParam* _slope;
    RGBParam* _offset;
    RGBParam* _power;
    DoubleParam* _saturation;
    ChoiceParam* _direction;
    BooleanParam* _readFromFile;
    StringParam* _file;
    IntParam* _version;
    StringParam* _cccid;
    StringParam* _export;
    // the Working Space param (version 2, GenericOCIO::describeInContextWorkingSpace(); none in version 1), and the
    // current config, in which it is (always set, once constructed)
    std::unique_ptr<GenericOCIO> _ocio;

    // The last CDL file that getFileGradeAtTime() read successfully, and its grade. Failures are not cached: a file
    // that is missing for a while (e.g. at the start of a NatronRenderer batch, which has no Reload button) is read
    // again by the next render. version is the hidden "version" param, which Reload increments, so that the file is
    // read again.
    struct CDLFileKey {
        string file;
        string cccid;
        int version = 0;

        auto tie() const { return std::tie(file, cccid, version); }
        friend bool operator==(const CDLFileKey& a, const CDLFileKey& b) { return a.tie() == b.tie(); }
    };
    struct CDLFileCache {
        CDLFileKey key;
        CDLGrade grade;
    };
    // The last failure of getFileGradeAtTime() (#755): the params that it read with, the file's stamp at that time (it
    // exists, its size and its times, from stat()), and its error; reset by the next read that succeeds.
    // configMessage() gives this error while "Read from file" is on and the params and the stamp are unchanged,
    // without reading the file again: once the file is created or changed, the error goes, so that the host renders
    // again (Nuke doesn't render while a persistent error is set) and the render reads it.
    struct CDLFileError {
        CDLFileKey key;
        FileStamp stamp;
        string error;
    };
    mutable GenericOCIO::Mutex _cdlFileMutex; // (mutable: configMessage() is const)
    std::optional<CDLFileCache> _cdlFileCache; // guarded by _cdlFileMutex
    std::optional<CDLFileError> _cdlFileError; // guarded by _cdlFileMutex

    // everything that the processor depends on
    struct ProcKey {
        OCIOConfigContextKey configContext; // the current config of _ocio, its current context
        CDLGrade grade;
        int direction = -1;
        string workingSpace;

        auto tie() const { return std::tie(configContext, grade, direction, workingSpace); }
        friend bool operator==(const ProcKey& a, const ProcKey& b) { return a.tie() == b.tie(); }
    };
    OCIOProcessorCache<ProcKey> _procCache;
};

OCIOCDLTransformPlugin::OCIOCDLTransformPlugin(OfxImageEffectHandle handle,
                                               MaskClampEnum maskClamp,
                                               OCIOAlphaEnum alpha,
                                               PremultRuleEnum premultRule)
    : OCIOPluginBase(handle, /*maskMix=*/true, maskClamp, alpha, premultRule)
    , _slope(NULL)
    , _offset(NULL)
    , _power(NULL)
    , _saturation(NULL)
    , _direction(NULL)
    , _readFromFile(NULL)
    , _file(NULL)
    , _version(NULL)
    , _cccid(NULL)
    , _export(NULL)
    , _ocio()
{
    _slope = fetchRGBParam(kParamSlope);
    _offset = fetchRGBParam(kParamOffset);
    _power = fetchRGBParam(kParamPower);
    _saturation = fetchDoubleParam(kParamSaturation);
    _direction = fetchChoiceParam(kParamDirection);
    _readFromFile = fetchBooleanParam(kParamReadFromFile);
    _file = fetchStringParam(kParamFile);
    _version = fetchIntParam(kParamVersion);
    _cccid = fetchStringParam(kParamCCCID);
    _export = fetchStringParam(kParamExport);
    assert(_slope && _offset && _power && _saturation && _direction && _readFromFile && _file && _version && _cccid && _export);

    // Only the enabled state of the grade params is set here: the constructor neither reads the CDL file nor sets a
    // grade param (only GenericOCIO's Working Space, below).
    // - It must never fail because of the file: on kOfxStatFailed from kOfxActionCreateInstance, "the host should
    //   destroy the instanace handle and not attempt to proceed further" (ofxCore.h), so Natron would drop the node
    //   when it loads a project whose CDL file is missing.
    // - The spec allows setting params here (ofxParameter.rst, "Setting Parameters": "You can only set parameters in
    //   the following actions [...] kOfxActionCreateInstance, [...] kOfxActionInstanceChanged", and GenericOCIO's
    //   constructor relies on it), although ofxParam.h says "paramSetValue should only be called from within a
    //   kOfxActionInstanceChanged or interact action". But a setValue() here makes Natron call changedParam() on an
    //   object that is not fully constructed yet, and it marks a project that is only being loaded as modified.
    // So render() reads the file itself, and changedParam() loads it into the params. By design, opening the UI
    // doesn't load the file into the params either: Reload does.
    refreshKnobEnabledState(_readFromFile->getValue());
    // (version 2: GenericOCIO's constructor gives an empty Working Space the role scene_linear, a new instance, as the
    // colorspaces of the other OCIO plug-ins, #720.) Assigned only once constructed: a host may send instanceChanged for
    // that change during kOfxActionCreateInstance (#549), which changedParam() ignores while _ocio is NULL.
    _ocio.reset(new GenericOCIO(this, OCIOColorspaceMenu::colorspaces, OCIONewColorspace { OCIO::ROLE_SCENE_LINEAR }));
}

OCIOCDLTransformPlugin::~OCIOCDLTransformPlugin()
{
}

CDLGrade
OCIOCDLTransformPlugin::getParamsGradeAtTime(double time) const
{
    CDLGrade grade;
    _slope->getValueAtTime(time, grade.sop[0], grade.sop[1], grade.sop[2]);
    _offset->getValueAtTime(time, grade.sop[3], grade.sop[4], grade.sop[5]);
    _power->getValueAtTime(time, grade.sop[6], grade.sop[7], grade.sop[8]);
    _saturation->getValueAtTime(time, grade.saturation);

    return grade;
}

CDLGradeResult
OCIOCDLTransformPlugin::getFileGradeAtTime(double time)
{
    CDLFileKey key;
    _file->getValueAtTime(time, key.file);
    _cccid->getValueAtTime(time, key.cccid);
    key.version = _version->getValueAtTime(time);

    CDLGradeResult result;
    bool errorGone = false;
    {
        // The lock is deliberately held while OCIO reads the file (CP.43:
        // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rconc-time): the render threads that need the
        // same file wait for one read instead of all reading it, and OCIO never calls back into the plug-in.
        GenericOCIO::AutoMutex guard(_cdlFileMutex);
        if (_cdlFileCache && (_cdlFileCache->key == key)) {
            result.grade = _cdlFileCache->grade;

            return result;
        }
        // (the stamp before the read: a file that changes during the read then drops the error)
        const FileStamp stamp = fileStamp(key.file);
        result = readCDLFile(key.file, key.cccid);
        if (result.grade) {
            _cdlFileCache = CDLFileCache { key, *result.grade };
            errorGone = _cdlFileError.has_value();
            _cdlFileError.reset();
        } else {
            _cdlFileError = CDLFileError { key, stamp, result.error };
        }
    }
    if (errorGone) {
        // the error that a failed read reported (persistent: Natron keeps it over the image that this read renders).
        // (This clears any persistent message of the instance; another one, e.g. of another frame, is set again by
        // the render that finds it.)
        clearPersistentMessage();
    }

    return result;
}

OCIOPluginBase::PersistentMessage
OCIOCDLTransformPlugin::configMessage() const
{
    if (!_readFromFile->getValue()) {
        return PersistentMessage();
    }
    // (the params at the current time, where the failure was at the time of its read: with an animated File or CCC
    // Id, the error may be kept or dropped for another frame, which its next render reports)
    CDLFileKey key;
    _file->getValue(key.file);
    _cccid->getValue(key.cccid);
    key.version = _version->getValue();
    const FileStamp stamp = fileStamp(key.file);
    // (this may wait for a render thread's read of the file, as loadCDLFileIntoParams() does)
    GenericOCIO::AutoMutex guard(_cdlFileMutex);
    if (_cdlFileError && (_cdlFileError->key == key) && (_cdlFileError->stamp == stamp)) {
        return { Message::eMessageError, _cdlFileError->error };
    }

    return PersistentMessage();
}

CDLGradeResult
OCIOCDLTransformPlugin::getGradeAtTime(double time)
{
    bool readFromFile;
    _readFromFile->getValueAtTime(time, readFromFile);
    if (readFromFile) {
        return getFileGradeAtTime(time);
    }
    CDLGradeResult result;
    result.grade = getParamsGradeAtTime(time);

    return result;
}

OCIO::ConstProcessorRcPtr
OCIOCDLTransformPlugin::getProcessor(OfxTime time)
{
    const CDLGradeResult result = getGradeAtTime(time);
    if (!result.grade) {
        persistentErrorAndThrow(*this, result.error);
    }
    // (the render fails on a Choice value out of range, rather than apply another option)
    const int directioni = _direction->getValueAtTime(time);
    checkChoiceValue(*this, *_direction, directioni);

    return processorOrFail([&] { return processorForGrade(*result.grade, directioni, time); });
} // OCIOCDLTransformPlugin::getProcessor

OCIO::ConstProcessorRcPtr
OCIOCDLTransformPlugin::processorForGrade(const CDLGrade& grade,
                                          int directioni,
                                          double time)
{
    AutoSetAndRestoreThreadLocale locale;
    const OCIOWorkingSpace ws = ocioWorkingSpaceAtTime(*_ocio, time);
    const ProcKey key { OCIOConfigContextKey(ws.config), grade, directioni, ws.name };

    return _procCache.get(key, [&] {
        return ws.config->getProcessor(ocioInWorkingSpace(ws.config, ws.name, createCDLTransform(grade, directioni)));
    });
}

bool
OCIOCDLTransformPlugin::isIdentity(const IsIdentityArguments& args,
                                   Clip*& identityClip,
                                   double& /*identityTime*/
                                   ,
                                   int& /*view*/, std::string& /*plane*/)
{
    const double time = args.time;
    // if the CDL file can't be read, the grade is not an identity: render() reports the error
    const CDLGradeResult result = getGradeAtTime(time);
    if (result.grade) {
        const int directioni = _direction->getValueAtTime(time);
        try {
            // (the processor is cached: render() then uses the same one)
            if (processorForGrade(*result.grade, directioni, time)->isNoOp()) {
                identityClip = srcClip();

                return true;
            }
        } catch (const std::exception& e) {
            persistentErrorAndThrow(*this, e.what());
        }
    }

    return isMaskMixIdentity(args, identityClip);
} // OCIOCDLTransformPlugin::isIdentity

void
OCIOCDLTransformPlugin::refreshKnobEnabledState(bool readFromFile)
{
    if (readFromFile) {
        _slope->setEnabled(false);
        _offset->setEnabled(false);
        _power->setEnabled(false);
        _saturation->setEnabled(false);

        // We leave these active to allow knob re-use with the import/export buttons
        // m_fileKnob->enable();
        // m_cccidKnob->enable();
    } else {
        _slope->setEnabled(true);
        _offset->setEnabled(true);
        _power->setEnabled(true);
        _saturation->setEnabled(true);

        // We leave these active to allow knob re-use with the import/export buttons
        // m_fileKnob->disable();
        // m_cccidKnob->disable();
    }
}

void
OCIOCDLTransformPlugin::loadCDLFileIntoParams(double time)
{
    const CDLGradeResult result = getFileGradeAtTime(time);
    if (result.grade) {
        setGradeParams(*result.grade);
    }
}

void
OCIOCDLTransformPlugin::setGradeParams(const CDLGrade& grade)
{
    const std::array<double, 9>& sop = grade.sop;
    _slope->deleteAllKeys();
    _slope->setValue(sop[0], sop[1], sop[2]);
    _offset->deleteAllKeys();
    _offset->setValue(sop[3], sop[4], sop[5]);
    _power->deleteAllKeys();
    _power->setValue(sop[6], sop[7], sop[8]);
    _saturation->deleteAllKeys();
    _saturation->setValue(grade.saturation);
}

// open a new file (UTF-8 path) for writing; fail with errno == EEXIST if it already exists
static std::FILE*
createNewFile(const string& path)
{
#ifdef _WIN32
    // not fopen's "x" mode: it's C11, which msvcrt.dll (MinGW64 builds) doesn't support, only the UCRT
    const int fd = ::_wopen(OFX::utf8_to_utf16(path).c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_TRUNC | _O_TEXT, _S_IREAD | _S_IWRITE);
    if (fd < 0) {
        return NULL;
    }
    std::FILE* file = ::_wfdopen(fd, L"w");
    if (!file) {
        ::_close(fd);
    }

    return file;
#else
    // "x": C11 exclusive create (glibc, macOS)
    return OFX::fopen_utf8(path.c_str(), "wx");
#endif
}

// write the grade at time to a new ColorCorrection XML file (.cc), or report why it can't be written
void
OCIOCDLTransformPlugin::exportCDL(double time,
                                  const string& exportName)
{
    if (exportName.empty()) {
        sendMessage(Message::eMessageError, "", "Export file name is empty, please enter a valid non-existing file name.");

        return;
    }
    if (_direction->getValueAtTime(time) != 0) {
        // the .cc format has no direction: the file would apply the forward grade
        sendMessage(Message::eMessageError, "", "The ColorCorrection (.cc) format cannot express an inverse grade: set Direction to Forward to export this grade.");

        return;
    }
    // the grade that is applied (the CDL file's if "Read from file" is on)
    const CDLGradeResult result = getGradeAtTime(time);
    if (!result.grade) {
        sendMessage(Message::eMessageError, "", string("Cannot export the grade: ") + result.error);

        return;
    }

    string xml; // the grade, as a ColorCorrection XML file
    try {
        AutoSetAndRestoreThreadLocale locale;
        const OCIOWorkingSpace ws = ocioWorkingSpaceAtTime(*_ocio, time);
        const OCIO::ConstConfigRcPtr& config = ws.config;
        if (!ocioWorkingSpaceIsSceneLinear(config, ws.name)) {
            // the .cc format has no colorspace: the file would apply the grade in scene_linear
            sendMessage(Message::eMessageError, "", "The ColorCorrection (.cc) format cannot express a working space: set Working Space to scene_linear to export this grade.");

            return;
        }
        const OCIO::CDLTransformRcPtr cc = createCDLTransform(*result.grade, 0); // forward
        // the same ColorCorrection XML (.cc) as OCIO 1's CDLTransform::getXML()
        OCIO::GroupTransformRcPtr g = OCIO::GroupTransform::Create();
        g->appendTransform(cc);
        std::ostringstream os;
        os.imbue(std::locale::classic());
        g->write(config, "ColorCorrection", os);
        xml = os.str();
    } catch (const std::exception& e) {
        sendMessage(Message::eMessageError, "", string("Cannot export the grade: ") + e.what());

        return;
    }
    // create a new file, never overwrite an existing one (atomically, even if it can't be read)
    std::FILE* file = createNewFile(exportName);
    if (!file) {
        if (errno == EEXIST) {
            sendMessage(Message::eMessageError, "", string("File ") + exportName + " already exists, please select another filename");
        } else {
            sendMessage(Message::eMessageError, "", string("File ") + exportName + " cannot be written");
        }

        return;
    }
#ifndef _WIN32
    removeWritePermissionOfAllFromNewFile(fileno(file)); // (#458; a new file, created by createNewFile())
#endif
    const bool written = std::fputs(xml.c_str(), file) >= 0;
    if ((std::fclose(file) != 0) || !written) {
        sendMessage(Message::eMessageError, "", string("Error while writing file ") + exportName);
    }
} // OCIOCDLTransformPlugin::exportCDL

void
OCIOCDLTransformPlugin::changedOCIOParam(const InstanceChangedArgs& args,
                                         const string& paramName,
                                         ChangedParamMessages& messages)
{
    if ((paramName == kParamReadFromFile) || (paramName == kParamFile) || (paramName == kParamCCCID) || (paramName == kParamReload)) {
        if (paramName == kParamReload) {
            // OCIO's file caches, and a copy of the config, whose processor cache is empty: the LUT files of the
            // working space are read again too
            _ocio->purgeCaches();
            // invalidate the node cache and _cdlFileCache (before loading the file: the version change clears the
            // persistent message)
            _version->setValue(_version->getValue() + 1);
        }
        bool readFromFile;
        _readFromFile->getValueAtTime(args.time, readFromFile);
        refreshKnobEnabledState(readFromFile);
        // kOfxActionInstanceChanged is where the file is loaded into the params (paramSetValue)
        if (readFromFile) {
            loadCDLFileIntoParams(args.time);
            // (a user edit that fails to load the file shows the error in a dialog if the host has no persistent
            // message, e.g. an OFX 1.4 host without OfxMessageSuiteV2)
            messages.sendIfNotPersistent(args.reason == eChangeUserEdit);
        } else if (paramName == kParamReadFromFile) {
            // "Read from file" was turned off: keep the grade that was applied, the file's, rather than jump to the
            // params, which may be stale (they are only loaded from the file by changedParam()). An unreadable file
            // leaves them unchanged, without an error: the file is no longer used.
            const CDLGradeResult result = getFileGradeAtTime(args.time);
            if (result.grade) {
                setGradeParams(*result.grade);
            }
        }
    } else if ((paramName == kOCIOParamInputSpace) || (paramName == kOCIOParamInputSpaceChoice)) {
        _ocio->changedParam(args, paramName); // (the working space)
    } else if ((paramName == kParamExport) && (args.reason == eChangeUserEdit)) {
        string exportName;
        _export->getValueAtTime(args.time, exportName);
        // Export is a side effect: errors are reported with sendMessage() (not a persistent message, which would
        // stop rendering), and the param is always reset to its default (empty: exportCDL() refuses to export, see #302)
        exportCDL(args.time, exportName);
        _export->setValue(string());
    }
} // OCIOCDLTransformPlugin::changedOCIOParam

mDeclarePluginFactoryVersioned(OCIOCDLTransformPluginFactory, { ofxsThreadSuiteCheck(); }, {});

/** @brief The basic describe function, passed a plugin descriptor */
template <unsigned int majorVersion>
void
OCIOCDLTransformPluginFactory<majorVersion>::describe(ImageEffectDescriptor& desc)
{
    desc.setIsObsolete(majorVersion < kPluginVersionMajor);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginGrouping(kPluginGrouping);
    desc.setPluginDescription(string(kPluginDescription) + ((majorVersion >= kPluginVersionMajorWorkingSpace) ? kPluginDescriptionWorkingSpace : "")
                              + ((majorVersion >= kPluginVersionMajorAlphaKept) ? kOCIOPluginDescriptionAlphaKept : "") + kPluginDescriptionLinks);

    // add the supported contexts
    desc.addSupportedContext(eContextGeneral);
    desc.addSupportedContext(eContextFilter);
    desc.addSupportedContext(eContextPaint);

    // add supported pixel depths
    desc.addSupportedBitDepth(eBitDepthFloat);

    desc.setSupportsTiles(kOCIOPluginSupportsTiles);
    desc.setSupportsMultiResolution(kSupportsMultiResolution);
    desc.setRenderThreadSafety(kRenderThreadSafety);

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    desc.setSupportsOpenGLRender(true);
#endif
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
template <unsigned int majorVersion>
void
OCIOCDLTransformPluginFactory<majorVersion>::describeInContext(ImageEffectDescriptor& desc,
                                                               ContextEnum context)
{
    gHostIsNatron = (getImageEffectHostDescription()->isNatron);
    OCIOPluginBase::describeInContextClips(desc, context, /*maskMix=*/true);

    // make some pages and to things in
    PageParamDescriptor* page = desc.definePageParam("Controls");

    // ASC CDL grade numbers
    {
        RGBParamDescriptor* param = desc.defineRGBParam(kParamSlope);
        param->setLabel(kParamSlopeLabel);
        param->setHint(kParamSlopeHint);
        param->setRange(kParamSlopeMin, kParamSlopeMin, kParamSlopeMin, kParamSlopeMax, kParamSlopeMax, kParamSlopeMax);
        param->setDisplayRange(kParamSlopeMin, kParamSlopeMin, kParamSlopeMin, kParamSlopeMax, kParamSlopeMax, kParamSlopeMax);
        param->setDefault(1., 1., 1.);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        RGBParamDescriptor* param = desc.defineRGBParam(kParamOffset);
        param->setLabel(kParamOffsetLabel);
        param->setHint(kParamOffsetHint);
        param->setRange(kParamOffsetMin, kParamOffsetMin, kParamOffsetMin, kParamOffsetMax, kParamOffsetMax, kParamOffsetMax);
        param->setDisplayRange(kParamOffsetMin, kParamOffsetMin, kParamOffsetMin, kParamOffsetMax, kParamOffsetMax, kParamOffsetMax);
        param->setDefault(0., 0., 0.);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        RGBParamDescriptor* param = desc.defineRGBParam(kParamPower);
        param->setLabel(kParamPowerLabel);
        param->setHint(kParamPowerHint);
        param->setRange(kParamPowerMin, kParamPowerMin, kParamPowerMin, kParamPowerMax, kParamPowerMax, kParamPowerMax);
        param->setDisplayRange(kParamPowerMin, kParamPowerMin, kParamPowerMin, kParamPowerMax, kParamPowerMax, kParamPowerMax);
        param->setDefault(1., 1., 1.);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamSaturation);
        param->setLabel(kParamSaturationLabel);
        param->setHint(kParamSaturationHint);
        param->setRange(kParamSaturationMin, kParamSaturationMax);
        param->setDisplayRange(kParamSaturationMin, kParamSaturationMax);
        param->setDefault(1.);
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
    if (majorVersion >= kPluginVersionMajorWorkingSpace) {
        // (no default: a new instance gets the role scene_linear, and the param is always saved, #720)
        GenericOCIO::describeInContextWorkingSpace(desc, context, page, kOCIOParamWorkingSpaceLabel, kOCIOParamWorkingSpaceHint);
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamReadFromFile);
        param->setLabel(kParamReadFromFileLabel);
        param->setHint(kParamReadFromFileHint);
        param->setAnimates(false);
        param->setDefault(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamFile);
        param->setLabel(kParamFileLabel);
        param->setHint(kParamFileHint);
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
        StringParamDescriptor* param = desc.defineStringParam(kParamExport);
        param->setLabel(kParamExportLabel);
        param->setHint(kParamExportHint);
        param->setStringType(eStringTypeFilePath);
        param->setFilePathExists(false); // necessary for output files
        param->setEvaluateOnChange(false);
        param->setIsPersistent(false);
        param->setAnimates(false);
        // the default is empty (a placeholder default would be a valid file name, #302)
        if (page) {
            page->addChild(*param);
        }
    }

    // (the Invert param with the Reference rule only: the released versions have none)
    const PremultRuleEnum premultRule = ofxsPremultRuleFromMajor(majorVersion, kPluginVersionMajorReferencePremult);
    OCIOPluginBase::describeInContextParams(desc, page, /*maskMix=*/true, /*enableGPU=*/true,
                                            /*premultInvert=*/premultRule == PremultRuleEnum::ePremultRuleReference, premultRule);
} // OCIOCDLTransformPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
template <unsigned int majorVersion>
ImageEffect*
OCIOCDLTransformPluginFactory<majorVersion>::createInstance(OfxImageEffectHandle handle,
                                                            ContextEnum /*context*/)
{
    return new OCIOCDLTransformPlugin(handle, ofxsMaskClampFromMajor(this->getMajorVersion(), kPluginVersionMajorMaskClamp),
                                      ocioAlphaFromMajor(this->getMajorVersion(), kPluginVersionMajorAlphaKept),
                                      ofxsPremultRuleFromMajor(this->getMajorVersion(), kPluginVersionMajorReferencePremult));
}

static OCIOCDLTransformPluginFactory<kPluginVersionMajor> p(kPluginIdentifier, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)
static OCIOCDLTransformPluginFactory<1> p1(kPluginIdentifier, kPluginVersionMinorV1);
mRegisterPluginFactoryInstance(p1)

    OFXS_NAMESPACE_ANONYMOUS_EXIT

#endif // OFX_IO_USING_OCIO
