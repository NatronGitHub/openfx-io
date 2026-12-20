/*
 * ocio_filetransform_test — OCIOFileTransform's CCC Id param (OCIO/OCIOFileTransform.cpp), built with AddressSanitizer
 * (ctest test-ocio-filetransform).
 *
 * The CCC Id param is shown only for a .cdl, .cc or .ccc file. updateCCCId() compared the end of the file name with "ccc"
 * and "cc" by std::equal on the reversed strings, which reads before the start of a file name shorter than the
 * extension: the default file name is empty, so every new instance did (an ASan stack-buffer-underflow, or a heap
 * one for a longer std::string).
 * Create an instance (empty file name), then change the file name to names shorter than, as long as, and longer than
 * the extensions: the CCC Id param must be shown for the .cdl, .cc and .ccc files only (the extension after the last
 * '.', in any case, as OCIO's FileTransform: "Load the CDL from the src .cdl, .cc, or .ccc file"), not for "cc",
 * "ccc" or "x.icc".
 * On libstdc++ (Linux), the read before an empty or short std::string stays in the string object itself (its
 * short-string buffer follows its pointer and size), which ASan doesn't report: there, only libc++ (macOS) catches the
 * old bug. The test still checks which files show the param.
 *
 * And an empty File (a new instance): the identity (kOfxImageEffectActionIsIdentity gives the source), and a render
 * (which a host may do anyway) copies the source, RGBA and RGB images (#683).
 *
 * The plug-in is linked directly and driven through the OFX actions by the in-process host of ofx_test_host.h.
 * Usage: ocio_filetransform_test   (needs $OCIO, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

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

    std::printf("Result: failures=%d\n", failures);
    std::printf(failures == 0 ? "PASS\n" : "FAIL\n");

    return failures == 0 ? 0 : 1;
}
