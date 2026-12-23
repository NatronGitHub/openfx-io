/*
 * ocio_cdl_test — OCIOCDLTransform's Export param (OCIO/OCIOCDLTransform.cpp, issue #105) and
 * its "Read from file" param (issue #280); OCIOFileTransform's CCC Id param and empty File.
 *
 * Setting the Export string param (a user edit) must write the grade as a ColorCorrection
 * XML file (.cc) that OCIO reads back with the same slope, offset, power and saturation,
 * must not overwrite an existing file, must refuse an inverse grade (which a .cc file can't
 * express), must report errors without a persistent message (which would stop rendering),
 * and must reset the param to its default in every case. Export with the param's default (empty)
 * file name must write no file and report an error (issue #302).
 * (With OCIO >= 2, Export used to fail: GroupTransform::write() was called with a
 * nonexistent "CDL" format on an empty group, leaving an empty file, and the error path
 * called fclose(NULL).)
 *
 * With "Read from file" on, creating an instance must succeed even if the CDL file is missing (a
 * kOfxStatFailed from kOfxActionCreateInstance makes Natron drop the node when it loads the
 * project), and neither creating an instance nor rendering may set a param (ofxParam.h:
 * "paramSetValue should only be called from within a kOfxActionInstanceChanged or interact
 * action"): render reads the grade from the file, and a missing file fails the render with a
 * persistent error message. The file is loaded into the params by kOfxActionInstanceChanged.
 * Also: turning "Read from file" off copies the file's grade into the params; Export exports the
 * file's grade; the CCC Id selects a grade of a .ccc file (and a wrong one is an error); a missing
 * file that appears is read by the next render, without Reload (failures are not cached). The error of a file that
 * can't be read stays after a param change that doesn't render, until "Read from file" is turned off or the file is
 * created or changed; the render that then reads it clears the error (#755).
 *
 * Also the render path that the six OCIO plug-ins share (OCIOPluginBase): premult, a source with alpha < 1, Mix 0.5
 * and a Mask, checked pixel by pixel; and, in a host with OpenGL render (test-ocio-cdl-gl), that the OpenGL render is
 * off while Mix is not 1 or has keys, or a Mask is connected (the GPU render applies neither). Mix decides as the render,
 * which clamps it to [0, 1]: Mix 2 keeps the OpenGL render, and a Mix below 0 is an identity (#639). The mask has values
 * outside [0, 1]: version 2 clamps the weight of the effect, Mix times the mask, to [0, 1] (as the reference host;
 * a mask of 2 or more with Mix 0.5 applies it fully, a negative mask not at all); version 1, kept for old projects,
 * doesn't (a mask of 4 with Mix 0.5 extrapolates the effect, with a weight of 2).
 *
 * And OCIOFileTransform, which reads the same CDL files: its CCC Id param is shown only for .cdl, .cc and .ccc files,
 * and an empty File is the identity (see the filetransform namespace below). The program is built with
 * AddressSanitizer, for the read before an empty file name that updateCCCId() did.
 *
 * The plug-ins are linked directly and driven through the OFX actions by the in-process host
 * of ofx_test_host.h; the exported file is read back by an OCIO FileTransform.
 *
 * Usage: ocio_cdl_test   (needs $OCIO, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <OpenColorIO/OpenColorIO.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>
#ifndef _WIN32
#include <sys/stat.h> // stat(), umask()
#endif

namespace OCIO = OCIO_NAMESPACE;

namespace {

// from OCIO/OCIOCDLTransform.cpp
const char* const kPluginIdentifier = "fr.inria.openfx.OCIOCDLTransform";
const char* const kParamExport = "export";
// the Export param has no setDefault(): its default is the OFX default of a string param
const char* const kParamExportDefault = "";

const double kSlope[3] = { 1.25, 0.875, 1.5 };
const double kOffset[3] = { 0.0625, -0.03125, 0.1 };
const double kPower[3] = { 1.1, 0.9, 1.2 };
const double kSaturation = 0.7;

void
setOverrideDoubles(Effect* ctx, const char* name, std::vector<double> v)
{
    auto it = ctx->params.find(name);
    if (it == ctx->params.end()) {
        std::printf("  FAIL: no param %s\n", name);
        ++gFailures;

        return;
    }
    it->second.hasOv = true;
    it->second.ov.d = v;
}

// The user sets the Export param to filename: kOfxActionInstanceChanged (user edit)
OfxStatus
exportTo(OfxPlugin* p, Effect& ctx, Effect& inst, const std::string& filename)
{
    setOverrideString(&ctx, kParamExport, filename);
    return instanceChanged(p, inst, kParamExport);
}

std::string
exportValue(Effect& ctx)
{
    return paramString(&ctx.params[kParamExport]);
}

// Read filename with an OCIO FileTransform: the CDL it contains, or null
OCIO::ConstCDLTransformRcPtr
readCDL(const std::string& filename, std::string* error)
{
    try {
        OCIO::ConstConfigRcPtr config = OCIO::GetCurrentConfig();
        OCIO::FileTransformRcPtr ft = OCIO::FileTransform::Create();
        ft->setSrc(filename.c_str());
        ft->setInterpolation(OCIO::INTERP_LINEAR);
        OCIO::ConstProcessorRcPtr proc = config->getProcessor(ft);
        OCIO::GroupTransformRcPtr g = proc->createGroupTransform();
        for (int i = 0; i < g->getNumTransforms(); ++i) {
            OCIO::ConstCDLTransformRcPtr cdl = OCIO_DYNAMIC_POINTER_CAST<const OCIO::CDLTransform>(g->getTransform(i));
            if (cdl) {
                return cdl;
            }
        }
        *error = "no CDL in the file";
    } catch (const std::exception& e) {
        *error = e.what();
    }

    return OCIO::ConstCDLTransformRcPtr();
}

bool
closeEnough(double a, double b)
{
    return std::fabs(a - b) <= 1e-5;
}

void
testExport(OfxPlugin* p, Effect& ctx, Effect& inst, const std::string& dir)
{
    std::printf("==== Export to a new .cc file ====\n");
    const std::string filename = dir + "/grade.cc";
    gMessages.clear();
    gPersistentError.clear();
#ifndef _WIN32
    // #458: with umask 000 (DaVinci Resolve), the new file is not writable by everyone
    const mode_t oldMask = ::umask(0);
#endif
    OfxStatus st = exportTo(p, ctx, inst, filename);
#ifndef _WIN32
    (void)::umask(oldMask);
    {
        struct stat sb;
        const int mode = (::stat(filename.c_str(), &sb) == 0) ? (int)(sb.st_mode & 07777) : -1;
        check(mode == 0644, "with umask 000, the file has mode 0644 (got %04o)", (unsigned)mode);
    }
#endif
    check(ok(st), "instanceChanged(export) returns OK (status %d)", st);
    check(gMessages.empty(), "no error message (got \"%s\")", gMessages.c_str());
    check(gPersistentError.empty(), "no persistent error (got \"%s\")", gPersistentError.c_str());
    check(fileSize(filename) >= 0, "%s exists", filename.c_str());
    const std::string xml = fileContents(filename);
    check(xml.find("<ColorCorrection") != std::string::npos, "the file is a ColorCorrection XML (%zu bytes)", xml.size());
    std::string error;
    OCIO::ConstCDLTransformRcPtr cdl = readCDL(filename, &error);
    check((bool)cdl, "OCIO reads a CDL from it (%s)", cdl ? "ok" : error.c_str());
    if (cdl) {
        double sop[9];
        cdl->getSOP(sop);
        bool same = true;
        for (int c = 0; c < 3; ++c) {
            same = same && closeEnough(sop[c], kSlope[c]) && closeEnough(sop[3 + c], kOffset[c]) && closeEnough(sop[6 + c], kPower[c]);
        }
        check(same, "slope (%g %g %g), offset (%g %g %g), power (%g %g %g) read back",
              sop[0], sop[1], sop[2], sop[3], sop[4], sop[5], sop[6], sop[7], sop[8]);
        check(closeEnough(cdl->getSat(), kSaturation), "saturation %g read back", cdl->getSat());
        check(cdl->getDirection() == OCIO::TRANSFORM_DIR_FORWARD, "direction forward");
    }
    check(exportValue(ctx) == kParamExportDefault, "Export param reset to its default (\"%s\")", exportValue(ctx).c_str());
    std::remove(filename.c_str());
}

// Export never overwrites an existing file (#105; the review of #112, 1c18e176).
void
testExistingFile(OfxPlugin* p, Effect& ctx, Effect& inst, const std::string& dir)
{
    std::printf("==== Export to an existing file ====\n");
    const std::string filename = dir + "/existing.cc";
    const std::string contents = "not to be overwritten\n";
    {
        std::ofstream ofs(filename.c_str(), std::ios::binary);
        ofs << contents;
    }
    gMessages.clear();
    OfxStatus st = exportTo(p, ctx, inst, filename);
    check(ok(st), "instanceChanged(export) returns OK (status %d)", st);
    check(gMessages.find("already exists") != std::string::npos, "error message: file already exists (got \"%s\")", gMessages.c_str());
    check(fileContents(filename) == contents, "the existing file is not overwritten");
    check(exportValue(ctx) == kParamExportDefault, "Export param reset to its default (\"%s\")", exportValue(ctx).c_str());
    std::remove(filename.c_str());
}

// Export refuses an inverse grade, which a .cc file can't express (#105, 1e35a34e).
void
testInverse(OfxPlugin* p, Effect& ctx, Effect& inst, const std::string& dir)
{
    std::printf("==== Export an inverse grade (the .cc format has no direction) ====\n");
    const std::string filename = dir + "/inverse.cc";
    setOverrideInt(&ctx, "direction", 1);
    gMessages.clear();
    OfxStatus st = exportTo(p, ctx, inst, filename);
    check(ok(st), "instanceChanged(export) returns OK (status %d)", st);
    check(gMessages.find("inverse") != std::string::npos, "error message: inverse grade (got \"%s\")", gMessages.c_str());
    check(!std::ifstream(filename.c_str()).good(), "no file is written");
    check(exportValue(ctx) == kParamExportDefault, "Export param reset to its default (\"%s\")", exportValue(ctx).c_str());
    setOverrideInt(&ctx, "direction", 0);
    std::remove(filename.c_str());
}

// Export to a file that can't be created: an error, but no persistent message, which would stop rendering (#105:
// the error path called fclose(NULL)).
void
testUnwritable(OfxPlugin* p, Effect& ctx, Effect& inst, const std::string& dir)
{
    std::printf("==== Export to a file that can't be created ====\n");
    const std::string filename = dir + "/no such directory/grade.cc";
    gMessages.clear();
    gPersistentError.clear();
    OfxStatus st = exportTo(p, ctx, inst, filename);
    check(ok(st), "instanceChanged(export) returns OK (status %d)", st);
    check(gMessages.find("cannot be written") != std::string::npos, "error message: cannot be written (got \"%s\")", gMessages.c_str());
    check(gPersistentError.empty(), "no persistent error, which would stop rendering (got \"%s\")", gPersistentError.c_str());
    check(exportValue(ctx) == kParamExportDefault, "Export param reset to its default (\"%s\")", exportValue(ctx).c_str());
}

// the names of the entries of dir, or false if dir can't be read
bool
dirEntries(const std::filesystem::path& dir, std::vector<std::string>* names)
{
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        names->push_back(it->path().filename().string());
    }

    return !ec;
}

// sets the current directory, and restores the previous one when destroyed
class ScopedCurrentPath
{
public:
    explicit ScopedCurrentPath(const std::filesystem::path& dir)
        : _previous(std::filesystem::current_path(_ec))
    {
        if (!_ec) {
            std::filesystem::current_path(dir, _ec);
        }
    }
    ~ScopedCurrentPath()
    {
        if (!_ec) {
            std::error_code ec;
            std::filesystem::current_path(_previous, ec);
        }
    }
    ScopedCurrentPath(const ScopedCurrentPath&) = delete;
    ScopedCurrentPath& operator=(const ScopedCurrentPath&) = delete;

    bool ok() const { return !_ec; }

private:
    std::error_code _ec; // declared before _previous, which is initialized with it
    const std::filesystem::path _previous;
};

void
testDefaultFilename(OfxPlugin* p, Effect& ctx, Effect& inst, const std::string& dir)
{
    std::printf("==== Export with the default file name (issue #302) ====\n");
    // a relative file name is created in the current directory: use an empty scratch directory
    std::error_code ec;
    const std::filesystem::path sub = std::filesystem::absolute(std::filesystem::path(dir) / "default", ec);
    if (ec || !std::filesystem::create_directory(sub, ec) || ec) {
        check(false, "create directory %s", sub.string().c_str());

        return;
    }
    std::vector<std::string> names;
    {
        const ScopedCurrentPath cd(sub);
        if (!cd.ok()) {
            check(false, "change the current directory to %s", sub.string().c_str());

            return;
        }
        ParamRec& param = ctx.params[kParamExport];
        param.hasOv = false;
        const std::string defaultName = paramString(&param); // the descriptor's default
        gMessages.clear();
        gPersistentError.clear();
        // a host or script sends a user edit while the param holds its default (e.g. sets the same value)
        OfxStatus st = exportTo(p, ctx, inst, defaultName);
        check(ok(st), "instanceChanged(export) returns OK (status %d)", st);
        const bool listed = dirEntries(sub, &names);
        check(listed && names.empty(), "no file is written (%s)",
              !listed ? "can't list the directory" : names.empty() ? "none" : names[0].c_str());
        check(gMessages.find("file name is empty") != std::string::npos, "error message: empty file name (got \"%s\")", gMessages.c_str());
        check(gPersistentError.empty(), "no persistent error, which would stop rendering (got \"%s\")", gPersistentError.c_str());
        check(exportValue(ctx) == defaultName, "Export param keeps its default (\"%s\")", exportValue(ctx).c_str());
    }
    for (const std::string& n : names) {
        std::filesystem::remove(sub / n, ec);
    }
}

// the number of occurrences of what in s
int
occurrences(const std::string& s, const char* what)
{
    int n = 0;
    for (std::size_t pos = s.find(what); pos != std::string::npos; pos = s.find(what, pos + 1)) {
        ++n;
    }

    return n;
}

// the number of paramSetValue/paramSetValueAtTime calls by the plug-in on the params of ctx, except the working
// space: a new instance sets it to the role scene_linear, like every config-dependent OCIO param (GenericOCIO)
int
setValueCount(const Effect& ctx)
{
    int n = 0;
    for (const auto& kv : ctx.params) {
        if (kv.first != "ocioInputSpace") {
            n += kv.second.nSet;
        }
    }

    return n;
}

// a CDL grade: slope, offset, power (OCIO's SOP order), saturation
struct Grade {
    double sop[9];
    double saturation;
};
const Grade kGrade = { { kSlope[0], kSlope[1], kSlope[2], kOffset[0], kOffset[1], kOffset[2], kPower[0], kPower[1], kPower[2] }, kSaturation };
const Grade kGrade2 = { { 0.8, 1.1, 0.95, -0.05, 0.02, 0.04, 0.9, 1.15, 1.05 }, 1.3 };

// a ColorCorrection element with grade
void
writeColorCorrection(std::ostream& os, const char* id, const Grade& g)
{
    os << "<ColorCorrection id=\"" << id << "\">\n"
       << "  <SOPNode>\n"
       << "    <Slope>" << g.sop[0] << " " << g.sop[1] << " " << g.sop[2] << "</Slope>\n"
       << "    <Offset>" << g.sop[3] << " " << g.sop[4] << " " << g.sop[5] << "</Offset>\n"
       << "    <Power>" << g.sop[6] << " " << g.sop[7] << " " << g.sop[8] << "</Power>\n"
       << "  </SOPNode>\n"
       << "  <SatNode>\n"
       << "    <Saturation>" << g.saturation << "</Saturation>\n"
       << "  </SatNode>\n"
       << "</ColorCorrection>\n";
}

// a ColorCorrection file (.cc) with the grade g (kGrade by default)
void
writeCC(const std::string& filename, const Grade& g = kGrade)
{
    std::ofstream ofs(filename.c_str(), std::ios::binary);
    ofs.imbue(std::locale::classic());
    writeColorCorrection(ofs, "test", g);
}

// a ColorCorrectionCollection file (.ccc): "first" with kGrade, then "second" with kGrade2
void
writeCCC(const std::string& filename)
{
    std::ofstream ofs(filename.c_str(), std::ios::binary);
    ofs.imbue(std::locale::classic());
    ofs << "<ColorCorrectionCollection xmlns=\"urn:ASC:CDL:v1.01\">\n";
    writeColorCorrection(ofs, "first", kGrade);
    writeColorCorrection(ofs, "second", kGrade2);
    ofs << "</ColorCorrectionCollection>\n";
}

// OCIO's CDL of g applied to rgb
void
applyGrade(const Grade& g, float rgb[3])
{
    try {
        OCIO::CDLTransformRcPtr cc = OCIO::CDLTransform::Create();
        cc->setSOP(g.sop);
        cc->setSat(g.saturation);
        OCIO::GetCurrentConfig()->getProcessor(cc)->getDefaultCPUProcessor()->applyRGB(rgb);
    } catch (const std::exception& e) {
        check(false, "OCIO computes the expected grade (%s)", e.what());
    }
}

// the grade params of ctx are g
bool
paramsAre(Effect& ctx, const Grade& g)
{
    bool same = true;
    for (int c = 0; c < 3; ++c) {
        same = same && closeEnough(paramDouble(&ctx.params["slope"], c), g.sop[c]) && closeEnough(paramDouble(&ctx.params["offset"], c), g.sop[3 + c])
            && closeEnough(paramDouble(&ctx.params["power"], c), g.sop[6 + c]);
    }

    return same && closeEnough(paramDouble(&ctx.params["saturation"], 0), g.saturation);
}

const int kW = 4;
const int kH = 2;
const float kInputRGB[3] = { 0.2f, 0.4f, 0.6f };

// render the kInputRGB image at time 1 into the output clip of ctx
OfxStatus
render(OfxPlugin* p, Effect& ctx, Effect& inst)
{
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    src->connected = true;
    dst->connected = true;
    setupClipImage(src, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    setupClipImage(dst, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    float* s = reinterpret_cast<float*>(src->buffer.data());
    for (int i = 0; i < kW * kH; ++i) {
        s[4 * i] = kInputRGB[0];
        s[4 * i + 1] = kInputRGB[1];
        s[4 * i + 2] = kInputRGB[2];
        s[4 * i + 3] = 1.f;
    }
    fillUnwritten(reinterpret_cast<float*>(dst->buffer.data()), (size_t)4 * kW * kH);
    PropSet a = makeRenderInArgs(1., kW, kH);

    return p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
}

// kOfxImageEffectActionIsIdentity at time 1: kOfxStatOK if identity, kOfxStatReplyDefault if not
OfxStatus
isIdentity(OfxPlugin* p, Effect& inst)
{
    PropSet a;
    OfxPropertySetHandle ap = PH(&a);
    pSetDouble(ap, kOfxPropTime, 0, 1.);
    pSetString(ap, kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
    int win[4] = { 0, 0, kW, kH };
    pSetIntN(ap, kOfxImageEffectPropRenderWindow, 4, win);
    double rs[2] = { 1., 1. };
    pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
    PropSet o;

    return p->mainEntry(kOfxImageEffectActionIsIdentity, EH(inst), PH(&a), PH(&o));
}

// a new instance, in a new context descriptor ctx, with "Read from file" on, the File param set to filename and the
// CCC Id param to cccid
bool
createReadFromFileInstance(OfxPlugin* p, Effect& ctx, Effect& inst, const std::string& filename, OfxStatus* st,
                           const std::string& cccid = std::string())
{
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        std::printf("  FAIL: describeInContext\n");
        ++gFailures;

        return false;
    }
    setOverrideInt(&ctx, "readFromFile", 1);
    setOverrideString(&ctx, "file", filename);
    setOverrideString(&ctx, "cccId", cccid);
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
    gPersistentError.clear();
    *st = p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr);

    return true;
}

// A new instance of version 2 sets its Working Space once, to the role scene_linear (GenericOCIO's
// fillEmptyColorspaces(), which setValueCount() leaves out)
void
checkWorkingSpaceSetOnce(Effect& ctx)
{
    const auto it = ctx.params.find("ocioInputSpace");
    check((it != ctx.params.end()) && (it->second.nSet == 1), "createInstance sets the Working Space once (%d paramSetValue calls)",
          (it != ctx.params.end()) ? it->second.nSet : -1);
}

// render, which must succeed without setting a param, and output the kInputRGB image graded by g
void
checkRenderApplies(OfxPlugin* p, Effect& ctx, Effect& inst, const Grade& g, const char* what)
{
    float expected[3] = { kInputRGB[0], kInputRGB[1], kInputRGB[2] };
    applyGrade(g, expected);
    const int before = setValueCount(ctx);
    gPersistentError.clear();
    const OfxStatus st = render(p, ctx, inst);
    check(ok(st), "%s: render returns OK (status %d)", what, st);
    check(gPersistentError.empty(), "%s: no persistent error (got \"%s\")", what, gPersistentError.c_str());
    check(setValueCount(ctx) == before, "%s: render sets no param (%d paramSetValue calls)", what, setValueCount(ctx) - before);
    const float* d = reinterpret_cast<const float*>(ctx.clips[kOfxImageEffectOutputClipName]->buffer.data());
    bool same = true;
    for (int i = 0; i < kW * kH; ++i) {
        for (int c = 0; c < 3; ++c) {
            same = same && !isUnwritten(&d[4 * i + c]) && std::fabs(d[4 * i + c] - expected[c]) <= 1e-5;
        }
    }
    check(same, "%s: render applies the grade: (%g %g %g) -> (%g %g %g), expected (%g %g %g)", what,
          kInputRGB[0], kInputRGB[1], kInputRGB[2], d[0], d[1], d[2], expected[0], expected[1], expected[2]);
}

void
testMissingFile(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Read from file: the file is missing (issue #280) ====\n");
    const std::string filename = dir + "/nonexistent/grade.cc";
    Effect ctx, inst;
    OfxStatus st;
    if (!createReadFromFileInstance(p, ctx, inst, filename, &st)) {
        return;
    }
    check(ok(st), "createInstance with readFromFile=1 and a missing file returns OK (status %d)", st);
    if (!ok(st)) {
        return;
    }
    check(setValueCount(ctx) == 0, "createInstance sets no param (%d paramSetValue calls)", setValueCount(ctx));
    checkWorkingSpaceSetOnce(ctx);

    int before = setValueCount(ctx);
    gPersistentError.clear();
    st = render(p, ctx, inst);
    check(!ok(st), "render fails (status %d)", st);
    check(gPersistentError.find("grade.cc") != std::string::npos, "render sets a persistent error (\"%s\")", gPersistentError.c_str());
    check(setValueCount(ctx) == before, "render sets no param (%d paramSetValue calls)", setValueCount(ctx) - before);
    // (#755) a param change after which the host doesn't render (this host never does) keeps the error of the file
    st = instanceChanged(p, inst, "mix");
    check(ok(st) && (gPersistentError.find("grade.cc") != std::string::npos), "after the render, instanceChanged(mix) keeps the persistent error (status %d, \"%s\")", st, gPersistentError.c_str());

    // the user opens the node's UI, then presses Reload: the error is reported, the grade params are unchanged
    before = setValueCount(ctx);
    p->mainEntry(kOfxActionBeginInstanceEdit, EH(inst), nullptr, nullptr);
    check(setValueCount(ctx) == before, "beginInstanceEdit sets no param (%d paramSetValue calls)", setValueCount(ctx) - before);
    gPersistentError.clear();
    gMessages.clear();
    st = instanceChanged(p, inst, "reload");
    check(ok(st), "instanceChanged(reload) returns OK (status %d)", st);
    check(gPersistentError.find("grade.cc") != std::string::npos, "instanceChanged(reload) sets a persistent error (\"%s\")", gPersistentError.c_str());
    // gMessages records both the persistent and the sent messages: the persistent one only, no modal dialog
    check(occurrences(gMessages, "Cannot open the CDL file") == 1, "instanceChanged(reload) doesn't also send the error (messages: \"%s\")", gMessages.c_str());
    st = instanceChanged(p, inst, "mix");
    check(ok(st) && (gPersistentError.find("grade.cc") != std::string::npos), "after Reload, instanceChanged(mix) keeps the persistent error (status %d, \"%s\")", st, gPersistentError.c_str());
    // a host without the persistent message (OFX 1.4 without OfxMessageSuiteV2): the error is sent instead
    {
        const auto setPersistent = gMsgSuiteV2.setPersistentMessage;
        gMsgSuiteV2.setPersistentMessage = nullptr;
        gPersistentError.clear();
        gMessages.clear();
        st = instanceChanged(p, inst, "reload");
        gMsgSuiteV2.setPersistentMessage = setPersistent;
        check(ok(st), "no persistent message suite: instanceChanged(reload) returns OK (status %d)", st);
        check(gPersistentError.empty() && (occurrences(gMessages, "Cannot open the CDL file") == 1),
              "no persistent message suite: instanceChanged(reload) sends the error (messages: \"%s\")", gMessages.c_str());
    }
    check(ctx.params["slope"].nSet == 0 && ctx.params["offset"].nSet == 0 && ctx.params["power"].nSet == 0 && ctx.params["saturation"].nSet == 0,
          "instanceChanged(reload) leaves the grade params unchanged");
    // the file is no longer used: no error
    setOverrideInt(&ctx, "readFromFile", 0);
    st = instanceChanged(p, inst, "readFromFile");
    check(ok(st) && gPersistentError.empty(), "readFromFile off: no persistent error (status %d, \"%s\")", st, gPersistentError.c_str());
    p->mainEntry(kOfxActionEndInstanceEdit, EH(inst), nullptr, nullptr);

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

void
testRenderFromFile(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Read from file: render applies the grade of the file (issue #280) ====\n");
    const std::string filename = dir + "/read.cc";
    writeCC(filename);
    Effect ctx, inst;
    OfxStatus st;
    if (!createReadFromFileInstance(p, ctx, inst, filename, &st)) {
        return;
    }
    check(ok(st), "createInstance with readFromFile=1 returns OK (status %d)", st);
    if (!ok(st)) {
        return;
    }
    check(setValueCount(ctx) == 0, "createInstance sets no param (%d paramSetValue calls)", setValueCount(ctx));
    checkWorkingSpaceSetOnce(ctx);

    // the grade params still have their default (identity) values: the effect is not an identity
    int before = setValueCount(ctx);
    st = isIdentity(p, inst);
    check(st == kOfxStatReplyDefault, "isIdentity: not an identity, the grade comes from the file (status %d)", st);
    check(setValueCount(ctx) == before, "isIdentity sets no param (%d paramSetValue calls)", setValueCount(ctx) - before);

    checkRenderApplies(p, ctx, inst, kGrade, "render 1");
    checkRenderApplies(p, ctx, inst, kGrade, "render 2");

    // the user presses Reload: kOfxActionInstanceChanged loads the file into the params
    const int slopeSets = ctx.params["slope"].nSet;
    const int saturationSets = ctx.params["saturation"].nSet;
    st = instanceChanged(p, inst, "reload");
    check(ok(st), "instanceChanged(reload) returns OK (status %d)", st);
    check(gPersistentError.empty(), "instanceChanged(reload): no persistent error (got \"%s\")", gPersistentError.c_str());
    const bool loaded = (ctx.params["slope"].nSet > slopeSets) && (ctx.params["saturation"].nSet > saturationSets) && paramsAre(ctx, kGrade);
    check(loaded, "instanceChanged(reload) loads the grade of the file into the params");

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    std::remove(filename.c_str());
}

void
testReadFromFileOff(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Read from file turned off: the params get the grade of the file ====\n");
    const std::string filename = dir + "/off.cc";
    writeCC(filename);
    Effect ctx, inst;
    OfxStatus st;
    if (!createReadFromFileInstance(p, ctx, inst, filename, &st) || !ok(st)) {
        check(false, "createInstance (status %d)", st);

        return;
    }
    check(!paramsAre(ctx, kGrade), "the params don't have the grade of the file yet");
    setOverrideInt(&ctx, "readFromFile", 0);
    st = instanceChanged(p, inst, "readFromFile");
    check(ok(st), "instanceChanged(readFromFile) returns OK (status %d)", st);
    check(paramsAre(ctx, kGrade), "the params have the grade of the file, so the output doesn't change");
    checkRenderApplies(p, ctx, inst, kGrade, "render from the params");
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    std::remove(filename.c_str());
}

void
testExportFromFile(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Export with Read from file on: the grade of the file is exported ====\n");
    const std::string filename = dir + "/source.cc";
    const std::string exported = dir + "/exported.cc";
    writeCC(filename, kGrade2);
    Effect ctx, inst;
    OfxStatus st;
    if (!createReadFromFileInstance(p, ctx, inst, filename, &st) || !ok(st)) {
        check(false, "createInstance (status %d)", st);

        return;
    }
    gMessages.clear();
    st = exportTo(p, ctx, inst, exported);
    check(ok(st), "instanceChanged(export) returns OK (status %d)", st);
    check(gMessages.empty(), "no error message (got \"%s\")", gMessages.c_str());
    std::string error;
    OCIO::ConstCDLTransformRcPtr cdl = readCDL(exported, &error);
    check((bool)cdl, "OCIO reads a CDL from the exported file (%s)", cdl ? "ok" : error.c_str());
    if (cdl) {
        double sop[9];
        cdl->getSOP(sop);
        bool same = closeEnough(cdl->getSat(), kGrade2.saturation);
        for (int k = 0; k < 9; ++k) {
            same = same && closeEnough(sop[k], kGrade2.sop[k]);
        }
        check(same, "the exported grade is the file's (not the params')");
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    std::remove(filename.c_str());
    std::remove(exported.c_str());
}

void
testCCC(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Read from a .ccc file: the CCC Id selects the grade ====\n");
    const std::string filename = dir + "/grades.ccc";
    writeCCC(filename);
    {
        Effect ctx, inst;
        OfxStatus st;
        if (createReadFromFileInstance(p, ctx, inst, filename, &st, "second") && ok(st)) {
            checkRenderApplies(p, ctx, inst, kGrade2, "cccId \"second\"");
            st = instanceChanged(p, inst, "cccId");
            check(ok(st), "instanceChanged(cccId) returns OK (status %d)", st);
            check(paramsAre(ctx, kGrade2), "instanceChanged(cccId) loads the grade of \"second\" into the params");
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        } else {
            check(false, "createInstance (status %d)", st);
        }
    }
    {
        Effect ctx, inst;
        OfxStatus st;
        if (createReadFromFileInstance(p, ctx, inst, filename, &st, "third") && ok(st)) {
            gPersistentError.clear();
            st = render(p, ctx, inst);
            check(!ok(st), "cccId \"third\" (not in the file): render fails (status %d)", st);
            check(!gPersistentError.empty(), "cccId \"third\": persistent error (\"%s\")", gPersistentError.c_str());
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        } else {
            check(false, "createInstance (status %d)", st);
        }
    }
    std::remove(filename.c_str());
}

void
testFileAppears(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Read from file: a missing file that appears is read by the next render, without Reload ====\n");
    const std::string filename = dir + "/later.cc";
    Effect ctx, inst;
    OfxStatus st;
    if (!createReadFromFileInstance(p, ctx, inst, filename, &st) || !ok(st)) {
        check(false, "createInstance (status %d)", st);

        return;
    }
    gPersistentError.clear();
    st = render(p, ctx, inst);
    check(!ok(st), "the file is missing: render fails (status %d)", st);
    st = instanceChanged(p, inst, "mix");
    check(ok(st) && !gPersistentError.empty(), "the file is still missing: after a change of Mix, the error stays (\"%s\")", gPersistentError.c_str());
    writeCC(filename, kGrade2);
    // (#755) the render that reads the file clears the error of the failed read (the host doesn't clear it first)
    st = render(p, ctx, inst);
    check(ok(st) && gPersistentError.empty(), "the file was created: render returns OK (status %d) and clears the error (\"%s\")", st, gPersistentError.c_str());
    checkRenderApplies(p, ctx, inst, kGrade2, "the file was created");

    // (#755) the error of a failed read goes with a param change once the file is created, without a render (Nuke
    // doesn't render while a persistent error is set): the render that follows reads it
    const std::string filename2 = dir + "/later2.cc";
    setOverrideString(&ctx, "file", filename2);
    st = instanceChanged(p, inst, "file");
    check(ok(st) && (gPersistentError.find("later2.cc") != std::string::npos), "File later2.cc, missing: a persistent error (\"%s\")", gPersistentError.c_str());
    writeCC(filename2, kGrade);
    st = instanceChanged(p, inst, "mix");
    check(ok(st) && gPersistentError.empty(), "later2.cc was created: after a change of Mix, no error (\"%s\")", gPersistentError.c_str());
    checkRenderApplies(p, ctx, inst, kGrade, "later2.cc was created");
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    std::remove(filename.c_str());
    std::remove(filename2.c_str());
}

// #457: the premult checkbox (OCIOPluginBase, shared by the six OCIO plug-ins) follows the premultiplication of the
// input when the input is connected, unless the user set it: some hosts connect the input of a loaded project with a
// user edit (kOfxChangeUserEdited), which overwrote the saved value. The saved premultSet param tells that the user set
// it.
void
testPremultFromInput(OfxPlugin* p)
{
    std::printf("==== Premult: set from the input when it is connected, unless the user set it (issue #457) ====\n");
    // The premult checkbox after the source clip of a new instance is connected (premultiplied RGBA if
    // premultipliedInput, else opaque RGBA), or nothing if the instance could not be created; premult and premultSet:
    // their saved values, if any; edit: called before the input is connected
    auto connect = [p](bool premultipliedInput, std::optional<bool> premult, std::optional<bool> premultSet,
                       const std::function<void(Effect&, Effect&)>& edit) -> std::optional<bool> {
        Effect ctx, inst;
        PropSet inArgs;
        pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
        if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
            check(false, "describeInContext");

            return std::nullopt;
        }
        if (premult) setOverrideInt(&ctx, "premult", *premult);
        if (premultSet) setOverrideInt(&ctx, "premultSet", *premultSet);
        inst.delegate = &ctx;
        setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
            check(false, "createInstance");

            return std::nullopt;
        }
        // the instance is destroyed on every return from here
        struct Destroy {
            OfxPlugin* p;
            Effect& inst;
            ~Destroy() { p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr); }
        } destroy { p, inst };
        if (edit) edit(ctx, inst);
        Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
        src->connected = true;
        setupClipImage(src, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, !premultipliedInput);
        const OfxStatus st = instanceChanged(p, inst, kOfxImageEffectSimpleSourceClipName, kOfxChangeUserEdited, kOfxTypeClip);
        check(ok(st), "instanceChanged(Source clip) returns OK (status %d)", st);

        return paramInt(&ctx.params["premult"], 0) != 0;
    };
    // a new instance: the checkbox follows the input (as before)
    check(connect(true, std::nullopt, std::nullopt, nullptr) == true, "a new instance, premultiplied input: premult is checked");
    check(connect(false, true, std::nullopt, nullptr) == false, "premult checked, never set by the user, opaque input: premult is unchecked");
    // the user unchecks premult, then connects a premultiplied input: premult stays unchecked
    check(connect(true, std::nullopt, std::nullopt, [p](Effect& ctx, Effect& inst) {
              setOverrideInt(&ctx, "premult", 0);
              instanceChanged(p, inst, "premult");
              check(ctx.params.count("premultSet") && (paramInt(&ctx.params["premultSet"], 0) == 1), "the user sets premult: premultSet is set");
          }) == false,
          "the user unchecked premult, then connects a premultiplied input: premult stays unchecked");
    // a loaded project in which the user checked premult (premultSet saved): the input, opaque, is connected with a
    // user edit, and premult stays checked
    check(connect(false, true, true, nullptr) == true, "a loaded project with premult set by the user, opaque input connected: premult stays checked");
}

// The render path that the OCIO plug-ins share (OCIOPluginBase): with premult checked, a premultiplied source with
// alpha < 1 is unpremultiplied, graded, premultiplied again, then mixed with the source by Mix times the Mask. Each
// pixel has its own alpha and mask value, so a wrong source, mask or mix in the final copy changes the output. In a
// host with OpenGL render (OFX14_GL, test-ocio-cdl-gl), Enable GPU Render is not used while Mix is not 1 or a mask is
// connected: the GPU render applies neither. With clamp (version 2), the weight Mix times the mask is clamped to [0, 1];
// without it (version 1), it is not.
void
testMaskMix(OfxPlugin* p,
            bool clamp)
{
    std::printf("==== Shared render, version %u: premult, alpha < 1, Mix 0.5 and a Mask (%s) ====\n", p->pluginVersionMajor,
                clamp ? "the mask weight clamped" : "the mask weight not clamped");
    Effect ctx, inst;
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        check(false, "describeInContext");

        return;
    }
    const double kMix = 0.5;
    setOverrideDoubles(&ctx, "slope", { kSlope[0], kSlope[1], kSlope[2] });
    setOverrideDoubles(&ctx, "offset", { kOffset[0], kOffset[1], kOffset[2] });
    setOverrideDoubles(&ctx, "power", { kPower[0], kPower[1], kPower[2] });
    setOverrideDoubles(&ctx, "saturation", { kSaturation });
    setOverrideInt(&ctx, "premult", 1);
    setOverrideInt(&ctx, "premultSet", 1);
    setOverrideInt(&ctx, "enableGPU", 1);
    setOverrideInt(&ctx, "maskInvert", 0);
    setOverrideInt(&ctx, "mask", 1); // Apply Mask (if the host has it)
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "createInstance");

        return;
    }
    struct Destroy {
        OfxPlugin* p;
        Effect& inst;
        ~Destroy() { p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr); }
    } destroy { p, inst };
    // the OpenGL render support of the instance ("" if the host has no OpenGL render)
    auto glSupported = [&inst]() -> std::string {
        const char* v = nullptr;
        return (pGetString(PH(&inst.props), kOfxImageEffectPropOpenGLRenderSupported, 0, &v) == kOfxStatOK && v) ? v : "";
    };
    if (gOpenGLRender) {
        setOverrideInt(&ctx, "premult", 0);
        instanceChanged(p, inst, "premult");
        check(glSupported() == "true", "premult off, Mix 1, no mask: OpenGL render supported (got \"%s\")", glSupported().c_str());
        setOverrideDoubles(&ctx, "mix", { kMix });
        instanceChanged(p, inst, "mix");
        check(glSupported() == "false", "Mix %g: OpenGL render not supported (got \"%s\")", kMix, glSupported().c_str());
        setOverrideDoubles(&ctx, "mix", { 1. });
        instanceChanged(p, inst, "mix");
        check(glSupported() == "true", "Mix 1 again: OpenGL render supported (got \"%s\")", glSupported().c_str());
        // Mix 2, which a host that doesn't enforce Mix's hard range [0, 1] may give, and which the render clamps to 1
        // (eMixClamp): no mix, the OpenGL render (#639)
        setOverrideDoubles(&ctx, "mix", { 2. });
        instanceChanged(p, inst, "mix");
        check(glSupported() == "true", "Mix 2 (rendered as 1): OpenGL render supported (got \"%s\")", glSupported().c_str());
        setOverrideDoubles(&ctx, "mix", { 1. });
        instanceChanged(p, inst, "mix");
        // Mix keyed 1 at frame 1 and 0.5 at frame 10, edited at frame 1: the OpenGL render support (an instance
        // property) holds at every frame, so it is off
        ParamRec& mix = ctx.params["mix"];
        mix.numKeys = 2;
        mix.numberAtTime = [](double t) { return (t < 10.) ? 1. : 0.5; };
        instanceChanged(p, inst, "mix");
        check(glSupported() == "false", "Mix keyed (1 at the edit, 0.5 later): OpenGL render not supported (got \"%s\")", glSupported().c_str());
        mix.numKeys = 0;
        mix.numberAtTime = nullptr;
        instanceChanged(p, inst, "mix");
        check(glSupported() == "true", "Mix not keyed again: OpenGL render supported (got \"%s\")", glSupported().c_str());
        // (Un)premult keyed off at frame 1 and on at frame 10, edited at frame 1: renderGPU() doesn't (un)premultiply,
        // so the OpenGL render is off too
        ParamRec& premult = ctx.params["premult"];
        premult.numKeys = 2;
        premult.numberAtTime = [](double t) { return (t < 10.) ? 0. : 1.; };
        instanceChanged(p, inst, "premult");
        check(glSupported() == "false", "(Un)premult keyed (off at the edit, on later): OpenGL render not supported (got \"%s\")", glSupported().c_str());
        premult.numKeys = 0;
        premult.numberAtTime = nullptr;
        instanceChanged(p, inst, "premult");
        check(glSupported() == "true", "(Un)premult not keyed again: OpenGL render supported (got \"%s\")", glSupported().c_str());
    }
    // isIdentity decides on Mix as the render, which clamps it to [0, 1]: a Mix below 0 is the Source, as Mix 0 (#639)
    for (const double mixValue : { -0.5, 0., kMix }) {
        setOverrideDoubles(&ctx, "mix", { mixValue });
        instanceChanged(p, inst, "mix");
        const OfxStatus st = isIdentity(p, inst);
        check(st == ((mixValue <= 0.) ? kOfxStatOK : kOfxStatReplyDefault), "Mix %g: isIdentity = %d", mixValue, st);
    }
    setOverrideInt(&ctx, "premult", 1);
    setOverrideDoubles(&ctx, "mix", { kMix });
    instanceChanged(p, inst, "premult");
    instanceChanged(p, inst, "mix");

    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    Clip* mask = ctx.clips["Mask"];
    if (!mask) {
        check(false, "the plug-in has a Mask clip");

        return;
    }
    src->connected = true;
    dst->connected = true;
    mask->connected = true;
    setupClipImage(src, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(dst, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(mask, kW, kH, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
    if (gOpenGLRender) {
        setOverrideDoubles(&ctx, "mix", { 1. });
        setOverrideInt(&ctx, "premult", 0);
        mask->connected = false;
        setupClipImage(mask, kW, kH, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
        instanceChanged(p, inst, "premult");
        instanceChanged(p, inst, "mix");
        check(glSupported() == "true", "premult off, Mix 1, no Mask: OpenGL render supported (got \"%s\")", glSupported().c_str());
        mask->connected = true;
        setupClipImage(mask, kW, kH, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
        instanceChanged(p, inst, "Mask", kOfxChangeUserEdited, kOfxTypeClip);
        check(glSupported() == "false", "a Mask connected: OpenGL render not supported (got \"%s\")", glSupported().c_str());
        setOverrideInt(&ctx, "premult", 1);
        setOverrideDoubles(&ctx, "mix", { kMix });
        instanceChanged(p, inst, "premult");
        instanceChanged(p, inst, "mix");
    }
    const float kAlpha[kW * kH] = { 1.f, 0.5f, 0.25f, 0.75f, 0.5f, 1.f, 0.125f, 0.5f };
    const float kMaskValue[kW * kH] = { 1.f, 2.f, 0.5f, 4.f, 0.25f, 0.f, -1.f, 0.75f };
    float* s = reinterpret_cast<float*>(src->buffer.data());
    float* m = reinterpret_cast<float*>(mask->buffer.data());
    for (int i = 0; i < kW * kH; ++i) {
        for (int c = 0; c < 3; ++c) {
            s[4 * i + c] = kInputRGB[c] * kAlpha[i];
        }
        s[4 * i + 3] = kAlpha[i];
        m[i] = kMaskValue[i];
    }
    fillUnwritten(reinterpret_cast<float*>(dst->buffer.data()), (size_t)4 * kW * kH);
    gPersistentError.clear();
    PropSet a = makeRenderInArgs(1., kW, kH);
    const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    check(ok(st), "render returns OK (status %d, error \"%s\")", st, gPersistentError.c_str());

    float graded[3] = { kInputRGB[0], kInputRGB[1], kInputRGB[2] };
    applyGrade(kGrade, graded);
    const float* d = reinterpret_cast<const float*>(dst->buffer.data());
    for (int i = 0; i < kW * kH; ++i) {
        const float w = (float)kMix * kMaskValue[i];
        const float k = clamp ? (std::max)(0.f, (std::min)(w, 1.f)) : w;
        float expected[4];
        for (int c = 0; c < 3; ++c) {
            expected[c] = s[4 * i + c] * (1.f - k) + graded[c] * kAlpha[i] * k;
        }
        expected[3] = kAlpha[i];
        bool same = true;
        for (int c = 0; c < 4; ++c) {
            same = same && !isUnwritten(&d[4 * i + c]) && std::fabs(d[4 * i + c] - expected[c]) <= 1e-5;
        }
        check(same, "pixel %d (alpha %g, mask %g): (%g %g %g %g), expected (%g %g %g %g)", i, kAlpha[i], kMaskValue[i],
              d[4 * i], d[4 * i + 1], d[4 * i + 2], d[4 * i + 3], expected[0], expected[1], expected[2], expected[3]);
    }
}

// OCIOFileTransform (OCIO/OCIOFileTransform.cpp), which reads the same CDL files (FileTransform):
//  - its CCC Id param is shown only for a .cdl, .cc or .ccc file. updateCCCId() compared the end of the file name with
//    "ccc" and "cc" by std::equal on the reversed strings, which reads before the start of a file name shorter than the
//    extension: the default file name is empty, so every new instance did (an ASan stack-buffer-underflow, or a heap
//    one for a longer std::string; 1fd16a2a, 62f06bdc). Create an instance (empty file name), then change the file
//    name to names shorter than, as long as, and longer than the extensions: the CCC Id param must be shown for the
//    .cdl, .cc and .ccc files only (the extension after the last '.', in any case, as OCIO's FileTransform: "Load the
//    CDL from the src .cdl, .cc, or .ccc file"), not for "cc", "ccc" or "x.icc". On libstdc++ (Linux), the read
//    before an empty or short std::string stays in the string object itself (its short-string buffer follows its
//    pointer and size), which ASan doesn't report: there, only libc++ (macOS) catches the old bug. The test still
//    checks which files show the param.
//  - an empty File (a new instance): the identity (kOfxImageEffectActionIsIdentity gives the source), and a render
//    (which a host may do anyway) copies the source, RGBA and RGB images (#683).
namespace filetransform {

// from OCIO/OCIOFileTransform.cpp
const char* const kPluginIdentifier = "fr.inria.openfx.OCIOFileTransform";
const char* const kParamFile = "file";
const char* const kParamCCCID = "cccId";

// is the param secret (kOfxParamPropSecret, set by the instance on the param of the context descriptor)?
bool
isSecret(Effect& ctx,
         const char* name)
{
    auto it = ctx.params.find(name);
    if (it == ctx.params.end()) {
        return false;
    }
    int v = 0;
    pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &v);

    return v != 0;
}

const int kW = 8;
const int kH = 8;

// an empty File: the identity, and a render copies the source, an image of comps (RGBA or RGB); the number of failures
int
testEmptyFile(OfxPlugin* p,
              Effect& ctx,
              Effect& inst,
              const char* comps)
{
    int failures = 0;
    setOverrideString(&ctx, kParamFile, "");
    (void)instanceChanged(p, inst, kParamFile);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    src->connected = true;
    dst->connected = true;
    setupClipImage(src, kW, kH, comps, kOfxBitDepthFloat, true);
    setupClipImage(dst, kW, kH, comps, kOfxBitDepthFloat, true);
    {
        PropSet a;
        OfxPropertySetHandle ap = PH(&a);
        pSetDouble(ap, kOfxPropTime, 0, 1.);
        pSetString(ap, kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
        int win[4] = { 0, 0, kW, kH };
        pSetIntN(ap, kOfxImageEffectPropRenderWindow, 4, win);
        double rs[2] = { 1., 1. };
        pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
        PropSet o;
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionIsIdentity, EH(inst), PH(&a), PH(&o));
        const char* clip = "";
        pGetString(PH(&o), kOfxPropName, 0, &clip);
        const bool pass = (st == kOfxStatOK) && !std::strcmp(clip, kOfxImageEffectSimpleSourceClipName);
        std::printf("  %s: empty file (%s): the identity of the source (status %d, clip \"%s\")\n", pass ? "PASS" : "FAIL", comps, st, clip);
        failures += pass ? 0 : 1;
    }
    // (a source whose every float is a different value)
    const size_t n = src->buffer.size() / sizeof(float);
    for (size_t i = 0; i < n; ++i) {
        const float v = 0.125f + 0.01f * (float)i;
        std::memcpy(src->buffer.data() + i * sizeof(float), &v, sizeof(float));
    }
    PropSet a = makeRenderInArgs(1., kW, kH);
    const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    const bool pass = ok(st) && (src->buffer == dst->buffer);
    std::printf("  %s: empty file (%s): a render copies the source (status %d)\n", pass ? "PASS" : "FAIL", comps, st);
    failures += pass ? 0 : 1;

    return failures;
}

// OCIOFileTransform: the CCC Id param, and an empty File; the number of failures
int
test()
{
    OfxPlugin* p = findPlugin(kPluginIdentifier);
    if (!p) {
        std::printf("FAIL: plugin %s not found\n", kPluginIdentifier);

        return 1;
    }
    Effect describeEffect, ctx, inst;
    if (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextFilter) != 0) {
        std::printf("FAIL: load/describe\n");

        return 1;
    }
    if (!ctx.params.count(kParamFile) || !ctx.params.count(kParamCCCID)) {
        std::printf("FAIL: no %s or %s param\n", kParamFile, kParamCCCID);

        return 1;
    }
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
    // (the constructor calls updateCCCId() with the default, empty, file name)
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("FAIL: createInstance\n");

        return 1;
    }
    int failures = 0;
    if (!isSecret(ctx, kParamCCCID)) {
        std::printf("FAIL: the %s param is shown for an empty file name\n", kParamCCCID);
        ++failures;
    }
    const struct {
        const char* file;
        bool shown;
    } cases[] = {
        { "", false }, { "a", false }, { "c", false }, { "cc", false }, { "ccc", false }, { "x.cc", true },
        { "x.ccc", true }, { "x.cdl", true }, { "x.CCC", true }, { "x.Cc", true }, { "x.icc", false }, { "xcc", false },
        { "x.cube", false }, { "x.3dl", false }, { "a/b/lut.csp", false },
    };
    for (const auto& c : cases) {
        setOverrideString(&ctx, kParamFile, c.file);
        const OfxStatus st = instanceChanged(p, inst, kParamFile);
        const bool shown = !isSecret(ctx, kParamCCCID);
        const bool pass = ok(st) && (shown == c.shown);
        std::printf("  %s: file \"%s\": %s %s (status %d)\n", pass ? "PASS" : "FAIL", c.file, kParamCCCID, shown ? "shown" : "hidden", st);
        if (!pass) {
            ++failures;
        }
    }
    for (const char* comps : { kOfxImageComponentRGBA, kOfxImageComponentRGB }) {
        failures += testEmptyFile(p, ctx, inst, comps);
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    return failures;
}

} // namespace filetransform

} // namespace

int
main(int, char**)
{
    if (!std::getenv("OCIO")) {
        std::printf("FAIL: $OCIO is not set (see tests/CMakeLists.txt)\n");

        return 1;
    }
    initHost();
    OfxPlugin* p = findPlugin(kPluginIdentifier);
    if (!p) {
        std::printf("FAIL: plugin %s not found\n", kPluginIdentifier);

        return 1;
    }
    Effect describeEffect, ctx, inst;
    if (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextFilter) != 0) {
        std::printf("FAIL: load/describe\n");

        return 1;
    }
    setOverrideDoubles(&ctx, "slope", { kSlope[0], kSlope[1], kSlope[2] });
    setOverrideDoubles(&ctx, "offset", { kOffset[0], kOffset[1], kOffset[2] });
    setOverrideDoubles(&ctx, "power", { kPower[0], kPower[1], kPower[2] });
    setOverrideDoubles(&ctx, "saturation", { kSaturation });
    inst.delegate = &ctx;
    setInstanceProps(inst, 8, 8, 1, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("FAIL: createInstance\n");

        return 1;
    }

    // a new scratch directory in the temporary directory
    std::error_code ec;
    std::filesystem::path dirPath = std::filesystem::temp_directory_path(ec);
    if (ec) {
        dirPath = ".";
    }
    dirPath /= "ocio_cdl_test." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if (!std::filesystem::create_directory(dirPath, ec) || ec) {
        std::printf("FAIL: cannot create directory %s\n", dirPath.string().c_str());

        return 1;
    }
    const std::string dir = dirPath.generic_string();

    testDefaultFilename(p, ctx, inst, dir);
    testExport(p, ctx, inst, dir);
    testExistingFile(p, ctx, inst, dir);
    testInverse(p, ctx, inst, dir);
    testUnwritable(p, ctx, inst, dir);
    testMissingFile(p, dir);
    testRenderFromFile(p, dir);
    testReadFromFileOff(p, dir);
    testExportFromFile(p, dir);
    testCCC(p, dir);
    testFileAppears(p, dir);
    testPremultFromInput(p);
    testMaskMix(p, /*clamp=*/true);
    {
        // version 1, kept for old projects
        OfxPlugin* p1 = findPlugin(kPluginIdentifier, 1);
        Effect describeEffect1, ctx1;
        if (!p1 || (loadAndDescribe(p1, describeEffect1, ctx1, kOfxImageEffectContextFilter) != 0)) {
            check(false, "version 1 of %s: found, loaded and described", kPluginIdentifier);
        } else {
            check(ctx1.params.count("ocioInputSpace") == 0, "version 1 has no Working Space");
            testMaskMix(p1, /*clamp=*/false);
            p1->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::filesystem::remove_all(dirPath, ec);
    std::printf("== OCIOFileTransform: the CCC Id param, an empty File ==\n");
    gFailures += filetransform::test();

    std::printf("\n%s (%d failure%s)\n", gFailures ? "FAILED" : "ALL PASSED", gFailures, gFailures == 1 ? "" : "s");

    return gFailures ? 1 : 0;
}
