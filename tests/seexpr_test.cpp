/*
 * seexpr_test — unit test for the SeExpr plug-in (SeExpr/SeExpr.cpp), DIRECTLY LINKED with the OFX C++
 * Support library and driven by the in-process host of ofx_test_host.h.
 *
 *  - getFramesNeeded(): the frames fetched by cpixel() are found by an analysis of the parse tree: a frame argument
 *    made only of frame, numbers, operators, ?: and deterministic builtin functions is evaluated (whether or not the
 *    call would be evaluated: a superset); anything else (another variable, a local variable, a pixel value, an
 *    assignment to frame, an input index that is not computable) gives the input frame range param. The frames are
 *    at least those before #176 (checked on the corpus of the review, seexpr_test_pre176.inc).
 *  - render: the coordinates of cpixel() may be out of the range of int: they are clamped to +-1e9 before their
 *    conversion to int, which gives the edge pixel, as before; the frame is clamped to the range of int, in the render
 *    and in getFramesNeeded(), since hosts convert frames to int (#184); a coordinate or frame that is NaN, infinite or
 *    beyond 1e100 gives black (#489: an infinite frame was clamped and fetched, but not declared by getFramesNeeded(),
 *    which declares no frame beyond 1e100).
 *  - render: the parameter variables (x1, pos1, color1) and mix have their value at the render time
 *    (paramGetValueAtTime), not at the host's current time (paramGetValue), from the first evaluation of the
 *    expression on (it returned an uninitialized value when the variable was first read at a pixel, in a branch that
 *    the evaluation before the render did not take); the RoD (Size) has bottomLeft and size at the requested time.
 *  - render: a render window that is not in the output image (past it, across its edge, or reversed) fails with
 *    kOfxStatFailed and a message (#545: the processor wrote it out of the image's buffer).
 *  - render: cpixel() with Impulse (its default) takes the source pixel that contains the position, and a
 *    position within 1e-9 pixel of a pixel edge is on the edge, so the pixel after it (SupportExt's
 *    ofxsNearestPixel(), NatronGitHub/openfx-misc#492; it took the pixel before).
 *  - render: cpixel()'s interp numbers select the filters of its help (0 impulse, 1 bilinear... 8 notch, above 8 notch):
 *    they were cast to SupportExt's FilterEnum, where 1 is Box (black in SeExpr) and 2..8 are the filters documented
 *    one lower (9 and above gave notch, as now); not bounded (NaN, infinite, beyond 1e100) or negative: impulse.
 *  - SeNoise with a noise size of 0 (the range of the param starts at 0) or a render scale of 0: the scale was
 *    infinite, and the noise NaN. A size of 0 or less is replaced by 0.001; a positive size (e.g. 0.0005) is used
 *    as is.
 *  - SeNoise where a coordinate of the noise would overflow SeExpr's lattice index (a huge Z0, many FBM octaves): it
 *    called SeExpr's noise there (undefined behaviour); the noise is now 0, and FBM sums the octaves in range.
 *  - SeNoise's X Rotate and Y Rotate (#731): version 2 samples the noise at Rx(-xRotate) Ry(-yRotate) (u, v, z), the
 *    rotation of NoiseOFX, at its sample position, (u, v) = (x, y) / size, against a model written here; version 1
 *    (obsolete) keeps rotY * rotX, rotY a rotation about Y with permuted axes, at (u, v) = (x + 1, y + 1) / size.
 *  - SeNoise's Reset Center sets the center and the translation between paramEditBegin and paramEditEnd (one undo
 *    step): the EditBlock was an unnamed temporary, which ended the block before the params were set. After the user
 *    moved the center, Reset Center also clears the hidden "center changed" flag in that block (#351): it was cleared
 *    after the block, so undoing a Reset Center left it false, and the next source reconnection re-centred again.
 *    Its new Translate, the old one plus M d - d (d the move of the center), is exact at Scale 2, and Translate is
 *    left as it is at Scale DBL_MAX / 2, where M d overflowed to infinity and the noise was NaN (#714).
 *  - SeNoise's handles: opening a tab in Natron sets no param; the transform's handles are shown while its tab is open or
 *    its group unfolded, the ramp's whenever there is a ramp.
 *  - the rectangle of SeExpr and SeGrain, hidden during a drag and shown again: the drag doesn't go on.
 *  - the mask clamp: SeExpr and SeExprSimple 3, SeGrain and SeNoise 2 clamp the weight of the effect, Mix times the
 *    mask, to [0, 1], as the reference host (with Mix 0.5, a mask of 2 or more applies the effect fully, a negative
 *    mask not at all); their versions 2 (SeExpr, SeExprSimple) and 1 (SeGrain, SeNoise), kept for old projects, don't
 *    (a mask of 4 with Mix 0.5 extrapolates the effect, with a weight of 2).
 *  - isIdentity: SeGrain and SeNoise decide on Mix as the render, which clamps it to [0, 1]: a Mix below 0 is the
 *    Source, as a Mix of 0 (#639).
 *  - SeGrain (#653): version 2 samples SeExpr's FBM at Rx(-a) Ry(-a) (x / (rs w), y / (rs h), z) at the pixel (x, y)
 *    (a = 45 irregularity degrees, rs the render scale, (w, h) the channel's 2-D size), against a model written here,
 *    at render scales 1 and 0.5: irregularity 0 is the identity transform, and the pixel (0, 0) at an integer z is a
 *    lattice point (no grain); Apply Only Through Alpha (on by default) weights the grain by the Source's alpha
 *    clamped to [0, 1], Invert Alpha by one minus it, and an RGB Source is opaque; the width is in square pixels (x par
 *    / (rs w) at PAR 2, at render scales 1 and 0.5), a width or height of 0 gives no grain in that channel, also with
 *    Correlation (red against the model), a width of 1e-9 renders as 0.001, and a seed of 1e15 (past SeExpr's int
 *    lattice index) gives no grain and no NaN (#777). Version 1's output is unchanged: compared with the output of the
 *    code before #653 (seexpr_test_segrain_v1.inc, printed by SEEXPR_TEST_PRINT_SEGRAIN_V1=1 seexpr_test).
 *  - SeGrain 2's Analyze Sample: on SeGrain's own grain (two 512 x 512 frames of four flat levels, in another order in
 *    the second frame, with a Sample Clean for each),
 *    it sets the sizes, intensities, Black and Correlation back within the grain fit's accuracy (sizes 2.5 %,
 *    Correlation 0.03, intensities 3 %, Black 0.005), Size > All to 1 and Presets to Other, and keeps the
 *    irregularities and the seed; without Sample Clean, the sizes are approximate and the message says so; a sample it
 *    can't analyze (an alpha below 1, or no grain, included) gives an error message and sets nothing; a grain coarser
 *    than the fit's lookup gives a warning and sets nothing; a channel without grain keeps its Size; a channel whose
 *    sample is black gets Intensity 0, and one with a single level Black 0, with their messages; a single level
 *    below 0 gets a negative Intensity and Black 0, not "no grain"; without grain in green, Correlation and the
 *    other channels are fitted under the green field of the Size it keeps, a negative one (out of its range) as the
 *    render's 0.001, not its absolute value; a red plate reports green and blue
 *    without grain; a cancel sets nothing, says nothing and stops the fetches; the progress is updated before each
 *    plane of the model and after each frame; the params are set in one edit block; a grain that gets weaker with
 *    the brightness gets its negative Intensity back (Intensity accepts either sign); on a Sample of pixel aspect
 *    ratio 2, the widths come back in square pixels; connecting the Sample sets Frame Range to the Sample's whole
 *    frame range, whatever the current frame (for a Sample longer than the 65536 frames that Analyze Sample measures,
 *    65536 frames from the current one, ending at the Sample's last frame at most), and centres the sample rectangle;
 *    a render needs no region of the Sample inputs.
 *  - SeNoise and SeGrain on XY and Alpha (float) and on 8-bit and 16-bit RGBA: the Output is the Source at Mix 0 and
 *    (SeNoise) with Process off, SeNoise's processed channels follow its noise, SeGrain's X and Y vary and its Alpha is
 *    the Source's, and the integer renders match the float render to the depth's rounding.
 *  - SeGrain's clip preferences: version 2 supports multiple clip depths and PARs, and the Output has the Source's
 *    components (general context), depth, PAR and premultiplication whatever the Sample inputs are, which keep their
 *    own depth (float for half) and PAR, the Mask getting the Output's; on a host without multiple depths and PARs
 *    (OFX 1.4), only the components and the premultiplication (a premultiplied RGBA Source's); nothing of these in
 *    the paint context and in version 1, which supports a single depth and PAR.
 *  - render: in the filter and generator contexts, where the host chooses the Output components, SeExpr and SeExprSimple
 *    render into the components the host gives, the channels that Output Components does not select being the
 *    Source's, alpha 1 for Output Components RGB without a Source (#692: the render failed when they were not those
 *    of Output Components); components that the Output does not support (XY) fail the render with a message.
 *    With Output Components RGB, getClipPreferences declares Opaque, or, in the filter and generator contexts, the
 *    first input's premultiplication if it is connected with alpha (the alpha that the render passes through).
 *    Alpha 1 is maxValue for an RGB input in 8 bits (it was 1/255), and with Output Components RGB and a first input
 *    without alpha it is 1 also out of the input's bounds; isIdentity is not the unconnected first input then.
 *
 * Exit status: 0 = all checks passed.
 */
#include "../SeExpr/SeExprNoiseRange.h" // the bounds checked by testSeExprNoiseBounds()
#include "ofx_test_host.h"
#include "ofxsFilter.h" // the filters of cpixel()'s interp, as references
#include "ofxsMacros.h" // OFXS_PI

#include <SeNoise.h> // SeExpr::FBM, the noise of SeGrain's model

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cfenv> // feclearexcept, fetestexcept
#include <cfloat> // FLT_EPSILON
#include <pthread.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib> // getenv
#include <functional>
#include <cmath>
#include <cstring>
#include <chrono>
#include <climits> // INT_MIN, INT_MAX
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

const char* const kPluginIdentifier = "fr.inria.openfx.SeExpr";
const char* const kPluginIdentifierSeNoise = "net.sf.openfx.SeNoise";
const char* const kPluginIdentifierSeGrain = "net.sf.openfx.SeGrain";
// the transform params of SeNoise (SupportExt/ofxsTransformInteract.h)
const char* const kParamTransformResetCenter = "transformResetCenter";
const char* const kParamTransformCenter = "transformCenter";
const char* const kParamTransformTranslate = "transformTranslate";
const char* const kParamTransformScale = "transformScale";
const char* const kParamTransformCenterChanged = "transformCenterChanged";

// Is *p finite (not NaN or infinite)? Tested on its bits in memory, never passed as a float value (see isUnwritten()
// in ofx_test_host.h), which works even if the compiler assumes that there are no NaNs or infinities (-ffast-math)
bool
isFiniteBits(const float* p)
{
    uint32_t bits;
    std::memcpy(&bits, p, sizeof(bits));

    return (bits & 0x7f800000u) != 0x7f800000u;
}

std::string
rangesString(const std::vector<double>& r)
{
    std::string s;
    for (size_t i = 0; i + 1 < r.size(); i += 2) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%s[%g,%g]", s.empty() ? "" : " ", r[i], r[i + 1]);
        s += buf;
    }

    return s.empty() ? "none" : s;
}

// The frame ranges needed on the Source clip (input 1) at time t, as min, max pairs, sorted, without duplicates
// (the current frame may be given twice, by the RGB and the alpha scripts)
std::vector<double>
framesNeeded(OfxPlugin* p,
             Effect& ctx,
             Effect& inst,
             const char* script,
             double t)
{
    setOverrideString(&ctx, "script", script);
    PropSet a;
    pSetDouble(PH(&a), kOfxPropTime, 0, t);
    PropSet o;
    gPersistentError.clear();
    OfxStatus st = p->mainEntry(kOfxImageEffectActionGetFramesNeeded, EH(inst), PH(&a), PH(&o));
    if (!ok(st)) {
        std::printf("  getFramesNeeded(\"%s\") = %d\n", script, st);

        return std::vector<double>();
    }
    auto it = o.props.find("OfxImageClipPropFrameRange_" kOfxImageEffectSimpleSourceClipName);
    if (it == o.props.end()) {
        return std::vector<double>();
    }
    std::vector<std::pair<double, double>> ranges;
    for (size_t i = 0; i + 1 < it->second.d.size(); i += 2) {
        ranges.push_back(std::make_pair(it->second.d[i], it->second.d[i + 1]));
    }
    std::sort(ranges.begin(), ranges.end());
    ranges.erase(std::unique(ranges.begin(), ranges.end()), ranges.end());
    std::vector<double> r;
    for (const auto& range : ranges) {
        r.push_back(range.first);
        r.push_back(range.second);
    }

    return r;
}

// Does every range of expected (min, max pairs) lie in a range of r?
bool
covers(const std::vector<double>& r,
       const std::vector<double>& expected)
{
    for (size_t i = 0; i + 1 < expected.size(); i += 2) {
        bool found = false;
        for (size_t j = 0; j + 1 < r.size(); j += 2) {
            if ((r[j] <= expected[i]) && (expected[i + 1] <= r[j + 1])) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }

    return true;
}

// The frames needed before #176 (openfx-io bc4c45c) for the expressions where an earlier version of this change gave
// fewer frames than bc4c45c, at times 0, 10 and 3.5, with the default frame range 0,0 (frameRange 0) and -5..5
// (frameRange 1), from the corpus of the review of #176 (infinite and NaN frames left out: they are clamped, or give
// the default range). The frames needed must contain them.
struct Pre176Frames {
    const char* script;
    int frameRange;
    double time;
    std::vector<double> ranges;
};
const Pre176Frames kPre176Frames[] = {
#include "seexpr_test_pre176.inc"
};

// The cases of kPre176Frames where bc4c45c found frames only through NaN semantics (it evaluated the expression with NaN
// for the variables other than frame): the frame depends on another variable, and is unknown here (the default frame
// range is used). The frames may be fewer than bc4c45c's for these.
const struct {
    const char* script;
    const char* reason;
} kNaNArtifacts[] = {
    // fmax/fmin(NaN, v) is v in C: bc4c45c's frame was the frame alone; here it depends on x
    { "cpixel(1, frame + max(x, 0), x, y)", "max(NaN, 0) is 0; it depends on x" },
    { "cpixel(1, frame + min(x, 0), x, y)", "min(NaN, 0) is 0; it depends on x" },
    { "cpixel(1, max(x, frame), x, y)", "max(NaN, frame) is frame; it depends on x" },
    { "cpixel(1, min(x, frame), x, y)", "min(NaN, frame) is frame; it depends on x" },
    { "cpixel(1, pow(x, frame), x, y)", "pow(NaN, 0) is 1; it depends on x" },
    { "cpixel(1, clamp(frame, 5, x), x, y)", "clamp(frame, 5, NaN) is 5 at frames 0 and 3.5; it depends on x" },
};

bool
isNaNArtifact(const char* script)
{
    for (const auto& a : kNaNArtifacts) {
        if (std::strcmp(a.script, script) == 0) {
            return true;
        }
    }

    return false;
}

// Is the script nested deeper than the cap of the analysis (kStubMaxDepth, 256, in SeExpr.cpp)? Counted on its
// parentheses (a lower bound of the depth of the parse tree). Its frames are not analyzed: the default range is used
// for all the inputs, which may be fewer frames than bc4c45c's (e.g. with the frame range 0,0).
bool
isDeeperThanCap(const char* script)
{
    int depth = 0, maxDepth = 0;
    for (const char* c = script; *c; ++c) {
        depth += (*c == '(') ? 1 : ((*c == ')') ? -1 : 0);
        maxDepth = (std::max)(maxDepth, depth);
    }

    return maxDepth > 256;
}

// Render the script at time t and copy the RGBA output pixel (x, y) to px; false if the render failed
bool
renderPixel(OfxPlugin* p,
            Effect& ctx,
            Effect& inst,
            Clip* out,
            const char* script,
            double t,
            int w,
            int h,
            int x,
            int y,
            float px[4])
{
    setOverrideString(&ctx, "script", script);
    PropSet a = makeRenderInArgs(t, w, h);
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    if (!ok(st)) {
        std::printf("  render(\"%s\") = %d\n", script, st);

        return false;
    }
    std::memcpy(px, reinterpret_cast<const float*>(out->buffer.data()) + ((size_t)y * w + x) * 4, 4 * sizeof(float));

    return true;
}

// The value of the red channel of the output pixel (x, y) after rendering the script at time t, or -1 if the
// render failed
float
renderRed(OfxPlugin* p,
          Effect& ctx,
          Effect& inst,
          Clip* out,
          const char* script,
          double t,
          int w,
          int h,
          int x,
          int y)
{
    float px[4];

    return renderPixel(p, ctx, inst, out, script, t, w, h, x, y, px) ? px[0] : -1.f;
}

// testParamsAtTime() (#281): the params x1, pos1, color1, bottomLeft, size and mix are animated.
// paramGetValueAtTime(t) gives their value at t,
// paramGetValue() gives their value at the host's current time (kHostCurrentTime), which is not the render time.
const double kHostCurrentTime = 70.;
bool gAnimateMix = false; // mix is animated only for its own check, so that the other checks do not depend on it

// The value of component i of the animated param named name at time t, or false if it is not animated
bool
animatedValue(const std::string& name,
              double t,
              int i,
              double* v)
{
    if (name == "x1") {
        *v = 0.01 * t;
    } else if (name == "pos1") {
        *v = (i + 2) * 0.01 * t;
    } else if (name == "color1") {
        *v = (i == 0 ? 4 : i + 5) * 0.01 * t; // no component is the source value, 0.5
    } else if (name == "bottomLeft") {
        *v = (i + 1) * t; // (t, 2t)
    } else if (name == "size") {
        *v = (i + 3) * t; // (3t, 4t)
    } else if (gAnimateMix && name == "mix") {
        *v = (t < 40.) ? 1. : 0.; // 0 at the host's current time: the output would be the source
    } else {
        return false;
    }

    return true;
}

OfxStatus
animGetV(OfxParamHandle ph,
         double t,
         va_list ap)
{
    ParamRec* r = reinterpret_cast<ParamRec*>(ph);
    const int n = (r->type == kOfxParamTypeDouble) ? 1 : (r->type == kOfxParamTypeDouble2D) ? 2 : (r->type == kOfxParamTypeRGB) ? 3 : 0;
    double v = 0.;
    if (n == 0 || !animatedValue(r->name, t, 0, &v)) {
        return prmGetV(ph, ap); // not animated (no param here has a stringAtTime)
    }
    for (int i = 0; i < n; ++i) {
        animatedValue(r->name, t, i, &v);
        *va_arg(ap, double*) = v;
    }

    return kOfxStatOK;
}

OfxStatus
animGetValue(OfxParamHandle ph,
             ...)
{
    va_list ap;
    va_start(ap, ph);
    OfxStatus s = animGetV(ph, kHostCurrentTime, ap);
    va_end(ap);

    return s;
}

OfxStatus
animGetValueAtTime(OfxParamHandle ph,
                   OfxTime t,
                   ...)
{
    va_list ap;
    va_start(ap, t);
    OfxStatus s = animGetV(ph, t, ap);
    va_end(ap);

    return s;
}

// The parameter variables (x1, pos1, color1) and mix have their value at the render time, from the first evaluation
// of the expression on: a variable that is only read at one pixel, in a branch that the evaluation before the render
// does not take, was not initialized; and the values came from paramGetValue(), which ofxParam.h forbids in render
void
testParamsAtTime(OfxPlugin* p,
                 Effect& ctx,
                 Effect& inst,
                 Clip* out,
                 int w,
                 int h)
{
    std::printf("==== render: parameter variables and mix have their value at the render time, from the first evaluation ====\n");
    const OfxParameterSuiteV1 saved = gParamSuite;
    gParamSuite.paramGetValue = animGetValue;
    gParamSuite.paramGetValueAtTime = animGetValueAtTime;
    const struct {
        const char* script;
        int component;
        const char* param;
    } scripts[] = {
        { "x1", 0, "x1" },
        { "x == 3 && y == 3 ? x1 : 0", 0, "x1" }, // x1 is only read at (3, 3)
        { "x == 3 && y == 3 ? pos1 : 0", 0, "pos1" },
        { "x == 3 && y == 3 ? pos1 : 0", 1, "pos1" },
        { "x == 3 && y == 3 ? color1 : 0", 0, "color1" },
        { "x == 3 && y == 3 ? color1 : 0", 1, "color1" },
        { "x == 3 && y == 3 ? color1 : 0", 2, "color1" },
    };
    for (double t : { 10., 20. }) {
        for (const auto& s : scripts) {
            float px[4];
            if (!renderPixel(p, ctx, inst, out, s.script, t, w, h, 3, 3, px)) {
                check(false, "%s at %g: render failed", s.script, t);
                continue;
            }
            double expected = 0.;
            animatedValue(s.param, t, s.component, &expected);
            const float v = px[s.component];
            check(std::fabs(v - expected) < 1e-6, "%s at %g: component %d of (3, 3) = %g (expected %g, the value at %g)",
                  s.script, t, s.component, v, expected, t);
        }
    }
    gAnimateMix = true; // 1 at the render time, 0 at the host's current time (the output would be the source, 0.5)
    const float v = renderRed(p, ctx, inst, out, "0.25", 10., w, h, 3, 3);
    check(v == 0.25f, "0.25 with mix animated, at 10: %g (expected 0.25, mix = 1 at 10)", v);
    gAnimateMix = false;

    // getRegionOfDefinition() with the Region of Definition "Size": bottomLeft and size at the requested time
    setOverrideInt(&ctx, "rod", 2); // eRegionOfDefinitionOptionSize
    for (double t : { 10., 20. }) {
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, t);
        double rs[2] = { 1., 1. };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        PropSet o;
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(inst), PH(&a), PH(&o));
        double rod[4] = { 0., 0., 0., 0. };
        for (int i = 0; i < 4; ++i) {
            pGetDouble(PH(&o), kOfxImageEffectPropRegionOfDefinition, i, &rod[i]);
        }
        const double expected[4] = { t, 2 * t, t + 3 * t, 2 * t + 4 * t };
        check(ok(st) && std::equal(rod, rod + 4, expected), "RoD (Size) at %g = %d, (%g, %g, %g, %g) (expected (%g, %g, %g, %g), bottomLeft and size at %g)",
              t, st, rod[0], rod[1], rod[2], rod[3], expected[0], expected[1], expected[2], expected[3], t);
    }
    ctx.params["rod"].hasOv = false;
    gParamSuite = saved;
}

} // namespace

// Render SeNoise (or, if size < 0, SeGrain with its default params) with the given noise size and render scale, and
// the other params that params sets (if any), into *pixels, in the filter context. The Source and the Output have the
// components comps and the depth depth, and every value of the Source is level (rounded to the depth); *pixels gets
// the Output's values divided by the depth's largest value (255 or 65535; 1 in float). Returns the render status.
OfxStatus
renderSeNoise(OfxPlugin* p,
              double size,
              double renderScale,
              std::vector<float>* pixels,
              const std::function<void(Effect&)>& params = {},
              const char* comps = kOfxImageComponentRGBA,
              float level = 0.f,
              const char* depth = kOfxBitDepthFloat)
{
    Effect describeEffect, ctx;
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        return kOfxStatFailed;
    }
    if (params) {
        params(ctx);
    }
    const int W = 8, H8 = 8;
    if (size >= 0.) {
        if (!ctx.params.count("noiseSize")) {
            std::printf("  no noiseSize param\n");

            return kOfxStatFailed;
        }
        ctx.params["noiseSize"].hasOv = true;
        ctx.params["noiseSize"].ov.d = { size, size };
    }
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
    src->connected = true;
    out->connected = true;
    setupClipImage(src, W, H8, comps, depth, false);
    setupClipImage(out, W, H8, comps, depth, false);
    const size_t count = (size_t)W * H8 * componentCount(comps);
    const bool bytes = !std::strcmp(depth, kOfxBitDepthByte);
    const bool shorts = !std::strcmp(depth, kOfxBitDepthShort);
    const float maxValue = bytes ? 255.f : shorts ? 65535.f : 1.f;
    if (bytes) {
        std::fill_n(src->buffer.data(), count, (uint8_t)std::lround(level * maxValue));
    } else if (shorts) {
        std::fill_n(reinterpret_cast<uint16_t*>(src->buffer.data()), count, (uint16_t)std::lround(level * maxValue));
    } else {
        std::fill_n(reinterpret_cast<float*>(src->buffer.data()), count, level);
    }
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H8, 100, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        return kOfxStatFailed;
    }
    PropSet a = makeRenderInArgs(1., W, H8);
    double rs[2] = { renderScale, renderScale };
    pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
    pSetDoubleN(PH(&out->image), kOfxImageEffectPropRenderScale, 2, rs);
    pSetDoubleN(PH(&src->image), kOfxImageEffectPropRenderScale, 2, rs);
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    pixels->resize(count);
    for (size_t i = 0; i < count; ++i) {
        (*pixels)[i] = bytes ? out->buffer[i] / maxValue
                       : shorts ? reinterpret_cast<const uint16_t*>(out->buffer.data())[i] / maxValue
                                : reinterpret_cast<const float*>(out->buffer.data())[i];
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return st;
}

int
countNotFinite(const std::vector<float>& pixels)
{
    int notFinite = 0;
    for (const float& v : pixels) {
        notFinite += isFiniteBits(&v) ? 0 : 1;
    }

    return notFinite;
}

// The param suite of testSeNoiseResetCenter(): it records which params the plug-in sets inside and outside an edit
// block (paramEditBegin/paramEditEnd)
int gEditDepth = 0;
std::vector<std::string> gSetInsideEdit;
std::vector<std::string> gSetOutsideEdit;

OfxStatus
recEditBegin(OfxParamSetHandle,
             const char*)
{
    ++gEditDepth;

    return kOfxStatOK;
}

OfxStatus
recEditEnd(OfxParamSetHandle)
{
    --gEditDepth;

    return kOfxStatOK;
}

OfxStatus
recSetValue(OfxParamHandle ph,
            ...)
{
    (gEditDepth > 0 ? gSetInsideEdit : gSetOutsideEdit).push_back(reinterpret_cast<ParamRec*>(ph)->name);
    va_list ap;
    va_start(ap, ph);
    OfxStatus s = prmSetV(ph, ap);
    va_end(ap);

    return s;
}

// Send kOfxActionInstanceChanged for a param changed by the user, as a host does
OfxStatus
userChangedParam(OfxPlugin* p,
                 Effect& inst,
                 const char* paramName)
{
    return instanceChanged(p, inst, paramName);
}

// An instance of a plug-in in the filter context, on an 8x8 Source: inst, whose descriptor is ctx. loadParams sets the
// params of ctx before the instance is created, as a host that loads a project
bool
createFilterInstance(OfxPlugin* p,
                     Effect& ctx,
                     Effect& inst,
                     const std::function<void(Effect&)>& loadParams = nullptr)
{
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        check(false, "describe in context");

        return false;
    }
    if (loadParams) {
        loadParams(ctx);
    }
    const int W = 8, H8 = 8;
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
    src->connected = true;
    out->connected = true;
    setupClipImage(src, W, H8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(out, W, H8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H8, 100, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "create instance");

        return false;
    }

    return true;
}

// SeNoise's Reset Center, after the user moved the center, sets the center and the translation, and clears the
// "center changed" flag, in one edit block, so that it is one undo step (#351, c6402136)
void
testSeNoiseResetCenter(OfxPlugin* p)
{
    std::printf("==== SeNoise, Reset Center: the center, translation and center-changed flag are set in one edit block ====\n");
    Effect ctx, inst;
    if (!createFilterInstance(p, ctx, inst)) {
        return;
    }
    // the user moves the center: the host sets it, then sends instanceChanged
    ParamRec* center = &ctx.params[kParamTransformCenter];
    ParamRec* centerChanged = &ctx.params[kParamTransformCenterChanged];
    prmSetValue(reinterpret_cast<OfxParamHandle>(center), 1., 2.);
    check(ok(userChangedParam(p, inst, kParamTransformCenter)), "instance changed (%s)", kParamTransformCenter);
    check(paramInt(centerChanged, 0) == 1, "moving the center sets %s", kParamTransformCenterChanged);
    const OfxParameterSuiteV1 saved = gParamSuite;
    gParamSuite.paramEditBegin = recEditBegin;
    gParamSuite.paramEditEnd = recEditEnd;
    gParamSuite.paramSetValue = recSetValue;
    gSetInsideEdit.clear();
    gSetOutsideEdit.clear();
    OfxStatus st = userChangedParam(p, inst, kParamTransformResetCenter);
    gParamSuite = saved;
    const auto has = [](const std::vector<std::string>& v, const char* name) {
        return std::find(v.begin(), v.end(), name) != v.end();
    };
    check(ok(st), "instance changed = %d", st);
    check(gEditDepth == 0, "paramEditBegin and paramEditEnd are balanced (depth %d)", gEditDepth);
    check(has(gSetInsideEdit, kParamTransformCenter) && has(gSetInsideEdit, kParamTransformTranslate),
          "%s and %s are set inside the edit block", kParamTransformCenter, kParamTransformTranslate);
    check(!has(gSetOutsideEdit, kParamTransformCenter) && !has(gSetOutsideEdit, kParamTransformTranslate),
          "%s and %s are not set outside it", kParamTransformCenter, kParamTransformTranslate);
    check(paramInt(centerChanged, 0) == 0, "Reset Center clears %s", kParamTransformCenterChanged);
    check(has(gSetInsideEdit, kParamTransformCenterChanged) && !has(gSetOutsideEdit, kParamTransformCenterChanged),
          "%s is cleared inside the edit block, so that undo restores it (#351)", kParamTransformCenterChanged);
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

// The overlay of an instance of a plug-in, and the actions of a pen on it, at a pixel scale of 1
class TestOverlay {
public:
    // version: kOfxImageEffectPluginPropOverlayInteractV1, or V2, which draws with the DrawSuite
    TestOverlay(OfxPlugin* p,
                Effect& ctx,
                Effect& inst,
                const char* version = kOfxImageEffectPluginPropOverlayInteractV1)
        : _inst(&inst)
    {
        void* entry = nullptr;
        pGetPointer(PH(&ctx.props), version, 0, &entry);
        if (!entry) {
            check(false, "%s has an overlay", p->pluginIdentifier);

            return;
        }
        PropSet descriptor(PropSet::eInteract);
        pSetPointer(PH(&_interact), kOfxPropEffectInstance, 0, _inst);
        pSetDoubleN(PH(&_interact), kOfxInteractPropPixelScale, 2, kOne);
        pSetDoubleN(PH(&_interact), kOfxInteractPropBackgroundColour, 3, kBlack);
        pSetInt(PH(&_interact), kOfxInteractPropBitDepth, 0, 8);
        pSetInt(PH(&_interact), kOfxInteractPropHasAlpha, 0, 0);
        OfxPluginEntryPoint* const main = reinterpret_cast<OfxPluginEntryPoint*>(entry);
        const bool created = ok(main(kOfxActionDescribe, &descriptor, nullptr, nullptr)) && ok(main(kOfxActionCreateInstance, &_interact, nullptr, nullptr));
        check(created, "%s: create the overlay", p->pluginIdentifier);
        if (created) {
            _entry = main;
        }
    }

    ~TestOverlay()
    {
        if (_entry) {
            _entry(kOfxActionDestroyInstance, &_interact, nullptr, nullptr);
        }
    }

    TestOverlay(const TestOverlay&) = delete;
    TestOverlay& operator=(const TestOverlay&) = delete;

    // kOfxInteractActionPenDown, kOfxInteractActionPenMotion or kOfxInteractActionPenUp at (x, y): is it trapped?
    bool pen(const char* action,
             double x,
             double y)
    {
        if (!_entry) {
            return false;
        }
        PropSet a;
        const double position[2] = { x, y };
        const int viewport[2] = { (int)x, (int)y };
        pSetPointer(PH(&a), kOfxPropEffectInstance, 0, _inst);
        pSetDouble(PH(&a), kOfxPropTime, 0, 0.);
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, kOne);
        pSetDoubleN(PH(&a), kOfxInteractPropPixelScale, 2, kOne);
        pSetDoubleN(PH(&a), kOfxInteractPropBackgroundColour, 3, kBlack);
        pSetDoubleN(PH(&a), kOfxInteractPropPenPosition, 2, position);
        pSetIntN(PH(&a), kOfxInteractPropPenViewportPosition, 2, viewport);
        pSetDouble(PH(&a), kOfxInteractPropPenPressure, 0, std::strcmp(action, kOfxInteractActionPenUp) ? 1. : 0.);

        return _entry(action, &_interact, PH(&a), nullptr) == kOfxStatOK; // (kOfxStatReplyDefault: not trapped)
    }

    // the colour that the host suggests for the overlay, none by default
    void suggestColour(const OfxRGBColourD& c)
    {
        const double rgb[3] = { c.r, c.g, c.b };
        pSetDoubleN(PH(&_interact), kOfxInteractPropSuggestedColour, 3, rgb);
    }

    // the colours that a draw of the V2 overlay sets
    std::vector<OfxRGBAColourF> drawColours()
    {
        gDrawColours.clear();
        if (!_entry) {
            return gDrawColours;
        }
        PropSet a;
        int drawContext = 0; // (only its address: the handle)
        gDrawContext = reinterpret_cast<OfxDrawContextHandle>(&drawContext);
        pSetPointer(PH(&a), kOfxPropEffectInstance, 0, _inst);
        pSetPointer(PH(&a), kOfxInteractPropDrawContext, 0, gDrawContext);
        pSetDouble(PH(&a), kOfxPropTime, 0, 0.);
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, kOne);
        pSetDoubleN(PH(&a), kOfxInteractPropPixelScale, 2, kOne);
        pSetDoubleN(PH(&a), kOfxInteractPropBackgroundColour, 3, kBlack);
        check(ok(_entry(kOfxInteractActionDraw, &_interact, PH(&a), nullptr)), "draw the overlay");
        gDrawContext = nullptr;

        return gDrawColours;
    }

private:
    static constexpr double kOne[2] = { 1., 1. };
    static constexpr double kBlack[3] = { 0., 0., 0. };
    Effect* _inst;
    PropSet _interact { PropSet::eInteract };
    OfxPluginEntryPoint* _entry = nullptr; // NULL: no overlay was created
};

// Whether the overlay takes a pen down at (x, y). The pen then moves by drag in x and y (0: it doesn't move) and goes up
bool
overlayTakesPen(OfxPlugin* p,
                Effect& ctx,
                Effect& inst,
                double x,
                double y,
                double drag = 0.)
{
    TestOverlay overlay(p, ctx, inst);
    const bool taken = overlay.pen(kOfxInteractActionPenDown, x, y);
    if (drag != 0.) {
        overlay.pen(kOfxInteractActionPenMotion, x + drag, y + drag);
    }
    overlay.pen(kOfxInteractActionPenUp, x + drag, y + drag);

    return taken;
}

// The colours of SeNoise's handles: the transform's are yellow where the host suggests no colour, and the ramp's are not;
// the host's suggested colour wins.
void
testSeNoiseHandleColours()
{
    int savedOverlays = 0;
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, &savedOverlays);
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, 1);
    const bool savedDrawSuite = gDrawSuite;
    gDrawSuite = true;
    const auto count = [](const std::vector<OfxRGBAColourF>& colours, const OfxRGBColourD& c) {
        return std::count_if(colours.begin(), colours.end(), [&c](const OfxRGBAColourF& d) {
            return (d.r == (float)c.r) && (d.g == (float)c.g) && (d.b == (float)c.b);
        });
    };
    const OfxRGBColourD yellow = { 1., 1., 0. }, blue = { 0., 0.25, 1. };
    for (const int major : { 1, 2 }) {
        std::printf("==== SeNoise %d, the colours of the handles ====\n", major);
        OfxPlugin* p = findPlugin(kPluginIdentifierSeNoise, major);
        if (!p) {
            check(false, "SeNoise %d not found", major);
            continue;
        }
        Effect ctx, inst;
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(ctx), nullptr, nullptr))) {
            check(false, "load/describe");
            continue;
        }
        if (createFilterInstance(p, ctx, inst)) {
            for (const bool ramp : { false, true }) {
                // one of the two overlays is shown
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["transformInteractOpen"]), ramp ? 0 : 1);
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampType"]), ramp ? 0 : 5); // Linear, None
                check(ok(userChangedParam(p, inst, "rampType")), "instance changed (rampType)");
                const char* const name = ramp ? "ramp" : "transform";
                TestOverlay overlay(p, ctx, inst, kOfxImageEffectPluginPropOverlayInteractV2);
                std::vector<OfxRGBAColourF> colours = overlay.drawColours();
                check(!colours.empty() && (count(colours, yellow) == (ramp ? 0 : (std::ptrdiff_t)colours.size())),
                      "no suggested colour: the %s's handles are %s", name, ramp ? "not yellow" : "yellow");
                overlay.suggestColour(blue);
                colours = overlay.drawColours();
                check((count(colours, blue) > 0) && (count(colours, yellow) == 0), "the %s's handles have the host's suggested colour", name);
            }
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
    gDrawSuite = savedDrawSuite;
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, savedOverlays);
}

// SeNoise's handles in the Viewer. Opening a tab in Natron, which enables the page of the open tab only and sends
// instanceChanged for it, sets no param (it marked the project as modified). The transform's handles are shown while its
// tab is open, or in the other hosts while its group is unfolded. The ramp's are shown while there is a ramp,
// whatever the tab or the group, and whatever its Show Interact, which the versions before 1.2 and 2.1 unchecked when the
// Color tab or group was closed: a saved project has that value.
void
testSeNoiseHandles()
{
    int savedNatron = 0, savedOverlays = 0;
    pGetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, &savedNatron);
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, &savedOverlays);
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, 1);
    for (const int major : { 1, 2 }) {
        for (const bool natron : { false, true }) {
            std::printf("==== SeNoise %d, the handles, %s ====\n", major, natron ? "in Natron (tabs)" : "in another host (groups)");
            pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, natron ? 1 : 0);
            OfxPlugin* p = findPlugin(kPluginIdentifierSeNoise, major);
            if (!p) {
                check(false, "SeNoise %d not found", major);
                continue;
            }
            Effect ctx, inst;
            p->setHost(&gOfxHost);
            if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(ctx), nullptr, nullptr))) {
                check(false, "load/describe");
                continue;
            }
            // a project saved with a ramp by a version before 1.2 or 2.1: the ramp's Show Interact is visible and unchecked
            const auto loadOldRamp = [](Effect& e) {
                setOverrideInt(&e, "rampType", 0); // Linear
                setOverrideInt(&e, "rampInteractOpen", 0);
                pSetInt(PH(e.params["rampInteractOpen"].props), kOfxParamPropSecret, 0, 0);
                pSetInt(PH(e.params["rampInteractOpen"].props), kOfxParamPropEnabled, 0, 1);
            };
            if (createFilterInstance(p, ctx, inst, loadOldRamp)) {
                const char* const transform = natron ? "transformPage" : "transformGroup";
                const char* const color = natron ? "colorPage" : "colorGroup";
                check(ctx.params.count(transform) && ctx.params.count(color), "the params %s and %s", transform, color);
                check(!ctx.params.count(natron ? "transformGroup" : "transformPage") && !ctx.params.count(natron ? "colorGroup" : "colorPage"),
                      "%s", natron ? "no group" : "no other page");
                const auto rampShowInteractHidden = [&ctx] {
                    int secret = 0, enabled = 1;
                    pGetInt(PH(ctx.params["rampInteractOpen"].props), kOfxParamPropSecret, 0, &secret);
                    pGetInt(PH(ctx.params["rampInteractOpen"].props), kOfxParamPropEnabled, 0, &enabled);

                    return secret && !enabled;
                };
                check(rampShowInteractHidden(), "the ramp's Show Interact, which isn't used, is hidden");
                // the handles far from each other
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params[kParamTransformCenter]), 1000., 1000.);
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampPoint0"]), 3000., 3000.);
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampPoint1"]), 4000., 4000.);
                check(ok(userChangedParam(p, inst, "rampType")), "instance changed (rampType)");
                check(rampShowInteractHidden(), "and it stays hidden with a ramp");
                const OfxParameterSuiteV1 saved = gParamSuite;
                gParamSuite.paramSetValue = recSetValue;
                // the user opens the tab, or folds or unfolds the group: does the plug-in set only the params expected?
                const auto togglesSet = [&](const char* name, bool open, const std::vector<std::string>& expected) {
                    gSetInsideEdit.clear();
                    gSetOutsideEdit.clear();
                    if (natron) {
                        pSetInt(PH(ctx.params[name].props), kOfxParamPropEnabled, 0, open ? 1 : 0);
                    }
                    check(ok(userChangedParam(p, inst, name)), "instance changed (%s)", name);

                    return gSetInsideEdit.empty() && (gSetOutsideEdit == expected);
                };
                const auto checkHandles = [&](const char* when, bool transformShown, bool rampShown) {
                    check(overlayTakesPen(p, ctx, inst, 1000., 1000.) == transformShown, "%s: the transform's handles are %s", when, transformShown ? "shown" : "hidden");
                    check(overlayTakesPen(p, ctx, inst, 3000., 3000.) == rampShown, "%s: the ramp's handles are %s", when, rampShown ? "shown" : "hidden");
                };
                // (in the other hosts, a fold sets Show Interact: the plug-in can't read the state of a group)
                const std::vector<std::string> nothing, folds = natron ? nothing : std::vector<std::string>(1, "transformInteractOpen");
                const char* const sets = natron ? "no param is set" : "only Show Interact is set";
                if (natron) {
                    check(togglesSet(transform, false, nothing), "the first tab open: no param is set");
                }
                checkHandles("at first", false, true);
                check(togglesSet(transform, true, folds), "Transform open: %s", sets);
                checkHandles("Transform open", true, true);
                // a point of the ramp on the transform's center: the ramp takes the click
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampPoint0"]), 1000., 1000.);
                gSetInsideEdit.clear();
                gSetOutsideEdit.clear();
                check(overlayTakesPen(p, ctx, inst, 1000., 1000., 50.), "the handles at the same place: the pen is taken");
                std::vector<std::string> dragged(gSetInsideEdit);
                dragged.insert(dragged.end(), gSetOutsideEdit.begin(), gSetOutsideEdit.end());
                check(!dragged.empty() && (std::count(dragged.begin(), dragged.end(), "rampPoint0") == (std::ptrdiff_t)dragged.size()),
                      "and it drags the ramp's point only");
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampPoint0"]), 3000., 3000.);
                // hidden during a drag, then shown again: the drag doesn't go on, whether the pen moved or was pressed
                // meanwhile. The transform (its tab or group closed), then the ramp (its Type None)
                for (const bool ramp : { false, true }) {
                    const double at = ramp ? 3000. : 1000.;
                    const auto show = [&](bool shown) {
                        if (ramp) {
                            prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampType"]), shown ? 0 : 5); // Linear, None
                            check(ok(userChangedParam(p, inst, "rampType")), "instance changed (rampType)");
                        } else {
                            togglesSet(transform, shown, folds);
                        }
                    };
                    for (const char* meanwhile : { "", kOfxInteractActionPenMotion, kOfxInteractActionPenDown }) {
                        const bool hidden = meanwhile[0] != 0;
                        TestOverlay overlay(p, ctx, inst);
                        check(overlay.pen(kOfxInteractActionPenDown, at, at), "a drag of the %s", ramp ? "ramp" : "transform");
                        if (hidden) {
                            show(false);
                            check(!overlay.pen(meanwhile, at + 10., at + 10.), "hidden, %s: the pen is not taken", meanwhile);
                            show(true);
                        }
                        gSetInsideEdit.clear();
                        gSetOutsideEdit.clear();
                        overlay.pen(kOfxInteractActionPenMotion, at + 50., at + 50.);
                        overlay.pen(kOfxInteractActionPenUp, at + 50., at + 50.);
                        check((gSetInsideEdit.empty() && gSetOutsideEdit.empty()) == hidden, "%s",
                              hidden ? "shown again: the drag doesn't go on" : "the drag sets its params");
                        // (the drag moved them)
                        prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params[kParamTransformTranslate]), 0., 0.);
                        prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampPoint0"]), 3000., 3000.);
                    }
                }
                check(togglesSet(transform, false, folds), "Transform closed: %s", sets);
                checkHandles("Transform closed", false, true);
                check(togglesSet(color, true, nothing), "Color open: no param is set");
                checkHandles("Color open", false, true);
                check(togglesSet(color, false, nothing), "Color closed: no param is set");
                checkHandles("Color closed", false, true);
                gParamSuite = saved;
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["rampType"]), 5); // None
                check(ok(userChangedParam(p, inst, "rampType")), "instance changed (rampType)");
                checkHandles("Ramp Type None", false, false);
                p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
            }
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }
    pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, savedNatron);
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, savedOverlays);
}

// The rectangle of SeExpr (Region of Definition: Size) and SeGrain (its Sample connected), hidden during a drag, then
// shown again: the drag doesn't go on, whether the pen moved or was pressed meanwhile
void
testHiddenRectangleDrag()
{
    int savedOverlays = 0;
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, &savedOverlays);
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, 1);
    for (const bool grain : { false, true }) {
        const char* const name = grain ? "SeGrain" : "SeExpr";
        OfxPlugin* p = findPlugin(grain ? kPluginIdentifierSeGrain : kPluginIdentifier, grain ? 2 : 3);
        if (!p) {
            check(false, "%s not found", name);
            continue;
        }
        Effect ctx, inst;
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(ctx), nullptr, nullptr))) {
            check(false, "%s: load/describe", name);
            continue;
        }
        if (createFilterInstance(p, ctx, inst)) {
            // as the user does: the host changes the param or the clip, then sends instanceChanged
            const auto show = [&](bool shown) {
                if (grain) {
                    ctx.clips["Sample"]->connected = shown;
                    if (shown) {
                        setupClipImage(ctx.clips["Sample"], 8, 8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                    }
                    pSetInt(PH(&ctx.clips["Sample"]->props), kOfxImageClipPropConnected, 0, shown ? 1 : 0);
                    check(ok(instanceChanged(p, inst, "Sample", kOfxChangeUserEdited, kOfxTypeClip)), "instance changed (Sample)");
                } else {
                    setOverrideInt(&ctx, "rod", shown ? 2 : 0); // Size, Union
                    check(ok(userChangedParam(p, inst, "rod")), "instance changed (rod)");
                }
            };
            const auto setRectangle = [&ctx] {
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["bottomLeft"]), 1000., 1000.);
                prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params["size"]), 400., 400.);
            };
            for (const char* meanwhile : { "", kOfxInteractActionPenMotion, kOfxInteractActionPenDown }) {
                const bool hidden = meanwhile[0] != 0;
                std::printf("==== %s, a drag of the rectangle%s%s ====\n", name, hidden ? ", hidden meanwhile: " : "", meanwhile);
                show(true);
                setRectangle();
                TestOverlay overlay(p, ctx, inst);
                check(overlay.pen(kOfxInteractActionPenDown, 1200., 1200.), "the pen takes the center of the rectangle");
                if (hidden) {
                    show(false);
                    check(!overlay.pen(meanwhile, 1210., 1210.), "hidden: the pen is not taken");
                    show(true);
                }
                setRectangle(); // (connecting the Sample may set it)
                const OfxParameterSuiteV1 saved = gParamSuite;
                gParamSuite.paramSetValue = recSetValue;
                gSetInsideEdit.clear();
                gSetOutsideEdit.clear();
                overlay.pen(kOfxInteractActionPenMotion, 1250., 1250.);
                overlay.pen(kOfxInteractActionPenUp, 1250., 1250.);
                gParamSuite = saved;
                const bool moved = !gSetInsideEdit.empty() || !gSetOutsideEdit.empty();
                check(moved == !hidden, "%s", hidden ? "shown again: the drag doesn't go on" : "the drag moves the rectangle");
            }
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsOverlays, 0, savedOverlays);
}

// SeNoise's Reset Center changes Translate by M d - d, M = R(-rotate) Skew Scale and d the move of the center, so that
// the noise doesn't move; for a scale near DBL_MAX, where M d would overflow (Translate +-inf, a NaN noise), it leaves
// Translate as it is (#714)
void
testSeNoiseResetCenterTranslate(OfxPlugin* p)
{
    for (const double scale : { 2., DBL_MAX / 2. }) {
        const bool huge = (scale > 1e300);
        std::printf("==== SeNoise, Reset Center at Scale %g: %s ====\n", scale,
                    huge ? "Translate is left as it is (M d would overflow)" : "Translate becomes M d - d");
        Effect ctx, inst;
        if (!createFilterInstance(p, ctx, inst)) {
            return;
        }
        ParamRec* center = &ctx.params[kParamTransformCenter];
        ParamRec* translate = &ctx.params[kParamTransformTranslate];
        prmSetValue(reinterpret_cast<OfxParamHandle>(&ctx.params[kParamTransformScale]), scale, scale);
        prmSetValue(reinterpret_cast<OfxParamHandle>(center), 1., 2.);
        prmSetValue(reinterpret_cast<OfxParamHandle>(translate), 0.5, -0.25);
        check(ok(userChangedParam(p, inst, kParamTransformCenter)), "instance changed (%s)", kParamTransformCenter);
        const OfxStatus st = userChangedParam(p, inst, kParamTransformResetCenter);
        check(ok(st), "instance changed = %d", st);
        const double cx = paramDouble(center, 0), cy = paramDouble(center, 1);
        const double tx = paramDouble(translate, 0), ty = paramDouble(translate, 1);
        check(cx == 4. && cy == 4., "the center is the middle of the Source, (%g, %g) (expected (4, 4))", cx, cy);
        // d = (3, 2): no rotation or skew, so M d - d = (scale - 1) d
        const double ex = huge ? 0.5 : 0.5 + (scale - 1.) * 3., ey = huge ? -0.25 : -0.25 + (scale - 1.) * 2.;
        check(tx == ex && ty == ey, "Translate (%g, %g) (expected (%g, %g))", tx, ty, ex, ey);
        p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    }
}

// SeNoise's X Rotate and Y Rotate (#731) and its sample position on the 8x8 image of renderSeNoise(): the Noise type,
// replacing RGBA with the noise times the ramp's second colour (white, no ramp), against a model written independently
// of SeNoise.cpp. The default transform is the identity, and the depth is z = Z0. Version 2 samples the noise as
// NoiseOFX: the pixel (x, y) is at (u, v) = (x, y) / size, turned by Rx(-xRotate) Ry(-yRotate) (u, v, z), about Y
// first. Version 1 keeps its plane: the pixel is at (u, v) = (x + 1, y + 1) / size (its processor adds half a pixel,
// the pixel centre, to the half pixel of its matrix's toCanonical), turned by rotY * rotX (u, v, z), with
// rotX = Rx(-xRotate) and rotY = Pi Ry(-yRotate), Pi the permutation (x, y, z) -> (y, z, x).
void
testSeNoiseRotation()
{
    const double size = 3., xRotate = 30., yRotate = 50., z0 = 0.3;
    const auto params = [&](Effect& ctx) {
        setOverrideInt(&ctx, "noiseType", 1); // Noise
        setOverrideInt(&ctx, "replace", 1);
        setOverrideInt(&ctx, "rampType", 5); // None
        ctx.params["rampColor1"].hasOv = true;
        ctx.params["rampColor1"].ov.d = { 1., 1., 1., 1. };
        ctx.params["XRotate"].hasOv = true;
        ctx.params["XRotate"].ov.d = { xRotate };
        ctx.params["YRotate"].hasOv = true;
        ctx.params["YRotate"].ov.d = { yRotate };
        ctx.params["noiseZ"].hasOv = true;
        ctx.params["noiseZ"].ov.d = { z0 };
    };
    const double ax = xRotate * OFXS_PI / 180., ay = yRotate * OFXS_PI / 180.;
    const double cx = std::cos(ax), sx = std::sin(ax), cy = std::cos(ay), sy = std::sin(ay);
    // the lattice point of the pixel (x, y), with the rotation of version rotationMajor at the sample position of
    // version positionMajor
    const auto point = [&](int rotationMajor, int positionMajor, int x, int y) -> std::array<double, 3> {
        const double offset = (positionMajor >= 2) ? 0. : 1.;
        const double u = (x + offset) / size, v = (y + offset) / size, z = z0;
        if (rotationMajor >= 2) {
            // Ry(-yRotate), then Rx(-xRotate)
            const double u1 = cy * u - sy * z, z1 = sy * u + cy * z;

            return { u1, cx * v + sx * z1, -sx * v + cx * z1 };
        }
        // Rx(-xRotate), then Pi Ry(-yRotate)
        const double v1 = cx * v + sx * z, z1 = -sx * v + cx * z;

        return { v1, sy * u + cy * z1, cy * u - sy * z1 };
    };
    for (int major : { 2, 1 }) {
        std::printf("==== SeNoise %d: X Rotate and Y Rotate, %s ====\n", major,
                    major >= 2 ? "Rx(-xRotate) Ry(-yRotate) at the pixel (x, y) (NoiseOFX's plane)"
                               : "rotY * rotX at (x + 1, y + 1) (version 1's, kept)");
        OfxPlugin* p = findPlugin(kPluginIdentifierSeNoise, major);
        Effect describeEffect;
        if (!p) {
            check(false, "SeNoise %d not found", major);

            continue;
        }
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
            check(false, "SeNoise %d: load/describe", major);

            continue;
        }
        std::vector<float> px;
        const OfxStatus st = renderSeNoise(p, size, 1., &px, params);
        check(ok(st), "render = %d", st);
        if (ok(st)) {
            const int W = 8, H = 8;
            const int other = (major >= 2) ? 1 : 2;
            // the largest difference with the model of a rotation and a sample position
            const auto worst = [&](int rotationMajor, int positionMajor) {
                float d = 0.f;
                for (int y = 0; y < H; ++y) {
                    for (int x = 0; x < W; ++x) {
                        const std::array<double, 3> at = point(rotationMajor, positionMajor, x, y);
                        double n = 0.;
                        SeExpr::Noise<3, 1>(at.data(), &n);
                        d = (std::max)(d, std::fabs(px[(y * W + x) * 4] - (float)(0.5 * n + 0.5)));
                    }
                }

                return d;
            };
            const float model = worst(major, major), otherRotation = worst(other, major), otherPosition = worst(major, other);
            check(model <= 1e-6f, "the model: largest difference %g (expected at most 1e-6)", model);
            check(otherRotation > 1e-3f, "the other version's rotation: largest difference %g (expected more than 1e-3)", otherRotation);
            check(otherPosition > 1e-3f, "the other version's sample position: largest difference %g (expected more than 1e-3)", otherPosition);
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

// The bounds of SeExprNoiseRange.h at their edges: SeExpr's int lattice index is defined for -2^31 <= x < 2^31 - 1, its
// cell noise's uint32_t index for x < 2^32, less one unit each; FBM's octave k + 1 is at 2 p_k + 1234 (lacunarity 2),
// so SeGrain's two octaves are in range for -(2^30 + 616.5) <= p < 2^30 - 618, where Natron 2.5.0's SeGrain was
// defined for -(2^30 + 617) <= p < 2^30 - 617.5
void
testSeExprNoiseBounds()
{
    std::printf("==== SeExprNoiseRange.h: the bounds at their edges ====\n");
    using OFX::IO::kSeExprCellBounds;
    using OFX::IO::seexprFBMOctavesInRange;
    using OFX::IO::seexprNoiseInRange;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const struct {
        double x;
        bool lattice;
        bool cell;
    } cases[] = {
        { 0., true, true },
        { 2147483645.5, true, true },
        { 2147483646., false, true },
        { -2147483647., true, true },
        { -2147483647.5, false, false },
        { 4294967294.5, false, true },
        { 4294967295., false, false },
        { nan, false, false },
    };
    for (const auto& c : cases) {
        const double p[3] = { 0., c.x, 0. };
        check(seexprNoiseInRange(p) == c.lattice, "lattice index at %.17g: %s", c.x, c.lattice ? "in range" : "out of range");
        check(seexprNoiseInRange(p, 0., kSeExprCellBounds) == c.cell, "cell index at %.17g: %s", c.x, c.cell ? "in range" : "out of range");
    }
    const double p1[3] = { 2147483645.5 - 10., 0., 0. };
    check(!seexprNoiseInRange(p1, 10.5) && seexprNoiseInRange(p1, 10.), "a margin applies to both sides of the coordinate");
    const struct {
        double p;
        int octaves;
    } grain[] = {
        { 1073741205.5, 2 },
        { 1073741206., 1 },
        { -1073742440.5, 2 },
        { -1073742441., 1 },
        { 1e15, 0 },
        { nan, 0 },
    };
    for (const auto& g : grain) {
        const double p[3] = { g.p, 0., 0. };
        const int n = seexprFBMOctavesInRange(p, 2, 2.);
        check(n == g.octaves, "SeGrain's two octaves at p = %.17g: %d in range (expected %d)", g.p, n, g.octaves);
    }
}

// SeNoise where a coordinate of the noise would overflow SeExpr's lattice index (SeExprNoiseRange.h), both versions,
// on the 8x8 image of renderSeNoise() with a noise size of 3 (coordinates below 4 in magnitude): a Z0 of 1e15 gives the
// noise 0, so the Noise type renders 0.5 (replace, the ramp's second colour white); FBM with 1000 octaves sums only the
// 21 octaves in range, the octave k at 2^k p + 1234 (2^k - 1) (gain 1, so that the 21st counts), as 21 octaves do.
void
testSeNoiseOutOfRange()
{
    const auto base = [](Effect& ctx, int type) {
        setOverrideInt(&ctx, "noiseType", type); // 1: Noise, 2: FBM
        setOverrideInt(&ctx, "replace", 1);
        setOverrideInt(&ctx, "rampType", 5); // None
        ctx.params["rampColor1"].hasOv = true;
        ctx.params["rampColor1"].ov.d = { 1., 1., 1., 1. };
    };
    for (int major : { 2, 1 }) {
        OfxPlugin* p = findPlugin(kPluginIdentifierSeNoise, major);
        Effect describeEffect;
        if (!p) {
            check(false, "SeNoise %d not found", major);

            continue;
        }
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
            check(false, "SeNoise %d: load/describe", major);

            continue;
        }
        std::printf("==== SeNoise %d, Z0 1e15: the noise is 0 (Noise renders 0.5) ====\n", major);
        std::vector<float> px;
        OfxStatus st = renderSeNoise(p, 3., 1., &px, [&](Effect& ctx) {
            base(ctx, 1);
            ctx.params["noiseZ"].hasOv = true;
            ctx.params["noiseZ"].ov.d = { 1e15 };
        });
        int notHalf = 0;
        for (const float v : px) {
            notHalf += (v == 0.5f) ? 0 : 1;
        }
        check(ok(st) && (notHalf == 0), "render = %d, %d values that are not 0.5 (expected 0)", st, notHalf);

        std::printf("==== SeNoise %d, FBM with 1000 octaves: the 21 octaves in range ====\n", major);
        std::vector<float> fbm[3];
        const int octaves[3] = { 1000, 21, 20 };
        bool rendered = true;
        for (int k = 0; k < 3; ++k) {
            st = renderSeNoise(p, 3., 1., &fbm[k], [&](Effect& ctx) {
                base(ctx, 2);
                setOverrideInt(&ctx, "fbmOctaves", octaves[k]);
                ctx.params["fbmGain"].hasOv = true;
                ctx.params["fbmGain"].ov.d = { 1. };
            });
            rendered = rendered && ok(st);
        }
        const int notFinite = countNotFinite(fbm[0]);
        check(rendered && (notFinite == 0), "renders ok, %d values that are not finite (expected 0)", notFinite);
        check(rendered && (fbm[0] == fbm[1]), "1000 octaves render as 21");
        check(rendered && (fbm[1] != fbm[2]), "21 octaves differ from 20 (the 21st is in range)");

        for (const double fbmScale : { 0., 0.5 }) {
            std::printf("==== SeNoise %d, Voronoi at Z0 1e15, FBM Scale %g: the noise is 0 ====\n", major, fbmScale);
            std::vector<float> vor;
            st = renderSeNoise(p, 3., 1., &vor, [&](Effect& ctx) {
                base(ctx, 4); // Voronoi
                ctx.params["noiseZ"].hasOv = true;
                ctx.params["noiseZ"].ov.d = { 1e15 };
                ctx.params["fbmScale"].hasOv = true;
                ctx.params["fbmScale"].ov.d = { fbmScale };
            });
            int notZero = 0;
            for (const float v : vor) {
                notZero += (v == 0.f) ? 0 : 1;
            }
            check(ok(st) && (notZero == 0), "render = %d, %d values that are not 0 (expected 0)", st, notZero);
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

// SeNoise: a noise size of 0 or a render scale of 0 gives finite values; any positive size is used as is
void
testSeNoise()
{
    OfxPlugin* p = findPlugin(kPluginIdentifierSeNoise);
    if (!p) {
        check(false, "%s not found", kPluginIdentifierSeNoise);

        return;
    }
    Effect describeEffect;
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
        check(false, "load/describe");

        return;
    }
    std::vector<float> pixels;
    // the sizes and render scales that divided by zero, or by a denormal (#176)
    const struct {
        const char* title;
        double size;
        double scale;
    } noNaN[] = {
        { "noise size 0", 0., 1. },
        { "render scale 0", 350., 0. },
        { "a denormal noise size (1e-310)", 1e-310, 1. },
    };
    OfxStatus st = kOfxStatOK;
    int notFinite = 0;
    for (const auto& c : noNaN) {
        std::printf("==== SeNoise, %s: no NaN ====\n", c.title);
        st = renderSeNoise(p, c.size, c.scale, &pixels);
        notFinite = countNotFinite(pixels);
        check(ok(st) && notFinite == 0, "render = %d, %d values that are not finite (expected 0)", st, notFinite);
    }
    // (#176)
    std::printf("==== SeNoise, a positive size below 0.001 is used as is ====\n");
    std::vector<float> small, min;
    OfxStatus st1 = renderSeNoise(p, 0.0005, 1., &small);
    OfxStatus st2 = renderSeNoise(p, 0.001, 1., &min);
    check(ok(st1) && ok(st2) && small != min, "size 0.0005 and size 0.001 give different images");
    testSeNoiseResetCenter(p);
    testSeNoiseResetCenterTranslate(p);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    std::printf("==== SeGrain, render scale 0: no NaN ====\n");
    p = findPlugin(kPluginIdentifierSeGrain);
    Effect describeGrain;
    if (!p) {
        check(false, "%s not found", kPluginIdentifierSeGrain);

        return;
    }
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeGrain), nullptr, nullptr))) {
        check(false, "load/describe");

        return;
    }
    st = renderSeNoise(p, -1., 0., &pixels);
    notFinite = countNotFinite(pixels);
    check(ok(st) && notFinite == 0, "render = %d, %d values that are not finite (expected 0)", st, notFinite);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
}

// SeNoise and SeGrain on the layouts and depths that they describe, on a flat Source (8x8 pixels, the filter context):
// - XY and Alpha (SeGrain describes no Alpha, but renders it if a host gives it), in float: the render succeeds with
//   finite values; at Mix 0, and with the Process checkboxes of SeNoise off, the Output is the Source (SeNoise's
//   Alpha was 0 everywhere: the alpha went to the fourth component, and the mix wrote the first); at Mix 1, SeNoise's
//   processed channels follow its noise, 0.5 (1 - n) + n towards its default colour 1 (Replace off): they vary over the
//   image, and stay in [0.5, 1]; SeGrain's X and Y vary, and its Alpha is the Source's;
// - 8 and 16 bits, RGBA, at Mix 1 and 0.5, and SeNoise's Alpha at 8 bits: the Output is the float render of the same
//   Source, to the depth's rounding (both rendered 0 or 1 out of 255 or 65535 at Mix 1, and mixed that normalized value
//   with the Source's below it: the processors gave the mix normalized values where it takes the depth's)
void
testSeNoiseSeGrainComponents()
{
    for (const char* id : { kPluginIdentifierSeNoise, kPluginIdentifierSeGrain }) {
        OfxPlugin* p = findPlugin(id);
        Effect describeEffect;
        if (!p) {
            check(false, "%s not found", id);
            continue;
        }
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
            check(false, "%s: load/describe", id);
            continue;
        }
        const bool grain = !std::strcmp(id, kPluginIdentifierSeGrain);
        // (SeGrain: its default params; SeNoise: a noise size of 2 pixels, for a noise that varies over 8x8 pixels)
        const double size = grain ? -1. : 2.;
        const auto setMix = [](double mix) {
            return [mix](Effect& ctx) {
                ctx.params["mix"].hasOv = true;
                ctx.params["mix"].ov.d = { mix };
            };
        };
        const auto processOff = [](Effect& ctx) {
            for (const char* name : { kNatronOfxParamProcessR, kNatronOfxParamProcessG, kNatronOfxParamProcessB, kNatronOfxParamProcessA }) {
                setOverrideInt(&ctx, name, 0);
            }
        };
        for (const char* c : { kNatronOfxImageComponentXY, kOfxImageComponentAlpha }) {
            std::printf("==== %s: Source and Output %s ====\n", id, c);
            const int n = componentCount(c);
            const size_t count = (size_t)8 * 8 * n;
            std::vector<float> pixels;
            OfxStatus st = renderSeNoise(p, size, 1., &pixels, {}, c, 0.5f);
            int notFinite = countNotFinite(pixels);
            // each channel: its smallest and largest values
            int flat = 0, outside = 0;
            for (int k = 0; k < n; ++k) {
                float lo = INFINITY, hi = -INFINITY;
                for (size_t i = k; i < pixels.size(); i += n) {
                    lo = (std::min)(lo, pixels[i]);
                    hi = (std::max)(hi, pixels[i]);
                }
                flat += (hi - lo > 0.01f) ? 0 : 1;
                outside += (!grain && ((lo < 0.5f) || (hi > 1.f))) ? 1 : 0;
            }
            if (grain && (n == 1)) {
                // the grain is in the colour, which an Alpha image lacks: the Source's alpha
                const bool same = (pixels.size() == count) && std::all_of(pixels.begin(), pixels.end(), [](float v) { return v == 0.5f; });
                check(ok(st) && same, "%s, %s, Mix 1: render = %d, the Output is the Source's alpha (%s)", id, c, st, same ? "yes" : "no");
            } else {
                check(ok(st) && (pixels.size() == count) && (notFinite == 0) && (flat == 0) && (outside == 0),
                      "%s, %s, Mix 1: render = %d, %d values (expected %d), %d not finite, %d of %d channels constant, %d out of [0.5, 1] (expected 0)",
                      id, c, st, (int)pixels.size(), (int)count, notFinite, flat, n, outside);
            }
            std::vector<std::pair<std::string, std::function<void(Effect&)>>> identities = { { "Mix 0", setMix(0.) } };
            if (!grain) {
                identities.push_back({ "the Process checkboxes off", processOff });
            }
            for (const auto& identity : identities) {
                st = renderSeNoise(p, size, 1., &pixels, identity.second, c, 0.5f);
                const int differ = (int)std::count_if(pixels.begin(), pixels.end(), [](float v) { return v != 0.5f; });
                check(ok(st) && (pixels.size() == count) && (differ == 0), "%s, %s, %s: render = %d, %d values differ from the Source's 0.5 (expected 0)",
                      id, c, identity.first.c_str(), st, differ);
            }
        }
        struct IntCase
        {
            const char* depth;
            const char* comps;
            double mix;
        };
        std::vector<IntCase> intCases;
        for (const char* depth : { kOfxBitDepthByte, kOfxBitDepthShort }) {
            for (double mix : { 1., 0.5 }) {
                intCases.push_back({ depth, kOfxImageComponentRGBA, mix });
            }
        }
        if (!grain) {
            intCases.push_back({ kOfxBitDepthByte, kOfxImageComponentAlpha, 1. });
        }
        for (const IntCase& ic : intCases) {
            std::printf("==== %s: a %s Source and Output of depth %s, Mix %g ====\n", id, ic.comps, ic.depth, ic.mix);
            const float maxValue = !std::strcmp(ic.depth, kOfxBitDepthByte) ? 255.f : 65535.f;
            // the Source's level, as the depth gives it
            const float level = std::round(0.5f * maxValue) / maxValue;
            std::vector<float> ints, floats;
            const OfxStatus st = renderSeNoise(p, size, 1., &ints, setMix(ic.mix), ic.comps, level, ic.depth);
            const OfxStatus stf = renderSeNoise(p, size, 1., &floats, setMix(ic.mix), ic.comps, level);
            double worst = ints.size() == floats.size() ? 0. : INFINITY;
            for (size_t i = 0; i < ints.size() && i < floats.size(); ++i) {
                const double expected = (std::max)(0.f, (std::min)(1.f, floats[i]));
                worst = (std::max)(worst, std::fabs(ints[i] - expected));
            }
            // (the rounding to the depth: half a step, and the float rounding of the depth's computation)
            const double bound = 0.5 / maxValue + 1e-6;
            check(ok(st) && ok(stf) && (worst <= bound), "%s, %s %s, Mix %g: render = %d, the largest difference from the float render is %g (expected <= %g)",
                  id, ic.comps, ic.depth, ic.mix, st, worst, bound);
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

// The mask clamp test: an image of kMaskW x kMaskH pixels, and the values of its mask, some outside [0, 1]
const int kMaskW = 4, kMaskH = 2;
const float kMaskValues[kMaskW * kMaskH] = { 1.f, 2.f, 0.5f, 4.f, 0.25f, 0.f, -1.f, 0.75f };

// The source pixel i, component c, of the mask clamp test
float
maskTestSource(int i,
               int c)
{
    return (c == 3) ? 1.f : 0.2f + 0.05f * i + 0.1f * c;
}

// The output of a render of p (described) in the filter context, with the string and integer params, Mix mix and, if
// masked, an Alpha Mask of kMaskValues, into *pixels. Returns the render status.
OfxStatus
renderMasked(OfxPlugin* p,
             const std::vector<std::pair<const char*, std::string>>& strings,
             const std::vector<std::pair<const char*, int>>& ints,
             double mix,
             bool masked,
             std::vector<float>* pixels)
{
    Effect ctx;
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        return kOfxStatFailed;
    }
    for (const auto& sv : strings) {
        setOverrideString(&ctx, sv.first, sv.second);
    }
    for (const auto& iv : ints) {
        setOverrideInt(&ctx, iv.first, iv.second);
    }
    ctx.params["mix"].hasOv = true;
    ctx.params["mix"].ov.d = { mix };
    setOverrideInt(&ctx, "maskInvert", 0);
    setOverrideInt(&ctx, "mask", 1); // Apply Mask (if the host has it)
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
    Clip* mask = ctx.clips["Mask"];
    if (!src || !out || !mask) {
        std::printf("  no Source, Output or Mask clip\n");

        return kOfxStatFailed;
    }
    src->connected = true;
    out->connected = true;
    mask->connected = masked;
    setupClipImage(src, kMaskW, kMaskH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(out, kMaskW, kMaskH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(mask, kMaskW, kMaskH, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
    float* sp = reinterpret_cast<float*>(src->buffer.data());
    float* mp = reinterpret_cast<float*>(mask->buffer.data());
    for (int i = 0; i < kMaskW * kMaskH; ++i) {
        for (int c = 0; c < 4; ++c) {
            sp[4 * i + c] = maskTestSource(i, c);
        }
        mp[i] = kMaskValues[i];
    }
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, kMaskW, kMaskH, 100, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        return kOfxStatFailed;
    }
    PropSet a = makeRenderInArgs(1., kMaskW, kMaskH);
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    const float* px = reinterpret_cast<const float*>(out->buffer.data());
    pixels->assign(px, px + (size_t)kMaskW * kMaskH * 4);
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return st;
}

// The mask clamp: with Mix 0.5 and a mask m, the output is the source plus w times the effect (the output with Mix 1
// and no mask, minus the source), where w is 0.5 m clamped to [0, 1] in the current major version, and 0.5 m in the
// one before it
void
testMaskClamp()
{
    const struct {
        const char* id;
        unsigned int major; // the current major version
        std::vector<std::pair<const char*, std::string>> strings;
        std::vector<std::pair<const char*, int>> ints;
    } plugins[] = {
        { kPluginIdentifier, 3, { { "script", "[0.9, 0.1, 0.3]" } }, { { "validate", 1 } } },
        { "fr.inria.openfx.SeExprSimple", 3, { { "rExpr", "0.9" }, { "gExpr", "0.1" }, { "bExpr", "0.3" } }, { { "validate", 1 } } },
        { kPluginIdentifierSeGrain, 2, {}, {} },
        { kPluginIdentifierSeNoise, 2, {}, {} },
    };
    const double kMix = 0.5;
    for (const auto& pl : plugins) {
        for (const unsigned int major : { pl.major, pl.major - 1 }) {
            const bool clamp = (major == pl.major);
            std::printf("==== %s %u: Mix %g and a mask outside [0, 1], the mask weight %s ====\n", pl.id, major, kMix,
                        clamp ? "clamped" : "not clamped");
            OfxPlugin* p = findPlugin(pl.id, (int)major);
            if (!p) {
                check(false, "%s %u not found", pl.id, major);
                continue;
            }
            Effect describeEffect;
            p->setHost(&gOfxHost);
            if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
                check(false, "load/describe");
                continue;
            }
            std::vector<float> full, masked;
            const OfxStatus st1 = renderMasked(p, pl.strings, pl.ints, 1., false, &full);
            const OfxStatus st2 = renderMasked(p, pl.strings, pl.ints, kMix, true, &masked);
            check(ok(st1) && ok(st2), "renders = %d, %d", st1, st2);
            if (ok(st1) && ok(st2)) {
                // does the effect change the pixels of mask 4 and -1 (else the test checks nothing there)?
                bool changed4 = false, changedNegative = false;
                for (int i = 0; i < kMaskW * kMaskH; ++i) {
                    const float w = (float)kMix * kMaskValues[i];
                    const float k = clamp ? (std::max)(0.f, (std::min)(w, 1.f)) : w;
                    for (int c = 0; c < 4; ++c) {
                        const float s = maskTestSource(i, c);
                        const float effect = full[4 * i + c] - s;
                        changed4 = changed4 || ((kMaskValues[i] == 4.f) && (std::fabs(effect) > 1e-3f));
                        changedNegative = changedNegative || ((kMaskValues[i] < 0.f) && (std::fabs(effect) > 1e-3f));
                        const float expected = s + k * effect;
                        check(std::fabs(masked[4 * i + c] - expected) <= 1e-5f, "pixel %d (mask %g), channel %d: %g, expected %g", i,
                              kMaskValues[i], c, masked[4 * i + c], expected);
                    }
                }
                check(changed4, "the effect changes the pixel of mask 4");
                check(changedNegative, "the effect changes the pixel of mask -1");
            }
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }
}

// isIdentity decides on Mix as the render does, which clamps it to [0, 1] (eMixClamp): SeGrain and SeNoise are the
// Source at a Mix of 0 or less (which a host that doesn't enforce Mix's hard range [0, 1] may give), not above 0
// (#639: a Mix below 0 was not an identity)
void
testMixIdentity()
{
    const struct { double mix; bool identity; } cases[] = { { -0.5, true }, { 0., true }, { 0.5, false }, { 2., false } };
    for (const char* id : { kPluginIdentifierSeGrain, kPluginIdentifierSeNoise }) {
        OfxPlugin* p = findPlugin(id);
        if (!p) {
            check(false, "%s not found", id);
            continue;
        }
        Effect describeEffect;
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
            check(false, "load/describe");
            continue;
        }
        for (const auto& c : cases) {
            std::printf("==== %s, Mix %g: %s ====\n", id, c.mix, c.identity ? "the Source (identity)" : "not an identity");
            Effect ctx;
            PropSet inArgs;
            pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
            if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
                check(false, "describeInContext");
                continue;
            }
            ctx.params["mix"].hasOv = true;
            ctx.params["mix"].ov.d = { c.mix };
            ctx.clips[kOfxImageEffectSimpleSourceClipName]->connected = true;
            ctx.clips[kOfxImageEffectOutputClipName]->connected = true;
            Effect inst;
            inst.delegate = &ctx;
            setInstanceProps(inst, kMaskW, kMaskH, 100, kOfxImageEffectContextFilter);
            if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
                check(false, "createInstance");
                continue;
            }
            PropSet a;
            pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
            pSetString(PH(&a), kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
            int win[4] = { 0, 0, kMaskW, kMaskH };
            pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, win);
            double rs[2] = { 1., 1. };
            pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
            PropSet o;
            const OfxStatus st = p->mainEntry(kOfxImageEffectActionIsIdentity, EH(inst), PH(&a), PH(&o));
            check(st == (c.identity ? kOfxStatOK : kOfxStatReplyDefault), "isIdentity = %d", st);
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

// SeGrain (#653). Version 2 samples SeExpr's FBM at Rx(-a) Ry(-a) (x / (rs w), y / (rs h), t + (1 + c) seed + i / 2)
// at the pixel (x, y), a = 45 i degrees, rs the render scale, (w, h) the 2-D size of channel c, and weights the grain
// by the Source's alpha clamped to [0, 1] (Apply Only Through Alpha), as the reference's Grain; version 1 (obsolete)
// keeps its output (a permuted rotation in the other order, at the pixel centres, no alpha mask).

// The FBM of version 2 at the pixel (x, y): the model of the render, written independently of SeGrain.cpp
double
segrainModelNoise(int x,
                  int y,
                  int c,
                  const double size[2],
                  double irregularity,
                  double seed,
                  double time,
                  double renderScale,
                  double par = 1.)
{
    const double a = irregularity * 45. * OFXS_PI / 180.;
    const double ca = std::cos(a), sa = std::sin(a);
    // the width is in square pixels: a pixel is par square pixels wide
    const double u = x * par / (renderScale * size[0]), v = y / (renderScale * size[1]);
    const double z = time + (1 + c) * seed + irregularity / 2.;
    // Ry(-a), then Rx(-a)
    const double u1 = ca * u - sa * z, z1 = sa * u + ca * z;
    double in[3] = { u1, ca * v + sa * z1, -sa * v + ca * z1 };
    double r = 0.;
    SeExpr::FBM<3, 1, false>(in, &r, 2, 2., 0.5);

    return r;
}

// The Source of the SeGrain tests, at the pixel (x, y), component c (3 is alpha)
using GrainSource = std::function<float(int, int, int)>;
using GrainParams = std::function<void(Effect&)>;
// The Mask of the SeGrain tests, at the pixel (x, y)
using GrainMask = std::function<float(int, int)>;

// Render SeGrain (described, of the major of p) in the filter context: a Source of w x h pixels of src with components
// comps (RGBA or RGB), at time t and render scale rs, with the params set by setParams and, if mask is set, a Mask of
// it (Apply Mask on), into *pixels; without connectSource, the Source is disconnected (the output has comps); par is
// the pixel aspect ratio of the clips. Returns the render status.
OfxStatus
renderGrain(OfxPlugin* p,
            const char* comps,
            int w,
            int h,
            const GrainSource& src,
            const GrainParams& setParams,
            double t,
            double rs,
            std::vector<float>* pixels,
            const GrainMask& mask = GrainMask(),
            bool connectSource = true,
            double par = 1.)
{
    Effect ctx;
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        return kOfxStatFailed;
    }
    setParams(ctx);
    Clip* srcClip = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
    srcClip->connected = connectSource;
    out->connected = true;
    setupClipImage(srcClip, w, h, comps, kOfxBitDepthFloat, false);
    setupClipImage(out, w, h, comps, kOfxBitDepthFloat, false);
    for (Clip* c : { srcClip, out }) {
        pSetDouble(PH(&c->props), kOfxImagePropPixelAspectRatio, 0, par);
        pSetDouble(PH(&c->image), kOfxImagePropPixelAspectRatio, 0, par);
    }
    const int n = (std::strcmp(comps, kOfxImageComponentRGBA) == 0) ? 4 : 3;
    float* sp = reinterpret_cast<float*>(srcClip->buffer.data());
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < n; ++c) {
                sp[(y * w + x) * n + c] = src(x, y, c);
            }
        }
    }
    if (mask) {
        Clip* maskClip = ctx.clips["Mask"];
        if (!maskClip) {
            return kOfxStatFailed;
        }
        setOverrideInt(&ctx, "maskInvert", 0);
        setOverrideInt(&ctx, "mask", 1); // Apply Mask (if the host has it)
        maskClip->connected = true;
        setupClipImage(maskClip, w, h, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
        float* mp = reinterpret_cast<float*>(maskClip->buffer.data());
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                mp[y * w + x] = mask(x, y);
            }
        }
    }
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, w, h, 100, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        return kOfxStatFailed;
    }
    PropSet a = makeRenderInArgs(t, w, h);
    double scale[2] = { rs, rs };
    pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, scale);
    pSetDoubleN(PH(&out->image), kOfxImageEffectPropRenderScale, 2, scale);
    pSetDoubleN(PH(&srcClip->image), kOfxImageEffectPropRenderScale, 2, scale);
    if (mask) {
        pSetDoubleN(PH(&ctx.clips["Mask"]->image), kOfxImageEffectPropRenderScale, 2, scale);
    }
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    const float* px = reinterpret_cast<const float*>(out->buffer.data());
    pixels->assign(px, px + (size_t)w * h * n);
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return st;
}

// Version 1's output on kV1W x kV1H pixels of grainV1Source() at time 3, for each of kV1Cases: computed by the code of
// version 1 before #653 (origin/master a0e95264), which must not change. The Source's alpha varies, to show that
// version 1 has no alpha mask.
const int kV1W = 8, kV1H = 4;
const struct {
    double renderScale;
    bool defaults; // the default params (the Kodak 5248 preset), else those of grainV1Params()
} kV1Cases[] = { { 1., true }, { 0.5, false } };
const int kV1NumCases = sizeof(kV1Cases) / sizeof(kV1Cases[0]);

// The params of the second case of version 1: other sizes, an irregularity of 0 (the identity), 0.3 and 1, Black,
// Minimum and Correlation
void
grainV1Params(Effect& ctx)
{
    const char* const names[3][2] = { { "grainSizeRed", "grainIrregularityRed" },
                                      { "grainSizeGreen", "grainIrregularityGreen" },
                                      { "grainSizeBlue", "grainIrregularityBlue" } };
    const double sizes[3] = { 2.2, 1.6, 3.1 };
    const double irregularity[3] = { 0., 0.3, 1. };
    for (int c = 0; c < 3; ++c) {
        ctx.params[names[c][0]].hasOv = true;
        ctx.params[names[c][0]].ov.d = { sizes[c] };
        ctx.params[names[c][1]].hasOv = true;
        ctx.params[names[c][1]].ov.d = { irregularity[c] };
    }
    ctx.params["grainBlack"].hasOv = true;
    ctx.params["grainBlack"].ov.d = { 0.03, 0.01, 0.02 };
    ctx.params["grainMinimum"].hasOv = true;
    ctx.params["grainMinimum"].ov.d = { 0.35, 0., 0. };
    ctx.params["colorCorr"].hasOv = true;
    ctx.params["colorCorr"].ov.d = { 0.5 };
}
float
grainV1Source(int x,
              int y,
              int c)
{
    return (c == 3) ? 0.25f * (float)((x + y) % 5) : 0.3f + 0.05f * x + 0.03f * y + 0.1f * c;
}
const float kSeGrainV1Expected[kV1NumCases * kV1W * kV1H * 4] = {
#include "seexpr_test_segrain_v1.inc"
};

void
testSeGrain()
{
    const bool printV1 = std::getenv("SEEXPR_TEST_PRINT_SEGRAIN_V1") != nullptr;
    // version 1: its output is unchanged
    {
        std::printf("==== SeGrain 1: the output of version 1 is unchanged ====\n");
        OfxPlugin* p = findPlugin(kPluginIdentifierSeGrain, 1);
        Effect describeEffect;
        if (p) {
            p->setHost(&gOfxHost);
        }
        if (!p || !ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
            check(false, "SeGrain 1: load/describe");
        } else {
            for (int k = 0; k < kV1NumCases; ++k) {
                std::vector<float> px;
                const OfxStatus st = renderGrain(p, kOfxImageComponentRGBA, kV1W, kV1H, grainV1Source,
                                                 kV1Cases[k].defaults ? GrainParams([](Effect&) {}) : GrainParams(grainV1Params),
                                                 3., kV1Cases[k].renderScale, &px);
                check(ok(st), "render = %d", st);
                if (printV1) {
                    std::printf("// case %d: render scale %g, %s\n", k, kV1Cases[k].renderScale,
                                kV1Cases[k].defaults ? "the default params" : "grainV1Params()");
                    for (size_t i = 0; i < px.size(); ++i) {
                        std::printf("%.9g,%s", px[i], (i % 4 == 3) ? "\n" : " ");
                    }
                } else if (ok(st)) {
                    // within 4 ulp (fused multiply-adds may differ between compilers, G50)
                    float worst = 0.f;
                    for (size_t i = 0; i < px.size(); ++i) {
                        const float e = kSeGrainV1Expected[k * kV1W * kV1H * 4 + i];
                        worst = (std::max)(worst, std::fabs(px[i] - e) / ((std::max)(1.f, std::fabs(e)) * FLT_EPSILON));
                    }
                    check(worst <= 4.f, "version 1's output, case %d (render scale %g): largest difference %g ulp from before #653 (expected at most 4)",
                          k, kV1Cases[k].renderScale, worst);
                }
            }
            Effect ctx;
            PropSet inArgs;
            pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
            p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr);
            check(ctx.params.count("maskGrain") == 0 && ctx.params["grainSizeRed"].type == kOfxParamTypeDouble,
                  "version 1 has no alpha mask and one size per channel");
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }
    if (printV1) {
        return;
    }

    OfxPlugin* p = findPlugin(kPluginIdentifierSeGrain, 2);
    Effect describeEffect;
    if (!p) {
        check(false, "SeGrain 2 not found");

        return;
    }
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
        check(false, "SeGrain 2: load/describe");

        return;
    }

    // version 2 against the model, at render scales 1 and 0.5: red has a 2-D size, green irregularity 0, blue 1.3
    const double sizes[3][2] = { { 3.3, 2.1 }, { 2.9, 2.9 }, { 1.7, 4.2 } };
    const double irregularity[3] = { 0.6, 0., 1.3 };
    const double intensity[3] = { 0.5, 0.6, 1.2 };
    const double black[3] = { 0.01, 0.02, 0. };
    const double seed = 134., time = 3.;
    const int W = 24, H = 16;
    const GrainSource flat = [](int x, int y, int c) { return (c == 3) ? 1.f : 0.2f + 0.02f * x + 0.01f * y + 0.1f * c; };
    const GrainParams params = [&](Effect& ctx) {
        const char* const names[3][3] = { { "grainSizeRed", "grainIrregularityRed", "grainIntensityRed" },
                                          { "grainSizeGreen", "grainIrregularityGreen", "grainIntensityGreen" },
                                          { "grainSizeBlue", "grainIrregularityBlue", "grainIntensityBlue" } };
        for (int c = 0; c < 3; ++c) {
            ctx.params[names[c][0]].hasOv = true;
            ctx.params[names[c][0]].ov.d = { sizes[c][0], sizes[c][1] };
            ctx.params[names[c][1]].hasOv = true;
            ctx.params[names[c][1]].ov.d = { irregularity[c] };
            ctx.params[names[c][2]].hasOv = true;
            ctx.params[names[c][2]].ov.d = { intensity[c] };
        }
        ctx.params["grainBlack"].hasOv = true;
        ctx.params["grainBlack"].ov.d = { black[0], black[1], black[2] };
        ctx.params["grainSeed"].hasOv = true;
        ctx.params["grainSeed"].ov.d = { seed };
    };
    for (const double rs : { 1., 0.5 }) {
        std::printf("==== SeGrain 2, render scale %g: the noise at Rx(-a) Ry(-a) (x / w, y / h, z) at the pixel (x, y), a 2-D size ====\n", rs);
        std::vector<float> px;
        const OfxStatus st = renderGrain(p, kOfxImageComponentRGBA, W, H, flat, params, time, rs, &px);
        check(ok(st), "render = %d", st);
        if (!ok(st)) {
            continue;
        }
        float worst = 0.f, worstIdentity = 0.f;
        bool alphaKept = true;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                for (int c = 0; c < 3; ++c) {
                    const double v = flat(x, y, c);
                    const double f = segrainModelNoise(x, y, c, sizes[c], irregularity[c], seed, time, rs);
                    const float expected = (float)(std::max)(0., v + f * (v * intensity[c] + black[c]));
                    worst = (std::max)(worst, std::fabs(px[(y * W + x) * 4 + c] - expected));
                    if (c == 1) {
                        // irregularity 0: no rotation, the noise at (x / w, y / h, z)
                        double in[3] = { x / (rs * sizes[1][0]), y / (rs * sizes[1][1]), time + 2. * seed };
                        double r = 0.;
                        SeExpr::FBM<3, 1, false>(in, &r, 2, 2., 0.5);
                        const float e = (float)(std::max)(0., v + r * (v * intensity[c] + black[c]));
                        worstIdentity = (std::max)(worstIdentity, std::fabs(px[(y * W + x) * 4 + c] - e));
                    }
                }
                alphaKept = alphaKept && (px[(y * W + x) * 4 + 3] == 1.f);
            }
        }
        check(alphaKept, "the alpha is the Source's");
        check(worst <= 1e-5f, "the model: largest difference %g (expected at most 1e-5)", worst);
        check(worstIdentity <= 1e-5f, "irregularity 0 is the identity transform: largest difference %g (expected at most 1e-5)", worstIdentity);
        // at irregularity 0, z = 3 + 2 * 134 is an integer: the pixel (0, 0) is a lattice point, where the noise is 0
        // (sampled at the pixel centre, it was not)
        check(px[1] == flat(0, 0, 1), "the pixel (0, 0) is sampled at (0, 0), a lattice point: green %.9g, the Source's %.9g", px[1], flat(0, 0, 1));
    }

    // the pixel aspect ratio (#777): the width is in square pixels, so at PAR 2 a grain spans half as many pixels
    // along x (as openfx-misc's Grain; the reference's Grain ignores the pixel aspect ratio), at render scales 1 and
    // 0.5
    for (const double rs : { 1., 0.5 }) {
        std::printf("==== SeGrain 2, PAR 2, render scale %g: the noise at Rx(-a) Ry(-a) (x par / w, y / h, z) ====\n", rs);
        const double par = 2.;
        std::vector<float> px;
        const OfxStatus st = renderGrain(p, kOfxImageComponentRGBA, W, H, flat, params, time, rs, &px, GrainMask(), true, par);
        check(ok(st), "render = %d", st);
        if (ok(st)) {
            float worst = 0.f;
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    for (int c = 0; c < 3; ++c) {
                        const double v = flat(x, y, c);
                        const double f = segrainModelNoise(x, y, c, sizes[c], irregularity[c], seed, time, rs, par);
                        const float expected = (float)(std::max)(0., v + f * (v * intensity[c] + black[c]));
                        worst = (std::max)(worst, std::fabs(px[(y * W + x) * 4 + c] - expected));
                    }
                }
            }
            check(worst <= 1e-5f, "the model at PAR 2: largest difference %g (expected at most 1e-5)", worst);
        }
    }

    // a width or a height of 0 (#777): no grain in that channel (it was clamped to 0.001, a grain smaller than a
    // pixel), as the reference's Grain (openfx-misc's Grain parity case "green size 0"); with Correlation, a channel
    // without grain stays without grain, and adds no grain to the luminance that the others are mixed with
    for (const double colorCorr : { 0., 0.5 }) {
        std::printf("==== SeGrain 2, green width 0, blue height 0, Correlation %g: no grain in green and blue ====\n", colorCorr);
        const GrainParams zeroParams = [&](Effect& ctx) {
            params(ctx);
            ctx.params["grainSizeGreen"].ov.d = { 0., sizes[1][1] };
            ctx.params["grainSizeBlue"].ov.d = { sizes[2][0], 0. };
            ctx.params["colorCorr"].hasOv = true;
            ctx.params["colorCorr"].ov.d = { colorCorr };
        };
        std::vector<float> px;
        const OfxStatus st = renderGrain(p, kOfxImageComponentRGBA, W, H, flat, zeroParams, time, 1., &px);
        check(ok(st), "render = %d", st);
        if (ok(st)) {
            bool noGrain = true;
            float worstRed = 0.f;
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    noGrain = noGrain && (px[(y * W + x) * 4 + 1] == flat(x, y, 1)) && (px[(y * W + x) * 4 + 2] == flat(x, y, 2));
                    // red: its noise mixed with the Rec. 709 luminance of (red's noise, 0, 0)
                    const double v = flat(x, y, 0);
                    const double f = segrainModelNoise(x, y, 0, sizes[0], irregularity[0], seed, time, 1.);
                    const double r = f * (1. - colorCorr) + 0.2126 * f * colorCorr;
                    const float expected = (float)(std::max)(0., v + r * (v * intensity[0] + black[0]));
                    worstRed = (std::max)(worstRed, std::fabs(px[(y * W + x) * 4] - expected));
                }
            }
            check(noGrain, "green and blue are the Source's");
            check(worstRed <= 1e-5f, "red, the model: largest difference %g (expected at most 1e-5)", worstRed);
        }
    }

    // the grain of Correlation 1 is the Rec. 709 luminance of the three channels' noises, independent and of the same
    // strength: its standard deviation is 0.7496 times one channel's, which the Digital Noise preset's intensity (0.216,
    // fitted at 0.162 without Correlation) makes up for (#653). The values are gPresets' Digital Noise row and its
    // fitted intensity (SeGrain.cpp): update them with a refit of the presets.
    {
        std::printf("==== SeGrain 2: Digital Noise, Correlation 1 at intensity 0.216, as strong as Correlation 0 at 0.162 ====\n");
        const int N = 256;
        const GrainSource grey = [](int, int, int c) { return (c == 3) ? 1.f : 0.5f; };
        const auto digitalNoise = [](double m, double corr) {
            return [=](Effect& ctx) {
                const char* const names[3][3] = { { "grainSizeRed", "grainIrregularityRed", "grainIntensityRed" },
                                                  { "grainSizeGreen", "grainIrregularityGreen", "grainIntensityGreen" },
                                                  { "grainSizeBlue", "grainIrregularityBlue", "grainIntensityBlue" } };
                const double size[3] = { 1.92, 1.93, 1.94 };
                for (int c = 0; c < 3; ++c) {
                    ctx.params[names[c][0]].hasOv = true;
                    ctx.params[names[c][0]].ov.d = { size[c], size[c] };
                    ctx.params[names[c][1]].hasOv = true;
                    ctx.params[names[c][1]].ov.d = { 0.3 };
                    ctx.params[names[c][2]].hasOv = true;
                    ctx.params[names[c][2]].ov.d = { m };
                }
                ctx.params["colorCorr"].hasOv = true;
                ctx.params["colorCorr"].ov.d = { corr };
            };
        };
        std::vector<float> fitted, ganged;
        const OfxStatus st0 = renderGrain(p, kOfxImageComponentRGBA, N, N, grey, digitalNoise(0.162, 0.), time, 1., &fitted);
        const OfxStatus st1 = renderGrain(p, kOfxImageComponentRGBA, N, N, grey, digitalNoise(0.216, 1.), time, 1., &ganged);
        check(ok(st0) && ok(st1), "renders = %d, %d", st0, st1);
        if (ok(st0) && ok(st1)) {
            // the standard deviation of a channel's grain (its mean is about 0)
            const auto deviation = [&](const std::vector<float>& px, int c) {
                double sum = 0., sum2 = 0.;
                for (int i = 0; i < N * N; ++i) {
                    const double g = px[i * 4 + c] - 0.5;
                    sum += g;
                    sum2 += g * g;
                }
                const double mean = sum / (N * N);
                return std::sqrt(sum2 / (N * N) - mean * mean);
            };
            bool same = true;
            for (int i = 0; i < N * N; ++i) {
                same = same && (ganged[i * 4] == ganged[i * 4 + 1]) && (ganged[i * 4] == ganged[i * 4 + 2]);
            }
            check(same, "Correlation 1: the same grain in the three channels");
            for (int c = 0; c < 3; ++c) {
                const double ratio = deviation(ganged, c) / deviation(fitted, c);
                // (65536 pixels of a grain about 2 pixels wide: a sampling error of about 1 %)
                check(std::fabs(ratio - 1.) <= 0.03, "channel %d: standard deviation ratio %.4f (expected 1 within 0.03)", c, ratio);
            }
        }
    }

    // a width of 1e-9 is clamped to 0.001, as before (a grain smaller than a pixel), and a seed of 1e15 puts the
    // noise coordinates past the range of SeExpr's int lattice index, where the grain is 0: no NaN or infinite value
    {
        const auto sizeParams = [&](double width, double seedValue) {
            return [=, &params](Effect& ctx) {
                params(ctx);
                ctx.params["grainSizeRed"].ov.d = { width, sizes[0][1] };
                ctx.params["grainSeed"].ov.d = { seedValue };
            };
        };
        std::vector<float> tiny, minimum, huge;
        const OfxStatus st0 = renderGrain(p, kOfxImageComponentRGBA, W, H, flat, sizeParams(1e-9, seed), time, 1., &tiny);
        const OfxStatus st1 = renderGrain(p, kOfxImageComponentRGBA, W, H, flat, sizeParams(0.001, seed), time, 1., &minimum);
        const OfxStatus st2 = renderGrain(p, kOfxImageComponentRGBA, W, H, flat, sizeParams(sizes[0][0], 1e15), time, 1., &huge);
        std::printf("==== SeGrain 2: a width of 1e-9, a seed of 1e15 ====\n");
        check(ok(st0) && ok(st1) && ok(st2), "renders = %d, %d, %d", st0, st1, st2);
        if (ok(st0) && ok(st1) && ok(st2)) {
            bool source = true;
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        source = source && (huge[(y * W + x) * 4 + c] == flat(x, y, c));
                    }
                }
            }
            const int notFinite = countNotFinite(tiny) + countNotFinite(huge);
            check(notFinite == 0, "%d values that are not finite (expected 0)", notFinite);
            check(tiny == minimum, "a width of 1e-9 renders as a width of 0.001");
            check(source, "a seed of 1e15: no grain (the Source)");
        }
    }

    // the alpha mask: Apply Only Through Alpha (on by default) and Invert Alpha
    {
        const float alphas[8] = { 0.f, 0.25f, 1.f, 1.5f, -0.5f, 0.75f, 0.5f, 1.f };
        const GrainSource src = [&](int x, int y, int c) { return (c == 3) ? alphas[(x + 3 * y) % 8] : 0.5f + 0.1f * c; };
        const auto maskParams = [](int maskGrain, int invert) {
            return [=](Effect& ctx) {
                if (maskGrain >= 0) {
                    setOverrideInt(&ctx, "maskGrain", maskGrain);
                }
                setOverrideInt(&ctx, "maskGrainInvert", invert);
            };
        };
        std::vector<float> full, deflt, masked, inverted, off;
        const OfxStatus st0 = renderGrain(p, kOfxImageComponentRGBA, W, H, src, maskParams(0, 0), time, 1., &full);
        const OfxStatus st1 = renderGrain(p, kOfxImageComponentRGBA, W, H, src, maskParams(-1, 0), time, 1., &deflt);
        const OfxStatus st2 = renderGrain(p, kOfxImageComponentRGBA, W, H, src, maskParams(1, 0), time, 1., &masked);
        const OfxStatus st3 = renderGrain(p, kOfxImageComponentRGBA, W, H, src, maskParams(1, 1), time, 1., &inverted);
        const OfxStatus st4 = renderGrain(p, kOfxImageComponentRGBA, W, H, src, maskParams(0, 1), time, 1., &off);
        std::printf("==== SeGrain 2: Apply Only Through Alpha (the default), Invert Alpha ====\n");
        check(ok(st0) && ok(st1) && ok(st2) && ok(st3) && ok(st4), "renders = %d, %d, %d, %d, %d", st0, st1, st2, st3, st4);
        if (ok(st0) && ok(st1) && ok(st2) && ok(st3) && ok(st4)) {
            check(deflt == masked, "Apply Only Through Alpha is on by default");
            check(off == full, "Invert Alpha changes nothing without Apply Only Through Alpha");
            float worst = 0.f;
            bool grainy = false, alphaKept = true;
            for (int i = 0; i < W * H; ++i) {
                const float a = (std::max)(0.f, (std::min)(src(i % W, i / W, 3), 1.f));
                for (int c = 0; c < 3; ++c) {
                    const float s = src(i % W, i / W, c);
                    const float g = full[4 * i + c] - s;
                    grainy = grainy || (std::fabs(g) > 1e-3f);
                    worst = (std::max)(worst, std::fabs(masked[4 * i + c] - (s + a * g)));
                    worst = (std::max)(worst, std::fabs(inverted[4 * i + c] - (s + (1.f - a) * g)));
                }
                alphaKept = alphaKept && (masked[4 * i + 3] == src(i % W, i / W, 3)) && (inverted[4 * i + 3] == src(i % W, i / W, 3));
            }
            check(alphaKept, "the alpha is the Source's");
            check(grainy, "the test image has grain");
            check(worst <= 1e-6f, "the grain weighted by the alpha clamped to [0, 1], or one minus it: largest difference %g", worst);
        }
        std::printf("==== SeGrain 2: a Source without alpha (RGB) is opaque ====\n");
        std::vector<float> rgbFull, rgbMasked, rgbInverted;
        const OfxStatus s0 = renderGrain(p, kOfxImageComponentRGB, W, H, src, maskParams(0, 0), time, 1., &rgbFull);
        const OfxStatus s1 = renderGrain(p, kOfxImageComponentRGB, W, H, src, maskParams(1, 0), time, 1., &rgbMasked);
        const OfxStatus s2 = renderGrain(p, kOfxImageComponentRGB, W, H, src, maskParams(1, 1), time, 1., &rgbInverted);
        check(ok(s0) && ok(s1) && ok(s2), "renders = %d, %d, %d", s0, s1, s2);
        if (ok(s0) && ok(s1) && ok(s2)) {
            check(rgbMasked == rgbFull, "RGB, Apply Only Through Alpha: all the grain");
            bool source = true;
            for (int i = 0; i < W * H * 3; ++i) {
                source = source && (rgbInverted[i] == src((i / 3) % W, (i / 3) / W, i % 3));
            }
            check(source, "RGB, Invert Alpha: no grain");
        }
        std::printf("==== SeGrain 2: no Source (RGB), Black: no grain through the alpha, grain from Black without it ====\n");
        {
            const auto blackParams = [&](int maskGrain, int invert) {
                return [=](Effect& ctx) {
                    maskParams(maskGrain, invert)(ctx);
                    ctx.params["grainBlack"].hasOv = true;
                    ctx.params["grainBlack"].ov.d = { 0.1, 0.1, 0.1 };
                };
            };
            std::vector<float> noSrcOff, noSrcOn, noSrcInverted;
            const OfxStatus n0 = renderGrain(p, kOfxImageComponentRGB, W, H, src, blackParams(0, 0), time, 1., &noSrcOff, GrainMask(), false);
            const OfxStatus n1 = renderGrain(p, kOfxImageComponentRGB, W, H, src, blackParams(1, 0), time, 1., &noSrcOn, GrainMask(), false);
            const OfxStatus n2 = renderGrain(p, kOfxImageComponentRGB, W, H, src, blackParams(1, 1), time, 1., &noSrcInverted, GrainMask(), false);
            check(ok(n0) && ok(n1) && ok(n2), "renders = %d, %d, %d", n0, n1, n2);
            if (ok(n0) && ok(n1) && ok(n2)) {
                bool grainy = false, none = true;
                for (int i = 0; i < W * H * 3; ++i) {
                    grainy = grainy || (noSrcOff[i] > 1e-3f);
                    none = none && (noSrcOn[i] == 0.f);
                }
                check(grainy, "without Apply Only Through Alpha: grain from Black");
                check(none, "Apply Only Through Alpha: no grain where there is no Source pixel (alpha 0)");
                check(noSrcInverted == noSrcOff, "Invert Alpha: all the grain where there is no Source pixel");
            }
        }
        std::printf("==== SeGrain 2: Apply Only Through Alpha, then the Mask input and Mix ====\n");
        const float maskValues[4] = { 0.5f, 1.f, 2.f, 0.f };
        const GrainMask mask = [&](int x, int y) { return maskValues[(x + y) % 4]; };
        const double kMix = 0.6;
        const auto mixParams = [&](Effect& ctx) {
            maskParams(1, 0)(ctx);
            ctx.params["mix"].hasOv = true;
            ctx.params["mix"].ov.d = { kMix };
        };
        std::vector<float> mixed;
        const OfxStatus sm = renderGrain(p, kOfxImageComponentRGBA, W, H, src, mixParams, time, 1., &mixed, mask);
        check(ok(sm) && ok(st0), "renders = %d, %d", sm, st0);
        if (ok(sm) && ok(st0)) {
            // the grain weighted by the alpha a, then by Mix times the mask, clamped to [0, 1] (version 2)
            float worst = 0.f;
            for (int i = 0; i < W * H; ++i) {
                const int x = i % W, y = i / W;
                const float a = (std::max)(0.f, (std::min)(src(x, y, 3), 1.f));
                const float k = (std::max)(0.f, (std::min)((float)kMix * mask(x, y), 1.f));
                for (int c = 0; c < 3; ++c) {
                    const float s = src(x, y, c);
                    worst = (std::max)(worst, std::fabs(mixed[4 * i + c] - (s + k * a * (full[4 * i + c] - s))));
                }
            }
            check(worst <= 1e-6f, "the grain weighted by the alpha, then by Mix and the Mask: largest difference %g", worst);
        }
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
}

// SeGrain 2's Analyze Sample: a render of SeGrain at known params on a flat Source of four levels, over two frames
// whose levels are in different orders, is the Sample (and each frame's flat Source its Sample Clean); pressing Analyze Sample must set the params back within the
// accuracy that SupportExt's grain fit reports for such a sample (openfx-supportext#442: the sizes within 2.5 % on a
// 512 x 512 sample, the mix within 0.03; the intensities within a few %). Also: the progress and a cancel, the messages
// and the params left alone when the sample can't be analyzed, the frame range and rectangle set when the Sample is connected, and no region of
// the Sample inputs needed by a render.
void
testSeGrainAnalyze()
{
    OfxPlugin* p = findPlugin(kPluginIdentifierSeGrain, 2);
    Effect describeEffect;
    if (!p) {
        check(false, "SeGrain 2 not found");

        return;
    }
    // the progress suite (fetched at load), for Analyze Sample's progress and cancel; none for the other tests
    struct ProgressSuite
    {
        ProgressSuite() { gProgressSuite = 2; gProgressCancelAt = -1; }
        ~ProgressSuite() { gProgressSuite = 0; gProgressCancelAt = -1; }
    } progressSuite;
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
        check(false, "SeGrain 2: load/describe");

        return;
    }

    const int W = 512, H = 512;
    const int kFrames = 2;
    const int kPresetOther = 11; // SeGrain's NUMPRESETS: the "Other" entry of Presets, after the 11 presets
    const double sizes[3][2] = { { 3.2, 2.6 }, { 2.4, 2.4 }, { 4.0, 3.4 } };
    const double irregularity[3] = { 0.6, 0.35, 0.8 };
    const double intensity[3] = { 0.5, 0.6, 0.9 };
    const double black[3] = { 0.02, 0.01, 0.03 };
    const double colorCorr = 0.3, seed = 134.;
    const char* const names[3][3] = { { "grainSizeRed", "grainIrregularityRed", "grainIntensityRed" },
                                      { "grainSizeGreen", "grainIrregularityGreen", "grainIntensityGreen" },
                                      { "grainSizeBlue", "grainIrregularityBlue", "grainIntensityBlue" } };
    // four horizontal bands, the levels of the fit's line through the amplitudes; in the second frame, in the reverse
    // order (a moving plate, whose Sample Clean differs at each frame)
    const auto flatAt = [](int frame) -> GrainSource {
        return [frame](int, int y, int c) {
            const int band = (frame == 0) ? (y * 4 / H) : (3 - y * 4 / H);
            return (c == 3) ? 1.f : 0.15f + 0.2f * (float)band + 0.02f * c;
        };
    };
    const GrainSource flat = flatAt(0);
    // the params that the analysis keeps: the irregularities, the seed, and a Minimum that clamps nothing
    const GrainParams kept = [&](Effect& ctx) {
        for (int c = 0; c < 3; ++c) {
            ctx.params[names[c][1]].hasOv = true;
            ctx.params[names[c][1]].ov.d = { irregularity[c] };
        }
        ctx.params["grainSeed"].hasOv = true;
        ctx.params["grainSeed"].ov.d = { seed };
        ctx.params["grainMinimum"].hasOv = true;
        ctx.params["grainMinimum"].ov.d = { -10., -10., -10. };
    };
    const GrainParams rendered = [&](Effect& ctx) {
        kept(ctx);
        for (int c = 0; c < 3; ++c) {
            ctx.params[names[c][0]].hasOv = true;
            ctx.params[names[c][0]].ov.d = { sizes[c][0], sizes[c][1] };
            ctx.params[names[c][2]].hasOv = true;
            ctx.params[names[c][2]].ov.d = { intensity[c] };
        }
        ctx.params["grainBlack"].hasOv = true;
        ctx.params["grainBlack"].ov.d = { black[0], black[1], black[2] };
        ctx.params["colorCorr"].hasOv = true;
        ctx.params["colorCorr"].ov.d = { colorCorr };
    };
    std::vector<std::vector<float>> frames(kFrames);
    for (int f = 0; f < kFrames; ++f) {
        if (!ok(renderGrain(p, kOfxImageComponentRGB, W, H, flatAt(f), rendered, 1. + f, 1., &frames[f]))) {
            check(false, "SeGrain 2: render of the sample at frame %d", 1 + f);
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

            return;
        }
    }

    // the instance that analyzes: Source and Sample Clean are the flat image, the Sample the renders (by frame)
    Effect ctx;
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        check(false, "SeGrain 2: describeInContext");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

        return;
    }
    for (const char* name : { "Sample", "SampleClean", "bottomLeft", "size", "sampleFrameRange", "analyzeSample" }) {
        const bool found = ctx.clips.count(name) || ctx.params.count(name);
        check(found, "SeGrain 2 has %s", name);
        if (!found) {
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

            return;
        }
    }
    kept(ctx);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
    Clip* sample = ctx.clips["Sample"];
    Clip* clean = ctx.clips["SampleClean"];
    std::vector<std::unique_ptr<Clip>> sampleFrames;
    for (Clip* c : { src, out, sample, clean }) {
        c->connected = true;
        setupClipImage(c, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
    }
    const auto fill = [&](Clip* c, const GrainSource& source) {
        float* px = reinterpret_cast<float*>(c->buffer.data());
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                for (int k = 0; k < 3; ++k) {
                    px[(y * W + x) * 3 + k] = source(x, y, k);
                }
            }
        }
    };
    fill(src, flat);
    fill(clean, flat);
    std::vector<std::unique_ptr<Clip>> cleanFrames;
    for (int f = 0; f < kFrames; ++f) {
        sampleFrames.emplace_back(new Clip);
        setupClipImage(sampleFrames.back().get(), W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        std::memcpy(sampleFrames.back()->buffer.data(), frames[f].data(), frames[f].size() * sizeof(float));
        cleanFrames.emplace_back(new Clip);
        setupClipImage(cleanFrames.back().get(), W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        fill(cleanFrames.back().get(), flatAt(f));
    }
    // (the frame of t, or -1)
    const auto frameOf = [&](double t) {
        const int f = (int)t - 1;
        return ((f >= 0) && (f < kFrames) && (t == (double)(f + 1))) ? f : -1;
    };
    int sampleFetches = 0; // the Sample images fetched
    sample->imageAtTime = [&](double t) -> PropSet* {
        ++sampleFetches;
        return (frameOf(t) >= 0) ? &sampleFrames[frameOf(t)]->image : nullptr;
    };
    clean->imageAtTime = [&](double t) -> PropSet* { return (frameOf(t) >= 0) ? &cleanFrames[frameOf(t)]->image : nullptr; };
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H, 100, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "SeGrain 2: createInstance");
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

        return;
    }
    auto setD = [&](const char* name, std::vector<double> v) {
        ctx.params[name].hasOv = true;
        ctx.params[name].ov.d = v;
    };
    auto value = [&](const char* name, int i) { return paramDouble(&ctx.params[name], i); };
    // (the plug-in reads the clip's kOfxImageClipPropConnected)
    auto connect = [](Clip* c, bool connected) {
        c->connected = connected;
        pSetInt(PH(&c->props), kOfxImageClipPropConnected, 0, connected ? 1 : 0);
    };

    {
        std::printf("==== SeGrain 2: connecting the Sample sets the frame range and centres the sample rectangle ====\n");
        // (GrainFit::setSampleDefaults(): the Sample's whole frame range, 1 to 1000 here, since analyzeSample() reads
        // each frame once and holds a few at a time; at most GrainFit::kMaxSampleFrames, 65536, frames)
        check(ok(instanceChanged(p, inst, "Sample", kOfxChangeUserEdited, kOfxTypeClip)), "instanceChanged(Sample)");
        const ParamRec& range = ctx.params["sampleFrameRange"];
        check(range.hasOv && (range.ov.i == std::vector<int> { 1, 1000 }), "Frame Range is the Sample's whole frame range: 1-1000 (%d-%d)",
              paramInt(&ctx.params["sampleFrameRange"], 0), paramInt(&ctx.params["sampleFrameRange"], 1));
        check((value("bottomLeft", 0) == 128.) && (value("bottomLeft", 1) == 128.) && (value("size", 0) == 256.) && (value("size", 1) == 256.),
              "the rectangle is the 256 x 256 square at the centre of the Sample (%g %g, %g x %g)", value("bottomLeft", 0),
              value("bottomLeft", 1), value("size", 0), value("size", 1));
        // connected at frame 900: the whole frame range still, not from the current frame
        ctx.params["sampleFrameRange"].ov.i = { 1, 1 };
        check(ok(instanceChanged(p, inst, "Sample", kOfxChangeUserEdited, kOfxTypeClip, 900.)), "instanceChanged(Sample) at frame 900");
        check(range.ov.i == std::vector<int> { 1, 1000 }, "at frame 900, Frame Range is 1-1000 (%d-%d)", paramInt(&ctx.params["sampleFrameRange"], 0),
              paramInt(&ctx.params["sampleFrameRange"], 1));
        // a Sample of 100000 frames, longer than the 65536 that analyzeSample() measures: 65536 frames from the
        // current one, or the last 65536 when the current one is closer to the end (34465 to 100000)
        const double longRange[2] = { 1., 100000. }, sampleRange[2] = { 1., 1000. };
        pSetDoubleN(PH(&sample->props), kOfxImageEffectPropFrameRange, 2, longRange);
        for (const auto& k : { std::make_pair(10., std::vector<int> { 10, 65545 }), std::make_pair(90000., std::vector<int> { 34465, 100000 }) }) {
            ctx.params["sampleFrameRange"].ov.i = { 1, 1 };
            check(ok(instanceChanged(p, inst, "Sample", kOfxChangeUserEdited, kOfxTypeClip, k.first)), "100000 frames: instanceChanged(Sample) at frame %g",
                  k.first);
            check(range.ov.i == k.second, "100000 frames, at frame %g: Frame Range is %d-%d (%d-%d)", k.first, k.second[0], k.second[1],
                  paramInt(&ctx.params["sampleFrameRange"], 0), paramInt(&ctx.params["sampleFrameRange"], 1));
        }
        pSetDoubleN(PH(&sample->props), kOfxImageEffectPropFrameRange, 2, sampleRange);
    }

    {
        std::printf("==== SeGrain 2: a render needs no region of the Sample inputs ====\n");
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
        const double rs[2] = { 1., 1. };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        const double roi[4] = { 0., 0., (double)W, (double)H };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRegionOfInterest, 4, roi);
        PropSet o;
        check(ok(p->mainEntry(kOfxImageEffectActionGetRegionsOfInterest, EH(inst), PH(&a), PH(&o))), "getRegionsOfInterest");
        for (const char* clip : { "Sample", "SampleClean" }) {
            double r[4] = { -1., -1., -1., -1. };
            const OfxStatus st = pGetDoubleN(PH(&o), (std::string("OfxImageClipPropRoI_") + clip).c_str(), 4, r);
            check(ok(st) && (r[0] == 0.) && (r[1] == 0.) && (r[2] == 0.) && (r[3] == 0.), "the RoI of %s is empty (%g %g %g %g)", clip, r[0], r[1], r[2], r[3]);
        }
    }

    // the whole renders, over the two frames
    setD("bottomLeft", { 0., 0. });
    setD("size", { (double)W, (double)H });
    ctx.params["sampleFrameRange"].hasOv = true;
    ctx.params["sampleFrameRange"].ov.i = { 1, kFrames };

    {
        std::printf("==== SeGrain 2: Analyze Sample recovers the params of the grain it rendered ====\n");
        // (the second frame's levels differ from the first's: a Sample Clean read at the first frame only would fail)
        gMessages.clear();
        const int starts = gProgressStarts, updates = gProgressUpdates, ends = gProgressEnds;
        // the params set, inside and outside an edit block (one undo step)
        const OfxParameterSuiteV1 saved = gParamSuite;
        gParamSuite.paramEditBegin = recEditBegin;
        gParamSuite.paramEditEnd = recEditEnd;
        gParamSuite.paramSetValue = recSetValue;
        gSetInsideEdit.clear();
        gSetOutsideEdit.clear();
        const auto start = std::chrono::steady_clock::now();
        const OfxStatus st = instanceChanged(p, inst, "analyzeSample");
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        gParamSuite = saved;
        std::printf("  (%.1f s)\n", seconds);
        check(ok(st), "instanceChanged(analyzeSample) = %d", st);
        check(gMessages.find("OfxMessageMessage: Analyze Sample measured 524288 pixels in 2 frames (frames 1 to 2), at 4 brightness levels") !=
                  std::string::npos && gMessages.find("The RMS misfit of the grain's autocorrelations is ") != std::string::npos,
              "the message of the analysis: %s", gMessages.c_str());
        check(gMessages.find(kOfxMessageError) == std::string::npos, "no error: %s", gMessages.c_str());
        // the model's three planes (built at this first press), then one update after each frame, the last at 1
        check((gProgressStarts == starts + 1) && (gProgressEnds == ends + 1) && (gProgressUpdates == updates + 3 + kFrames) && (gProgressLast == 1.),
              "one progress, updated before each plane of the model and after each frame (%d starts, %d updates, the last at %g, %d ends)",
              gProgressStarts - starts, gProgressUpdates - updates, gProgressLast, gProgressEnds - ends);
        check(gEditDepth == 0, "paramEditBegin and paramEditEnd are balanced (depth %d)", gEditDepth);
        bool inside = true, outside = false;
        for (const char* name : { "grainPresets", "grainSizeAll", "grainSizeRed", "grainSizeGreen", "grainSizeBlue", "grainIntensityRed",
                                  "grainIntensityGreen", "grainIntensityBlue", "grainBlack", "colorCorr" }) {
            inside = inside && (std::find(gSetInsideEdit.begin(), gSetInsideEdit.end(), name) != gSetInsideEdit.end());
            outside = outside || (std::find(gSetOutsideEdit.begin(), gSetOutsideEdit.end(), name) != gSetOutsideEdit.end());
        }
        check(inside && !outside && gSetOutsideEdit.empty(), "the params are set in one edit block (%zu set outside it)", gSetOutsideEdit.size());
        // openfx-supportext#442: the sizes within 2.5 %, the mix within 0.03; the intensities and Black, with four
        // levels, within 3 % and 0.005
        for (int c = 0; c < 3; ++c) {
            for (int d = 0; d < 2; ++d) {
                const double v = value(names[c][0], d);
                check(std::fabs(v / sizes[c][d] - 1.) <= 0.025, "%s[%d] = %.4g (rendered %g, %+.2f %%)", names[c][0], d, v, sizes[c][d],
                      100. * (v / sizes[c][d] - 1.));
            }
            const double m = value(names[c][2], 0);
            check(std::fabs(m / intensity[c] - 1.) <= 0.03, "%s = %.4g (rendered %g, %+.2f %%)", names[c][2], m, intensity[c],
                  100. * (m / intensity[c] - 1.));
            const double b = value("grainBlack", c);
            check(std::fabs(b - black[c]) <= 0.005, "grainBlack[%d] = %.4g (rendered %g)", c, b, black[c]);
            check(value(names[c][1], 0) == irregularity[c], "%s is kept", names[c][1]);
        }
        const double mix = value("colorCorr", 0);
        check(std::fabs(mix - colorCorr) <= 0.03, "colorCorr = %.4g (rendered %g)", mix, colorCorr);
        check(value("grainSizeAll", 0) == 1., "grainSizeAll = 1");
        check(paramInt(&ctx.params["grainPresets"], 0) == kPresetOther, "grainPresets is Other (%d)", paramInt(&ctx.params["grainPresets"], 0));
        check(value("grainSeed", 0) == seed, "grainSeed is kept");
    }

    {
        std::printf("==== SeGrain 2: a cancel of Analyze Sample sets nothing, says nothing, and stops the fetches ====\n");
        const int before = ctx.params["grainSizeRed"].nSet;
        // after the first frame (the model is cached): the second frame isn't fetched
        gMessages.clear();
        int starts = gProgressStarts, ends = gProgressEnds;
        sampleFetches = 0;
        gProgressCancelAt = gProgressUpdates + 1;
        check(ok(instanceChanged(p, inst, "analyzeSample")), "after the first frame: instanceChanged(analyzeSample)");
        gProgressCancelAt = -1;
        check(sampleFetches == 1, "after the first frame: the Sample is fetched once (%d), not at the frames after the cancel", sampleFetches);
        check(gMessages.empty(), "after the first frame: no message (%s)", gMessages.c_str());
        check((gProgressStarts == starts + 1) && (gProgressEnds == ends + 1), "after the first frame: the progress is ended (%d starts, %d ends)",
              gProgressStarts - starts, gProgressEnds - ends);
        // while the model is built (another irregularity): nothing is fetched
        setD("grainIrregularityRed", { irregularity[0] + 0.1 });
        gMessages.clear();
        starts = gProgressStarts, ends = gProgressEnds;
        sampleFetches = 0;
        gProgressCancelAt = gProgressUpdates + 1;
        check(ok(instanceChanged(p, inst, "analyzeSample")), "in the model: instanceChanged(analyzeSample)");
        gProgressCancelAt = -1;
        setD("grainIrregularityRed", { irregularity[0] });
        check(sampleFetches == 0, "in the model: the Sample isn't fetched (%d)", sampleFetches);
        check(gMessages.empty(), "in the model: no message (%s)", gMessages.c_str());
        check((gProgressStarts == starts + 1) && (gProgressEnds == ends + 1), "in the model: the progress is ended (%d starts, %d ends)",
              gProgressStarts - starts, gProgressEnds - ends);
        check(ctx.params["grainSizeRed"].nSet == before, "no param set");
    }

    {
        std::printf("==== SeGrain 2: Analyze Sample without Sample Clean (a local mean), on one frame ====\n");
        connect(clean, false);
        ctx.params["sampleFrameRange"].ov.i = { 2, 2 };
        // inside the second band, away from its edges by more than the local mean's radius (8): a local mean
        // across a step between levels would take the step for grain
        setD("bottomLeft", { 0., H / 4 + 12. });
        setD("size", { (double)W, H / 4 - 24. });
        gMessages.clear();
        check(ok(instanceChanged(p, inst, "analyzeSample")), "instanceChanged(analyzeSample)");
        check(gMessages.find("in 1 frame (frame 2),") != std::string::npos && gMessages.find("Without Sample Clean") != std::string::npos,
              "the message says that the fit is approximate: %s", gMessages.c_str());
        // (the local mean takes away part of the grain: the sizes come out smaller, here by 1.7 % to 5.7 % with
        // Apple clang; the snapped bin edges of openfx-supportext#510 move a local mean's sizes by up to 0.2 % on
        // levels that spread, within the margin of the 6 % bound)
        for (int c = 0; c < 3; ++c) {
            const double v = value(names[c][0], 0);
            check((v > 0.94 * sizes[c][0]) && (v <= sizes[c][0]), "%s[0] = %.4g (rendered %g, %+.1f %%)", names[c][0], v, sizes[c][0],
                  100. * (v / sizes[c][0] - 1.));
        }
        connect(clean, true);
        ctx.params["sampleFrameRange"].ov.i = { 1, kFrames };
        setD("bottomLeft", { 0., 0. });
        setD("size", { (double)W, (double)H });
    }

    // Analyze Sample on one frame of another grain, rendered by SeGrain with params and the pixel aspect ratio par on
    // the flat levels of source (its Sample Clean), the sample rectangle over the whole image; what is the test's name
    const auto analyzeRender = [&](const GrainParams& params, const GrainSource& source, double par, const char* what) {
        std::vector<float> rendered1;
        if (!ok(renderGrain(p, kOfxImageComponentRGB, W, H, source, params, 1., 1., &rendered1, GrainMask(), true, par))) {
            check(false, "%s: render", what);

            return false;
        }
        Clip sampleImage, cleanImage;
        setupClipImage(&sampleImage, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        std::memcpy(sampleImage.buffer.data(), rendered1.data(), rendered1.size() * sizeof(float));
        setupClipImage(&cleanImage, W, H, kOfxImageComponentRGB, kOfxBitDepthFloat, true);
        fill(&cleanImage, source);
        const double rod[4] = { 0., 0., W * par, (double)H };
        for (Clip* c : { &sampleImage, &cleanImage, sample, clean }) {
            pSetDouble(PH(&c->image), kOfxImagePropPixelAspectRatio, 0, par);
            pSetDouble(PH(&c->props), kOfxImagePropPixelAspectRatio, 0, par);
            pSetDoubleN(PH(&c->props), kOfxImageEffectPropRegionOfDefinition, 4, rod);
        }
        const std::function<PropSet*(double)> sampleAt = sample->imageAtTime, cleanAt = clean->imageAtTime;
        sample->imageAtTime = [&](double t) -> PropSet* { return (t == 1.) ? &sampleImage.image : nullptr; };
        clean->imageAtTime = [&](double t) -> PropSet* { return (t == 1.) ? &cleanImage.image : nullptr; };
        ctx.params["sampleFrameRange"].ov.i = { 1, 1 };
        setD("size", { W * par, (double)H });
        gMessages.clear();
        const OfxStatus st = instanceChanged(p, inst, "analyzeSample");
        sample->imageAtTime = sampleAt;
        clean->imageAtTime = cleanAt;
        const double rod1[4] = { 0., 0., (double)W, (double)H };
        for (Clip* c : { sample, clean }) {
            pSetDouble(PH(&c->props), kOfxImagePropPixelAspectRatio, 0, 1.);
            pSetDoubleN(PH(&c->props), kOfxImageEffectPropRegionOfDefinition, 4, rod1);
        }
        ctx.params["sampleFrameRange"].ov.i = { 1, kFrames };
        setD("size", { (double)W, (double)H });
        check(ok(st) && (gMessages.find(kOfxMessageError) == std::string::npos), "%s: instanceChanged(analyzeSample) = %d, no error (%s)", what, st,
              gMessages.c_str());

        return ok(st);
    };

    {
        std::printf("==== SeGrain 2: a grain that gets weaker with the brightness gets a negative Intensity ====\n");
        // the amplitude v * Intensity + Black falls a little with the level v, and stays above 0 at every level of
        // the sample (0.15 to 0.81): Intensity, which accepts either sign in version 2, gets the free line's negative
        // slope back, and Black its intercept, with no bound and no sentence about one (FitOptions::
        // nonNegativeAmplitude). Before, Intensity was bounded at 0, which gave Intensity 0 and Black the mean amplitude
        const double kIntensity = -0.02, kBlack = 0.059;
        const GrainParams fallingAmplitude = [&](Effect& ctx) {
            rendered(ctx);
            for (int c = 0; c < 3; ++c) {
                ctx.params[names[c][2]].ov.d = { kIntensity };
            }
            ctx.params["grainBlack"].ov.d = { kBlack, kBlack, kBlack };
        };
        if (analyzeRender(fallingAmplitude, flat, 1., "a negative Intensity")) {
            for (const char* text : { "doesn't get stronger", "would be negative", "can't tell Intensity from Black" }) {
                check(gMessages.find(text) == std::string::npos, "not \"%s\": %s", text, gMessages.c_str());
            }
            for (int c = 0; c < 3; ++c) {
                check(std::fabs(value(names[c][2], 0) - kIntensity) <= 0.002, "%s = %.4g (%g)", names[c][2], value(names[c][2], 0), kIntensity);
                check(std::fabs(value("grainBlack", c) - kBlack) <= 0.002, "grainBlack[%d] = %.5g (%g)", c, value("grainBlack", c), kBlack);
            }
        }
    }

    {
        std::printf("==== SeGrain 2: a channel without grain keeps its Size, and the message says so ====\n");
        // the green grain's amplitude v * 0 + 0: no green grain, at the fixture's Correlation 0.3. The green field
        // still enters the other channels through the mix: the fit assumes it at the Size that green keeps, |Size|
        // times Size > All (FitOptions::noGrainSize). The rendered green field is 8 x 8, far from the mean of red's
        // and blue's sizes, which the fit would assume without it (openfx-supportext#488): without noGrainSize, the
        // red and blue sizes come out 4.6 to 6.4 % high, and with Size alone (2 x 2, not times All) 8 to 9 % high.
        // The node's green Size is 2 x 2 at All 4, so that the kept Size is absolute
        const double greenSize = 8., kAll = 4.;
        const GrainParams noGreen = [&](Effect& ctx) {
            rendered(ctx);
            ctx.params[names[1][0]].ov.d = { greenSize, greenSize };
            ctx.params[names[1][2]].ov.d = { 0. };
            ctx.params["grainBlack"].ov.d = { black[0], 0., black[2] };
        };
        // Correlation, and the red and blue sizes, intensities and Black, as with grain in every channel
        // (openfx-supportext#488)
        const auto checkOthers = [&](const char* what) {
            const double mix = value("colorCorr", 0);
            check(std::fabs(mix - colorCorr) <= 0.03, "%s: colorCorr = %.4g (rendered %g)", what, mix, colorCorr);
            for (int c : { 0, 2 }) {
                for (int d = 0; d < 2; ++d) {
                    const double v = value(names[c][0], d);
                    check(std::fabs(v / sizes[c][d] - 1.) <= 0.025, "%s: %s[%d] = %.4g (rendered %g, %+.2f %%)", what,
                          names[c][0], d, v, sizes[c][d], 100. * (v / sizes[c][d] - 1.));
                }
                const double m = value(names[c][2], 0);
                check(std::fabs(m / intensity[c] - 1.) <= 0.03, "%s: %s = %.4g (rendered %g)", what, names[c][2], m,
                      intensity[c]);
                const double b = value("grainBlack", c);
                check(std::fabs(b - black[c]) <= 0.005, "%s: grainBlack[%d] = %.4g (rendered %g)", what, c, b, black[c]);
            }
        };
        setD("grainSizeAll", { kAll });
        setD(names[1][0], { greenSize / kAll, greenSize / kAll });
        if (analyzeRender(noGreen, flat, 1., "no green grain")) {
            check(gMessages.find("The sample has no grain in green: Intensity and Black are set to 0 there, and Size is kept.") !=
                      std::string::npos,
                  "the message says so: %s", gMessages.c_str());
            check((value(names[1][0], 0) == greenSize) && (value(names[1][0], 1) == greenSize), "%s = %g %g (%g %g times All %g)",
                  names[1][0], value(names[1][0], 0), value(names[1][0], 1), greenSize / kAll, greenSize / kAll, kAll);
            check((value(names[1][2], 0) == 0.) && (value("grainBlack", 1) == 0.), "%s = %g, grainBlack[1] = %g (0)", names[1][2],
                  value(names[1][2], 0), value("grainBlack", 1));
            check(value("grainSizeAll", 0) == 1., "grainSizeAll = 1");
            checkOthers("no green grain");
        }
        // at Size > All 1, the green Size is kept as it is, and not set
        setD(names[1][0], { greenSize, greenSize });
        const int greenSets = ctx.params[names[1][0]].nSet;
        if (analyzeRender(noGreen, flat, 1., "no green grain, Size > All 1")) {
            check((value(names[1][0], 0) == greenSize) && (value(names[1][0], 1) == greenSize) &&
                      (ctx.params[names[1][0]].nSet == greenSets),
                  "at Size > All 1: %s = %g %g (%g %g), not set", names[1][0], value(names[1][0], 0), value(names[1][0], 1),
                  greenSize, greenSize);
            checkOthers("no green grain, Size > All 1");
        }
        // a negative Size, out of its range (an expression, or a host that doesn't clamp), is no mirror: the render
        // takes it as kSizeMin, 0.001, a field much finer than a pixel, and so does the fit, not |Size| (8 x 8)
        const GrainParams noGreenNegative = [&](Effect& ctx) {
            noGreen(ctx);
            ctx.params[names[1][0]].ov.d = { -greenSize, -greenSize };
        };
        setD(names[1][0], { -greenSize, -greenSize });
        if (analyzeRender(noGreenNegative, flat, 1., "no green grain, a negative Size")) {
            check((value(names[1][0], 0) == -greenSize) && (value(names[1][0], 1) == -greenSize), "a negative Size: %s = %g %g is kept (%g %g)",
                  names[1][0], value(names[1][0], 0), value(names[1][0], 1), -greenSize, -greenSize);
            checkOthers("no green grain, a negative Size");
        }
        setD(names[1][0], { greenSize, greenSize });
    }

    {
        std::printf("==== SeGrain 2: a red plate: green and blue without grain nor signal ====\n");
        // green and blue at 0 in the Sample Clean, and no grain there (Intensity and Black 0): the commonest channels
        // without grain. They are reported without grain only, not as black (no signal) too, and with grain in red
        // alone, the sample can't tell Correlation (0)
        const GrainSource redOnly = [&](int x, int y, int c) { return (c == 0 || c == 3) ? flat(x, y, c) : 0.f; };
        const GrainParams redGrain = [&](Effect& ctx) {
            rendered(ctx);
            for (int c : { 1, 2 }) {
                ctx.params[names[c][2]].ov.d = { 0. };
            }
            ctx.params["grainBlack"].ov.d = { black[0], 0., 0. };
            ctx.params["colorCorr"].ov.d = { 0. };
        };
        setD("grainSizeAll", { 1. });
        if (analyzeRender(redGrain, redOnly, 1., "a red plate")) {
            for (const char* sentence : { "\nThe sample has no grain in green and blue: Intensity and Black are set to 0 there, and Size is kept.",
                                          "\nThe sample can't tell Correlation: it is set to 0." }) {
                check(gMessages.find(sentence) != std::string::npos, "the message says \"%s\": %s", sentence + 1, gMessages.c_str());
            }
            for (const char* text : { "black (no signal)", "single brightness level" }) {
                check(gMessages.find(text) == std::string::npos, "not \"%s\": %s", text, gMessages.c_str());
            }
            for (int d = 0; d < 2; ++d) {
                const double v = value(names[0][0], d);
                check(std::fabs(v / sizes[0][d] - 1.) <= 0.025, "%s[%d] = %.4g (rendered %g)", names[0][0], d, v, sizes[0][d]);
            }
        }
    }

    {
        std::printf("==== SeGrain 2: a channel without grain at a single level is only reported without grain ====\n");
        // blue at 0.4 in every band, without grain: the fit fixes its Black at 0 (a single level L > 0), but the
        // message says only that it has no grain
        const GrainSource oneBlue = [&](int x, int y, int c) { return (c == 2) ? 0.4f : flat(x, y, c); };
        const GrainParams noBlue = [&](Effect& ctx) {
            rendered(ctx);
            ctx.params[names[2][2]].ov.d = { 0. };
            ctx.params["grainBlack"].ov.d = { black[0], black[1], 0. };
        };
        if (analyzeRender(noBlue, oneBlue, 1., "no blue grain at a single level")) {
            check(gMessages.find("\nThe sample has no grain in blue: Intensity and Black are set to 0 there, and Size is kept.") !=
                      std::string::npos,
                  "the message says so: %s", gMessages.c_str());
            check(gMessages.find("single brightness level") == std::string::npos, "not \"single brightness level\": %s",
                  gMessages.c_str());
        }
    }

    {
        std::printf("==== SeGrain 2: a channel whose sample is black (no signal) gets Intensity 0 and Black its amplitude ====\n");
        // blue at 0 in the Sample Clean: the blue grain's amplitude is its Black, whatever its Intensity
        const GrainSource noBlue = [&](int x, int y, int c) { return (c == 2) ? 0.f : flat(x, y, c); };
        if (analyzeRender(rendered, noBlue, 1., "no blue signal")) {
            check(gMessages.find("\nThe sample is black (no signal) in blue, which can't tell Intensity from Black: Intensity is set to 0 there, and Black to the grain's amplitude.") !=
                      std::string::npos,
                  "the message says so: %s", gMessages.c_str());
            check(value(names[2][2], 0) == 0., "%s = %g (0)", names[2][2], value(names[2][2], 0));
            check(std::fabs(value("grainBlack", 2) - black[2]) <= 0.005, "grainBlack[2] = %.4g (the amplitude %g)", value("grainBlack", 2), black[2]);
        }
    }

    {
        std::printf("==== SeGrain 2: a channel with a single brightness level gets Black 0 there ====\n");
        // red at 0.5 in every band: Black can't be told from Intensity in red, which takes the whole amplitude
        const GrainSource oneRed = [&](int x, int y, int c) { return (c == 0) ? 0.5f : flat(x, y, c); };
        if (analyzeRender(rendered, oneRed, 1., "a single red level")) {
            check(gMessages.find("\nThe sample has a single brightness level in red, which can't tell Intensity from Black: Black is set to 0 there. A sample with darker and brighter areas fits both.") !=
                      std::string::npos,
                  "the message says so: %s", gMessages.c_str());
            // the amplitude 0.5 Intensity + Black, all in Intensity
            const double expected = intensity[0] + black[0] / 0.5;
            check(value("grainBlack", 0) == 0., "grainBlack[0] = %g (0)", value("grainBlack", 0));
            check(std::fabs(value(names[0][2], 0) / expected - 1.) <= 0.03, "%s = %.4g (%.4g)", names[0][2], value(names[0][2], 0), expected);
        }
    }

    {
        std::printf("==== SeGrain 2: a single brightness level below 0 gets a negative Intensity and Black 0 ====\n");
        // red at -0.5 in every band (a float plate), rendered with Intensity 0 and Black 0.23: its grain's
        // amplitude, -0.5 Intensity + Black, is 0.23. (The fixture's Intensity 0.5 and Black 0.02 give -0.23: a red
        // grain of the opposite sign, anti-correlated with green and blue under Correlation. SeGrain renders it, with
        // Intensity 0 and Black -0.23, but the fit measures the amplitude's magnitude and can't tell its sign: it
        // returns it positive.) A single level fixes Black at 0, and Intensity, which accepts either sign, takes the
        // whole amplitude: -0.46, whose amplitude at the level, 0.23, is at 0 or above (no bound). Before, Intensity
        // was bounded at 0, which gave Intensity 0 and Black the amplitude, and its own sentence. Intensity and Black
        // aren't both 0 (the grain is there), its Size is fitted, and the message says that the level is single
        const GrainSource negativeRed = [&](int x, int y, int c) { return (c == 0) ? -0.5f : flat(x, y, c); };
        const double amplitude = 0.23;
        const GrainParams flatRed = [&](Effect& ctx) {
            rendered(ctx);
            ctx.params[names[0][2]].ov.d = { 0. };
            ctx.params["grainBlack"].ov.d = { amplitude, black[1], black[2] };
        };
        setD("grainSizeAll", { 1. });
        setD(names[0][0], { 7., 7. });
        if (analyzeRender(flatRed, negativeRed, 1., "a single red level below 0")) {
            check(gMessages.find("\nThe sample has a single brightness level in red, which can't tell Intensity from Black: Black is set to 0 there. "
                                 "A sample with darker and brighter areas fits both.") != std::string::npos,
                  "the message says so: %s", gMessages.c_str());
            for (const char* text : { "no grain in", "renders no grain", "doesn't get stronger", "below 0, in", "would be negative" }) {
                check(gMessages.find(text) == std::string::npos, "not \"%s\": %s", text, gMessages.c_str());
            }
            check(std::fabs(value(names[0][2], 0) + amplitude / 0.5) <= 0.01, "%s = %.4g (the amplitude over the level, %g)", names[0][2],
                  value(names[0][2], 0), -amplitude / 0.5);
            check(value("grainBlack", 0) == 0., "grainBlack[0] = %g (0)", value("grainBlack", 0));
            for (int d = 0; d < 2; ++d) {
                const double v = value(names[0][0], d);
                check(std::fabs(v / sizes[0][d] - 1.) <= 0.025, "%s[%d] = %.4g, fitted (rendered %g, kept 7)", names[0][0], d, v, sizes[0][d]);
            }
        }
    }

    {
        std::printf("==== SeGrain 2: a grain coarser than any real grain sets nothing, with a warning ====\n");
        // grain far coarser than the sample can measure, as image detail would give: the fit's sizes are at the coarse
        // end of its lookup (aboveLimit)
        const GrainParams coarse = [&](Effect& ctx) {
            rendered(ctx);
            for (int c = 0; c < 3; ++c) {
                ctx.params[names[c][0]].ov.d = { 400., 400. };
            }
        };
        // every param that Analyze Sample sets
        const char* const analyzed[] = { "grainPresets", "grainSizeAll", "grainSizeRed", "grainSizeGreen", "grainSizeBlue", "grainIntensityRed",
                                         "grainIntensityGreen", "grainIntensityBlue", "grainBlack", "colorCorr" };
        std::vector<int> before;
        for (const char* name : analyzed) {
            before.push_back(ctx.params[name].nSet);
        }
        if (analyzeRender(coarse, flat, 1., "coarse grain")) {
            check(gMessages.find("OfxMessageWarning: Analyze Sample: the red, green and blue grain comes out coarser than any real grain, so nothing was set. "
                                 "The sample has image detail, or Sample Clean doesn't match it: draw the rectangle over a flat, grainy area of the plate, "
                                 "or connect its degrained version to Sample Clean.") != std::string::npos,
                  "the warning: %s", gMessages.c_str());
            for (std::size_t i = 0; i < before.size(); ++i) {
                check(ctx.params[analyzed[i]].nSet == before[i], "%s is not set", analyzed[i]);
            }
        }
    }

    {
        std::printf("==== SeGrain 2: Analyze Sample on a Sample of pixel aspect ratio 2 gives the widths in square pixels ====\n");
        // the render's width is in square pixels (x par / width), the driver's renderScale.x / par: the same widths come
        // back. The widths are twice the others, so that the grain has the same size in the image's pixels
        const double kPar = 2.;
        const GrainParams anamorphic = [&](Effect& ctx) {
            rendered(ctx);
            for (int c = 0; c < 3; ++c) {
                ctx.params[names[c][0]].ov.d = { kPar * sizes[c][0], sizes[c][1] };
            }
        };
        if (analyzeRender(anamorphic, flat, kPar, "pixel aspect ratio 2")) {
            for (int c = 0; c < 3; ++c) {
                const double expected[2] = { kPar * sizes[c][0], sizes[c][1] };
                for (int d = 0; d < 2; ++d) {
                    const double v = value(names[c][0], d);
                    check(std::fabs(v / expected[d] - 1.) <= 0.025, "%s[%d] = %.4g (rendered %g, %+.2f %%)", names[c][0], d, v, expected[d],
                          100. * (v / expected[d] - 1.));
                }
            }
        }
    }

    {
        std::printf("==== SeGrain 2: Analyze Sample that can't analyze says why, and sets nothing ====\n");
        // an RGBA Sample whose alpha is 0.5 everywhere: no pixel is measured
        Clip transparent;
        setupClipImage(&transparent, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        {
            float* px = reinterpret_cast<float*>(transparent.buffer.data());
            for (std::size_t i = 0; i < (std::size_t)W * H; ++i) {
                for (int k = 0; k < 3; ++k) {
                    px[i * 4 + k] = 0.5f * frames[0][i * 3 + k];
                }
                px[i * 4 + 3] = 0.5f;
            }
        }
        const std::function<PropSet*(double)> sampleAt = sample->imageAtTime;
        const struct {
            const char* what;
            std::function<void()> set, reset;
            const char* message;
        } cases[] = {
            { "a rectangle of 8 x 8 pixels", [&] { setD("size", { 8., 8. }); }, [&] { setD("size", { (double)W, (double)H }); },
              "OfxMessageError: Analyze Sample: the sample rectangle is too small (8 x 8 pixels" },
            { "a rectangle outside the Sample", [&] { setD("bottomLeft", { 2. * W, 0. }); }, [&] { setD("bottomLeft", { 0., 0. }); },
              "OfxMessageError: Analyze Sample: the sample rectangle is outside the Sample input's image" },
            { "frames outside the Sample's", [&] { ctx.params["sampleFrameRange"].ov.i = { 2000, 2001 }; },
              [&] { ctx.params["sampleFrameRange"].ov.i = { 1, kFrames }; },
              "OfxMessageError: Analyze Sample: no frame of the frame range is in the Sample input's frame range" },
            { "frames without a Sample image", [&] { ctx.params["sampleFrameRange"].ov.i = { 5, 6 }; },
              [&] { ctx.params["sampleFrameRange"].ov.i = { 1, kFrames }; },
              "OfxMessageError: Analyze Sample: the Sample input gave no image in the frame range" },
            { "no Sample", [&] { connect(sample, false); }, [&] { connect(sample, true); },
              "OfxMessageError: Analyze Sample: connect the Sample input" },
            { "a Sample with an alpha below 1", [&] { sample->imageAtTime = [&](double t) -> PropSet* { return (frameOf(t) >= 0) ? &transparent.image : nullptr; }; },
              [&] { sample->imageAtTime = sampleAt; }, "OfxMessageError: Analyze Sample: no part of the sample could be measured" },
            { "a Sample without grain (its Sample Clean)", [&] { sample->imageAtTime = clean->imageAtTime; },
              [&] { sample->imageAtTime = sampleAt; }, "OfxMessageError: Analyze Sample: the sample has no grain (it is the same as the clean plate, or flat)" },
        };
        for (const auto& k : cases) {
            k.set();
            gMessages.clear();
            const int before = ctx.params["grainSizeRed"].nSet;
            check(ok(instanceChanged(p, inst, "analyzeSample")), "%s: instanceChanged(analyzeSample)", k.what);
            check(gMessages.find(k.message) != std::string::npos, "%s: the message (%s)", k.what, gMessages.c_str());
            check(ctx.params["grainSizeRed"].nSet == before, "%s: no param set", k.what);
            k.reset();
        }
    }

    {
        // (#653: Grain_CB's Digital Noise gangs the seeds of the three channels)
        std::printf("==== SeGrain 2: Digital Noise sets Correlation to 1, the other presets to 0 ====\n");
        // its entry in the Presets menu
        const int digitalNoise = [&] {
            OfxPropertySetHandle presets = PH(ctx.params["grainPresets"].props);
            int n = 0;
            pGetDimension(presets, kOfxParamPropChoiceOption, &n);
            for (int i = 0; i < n; ++i) {
                const char* option = nullptr;
                pGetString(presets, kOfxParamPropChoiceOption, i, &option);
                if (option && (std::string(option) == "Digital Noise")) {
                    return i;
                }
            }
            return -1;
        }();
        check(digitalNoise > 0, "Presets has Digital Noise (%d)", digitalNoise);
        for (const int preset : { digitalNoise, 0, digitalNoise, digitalNoise - 1 }) {
            if (digitalNoise <= 0) {
                break;
            }
            ctx.params["grainPresets"].hasOv = true;
            ctx.params["grainPresets"].ov.i = { preset };
            check(ok(userChangedParam(p, inst, "grainPresets")), "preset %d: instanceChanged(grainPresets)", preset);
            const double want = (preset == digitalNoise) ? 1. : 0.;
            check(value("colorCorr", 0) == want, "preset %d: colorCorr = %g (expected %g)", preset, value("colorCorr", 0), want);
        }
    }

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
}

// The output of a render of p (described) in context, with the string params strings, Output Components
// outputComponents (0 RGBA, 1 RGB, 2 Alpha, the order of the menu in this host) and, if srcComps is not null, a
// Source of srcW x kMaskH pixels of maskTestSource() with components srcComps, into an Output image of kMaskW x kMaskH
// pixels with components outComps (as the host gives it, whatever Output Components), into *pixels (the values of the
// components, in the range of depth: 255 for 1 in bytes). The images have the depth depth. Returns the render status.
OfxStatus
renderComponents(OfxPlugin* p,
                 const char* context,
                 const std::vector<std::pair<const char*, std::string>>& strings,
                 int outputComponents,
                 const char* srcComps,
                 const char* outComps,
                 std::vector<float>* pixels,
                 const char* depth = kOfxBitDepthFloat,
                 int srcW = kMaskW)
{
    Effect ctx;
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, context);
    if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        return kOfxStatFailed;
    }
    for (const auto& sv : strings) {
        setOverrideString(&ctx, sv.first, sv.second);
    }
    setOverrideInt(&ctx, "validate", 1);
    setOverrideInt(&ctx, "outputComponents", outputComponents);
    // (the first input is "1" outside the filter context)
    Clip* src = ctx.clips[std::strcmp(context, kOfxImageEffectContextFilter) ? "1" : kOfxImageEffectSimpleSourceClipName];
    Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
    if (!src || !out) {
        std::printf("  no first input or Output clip\n");

        return kOfxStatFailed;
    }
    src->connected = (srcComps != nullptr);
    out->connected = true;
    const bool bytes = !std::strcmp(depth, kOfxBitDepthByte);
    setupClipImage(src, srcW, kMaskH, srcComps ? srcComps : kOfxImageComponentRGBA, depth, false);
    setupClipImage(out, kMaskW, kMaskH, outComps, depth, false);
    if (srcComps) {
        const int n = componentCount(srcComps);
        for (int i = 0; i < srcW * kMaskH; ++i) {
            for (int c = 0; c < n; ++c) {
                const float v = maskTestSource(i, (n == 1) ? 3 : c);
                if (bytes) {
                    src->buffer[n * i + c] = (uint8_t)std::lround(v * 255.f);
                } else {
                    reinterpret_cast<float*>(src->buffer.data())[n * i + c] = v;
                }
            }
        }
    }
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, kMaskW, kMaskH, 100, context);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        return kOfxStatFailed;
    }
    PropSet a = makeRenderInArgs(1., kMaskW, kMaskH);
    gPersistentError.clear();
    OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    const size_t count = (size_t)kMaskW * kMaskH * componentCount(outComps);
    if (bytes) {
        pixels->assign(out->buffer.begin(), out->buffer.begin() + count);
    } else {
        const float* px = reinterpret_cast<const float*>(out->buffer.data());
        pixels->assign(px, px + count);
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return st;
}

// The host chooses the Output components in the filter context (the Source's) and in the generator context (one that
// the Output supports), whatever getClipPreferences asks (ofxImageEffectContexts.rst): SeExpr and SeExprSimple render
// into the components the host gives (#692: the render failed, "OFX Host did not take into account output
// components"). Output Components selects the expressions: those of the channels that the output has are used, and
// the other channels of the output are the Source's (black without a Source), as for an empty expression, except the
// alpha of Output Components RGB without a Source, which is 1 (Opaque, as getClipPreferences declares it).
void
testHostComponents()
{
    const float kR = 0.9f, kG = 0.1f, kB = 0.3f, kA = 0.6f; // the values of the expressions
    const struct {
        const char* id;
        std::vector<std::pair<const char*, std::string>> strings;
    } plugins[] = {
        { kPluginIdentifier, { { "script", "[0.9, 0.1, 0.3]" }, { "alphaScript", "0.6" } } },
        { "fr.inria.openfx.SeExprSimple", { { "rExpr", "0.9" }, { "gExpr", "0.1" }, { "bExpr", "0.3" }, { "aExpr", "0.6" } } },
    };
    const char* const kCompNames[] = { "RGBA", "RGB", "Alpha" };
    const struct {
        const char* context;
        int outputComponents; // 0 RGBA, 1 RGB, 2 Alpha
        const char* srcComps; // null: no Source
        const char* outComps;
    } cases[] = {
        { kOfxImageEffectContextFilter, 1, kOfxImageComponentRGBA, kOfxImageComponentRGBA },
        { kOfxImageEffectContextFilter, 2, kOfxImageComponentRGBA, kOfxImageComponentRGBA },
        { kOfxImageEffectContextFilter, 0, kOfxImageComponentRGB, kOfxImageComponentRGB },
        { kOfxImageEffectContextFilter, 0, kOfxImageComponentAlpha, kOfxImageComponentAlpha },
        { kOfxImageEffectContextFilter, 2, kOfxImageComponentRGB, kOfxImageComponentRGB },
        { kOfxImageEffectContextFilter, 0, kOfxImageComponentRGBA, kOfxImageComponentRGBA }, // (as asked)
        { kOfxImageEffectContextGenerator, 1, nullptr, kOfxImageComponentRGBA },
        { kOfxImageEffectContextGenerator, 2, nullptr, kOfxImageComponentRGBA },
        { kOfxImageEffectContextGenerator, 1, nullptr, kOfxImageComponentRGB }, // (as asked)
    };
    for (const auto& pl : plugins) {
        OfxPlugin* p = findPlugin(pl.id);
        if (!p) {
            check(false, "%s not found", pl.id);
            continue;
        }
        Effect describeEffect;
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
            check(false, "load/describe");
            continue;
        }
        for (const auto& c : cases) {
            std::printf("==== %s, %s context, Output Components %s, the host gives %s ====\n", pl.id, c.context,
                        kCompNames[c.outputComponents], c.outComps);
            std::vector<float> px;
            const OfxStatus st = renderComponents(p, c.context, pl.strings, c.outputComponents, c.srcComps, c.outComps, &px);
            check(ok(st), "render = %d, error \"%s\"", st, gPersistentError.c_str());
            if (!ok(st)) {
                continue;
            }
            const int n = componentCount(c.outComps);
            const bool rgbSelected = (c.outputComponents != 2);
            const bool alphaSelected = (c.outputComponents != 1);
            int bad = 0;
            for (int i = 0; i < kMaskW * kMaskH; ++i) {
                for (int k = 0; k < n; ++k) {
                    const int channel = (n == 1) ? 3 : k; // 0..2 RGB, 3 alpha
                    const bool selected = (channel == 3) ? alphaSelected : rgbSelected;
                    const float exprValue = (channel == 0) ? kR : ((channel == 1) ? kG : ((channel == 2) ? kB : kA));
                    // the Source's channel, as SeExpr reads it (an RGB Source has an alpha of 1)
                    const int srcN = c.srcComps ? componentCount(c.srcComps) : 0;
                    // (with Output Components RGB and no Source, alpha is 1: Opaque, as getClipPreferences declares it)
                    float srcValue = ((channel == 3) && (c.outputComponents == 1)) ? 1.f : 0.f;
                    if (srcN == 4) {
                        srcValue = maskTestSource(i, channel);
                    } else if (srcN == 3) {
                        srcValue = (channel == 3) ? 1.f : maskTestSource(i, channel);
                    } else if (srcN == 1) {
                        srcValue = (channel == 3) ? maskTestSource(i, 3) : 0.f;
                    }
                    const float expected = selected ? exprValue : srcValue;
                    if (!(std::fabs(px[n * i + k] - expected) <= 1e-6f)) {
                        if (bad < 3) {
                            std::printf("  pixel %d, channel %d: %g, expected %g\n", i, k, px[n * i + k], expected);
                        }
                        ++bad;
                    }
                }
            }
            check(bad == 0, "the selected expressions, the other channels from the first input (%d wrong)", bad);
        }
        // a host that gives components that the Output does not support (XY, a Natron extension) breaks the spec: the
        // render fails with a message (it rendered them as Alpha in a build without assertions)
        std::printf("==== %s, filter context, the host gives XY ====\n", pl.id);
        std::vector<float> px;
        const OfxStatus st = renderComponents(p, kOfxImageEffectContextFilter, pl.strings, 0, kOfxImageComponentRGBA, kNatronOfxImageComponentXY, &px);
        check((st == kOfxStatFailed) && !gPersistentError.empty(), "render = %d (expected kOfxStatFailed = %d), error \"%s\"", st, kOfxStatFailed,
              gPersistentError.c_str());
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

// getClipPreferences with Output Components RGB: the output's premultiplication is Opaque, unless, in the filter and
// generator contexts (where the host chooses the components), the first input is connected with alpha, whose alpha
// the render passes through when the host gives the output an alpha (#692): then the first input's premultiplication.
// In the general context the host gives RGB: Opaque.
void
testClipPreferencesPremult()
{
    const struct {
        const char* context;
        const char* srcComps; // null: no first input
        const char* srcPremult;
        const char* expected;
    } cases[] = {
        { kOfxImageEffectContextFilter, kOfxImageComponentRGBA, kOfxImagePreMultiplied, kOfxImagePreMultiplied },
        { kOfxImageEffectContextFilter, kOfxImageComponentRGBA, kOfxImageUnPreMultiplied, kOfxImageUnPreMultiplied },
        { kOfxImageEffectContextFilter, kOfxImageComponentAlpha, kOfxImagePreMultiplied, kOfxImagePreMultiplied },
        { kOfxImageEffectContextFilter, kOfxImageComponentRGB, kOfxImageOpaque, kOfxImageOpaque },
        { kOfxImageEffectContextGenerator, kOfxImageComponentRGBA, kOfxImageUnPreMultiplied, kOfxImageUnPreMultiplied },
        { kOfxImageEffectContextGenerator, nullptr, kOfxImageOpaque, kOfxImageOpaque },
        // (the host gives the RGB that is asked for: no alpha)
        { kOfxImageEffectContextGeneral, kOfxImageComponentRGBA, kOfxImagePreMultiplied, kOfxImageOpaque },
    };
    OfxPlugin* p = findPlugin(kPluginIdentifier);
    if (!p) {
        check(false, "%s not found", kPluginIdentifier);

        return;
    }
    Effect describeEffect;
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
        check(false, "load/describe");

        return;
    }
    for (const auto& c : cases) {
        std::printf("==== %s, %s context, Output Components RGB, first input %s %s: getClipPreferences declares %s ====\n", kPluginIdentifier,
                    c.context, c.srcComps ? c.srcComps : "not connected", c.srcComps ? c.srcPremult : "", c.expected);
        Effect ctx;
        PropSet inArgs;
        pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, c.context);
        if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
            check(false, "describeInContext");
            continue;
        }
        setOverrideInt(&ctx, "outputComponents", 1); // RGB
        Clip* src = ctx.clips[std::strcmp(c.context, kOfxImageEffectContextFilter) ? "1" : kOfxImageEffectSimpleSourceClipName];
        Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
        if (!src || !out) {
            check(false, "no first input or Output clip");
            continue;
        }
        src->connected = (c.srcComps != nullptr);
        out->connected = true;
        setupClipImage(src, kMaskW, kMaskH, c.srcComps ? c.srcComps : kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        pSetString(PH(&src->props), kOfxImageEffectPropPreMultiplication, 0, c.srcPremult);
        setupClipImage(out, kMaskW, kMaskH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        Effect inst;
        inst.delegate = &ctx;
        setInstanceProps(inst, kMaskW, kMaskH, 100, c.context);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
            check(false, "createInstance");
            continue;
        }
        PropSet o;
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&o));
        const char* premult = nullptr;
        pGetString(PH(&o), kOfxImageEffectPropPreMultiplication, 0, &premult);
        check(ok(st) && premult && !std::strcmp(premult, c.expected), "getClipPreferences = %d, premultiplication %s (expected %s)", st,
              premult ? premult : "not set", c.expected);
        p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
}

// SeExpr's and SeExprSimple's Region of Definition set to Format, with 1K_Cinemascope (914x778, PAR 2) and HD (PAR 1):
// in a host with multiple clip PARs, the Output gets the format's PAR; in a host without them, it keeps the host's. In
// version 3, the region is the size of the format in pixels, and not 1 more once the host rounds it outwards; in version 2
// (obsolete), the format's size in canonical units, so 457x778 pixels for 1K_Cinemascope at PAR 2.
void
testFormatRegion()
{
    std::printf("==== SeExpr, SeExprSimple: the Format region of definition, in hosts with and without multiple clip PARs ====\n");
    const struct {
        bool hostPARs; // the host has multiple clip PARs
        double hostPar; // the PAR of the Output before getClipPreferences()
        int format, w, h;
        double par; // the expected PAR of the Output
    } cases[] = {
        { true, 1., 9, 914, 778, 2. }, // 1K_Cinemascope
        { true, 1., 6, 1920, 1080, 1. }, // HD
        { false, 1., 9, 914, 778, 1. },
        { false, 768. / 720., 6, 1920, 1080, 768. / 720. },
        { false, 1.33, 6, 1920, 1080, 1.33 }, // 1920 * 1.33 / 1.33 is just above 1920
    };
    int savedPARs = 0;
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, &savedPARs);
    for (const char* id : { kPluginIdentifier, "fr.inria.openfx.SeExprSimple" }) {
        for (int major : { 2, 3 }) {
            for (const auto& c : cases) {
                char what[150];
                std::snprintf(what, sizeof(what), "%s %d, %s multiple clip PARs, PAR %g, format %d", id, major, c.hostPARs ? "with" : "without", c.hostPar, c.format);
                pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, c.hostPARs ? 1 : 0);
                OfxPlugin* p = findPlugin(id, major);
                if (!p) {
                    check(false, "%s: not found", what);
                    continue;
                }
                Effect describeEffect, ctx;
                if (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextGenerator) != 0) {
                    check(false, "%s: load/describe", what);
                    continue;
                }
                // the host asks for the clip preferences again when one of these params changes
                int slaves = 0;
                pGetDimension(PH(&ctx.props), kOfxImageEffectPropClipPreferencesSlaveParam, &slaves);
                bool rodSlave = false, formatSlave = false;
                for (int i = 0; i < slaves; ++i) {
                    const char* name = "";
                    pGetString(PH(&ctx.props), kOfxImageEffectPropClipPreferencesSlaveParam, i, &name);
                    rodSlave = rodSlave || !std::strcmp(name, "rod");
                    formatSlave = formatSlave || !std::strcmp(name, "format");
                }
                check(rodSlave && formatSlave, "%s: the Region of Definition (%d) and Format (%d) params change the clip preferences", what,
                      rodSlave, formatSlave);
                setOverrideInt(&ctx, "rod", 3); // Format
                setOverrideInt(&ctx, "format", c.format);
                Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
                out->connected = true;
                setupClipImage(out, kMaskW, kMaskH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
                Effect inst;
                inst.delegate = &ctx;
                setInstanceProps(inst, kMaskW, kMaskH, 100, kOfxImageEffectContextGenerator);
                if (ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
                    // as a host does: outArgs holds the PAR of the Output, which is then given to the clip
                    const char* const parProp = "OfxImageClipPropPAR_" kOfxImageEffectOutputClipName;
                    PropSet prefs;
                    pSetDouble(PH(&prefs), parProp, 0, c.hostPar);
                    OfxStatus st = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&prefs));
                    double par = 0.;
                    pGetDouble(PH(&prefs), parProp, 0, &par);
                    check(ok(st) && (par == c.par), "%s: getClipPreferences = %d, the PAR of the Output is %g (expected %g)", what, st, par, c.par);
                    pSetDouble(PH(&out->props), kOfxImagePropPixelAspectRatio, 0, par);

                    PropSet a, o;
                    pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
                    const double rs[2] = { 1., 1. };
                    pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
                    st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(inst), PH(&a), PH(&o));
                    double rod[4] = { -1., -1., -1., -1. };
                    pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, rod);
                    const double width = (major >= 3) ? c.w * c.par : c.w; // canonical
                    check((st == kOfxStatOK) && (rod[0] == 0.) && (rod[1] == 0.) && (std::fabs(rod[2] - width) < 1e-6) && (rod[3] == c.h),
                          "%s: getRegionOfDefinition = %d, %g,%g,%g,%g: %g x %g pixels (expected %g x %d)", what, st, rod[0], rod[1], rod[2],
                          rod[3], rod[2] / par, rod[3], width / c.par, c.h);
                    if (major >= 3) {
                        // a host rounds the region outwards to whole pixels
                        check(std::ceil(rod[2] / par) == c.w, "%s: the region has %g pixels in x once rounded outwards (expected %d)", what,
                              std::ceil(rod[2] / par), c.w);
                    }
                    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
                } else {
                    check(false, "%s: createInstance", what);
                }
                p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
            }
        }
    }
    pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, savedPARs);
}

// SeGrain's clip preferences: in version 2, on a host that supports multiple clip depths (and, in the second pass,
// pixel aspect ratios; in the third, neither, as an OFX 1.4 host may, where only the components and the
// premultiplication are set, here of a premultiplied RGBA Source; in the fourth, an XY Source, which keeps its
// components), the Output has the Source's components, depth, PAR and premultiplication, whatever the Sample
// and Sample Clean are (an 8-bit RGB Source at PAR 2, a float RGBA Sample and a half RGBA Sample Clean at PAR 1, a
// float Mask): the Sample inputs keep their own depth (float for half) and PAR, the Mask gets the Output's depth and
// PAR. In the filter context, the Output's components are the host's (not set), its premultiplication the Source's.
// In the paint context, and in version 1 (which declares a single depth and PAR), no clip depth, components or PAR
// is set.
void
testSeGrainClipPreferences()
{
    // srcComps: the Source's components, RGB or XY (an opaque Output, whatever the Source's premultiplication; both
    // are among the components that SeGrain keeps, so the Output gets them in the general context) or RGBA (the
    // Source's premultiplication passes through)
    int savedDepths = 1, savedPARs = 0; // the test host's, restored after each pass
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipDepths, 0, &savedDepths);
    pGetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, &savedPARs);
    const auto run = [&](bool hostDepths, bool hostPARs, const char* srcComps) {
        const bool srcRGBA = !std::strcmp(srcComps, kOfxImageComponentRGBA);
        std::printf("==== SeGrain: getClipPreferences, on a host %s multiple clip depths, %s multiple clip PARs, a premultiplied %s Source ====\n",
                    hostDepths ? "with" : "without", hostPARs ? "with" : "without", srcComps);
        // (read at the load action)
        pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipDepths, 0, hostDepths ? 1 : 0);
        pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, hostPARs ? 1 : 0);
        for (int major : { 1, 2 }) {
            OfxPlugin* p = findPlugin(kPluginIdentifierSeGrain, major);
            if (!p) {
                check(false, "SeGrain %d not found", major);
                continue;
            }
            Effect describeEffect;
            p->setHost(&gOfxHost);
            if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
                check(false, "SeGrain %d: load/describe", major);
                continue;
            }
            int depths = -1, pars = -1;
            pGetInt(PH(&describeEffect.props), kOfxImageEffectPropSupportsMultipleClipDepths, 0, &depths);
            pGetInt(PH(&describeEffect.props), kOfxImageEffectPropSupportsMultipleClipPARs, 0, &pars);
            check((depths == (major >= 2)) && (pars == (major >= 2)), "SeGrain %d supports multiple clip depths %d and PARs %d (%d)", major, depths,
                  pars, major >= 2);
            for (const char* context : { kOfxImageEffectContextGeneral, kOfxImageEffectContextFilter, kOfxImageEffectContextPaint }) {
                const bool paint = !std::strcmp(context, kOfxImageEffectContextPaint);
                const bool general = !std::strcmp(context, kOfxImageEffectContextGeneral);
                const std::string mask = paint ? "Brush" : "Mask";
                Effect ctx;
                PropSet inArgs;
                pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, context);
                if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
                    check(false, "SeGrain %d, %s context: describeInContext", major, context);
                    continue;
                }
                struct Setup {
                    std::string name;
                    const char* comps;
                    const char* depth; // the unmapped depth
                    double par;
                };
                // (the Sample inputs exist in version 2 only)
                const Setup setups[] = {
                    { kOfxImageEffectSimpleSourceClipName, srcComps, kOfxBitDepthByte, 2. },
                    { kOfxImageEffectOutputClipName, kOfxImageComponentRGBA, kOfxBitDepthFloat, 1. },
                    { mask, kOfxImageComponentAlpha, kOfxBitDepthFloat, 1. },
                    { "Sample", kOfxImageComponentRGBA, kOfxBitDepthFloat, 1. },
                    { "SampleClean", kOfxImageComponentRGBA, kOfxBitDepthHalf, 1. },
                };
                bool missing = false;
                for (const Setup& s : setups) {
                    Clip* c = ctx.clips.count(s.name) ? ctx.clips[s.name] : nullptr;
                    if (!c) {
                        missing = missing || (major >= 2) || (s.name.compare(0, 6, "Sample") != 0);
                        continue;
                    }
                    c->connected = true;
                    setupClipImage(c, kMaskW, kMaskH, s.comps, std::strcmp(s.depth, kOfxBitDepthHalf) ? s.depth : kOfxBitDepthFloat, false);
                    pSetString(PH(&c->props), kOfxImageClipPropUnmappedPixelDepth, 0, s.depth);
                    pSetDouble(PH(&c->props), kOfxImagePropPixelAspectRatio, 0, s.par);
                }
                if (missing) {
                    check(false, "SeGrain %d, %s context: a clip is missing", major, context);
                    continue;
                }
                // a premultiplied Source: the Output is opaque if it is RGB, else premultiplied
                pSetString(PH(&ctx.clips[kOfxImageEffectSimpleSourceClipName]->props), kOfxImageEffectPropPreMultiplication, 0,
                           kOfxImagePreMultiplied);
                Effect inst;
                inst.delegate = &ctx;
                setInstanceProps(inst, kMaskW, kMaskH, 100, context);
                if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
                    check(false, "SeGrain %d, %s context: createInstance", major, context);
                    continue;
                }
                PropSet o;
                const OfxStatus st = p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&o));
                check(ok(st), "SeGrain %d, %s context: getClipPreferences = %d", major, context, st);
                const auto str = [&](const std::string& prop) -> std::string {
                    const char* v = nullptr;
                    return ((pGetString(PH(&o), prop.c_str(), 0, &v) == kOfxStatOK) && v) ? v : "not set";
                };
                const auto par = [&](const std::string& clip) {
                    double v = 0.;
                    return (pGetDouble(PH(&o), ("OfxImageClipPropPAR_" + clip).c_str(), 0, &v) == kOfxStatOK) ? v : 0.;
                };
                const bool sets = (major >= 2) && !paint;
                // the Source's depth for the Source, the Output and the Mask; the Samples' own, float for half
                const std::pair<std::string, const char*> depthsExpected[] = {
                    { kOfxImageEffectSimpleSourceClipName, kOfxBitDepthByte },
                    { kOfxImageEffectOutputClipName, kOfxBitDepthByte },
                    { mask, kOfxBitDepthByte },
                    { "Sample", kOfxBitDepthFloat },
                    { "SampleClean", kOfxBitDepthFloat },
                };
                for (const auto& d : depthsExpected) {
                    const std::string v = str("OfxImageClipPropDepth_" + d.first);
                    const std::string expected = (sets && hostDepths) ? d.second : "not set";
                    check(v == expected, "SeGrain %d, %s context: the depth of %s is %s (%s)", major, context, d.first.c_str(), v.c_str(),
                          expected.c_str());
                }
                const std::string outComps = str("OfxImageClipPropComponents_Output");
                const std::string outCompsExpected = (sets && general) ? srcComps : "not set";
                check(outComps == outCompsExpected, "SeGrain %d, %s context: the components of the Output are %s (%s)", major, context,
                      outComps.c_str(), outCompsExpected.c_str());
                const std::string premult = str(kOfxImageEffectPropPreMultiplication);
                const std::string premultExpected = !sets ? "not set" : srcRGBA ? kOfxImagePreMultiplied
                                                                                : kOfxImageOpaque;
                check(premult == premultExpected, "SeGrain %d, %s context: the premultiplication is %s (%s)", major, context, premult.c_str(),
                      premultExpected.c_str());
                const double parExpected = (sets && hostPARs) ? 2. : 0.; // (0: not set)
                check((par(kOfxImageEffectOutputClipName) == parExpected) && (par(mask) == parExpected) && (par("Sample") == 0.) && (par("SampleClean") == 0.),
                      "SeGrain %d, %s context: the PARs of the Output (%g) and the %s (%g) are %g (0: not set), the Samples' are not set (%g %g)",
                      major, context, par(kOfxImageEffectOutputClipName), mask.c_str(), par(mask), parExpected, par("Sample"), par("SampleClean"));
                p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
            }
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
        pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipDepths, 0, savedDepths);
        pSetInt(PH(&gHostProps), kOfxImageEffectPropSupportsMultipleClipPARs, 0, savedPARs);
    };
    run(true, false, kOfxImageComponentRGB);
    run(true, true, kOfxImageComponentRGB);
    // an XY Source keeps its components (not mapped to RGBA)
    run(true, true, kNatronOfxImageComponentXY);
    // an OFX 1.4 host that supports neither: the components and the premultiplication are still set
    run(false, false, kOfxImageComponentRGBA);
}

// The alpha that SeExpr writes without an alpha expression where it must be 1 (#692):
//  - an RGB first input has alpha 1 in the range of the depth (255 in bytes; it was the integer 1, 1/255), e.g. with
//    Output Components RGBA and an empty alpha script in the general context;
//  - with Output Components RGB, a first input without alpha (RGB) gives alpha 1 also out of its bounds (getClipPreferences
//    declares Opaque), when the host gives an RGBA output (generator context);
//  - with Output Components RGB, no first input and empty RGB expressions, isIdentity does not return the first input
//    (unconnected: transparent black), since the render gives alpha 1; with a first input connected, it does.
void
testOpaqueAlpha()
{
    OfxPlugin* p = findPlugin(kPluginIdentifier);
    if (!p) {
        check(false, "%s not found", kPluginIdentifier);

        return;
    }
    Effect describeEffect;
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(describeEffect), nullptr, nullptr))) {
        check(false, "load/describe");

        return;
    }
    const std::vector<std::pair<const char*, std::string>> rgbOnly = { { "script", "[0.9, 0.1, 0.3]" }, { "alphaScript", "" } };
    const struct {
        const char* what;
        const char* context;
        int outputComponents; // 0 RGBA, 1 RGB
        const char* depth;
        int srcW; // the width of the RGB first input (the output is kMaskW wide)
        float one; // alpha 1 in the range of depth
    } cases[] = {
        { "general context, 8-bit RGB first input, Output Components RGBA, empty alpha script", kOfxImageEffectContextGeneral, 0, kOfxBitDepthByte,
          kMaskW, 255.f },
        { "generator context, RGB first input narrower than the output, Output Components RGB, RGBA output", kOfxImageEffectContextGenerator, 1,
          kOfxBitDepthFloat, kMaskW - 2, 1.f },
    };
    for (const auto& c : cases) {
        std::printf("==== %s, %s: alpha %g everywhere ====\n", kPluginIdentifier, c.what, c.one);
        std::vector<float> px;
        const OfxStatus st = renderComponents(p, c.context, rgbOnly, c.outputComponents, kOfxImageComponentRGB, kOfxImageComponentRGBA, &px, c.depth, c.srcW);
        check(ok(st), "render = %d, error \"%s\"", st, gPersistentError.c_str());
        if (!ok(st)) {
            continue;
        }
        int bad = 0;
        for (int i = 0; i < kMaskW * kMaskH; ++i) {
            if (px[4 * i + 3] != c.one) {
                if (bad < 3) {
                    std::printf("  pixel %d: alpha %g\n", i, px[4 * i + 3]);
                }
                ++bad;
            }
        }
        check(bad == 0, "alpha %g (%d wrong)", c.one, bad);
    }

    for (const char* id : { kPluginIdentifier, "fr.inria.openfx.SeExprSimple" }) {
        OfxPlugin* q = (id == kPluginIdentifier) ? p : findPlugin(id);
        if (!q) {
            check(false, "%s not found", id);
            continue;
        }
        if (q != p) {
            Effect d;
            q->setHost(&gOfxHost);
            if (!ok(q->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(q->mainEntry(kOfxActionDescribe, EH(d), nullptr, nullptr))) {
                check(false, "load/describe");
                continue;
            }
        }
        for (bool connected : { false, true }) {
            std::printf("==== %s, generator context, Output Components RGB, empty RGB expressions, first input %s: %s ====\n", id,
                        connected ? "connected" : "not connected", connected ? "identity" : "not an identity");
            Effect ctx;
            PropSet inArgs;
            pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextGenerator);
            if (!ok(q->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
                check(false, "describeInContext");
                continue;
            }
            setOverrideInt(&ctx, "validate", 1);
            setOverrideInt(&ctx, "outputComponents", 1); // RGB
            for (const char* name : { "script", "rExpr", "gExpr", "bExpr" }) {
                if (ctx.params.count(name)) {
                    setOverrideString(&ctx, name, "");
                }
            }
            Clip* src = ctx.clips["1"];
            Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
            if (!src || !out) {
                check(false, "no first input or Output clip");
                continue;
            }
            src->connected = connected;
            out->connected = true;
            setupClipImage(src, kMaskW, kMaskH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            setupClipImage(out, kMaskW, kMaskH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            Effect inst;
            inst.delegate = &ctx;
            setInstanceProps(inst, kMaskW, kMaskH, 100, kOfxImageEffectContextGenerator);
            if (!ok(q->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
                check(false, "createInstance");
                continue;
            }
            PropSet a;
            pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
            pSetString(PH(&a), kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
            int win[4] = { 0, 0, kMaskW, kMaskH };
            pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, win);
            double rs[2] = { 1., 1. };
            pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
            PropSet o;
            const OfxStatus st = q->mainEntry(kOfxImageEffectActionIsIdentity, EH(inst), PH(&a), PH(&o));
            check(st == (connected ? kOfxStatOK : kOfxStatReplyDefault), "isIdentity = %d", st);
            q->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
        if (q != p) {
            q->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
}

int
main(int /*argc*/,
     char** /*argv*/)
{
    initHost();
    OfxPlugin* p = findPlugin(kPluginIdentifier);
    if (!p) {
        std::printf("FAIL: %s not found\n", kPluginIdentifier);

        return 1;
    }
    Effect describeEffect, ctx;
    if (loadAndDescribe(p, describeEffect, ctx, kOfxImageEffectContextFilter) != 0) {
        std::printf("FAIL: load/describe\n");

        return 1;
    }
    const int W = 8, H8 = 8;
    // the default input frame range, relative to the current frame: -5..5
    ctx.params["frameRange"].hasOv = true;
    ctx.params["frameRange"].ov.i = { -5, 5 };
    setOverrideInt(&ctx, "validate", 1); // the script is only run once validated
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* out = ctx.clips[kOfxImageEffectOutputClipName];
    if (!src || !out) {
        std::printf("FAIL: no Source or Output clip\n");

        return 1;
    }
    src->connected = true;
    out->connected = true;
    setupClipImage(src, W, H8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(out, W, H8, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    for (size_t i = 0; i < (size_t)W * H8 * 4; ++i) {
        reinterpret_cast<float*>(src->buffer.data())[i] = 0.5f;
    }
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, W, H8, 100, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("FAIL: CreateInstance\n");

        return 1;
    }

    std::printf("==== getFramesNeeded(): frames that depend only on the frame ====\n");
    const struct {
        const char* script;
        std::vector<double> ranges;
    } knownScripts[] = {
        { "cpixel(1, frame - 2, x, y)", { 8., 8., 10., 10. } },
        { "cpixel(1, frame, x, y) + cpixel(1, frame + 3, x, y)", { 10., 10., 13., 13. } },
        { "cpixel(1, floor(frame / 2) * 2 + 1, x, y)", { 10., 10., 11., 11. } },
        { "cpixel(1, frame + floor(abs(sin(frame)) * 2), x, y)", { 10., 10., 11., 11. } }, // a function of the frame (sin(10) = -0.544)
        { "cpixel(1, frame > 5 ? frame - 1 : frame + 1, x, y)", { 9., 9., 10., 10. } }, // ?: of the frame
        { "cpixel(1, x > 0 ? frame : frame + 1, x, y)", { 10., 10., 11., 11. } }, // ?: on x of two computable frames: both
        // local variables, with the values of their assignments (and of both branches of an if)
        { "f = frame - 2; cpixel(1, f, x, y)", { 8., 8., 10., 10. } },
        { "f = frame; f = f + 1; cpixel(1, f, x, y)", { 10., 10., 11., 11. } },
        { "frame = 3; cpixel(1, frame + 1, x, y)", { 4., 4., 10., 10. } },
        { "frame -= 2; cpixel(1, frame, x, y)", { 8., 8., 10., 10. } },
        { "o = 3; cpixel(1, frame - o, x, y)", { 7., 7., 10., 10. } },
        { "y = 2; cpixel(1, frame - y, x, y)", { 8., 8., 10., 10. } },
        { "f = frame; if (x > 0) { f = frame + 1; } cpixel(1, f, x, y)", { 10., 10., 11., 11. } },
        { "f = frame; if (x > 0) { f = frame + 9; } else { f = frame - 9; } cpixel(1, f, x, y)", { 1., 1., 10., 10., 19., 19. } },
        { "cpixel(2 - 1, frame - 3, x, y)", { 7., 7., 10., 10. } }, // an input index computed from constants
        { "cpixel(1, frame + smoothstep(frame, 0, 20), x, y)", { 10., 10., 11., 11. } }, // a builtin of the allowlist
        { "cpixel(1, frame + choose(0.9, 1, 2), x, y)", { 10., 10., 12., 12. } },
        // an input index that is one of two values (both branches of a ?: on x): the frame is added to both inputs
        { "cpixel(x > 3 ? 1 : 2, frame - 3, x, y)", { 7., 7., 10., 10. } },
        // short-circuit operators: the operand that is not evaluated does not make the frame unknown
        { "cpixel(1, frame + (1 || x) * 5, x, y)", { 10., 10., 15., 15. } },
        { "cpixel(1, frame + (0 && x) * 5, x, y)", { 10., 10. } },
        { "cpixel(1, frame + (frame > 0 || x > 0) * 3, x, y)", { 10., 10., 13., 13. } },
        { "cpixel(1, frame + (x > 0 || frame > 0), x, y)", { 10., 10., 11., 11. } }, // always true at 10
        // a comparison or a logical operator on x is 0 or 1: both frames
        { "cpixel(1, frame + (x > 0), x, y)", { 10., 10., 11., 11. } },
        { "cpixel(1, frame + (x > 0 && frame > 0), x, y)", { 10., 10., 11., 11. } },
        { "cpixel(1, frame + (x != x) * 5, x, y)", { 10., 10., 15., 15. } },
        { "cpixel(1, frame + (u < 0.5 ? -1 : 1), x, y)", { 9., 9., 10., 10., 11., 11. } },
        { "cpixel(1, frame + printf(\"%f\", x), x, y)", { 10., 10. } }, // printf() is 0 (not evaluated: no output)
        // a local variable keeps its value between pixels (0 before its first assignment)
        { "if (x > 0) { frame = 2; } cpixel(1, frame, x, y)", { 0., 0., 2., 2., 10., 10. } },
        // frame = frame + 2 at each pixel on a branch: the values do not converge; those found, and the default range
        // the builtins that convert an argument to int, evaluated with valid arguments
        { "cpixel(1, frame + pick(frame, 0, 3), x, y)", { 10., 10., 13., 13. } },
        { "cpixel(1, frame + cycle(frame, 0, 3), x, y)", { 10., 10., 12., 12. } },
        { "cpixel(1, frame + spline(0.5, 0, 1, 2, 3), x, y)", { 10., 10., 12., 12. } },
        { "cpixel(1, frame + [1, 2, 3][1], x, y)", { 10., 10., 12., 12. } }, // a vector literal, indexed
        { "cpixel(1, frame + ~0.25, x, y)", { 10., 10., 11., 11. } }, // ~0.25 = 0.75
        // a call in a branch that is not taken keeps its frames (a superset)
        { "x > 1e6 ? cpixel(1, frame + 3, x, y) : cpixel(1, frame, x, y)", { 10., 10., 13., 13. } },
        { "if (x > 1e6) { c = cpixel(1, frame + 4, x, y); } else { c = cpixel(1, frame, x, y); } c", { 10., 10., 14., 14. } },
        { "cpixel(1, sqrt(frame - 20), x, y)", { 5., 15., 10., 10. } }, // NaN: the default range, as before #176
        { "cpixel(1, frame + 2e9, x, y)", { 10., 10., 2000000010., 2000000010. } }, // an int frame is used as is
        // getVar() of a local variable (assigned before the call), and of the external frame (in the assignment of f)
        { "f = frame - 1; g = getVar(\"f\", 0) - 1; cpixel(1, g, x, y)", { 8., 8., 10., 10. } },
        { "frame = getVar(\"frame\", 0) - 4; cpixel(1, frame, x, y)", { 6., 6., 10., 10. } },
        // strings as the lexer reads them: \" ends the string if no other quote follows on the line
        { "a = printf(\"%v\\\", frame); b = frame - 2; cpixel(1, b, x, y)", { 8., 8., 10., 10. } },
        { "c = printf(\"\\\\\"); f = frame - 3; cpixel(1, f, x, y)", { 7., 7., 10., 10. } },
        { "c = printf(\"a\\\" = 1\"); f = frame - 3; cpixel(1, f, x, y)", { 7., 7., 10., 10. } }, // an escaped quote
        { "cpixel(1, frame + pvoronoi([5, 5, 5], 0.5, 0)[0] * 0, x, y)", { 10., 10. } }, // pvoronoi() without fbm
    };
    for (const auto& k : knownScripts) {
        const std::vector<double> r = framesNeeded(p, ctx, inst, k.script, 10.);
        check(r == k.ranges, "%s at 10: %s (expected %s)", k.script, rangesString(r).c_str(), rangesString(k.ranges).c_str());
    }
    std::printf("==== getFramesNeeded(): frames that depend on other values: the input frame range (-5..5) ====\n");
    const char* const unknownScripts[] = {
        "cpixel(1, frame + x, x, y)",
        "cpixel(1, frame + x - y, x, y)",
        "cpixel(1, frame + floor(u - v), x, y)",
        "cpixel(1, frame + floor(x / 1920), x, y)",
        "cpixel(1, frame + floor(log(x)), x, y)",
        "cpixel(1, frame + floor(u), x, y)",
        "cpixel(1, frame + 1 / x, x, y)",
        "cpixel(1, frame + 10 * cpixel(1, frame, x, y)[0], x, y)", // depends on a pixel value
        "cpixel(1, frame + round(clamp(u, 0, 1) * 10), x, y)", // slit-scan
        "cpixel(1, frame + round(clamp(r, 0, 1) * 4), x, y)", // time displacement by a pixel value
        "cpixel(1, frame + Cs[0] - Cs[1], x, y)", // components of a vector variable
        "cpixel(1, frame + clamp(floor(u * 3), 0, 2), x, y)",
        "cpixel(1, frame + floor(1 / x), x, y)",
        "cpixel(1, frame + floor(exp(-x)), x, y)",
        "cpixel(1, frame + floor(atan2(y, x)), x, y)",
        "cpixel(1, frame + abs(x) / x, x, y)",
        "f = frame + x; cpixel(1, f, x, y)", // a local variable that depends on x
        // local variables that depend on another variable
        // unsound with the analysis of round 3: assignments to frame, locals shadowing external variables
        "frame = frame + x; cpixel(1, frame, x, y)",
        "x = x + frame; cpixel(1, x, x, y)",
        "u = u * 10; cpixel(1, frame + u, x, y)",
        "Cs = Cs * 4; cpixel(1, frame + Cs[0], x, y)",
        "f = frame # comment = 1\n; cpixel(1, f + x, x, y)",
        "cpixel(1, frame + noise(x), x, y)", // a function that is not in the allowlist
        "cpixel(1, frame + cpixel(1, frame, x, y)[0], x, y)",
        // builtins that are not in the allowlist because they convert an argument to int or allocate a size from an
        // argument on the stack: a call in a branch that is not taken must not be evaluated (pick(1, 0, 1e9) did
        // alloca(1e9 * 8) twice: a stack overflow)
        "frame < 1e6 ? 0 : cpixel(1, frame + pick(1, 0, 1e9), x, y)",
        "frame < 1e6 ? 0 : cpixel(1, frame + pick(1, 0, 3e6), x, y)",
        "frame < 1e6 ? 0 : cpixel(1, frame + cycle(1, 0, 1e20), x, y)",
        "frame < 1e6 ? 0 : cpixel(1, frame + spline(sqrt(frame - 20), 0, 1, 2, 3), x, y)",
        "frame < 1e6 ? 0 : cpixel(1, frame + noise(frame * 1e300), x, y)",
        "frame < 1e6 ? 0 : cpixel(1, frame + hash(sqrt(frame - 20)), x, y)",
        // pick() and cycle() are evaluated for each component of a vector result (#286: pick() of [3, 3e6, 3] did
        // alloca(3e6 * 8) twice, a stack overflow)
        "frame < 1e6 ? 0 : cpixel(1, frame + pick(frame, [0, 0, 0], [3, 3e6, 3])[0], x, y)",
        // a number that is too large for a double (1e400 is infinite): not a frame (#286)
        "cpixel(1, frame + 1e400, x, y)",
    };
    for (const char* script : unknownScripts) {
        // the default range and the current frame (always fetched), and possibly the frames of the evaluation with NaN
        // for the other variables (e.g. through local variables), as before #176
        const std::vector<double> r = framesNeeded(p, ctx, inst, script, 10.);
        check(covers(r, { 5., 15., 10., 10. }), "%s at 10: %s (expected at least [5,15] [10,10])", script, rangesString(r).c_str());
    }
    std::printf("==== getFramesNeeded(): no right-hand side is evaluated to find the variable of an assignment (crashes) ====\n");
    {
        // each must not crash (pick() did alloca(16 GB), pnoise() a % 0...), print nothing, and give at least these
        const struct {
            const char* script;
            std::vector<double> ranges;
        } scripts[] = {
            { "h = 10; c = pick(u, 2, h); cpixel(1, frame - c, x, y)", { 0., 0., 4., 4., 8., 8., 10., 10. } }, // pick() is 2..10
            { "a = 0; c = pick(0.5, a, -2000000); cpixel(1, frame - 1, x, y) + c", { 9., 9., 10., 10. } },
            { "if (frame > 1e6) { a = pick(1, 0, 3e6); } cpixel(1, frame, x, y)", { 10., 10. } },
            { "b = 1; a = pick(1, 0, b * -1e-243); cpixel(1, frame + a, x, y)", { 10., 10. } },
            { "p = 0; cpixel(1, frame + pnoise([frame, 0, 0], [p, p, p]), x, y)", { 5., 15., 10., 10. } },
            { "l = -1073741824; h = 1073741824; cpixel(1, frame + cycle(frame, l, h), x, y)", { 5., 15., 10., 10. } },
            { "s = 1e300; cpixel(1, frame + noise(frame * s), x, y)", { 5., 15., 10., 10. } },
            { "if (frame > 1e6) { a = printf(\"HELLO %f\", frame); } cpixel(1, frame, x, y)", { 10., 10. } },
            { "f = frame # a comment with = and \"a = b\"\n; g = printf(\"x = 1\"); cpixel(1, f - 1 + g, x, y)", { 9., 9., 10., 10. } },
            // pvoronoi(p, jitter, fbmScale): fbm distortion of a point near 5e8 (int(floor(p)) out of range in vfbm())
            { "x > 1e6 ? cpixel(1, frame + pvoronoi([5e8, 5e8, 5e8], 0.5, 1)[0], x, y) : 0", { 5., 15., 10., 10. } },
        };
        for (const auto& c : scripts) {
            const std::vector<double> r = framesNeeded(p, ctx, inst, c.script, 10.);
            check(covers(r, c.ranges), "%s at 10: %s (expected at least %s)", c.script, rangesString(r).c_str(), rangesString(c.ranges).c_str());
        }
    }

    std::printf("==== getFramesNeeded(): a local variable whose values do not converge between pixels ====\n");
    {
        const char* script = "if (x > 3) { frame = frame - 2; } else { frame = frame + 2; } cpixel(1, frame, x, y)";
        const std::vector<double> r = framesNeeded(p, ctx, inst, script, 10.);
        check(covers(r, { 5., 15., 2., 2., 8., 8., 10., 10. }), "%s at 10: %s (expected at least [5,15] [2,2] [8,8] [10,10])", script, rangesString(r).c_str());
    }

    std::printf("==== getFramesNeeded(): NaN intermediate values ====\n");
    {
        // sqrt(-10) is NaN (true for ?: in the render): the analysis does not compute it (#286), the condition is
        // unknown, both branches: frame + 3, and the default range for frame + x
        const char* script = "cpixel(1, sqrt(frame - 20) ? frame + 3 : frame + x, x, y)";
        const std::vector<double> r = framesNeeded(p, ctx, inst, script, 10.);
        check(r == std::vector<double>({ 5., 15., 10., 10., 13., 13. }), "%s at 10: %s (expected [5,15] [10,10] [13,13])", script, rangesString(r).c_str());
        // the same through the partial evaluation
        const char* script2 = "cpixel(1, (sqrt(frame - 20) + 0 * x) ? frame + 3 : frame + x, x, y)";
        const std::vector<double> r2 = framesNeeded(p, ctx, inst, script2, 10.);
        check(covers(r2, { 5., 15., 10., 10. }) && covers(r2, { 13., 13. }), "%s at 10: %s (expected at least [5,15] [10,10], which has 13)", script2, rangesString(r2).c_str());
    }

    std::printf("==== getFramesNeeded(): no NaN or infinite value is computed, the same with -ffast-math (#286) ====\n");
    {
        // The arguments of each operator and function are checked against its domain before it is evaluated: out of it
        // (a NaN or an infinite value in SeExpr), or above 1e100, the value is unknown, which gives the default range
        // (5..15) and frame 10. No floating-point exception is raised (invalid: NaN; overflow and division by zero:
        // infinite values). The flags are evidence at -O2 only: without FENV_ACCESS (and with -fno-trapping-math, which
        // -Ofast implies) the compiler may move or drop floating-point operations; at -Ofast, the evidence is the exact
        // frames.
        const struct {
            const char* script;
            std::vector<double> ranges;
        } scripts[] = {
            // domains: in them, the value; out of them (NaN in SeExpr), unknown
            { "cpixel(1, frame + sqrt(frame - 1), x, y)", { 10., 10., 13., 13. } },
            { "cpixel(1, frame + sqrt(frame - 20), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + acos(frame / 20), x, y)", { 10., 10., 11., 11. } }, // 11.05
            { "cpixel(1, frame + acos(frame), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + fmod(frame, 4), x, y)", { 10., 10., 12., 12. } },
            { "cpixel(1, frame + fmod(frame, 0), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + pow(-frame, 0.5), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + (-frame) ^ 0.5, x, y)", { 10., 10. } }, // ^ is 0 for a negative base (SeExpr)
            { "cpixel(1, frame + noise(sqrt(frame - 20)), x, y)", { 5., 15., 10., 10. } }, // a guarded function
            // hash() converts a negative fraction to uint32_t (undefined), also for the index of pick(): unknown, and
            // pick() is one of the integers from lo to hi
            { "cpixel(1, frame + hash(-frame) * 0, x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + pick(-frame, 0, 2), x, y)", { 10., 10., 11., 11., 12., 12. } },
            { "cpixel(1, frame + ([1, 2, 3] / [1, 0, 1])[0], x, y)", { 5., 15., 10., 10. } }, // each component
            // infinite values: log(0), 0 ^ -1, overflows, a division by 0 (partial evaluation), inf - inf
            { "cpixel(1, frame + log(frame - 10), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + 0 ^ -1, x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + exp(frame * 100), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + exp(frame * 100) - exp(frame * 100), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + (x > 3 ? frame : -frame) / 0, x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + (x > 3 ? exp(frame * 70) : 1) * exp(frame * 70) * 0, x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + (x > 3 ? exp(frame * 100) : 0) - exp(frame * 100), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + gamma(frame, 0), x, y)", { 5., 15., 10., 10. } }, // pow(frame, 1 / 0)
            // ortho() = norm(cross()): the length of a cross product of large operands overflows
            { "cpixel(1, frame + ortho([1, 0, 0], [0, frame, 0])[2], x, y)", { 10., 10., 11., 11. } },
            { "cpixel(1, frame + ortho([frame * 1e98, 0, 0], [0, 1e99, 0])[2], x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + norm(cross([frame * 1e98, 0, 0], [0, 1e99, 0]))[2], x, y)", { 5., 15., 10., 10. } },
            // curve() and ccurve() with constant control points at distinct integer positions; otherwise unknown
            { "cpixel(1, curve(frame, 0, 0, 1, 100, 50, 1), x, y)", { 5., 5., 10., 10. } },
            { "cpixel(1, frame + ccurve(frame, 0, [0, 0, 0], 1, 100, [50, 50, 50], 1)[0], x, y)", { 10., 10., 15., 15. } },
            { "cpixel(1, curve(frame, 5, 1, 4, 5, 2, 4), x, y)", { 5., 15., 10., 10. } }, // coincident positions
            { "cpixel(1, curve(frame, 0, 0, 1, 99.5, 50, 1), x, y)", { 5., 15., 10., 10. } }, // not an integer
            { "f = 100; cpixel(1, curve(frame, 0, 0, 1, f, 50, 1), x, y)", { 5., 15., 10., 10. } }, // read at the prep
            { "cpixel(1, curve(frame * 1e40, 0, 0, 1, 100, 50, 1), x, y)", { 5., 15., 10., 10. } }, // a large parameter
            // functions whose domain can not be checked from their arguments: not analyzed
            { "cpixel(1, frame + angle([1, 0, 0], [0, 1, 0]), x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + up([1, 0, 0], [0, 1, 0])[0], x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + hsi([1, 0.5, 0.2], 0, 1, 1)[0], x, y)", { 5., 15., 10., 10. } },
            { "cpixel(1, frame + midhsi([1, 0.5, 0.2], 0, 1, 1, 0.5)[0], x, y)", { 5., 15., 10., 10. } },
            // a ?: evaluates only the selected branch (as SeExpr), && and || their second operand only if needed
            { "cpixel(1, frame > 20 ? sqrt(frame - 20) : sin(frame) + frame, x, y)", { 9., 9., 10., 10. } }, // 9.46
            { "cpixel(1, frame + (frame > 20 && sqrt(frame - 20) > 1) * 5, x, y)", { 10., 10. } },
            { "cpixel(1, frame + (frame < 20 || log(frame - 10) > 1) * 5, x, y)", { 10., 10., 15., 15. } },
        };
        for (const auto& c : scripts) {
            std::feclearexcept(FE_ALL_EXCEPT);
            const std::vector<double> r = framesNeeded(p, ctx, inst, c.script, 10.);
            const int raised = std::fetestexcept(FE_INVALID | FE_OVERFLOW | FE_DIVBYZERO);
            check((r == c.ranges) && (raised == 0), "%s at 10: %s (expected %s)%s%s%s", c.script, rangesString(r).c_str(), rangesString(c.ranges).c_str(),
                  (raised & FE_INVALID) ? ", raised FE_INVALID (a NaN)" : "", (raised & FE_OVERFLOW) ? ", raised FE_OVERFLOW" : "",
                  (raised & FE_DIVBYZERO) ? ", raised FE_DIVBYZERO" : "");
        }
        // a curve retime (monotone spline) at its last control point, frame 100: frame 50 (as Natron 2.5.0)
        const char* script = "cpixel(1, curve(frame, 1, 1, 4, 100, 50, 4), x, y)";
        const std::vector<double> r = framesNeeded(p, ctx, inst, script, 100.);
        check(r == std::vector<double>({ 50., 50., 100., 100. }), "%s at 100: %s (expected [50,50] [100,100])", script, rangesString(r).c_str());
    }

    std::printf("==== getFramesNeeded(): frames that depend only on the frame, through partial evaluation ====\n");
    {
        const struct {
            const char* script;
            std::vector<double> ranges;
        } scripts[] = {
            { "cpixel(1, frame + fbm(frame), x, y)", { 10., 10., 11., 11. } },
            { "cpixel(1, [frame, x, y][0], x, y)", { 10., 10. } },
            { "cpixel(1, frame + pow(x, 0), x, y)", { 10., 10., 11., 11. } },
            { "cpixel(1, frame + contrast(x, 0), x, y)", { 10., 10., 11., 11. } }, // 10.5, rounded
            { "cpixel(1, getVar(\"frame\", 0) - 1, x, y)", { 9., 9., 10., 10. } },
            { "cpixel(1, floor(x > 3 ? frame - 3 : frame + 3), x, y)", { 7., 7., 10., 10., 13., 13. } },
            { "cpixel(1, frame + (x > 3 ? [1, 2, 3] : [4, 5, 6])[1], x, y)", { 10., 10., 12., 12., 15., 15. } },
            // values that are not all known: the known ones, and the default range
            { "cpixel(1, x > 3 ? log(0) : frame - 1, x, y)", { 5., 15., 9., 9., 10., 10. } },
            { "cpixel(1, frame + boxstep(x, 0), x, y)", { 10., 10., 11., 11. } }, // boxstep() is 0 or 1
            { "cpixel(1, [frame - 1, frame - 2, frame - 3][x], x, y)", { 0., 0., 7., 7., 8., 8., 9., 9., 10., 10. } }, // or 0
            { "a = [1, 2, 3]; b = a * (x > 3); cpixel(1, frame - b[2], x, y)", { 7., 7., 10., 10. } },
            { "cpixel(1, frame + ((x > 3 ? [0, 1, 0] : [1, 0, 0]) * 2)[1], x, y)", { 10., 10., 12., 12. } },
        };
        for (const auto& c : scripts) {
            const std::vector<double> r = framesNeeded(p, ctx, inst, c.script, 10.);
            check(r == c.ranges, "%s at 10: %s (expected %s)", c.script, rangesString(r).c_str(), rangesString(c.ranges).c_str());
        }
    }

    // Expressions too large or too deep to analyze (eed2e4e6): the default range is used, quickly (and without running
    // out of the stack)
    {
        std::string large;
        for (int i = 0; i < 1000; ++i) {
            large += "a" + std::to_string(i) + " = frame; if (x > " + std::to_string(i) + ") { a" + std::to_string(i) + " = frame + 1; }\n";
        }
        large += "cpixel(1, a999, x, y)";
        std::string deep = "cpixel(1, x";
        for (int i = 0; i < 20000; ++i) {
            deep += " + 1";
        }
        deep += ", x, y)";
        const struct {
            const char* title;
            const std::string& script;
            const char* shown;
        } limits[] = {
            { "a large expression (1000 if blocks, 1000 locals) is not analyzed", large, nullptr },
            { "a deep expression (20000 terms) is not analyzed (the stack)", deep, "cpixel(1, x + 1 + 1... (20000 terms)" },
        };
        for (const auto& c : limits) {
            std::printf("==== getFramesNeeded(): %s ====\n", c.title);
            const auto start = std::chrono::steady_clock::now();
            const std::vector<double> r = framesNeeded(p, ctx, inst, c.script.c_str(), 10.);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const std::string shown = c.shown ? std::string(c.shown) : c.script.substr(0, 40) + "...";
            check(covers(r, { 5., 15., 10., 10. }) && (seconds < 2.), "%s at 10: %s in %.2f s (expected at least [5,15] [10,10], in less than 2 s)", shown.c_str(), rangesString(r).c_str(), seconds);
        }
    }

    std::printf("==== getFramesNeeded(): the depth of the parse tree is capped (256), on a thread with a 512 KB stack ====\n");
    {
        // frame + 0 + 0...: a depth of terms + 2 or so; below the cap, the frame is found
        struct DeepCase {
            OfxPlugin* p;
            Effect* ctx;
            Effect* inst;
            int terms;
            std::vector<double> r;
        };
        DeepCase cases[2] = { { p, &ctx, &inst, 240, {} }, { p, &ctx, &inst, 300, {} } };
        for (DeepCase& c : cases) {
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setstacksize(&attr, 512 * 1024);
            pthread_t thread;
            const int err = pthread_create(&thread, &attr, [](void* arg) -> void* {
                DeepCase* d = static_cast<DeepCase*>(arg);
                std::string script = "cpixel(1, frame";
                for (int i = 0; i < d->terms; ++i) {
                    script += " + 0";
                }
                script += " - 2, x, y)";
                d->r = framesNeeded(d->p, *d->ctx, *d->inst, script.c_str(), 10.);

                return nullptr;
            }, &c);
            pthread_attr_destroy(&attr);
            check(err == 0, "pthread_create = %d", err);
            if (err == 0) {
                pthread_join(thread, nullptr);
            }
        }
        check(cases[0].r == std::vector<double>({ 8., 8., 10., 10. }), "cpixel(1, frame + 0 + 0... - 2 (240 terms) at 10: %s (expected [8,8] [10,10])", rangesString(cases[0].r).c_str());
        check(covers(cases[1].r, { 5., 15., 10., 10. }), "cpixel(1, frame + 0 + 0... - 2 (300 terms) at 10: %s (expected at least [5,15] [10,10]: deeper than the cap)", rangesString(cases[1].r).c_str());
    }

    std::printf("==== getFramesNeeded(): the work of the whole evaluations is capped (kStubMaxEvalWork, 5e6 nodes) (#286) ====\n");
    {
        // floor(sin(sin(...(a + b)))) with a and b of 32 values each (1024 combinations): each node is evaluated by
        // SeExpr after its children are checked, so the work is the sum of the subtree sizes, times 1024. With 90
        // nested functions (4.6e6 nodes) the frames are exact; with 100 (5.6e6), the analysis stops: the default range
        // and the current frame (the budget is spent before the call is recorded). Without the cap, 100 is exact too.
        struct ChainCase {
            int depth;
            bool overBudget;
        } cases[] = { { 90, false }, { 100, true } };
        for (const ChainCase& c : cases) {
            std::string e = "a + b";
            for (int i = 0; i < c.depth; ++i) {
                e = "sin(" + e + ")";
            }
            const std::string script = "a = pick(u, 0, 31); b = pick(v, 0, 31); cpixel(1, floor(" + e + "), x, y)";
            const auto start = std::chrono::steady_clock::now();
            const std::vector<double> r = framesNeeded(p, ctx, inst, script.c_str(), 10.);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const std::vector<double> exact({ -1., -1., 0., 0., 10., 10. }); // floor(sin(...)) is -1 or 0
            const bool ok = (r == (c.overBudget ? std::vector<double>({ 5., 15., 10., 10. }) : exact));
            check(ok && (seconds < 2.), "floor(sin(sin(... (%d nested) ...(a + b)))) at 10: %s in %.2f s (expected %s, in less than 2 s)", c.depth,
                  rangesString(r).c_str(), seconds, c.overBudget ? "[5,15] [10,10]: over the budget" : "[-1,-1] [0,0] [10,10]: under the budget");
        }
    }

    std::printf("==== getFramesNeeded(): unknown and known frames of the same input: the default range and the known frames ====\n");
    {
        const char* script = "cpixel(1, frame + x, x, y) + cpixel(1, frame + 7, x, y)";
        const std::vector<double> r = framesNeeded(p, ctx, inst, script, 10.);
        check(r == std::vector<double>({ 5., 15., 10., 10., 17., 17. }), "%s at 10: %s (expected [5,15] [10,10] [17,17])", script, rangesString(r).c_str());
    }

    std::printf("==== getFramesNeeded(): at least the frames before #176 ====\n");
    {
        int notCovered = 0;
        int skipped = 0;
        int artifacts = 0;
        int deep = 0;
        for (const Pre176Frames& m : kPre176Frames) {
            ctx.params["frameRange"].ov.i = (m.frameRange == 0) ? std::vector<int>({ 0, 0 }) : std::vector<int>({ -5, 5 });
            const std::vector<double> r = framesNeeded(p, ctx, inst, m.script, m.time);
            if (r.empty() && ((gPersistentError.find("Prep errors") != std::string::npos) || (gPersistentError.find("Syntax error") != std::string::npos))) {
                // the expression does not parse or prep with this build of SeExpr (e.g. no cbrt() in MSYS2's, as
                // before #176): only these are skipped
                ++skipped;
                continue;
            }
            if (!covers(r, m.ranges) && isNaNArtifact(m.script)) {
                ++artifacts;
                continue;
            }
            if (!covers(r, m.ranges) && isDeeperThanCap(m.script) && covers(r, { m.time, m.time })) {
                ++deep;
                continue;
            }
            if (!covers(r, m.ranges)) {
                ++notCovered;
                std::printf("  %s (frame range %s) at %g: %s, before #176 %s\n", m.script, (m.frameRange == 0) ? "0,0" : "-5,5", m.time,
                            rangesString(r).c_str(), rangesString(m.ranges).c_str());
            }
        }
        ctx.params["frameRange"].ov.i = { -5, 5 };
        const int n = (int)(sizeof(kPre176Frames) / sizeof(kPre176Frames[0]));
        check(notCovered == 0, "%d of %d cases have at least the frames before #176, %d are documented NaN artifacts, %d are deeper than the cap of the analysis (the default range) (%d skipped: not supported by this SeExpr)",
              n - skipped - notCovered - artifacts - deep, n - skipped, artifacts, deep, skipped);
    }

    std::printf("==== getFramesNeeded(): an input index that is not computable: all the inputs use the default range and the computed frames ====\n");
    {
        const char* script = "cpixel(1 + 0 * x, frame - 3, x, y)";
        const std::vector<double> r = framesNeeded(p, ctx, inst, script, 10.);
        check(r == std::vector<double>({ 5., 15., 7., 7., 10., 10. }), "%s at 10: %s (expected [5,15] [7,7] [10,10])", script, rangesString(r).c_str());
    }

    std::printf("==== getFramesNeeded(): frames out of the range of int are clamped to it, as hosts convert frames to int (#184) ====\n");
    {
        const struct {
            const char* script;
            double frame; // the clamped frame
        } cases[] = {
            { "cpixel(1, frame + 1e12, x, y)", (double)INT_MAX },
            { "cpixel(1, frame - 1e12, x, y)", (double)INT_MIN },
        };
        for (const auto& c : cases) {
            const std::vector<double> r = framesNeeded(p, ctx, inst, c.script, 10.);
            const bool inRange = std::all_of(r.begin(), r.end(), [](double f) { return ((double)INT_MIN <= f) && (f <= (double)INT_MAX); });
            check(inRange && covers(r, { c.frame, c.frame }), "%s at 10: %s (expected [%.17g,%.17g], and no frame out of the range of int)", c.script, rangesString(r).c_str(), c.frame, c.frame);
        }
    }

    std::printf("==== render: cpixel() coordinates far out of the image give the edge pixel, arguments that are not bounded give black ====\n");
    {
        // NaN, infinite, or beyond 1e100 (#489): the frames-needed analysis declares no frame computed from them
        const char* const blackScripts[] = {
            "cpixel(1, frame, sqrt(x - 100), y)",
            "cpixel(1, sqrt(frame - 20), x, y)",
            "cpixel(1, frame, x - 1e300, y)",
            "cpixel(1, frame, x + 1e400, y)",
        };
        for (const char* script : blackScripts) {
            const float v = renderRed(p, ctx, inst, out, script, 10., W, H8, 3, 3);
            check(v == 0.f, "%s: %g (expected 0, an argument that is NaN, infinite or beyond 1e100)", script, v);
        }
    }
    const char* const renderScripts[] = {
        "cpixel(1, frame, x, y)",
        "cpixel(1, frame, x + 1e12, y)",
        "cpixel(1, frame, x, y + 1e9)",
        "cpixel(1, frame, x - 1e99, y)",
        "cpixel(1, frame + 1e12, x, y)", // the frame is clamped to INT_MAX (the test host has every frame)
    };
    for (const char* script : renderScripts) {
        const float v = renderRed(p, ctx, inst, out, script, 10., W, H8, 3, 3);
        check(v == 0.5f, "%s: %g (expected 0.5, the source pixel or the edge pixel)", script, v);
    }

    // #489: the render and the frames-needed analysis agree on frames that are infinite or beyond 1e100. The render
    // clamped them to INT_MAX or INT_MIN and fetched that frame, which the analysis did not declare for an infinite
    // frame (only the Input Frame Range and the current frame). Now the render gives black, and the analysis declares
    // no frame out of [-1e100, 1e100] (it declared INT_MAX for frame * 1e60 * 1e60, a finite value computed from bounded
    // operands).
    std::printf("==== render and getFramesNeeded(): no fetched frame is undeclared for infinite frames or frames beyond 1e100 (#489) ====\n");
    {
        const char* const scripts[] = {
            "cpixel(1, frame + 1e400, x, y)",
            "cpixel(1, frame - 1e400, x, y)",
            "cpixel(1, exp(frame * 100), x, y)",
            "cpixel(1, frame * 1e60 * 1e60, x, y)",
        };
        for (const char* script : scripts) {
            const std::vector<double> r = framesNeeded(p, ctx, inst, script, 10.);
            const bool clamped = std::any_of(r.begin(), r.end(), [](double f) { return (f == (double)INT_MAX) || (f == (double)INT_MIN); });
            const float v = renderRed(p, ctx, inst, out, script, 10., W, H8, 3, 3);
            check(!clamped && covers(r, { 5., 15., 10., 10. }) && (v == 0.f),
                  "%s at 10: frames %s (expected the default range and the current frame, not INT_MAX or INT_MIN), render %g (expected 0)", script,
                  rangesString(r).c_str(), v);
        }
    }

    // #545: a render window that is not in the 8x8 output image (past it, across its right edge, or reversed): the
    // render fails with kOfxStatFailed and a message. SeExpr's processor wrote the window without checking it: out of
    // the image's buffer (through a NULL row address for a row out of the image).
    std::printf("==== render: a render window not in the output image fails (#545) ====\n");
    {
        setOverrideString(&ctx, "script", "Cs");
        const struct {
            const char* what;
            int window[4];
            bool valid;
        } windows[] = {
            { "in the image", { 0, 0, 4, 8 }, true },
            { "past the image", { 4, 4, 16, 16 }, false },
            { "across the right edge", { 2, 0, 16, 8 }, false },
            { "reversed in x", { 6, 0, 2, 8 }, false },
        };
        for (const auto& w : windows) {
            PropSet a = makeRenderInArgs(10., W, H8);
            pSetIntN(PH(&a), kOfxImageEffectPropRenderWindow, 4, w.window);
            msgClear(nullptr);
            std::fflush(stdout); // in case it crashes
            const OfxStatus st = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
            if (w.valid) {
                check(ok(st), "render window %d,%d,%d,%d (%s): render = %d", w.window[0], w.window[1], w.window[2], w.window[3], w.what, st);
            } else {
                check((st == kOfxStatFailed) && !gPersistentError.empty(),
                      "render window %d,%d,%d,%d (%s): render = %d (expected kOfxStatFailed = %d), error: \"%s\"", w.window[0],
                      w.window[1], w.window[2], w.window[3], w.what, st, kOfxStatFailed, gPersistentError.c_str());
            }
        }
    }

    // cpixel()'s Impulse filter (the default) takes the source pixel that contains the position, pixel i
    // covering [i, i+1) in OFX coordinates (x + 0.5, as pixel (0,0) is centred at (0.5,0.5)); a position within 1e-9
    // pixel of a pixel edge is on the edge (SupportExt's ofxsNearestPixel(), NatronGitHub/openfx-misc#492): x + 0.5 -
    // 1e-12 is the next pixel's left edge, so pixel x + 1 (it was pixel x), and x + 0.5 - 1e-6 is still pixel x.
    std::printf("==== render: cpixel() with Impulse at a pixel edge takes the pixel after it ====\n");
    {
        float* const s = reinterpret_cast<float*>(src->buffer.data());
        for (int y = 0; y < H8; ++y) {
            for (int x = 0; x < W; ++x) {
                s[((size_t)y * W + x) * 4] = (float)x; // red: the column
            }
        }
        const struct {
            const char* script;
            float column; // of the source pixel, at output pixel (3, 3)
        } cases[] = {
            { "cpixel(1, frame, x + 0.5, y)", 4.f },
            { "cpixel(1, frame, x + 0.5 - 1e-12, y)", 4.f },
            { "cpixel(1, frame, x + 0.5 - 1e-6, y)", 3.f },
            { "cpixel(1, frame, x - 0.5 - 1e-12, y)", 3.f },
        };
        for (const auto& c : cases) {
            const float v = renderRed(p, ctx, inst, out, c.script, 10., W, H8, 3, 3);
            check(v == c.column, "%s at pixel 3: column %g (expected %g)", c.script, v, c.column);
        }
        for (size_t i = 0; i < (size_t)W * H8 * 4; ++i) {
            s[i] = 0.5f;
        }
    }

    // cpixel()'s interp argument selects the filter of the help ("0: Impulse", "1: Bilinear", "2: Cubic", "3: Keys",
    // "4: Simon", "5: Rifman", "6: Mitchell", "7: Parzen", "8: Notch"; above 8, Notch). It was cast to SupportExt's
    // FilterEnum, which has Box at 1: interp = 1 gave black, and 2 to 8 the filter documented one lower (9 and above gave notch, as now). On a source
    // whose red depends only on the column (0.9, 0.2, 0.7, 0.3 in columns 2 to 5), at 0.25 pixel right of the centre
    // of column 3, each filter gives a different value: the reference is SupportExt's 1D filter (clamped, as SeExpr
    // renders with clamp), whose 2D version on identical rows is the same.
    std::printf("==== render: cpixel()'s interp values select the filters of the help ====\n");
    {
        const float columns[8] = { 0.4f, 0.6f, 0.9f, 0.2f, 0.7f, 0.3f, 0.5f, 0.1f };
        float* const s = reinterpret_cast<float*>(src->buffer.data());
        for (int y = 0; y < H8; ++y) {
            for (int x = 0; x < W; ++x) {
                s[((size_t)y * W + x) * 4] = columns[x];
            }
        }
        const double Ip = columns[2], Ic = columns[3], In = columns[4], Ia = columns[5], d = 0.25;
        const struct {
            const char* interp;
            const char* filter;
            double value;
        } cases[] = {
            { "0", "Impulse", Ic },
            { "1", "Bilinear", OFX::ofxsFilterLinear(Ic, In, d) },
            { "2", "Cubic", OFX::ofxsFilterCubic(Ic, In, d, true) },
            { "3", "Keys", OFX::ofxsFilterKeys(Ip, Ic, In, Ia, d, true) },
            { "4", "Simon", OFX::ofxsFilterSimon(Ip, Ic, In, Ia, d, true) },
            { "5", "Rifman", OFX::ofxsFilterRifman(Ip, Ic, In, Ia, d, true) },
            { "6", "Mitchell", OFX::ofxsFilterMitchell(Ip, Ic, In, Ia, d, true) },
            { "7", "Parzen", OFX::ofxsFilterParzen(Ip, Ic, In, Ia, d, true) },
            { "8", "Notch", OFX::ofxsFilterNotch(Ip, Ic, In, Ia, d, true) },
            // out of 0..8: above, notch; negative or not bounded (beyond 1e100, infinite, NaN), impulse
            { "9", "Notch", OFX::ofxsFilterNotch(Ip, Ic, In, Ia, d, true) },
            { "1e99", "Notch", OFX::ofxsFilterNotch(Ip, Ic, In, Ia, d, true) },
            { "-1", "Impulse", Ic },
            { "1e300", "Impulse", Ic },
            { "1e400", "Impulse", Ic },
            { "sqrt(-1)", "Impulse", Ic },
        };
        // (the values tell the filters apart)
        for (int i = 0; i < 9; ++i) {
            for (int j = i + 1; j < 9; ++j) {
                check(std::fabs(cases[i].value - cases[j].value) > 1e-3, "the reference values of %s and %s differ", cases[i].filter, cases[j].filter);
            }
        }
        for (const auto& c : cases) {
            const std::string script = std::string("cpixel(1, frame, x + 0.25, y, ") + c.interp + ")";
            const float v = renderRed(p, ctx, inst, out, script.c_str(), 10., W, H8, 3, 3);
            check(std::fabs(v - c.value) < 1e-5, "%s at pixel 3: %.6g (expected %.6g, %s)", script.c_str(), v, c.value, c.filter);
        }
        // an infinite source pixel (column 4, the next one) gives no NaN with any filter, at the pixel centre (where
        // the weight of column 4 is 0 for Bilinear and 0 or exact for the cubic filters: 0 x inf was NaN) and 0.25 pixel
        // right of it (inf - inf in the cubic filters' sums was NaN): the filters take the limit of their sums
        // (SupportExt's ofxsFilter.h, its infinite samples)
        for (int y = 0; y < H8; ++y) {
            s[((size_t)y * W + 4) * 4] = std::numeric_limits<float>::infinity();
        }
        for (int i = 1; i <= 8; ++i) {
            for (const char* dx : { "", " + 0.25" }) {
                const std::string script = "cpixel(1, frame, x" + std::string(dx) + ", y, " + std::to_string(i) + ")";
                const float v = renderRed(p, ctx, inst, out, script.c_str(), 10., W, H8, 3, 3);
                check(!std::isnan(v), "%s at pixel 3, next to an infinite pixel: %g (not NaN)", script.c_str(), v);
            }
        }
        for (size_t i = 0; i < (size_t)W * H8 * 4; ++i) {
            s[i] = 0.5f;
        }
    }

    testParamsAtTime(p, ctx, inst, out, W, H8);

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    testSeNoise();
    testSeNoiseHandles();
    testSeNoiseHandleColours();
    testHiddenRectangleDrag();
    testSeNoiseSeGrainComponents();
    testSeNoiseRotation();
    testSeNoiseOutOfRange();
    testSeExprNoiseBounds();
    testMaskClamp();
    testSeGrain();
    testSeGrainAnalyze();
    testSeGrainClipPreferences();
    testMixIdentity();
    testHostComponents();
    testClipPreferencesPremult();
    testFormatRegion();
    testOpaqueAlpha();

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
