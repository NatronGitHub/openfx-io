/*
 * oiio_edge_test — OIIOResize and OIIOText (OIIO/OIIOResize.cpp, OIIO/OIIOText.cpp) with degenerate inputs, DIRECTLY LINKED with the OFX C++
 * Support library and driven by the in-process host of ofx_test_host.h, in the Filter context:
 *
 *  - render an empty source image (0x0) into a 32x32 output, with the "default" filter: it must not crash (it
 *    segfaulted in ImageBufAlgo::resize()), and the output must be black.
 *  - the filtered resize, down (lanczos3) and up (blackman-harris), a regression check: the output keeps its reference
 *    checksums, measured with the Filter2D* form of ImageBufAlgo::resize() (OpenImageIO 3 builds use its form with
 *    keyword arguments, which must give the same image).
 *  - getRegionOfDefinition, type Size with Preserve PAR, for a source RoD of +-DBL_MAX or +-inf: the coordinates of
 *    the source are clamped to +-5e289, so that the sizes and ratios are finite (inf / inf gave NaN, converted to int),
 *    and the RoD is the expected one; a size above INT_MAX (an infinite x and y 0..3e9) gives the same RoD as before.
 *  - the source clip changes (changedClip) with an infinite RoD (kOfxFlagInfinite*): the Size param is set to the
 *    size of the RoD clamped to the range of int (the subtraction overflowed int).
 *  - OIIOText with a position of +-DBL_MAX or 1e12: the text position is clamped before its conversion to int, and the
 *    text is out of the image: the output is the source.
 *  - OIIOText with a font that doesn't exist: ImageBufAlgo::render_text() fails, and so must the render
 *    (kOfxStatFailed, with an error message about the font); it succeeded, passing the source through without the
 *    text (#295).
 *  - OIIOResize: the user sets the output Type, Size or Format before the Source is first connected; connecting it then
 *    keeps them (it replaced them with the source's, #523), and sets the Size from the Source without such an edit.
 *  - OIIOResize: the first connection of a Source of a format's size in pixels and PAR selects that format, square_2K (the
 *    last one) and the formats whose PAR is not 1 included (they gave Type Size).
 *  - OIIOResize, a Format whose pixel aspect ratio is not the host's, in a host with and without multiple clip PARs: the
 *    output's PAR is the format's, or stays the host's, and the image has the size of the format in pixels in both.
 *  - OIIOResize, Type Size with a Source whose pixel aspect ratio is not 1: the Size is in pixels in version 3, and in
 *    canonical units in version 2, which Natron 2.5.0 has.
 *  - OIIOResize and OIIOText with images they can't render (depths that differ or are not supported, a render window
 *    out of the output image): the render fails with kOfxStatFailed, the only failure code the OFX spec lists for it,
 *    and an error message (#494: kOfxStatErrImageFormat, ErrUnsupported, ErrFormat or ErrValue, and no message).
 *    OIIOText also with a reversed render window (x1 > x2 or y1 > y2) whose ends are in the image (#545).
 *
 * OIIOText needs one of OpenImageIO's default fonts (DroidSans, cour, Courier New or FreeMono), or a directory with
 * one of them in $OPENIMAGEIO_FONTS.
 *
 * Build it with -fsanitize=undefined,float-cast-overflow to check the conversions (see tests/README.md).
 *
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

// An OIIOResize instance in the Filter context
struct Resize {
    OfxPlugin* p;
    Effect ctx;
    Effect inst;
    bool created = false;

    explicit Resize(OfxPlugin* plugin)
        : p(plugin)
    {
        PropSet inArgs;
        pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
        if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
            return;
        }
        inst.delegate = &ctx;
        setInstanceProps(inst, 64, 64, 1, kOfxImageEffectContextFilter);
        created = ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr));
    }

    ~Resize()
    {
        if (created) {
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
    }

    Clip* src() { return ctx.clips[kOfxImageEffectSimpleSourceClipName]; }
    Clip* dst() { return ctx.clips[kOfxImageEffectOutputClipName]; }

    void setSrcRoD(double x1, double y1, double x2, double y2)
    {
        double rod[4] = { x1, y1, x2, y2 };
        pSetDoubleN(PH(&src()->props), kOfxImageEffectPropRegionOfDefinition, 4, rod);
    }
};

// An empty source image (0x0) resized to 32x32 with the default filter: a black output, and a render window that is
// the bottom half of the image leaves the rest untouched (OpenImageIO 2.4 segfaulted in ImageBufAlgo::resize(),
// e0d3b3da; 2.4 is still built against, on Ubuntu 24.04)
void
testEmptySource(OfxPlugin* p)
{
    std::printf("==== render an empty source image with the default filter ====\n");
    Resize r(p);
    if (!r.created) {
        check(false, "CreateInstance");

        return;
    }
    const int w = 32, h = 32;
    Clip* src = r.src();
    Clip* dst = r.dst();
    src->connected = true;
    dst->connected = true;
    setupClipImage(src, 0, 0, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(dst, w, h, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    float* d = reinterpret_cast<float*>(dst->buffer.data());
    for (int i = 0; i < w * h * 4; ++i) {
        d[i] = 0.5f; // not black
    }
    setOverrideInt(&r.ctx, "type", 1); // Size
    r.ctx.params["size"].hasOv = true;
    r.ctx.params["size"].ov.i = { w, h };
    gPersistentError.clear();
    PropSet a = makeRenderInArgs(1., w, h);
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(r.inst), PH(&a), nullptr);
    int notBlack = 0;
    for (int i = 0; i < w * h * 4; ++i) {
        notBlack += (d[i] != 0.f) ? 1 : 0;
    }
    check(ok(st) && notBlack == 0, "render = %d, the output is black (%d values are not)%s%s", st, notBlack,
          gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());

    // a render window that is the bottom half of the image: only the render window is written
    for (int i = 0; i < w * h * 4; ++i) {
        d[i] = 0.5f;
    }
    PropSet a2 = makeRenderInArgs(1., w, h);
    int win[4] = { 0, 0, w, h / 2 };
    pSetIntN(PH(&a2), kOfxImageEffectPropRenderWindow, 4, win);
    st = p->mainEntry(kOfxImageEffectActionRender, EH(r.inst), PH(&a2), nullptr);
    int wrong = 0;
    for (int y = 0; y < h; ++y) {
        for (int i = 0; i < w * 4; ++i) {
            wrong += (d[y * w * 4 + i] != ((y < h / 2) ? 0.f : 0.5f)) ? 1 : 0;
        }
    }
    check(ok(st) && wrong == 0, "render window 0,0,%d,%d: render = %d, black in the window, untouched out of it (%d wrong)", w, h / 2, st, wrong);
}

// The filtered resize (ImageBufAlgo::resize() with the Filter2D that OIIOResize builds, also through the KWArgs
// "filterptr" form on OpenImageIO >= 3.0): a 16x16 source with a non-constant pattern, downscaled to 8x8 (the default
// filter is then lanczos3) and upscaled to 32x32 (blackman-harris). The output must be the one of the reference
// checksums, measured with the Filter2D* form (OpenImageIO 3.1.17), to 1e-5 relative.
void
testFilteredOutput(OfxPlugin* p)
{
    const struct {
        int size;
        double sum, weighted; // the reference checksums
        const char* label;
    } cases[] = {
        { 8, 125.350821, 499.571703, "16x16 to 8x8, default filter (lanczos3)" },
        { 32, 1994.08989, 7974.85042, "16x16 to 32x32, default filter (blackman-harris)" },
    };
    for (const auto& c : cases) {
        std::printf("==== the filtered resize: %s ====\n", c.label);
        Resize r(p);
        if (!r.created) {
            check(false, "CreateInstance");

            return;
        }
        const int sw = 16, sh = 16, w = c.size, h = c.size;
        Clip* src = r.src();
        Clip* dst = r.dst();
        src->connected = true;
        dst->connected = true;
        setupClipImage(src, sw, sh, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        float* s = reinterpret_cast<float*>(src->buffer.data());
        for (int y = 0; y < sh; ++y) {
            for (int x = 0; x < sw; ++x) {
                for (int k = 0; k < 4; ++k) {
                    s[4 * (y * sw + x) + k] = float((x * 7 + y * 3 + k * 5) % 11) / 10.f;
                }
            }
        }
        setupClipImage(dst, w, h, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        setOverrideInt(&r.ctx, "type", 1); // Size
        r.ctx.params["size"].hasOv = true;
        r.ctx.params["size"].ov.i = { w, h };
        gPersistentError.clear();
        PropSet a = makeRenderInArgs(1., w, h);
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(r.inst), PH(&a), nullptr);
        const float* d = reinterpret_cast<const float*>(dst->buffer.data());
        double sum = 0., weighted = 0.;
        for (int i = 0; i < w * h * 4; ++i) {
            sum += d[i];
            weighted += d[i] * (1 + i % 7);
        }
        std::printf("  checksums %.9g %.9g\n", sum, weighted);
        const auto within = [](double v, double ref) { return std::fabs(v - ref) <= 1e-5 * std::fabs(ref); };
        check(ok(st) && gPersistentError.empty() && within(sum, c.sum) && within(weighted, c.weighted),
              "render = %d, checksums %.9g %.9g (expected %.9g %.9g)%s%s", st, sum, weighted, c.sum, c.weighted,
              gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
    }
}

// An empty output image (and render window), from a non-empty or an empty source: nothing is rendered, and the render
// succeeds (with a 16x16 source, a stack overflow in ImageBufAlgo::resize(), with roi.xbegin = INT_MIN, 820a7c2d; with
// an empty source, the case of testEmptySource(), e0d3b3da)
void
testEmptyOutput(OfxPlugin* p)
{
    const struct {
        int size; // of the source (square)
        int filter; // -1: the default
        const char* label;
    } cases[] = { { 16, -1, "a 16x16 source, default filter" }, { 16, 0, "a 16x16 source, filter 0 (impulse)" }, { 0, -1, "an empty source, default filter" } };
    for (const auto& c : cases) {
        std::printf("==== render %s into an empty output image ====\n", c.label);
        Resize r(p);
        if (!r.created) {
            check(false, "CreateInstance");

            return;
        }
        Clip* src = r.src();
        Clip* dst = r.dst();
        src->connected = true;
        dst->connected = true;
        setupClipImage(src, c.size, c.size, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        float* s = reinterpret_cast<float*>(src->buffer.data());
        for (int i = 0; i < c.size * c.size * 4; ++i) {
            s[i] = 0.5f;
        }
        setupClipImage(dst, 0, 0, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        if (c.filter >= 0) {
            setOverrideInt(&r.ctx, "filter", c.filter);
        }
        gPersistentError.clear();
        PropSet a = makeRenderInArgs(1., 0, 0);
        OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(r.inst), PH(&a), nullptr);
        check(ok(st) && gPersistentError.empty(), "render = %d%s%s", st, gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
    }
}

// Images that OIIOResize can't render (#494): source and output of different depths, and an output in half float
// (not a supported depth), with and without a source. The render must fail with kOfxStatFailed, the code the OFX spec
// lists for "something wrong, but no error code appropriate, plugin to post message" (ofxImageEffect.h,
// kOfxImageEffectActionRender), and an error message: it failed with kOfxStatErrImageFormat or kOfxStatErrUnsupported,
// which the spec doesn't list for render, and no message.
void
testResizeBadImages(OfxPlugin* p)
{
    std::printf("==== OIIOResize, images it can't render: kOfxStatFailed and a message (#494) ====\n");
    const struct {
        const char* srcDepth; // nullptr: no source
        const char* dstDepth;
        const char* label;
    } cases[] = {
        { kOfxBitDepthFloat, kOfxBitDepthByte, "float source, 8-bit output" },
        { kOfxBitDepthHalf, kOfxBitDepthHalf, "half float source and output" },
        { nullptr, kOfxBitDepthHalf, "no source, half float output" },
    };
    for (const auto& c : cases) {
        Resize r(p);
        if (!r.created) {
            check(false, "CreateInstance");

            return;
        }
        const int w = 8, h = 8;
        r.src()->connected = (c.srcDepth != nullptr);
        r.dst()->connected = true;
        if (c.srcDepth) {
            setupClipImage(r.src(), w, h, kOfxImageComponentRGBA, c.srcDepth, false);
        } else {
            r.src()->noImage = true;
        }
        setupClipImage(r.dst(), w, h, kOfxImageComponentRGBA, c.dstDepth, false);
        gPersistentError.clear();
        PropSet a = makeRenderInArgs(1., w, h);
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(r.inst), PH(&a), nullptr);
        check(st == kOfxStatFailed && !gPersistentError.empty(), "%s: render = %d (expected %d, kOfxStatFailed), error: \"%s\"",
              c.label, st, kOfxStatFailed, gPersistentError.c_str());
    }
}

// Type Size with Preserve PAR, for a source RoD of +-DBL_MAX or +-inf (#183, 56a88295): the source coordinates are
// clamped to +-5e289, so that the sizes and ratios are finite (inf / inf gave NaN, converted to int: undefined
// behaviour, which a UBSan build reports), and the RoD is the expected one
void
testPreserveParHugeRoD(OfxPlugin* p)
{
    std::printf("==== getRegionOfDefinition, Size with Preserve PAR, source RoD +-DBL_MAX ====\n");
    const struct {
        double x1, y1, x2, y2;
        double w, h; // the expected size of the RoD
        const char* label;
    } cases[] = {
        // the coordinates are clamped to +-5e289: a square, 100 x 100
        { -DBL_MAX, -DBL_MAX, DBL_MAX, DBL_MAX, 100., 100., "+-DBL_MAX" },
        { -HUGE_VAL, -HUGE_VAL, HUGE_VAL, HUGE_VAL, 100., 100., "+-inf" }, // inf - inf would be NaN
        // 5e289 x 10 into 100 x 100: 100 x (10 * 100 / 5e289), 0 once converted to int
        { 0., 0., DBL_MAX, 10., 100., 0., "0,0,DBL_MAX,10" },
        // an infinite x (kOfxFlagInfinite*) and a finite y above INT_MAX: 100 x (3e9 * 100 / 2^32) = 100 x 69, as on master
        { (double)kOfxFlagInfiniteMin, 0., (double)kOfxFlagInfiniteMax, 3e9, 100., 69., "infinite x, y 0..3e9" },
        { 0., 0., 10., DBL_MAX, 0., 100., "0,0,10,DBL_MAX" },
        { 0., 0., 200., 100., 100., 50., "0,0,200,100" },
    };
    for (const auto& c : cases) {
        Resize r(p);
        if (!r.created) {
            check(false, "CreateInstance");

            return;
        }
        r.src()->connected = true;
        setupClipImage(r.src(), 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        r.setSrcRoD(c.x1, c.y1, c.x2, c.y2);
        setOverrideInt(&r.ctx, "type", 1); // Size
        setOverrideInt(&r.ctx, "preservePAR", 1);
        r.ctx.params["size"].hasOv = true;
        r.ctx.params["size"].ov.i = { 100, 100 };
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
        double rs[2] = { 1., 1. };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        PropSet o;
        OfxStatus st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(r.inst), PH(&a), PH(&o));
        double rod[4] = { -1., -1., -1., -1. };
        pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
        check(st == kOfxStatOK && rod[0] == 0. && rod[1] == 0. && rod[2] == c.w && rod[3] == c.h,
              "%s: status %d, RoD %g,%g,%g,%g (expected 0,0,%g,%g)", c.label, st, rod[0], rod[1], rod[2], rod[3], c.w, c.h);
    }
}

// changedClip with an infinite source RoD (kOfxFlagInfinite*, #183): the Size param is set to the size of the RoD
// clamped to the range of int (the subtraction overflowed int)
void
testChangedClipInfiniteRoD(OfxPlugin* p)
{
    std::printf("==== changedClip, infinite source RoD: the Size param is clamped ====\n");
    Resize r(p);
    if (!r.created) {
        check(false, "CreateInstance");

        return;
    }
    r.src()->connected = true;
    setupClipImage(r.src(), 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    r.setSrcRoD(kOfxFlagInfiniteMin, kOfxFlagInfiniteMin, kOfxFlagInfiniteMax, kOfxFlagInfiniteMax);
    OfxStatus st = instanceChanged(p, r.inst, kOfxImageEffectSimpleSourceClipName, kOfxChangeUserEdited, kOfxTypeClip);
    const ParamRec& size = r.ctx.params["size"];
    const int w = size.ov.i.size() > 0 ? size.ov.i[0] : -1;
    const int h = size.ov.i.size() > 1 ? size.ov.i[1] : -1;
    check(ok(st) && w == INT_MAX && h == INT_MAX, "status %d, size %d x %d (expected %d x %d)", st, w, h, INT_MAX, INT_MAX);
}

// #523: the user sets the output Type, Size or Format before the Source is first connected (a user edit of the param);
// connecting the Source then keeps them: it replaced them with the source's size (or a format of that size). The
// Source is 8x8, which no format has (Type Size, size 8x8, replaced them).
void
testUserSizeBeforeConnection(OfxPlugin* p)
{
    std::printf("==== the Type, Size or Format set before the Source is first connected are kept (#523) ====\n");
    const struct {
        const char* param;
        int type; // 0: Format, 1: Size, 2: Scale
        int format; // the Format option (with Type Format)
    } cases[] = {
        { "size", 1, -1 },
        { "type", 2, -1 },
        { "format", 0, 3 },
    };
    for (const auto& c : cases) {
        Resize r(p);
        if (!r.created) {
            check(false, "CreateInstance");

            return;
        }
        setOverrideInt(&r.ctx, "type", c.type);
        r.ctx.params["size"].hasOv = true;
        r.ctx.params["size"].ov.i = { 100, 50 };
        if (c.format >= 0) {
            setOverrideInt(&r.ctx, "format", c.format);
        }
        OfxStatus st = instanceChanged(p, r.inst, c.param, kOfxChangeUserEdited, kOfxTypeParameter);
        r.src()->connected = true;
        setupClipImage(r.src(), 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        r.setSrcRoD(0., 0., 8., 8.);
        const OfxStatus clipSt = instanceChanged(p, r.inst, kOfxImageEffectSimpleSourceClipName, kOfxChangeUserEdited, kOfxTypeClip);
        const ParamRec& type = r.ctx.params["type"];
        const ParamRec& size = r.ctx.params["size"];
        const ParamRec& format = r.ctx.params["format"];
        const int t = type.ov.i.empty() ? -1 : type.ov.i[0];
        const int w = size.ov.i.size() > 0 ? size.ov.i[0] : -1;
        const int h = size.ov.i.size() > 1 ? size.ov.i[1] : -1;
        const int f = format.ov.i.empty() ? -1 : format.ov.i[0];
        check(ok(st) && ok(clipSt) && (t == c.type) && (w == 100) && (h == 50) && ((c.format < 0) || (f == c.format)),
              "the user set %s, then the Source is connected: type %d, size %d x %d, format %d (expected type %d, size 100 x 50%s)",
              c.param, t, w, h, f, c.type, (c.format < 0) ? "" : ", format 3");
    }
    // without a user edit, the first connection sets the size from the Source, as before
    {
        Resize r(p);
        if (!r.created) {
            check(false, "CreateInstance");

            return;
        }
        r.src()->connected = true;
        setupClipImage(r.src(), 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        r.setSrcRoD(0., 0., 8., 8.);
        const OfxStatus st = instanceChanged(p, r.inst, kOfxImageEffectSimpleSourceClipName, kOfxChangeUserEdited, kOfxTypeClip);
        const ParamRec& size = r.ctx.params["size"];
        const int w = size.ov.i.size() > 0 ? size.ov.i[0] : -1;
        const int h = size.ov.i.size() > 1 ? size.ov.i[1] : -1;
        check(ok(st) && (w == 8) && (h == 8), "no user edit, then the Source is connected: size %d x %d (expected 8 x 8)", w, h);
    }
}

// Loads and describes OIIOResize in a host with or without multiple clip PARs (the Support library reads the host's
// properties at load); null, and a failure, if it can't. what: the case, for the message; major: the version (-1: the
// highest).
OfxPlugin*
loadResize(bool hostPARs, const char* what, int major = -1)
{
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, hostPARs ? 1 : 0);
    OfxPlugin* p = findPlugin("fr.inria.openfx.OIIOResize", major); // (a new one after each unload)
    if (!p) {
        check(false, "%s: OIIOResize not found", what);

        return nullptr;
    }
    Effect describeEffect;
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
        check(false, "%s: load/describe", what);

        return nullptr;
    }

    return p;
}

// The first connection of a Source whose size in pixels and PAR are those of a format selects that format (Type Format),
// the last one (square_2K) included: the search stopped before it, so a 2048x2048 Source gave Type Size. The size was
// compared with the Source's RoD, which is canonical, so a Source with a PAR other than 1 never selected its format. In a
// host without multiple clip PARs, the Output has the Source's PAR, and the size alone selects the format.
void
testSourceFormatOnConnection()
{
    std::printf("==== the first connection of a Source of a format's size selects that format ====\n");
    const struct {
        bool hostPARs; // the host has multiple clip PARs
        int w, h; // in pixels
        double par;
        int format; // the expected Format option, or -1 for Type Size
    } cases[] = {
        { true, 1920, 1080, 1., 6 }, // HD
        { true, 2048, 2048, 1., 19 }, // square_2K, the last format
        { true, 914, 778, 2., 9 }, // 1K_Cinemascope
        { true, 720, 576, 1.09, 2 }, // PAL
        { true, 1828, 778, 1., -1 }, // (the canonical size of 1K_Cinemascope)
        { true, 914, 778, 1., -1 }, // (not its PAR)
        { false, 914, 778, 1., 9 },
        { false, 1920, 1080, 768. / 720., 6 },
    };
    int savedPARs = 0;
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, &savedPARs);
    for (const auto& c : cases) {
        char what[100];
        std::snprintf(what, sizeof(what), "a %d x %d Source of PAR %g, %s multiple clip PARs", c.w, c.h, c.par, c.hostPARs ? "with" : "without");
        OfxPlugin* const p = loadResize(c.hostPARs, what);
        if (!p) {
            continue;
        }
        {
            Resize r(p);
            check(r.created, "%s: CreateInstance", what);
            if (r.created) {
                r.src()->connected = true;
                setupClipImage(r.src(), 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                r.setSrcRoD(0., 0., c.w * c.par, c.h);
                pSetDouble(PH(&r.src()->props), kOfxImagePropPixelAspectRatio, 0, c.par);
                const OfxStatus st = instanceChanged(p, r.inst, kOfxImageEffectSimpleSourceClipName, kOfxChangeUserEdited, kOfxTypeClip);
                const ParamRec& type = r.ctx.params["type"];
                const ParamRec& format = r.ctx.params["format"];
                const int t = type.ov.i.empty() ? -1 : type.ov.i[0];
                const int f = format.ov.i.empty() ? -1 : format.ov.i[0];
                const int tExpected = (c.format < 0) ? 1 : 0; // Size or Format
                check(ok(st) && (t == tExpected) && (f == c.format), "%s: type %d, format %d (expected type %d, format %d)", what, t, f,
                      tExpected, c.format);
            }
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, savedPARs);
}

// Type Format, with a Source of the size of the format in pixels and the host's PAR. A host with multiple clip PARs gives
// the Output the format's PAR, which getClipPreferences() sets. In a host without them, all the clips have the host's PAR,
// and getClipPreferences() sets none. In both, the output image has the size of the format in pixels (without multiple
// clip PARs, it was larger or smaller if the PARs of the format and of the host differ: 1828x778 for 1K_Cinemascope and
// a host PAR of 1), and the Source is passed through only if it has the PAR of the Output.
void
testFormatPar()
{
    std::printf("==== Type Format, in a host with and without multiple clip PARs ====\n");
    const struct {
        bool hostPARs; // the host has multiple clip PARs
        double hostPar; // the PAR of the Source, and of the Output before getClipPreferences()
        int format, w, h;
        double par; // the expected PAR of the Output
        bool identity; // the Source is passed through
    } cases[] = {
        { true, 1., 9, 914, 778, 2., false }, // 1K_Cinemascope, PAR 2
        { true, 2., 9, 914, 778, 2., true },
        { false, 1., 9, 914, 778, 1., true },
        { false, 2., 9, 914, 778, 2., true },
        { false, 1.5, 9, 914, 778, 1.5, true },
        { false, 768. / 720., 6, 1920, 1080, 768. / 720., true }, // HD, PAR 1
        { false, 1.33, 6, 1920, 1080, 1.33, true }, // (1920 * 1.33 / 1.33 is above 1920)
    };
    int savedPARs = 0;
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, &savedPARs);
    for (const auto& c : cases) {
        char what[100];
        std::snprintf(what, sizeof(what), "%s multiple clip PARs, PAR %g, format %d", c.hostPARs ? "with" : "without", c.hostPar, c.format);
        OfxPlugin* const p = loadResize(c.hostPARs, what);
        if (!p) {
            continue;
        }
        {
            Resize r(p);
            check(r.created, "%s: CreateInstance", what);
            if (r.created) {
                r.src()->connected = true;
                setupClipImage(r.src(), c.w, c.h, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                r.setSrcRoD(0., 0., c.w * c.hostPar, c.h);
                pSetDouble(PH(&r.src()->props), kOfxImagePropPixelAspectRatio, 0, c.hostPar);
                setOverrideInt(&r.ctx, "type", 0); // Format
                setOverrideInt(&r.ctx, "format", c.format);

                // as a host does: outArgs holds the PAR of the Output, which is then given to the clip
                const char* const parProp = "OfxImageClipPropPAR_" kOfxImageEffectOutputClipName;
                PropSet prefs;
                pSetDouble(PH(&prefs), parProp, 0, c.hostPar);
                OfxStatus st = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(r.inst), nullptr, PH(&prefs));
                double par = 0.;
                pGetDouble(PH(&prefs), parProp, 0, &par);
                check(ok(st) && (par == c.par), "%s: getClipPreferences = %d, the PAR of the Output is %g (expected %g)", what, st, par, c.par);
                pSetDouble(PH(&r.dst()->props), kOfxImagePropPixelAspectRatio, 0, par);

                PropSet a;
                pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
                double rs[2] = { 1., 1. };
                pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
                PropSet o;
                st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(r.inst), PH(&a), PH(&o));
                double rod[4] = { -1., -1., -1., -1. };
                pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
                const double width = std::ceil(rod[2] / par); // in pixels (as a host does)
                check((st == kOfxStatOK) && (rod[0] == 0.) && (rod[1] == 0.) && (width == c.w) && (rod[3] == c.h),
                      "%s: getRegionOfDefinition = %d, %g,%g,%g,%g: %g x %g pixels (expected %d x %d)", what, st, rod[0], rod[1], rod[2], rod[3],
                      width, rod[3], c.w, c.h);

                PropSet ia = makeRenderInArgs(1., c.w, c.h);
                PropSet io;
                st = p->mainEntry(kOfxImageEffectActionIsIdentity, EH(r.inst), PH(&ia), PH(&io));
                const OfxStatus stExpected = c.identity ? kOfxStatOK : kOfxStatReplyDefault;
                check(st == stExpected, "%s: isIdentity = %d (expected %d: the PARs of the Source and the Output are %g and %g)", what, st,
                      stExpected, c.hostPar, par);
            }
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, savedPARs);
}

// The RoDs of testPreserveParHugeRoD() and testChangedClipInfiniteRoD() in version 2, which has its own code for them
void
testVersion2HugeRoD()
{
    OfxPlugin* const p = loadResize(false, "version 2", 2);
    if (p) {
        testPreserveParHugeRoD(p);
        testChangedClipInfiniteRoD(p);
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

// Type Size, with a Source whose PAR is not 1 (the Output has the same). In version 3, the Size is in pixels: the output
// image has that size, or the largest size of the Source's aspect ratio in it (Preserve PAR), a Source of that size is
// passed through, and the first connection sets the Size of the Source in pixels. Version 2, for the projects of Natron
// 2.5.0, takes the Size in canonical units: the output image is Size / PAR wide.
void
testSizePar()
{
    std::printf("==== Type Size, Source PAR other than 1 ====\n");
    const struct {
        int major;
        double par;
        int srcW, srcH; // in pixels
        int sizeW, sizeH; // the Size param
        bool preservePar;
        double w, h; // the expected output image, in pixels
        bool identity; // the Source is passed through
    } cases[] = {
        { 3, 2., 900, 700, 300, 200, false, 300., 200., false },
        { 3, 2., 900, 700, 450, 450, true, 450., 350., false },
        { 3, 2., 900, 700, 900, 350, true, 450., 350., false },
        { 3, 2., 900, 700, 900, 700, true, 900., 700., true },
        { 3, 1.09, 720, 576, 360, 576, true, 360., 288., false }, // (720 * 1.09 / 1.09 may not be 720)
        { 3, 1.33, 2000, 1080, 1920, 1080, false, 1920., 1080., false }, // (1920 * 1.33 / 1.33 is above 1920)
        { 3, 1.33, 1920, 1080, 1920, 1080, false, 1920., 1080., true },
        { 3, 16. / 11., 480, 360, 480, 360, true, 480., 360., true },
        { 3, 1., 900, 700, 450, 450, true, 450., 350., false },
        { 2, 2., 900, 700, 300, 200, false, 150., 200., false },
        { 2, 2., 900, 700, 900, 900, true, 450., 350., false },
        { 2, 2., 900, 700, 900, 700, false, 450., 700., true }, // (its pass-through test is in pixels)
        { 1, 2., 900, 700, 300, 200, false, 150., 200., false },
        { 2, 1., 900, 700, 450, 450, true, 450., 350., false },
    };
    for (const bool hostPARs : { true, false }) {
        int savedPARs = 0;
        pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, &savedPARs);
        for (const auto& c : cases) {
            char what[160];
            std::snprintf(what, sizeof(what), "version %d, %s multiple clip PARs, a %d x %d Source of PAR %g, Size %d x %d%s", c.major,
                          hostPARs ? "with" : "without", c.srcW, c.srcH, c.par, c.sizeW, c.sizeH, c.preservePar ? ", Preserve PAR" : "");
            OfxPlugin* const p = loadResize(hostPARs, what, c.major);
            if (!p) {
                continue;
            }
            {
                Resize r(p);
                check(r.created, "%s: CreateInstance", what);
                if (r.created) {
                    r.src()->connected = true;
                    setupClipImage(r.src(), 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                    r.setSrcRoD(0., 0., c.srcW * c.par, c.srcH);
                    for (Clip* clip : { r.src(), r.dst() }) {
                        pSetDouble(PH(&clip->props), kOfxImagePropPixelAspectRatio, 0, c.par);
                    }
                    OfxStatus st = instanceChanged(p, r.inst, kOfxImageEffectSimpleSourceClipName, kOfxChangeUserEdited, kOfxTypeClip);
                    ParamRec& size = r.ctx.params["size"];
                    const std::vector<int> connected = size.ov.i;
                    const std::vector<int> expected = { (c.major < 3) ? (int)(c.srcW * c.par) : c.srcW, c.srcH };
                    check(ok(st) && (connected == expected), "%s: the first connection sets the Size %d x %d (expected %d x %d)", what,
                          connected.empty() ? -1 : connected[0], (connected.size() < 2) ? -1 : connected[1], expected[0], expected[1]);

                    setOverrideInt(&r.ctx, "type", 1); // Size
                    setOverrideInt(&r.ctx, "preservePAR", c.preservePar ? 1 : 0);
                    size.hasOv = true;
                    size.ov.i = { c.sizeW, c.sizeH };
                    PropSet a;
                    pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
                    double rs[2] = { 1., 1. };
                    pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
                    PropSet o;
                    st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(r.inst), PH(&a), PH(&o));
                    double rod[4] = { -1., -1., -1., -1. };
                    pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
                    const double width = std::ceil(rod[2] / c.par); // (as a host does)
                    check((st == kOfxStatOK) && (rod[0] == 0.) && (rod[1] == 0.) && (width == c.w) && (rod[3] == c.h),
                          "%s: getRegionOfDefinition = %d, %g x %g pixels (expected %g x %g)", what, st, width, rod[3], c.w, c.h);

                    PropSet prefs;
                    st = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(r.inst), nullptr, PH(&prefs));
                    const std::vector<int>& format = prefs.props[kOfxImageClipPropFormat].i;
                    check(ok(st) && (format == std::vector<int> { 0, 0, c.sizeW, c.sizeH }), "%s: getClipPreferences = %d, the output format is the Size",
                          what, st);

                    PropSet ia = makeRenderInArgs(1., c.srcW, c.srcH);
                    PropSet io;
                    st = p->mainEntry(kOfxImageEffectActionIsIdentity, EH(r.inst), PH(&ia), PH(&io));
                    const OfxStatus stExpected = c.identity ? kOfxStatOK : kOfxStatReplyDefault;
                    check(st == stExpected, "%s: isIdentity = %d (expected %d)", what, st, stExpected);
                }
            }
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
        pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, savedPARs);
    }
}

// The output format depends on the Type, Format and Size: they are clip preferences slave params, so that a change of one
// of them makes the host call getClipPreferences() (the Size was not)
void
testClipPreferencesParams(OfxPlugin* p)
{
    std::printf("==== the clip preferences slave params ====\n");
    Resize r(p);
    const std::vector<std::string>& params = r.ctx.props.props[kOfxImageEffectPropClipPreferencesSlaveParam].s;
    for (const char* name : { "type", "format", "size" }) {
        check(std::find(params.begin(), params.end(), name) != params.end(), "%s is a clip preferences slave param", name);
    }
}

// A Source whose RoD ends inside its last pixel (1919.5 in a 1920 pixels wide image) is passed through, as in Natron 2.5.0,
// and one that ends in the next pixel (1920.4) is not: Type Format in version 2, and Type Size in version 3
void
testFractionalRoDIdentity()
{
    std::printf("==== isIdentity, fractional source RoD ====\n");
    for (const int major : { 2, 3 }) {
        OfxPlugin* const p = loadResize(false, "fractional RoD", major);
        if (!p) {
            continue;
        }
        {
            Resize r(p);
            check(r.created, "version %d: CreateInstance", major);
            if (r.created) {
                r.src()->connected = true;
                setupClipImage(r.src(), 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                setOverrideInt(&r.ctx, "type", (major == 2) ? 0 : 1); // Format or Size
                setOverrideInt(&r.ctx, "format", 6); // HD
                r.ctx.params["size"].hasOv = true;
                r.ctx.params["size"].ov.i = { 1920, 1080 };
                for (const double x2 : { 1919.5, 1920., 1920.4 }) {
                    r.setSrcRoD(0., 0., x2, 1080.);
                    PropSet ia = makeRenderInArgs(1., 1920, 1080);
                    PropSet io;
                    const OfxStatus st = p->mainEntry(kOfxImageEffectActionIsIdentity, EH(r.inst), PH(&ia), PH(&io));
                    const OfxStatus stExpected = (x2 <= 1920.) ? kOfxStatOK : kOfxStatReplyDefault;
                    check(st == stExpected, "version %d, RoD 0..%g: isIdentity = %d (expected %d)", major, x2, st, stExpected);
                }
            }
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

struct TextRender {
    OfxStatus st;
    int notSource; // the number of output values that are not the source (-1: not rendered)
};

// Render "Hello" with OIIOText at (x, y) with the font fontName ("": the default font), in a 16x16 RGBA float black
// source, into an output filled with 0.5.
// depth: the depth of the source and output images; window: the render window (nullptr: the whole image)
TextRender
renderText(OfxPlugin* p,
           Effect& ctx,
           double x,
           double y,
           const char* fontName,
           const char* depth = kOfxBitDepthFloat,
           const int* window = nullptr)
{
    const int w = 16, h = 16;
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, w, h, 1, kOfxImageEffectContextFilter);
    OfxStatus st = p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr);
    if (!ok(st)) {
        return { st, -1 };
    }
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    src->connected = true;
    dst->connected = true;
    setupClipImage(src, w, h, kOfxImageComponentRGBA, depth, false);
    setupClipImage(dst, w, h, kOfxImageComponentRGBA, depth, false);
    ctx.params["position"].hasOv = true;
    ctx.params["position"].ov.d = { x, y };
    setOverrideString(&ctx, "text", "Hello");
    setOverrideString(&ctx, "fontName", fontName);
    gPersistentError.clear();
    PropSet a = makeRenderInArgs(1., w, h);
    if (window) {
        pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, window);
    }
    // (the values are only checked in float images)
    const bool isFloat = !std::strcmp(depth, kOfxBitDepthFloat);
    float* d = reinterpret_cast<float*>(dst->buffer.data());
    for (int i = 0; isFloat && i < w * h * 4; ++i) {
        d[i] = 0.5f; // not the source
    }
    st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    int notSource = isFloat ? 0 : -1;
    for (int i = 0; isFloat && i < w * h * 4; ++i) {
        notSource += (d[i] != 0.f) ? 1 : 0;
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return { st, notSource };
}

// OIIOText, text at +-DBL_MAX or 1e12: the render succeeds (the text is out of the image; the position is clamped before
// its conversion to int, #183); a font that doesn't exist: the render fails, with an error message (it succeeded, and
// passed the source through without the text, #295)
void
testText()
{
    OfxPlugin* p = findPlugin("fr.inria.openfx.OIIOText");
    if (!p) {
        check(false, "OIIOText not found");

        return;
    }
    Effect describeEffect, ctx;
    if (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextFilter) != 0) {
        check(false, "load/describe");

        return;
    }
    std::printf("==== OIIOText, position +-DBL_MAX ====\n");
    const double positions[][2] = { { DBL_MAX, -DBL_MAX }, { -DBL_MAX, DBL_MAX }, { 1e12, 1e12 } };
    for (const auto& pos : positions) {
        const TextRender r = renderText(p, ctx, pos[0], pos[1], "");
        // the text is out of the image: the output is the source (black)
        check(ok(r.st) && r.notSource == 0, "position %g,%g: render = %d, the output is the source (%d values are not)%s%s",
              pos[0], pos[1], r.st, r.notSource, gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
    }

    std::printf("==== OIIOText, a font that doesn't exist ====\n");
    {
        const TextRender r = renderText(p, ctx, 4., 4., "NoSuchFont-openfx-io-295");
        check(r.st == kOfxStatFailed && gPersistentError.find("font") != std::string::npos,
              "render = %d (expected %d, kOfxStatFailed), error about the font: \"%s\"", r.st, kOfxStatFailed,
              gPersistentError.c_str());
    }

    // images that OIIOText can't render (#494): kOfxStatFailed and an error message, as for testResizeBadImages(); it
    // failed with kOfxStatErrFormat or kOfxStatErrValue, and no message
    std::printf("==== OIIOText, images it can't render: kOfxStatFailed and a message (#494) ====\n");
    {
        const TextRender r = renderText(p, ctx, 4., 4., "", kOfxBitDepthByte);
        check(r.st == kOfxStatFailed && !gPersistentError.empty(), "8-bit images: render = %d (expected %d, kOfxStatFailed), error: \"%s\"",
              r.st, kOfxStatFailed, gPersistentError.c_str());
    }
    // render windows that are not in the 16x16 output image: past it, or reversed (x1 > x2 or y1 > y2) with their ends
    // in the image, which renderWindowInBounds() accepted (#545: OIIOText then allocated a buffer of a negative size)
    const struct {
        const char* what;
        int window[4];
    } badWindows[] = {
        { "past the output image", { 8, 8, 32, 32 } },
        { "reversed in x (#545)", { 12, 0, 4, 16 } },
        { "reversed in y (#545)", { 0, 12, 16, 4 } },
    };
    for (const auto& w : badWindows) {
        const TextRender r = renderText(p, ctx, 4., 4., "", kOfxBitDepthFloat, w.window);
        check(r.st == kOfxStatFailed && !gPersistentError.empty(),
              "render window %d,%d,%d,%d, %s: render = %d (expected %d, kOfxStatFailed), error: \"%s\"", w.window[0], w.window[1],
              w.window[2], w.window[3], w.what, r.st, kOfxStatFailed, gPersistentError.c_str());
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
}

} // namespace

int
main()
{
    initHost();
    OfxPlugin* p = findPlugin("fr.inria.openfx.OIIOResize"); // its highest version
    if (!p) {
        std::printf("FAIL: OIIOResize not found\n");

        return 1;
    }
    Effect describeEffect;
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
        std::printf("FAIL: load/describe\n");

        return 1;
    }
    testEmptySource(p);
    testEmptyOutput(p);
    testFilteredOutput(p);
    testPreserveParHugeRoD(p);
    testChangedClipInfiniteRoD(p);
    testResizeBadImages(p);
    testUserSizeBeforeConnection(p);
    testClipPreferencesParams(p);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    testSourceFormatOnConnection();
    testFormatPar();
    testVersion2HugeRoD();
    testSizePar();
    testFractionalRoDIdentity();
    testText();

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
