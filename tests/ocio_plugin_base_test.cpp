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
 * 3. The (un)premult rule (#765): with (Un)premult checked, version 2 of OCIOColorSpace, OCIOCDLTransform,
 *    OCIOFileTransform, OCIOLogConvert, OCIOLookTransform and OCIODisplay, and OCIONamedTransform, use SupportExt's
 *    Reference rule: for each pixel of alpha b, black where b <= 0 (-inf included), op(c / b) * b where 0 < b < 1, op(c)
 *    where b >= 1 (+inf and NaN included), and the source's alpha, bit for bit (OCIODisplay too, whose gain applies to
 *    alpha), op measured on the same instance with (Un)premult off. Version 1 (released) keeps its rule: a NaN alpha
 *    gives a black colour there.
 *
 * The plug-ins are linked directly and driven through the OFX actions by the in-process host of ofx_test_host.h.
 * Usage: ocio_plugin_base_test <tests directory>   ($OCIO: tests/v1.ocio, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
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
    int w = kW; // (the image width)

    // load the plug-in, with a source image of width pixels: those of testAlpha(), or (testPremultRule()) the caller's
    bool load(const char* id,
              int major = -1,
              int width = kW)
    {
        w = width;
        what = std::string(id).substr(std::string(id).rfind('.') + 1) + (major > 0 ? " v" + std::to_string(major) : std::string());
        OfxPlugin* plugin = findPlugin(id, major);
        if (!plugin || (loadAndDescribe(plugin, describe, ctx, kOfxImageEffectContextFilter) != 0)) {
            check(false, what + ": load and describe");

            return false;
        }
        p = plugin;
        inst.delegate = &ctx;
        setInstanceProps(inst, w, kH, 1, kOfxImageEffectContextFilter);
        Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
        Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
        src->connected = true;
        dst->connected = true;
        setupClipImage(src, w, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        setupClipImage(dst, w, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
        float* s = srcPixels();
        for (int x = 0; x < (std::min)(w, kW); ++x) {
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
        std::memset(dstPixels(), 0xff, sizeof(float) * 4 * w * kH); // (NaN with all bits set: not a source value)
        PropSet a = makeRenderInArgs(1., w, kH);

        return p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    }

    // the number of pixels whose output alpha is not the source's, bit for bit
    int alphaChanges()
    {
        int n = 0;
        for (int x = 0; x < w; ++x) {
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

// the alphas of testPremultRule(): b <= 0 (0, -0, -1, -inf), 0 < b < 1, b = 1, b > 1 (1.5, +inf) and NaN (a payload)
std::vector<float>
premultAlphas()
{
    const uint32_t nanBits = 0x7fc54321u;
    float nan;
    std::memcpy(&nan, &nanBits, sizeof(nan));
    const float inf = std::numeric_limits<float>::infinity();

    return { 0.f, -0.f, -1.f, -inf, 0.25f, 0.5f, 1.f, 1.5f, inf, nan };
}

// the factor of the Reference rule for d, the alpha b (1 - b with Invert): 0 where d <= 0, d where 0 < d < 1, 1
// otherwise (NaN included)
float
referenceFactor(float d)
{
    return (d <= 0.f) ? 0.f : ((d < 1.f) ? d : 1.f);
}

// the same value, bit for bit, or NaN on both sides (a signed zero must have the expected sign)
bool
sameFloat(float a,
          float b)
{
    return (std::isnan(a) && std::isnan(b)) || ((a == b) && (std::signbit(a) == std::signbit(b)));
}

// kOfxImageEffectActionIsIdentity at time 1 on the whole image: kOfxStatOK if identity, kOfxStatReplyDefault if not
OfxStatus
isIdentityAction(Instance& in)
{
    PropSet a;
    OfxPropertySetHandle ap = PH(&a);
    pSetDouble(ap, kOfxPropTime, 0, 1.);
    pSetString(ap, kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
    int win[4] = { 0, 0, in.w, kH };
    pSetIntN(ap, kOfxImageEffectPropRenderWindow, 4, win);
    double rs[2] = { 1., 1. };
    pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
    PropSet o;

    return in.p->mainEntry(kOfxImageEffectActionIsIdentity, EH(in.inst), PH(&a), PH(&o));
}

// 3. The (un)premult rule (#765). With (Un)premult checked, version 2 of the six plug-ins of version 1, and
// OCIONamedTransform (never released), use the Reference rule of SupportExt (PremultRuleEnum::ePremultRuleReference):
// for the alpha b of each pixel (d = b, or 1 - b with Invert) and its colour c, the output is black (+0) where
// d <= 0 (-inf included; d a zero of either sign), op(c / d) * d where 0 < d < 1, and op(c) where d >= 1
// (+inf and NaN included), and the alpha is the source's, bit for bit. op is the plug-in's transform, rendered by the
// same instance with (Un)premult off on the colours c / d or c with the alpha b, so the comparison is exact: the same
// bits go to OCIO, and the premult is one float multiplication. OCIODisplay hands alpha to OCIO, whose 4x4 matrix
// makes op NaN where alpha is +inf or NaN (the maintainer keeps OCIO's output, openfx-io#768): a NaN colour is then
// accepted where op is NaN and d >= 1 only, and black is still required where d <= 0. OCIODisplay applies its gain
// (2) to alpha too: the premult multiplies by the source's alpha, not by the one OCIO gave. The plug-ins with the
// reference's invert_unpremult (all but OCIODisplay, whose reference counterpart has no (un)premult) have the Invert
// param in these versions only. At Mix 0.5 the colour is the mix of that output and the source, and the alpha is
// still the source's. An identity transform (OCIOColorSpace from linear to linear, OCIOCDLTransform's default grade)
// is an identity of the plug-in with (Un)premult checked too, as on the reference host, and these versions render it
// as the source, bit for bit. Version 1 (released) keeps its rule (ePremultRuleLegacy): a NaN alpha gives a black
// colour, and it has no Invert param.
void
testPremultRule(const std::string& dir)
{
    std::printf("==== 3. The (un)premult rule (#765) ====\n");
    const std::vector<float> alphas = premultAlphas();
    const int w = (int)alphas.size();
    const float c0[3] = { 0.2f, 0.1f, 0.15f }; // (the stored colour of every pixel, c, is c0 or -c0)
    float c[3] = { c0[0], c0[1], c0[2] };
    const int nanPixel = w - 1;
    // (the pixel of alpha 1.5, where the CDL's power 2, which isn't linear, tells the Reference rule from the Legacy
    // one; for the linear transforms, only the alphas +inf and NaN do)
    const int x15 = (int)(std::find(alphas.begin(), alphas.end(), 1.5f) - alphas.begin());
    for (const char* id : { "fr.inria.openfx.OCIOColorSpace", "fr.inria.openfx.OCIOCDLTransform", "fr.inria.openfx.OCIOFileTransform",
                            "fr.inria.openfx.OCIOLogConvert", "fr.inria.openfx.OCIOLookTransform", "fr.inria.openfx.OCIODisplay",
                            "fr.inria.openfx.OCIONamedTransform" }) {
        const bool named = (std::string(id) == "fr.inria.openfx.OCIONamedTransform");
        const bool display = (std::string(id) == "fr.inria.openfx.OCIODisplay");
        for (int major : { 2, 1 }) {
            if (named && (major == 2)) {
                continue; // (OCIONamedTransform has version 1 only, which no release shipped: the Reference rule)
            }
            const bool reference = (major == 2) || named;
            Instance in;
            if (!in.load(id, major, w)) {
                continue;
            }
            setUp(in, id, dir);
            if (display) {
                setOverrideString(&in.ctx, "view", "Skewed");
                param(in.ctx, "gain").hasOv = true;
                param(in.ctx, "gain").ov.d = { 2. };
            } else if (named) {
                setOverrideString(&in.ctx, kConfigFile, dir + "/v2.ocio");
            }
            setOverrideInt(&in.ctx, "premultSet", 1);
            if (!in.create()) {
                continue;
            }
            const bool hasInvert = in.ctx.params.count("premultInvert") != 0;
            check(hasInvert == (reference && !display), "%s: has the Invert param: %d", in.what.c_str(), (int)hasInvert);
            const bool hasMix = in.ctx.params.count("mix") != 0;
            float* s = in.srcPixels();
            // render the source of colours colour(x) and alphas b with (Un)premult (and its Invert) and Mix; the output
            // pixels, or an empty vector on failure
            const auto renderRow = [&](bool premult, bool invert, double mix, const std::function<float(int, int)>& colour) {
                setOverrideInt(&in.ctx, "premult", premult ? 1 : 0);
                if (hasInvert) {
                    setOverrideInt(&in.ctx, "premultInvert", invert ? 1 : 0);
                }
                if (hasMix) {
                    param(in.ctx, "mix").hasOv = true;
                    param(in.ctx, "mix").ov.d = { mix };
                }
                for (int x = 0; x < w; ++x) {
                    for (int k = 0; k < 3; ++k) {
                        s[4 * x + k] = colour(x, k);
                    }
                    s[4 * x + 3] = alphas[x];
                }
                const OfxStatus st = in.render();
                check(ok(st), "%s: render, (Un)premult %d, Invert %d, Mix %g (status %d, %s)", in.what.c_str(), (int)premult, (int)invert, mix,
                      st, persistentError().c_str());

                return ok(st) ? std::vector<float>(in.dstPixels(), in.dstPixels() + 4 * w) : std::vector<float>();
            };
            const auto stored = [&](int, int k) { return c[k]; };
            if (!reference) {
                const std::vector<float> d = renderRow(true, false, 1., stored);
                if (!d.empty()) {
                    const bool black = (d[4 * nanPixel] == 0.f) && (d[4 * nanPixel + 1] == 0.f) && (d[4 * nanPixel + 2] == 0.f);
                    check(black, "%s: the released rule, a NaN alpha gives a black colour (%g %g %g)", in.what.c_str(),
                          (double)d[4 * nanPixel], (double)d[4 * nanPixel + 1], (double)d[4 * nanPixel + 2]);
                }
            }
            // the colour c0, then -c0: op(-c0) is negative for the linear transforms, so the black where d <= 0 is +0 only
            // by the rule, not by the sign of op (SupportExt took the sign of zero from op before openfx-supportext#492)
            for (const float sign : { 1.f, -1.f }) {
                for (int k = 0; k < 3; ++k) {
                    c[k] = sign * c0[k];
                }
                const std::string what = in.what + ((sign < 0.f) ? ", colour -c0" : "");
                for (const bool invert : { false, true }) {
                    if (!reference || (invert && !hasInvert)) {
                        continue;
                    }
                    const auto factorAt = [&](int x) { return invert ? 1.f - alphas[x] : alphas[x]; };
                    // op: with (Un)premult off, the colours c / d (0 < d < 1) or c (elsewhere), with the alpha b
                    const std::vector<float> op = renderRow(false, false, 1., [&](int x, int k) {
                        const float d = factorAt(x);
                        return ((0.f < d) && (d < 1.f)) ? c[k] / d : c[k];
                    });
                    const std::vector<float> out = renderRow(true, invert, 1., stored);
                    if (op.empty() || out.empty()) {
                        continue;
                    }
                    std::vector<float> expected(4 * w);
                    for (int x = 0; x < w; ++x) {
                        const float f = referenceFactor(factorAt(x));
                        for (int k = 0; k < 3; ++k) {
                            const float o = op[4 * x + k];
                            expected[4 * x + k] = (f == 0.f) ? 0.f : ((f < 1.f) ? o * f : o);
                        }
                        expected[4 * x + 3] = alphas[x];
                        bool same = true;
                        for (int k = 0; k < 4; ++k) {
                            // (black where f is 0 is +0, as on the reference host: black box, cs_invert_unpremult)
                            same = same && ((k == 3) ? (std::memcmp(&out[4 * x + 3], &alphas[x], sizeof(float)) == 0) : sameFloat(out[4 * x + k], expected[4 * x + k]));
                        }
                        check(same, "%s%s, alpha %g: (%g %g %g %g), expected (%g %g %g %g), the alpha bit for bit", what.c_str(),
                              invert ? ", Invert" : "", (double)alphas[x], (double)out[4 * x], (double)out[4 * x + 1],
                              (double)out[4 * x + 2], (double)out[4 * x + 3], (double)expected[4 * x], (double)expected[4 * x + 1], (double)expected[4 * x + 2],
                              (double)expected[4 * x + 3]);
                    }
                    if (!invert) {
                        check(std::fabs(op[4 * x15] - c[0]) > 1e-3f, "%s: the transform changes the colour (red %g -> %g)", what.c_str(),
                              (double)c[0], (double)op[4 * x15]);
                    }
                    if (!invert && hasMix) {
                        // Mix 0.5: the mix of the output at Mix 1 and the source (ofxsMixValue, exact in double for finite
                        // values), and the source's alpha, bit for bit, at every pixel
                        const std::vector<float> mixed = renderRow(true, false, 0.5, stored);
                        for (int x = 0; x < w && !mixed.empty(); ++x) {
                            bool same = std::memcmp(&mixed[4 * x + 3], &alphas[x], sizeof(float)) == 0;
                            for (int k = 0; k < 3; ++k) {
                                const float e = (float)((double)expected[4 * x + k] * 0.5 + (double)c[k] * 0.5);
                                same = same && sameFloat(mixed[4 * x + k], e);
                            }
                            check(same, "%s, Mix 0.5, alpha %g: (%g %g %g %g)", what.c_str(), (double)alphas[x], (double)mixed[4 * x],
                                  (double)mixed[4 * x + 1], (double)mixed[4 * x + 2], (double)mixed[4 * x + 3]);
                        }
                    }
                }
            }
            for (int k = 0; k < 3; ++k) {
                c[k] = c0[k];
            }
            const bool cdl = (std::string(id) == "fr.inria.openfx.OCIOCDLTransform");
            if ((std::string(id) == "fr.inria.openfx.OCIOColorSpace") || cdl) {
                // an identity transform (OCIOColorSpace from linear to linear, which has no processor, or
                // OCIOCDLTransform's default grade, whose processor is a no-op): an identity of the plug-in in both
                // versions, with (Un)premult off or on (and with Invert), as the reference host's OCIOColorSpace
                // (black box, cs_identity_unpremult); in version 2, a host that renders anyway gets the source bit for
                // bit
                if (cdl) {
                    param(in.ctx, "power").ov.d = { 1., 1., 1. }; // (the default grade: setUp() set a power of 2)
                } else {
                    setOverrideString(&in.ctx, "ocioInputSpace", "linear");
                    setOverrideString(&in.ctx, "ocioOutputSpace", "linear");
                }
                for (const bool premult : { false, true }) {
                    for (const bool invert : { false, true }) {
                        if (invert && (!premult || !hasInvert)) {
                            continue;
                        }
                        setOverrideInt(&in.ctx, "premult", premult ? 1 : 0);
                        if (hasInvert) {
                            setOverrideInt(&in.ctx, "premultInvert", invert ? 1 : 0);
                        }
                        if (hasMix) {
                            param(in.ctx, "mix").ov.d = { 1. };
                        }
                        const OfxStatus st = isIdentityAction(in);
                        const char* const what = cdl ? "the default grade" : "from linear to linear";
                        check(st == kOfxStatOK, "%s, %s, (Un)premult %d, Invert %d: an identity (status %d)", in.what.c_str(), what,
                              (int)premult, (int)invert, st);
                        if (!reference) {
                            continue; // (version 1 renders as released)
                        }
                        const std::vector<float> out = renderRow(premult, invert, 1., stored);
                        const bool same = !out.empty() && (std::memcmp(out.data(), s, sizeof(float) * 4 * w) == 0);
                        check(same, "%s, %s, (Un)premult %d, Invert %d: the render is the source, bit for bit", in.what.c_str(), what,
                              (int)premult, (int)invert);
                    }
                }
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
    testPremultRule(argv[1]);

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
