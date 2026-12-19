/*
 * ocio_named_transform_test — OCIONamedTransform (functional), with the hand-written OCIO configs of tests/ocio_nt/,
 * in a Natron-like host (kNatronOfxHostIsNatron, cascading menus, a param that the plug-in sets is reported to it).
 * ctest test-ocio-named-transform, test-ocio-named-transform-not-natron and test-ocio-named-transform-builtin.
 *
 * The input is 24x1: pixel x is (0.04 x, 0.3, 1 - 0.04 x, 0.5); the checks read x = 0, 5, 10 and 20. The tolerance
 * is relative, 1e-5 for the matrix, offset and LUT cases and 5e-5 for the ExponentTransform ones (OCIO's fast power
 * function), plus 5e-7 for the precision of the expected values; an ExponentTransform of +inf is +inf or at least
 * 1e19 (OCIO's fast power function gives a finite value).
 *
 * - The menu (T1, T2, T14, T18, T40): the active named transforms of the config, in its order (not sorted), as
 *   family/name (more levels for a family with the config's family separator, "/" by default or "|" in ntS.ocio,
 *   #754; the top level without a family; any other "/" shows as U+2215 DIVISION SLASH, so that it is not a level,
 *   #724); an inactive one is not in it.
 *   A new instance gets the first entry from the plug-in (the default is empty, so that the name is always saved); a
 *   config without an active named transform gives an empty menu, an empty name, and a render error; then a user's
 *   change of the config file gives the empty name the first named transform, a plug-in's doesn't ("No named
 *   transform selected."), nor a user's change to a config without an active named transform (the name stays empty,
 *   with that config's error). An empty name is an error at creation too (also without a config), the render's, which
 *   stays after Help and is cleared once a name is set.
 * - The renders (T3 to T10, T13, T14, T28, T37): the forward transform (the inverse of the inverse transform if there
 *   is no forward one), cross-channel matrices, a LUT found through a context variable of the config, values
 *   outside [0, 1], inf and NaN unclamped, an RGB source. A no-op is an identity (isIdentity).
 * - Names (T12, T17, T30 to T32, T34, T39): the name or an alias, in any case, on every path (a new instance, a loaded
 *   project, an edit), is rewritten to the name; "/" in a name or an alias works; a prefix, a menu label or an unknown
 *   name fails the render and is kept; so does an inactive name (the menu's lookup: active names only).
 * - Errors (T15, T16, T36, T38): a processor that can't be built (a missing LUT, also when an inverse transform
 *   exists) fails the render with the name and OCIO's message; a config file that doesn't load, with OCIO's message.
 * - The context params (T11, T35, T36): they set the variables of the config's context, and the processor cache
 *   follows them.
 * - Mix, mask, premult (T19 to T22), and alpha (T23): the output alpha is the source's, bit for bit (also 2, inf,
 *   NaN, -1, and with Mix and premult).
 * - OCIO sees an alpha of 1 (ntG.ocio), whatever the version of OpenColorIO: with premult, RGB is premultiplied by
 *   the source's alpha, not by the alpha of a transform that changes it; a transform that reads alpha sees 1, also
 *   in an RGB image.
 * - A render window inside the image, with top-down padded rows: only the window is written; RGB and RGBA are
 *   processed in blocks of rows, through a buffer much smaller than the window, with the same output, bit for bit, as
 *   one row at a time (#735).
 * - Config changes and loaded projects (T24 to T27, T33): the name always wins: it is found again at its new index,
 *   or kept, with an error, and works again when the config comes back.
 * --not-natron: a host that is not Natron, without cascading menus: the entries are names, the menu is the one of
 *   $OCIO (describe), and with another config the string param is shown.
 * --builtin (T29, OpenColorIO 2.4 and later, else exit status 77, a ctest skip): the built-in config
 *   ocio://cg-config-v2.2.0_aces-v1.3_ocio-v2.4, its named transform "sRGB - Curve".
 *
 * Usage: ocio_named_transform_test <tests/ocio_nt directory> [--not-natron | --builtin]   ($OCIO: ntA.ocio)
 * Exit status: 0 = all checks passed, 77 = skipped.
 */
#include "ofx_test_host.h"

#include <OpenColorIO/OpenColorIO.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace {

const int kW = 24;
const int kH = 1;
const char* const kId = "fr.inria.openfx.OCIONamedTransform";

// the params (OCIO/OCIONamedTransform.cpp, GenericOCIO.h)
const char* const kConfigFile = "ocioConfigFile";
const char* const kName = "namedTransform";
const char* const kNameChoice = "namedTransformIndex";

std::string gDir; // tests/ocio_nt
bool gNatron = true;

// The largest allocation (operator new, below) while gTrackAllocations is set: the keep-alpha path's buffer (#735)
std::atomic<bool> gTrackAllocations { false };
std::atomic<size_t> gLargestAllocation { 0 };

// sets (or, with nullptr, unsets) the environment variable name
void
setEnv(const char* name,
       const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) {
        setenv(name, value, 1);
    } else {
        unsetenv(name);
    }
#endif
}

std::string
config(const char* name)
{
    return gDir + "/" + name;
}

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

std::vector<std::string>
options(Effect& ctx,
        const char* name)
{
    OfxPropertySetHandle ps = PH(param(ctx, name).props);
    int n = 0;
    pGetDimension(ps, kOfxParamPropChoiceOption, &n);
    std::vector<std::string> v;
    for (int i = 0; i < n; ++i) {
        const char* s = "";
        pGetString(ps, kOfxParamPropChoiceOption, i, &s);
        v.push_back(s);
    }

    return v;
}

bool
isSecret(Effect& ctx,
         const char* name)
{
    int v = 0;
    pGetInt(PH(param(ctx, name).props), kOfxParamPropSecret, 0, &v);

    return v != 0;
}

std::string
join(const std::vector<std::string>& v)
{
    std::string s;
    for (const std::string& x : v) {
        s += (s.empty() ? "" : ", ") + x;
    }

    return "[" + s + "]";
}

bool
contains(const std::string& s,
         const std::string& part)
{
    return s.find(part) != std::string::npos;
}

struct RGB {
    float r, g, b;
};

// the input pixel x: (0.04 x, 0.3, 1 - 0.04 x, 0.5)
RGB
input(int x)
{
    return { 0.04f * x, 0.3f, 1.f - 0.04f * x };
}

// an instance in the filter context, with its source (the input above), output and (unconnected) mask images
struct Instance {
    OfxPlugin* p = nullptr; // (non-null: loaded, to be unloaded)
    bool created = false; // (to be destroyed)
    Effect describe, ctx, inst;
    bool rgb = false; // RGB source and output (else RGBA)

    // loads and describes the plug-in, with $OCIO set to ocio (nullptr: unset); the instance's config file param is
    // then $OCIO (its default), unless projectConfig is given (a project saved with another config)
    bool load(const char* ocio,
              const char* projectConfig = nullptr,
              bool rgbSource = false)
    {
        setEnv("OCIO", ocio);
        rgb = rgbSource;
        OfxPlugin* plugin = findPlugin(kId);
        if (!plugin || (loadAndDescribe(plugin, describe, ctx, kOfxImageEffectContextFilter) != 0)) {
            check(false, "load and describe");

            return false;
        }
        p = plugin;
        inst.delegate = &ctx;
        setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextFilter);
        Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
        Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
        src->connected = true;
        dst->connected = true;
        const char* comps = rgb ? kOfxImageComponentRGB : kOfxImageComponentRGBA;
        setupClipImage(src, kW, kH, comps, kOfxBitDepthFloat, false);
        setupClipImage(dst, kW, kH, comps, kOfxBitDepthFloat, false);
        setInput([](int x) { return input(x); }, 0.5f);
        setOverrideInt(&ctx, "premultSet", 1); // (the premult checkbox is the test's)
        if (projectConfig) {
            setOverrideString(&ctx, kConfigFile, projectConfig);
        }

        return true;
    }

    // the source: rgb(x) and alpha a
    template <typename F>
    void setInput(F rgbOf,
                  float a)
    {
        float* s = reinterpret_cast<float*>(ctx.clips.at(kOfxImageEffectSimpleSourceClipName)->buffer.data());
        const int n = rgb ? 3 : 4;
        for (int x = 0; x < kW; ++x) {
            const RGB v = rgbOf(x);
            s[n * x] = v.r;
            s[n * x + 1] = v.g;
            s[n * x + 2] = v.b;
            if (!rgb) {
                s[n * x + 3] = a;
            }
        }
    }

    float* srcPixels() { return reinterpret_cast<float*>(ctx.clips.at(kOfxImageEffectSimpleSourceClipName)->buffer.data()); }
    float* dstPixels() { return reinterpret_cast<float*>(ctx.clips.at(kOfxImageEffectOutputClipName)->buffer.data()); }

    // create the instance; then the plug-in's setValue() sends kOfxActionInstanceChanged, as in Natron
    bool create()
    {
        gPersistentError.clear();
        gPersistentWarning.clear();
        created = ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr));
        sendInstanceChangedOnSetValue(inst, p);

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

    // the user sets the string param name to v
    OfxStatus editString(const char* name,
                         const std::string& v)
    {
        setOverrideString(&ctx, name, v);

        return instanceChanged(p, inst, name, kOfxChangeUserEdited);
    }

    OfxStatus editInt(const char* name,
                      int v)
    {
        setOverrideInt(&ctx, name, v);

        return instanceChanged(p, inst, name, kOfxChangeUserEdited);
    }

    OfxStatus editDouble(const char* name,
                         double v)
    {
        ParamRec& r = param(ctx, name);
        r.ov.d = { v };
        r.hasOv = true;

        return instanceChanged(p, inst, name, kOfxChangeUserEdited);
    }

    // the user chooses the entry v of the menu
    OfxStatus editChoice(const std::string& v)
    {
        const std::vector<std::string> o = options(ctx, kNameChoice);
        for (size_t i = 0; i < o.size(); ++i) {
            if (o[i] == v) {
                setOverrideInt(&ctx, kNameChoice, (int)i);

                return instanceChanged(p, inst, kNameChoice, kOfxChangeUserEdited);
            }
        }
        check(false, "the menu has the entry %s", v.c_str());

        return kOfxStatFailed;
    }

    std::string name() { return paramString(&param(ctx, kName)); }
    int index() { return paramInt(&param(ctx, kNameChoice), 0); }
    // the menu shows the name at index (and the string param is hidden)
    bool menuShows(int i) { return !isSecret(ctx, kNameChoice) && isSecret(ctx, kName) && (index() == i); }
    // the string param is shown (and the menu hidden)
    bool stringShown() { return isSecret(ctx, kNameChoice) && !isSecret(ctx, kName); }

    OfxStatus render()
    {
        fillUnwritten(dstPixels(), (size_t)(rgb ? 3 : 4) * kW * kH);
        gPersistentError.clear();
        PropSet a = makeRenderInArgs(1., kW, kH);

        return p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr);
    }

    // kOfxImageEffectActionIsIdentity at time 1: kOfxStatOK if identity, kOfxStatReplyDefault if not
    OfxStatus isIdentity()
    {
        gPersistentError.clear();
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

    // the output pixel x is e (NaN: NaN), within the relative tolerance tol
    bool pixelIs(int x,
                 const RGB& e,
                 double tol,
                 std::string* got)
    {
        const int n = rgb ? 3 : 4;
        const float* d = dstPixels() + n * x;
        const float ev[3] = { e.r, e.g, e.b };
        bool same = true;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "(%.7g, %.7g, %.7g)", (double)d[0], (double)d[1], (double)d[2]);
        *got = buf;
        for (int c = 0; c < 3; ++c) {
            if (std::isnan(ev[c])) {
                same = same && std::isnan(d[c]);
            } else if (std::isinf(ev[c])) {
                same = same && (d[c] == ev[c]);
            } else {
                same = same && (std::fabs((double)d[c] - ev[c]) <= tol * std::fabs((double)ev[c]) + 5e-7);
            }
        }

        return same;
    }

    // renders, and the pixels at x = 0, 5, 10, 20 are e[0..3]
    void rendersAs(const char* what,
                   const std::vector<RGB>& e,
                   double tol = 1e-5,
                   const std::vector<int>& xs = { 0, 5, 10, 20 })
    {
        const OfxStatus st = render();
        if (!ok(st)) {
            check(false, "%s: render (status %d, error \"%s\")", what, st, gPersistentError.c_str());

            return;
        }
        for (size_t i = 0; i < xs.size(); ++i) {
            std::string got;
            const bool same = pixelIs(xs[i], e[i], tol, &got);
            check(same, "%s: pixel %d is %s (expected (%.7g, %.7g, %.7g))", what, xs[i], got.c_str(), (double)e[i].r,
                  (double)e[i].g, (double)e[i].b);
        }
    }

    // the render fails with an error that contains each of parts
    void failsWith(const char* what,
                   const std::vector<std::string>& parts)
    {
        const OfxStatus st = render();
        const std::string error = persistentError();
        bool has = true;
        for (const std::string& s : parts) {
            has = has && contains(error, s);
        }
        check((st == kOfxStatFailed) && has, "%s: the render fails (status %d) with the error \"%s\"", what, st, error.c_str());
    }

    // the output alpha is the source's, bit for bit
    bool alphaKept()
    {
        for (int x = 0; x < kW; ++x) {
            if (std::memcmp(&dstPixels()[4 * x + 3], &srcPixels()[4 * x + 3], sizeof(float)) != 0) {
                std::printf("  (pixel %d: alpha %g, source alpha %g)\n", x, (double)dstPixels()[4 * x + 3], (double)srcPixels()[4 * x + 3]);

                return false;
            }
        }

        return true;
    }
};

// (rgb x factor) + offset at x = 0, 5, 10, 20
std::vector<RGB>
affine(float factor,
       float offset)
{
    std::vector<RGB> v;
    for (int x : { 0, 5, 10, 20 }) {
        const RGB i = input(x);
        v.push_back({ i.r * factor + offset, i.g * factor + offset, i.b * factor + offset });
    }

    return v;
}

const std::vector<RGB> kT5 = affine(2.f, 0.f); // both: x2

// T1, T2, T14, T18: the menus and the defaults
void
testMenu()
{
    std::printf("==== The menu and the default (T1, T2, T14, T18) ====\n");
    {
        Instance in;
        if (!in.load(config("ntA.ocio").c_str()) || !in.create()) {
            check(false, "ntA: create");

            return;
        }
        const std::vector<std::string> labels = gNatron
            ? std::vector<std::string> { "Fam1/zeta_fwd", "Fam1/alpha_inv", "Fam2/Sub/both", "nofam", "Fam1/aliased", "F/slash_alias",
                                         "Ctx/ctx_nt", "Fam1/noop", "Bad/missfile", "Bad/missfwd_okinv", "Fam2/mixer" }
            : std::vector<std::string> { "zeta_fwd", "alpha_inv", "both", "nofam", "aliased", "slash_alias",
                                         "ctx_nt", "noop", "missfile", "missfwd_okinv", "mixer" };
        check(options(in.ctx, kNameChoice) == labels, "T1: the menu of ntA is %s (expected %s: config order, no inactive_nt)",
              join(options(in.ctx, kNameChoice)).c_str(), join(labels).c_str());
        check(in.name() == "zeta_fwd", "T2: a new instance has zeta_fwd (%s)", in.name().c_str());
        // the default is empty: the plug-in sets the first name, which the host then saves (not the default)
        // (not set by the plug-in: the default of a string param, empty, kOfxParamPropDefault in ofxParam.h)
        const char* def = "";
        if (pGetString(PH(param(in.ctx, kName).props), kOfxParamPropDefault, 0, &def) != kOfxStatOK) {
            def = "";
        }
        check(std::string(def).empty(), "T2: the default of the name is empty (\"%s\"), so that zeta_fwd is saved", def);
        check(in.menuShows(0), "T2: the menu shows zeta_fwd (index %d)", in.index());
    }
    {
        Instance in;
        if (!in.load(config("ntD.ocio").c_str()) || !in.create()) {
            check(false, "ntD: create");

            return;
        }
        // (the "/" of p/q shows as U+2215 DIVISION SLASH: not a submenu, #724)
        const std::vector<std::string> labels = gNatron ? std::vector<std::string> { "F/p\xE2\x88\x95q", "tail" } : std::vector<std::string> { "p/q", "tail" };
        check(options(in.ctx, kNameChoice) == labels, "T14: the menu of ntD is %s (expected %s: tail at the top level)",
              join(options(in.ctx, kNameChoice)).c_str(), join(labels).c_str());
    }
    {
        Instance in;
        if (!in.load(config("ntS.ocio").c_str()) || !in.create()) {
            check(false, "ntS: create");

            return;
        }
        // T40 (#754): the family separator of ntS is "|": it makes the levels, and a "/" of a family or a name shows as
        // U+2215 DIVISION SLASH
        const std::vector<std::string> labels = gNatron ? std::vector<std::string> { "Util/Scale/twice", "e\xE2\x88\x95" "f/g/c\xE2\x88\x95" "d" } : std::vector<std::string> { "twice", "c/d" };
        check(options(in.ctx, kNameChoice) == labels, "T40: the menu of ntS (family separator \"|\") is %s (expected %s)",
              join(options(in.ctx, kNameChoice)).c_str(), join(labels).c_str());
    }
    for (const char* c : { "ntC.ocio", "ntE.ocio" }) {
        Instance in;
        if (!in.load(config(c).c_str()) || !in.create()) {
            check(false, "%s: create", c);

            return;
        }
        check(options(in.ctx, kNameChoice).empty(), "T18, %s: the menu is empty (%s)", c, join(options(in.ctx, kNameChoice)).c_str());
        check(in.name().empty(), "T18, %s: the name is empty (\"%s\")", c, in.name().c_str());
        check(contains(persistentError(), "The OCIO config has no named transform."), "T18, %s: an error at creation (\"%s\")", c, persistentError().c_str());
        in.failsWith((std::string("T18, ") + c).c_str(), { "The OCIO config has no named transform." });
        // the empty name stays with another config that a project load or a script sets (a plug-in edit), and never
        // renders silently; Help doesn't remove the error
        setOverrideString(&in.ctx, kConfigFile, config("ntA.ocio"));
        check(ok(instanceChanged(in.p, in.inst, kConfigFile, kOfxChangePluginEdited)), "%s, then the config file ntA (a plug-in edit)", c);
        check(in.name().empty(), "%s, then ntA (a plug-in edit): the name stays empty (\"%s\")", c, in.name().c_str());
        check(contains(persistentError(), "No named transform selected."), "%s, then ntA: the error (\"%s\")", c, persistentError().c_str());
        check(ok(instanceChanged(in.p, in.inst, "ocioHelp", kOfxChangeUserEdited)), "%s, then ntA: Help", c);
        check(contains(persistentError(), "No named transform selected."), "%s, then ntA, after Help: the error stays (\"%s\")", c, persistentError().c_str());
        in.failsWith((std::string(c) + ", then ntA, an empty name").c_str(), { "No named transform selected." });
        // the user sets the config file: the empty name gets its first named transform, as at creation
        // the user sets the config file without an active named transform again: nothing to fill, the name stays
        // empty, with the error of that config
        check(ok(in.editString(kConfigFile, config(c))), "%s again (a user edit)", c);
        check(in.name().empty(), "%s again (a user edit): the name stays empty (\"%s\")", c, in.name().c_str());
        check(contains(persistentError(), "The OCIO config has no named transform."), "%s again (a user edit): the error (\"%s\")", c, persistentError().c_str());
        check(ok(in.editString(kConfigFile, config("ntD.ocio"))), "%s, then the user sets the config file ntD", c);
        check(in.name() == "p/q" && persistentError().empty(), "%s, then ntD (a user edit): the first name, p/q (\"%s\"), no error (\"%s\")", c, in.name().c_str(), persistentError().c_str());
        in.rendersAs((std::string(c) + ", then ntD, p/q").c_str(), affine(1.f, 0.5f));
        // a name that is set is never replaced by a user's config change
        check(ok(in.editString(kConfigFile, config("ntA.ocio"))), "%s, then ntA (a user edit)", c);
        check(in.name() == "p/q", "%s, then ntA: p/q is kept (\"%s\")", c, in.name().c_str());
        check(ok(in.editString(kName, "both")), "%s, then ntA: edit both", c);
        check(persistentError().empty(), "%s, then ntA, both: no error (\"%s\")", c, persistentError().c_str());
        in.rendersAs((std::string(c) + ", then ntA, both").c_str(), kT5);
    }
    // a new instance without a config: no $OCIO, or a config file that doesn't load; an error at creation, that of the
    // render
    for (const bool noOCIO : { true, false }) {
        Instance in;
        if (!in.load(noOCIO ? nullptr : config("ntA.ocio").c_str(), noOCIO ? nullptr : config("nosuch.ocio").c_str()) || !in.create()) {
            check(false, "no config: create");

            return;
        }
        const char* what = noOCIO ? "no $OCIO" : "the config file nosuch.ocio";
        const std::string error = persistentError();
        check(in.name().empty() && contains(error, "OpenColorIO error: "), "%s: an empty name, and an error at creation (\"%s\")", what, error.c_str());
        in.failsWith(what, { error });
    }
}

// T3 to T10, T13, T14, T28, T37: the renders
void
testRenders()
{
    std::printf("==== Renders (T3 to T10, T13, T14, T28, T37) ====\n");
    {
        Instance in;
        if (!in.load(config("ntA.ocio").c_str()) || !in.create()) {
            check(false, "ntA: create");

            return;
        }
        in.rendersAs("T3, zeta_fwd (forward only, x^2)", { { 0, .090001f, 1.000021f }, { .04f, .090001f, .640001f }, { .16f, .090001f, .360005f }, { .640001f, .090001f, .04f } }, 5e-5);
        check(in.alphaKept(), "T3: the alpha is the source's");
        check(ok(in.editString(kName, "alpha_inv")), "edit alpha_inv");
        in.rendersAs("T4, alpha_inv (inverse only: x^0.5)", { { 0, .547724f, 1.000007f }, { .447214f, .547724f, .894429f }, { .632457f, .547724f, .774598f }, { .894429f, .547724f, .447214f } }, 5e-5);
        check(ok(in.editChoice(gNatron ? "Fam2/Sub/both" : "both")), "choose both in the menu");
        check(in.name() == "both" && in.menuShows(2), "the menu sets the name both (%s, index %d)", in.name().c_str(), in.index());
        in.rendersAs("T5, both (forward x2, inverse x0.25)", kT5);
        check(ok(in.editString(kName, "nofam")), "edit nofam");
        in.rendersAs("T6, nofam (+0.1)", affine(1.f, 0.1f));
        check(ok(in.editString(kName, "aliased")), "edit aliased");
        in.rendersAs("T7, aliased (x3)", affine(3.f, 0.f));
        check(ok(in.editString(kName, "mixer")), "edit mixer");
        in.rendersAs("T8, mixer (R'=G, G'=B, B'=R)", { { .3f, 1, 0 }, { .3f, .8f, .2f }, { .3f, .6f, .4f }, { .3f, .2f, .8f } });
        check(ok(in.editString(kName, "ctx_nt")), "edit ctx_nt");
        in.rendersAs("T10, ctx_nt (${SHOT}.cube, SHOT=a in the config: x2)", kT5);
        check(ok(in.editString(kName, "noop")), "edit noop");
        check(in.isIdentity() == kOfxStatOK, "T9, noop: isIdentity says identity");
        in.rendersAs("T9, noop: the input", affine(1.f, 0.f));

        // T28: values outside [0, 1], inf and NaN, unclamped (G 0.3, B -1)
        const float inf = std::numeric_limits<float>::infinity();
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float r28[4] = { -0.5f, inf, nan, 0.25f };
        in.setInput([&](int x) { return RGB { (x < 4) ? r28[x] : 0.f, 0.3f, -1.f }; }, 0.5f);
        const std::vector<int> xs { 0, 1, 2, 3 };
        check(ok(in.editString(kName, "zeta_fwd")), "edit zeta_fwd");
        in.rendersAs("T28, zeta_fwd", { { 0, .090001f, 0 }, { inf, .090001f, 0 }, { 0, .090001f, 0 }, { .062501f, .090001f, 0 } }, 5e-5, xs);
        check(ok(in.editString(kName, "alpha_inv")), "edit alpha_inv");
        in.rendersAs("T28, alpha_inv", { { 0, .547724f, 0 }, { 0, .547724f, 0 }, { .500004f, .547724f, 0 } }, 5e-5, { 0, 2, 3 });
        // (+inf: OCIO's result, +inf or, with its fast power function, a large finite value, 2^64 on OCIO 2.6)
        const float r1 = in.dstPixels()[4 * 1];
        check(!std::isnan(r1) && (r1 >= 1e19f), "T28, alpha_inv: pixel 1 (R +inf) is %g (expected +inf, or at least 1e19)", (double)r1);
        check(ok(in.editString(kName, "both")), "edit both");
        in.rendersAs("T28, both", { { -1, .6f, -2 }, { inf, .6f, -2 }, { nan, .6f, -2 }, { .5f, .6f, -2 } }, 1e-5, xs);
    }
    {
        Instance in;
        if (!in.load(config("ntA.ocio").c_str(), nullptr, /*rgbSource=*/true)) {
            return;
        }
        setOverrideString(&in.ctx, kName, "mixer");
        check(in.create(), "T37: create, RGB source");
        in.rendersAs("T37, mixer, RGB source", { { .3f, 1, 0 }, { .3f, .8f, .2f }, { .3f, .6f, .4f }, { .3f, .2f, .8f } });
    }
    {
        Instance in;
        if (!in.load(config("ntD.ocio").c_str()) || !in.create()) {
            check(false, "ntD: create");

            return;
        }
        check(in.name() == "p/q", "T13: ntD's default is p/q (%s)", in.name().c_str());
        in.rendersAs("T13, p/q (+0.5)", affine(1.f, 0.5f));
        check(ok(in.editString(kName, "tail")), "edit tail");
        in.rendersAs("T14, tail (+0.25)", affine(1.f, 0.25f));
    }
}

// T12, T17, T30 to T32, T34, T39: names
void
testNames()
{
    std::printf("==== Names (T12, T17, T30 to T32, T34, T39) ====\n");
    {
        Instance in;
        if (!in.load(config("ntA.ocio").c_str()) || !in.create()) {
            check(false, "ntA: create");

            return;
        }
        for (const char* v : { "slash_alias", "x/y" }) {
            check(ok(in.editString(kName, v)), "edit %s", v);
            check(in.name() == "slash_alias" && in.menuShows(5), "T12: %s selects slash_alias (%s, index %d)", v, in.name().c_str(), in.index());
            in.rendersAs((std::string("T12, ") + v + " (x4)").c_str(), affine(4.f, 0.f));
        }
        for (const char* v : { "nosuch", "zeta", "Fam1/zeta_fwd" }) {
            check(ok(in.editString(kName, v)), "edit %s", v);
            in.failsWith((std::string("T17, ") + v).c_str(), { std::string("Named transform \"") + v + "\" is not in the OCIO config" });
            check(in.name() == v && in.stringShown(), "T17: %s is kept (%s), in the string param", v, in.name().c_str());
        }
        // T30, on a rendered instance
        check(ok(in.editString(kName, "both")), "edit both");
        check(ok(in.render()), "render both");
        const char* const names[][2] = { { "BOTH", "both" }, { "AL_ONE", "aliased" }, { "Zeta_Fwd", "zeta_fwd" } };
        for (const auto& n : names) {
            check(ok(in.editString(kName, n[0])), "edit %s", n[0]);
            check(in.name() == n[1], "T30, on a rendered instance: %s is rewritten to %s (%s)", n[0], n[1], in.name().c_str());
        }
        // T39: inactive_nt (in inactive_colorspaces) is not found: an error, and it is kept, in the string param
        check(ok(in.editString(kName, "inactive_nt")), "edit inactive_nt");
        in.failsWith("T39, inactive_nt", { "Named transform \"inactive_nt\" is not in the OCIO config, or is inactive." });
        check(in.name() == "inactive_nt" && in.stringShown(), "T39: inactive_nt is kept, in the string param (%s)", in.name().c_str());
    }
    // T30 and T31, on a new instance or a loaded project (both are the value of the param at create instance); T32;
    // T39 on load
    const char* const loads[][2] = { { "BOTH", "both" }, { "AL_ONE", "aliased" }, { "Zeta_Fwd", "zeta_fwd" }, { "al_one", "aliased" },
                                     { "MIXER", "mixer" }, { "nosuch", "nosuch" }, { "inactive_nt", "inactive_nt" } };
    for (const auto& n : loads) {
        Instance in;
        if (!in.load(config("ntA.ocio").c_str())) {
            return;
        }
        setOverrideString(&in.ctx, kName, n[0]);
        check(in.create(), "load %s: create", n[0]);
        check(in.name() == n[1], "T30/T31/T32/T39, loaded: %s is %s (%s)", n[0], n[1], in.name().c_str());
        if (!std::strcmp(n[0], "nosuch") || !std::strcmp(n[0], "inactive_nt")) {
            in.failsWith((std::string("T32/T39, loaded ") + n[0]).c_str(), { std::string("Named transform \"") + n[0] + "\" is not in the OCIO config, or is inactive." });
            check(in.name() == n[1], "T32/T39: %s stays after the render (%s)", n[0], in.name().c_str());
        }
    }
    {
        // T34: "/" in names and aliases, next to the names they would make
        Instance in;
        if (!in.load(config("ntR1.ocio").c_str()) || !in.create()) {
            check(false, "ntR1: create");

            return;
        }
        check(ok(in.editString(kName, "p/q")), "edit p/q");
        in.rendersAs("T34, p/q (+0.5), not q (+0.1)", affine(1.f, 0.5f));
        check(ok(in.editString(kName, "slashy")), "edit slashy");
        in.rendersAs("T34, slashy (x5), not both (x2)", affine(5.f, 0.f));
        check(ok(in.editString(kName, "foo/both")), "edit foo/both");
        check(in.name() == "slashy", "T34: foo/both is rewritten to slashy (%s)", in.name().c_str());
        in.rendersAs("T34, foo/both (x5)", affine(5.f, 0.f));
    }
}

// T15, T16, T36, T38 (errors), T11, T35 (context)
void
testErrorsAndContext()
{
    std::printf("==== Errors and the context (T11, T15, T16, T35, T36, T38) ====\n");
    Instance in;
    if (!in.load(config("ntA.ocio").c_str()) || !in.create()) {
        check(false, "ntA: create");

        return;
    }
    check(ok(in.editString(kName, "missfile")), "edit missfile");
    in.failsWith("T15, missfile", { "Cannot create the OCIO processor for named transform \"missfile\"", "nosuch.cube" });
    check(ok(in.editString(kName, "missfwd_okinv")), "edit missfwd_okinv");
    in.failsWith("T16, missfwd_okinv (the inverse is not used)", { "\"missfwd_okinv\"", "nosuch.cube" });
    // isIdentity fails as the render does (the host then renders, and the render reports the error)
    for (const char* v : { "missfile", "nosuch" }) {
        check(ok(in.editString(kName, v)), "edit %s", v);
        const OfxStatus st = in.isIdentity();
        const std::string error = persistentError();
        check((st == kOfxStatFailed) && contains(error, std::string("\"") + v + "\""), "%s: isIdentity fails (status %d) with the error \"%s\"", v, st, error.c_str());
    }

    check(ok(in.editString(kName, "ctx_nt")), "edit ctx_nt");
    check(ok(in.editString("key1", "SHOT")), "key1 SHOT");
    check(ok(in.editString("value1", "b")), "value1 b");
    in.rendersAs("T11, ctx_nt, SHOT=b (x0.5)", affine(0.5f, 0.f));
    check(ok(in.editString("value1", "a")), "value1 a");
    in.rendersAs("T35, SHOT a (x2)", kT5);
    check(ok(in.editString("value1", "b")), "value1 b");
    in.rendersAs("T35, SHOT b (x0.5)", affine(0.5f, 0.f));
    check(ok(in.editString("value1", "a")), "value1 a");
    in.rendersAs("T35, SHOT a again (x2)", kT5);
    check(ok(in.editString("value1", "")), "value1 empty");
    in.failsWith("T36, SHOT empty", { "\"ctx_nt\"", ".cube" });
    check(ok(in.editString("key1", "")), "key1 empty");

    // T38: a config file that doesn't exist, or doesn't parse (a LUT file)
    for (const std::string& bad : { config("nosuch.ocio"), config("a.cube") }) {
        check(ok(in.editString(kConfigFile, bad)), "the config file %s", bad.c_str());
        in.failsWith("T38, a config that doesn't load", { "OpenColorIO error: " });
        check(in.name() == "ctx_nt" && in.stringShown(), "T38: the name is kept (%s), in the string param", in.name().c_str());
    }
    check(ok(in.editString(kConfigFile, config("ntA.ocio"))), "the config file ntA again");
    in.rendersAs("T38, ntA again: ctx_nt (x2)", kT5);
}

// T19 to T22 (mix, mask, premult) and T23 (alpha)
void
testMaskMixAlpha()
{
    std::printf("==== Mix, mask, premult and alpha (T19 to T23) ====\n");
    Instance in;
    if (!in.load(config("ntA.ocio").c_str())) {
        return;
    }
    setOverrideString(&in.ctx, kName, "both");
    setOverrideInt(&in.ctx, "maskInvert", 0);
    setOverrideInt(&in.ctx, "mask", 1); // Apply Mask (if the host has it)
    if (!in.create()) {
        check(false, "create");

        return;
    }
    check(ok(in.editDouble("mix", 0.5)), "mix 0.5");
    in.rendersAs("T19, both, mix 0.5", { { 0, .45f, 1.5f }, { .3f, .45f, 1.2f }, { .6f, .45f, .9f }, { 1.2f, .45f, .3f } });
    check(in.alphaKept(), "T19: the alpha is the source's");
    check(ok(in.editDouble("mix", 1.)), "mix 1");

    Clip* mask = in.ctx.clips["Mask"];
    if (!mask) {
        check(false, "the plug-in has a Mask clip");

        return;
    }
    mask->connected = true;
    setupClipImage(mask, kW, kH, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
    float* m = reinterpret_cast<float*>(mask->buffer.data());
    for (int x = 0; x < kW; ++x) {
        m[x] = (x < 10) ? 0.f : 1.f;
    }
    instanceChanged(in.p, in.inst, "Mask", kOfxChangeUserEdited, kOfxTypeClip);
    const std::vector<RGB> plain = affine(1.f, 0.f);
    in.rendersAs("T20, both, mask (x < 10 ? 0 : 1)", { plain[0], plain[1], kT5[2], kT5[3] });
    check(ok(in.editInt("maskInvert", 1)), "invert the mask");
    in.rendersAs("T21, the mask inverted", { kT5[0], kT5[1], plain[2], plain[3] });
    check(ok(in.editInt("maskInvert", 0)), "the mask not inverted");
    mask->connected = false;
    pSetInt(PH(&mask->props), kOfxImageClipPropConnected, 0, 0);
    instanceChanged(in.p, in.inst, "Mask", kOfxChangeUserEdited, kOfxTypeClip);

    check(ok(in.editString(kName, "zeta_fwd")), "edit zeta_fwd");
    check(ok(in.editInt("premult", 1)), "premult");
    in.rendersAs("T22, zeta_fwd, premult (A 0.5)", { { 0, .180003f, 2.000041f }, { .08f, .180003f, 1.280002f }, { .32f, .180003f, .72001f }, { 1.280002f, .180003f, .08f } }, 5e-5);
    check(in.alphaKept(), "T22: the alpha is the source's");
    check(ok(in.editInt("premult", 0)), "premult off");

    // T23: alpha 0.7, 2, inf, NaN, -1, 1, and RGB with inf and NaN
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float alphas[] = { 0.7f, 2.f, inf, nan, -1.f, 1.f };
    float* s = in.srcPixels();
    for (int x = 0; x < kW; ++x) {
        const RGB v = input(x);
        s[4 * x] = (x % 3 == 0) ? inf : v.r;
        s[4 * x + 1] = (x % 4 == 1) ? nan : v.g;
        s[4 * x + 2] = v.b;
        s[4 * x + 3] = alphas[x % 6];
    }
    // plain, with Mix 0.5, with premult, with both
    const struct {
        const char* what;
        double mix;
        int premult;
    } variants[] = { { "", 1., 0 }, { ", mix 0.5", 0.5, 0 }, { ", premult", 1., 1 }, { ", mix 0.5 and premult", 0.5, 1 } };
    for (const char* name : { "zeta_fwd", "mixer", "both" }) {
        check(ok(in.editString(kName, name)), "edit %s", name);
        for (const auto& v : variants) {
            in.editDouble("mix", v.mix);
            in.editInt("premult", v.premult);
            const OfxStatus st = in.render();
            check(ok(st) && in.alphaKept(), "T23, %s%s: the output alpha is the source's, bit for bit (status %d)", name, v.what, st);
        }
    }
}

// OCIO sees an alpha of 1 (ntG.ocio, transforms that change or read alpha): with premult, RGB is premultiplied by
// the source's alpha, not by the alpha that the transform would give; a transform sees alpha as 1, also in an RGB
// image. (They fail if the render hands alpha to OCIO; with a 3-channel view of the pixels, the alpha that OCIO
// sees depends on its version: 0 in OpenColorIO 2.5.1, 1 in 2.6.0.)
void
testAlphaView()
{
    std::printf("==== OCIO sees an alpha of 1 (ntG.ocio) ====\n");
    {
        // (one instance at a time: Instance unloads the plug-in)
        Instance in;
        if (!in.load(config("ntG.ocio").c_str()) || !in.create()) {
            check(false, "ntG: create");

            return;
        }
        // the source is premultiplied: (0.04 x, 0.3, 1 - 0.04 x) x 0.5, alpha 0.5
        in.setInput([](int x) {
            const RGB v = input(x);
            return RGB { 0.5f * v.r, 0.5f * v.g, 0.5f * v.b };
        }, 0.5f);
        std::vector<RGB> premultiplied;
        for (int x : { 0, 5, 10, 20 }) {
            const RGB v = input(x);
            premultiplied.push_back({ 0.5f * v.r, 0.5f * v.g, 0.5f * v.b });
        }
        check(in.name() == "alpha_half", "ntG: a new instance has alpha_half (%s)", in.name().c_str());
        check(ok(in.editInt("premult", 1)), "premult");
        in.rendersAs("alpha_half (alpha x0.5), premult: unpremult by 0.5, RGB unchanged, premult by the source's 0.5", premultiplied);
        check(in.alphaKept(), "alpha_half, premult: the alpha is the source's");
        check(ok(in.editInt("premult", 0)), "premult off");
        check(ok(in.editString(kName, "alpha_reads")), "edit alpha_reads");
        std::vector<RGB> plusOne = premultiplied;
        for (RGB& v : plusOne) {
            v.r += 1.f;
        }
        in.rendersAs("alpha_reads (R' = R + A): A is seen as 1", plusOne);
        check(in.alphaKept(), "alpha_reads: the alpha is the source's");
    }

    // an RGB image: A is 1 too
    Instance rgb;
    if (!rgb.load(config("ntG.ocio").c_str(), nullptr, /*rgbSource=*/true)) {
        return;
    }
    setOverrideString(&rgb.ctx, kName, "alpha_reads");
    check(rgb.create(), "ntG, RGB source: create");
    std::vector<RGB> rgbPlusOne;
    for (int x : { 0, 5, 10, 20 }) {
        const RGB v = input(x);
        rgbPlusOne.push_back({ v.r + 1.f, v.g, v.b });
    }
    rgb.rendersAs("alpha_reads, RGB source: A is seen as 1", rgbPlusOne);
}

// The keep-alpha path on a render window inside the image (a tile), with top-down padded rows: 600x400, window x
// 7..590, y 3..390, which the keep-alpha path processes in several blocks of rows (the last one shorter, #735).
// - The named transform both (x2): only the window is written (not the pixels outside it, nor the row padding);
//   inside it, RGB is x2 and an RGBA image (premult, an alpha that varies with x and y) keeps the source's alpha, bit
//   for bit. The largest allocation during the render is less than an eighth of the window's RGBA copy (a buffer as
//   large as the tile before #735).
// - The blocks don't change the output (G50): with zeta_fwd (x^2, not exact in float), the window rendered at once
//   is the same, bit for bit, as the window rendered one row at a time (one block per render).
void
testRenderWindow(bool rgb)
{
    const int w = 600;
    const int h = 400;
    const int win[4] = { 7, 3, 590, 390 };
    const int n = rgb ? 3 : 4;
    const char* const what = rgb ? "RGB" : "RGBA";
    std::printf("==== A render window inside the image, top-down padded rows, %s ====\n", what);
    Instance in;
    if (!in.load(config("ntA.ocio").c_str(), nullptr, rgb)) {
        return;
    }
    setInstanceProps(in.inst, w, h, 1, kOfxImageEffectContextFilter);
    gRowLayout = RowLayout::eTopDownPadded;
    Clip* src = in.ctx.clips.at(kOfxImageEffectSimpleSourceClipName);
    Clip* dst = in.ctx.clips.at(kOfxImageEffectOutputClipName);
    const char* comps = rgb ? kOfxImageComponentRGB : kOfxImageComponentRGBA;
    setupClipImage(src, w, h, comps, kOfxBitDepthFloat, false);
    setupClipImage(dst, w, h, comps, kOfxBitDepthFloat, false);
    gRowLayout = RowLayout::ePacked;
    for (int y = 0; y < h; ++y) {
        float* s = reinterpret_cast<float*>(clipRow(src, y));
        for (int x = 0; x < w; ++x) {
            const float a = rgb ? 1.f : 0.25f + 0.001f * (x + y);
            s[n * x] = a * 0.001f * x;
            s[n * x + 1] = a * (0.3f + 0.001f * y);
            s[n * x + 2] = a * (1.f - 0.001f * x);
            if (!rgb) {
                s[4 * x + 3] = a;
            }
        }
    }
    setOverrideString(&in.ctx, kName, "both");
    setOverrideInt(&in.ctx, "premult", rgb ? 0 : 1);
    if (!in.create()) {
        check(false, "%s: create", what);

        return;
    }
    // renders the window r; track: record gLargestAllocation
    auto renderWindow = [&](const int (&r)[4], bool track) {
        PropSet args = makeRenderInArgs(1., w, h);
        pSetIntN(PH(&args), kOfxImageEffectPropRenderWindow, 4, r);
        gPersistentError.clear();
        gLargestAllocation = 0;
        gTrackAllocations = track;
        const OfxStatus st = in.p->mainEntry(kOfxImageEffectActionRender, EH(in.inst), PH(&args), nullptr);
        gTrackAllocations = false;

        return st;
    };
    auto clearOutput = [&]() {
        for (int y = 0; y < h; ++y) {
            fillUnwritten(reinterpret_cast<float*>(clipRow(dst, y)), (size_t)n * w);
        }
    };
    // (a first render builds OCIO's processor; the second one is the one whose allocations are measured)
    for (int pass = 0; pass < 2; ++pass) {
        clearOutput();
        const OfxStatus st = renderWindow(win, pass == 1);
        check(ok(st), "%s: render the window, pass %d (status %d, error \"%s\")", what, pass + 1, st, gPersistentError.c_str());
    }
    const size_t copy = (size_t)(win[2] - win[0]) * (size_t)(win[3] - win[1]) * 4 * sizeof(float);
    check(gLargestAllocation < copy / 8, "%s: the largest allocation of the render, %zu bytes, is less than an eighth (%zu bytes) of the window's RGBA copy (%zu bytes)",
          what, gLargestAllocation.load(), copy / 8, copy);
    int bad = 0;
    for (int y = 0; y < h; ++y) {
        const float* s = reinterpret_cast<const float*>(clipRow(src, y));
        const float* d = reinterpret_cast<const float*>(clipRow(dst, y));
        for (int x = 0; x < w; ++x) {
            const bool inside = (y >= win[1]) && (y < win[3]) && (x >= win[0]) && (x < win[2]);
            bool good = true;
            for (int c = 0; c < n; ++c) {
                if (!inside) {
                    good = good && isUnwritten(&d[n * x + c]);
                } else if (c == 3) {
                    good = good && (std::memcmp(&d[4 * x + 3], &s[4 * x + 3], sizeof(float)) == 0);
                } else {
                    good = good && (std::fabs(d[n * x + c] - 2.f * s[n * x + c]) <= 1e-5f * std::fabs(2.f * s[n * x + c]) + 5e-7f);
                }
            }
            if (!good) {
                if (++bad <= 10) {
                    std::printf("  (pixel (%d, %d): (%g, %g, %g), source (%g, %g, %g), %s the window)\n", x, y, (double)d[n * x],
                                (double)d[n * x + 1], (double)d[n * x + 2], (double)s[n * x], (double)s[n * x + 1],
                                (double)s[n * x + 2], inside ? "in" : "outside");
                }
            }
        }
    }
    check(bad == 0, "%s, both, window (%d, %d)-(%d, %d): inside, RGB x2%s; outside, not written (%d wrong pixels)", what, win[0],
          win[1], win[2], win[3], rgb ? "" : " and the source's alpha", bad);
    check(rowPaddingIntact(dst), "%s: the row padding of the output is intact", what);

    // G50: zeta_fwd, the window at once (several blocks), then one row at a time
    check(ok(in.editString(kName, "zeta_fwd")), "%s: edit zeta_fwd", what);
    clearOutput();
    check(ok(renderWindow(win, false)), "%s, zeta_fwd: render the window (error \"%s\")", what, gPersistentError.c_str());
    const size_t rowBytes = (size_t)(win[2] - win[0]) * n * sizeof(float);
    std::vector<uint8_t> whole;
    for (int y = win[1]; y < win[3]; ++y) {
        const uint8_t* r = clipRow(dst, y) + (size_t)win[0] * n * sizeof(float);
        whole.insert(whole.end(), r, r + rowBytes);
    }
    clearOutput();
    int failedRows = 0;
    for (int y = win[1]; y < win[3]; ++y) {
        const int r[4] = { win[0], y, win[2], y + 1 };
        failedRows += ok(renderWindow(r, false)) ? 0 : 1;
    }
    check(failedRows == 0, "%s, zeta_fwd: render the window one row at a time (%d failed)", what, failedRows);
    int diffRows = 0;
    for (int y = win[1]; y < win[3]; ++y) {
        const uint8_t* r = clipRow(dst, y) + (size_t)win[0] * n * sizeof(float);
        diffRows += (std::memcmp(r, whole.data() + (size_t)(y - win[1]) * rowBytes, rowBytes) == 0) ? 0 : 1;
    }
    check(diffRows == 0, "%s, zeta_fwd: the window at once is the window row by row, bit for bit (%d rows differ)", what, diffRows);
}

// T24 to T27, T33: config changes and projects loaded with another config
void
testConfigChanges()
{
    std::printf("==== Config changes and loaded projects (T24 to T27, T33) ====\n");
    {
        Instance in;
        if (!in.load(config("ntA.ocio").c_str()) || !in.create()) {
            check(false, "ntA: create");

            return;
        }
        check(ok(in.editString(kName, "both")), "edit both");
        check(ok(in.editString(kConfigFile, config("ntF.ocio"))), "T24: the config file ntF");
        check(in.name() == "both", "T24: both stays (%s)", in.name().c_str());
        if (gNatron) {
            check(in.menuShows(3), "T24: the menu of ntF shows both, at index 3 (%d)", in.index());
        } else {
            check(in.stringShown(), "T24, not Natron: the menu is that of $OCIO: the string param is shown");
        }
        in.rendersAs("T24, both in ntF (x2)", kT5);
        check(ok(in.editString(kConfigFile, config("ntA.ocio"))), "the config file ntA");
        check(ok(in.editString(kName, "aliased")), "edit aliased");
        check(ok(in.editString(kConfigFile, config("ntB.ocio"))), "T25: the config file ntB");
        check(in.name() == "aliased" && in.stringShown(), "T25: aliased is kept, in the string param (%s)", in.name().c_str());
        in.failsWith("T25, aliased in ntB", { "\"aliased\" is not in the OCIO config" });
        check(ok(in.editString(kConfigFile, config("ntA.ocio"))), "T25: the config file ntA again");
        in.rendersAs("T25, aliased in ntA again (x3)", affine(3.f, 0.f));
        check(ok(in.editString(kName, "zeta_fwd")), "edit zeta_fwd");
        check(ok(in.editString(kConfigFile, config("ntF.ocio"))), "T26: the config file ntF");
        check(in.name() == "zeta_fwd" && (gNatron ? in.menuShows(4) : in.stringShown()), "T26: zeta_fwd stays (%s), at index 4 (%d) in Natron, else in the string param", in.name().c_str(), in.index());
        in.rendersAs("T26, zeta_fwd in ntF (x^2)", { { 0, .090001f, 1.000021f }, { .04f, .090001f, .640001f }, { .16f, .090001f, .360005f }, { .640001f, .090001f, .04f } }, 5e-5);
        check(ok(in.editString(kName, "f0")), "T33: edit f0 (the first entry)");
        check(ok(in.editString(kConfigFile, config("ntA.ocio"))), "T33: the config file ntA");
        check(in.name() == "f0", "T33: f0 is kept (%s)", in.name().c_str());
        in.failsWith("T33, f0 in ntA", { "\"f0\" is not in the OCIO config" });
    }
    {
        // T27: a project saved with zeta_fwd, loaded with ntF (the config file param), $OCIO ntA
        Instance in;
        if (!in.load(config("ntA.ocio").c_str(), config("ntF.ocio").c_str())) {
            return;
        }
        setOverrideString(&in.ctx, kName, "zeta_fwd");
        check(in.create(), "T27: create");
        check(in.name() == "zeta_fwd" && (gNatron ? in.menuShows(4) : in.stringShown()), "T27: zeta_fwd (%s), at index 4 (%d) in Natron, else in the string param", in.name().c_str(), in.index());
        if (gNatron) {
            check(options(in.ctx, kNameChoice).size() == 5, "T27: the menu is that of ntF (%s)", join(options(in.ctx, kNameChoice)).c_str());
        }
        in.rendersAs("T27, zeta_fwd in ntF (x^2)", { { 0, .090001f, 1.000021f }, { .04f, .090001f, .640001f }, { .16f, .090001f, .360005f }, { .640001f, .090001f, .04f } }, 5e-5);
    }
}

// T29: the built-in config (OpenColorIO 2.4 and later)
int
testBuiltin()
{
#if OCIO_VERSION_HEX >= 0x02040000
    std::printf("==== The built-in config cg-config-v2.2.0_aces-v1.3_ocio-v2.4 (T29) ====\n");
    Instance in;
    if (!in.load(config("ntA.ocio").c_str(), "ocio://cg-config-v2.2.0_aces-v1.3_ocio-v2.4")) {
        return 1;
    }
    setOverrideString(&in.ctx, kName, "sRGB - Curve");
    check(in.create(), "T29: create");
    in.setInput([](int x) {
        const float v = (x == 0) ? 0.5f : ((x == 1) ? 0.18f : 1.f);
        return RGB { v, v, v };
    }, 1.f);
    in.rendersAs("T29, sRGB - Curve", { { .2140369f, .2140369f, .2140369f }, { .02721228f, .02721228f, .02721228f }, { 1.000024f, 1.000024f, 1.000024f } }, 5e-5, { 0, 1, 2 });

    return 0;
#else
    std::printf("SKIP: T29 needs OpenColorIO 2.4 or later (built with %s)\n", OCIO_VERSION);

    return 77;
#endif
}

} // namespace

// The replaceable global allocation functions, which the plug-in (linked in this program) uses: they record
// gLargestAllocation
void*
operator new(std::size_t size)
{
    if (gTrackAllocations) {
        size_t largest = gLargestAllocation;
        while ((size > largest) && !gLargestAllocation.compare_exchange_weak(largest, size)) {
        }
    }
    void* p = std::malloc(size ? size : 1);
    if (!p) {
        throw std::bad_alloc();
    }

    return p;
}

void
operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

void
operator delete(void* ptr,
                std::size_t) noexcept
{
    std::free(ptr);
}

int
main(int argc,
     char** argv)
{
    const std::string mode = (argc == 3) ? argv[2] : "";
    if (((argc != 2) && (argc != 3)) || !((mode == "") || (mode == "--not-natron") || (mode == "--builtin"))) {
        std::printf("FAIL: usage: ocio_named_transform_test <tests/ocio_nt directory> [--not-natron | --builtin]\n");

        return 1;
    }
    gDir = argv[1];
    gNatron = (mode != "--not-natron");
    initHost();
    if (gNatron) {
        pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, 1);
        pSetInt(PH(&gHostProps), kNatronOfxParamPropChoiceCascading, 0, 1);
    }
    gInstanceChangedOnSetValue = 1;
    if (mode == "--builtin") {
        const int st = testBuiltin();
        if (st != 0) {
            return st;
        }
    } else {
        testMenu();
        testRenders();
        testNames();
        testErrorsAndContext();
        testMaskMixAlpha();
        testAlphaView();
        testRenderWindow(false);
        testRenderWindow(true);
        testConfigChanges();
    }

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
