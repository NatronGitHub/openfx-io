/*
 * ocio_plugin_base_test — what the OCIO plug-ins share through OCIOPluginBase, with the version 1 config tests/v1.ocio
 * ($OCIO), whose transforms are a cross-channel matrix, in a Natron-like host. ctest test-ocio-plugin-base.
 *
 * 1. Alpha (#723, regression): version 2 of OCIOColorSpace, OCIOCDLTransform (power 2), OCIOFileTransform (the
 *    matrix file tests/skew.spimtx), OCIOLogConvert and OCIOLookTransform leaves the source's alpha as it is, bit for
 *    bit, also 2, inf, NaN and -1, and on a pixel whose R is infinite (OCIO sees an alpha of 1). Version 1 (released,
 *    kept for old projects) hands alpha to OCIO, as before: the matrix makes the alpha of the infinite pixel NaN, and
 *    the CDL of a version 1 config clamps a negative alpha to 0.
 * 2. The config error stays (#728, regression): in OCIOColorSpace, OCIODisplay, OCIOLookTransform, OCIOLogConvert and
 *    OCIONamedTransform, a config file that doesn't load sets a persistent error (OCIOLogConvert, which falls back to
 *    the current config: a persistent warning), which a param change that doesn't render (the Help button) no longer
 *    clears; it is gone once the config file loads again. (OCIONamedTransform: with tests/v2.ocio, which has named
 *    transforms.)
 *    (OCIOCDLTransform and OCIOFileTransform use the current config, which always loads.)
 *
 * The plug-ins are linked directly and driven through the OFX actions by the in-process host of ofx_test_host.h.
 * Usage: ocio_plugin_base_test <tests directory>   ($OCIO: tests/v1.ocio, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

const int kW = 6;
const int kH = 1;
const char* const kConfigFile = "ocioConfigFile";

ParamRec&
param(Effect& ctx,
      const char* name)
{
    auto it = ctx.params.find(name);
    if (it == ctx.params.end()) {
        std::printf("FAIL: no param %s\n", name);
        std::exit(1);
    }

    return it->second;
}

// the source alphas: 0.7 (with R +inf), 2, +inf, NaN (a payload that no other value of the test has), -1, 1
float
sourceAlpha(int x)
{
    const uint32_t nanBits = 0x7fc12345u;
    float nan;
    std::memcpy(&nan, &nanBits, sizeof(nan));
    const float alphas[kW] = { 0.7f, 2.f, std::numeric_limits<float>::infinity(), nan, -1.f, 1.f };

    return alphas[x];
}

// an instance of a plug-in (of major version major, or its highest) in the filter context, with RGBA float images
struct Instance {
    OfxPlugin* p = nullptr; // (non-null: loaded, to be unloaded)
    bool created = false; // (to be destroyed)
    Effect describe, ctx, inst;
    std::string what;

    bool load(const char* id,
              int major = -1)
    {
        what = std::string(id).substr(std::string(id).rfind('.') + 1) + (major > 0 ? " v" + std::to_string(major) : std::string());
        OfxPlugin* plugin = findPlugin(id, major);
        if (!plugin || (loadAndDescribe(plugin, describe, ctx, kOfxImageEffectContextFilter) != 0)) {
            check(false, what + ": load and describe");

            return false;
        }
        p = plugin;
        inst.delegate = &ctx;
        setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
        Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
        Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
        src->connected = true;
        dst->connected = true;
        setupClipImage(src, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        setupClipImage(dst, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        float* s = srcPixels();
        for (int x = 0; x < kW; ++x) {
            s[4 * x] = (x == 0) ? std::numeric_limits<float>::infinity() : 0.25f;
            s[4 * x + 1] = 0.5f;
            s[4 * x + 2] = 0.75f;
            s[4 * x + 3] = sourceAlpha(x);
        }

        return true;
    }

    float* srcPixels() { return reinterpret_cast<float*>(ctx.clips.at(kOfxImageEffectSimpleSourceClipName)->buffer.data()); }
    float* dstPixels() { return reinterpret_cast<float*>(ctx.clips.at(kOfxImageEffectOutputClipName)->buffer.data()); }

    // create the instance; then the plug-in's setValue() sends kOfxActionInstanceChanged, as in Natron
    bool create()
    {
        gPersistentError.clear();
        created = ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr));
        sendInstanceChangedOnSetValue(inst, p);
        check(created, what + ": create instance");

        return created;
    }

    ~Instance()
    {
        if (created) {
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
        if (p) {
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }

    OfxStatus render()
    {
        std::memset(dstPixels(), 0xff, sizeof(float) * 4 * kW * kH); // (NaN with all bits set: not a source value)
        PropSet a = makeRenderInArgs(1., kW, kH);

        return p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    }

    // the number of pixels whose output alpha is not the source's, bit for bit
    int alphaChanges()
    {
        int n = 0;
        for (int x = 0; x < kW; ++x) {
            if (std::memcmp(&dstPixels()[4 * x + 3], &srcPixels()[4 * x + 3], sizeof(float)) != 0) {
                std::printf("  (%s, pixel %d: alpha %g, source alpha %g)\n", what.c_str(), x, (double)dstPixels()[4 * x + 3], (double)srcPixels()[4 * x + 3]);
                ++n;
            }
        }

        return n;
    }

    // the user sets the string param name to v
    OfxStatus editString(const char* name,
                         const std::string& v)
    {
        setOverrideString(&ctx, name, v);

        return instanceChanged(p, inst, name, kOfxChangeUserEdited);
    }
};

// what the test sets in a new instance of each plug-in, so that it applies the matrix (or, for the CDL, a power of 2)
void
setUp(Instance& in,
      const char* id,
      const std::string& dir)
{
    const std::string name = id;
    if (name == "fr.inria.openfx.OCIOColorSpace") {
        setOverrideString(&in.ctx, "ocioInputSpace", "skewed");
        setOverrideString(&in.ctx, "ocioOutputSpace", "linear");
    } else if (name == "fr.inria.openfx.OCIOCDLTransform") {
        param(in.ctx, "power").hasOv = true;
        param(in.ctx, "power").ov.d = { 2., 2., 2. };
    } else if (name == "fr.inria.openfx.OCIOFileTransform") {
        setOverrideString(&in.ctx, "file", dir + "/skew.spimtx");
    }
    // (OCIOLogConvert: Log to Lin, from the compositing_log role, skewed; OCIOLookTransform: the first look, skew)
}

void
testAlpha(const std::string& dir)
{
    std::printf("==== 1. Alpha (#723) ====\n");
    for (const char* id : { "fr.inria.openfx.OCIOColorSpace", "fr.inria.openfx.OCIOCDLTransform", "fr.inria.openfx.OCIOFileTransform",
                            "fr.inria.openfx.OCIOLogConvert", "fr.inria.openfx.OCIOLookTransform" }) {
        for (int major : { 2, 1 }) {
            Instance in;
            if (!in.load(id, major)) {
                continue;
            }
            setUp(in, id, dir);
            if (!in.create()) {
                continue;
            }
            const OfxStatus st = in.render();
            check(ok(st), "%s: render (status %d, %s)", in.what.c_str(), st, persistentError().c_str());
            if (!ok(st)) {
                continue;
            }
            // (the transform is applied: R' = R + 0.5 G, or R^2 for the CDL)
            const float r = in.dstPixels()[4];
            check(std::fabs(r - ((std::string(id) == "fr.inria.openfx.OCIOCDLTransform") ? 0.0625f : 0.5f)) < 1e-5f, "%s: the transform is applied (R %g)", in.what.c_str(), (double)r);
            const int changes = in.alphaChanges();
            if (major == 2) {
                check(changes == 0, "%s: the output alpha is the source's, bit for bit (%d pixels differ)", in.what.c_str(), changes);
            } else {
                check(changes > 0, "%s: OCIO processes alpha, as in the released version (%d pixels differ)", in.what.c_str(), changes);
            }
        }
    }
}

void
testConfigError(const std::string& dir)
{
    std::printf("==== 2. The config error stays (#728) ====\n");
    for (const char* id : { "fr.inria.openfx.OCIOColorSpace", "fr.inria.openfx.OCIODisplay", "fr.inria.openfx.OCIOLookTransform",
                            "fr.inria.openfx.OCIOLogConvert", "fr.inria.openfx.OCIONamedTransform" }) {
        // (OCIONamedTransform: v2.ocio, whose first named transform it selects; with v1.ocio, which has none, the
        // error of an empty name would stay anyway)
        const std::string valid = (std::string(id) == "fr.inria.openfx.OCIONamedTransform") ? dir + "/v2.ocio" : std::string(std::getenv("OCIO"));
        Instance in;
        if (!in.load(id)) {
            continue;
        }
        setOverrideString(&in.ctx, kConfigFile, valid);
        if (!in.create()) {
            continue;
        }
        // (OCIOLogConvert falls back to the current config, and says so in a persistent warning; the others give a
        // persistent error)
        const bool warns = (std::string(id) == "fr.inria.openfx.OCIOLogConvert");
        const auto message = [warns]() {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            return warns ? gPersistentWarning : gPersistentError;
        };
        check(message().empty(), "%s: no error with a config that loads (\"%s\")", in.what.c_str(), message().c_str());
        const char* help = nullptr;
        for (const char* h : { "ocioHelp", "ocioHelpLooks", "ocioHelpDisplays" }) {
            if (in.ctx.params.count(h)) {
                help = h;
            }
        }
        check(help != nullptr, in.what + ": has a Help button");
        if (!help) {
            continue;
        }
        // the Help message starts with GenericOCIO::helpHeader(): the config's description on one line (v1.ocio's)
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            gMessages.clear();
        }
        check(ok(instanceChanged(in.p, in.inst, help, kOfxChangeUserEdited)), in.what + ": press Help with a config that loads");
        {
            std::lock_guard<std::mutex> lock(gMessagesMutex);
            const bool header = gMessages.find("OpenColorIO Help\nThe OCIO configuration file can be set using") != std::string::npos;
            const bool description = (valid != std::string(std::getenv("OCIO"))) || (gMessages.find("\nThis OCIO configuration is The config of test-ocio-plugin-base\n") != std::string::npos);
            check(header && description, "%s: the Help message has the header and the config's description (\"%s\")", in.what.c_str(), gMessages.c_str());
        }
        check(ok(in.editString(kConfigFile, dir + "/missing.ocio")), in.what + ": set the OCIO config file to a missing file");
        (void)in.render(); // (the render fails with the error, or the config change set it)
        const std::string error = message();
        check(!error.empty(), "%s: a missing config file gives a persistent message (\"%s\")", in.what.c_str(), error.c_str());
        if (warns) {
            check(error.find("(using the current config)") != std::string::npos, "%s: the warning says that the current config is used (\"%s\")", in.what.c_str(), error.c_str());
        }
        check(ok(instanceChanged(in.p, in.inst, help, kOfxChangeUserEdited)), in.what + ": press Help");
        check(!message().empty(), "%s: after Help, the persistent message stays (\"%s\")", in.what.c_str(), message().c_str());
        check(ok(in.editString(kConfigFile, valid)), in.what + ": set the OCIO config file back");
        check(ok(instanceChanged(in.p, in.inst, help, kOfxChangeUserEdited)), in.what + ": press Help");
        check(message().empty(), "%s: once the config loads, its message is gone (\"%s\")", in.what.c_str(), message().c_str());
    }
}

} // namespace

int
main(int argc,
     char** argv)
{
    if (!std::getenv("OCIO") || (argc != 2)) {
        std::printf("FAIL: usage: ocio_plugin_base_test <tests directory>, with $OCIO set to v1.ocio (see tests/CMakeLists.txt)\n");

        return 1;
    }
    initHost();
    pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, 1);
    gInstanceChangedOnSetValue = 1;
    testAlpha(argv[1]);
    testConfigError(argv[1]);

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
