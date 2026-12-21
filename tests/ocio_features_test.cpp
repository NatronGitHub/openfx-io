/*
 * ocio_features_test — the features of the OCIO plug-ins that follow the reference host's OCIO nodes (their public
 * docs, linked from the plug-ins' sources), at their latest major version, with the config tests/ocio_features.ocio
 * (functional; ctest test-ocio-features):
 *
 * 1. OCIODisplay's Saturation: in scene_linear, before the display transform, after the gain, with the config's luma
 *    coefficients (0.25, 0.5, 0.25): the view "Square root" renders sqrt(luma + s * (gain * x - luma)), then the gamma.
 * 2. OCIODisplay's Direction Inverse: the inverse of the forward render (gain, saturation, view and gamma) gives back
 *    the source; with the Luminance channel view, the channel view is applied after the inverse (it can't be undone);
 *    a Gain or a Saturation of 0, which can't be inverted, fails the render.
 * 3. OCIODisplay's Matte overlay channel view: the displayed color tinted red where its alpha is: with h = a / 2,
 *    r (1 - h) + h, g (1 - h), b (1 - h), alpha unchanged (the formula of OCIOOverlayEnum, IOSupport/GenericOCIO.h, in
 *    float: the same values), after the view, the gain and the gamma; an infinite color stays infinite where alpha is
 *    0; an RGB image's alpha is 1; with (Un)premult, the overlay is applied to the unpremultiplied colors.
 * 4. The Working Space of OCIOCDLTransform and OCIOFileTransform: the transform is applied in it, between the
 *    conversions from and back to scene_linear (x2: the grade of x / 2, times 2); a new instance has the role
 *    scene_linear, which applies the transform to the image as it is; and OCIOCDLTransform's Export refuses a grade
 *    in another working space (the .cc format has no colorspace).
 * 5. OCIOLookTransform's Ignore Errors: a look whose file is missing fails the render, unless Ignore Errors is checked:
 *    the image is then only converted from the input to the output colorspace (x1 to x2: halved); a look that is not
 *    in the config still fails.
 * 6. Version 1 of each plug-in (obsolete, kept for old projects) has none of these params, and OCIODisplay's channel
 *    view has no Matte overlay there.
 * 7. (--no-ocio, ctest test-ocio-features-no-ocio, $OCIO unset) The Working Space without a config: a new instance has
 *    the role scene_linear, shown as text (the raw config has no such colorspace, so the menu is hidden), and
 *    OCIOCDLTransform and OCIOFileTransform apply their transform to the image as it is, without an error.
 *
 * The plug-ins are linked directly and driven through the OFX actions by the in-process host of ofx_test_host.h.
 * Usage: ocio_features_test   ($OCIO: tests/ocio_features.ocio, see tests/CMakeLists.txt)
 *        ocio_features_test --no-ocio   ($OCIO unset)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <system_error>
#include <vector>

namespace {

// The tolerance of the renders with a power (OCIODisplay's view and gamma, the CDL's power), relative above 1: OCIO's
// CPU processor computes powers with a fast approximation, whose largest differences here were 2.0e-5 (the CDL) and
// 2.7e-5 (the inverse of the square root and the gamma) on macOS arm64, OpenColorIO 2.6
const double kPowTolerance = 4e-5;

const char* const kDisplay = "fr.inria.openfx.OCIODisplay";
const char* const kCDL = "fr.inria.openfx.OCIOCDLTransform";
const char* const kFile = "fr.inria.openfx.OCIOFileTransform";
const char* const kLook = "fr.inria.openfx.OCIOLookTransform";
// (IOSupport/GenericOCIO.h: the working space is the input colorspace param of GenericOCIO)
const char* const kWorkingSpace = "ocioInputSpace";

constexpr int kW = 8;
constexpr int kH = 1;

// The source, RGBA: positive colors (so that the square root and the CDL power need no clamp), alpha from 0 to 1
std::vector<float>
sourcePixels()
{
    std::vector<float> v((size_t)4 * kW * kH);
    for (int x = 0; x < kW; ++x) {
        float* p = &v[4 * (size_t)x];
        p[0] = 0.05f + 0.11f * x;
        p[1] = 0.8f - 0.09f * x;
        p[2] = 0.3f + 0.05f * ((x * 3) % 7);
        p[3] = (float)x / (kW - 1);
    }

    return v;
}

// The RGB pixels of an RGBA image
std::vector<float>
rgbOf(const std::vector<float>& rgba)
{
    std::vector<float> v;
    for (size_t i = 0; i < rgba.size(); i += 4) {
        v.insert(v.end(), { rgba[i], rgba[i + 1], rgba[i + 2] });
    }

    return v;
}

void
setOverrideDoubles(Effect* ctx, const char* name, std::vector<double> v)
{
    auto it = ctx->params.find(name);
    if (it == ctx->params.end()) {
        check(false, "the plug-in has the param %s", name);

        return;
    }
    it->second.hasOv = true;
    it->second.ov.d = std::move(v);
}

// the value of the string param name of the instance whose descriptor is ctx ("" if it has none)
std::string
stringValue(Effect& ctx, const char* name)
{
    auto it = ctx.params.find(name);

    return (it == ctx.params.end()) ? std::string() : std::string(paramString(&it->second));
}

// The result of a render: its status, the persistent error, and the output pixels
struct Render {
    OfxStatus status = kOfxStatFailed;
    std::string error;
    std::vector<float> px;
};

using SetParams = std::function<void(Effect& ctx)>;
// called after the instance is created (and, with render, after its render): e.g. checks of its params
using AfterCreate = std::function<void(OfxPlugin* p, Effect& ctx, Effect& inst)>;

// A new instance of the plug-in id at major version (-1: its latest), in the filter context, with the params of
// setParams and (Un)premult off, rendering src (packed comps pixels, kW x kH) at time 1
Render
render(const char* id,
       int major,
       const SetParams& setParams,
       const std::vector<float>& src,
       const char* comps = kOfxImageComponentRGBA,
       const AfterCreate& after = {})
{
    Render r;
    OfxPlugin* p = findPlugin(id, major);
    if (!p) {
        check(false, "the plug-in %s (version %d) exists", id, major);

        return r;
    }
    Effect describeEffect, ctx, inst;
    if (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextFilter) != 0) {
        check(false, "%s: load and describe", id);

        return r;
    }
    struct Unload {
        OfxPlugin* p;
        ~Unload() { p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr); }
    } unload { p };
    setOverrideInt(&ctx, "premult", 0);
    setOverrideInt(&ctx, "premultSet", 1);
    setParams(ctx);
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
    Clip* srcClip = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dstClip = ctx.clips[kOfxImageEffectOutputClipName];
    srcClip->connected = true;
    dstClip->connected = true;
    setupClipImage(srcClip, kW, kH, comps, kOfxBitDepthFloat, false);
    setupClipImage(dstClip, kW, kH, comps, kOfxBitDepthFloat, false);
    std::vector<uint8_t> bytes(src.size() * sizeof(float));
    std::memcpy(bytes.data(), src.data(), bytes.size());
    setPackedPixels(srcClip, bytes);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "%s: createInstance", id);

        return r;
    }
    fillUnwritten(reinterpret_cast<float*>(dstClip->buffer.data()), dstClip->buffer.size() / sizeof(float));
    gPersistentError.clear();
    PropSet a = makeRenderInArgs(1., kW, kH);
    r.status = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    r.error = persistentError();
    const std::vector<uint8_t> out = packedPixels(dstClip);
    r.px.assign(out.size() / sizeof(float), 0.f);
    std::memcpy(r.px.data(), out.data(), out.size());
    if (after) {
        after(p, ctx, inst);
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return r;
}

// Every value of the render within tolerance of expected (relative above 1)
void
compare(const char* what, const Render& r, const std::vector<float>& expected, double tolerance)
{
    check(ok(r.status), "%s: renders (status %d, error \"%s\")", what, r.status, r.error.c_str());
    if (!ok(r.status) || (r.px.size() != expected.size())) {
        return;
    }
    double worst = 0.;
    size_t worstIndex = 0;
    for (size_t i = 0; i < expected.size(); ++i) {
        // (equal values match, infinities included)
        double d = (r.px[i] == expected[i]) ? 0. : std::fabs((double)r.px[i] - (double)expected[i]) / (std::max)(1., std::fabs((double)expected[i]));
        if (std::isnan(d)) {
            d = std::numeric_limits<double>::infinity(); // (the first NaN is the worst)
        }
        if (d > worst) {
            worst = d;
            worstIndex = i;
        }
    }
    check(worst <= tolerance, "%s: within %g of the expected values (largest difference %g, value %zu: %g, expected %g)", what,
          tolerance, worst, worstIndex, r.px[worstIndex], expected[worstIndex]);
}

void
displayParams(Effect& ctx, const char* view)
{
    setOverrideString(&ctx, "ocioInputSpace", "x1");
    setOverrideString(&ctx, "display", "monitor");
    setOverrideString(&ctx, "view", view);
}

const double kGain = 2.;
const double kSaturation = 0.5;
const double kGamma = 1.25;
const double kLuma[3] = { 0.25, 0.5, 0.25 }; // (tests/ocio_features.ocio)

// 1. Saturation, with gain and gamma
void
testDisplaySaturation(const std::vector<float>& src)
{
    std::printf("==== 1. OCIODisplay: Saturation ====\n");
    const Render r = render(kDisplay, -1, [](Effect& ctx) {
        displayParams(ctx, "Square root");
        setOverrideDoubles(&ctx, "gain", { kGain });
        setOverrideDoubles(&ctx, "saturation", { kSaturation });
        setOverrideDoubles(&ctx, "gamma", { kGamma });
    }, src);
    std::vector<float> expected(src.size());
    for (size_t i = 0; i < src.size(); i += 4) {
        double c[3];
        for (int k = 0; k < 3; ++k) {
            c[k] = kGain * src[i + k];
        }
        const double luma = kLuma[0] * c[0] + kLuma[1] * c[1] + kLuma[2] * c[2];
        for (int k = 0; k < 3; ++k) {
            expected[i + k] = (float)std::pow(luma + kSaturation * (c[k] - luma), 0.5 / kGamma);
        }
        // (the gain and the gamma apply to alpha too, the view doesn't)
        expected[i + 3] = (float)std::pow(kGain * src[i + 3], 1. / kGamma);
    }
    compare("gain 2, saturation 0.5, gamma 1.25, view Square root", r, expected, kPowTolerance);
}

// 2. Direction Inverse: the forward render inverted, then with the Luminance channel view
void
testDisplayInverse(const std::vector<float>& src)
{
    std::printf("==== 2. OCIODisplay: Direction Inverse ====\n");
    const SetParams params = [](Effect& ctx) {
        displayParams(ctx, "Square root");
        setOverrideDoubles(&ctx, "gain", { kGain });
        setOverrideDoubles(&ctx, "saturation", { kSaturation });
        setOverrideDoubles(&ctx, "gamma", { kGamma });
    };
    const Render forward = render(kDisplay, -1, params, src);
    check(ok(forward.status), "the forward render (status %d)", forward.status);
    if (!ok(forward.status)) {
        return;
    }
    const Render inverse = render(kDisplay, -1, [&params](Effect& ctx) {
        params(ctx);
        setOverrideInt(&ctx, "direction", 1);
    }, forward.px);
    compare("the inverse of the forward render is the source", inverse, src, kPowTolerance);
    // (the channel view after the inverse: the luma of the source in red, green and blue)
    const Render luminance = render(kDisplay, -1, [&params](Effect& ctx) {
        params(ctx);
        setOverrideInt(&ctx, "direction", 1);
        setOverrideInt(&ctx, "channelSelector", 5); // Luminance
    }, forward.px);
    std::vector<float> expected = src;
    for (size_t i = 0; i < src.size(); i += 4) {
        const float luma = (float)(kLuma[0] * src[i] + kLuma[1] * src[i + 1] + kLuma[2] * src[i + 2]);
        expected[i] = expected[i + 1] = expected[i + 2] = luma;
        expected[i + 3] = luminance.px.empty() ? 0.f : luminance.px[i + 3]; // (alpha: the matrix's, not checked)
    }
    compare("inverse, then the Luminance channel view", luminance, expected, kPowTolerance);
    // (a Gain or a Saturation of 0 is a singular matrix)
    for (const char* singular : { "gain", "saturation" }) {
        const Render r = render(kDisplay, -1, [&params, singular](Effect& ctx) {
            params(ctx);
            setOverrideInt(&ctx, "direction", 1);
            setOverrideDoubles(&ctx, singular, { 0. });
        }, forward.px);
        check(!ok(r.status) && !r.error.empty(), "inverse with a %s of 0 fails the render (status %d, error \"%s\")", singular, r.status,
              r.error.c_str());
    }
}

// The Matte overlay of the pixels (OCIOOverlayEnum, IOSupport/GenericOCIO.h), in float
std::vector<float>
matteOverlay(const std::vector<float>& px, size_t components)
{
    std::vector<float> v = px;
    for (size_t i = 0; i < v.size(); i += components) {
        const float h = 0.5f * ((components == 4) ? v[i + 3] : 1.f);
        v[i] = v[i] * (1.f - h) + h;
        v[i + 1] = v[i + 1] * (1.f - h);
        v[i + 2] = v[i + 2] * (1.f - h);
    }

    return v;
}

// 3. The Matte overlay channel view, RGBA and RGB, after the view, the gain and the gamma, and with (Un)premult
void
testDisplayMatteOverlay(const std::vector<float>& src)
{
    std::printf("==== 3. OCIODisplay: the Matte overlay channel view ====\n");
    const SetParams params = [](Effect& ctx) {
        displayParams(ctx, "Plain");
        setOverrideInt(&ctx, "channelSelector", 6); // Matte overlay
    };
    // (an infinite red and green where alpha is 0, the first pixel: unchanged)
    std::vector<float> withInf = src;
    withInf[0] = withInf[1] = std::numeric_limits<float>::infinity();
    compare("RGBA, an infinite color at alpha 0", render(kDisplay, -1, params, withInf), matteOverlay(withInf, 4), 0.);
    const std::vector<float> rgb = rgbOf(src);
    compare("RGB (alpha 1)", render(kDisplay, -1, params, rgb, kOfxImageComponentRGB), matteOverlay(rgb, 3), 0.);

    // after the view, the gain and the gamma (on the displayed color and alpha)
    std::vector<float> displayed(src.size());
    for (size_t i = 0; i < src.size(); i += 4) {
        for (int k = 0; k < 3; ++k) {
            displayed[i + k] = (float)std::pow(kGain * src[i + k], 0.5 / kGamma);
        }
        displayed[i + 3] = (float)std::pow(kGain * src[i + 3], 1. / kGamma);
    }
    compare("RGBA, view Square root, gain 2, gamma 1.25", render(kDisplay, -1, [](Effect& ctx) {
        displayParams(ctx, "Square root");
        setOverrideInt(&ctx, "channelSelector", 6); // Matte overlay
        setOverrideDoubles(&ctx, "gain", { kGain });
        setOverrideDoubles(&ctx, "gamma", { kGamma });
    }, src), matteOverlay(displayed, 4), kPowTolerance);

    // (Un)premult: the overlay of the unpremultiplied color c / a, premultiplied: c (1 - h) + a h in red, c (1 - h) in
    // green and blue
    std::vector<float> premultiplied = src;
    for (size_t i = 0; i < src.size(); i += 4) {
        for (int k = 0; k < 3; ++k) {
            premultiplied[i + k] = src[i + k] * src[i + 3];
        }
    }
    std::vector<float> expected = premultiplied;
    for (size_t i = 0; i < src.size(); i += 4) {
        const float a = premultiplied[i + 3];
        const float h = 0.5f * a;
        expected[i] = premultiplied[i] * (1.f - h) + a * h;
        expected[i + 1] = premultiplied[i + 1] * (1.f - h);
        expected[i + 2] = premultiplied[i + 2] * (1.f - h);
    }
    compare("RGBA, (Un)premult on a premultiplied image: the overlay of the unpremultiplied colors", render(kDisplay, -1, [&params](Effect& ctx) {
        params(ctx);
        setOverrideInt(&ctx, "premult", 1);
    }, premultiplied), expected, 1e-6);
}

const double kSlope[3] = { 1.5, 1., 0.5 };
const double kOffset[3] = { 0.1, 0., 0.05 };
const double kPower[3] = { 2., 1., 0.8 };

// the CDL grade of the cases (slope, offset, power; saturation 1) of x, in the working space x2 if inX2
std::vector<float>
graded(const std::vector<float>& src, bool inX2)
{
    std::vector<float> v = src;
    const double scale = inX2 ? 0.5 : 1.; // (scene_linear to x2 halves)
    for (size_t i = 0; i < v.size(); i += 4) {
        for (int k = 0; k < 3; ++k) {
            v[i + k] = (float)(std::pow(src[i + k] * scale * kSlope[k] + kOffset[k], kPower[k]) / scale);
        }
    }

    return v;
}

void
setGrade(Effect& ctx)
{
    setOverrideDoubles(&ctx, "slope", { kSlope[0], kSlope[1], kSlope[2] });
    setOverrideDoubles(&ctx, "offset", { kOffset[0], kOffset[1], kOffset[2] });
    setOverrideDoubles(&ctx, "power", { kPower[0], kPower[1], kPower[2] });
}

// A ColorCorrection file (.cc) of the grade
void
writeGradeCC(const std::string& filename)
{
    std::ofstream f(filename);
    f << "<ColorCorrection id=\"grade\">\n  <SOPNode>\n    <Slope>" << kSlope[0] << " " << kSlope[1] << " " << kSlope[2]
      << "</Slope>\n    <Offset>" << kOffset[0] << " " << kOffset[1] << " " << kOffset[2] << "</Offset>\n    <Power>"
      << kPower[0] << " " << kPower[1] << " " << kPower[2] << "</Power>\n  </SOPNode>\n  <SatNode>\n    <Saturation>1</Saturation>\n"
      << "  </SatNode>\n</ColorCorrection>\n";
}

// 4. The working space of OCIOCDLTransform and OCIOFileTransform
void
testWorkingSpace(const std::vector<float>& src, const std::filesystem::path& dir)
{
    std::printf("==== 4. The Working Space of OCIOCDLTransform and OCIOFileTransform ====\n");
    // (the CDL keeps alpha: version 2)
    compare("OCIOCDLTransform, working space x2", render(kCDL, -1, [](Effect& ctx) {
        setGrade(ctx);
        setOverrideString(&ctx, kWorkingSpace, "x2");
    }, src), graded(src, true), kPowTolerance);
    compare("OCIOCDLTransform, a new instance (scene_linear)", render(kCDL, -1, setGrade, src, kOfxImageComponentRGBA,
                                                                     [](OfxPlugin*, Effect& ctx, Effect&) {
                                                                         const std::string ws = stringValue(ctx, kWorkingSpace);
                                                                         check(ws == "scene_linear", "the working space of a new instance is the role scene_linear (\"%s\")", ws.c_str());
                                                                     }),
            graded(src, false), kPowTolerance);

    const std::string cc = (dir / "grade.cc").generic_string();
    writeGradeCC(cc);
    compare("OCIOFileTransform, working space x2", render(kFile, -1, [&cc](Effect& ctx) {
        setOverrideString(&ctx, "file", cc);
        setOverrideString(&ctx, kWorkingSpace, "x2");
    }, src), graded(src, true), kPowTolerance);
    compare("OCIOFileTransform, a new instance (scene_linear)", render(kFile, -1, [&cc](Effect& ctx) {
        setOverrideString(&ctx, "file", cc);
    }, src), graded(src, false), kPowTolerance);
    const Render unknown = render(kFile, -1, [&cc](Effect& ctx) {
        setOverrideString(&ctx, "file", cc);
        setOverrideString(&ctx, kWorkingSpace, "nosuchspace");
    }, src);
    check(!ok(unknown.status) && !unknown.error.empty(), "OCIOFileTransform, an unknown working space fails the render (status %d, error \"%s\")",
          unknown.status, unknown.error.c_str());

    // Export: refused in another working space, written in scene_linear
    for (const bool inX2 : { true, false }) {
        const std::string exported = (dir / (inX2 ? "export_x2.cc" : "export.cc")).generic_string();
        render(kCDL, -1, [inX2](Effect& ctx) {
            setGrade(ctx);
            if (inX2) {
                setOverrideString(&ctx, kWorkingSpace, "x2");
            }
        }, src, kOfxImageComponentRGBA, [&exported, inX2](OfxPlugin* p, Effect& ctx, Effect& inst) {
            gMessages.clear();
            setOverrideString(&ctx, "export", exported);
            const OfxStatus st = instanceChanged(p, inst, "export");
            std::error_code ec;
            const bool written = std::filesystem::exists(exported, ec);
            if (inX2) {
                check(ok(st) && !written && (gMessages.find("working space") != std::string::npos),
                      "OCIOCDLTransform: Export refuses a grade in the working space x2 (status %d, file %s, messages \"%s\")", st,
                      written ? "written" : "not written", gMessages.c_str());
            } else {
                check(ok(st) && written, "OCIOCDLTransform: Export writes a grade in scene_linear (status %d, messages \"%s\")", st,
                      gMessages.c_str());
            }
        });
    }
}

// 5. OCIOLookTransform's Ignore Errors
void
testIgnoreErrors(const std::vector<float>& src)
{
    std::printf("==== 5. OCIOLookTransform: Ignore Errors ====\n");
    const auto lookParams = [](const char* look, bool ignoreErrors, int direction) {
        return [=](Effect& ctx) {
            setOverrideString(&ctx, "ocioInputSpace", "x1");
            setOverrideString(&ctx, "ocioOutputSpace", "x2");
            setOverrideInt(&ctx, "singleLook", 0);
            setOverrideString(&ctx, "lookCombination", look);
            setOverrideInt(&ctx, "ignoreErrors", ignoreErrors ? 1 : 0);
            setOverrideInt(&ctx, "direction", direction);
        };
    };
    // (the look keeps alpha: version 2)
    std::vector<float> halved = src;
    std::vector<float> doubledHalved = src; // (the look "double", x1 to x2: unchanged)
    for (size_t i = 0; i < src.size(); i += 4) {
        for (int k = 0; k < 3; ++k) {
            halved[i + k] = 0.5f * src[i + k];
        }
    }
    const Render missing = render(kLook, -1, lookParams("missinglook", false, 0), src);
    check(!ok(missing.status) && !missing.error.empty(), "a look whose file is missing fails the render (status %d, error \"%s\")",
          missing.status, missing.error.c_str());
    compare("a look whose file is missing, Ignore Errors: the colorspace conversion", render(kLook, -1, lookParams("missinglook", true, 0), src),
            halved, 1e-6);
    compare("the same, inverse: the colorspace conversion, from the input to the output", render(kLook, -1, lookParams("missinglook", true, 1), src),
            halved, 1e-6);
    compare("a look that exists, Ignore Errors: the look", render(kLook, -1, lookParams("double", true, 0), src), doubledHalved, 1e-6);
    const Render unknown = render(kLook, -1, lookParams("nosuchlook", true, 0), src);
    check(!ok(unknown.status) && !unknown.error.empty(), "a look that is not in the config, Ignore Errors: still fails the render (status %d, error \"%s\")",
          unknown.status, unknown.error.c_str());
}

// the number of options of the choice param name of ctx (-1 if it has none)
int
optionCount(Effect& ctx, const char* name)
{
    auto it = ctx.params.find(name);
    if (it == ctx.params.end()) {
        return -1;
    }
    int n = 0;
    pGetDimension(PH(it->second.props), kOfxParamPropChoiceOption, &n);

    return n;
}

// 6. Version 1 has none of these params
void
testVersion1()
{
    std::printf("==== 6. Version 1 has none of the new params ====\n");
    const struct {
        const char* id;
        std::vector<const char*> params;
    } cases[] = {
        { kDisplay, { "saturation", "direction" } },
        { kCDL, { kWorkingSpace } },
        { kFile, { kWorkingSpace } },
        { kLook, { "ignoreErrors" } },
    };
    for (const auto& c : cases) {
        for (const int major : { 1, 2 }) {
            OfxPlugin* p = findPlugin(c.id, major);
            Effect describeEffect, ctx;
            if (!p || (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextFilter) != 0)) {
                check(false, "%s version %d: load and describe", c.id, major);
                continue;
            }
            for (const char* name : c.params) {
                const bool has = ctx.params.count(name) != 0;
                check(has == (major == 2), "%s version %d %s the param %s", c.id, major, has ? "has" : "doesn't have", name);
            }
            if (!std::strcmp(c.id, kDisplay)) {
                const int n = optionCount(ctx, "channelSelector");
                check(n == ((major == 2) ? 7 : 6), "%s version %d: %d channel views", c.id, major, n);
            }
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }
}

// is the param name of ctx secret (kOfxParamPropSecret, which the instance sets on the descriptor's param)?
bool
isSecret(Effect& ctx, const char* name)
{
    auto it = ctx.params.find(name);
    if (it == ctx.params.end()) {
        return false;
    }
    int v = 0;
    pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &v);

    return v != 0;
}

// 7. The Working Space without $OCIO
void
testNoConfig(const std::vector<float>& src, const std::filesystem::path& dir)
{
    std::printf("==== 7. The Working Space without $OCIO ====\n");
    const AfterCreate checkParams = [](OfxPlugin*, Effect& ctx, Effect&) {
        const std::string ws = stringValue(ctx, kWorkingSpace);
        check(ws == "scene_linear", "the working space of a new instance is the role scene_linear (\"%s\")", ws.c_str());
        check(!isSecret(ctx, kWorkingSpace) && isSecret(ctx, "ocioInputSpaceIndex"),
              "the working space is shown as text, and its menu is hidden (text %s, menu %s)", isSecret(ctx, kWorkingSpace) ? "hidden" : "shown",
              isSecret(ctx, "ocioInputSpaceIndex") ? "hidden" : "shown");
    };
    const Render cdl = render(kCDL, -1, setGrade, src, kOfxImageComponentRGBA, checkParams);
    check(cdl.error.empty(), "OCIOCDLTransform: no error (\"%s\")", cdl.error.c_str());
    compare("OCIOCDLTransform, a new instance: the grade", cdl, graded(src, false), kPowTolerance);
    const std::string cc = (dir / "grade.cc").generic_string();
    writeGradeCC(cc);
    const Render file = render(kFile, -1, [&cc](Effect& ctx) { setOverrideString(&ctx, "file", cc); }, src, kOfxImageComponentRGBA, checkParams);
    check(file.error.empty(), "OCIOFileTransform: no error (\"%s\")", file.error.c_str());
    compare("OCIOFileTransform, a new instance: the grade of the file", file, graded(src, false), kPowTolerance);
}

} // namespace

int
main(int argc, char** argv)
{
    const bool noOCIO = (argc > 1) && !std::strcmp(argv[1], "--no-ocio");
    if (noOCIO ? (std::getenv("OCIO") != nullptr) : (std::getenv("OCIO") == nullptr)) {
        std::printf("FAIL: $OCIO is %s (see tests/CMakeLists.txt)\n", noOCIO ? "set" : "not set");

        return 1;
    }
    initHost();
    // a new scratch directory in the temporary directory, for the CDL files
    std::error_code ec;
    std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
    if (ec) {
        dir = ".";
    }
    dir /= "ocio_features_test." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if (!std::filesystem::create_directory(dir, ec) || ec) {
        std::printf("FAIL: cannot create directory %s\n", dir.string().c_str());

        return 1;
    }
    const std::vector<float> src = sourcePixels();
    if (noOCIO) {
        testNoConfig(src, dir);
    } else {
        testDisplaySaturation(src);
        testDisplayInverse(src);
        testDisplayMatteOverlay(src);
        testWorkingSpace(src, dir);
        testIgnoreErrors(src);
        testVersion1();
    }
    std::filesystem::remove_all(dir, ec);

    std::printf("\n%s (%d failure%s)\n", gFailures ? "FAILED" : "ALL PASSED", gFailures, gFailures == 1 ? "" : "s");

    return gFailures ? 1 : 0;
}
