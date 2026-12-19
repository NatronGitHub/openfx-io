/*
 * ocio_v2_test — the OpenColorIO 2 features of the OCIO plug-ins (#354), with the OCIO 2 config tests/v2.ocio, in a
 * Natron-like host (kNatronOfxHostIsNatron: GenericOCIO and OCIODisplay build the menus of each instance from its
 * config, and a param that the plug-in sets is reported to it, as Natron does). ctest test-ocio-v2 and
 * test-ocio-v2-cascading.
 *
 * 1. Viewing rules (functional): the View menu of OCIODisplay has the views of its display that the config's
 *    viewing_rules allow for the Input Colorspace (those whose rule matches the colorspace's name or encoding, and the
 *    views without a rule), in the config's order: OCIO's Config::getNumViews(display, colorspace). A role is the
 *    colorspace it names. A user edit of the Input Colorspace (its string param or its menu) that makes the view
 *    unavailable gives it the default view of the colorspace, as a change of display does; a change that is not a
 *    user edit keeps it (the View string param is then shown), and it still renders: the rules only filter the menu.
 *    The menu's entries are those of its last rebuild, also at another time where the Input Colorspace (driven by an expression)
 *    differs: choosing an entry sets the view it shows. With no view for the colorspace (the display studio), the
 *    menu is empty and the view string param is shown. With an Input Colorspace that the config doesn't have (e.g.
 *    a project from another config), the instance is created and the menu has all the views of the display (OCIO's
 *    getNumViews(display, colorspace) throws for an unknown colorspace).
 * 2. A shared view with a view transform (functional): the view Film of v2.ocio (view_transform film, x4, to the
 *    display colorspace named after the display) renders x4.
 * 3. Named transforms (functional): the colorspace menus of OCIOColorSpace list the active named transforms of the
 *    config after its colorspaces (whose indices don't change), and OCIOColorSpace applies them as OCIO's
 *    ColorSpaceTransform does: a named transform as the input colorspace is applied, as the output colorspace it is
 *    inverted, and the colorspace on the other side is then ignored. OCIODisplay's Input Colorspace menu has none (its
 *    DisplayViewTransform needs a colorspace). With cascading menus (--cascading), an entry is family/name.
 *    (Regression) A named transform typed in the string param stays: v2.ocio has no "default" role, and
 *    canonicalizeColorSpace() took the name, whose colorspace index is -1, for a missing role (whose index is -1
 *    too), so that it was replaced by "default", then by the first colorspace.
 * 4. (Regression) After a change of the OCIO config file param, OCIODisplay's Display and View menus are those of the
 *    new config (tests/test.ocio: the display "none" with the view "Raw"), and a display that the new config doesn't
 *    have gets its default display (and the view its default view), as GenericOCIO does for the colorspaces. Before,
 *    GenericOCIO rebuilt only the colorspace menus, and the Display menu kept the displays of the old config. With
 *    no valid config, the Display and View string params are shown. A view of the display that the viewing rules
 *    only leave out of the menu is kept.
 *
 * 5. (Regression, #718) In a host that is not Natron, a change of the OCIO config file param to a config without
 *    the display gives the display and the view the defaults of the new config, as part 4 in Natron.
 *
 * The plug-ins are linked directly and driven through the OFX actions by the in-process host of ofx_test_host.h.
 * Usage: ocio_v2_test <test.ocio> [--cascading | --not-natron]   ($OCIO: tests/v2.ocio, see tests/CMakeLists.txt)
 * --cascading: the host has cascading menus (kNatronOfxParamPropChoiceCascading); only the menus of part 3, where a
 * "/" in a name shows as U+2215 DIVISION SLASH, so that it is not a submenu (#724; the entry still sets the name),
 * and those of tests/ocio_nt/ntS.ocio, whose family separator "|" makes the submenus (#754).
 * --not-natron: a host that is not Natron; only part 5.
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <OpenColorIO/OpenColorIO.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace OCIO = OCIO_NAMESPACE;

namespace {

const int kW = 2;
const int kH = 2;
const float kInput = 0.25f;

// the params (GenericOCIO.h, OCIO/OCIODisplay.cpp)
const char* const kConfigFile = "ocioConfigFile";
const char* const kInputSpace = "ocioInputSpace";
const char* const kInputSpaceChoice = "ocioInputSpaceIndex";
const char* const kOutputSpace = "ocioOutputSpace";
const char* const kOutputSpaceChoice = "ocioOutputSpaceIndex";
const char* const kDisplay = "display";
const char* const kDisplayChoice = "displayIndex";
const char* const kView = "view";
const char* const kViewChoice = "viewIndex";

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

std::string
stringValue(Effect& ctx,
            const char* name)
{
    return paramString(&param(ctx, name));
}

int
intValue(Effect& ctx,
         const char* name)
{
    return paramInt(&param(ctx, name), 0);
}

// the options of a choice param (kOfxParamPropChoiceOption)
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

// an instance of a plug-in in the filter context, with its source (kInput, opaque) and output images
struct Instance {
    OfxPlugin* p = nullptr; // (non-null: loaded, to be unloaded)
    bool created = false; // (to be destroyed)
    Effect describe, ctx, inst;

    bool load(const char* id)
    {
        OfxPlugin* plugin = findPlugin(id);
        if (!plugin || (loadAndDescribe(plugin, describe, ctx, kOfxImageEffectContextFilter) != 0)) {
            check(false, std::string(id) + ": load and describe");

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
        float* s = reinterpret_cast<float*>(src->buffer.data());
        for (int i = 0; i < kW * kH; ++i) {
            s[4 * i] = s[4 * i + 1] = s[4 * i + 2] = kInput;
            s[4 * i + 3] = 1.f;
        }

        return true;
    }

    // create the instance; then the plug-in's setValue() sends kOfxActionInstanceChanged, as in Natron
    bool create()
    {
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
                         const std::string& v,
                         const char* reason = kOfxChangeUserEdited)
    {
        setOverrideString(&ctx, name, v);

        return instanceChanged(p, inst, name, reason);
    }

    // the user chooses the entry v of the choice param name, at time t
    OfxStatus editChoice(const char* name,
                         const std::string& v,
                         double t = 1.)
    {
        const std::vector<std::string> o = options(ctx, name);
        for (size_t i = 0; i < o.size(); ++i) {
            if (o[i] == v) {
                setOverrideInt(&ctx, name, (int)i);

                return instanceChanged(p, inst, name, kOfxChangeUserEdited, kOfxTypeParameter, t);
            }
        }
        check(false, "%s has the option %s", name, v.c_str());

        return kOfxStatFailed;
    }

    // render at time 1; true if it succeeded and every pixel is kInput * factor (RGB)
    bool renders(double factor)
    {
        float* d = reinterpret_cast<float*>(ctx.clips.at(kOfxImageEffectOutputClipName)->buffer.data());
        fillUnwritten(d, 4 * kW * kH);
        PropSet a = makeRenderInArgs(1., kW, kH);
        if (!ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr))) {
            return false;
        }
        const float expected = static_cast<float>(kInput * factor);
        for (int i = 0; i < 4 * kW * kH; ++i) {
            if (((i % 4) != 3) && (isUnwritten(&d[i]) || !(std::fabs(d[i] - expected) <= 1e-5f))) {
                std::printf("  (pixel component %d: %g, expected %g)\n", i, isUnwritten(&d[i]) ? -1. : (double)d[i], (double)expected);

                return false;
            }
        }

        return true;
    }
};

// the active colorspaces of the config, in its order (the first entries of every colorspace menu)
std::vector<std::string>
colorspaces(const OCIO::ConstConfigRcPtr& config)
{
    std::vector<std::string> v;
    for (int i = 0; i < config->getNumColorSpaces(); ++i) {
        v.push_back(config->getColorSpaceNameByIndex(i));
    }

    return v;
}

// the View menu shows the views views, and the view param is view, in the menu (if shown) or in the string param
void
checkViews(Instance& in,
           const char* what,
           const std::vector<std::string>& views,
           const std::string& view,
           bool shown)
{
    const std::vector<std::string> o = options(in.ctx, kViewChoice);
    check(o == views, "OCIODisplay, %s: the View menu is %s (expected %s)", what, join(o).c_str(), join(views).c_str());
    const std::string v = stringValue(in.ctx, kView);
    check(v == view, "OCIODisplay, %s: the view is %s (expected %s)", what, v.c_str(), view.c_str());
    const int index = intValue(in.ctx, kViewChoice);
    if (shown) {
        check(!isSecret(in.ctx, kViewChoice) && isSecret(in.ctx, kView) && (index >= 0) && (index < (int)o.size()) && (o[index] == view),
              "OCIODisplay, %s: the View menu is shown, at %s", what, view.c_str());
    } else {
        check(isSecret(in.ctx, kViewChoice) && !isSecret(in.ctx, kView), "OCIODisplay, %s: the View string param is shown (the view is not in the menu)", what);
    }
}

void
testDisplay(const OCIO::ConstConfigRcPtr& config,
            const char* testConfig)
{
    Instance in;
    if (!in.load("fr.inria.openfx.OCIODisplay")) {
        return;
    }
    check(in.create(), "OCIODisplay: create instance");
    if (!in.created) {
        return;
    }
    // (the defaults: the default display and view, and the input colorspace "reference", whose canonical name is the
    // role scene_linear: the colorspace "linear", with the encoding scene-linear)
    check(stringValue(in.ctx, kInputSpace) == "scene_linear", "OCIODisplay: the default Input Colorspace is scene_linear (%s)", stringValue(in.ctx, kInputSpace).c_str());
    const std::vector<std::string> displays { "monitor", "projector", "studio" };
    check(options(in.ctx, kDisplayChoice) == displays, "OCIODisplay: the Display menu is %s", join(options(in.ctx, kDisplayChoice)).c_str());
    checkViews(in, "the role scene_linear (encoding scene-linear)", { "Film", "Always" }, "Film", true);
    // 3. no named transform in the Input Colorspace menu of OCIODisplay
    check(options(in.ctx, kInputSpaceChoice) == colorspaces(config), "OCIODisplay: the Input Colorspace menu has the colorspaces only: %s", join(options(in.ctx, kInputSpaceChoice)).c_str());
    // 2. the shared view Film, with a view transform
    check(in.renders(4.), "OCIODisplay: the view Film (a view transform) renders x4");

    // 1. user edits of the input colorspace (its menu, then its string param) that make the view unavailable: the
    // default view of the colorspace
    check(ok(in.editChoice(kInputSpaceChoice, "video")), "OCIODisplay: choose the Input Colorspace video in the menu");
    checkViews(in, "video (encoding sdr-video), from the menu", { "Video", "Always" }, "Video", true);
    check(ok(in.editString(kInputSpace, "linear")), "OCIODisplay: type the Input Colorspace linear");
    checkViews(in, "linear, typed", { "Film", "Always" }, "Film", true);
    check(ok(in.editChoice(kViewChoice, "Always")), "OCIODisplay: choose the view Always in the menu");
    checkViews(in, "the view Always", { "Film", "Always" }, "Always", true);
    // (raw is in the colorspaces of the rule data; a view still in the menu is kept)
    check(ok(in.editChoice(kInputSpaceChoice, "raw")), "OCIODisplay: choose the Input Colorspace raw in the menu");
    checkViews(in, "raw (by name)", { "Raw", "Always" }, "Always", true);
    check(ok(in.editChoice(kInputSpaceChoice, "log")), "OCIODisplay: choose the Input Colorspace log in the menu");
    checkViews(in, "log (encoding log)", { "Film", "Always" }, "Always", true);
    check(ok(in.editChoice(kViewChoice, "Film")), "OCIODisplay: choose the view Film in the menu");
    // a change that is not a user edit keeps the view, which is not in the menu, and renders
    check(ok(in.editString(kInputSpace, "linear", kOfxChangePluginEdited)), "OCIODisplay: the plug-in sets the Input Colorspace to linear");
    check(ok(in.editString(kInputSpace, "video", kOfxChangePluginEdited)), "OCIODisplay: the plug-in sets the Input Colorspace to video");
    checkViews(in, "video, not a user edit", { "Video", "Always" }, "Film", false);
    // (the view Film of video: video is the scene reference, as linear, with no transform)
    check(in.renders(4.), "OCIODisplay: the view Film, not in the menu, renders x4");
    // a change of config (the same file, by another path) keeps the view Film: it is a view of the display, which the
    // viewing rules only leave out of the menu
    const std::string v2 = std::getenv("OCIO");
    check(ok(in.editString(kConfigFile, v2.substr(0, v2.rfind('/') + 1) + "./" + v2.substr(v2.rfind('/') + 1))), "OCIODisplay: set the OCIO config file param to v2.ocio, by another path");
    checkViews(in, "video, after a change of config", { "Video", "Always" }, "Film", false);

    // an input colorspace that varies (it doesn't animate, #544, but may have an expression): scene_linear before
    // frame 5, video from frame 5; the menu is rebuilt at frame 10 ([Video, Always]), and the user chooses its first
    // entry at frame 0, where the input is scene_linear (whose first view is Film): the view is the one the menu shows
    ParamRec& input = param(in.ctx, kInputSpace);
    input.stringAtTime = [](double t) { return std::string((t < 5.) ? "scene_linear" : "video"); };
    check(ok(instanceChanged(in.p, in.inst, kInputSpace, kOfxChangePluginEdited, kOfxTypeParameter, 10.)), "OCIODisplay: the varying Input Colorspace changes at frame 10");
    check(options(in.ctx, kViewChoice) == std::vector<std::string> { "Video", "Always" }, "OCIODisplay, varying input: the View menu of frame 10 is %s", join(options(in.ctx, kViewChoice)).c_str());
    check(ok(in.editChoice(kViewChoice, "Video", 0.)), "OCIODisplay, varying input: choose the view Video in the menu at frame 0");
    check(stringValue(in.ctx, kView) == "Video", "OCIODisplay, varying input: the view is the chosen entry, Video (%s)", stringValue(in.ctx, kView).c_str());
    input.stringAtTime = nullptr;
    check(ok(in.editString(kInputSpace, "linear", kOfxChangePluginEdited)), "OCIODisplay: the plug-in sets the Input Colorspace to linear");

    // no view for the colorspace (all the views of the display studio have a rule): an empty menu, OCIO's default
    // view (the first one of the display), shown in the string param, which renders (raw is data: no change)
    check(ok(in.editChoice(kDisplayChoice, "studio")), "OCIODisplay: choose the display studio");
    checkViews(in, "display studio, linear", {}, "Raw", false);
    check(in.renders(1.), "OCIODisplay: the view Raw of the display studio renders x1");
    // a change of display gives the view the default one of the display for the colorspace
    check(ok(in.editChoice(kDisplayChoice, "projector")), "OCIODisplay: choose the display projector");
    checkViews(in, "display projector", { "Plain" }, "Plain", true);

    // 4. another config: the menus of its displays and views; the display projector is not in it: its default
    // display none, and the default view Raw
    check(ok(in.editString(kConfigFile, testConfig)), "OCIODisplay: set the OCIO config file param to test.ocio");
    check(options(in.ctx, kDisplayChoice) == std::vector<std::string> { "none" }, "OCIODisplay, test.ocio: the Display menu is %s (expected [none])", join(options(in.ctx, kDisplayChoice)).c_str());
    check((stringValue(in.ctx, kDisplay) == "none") && !isSecret(in.ctx, kDisplayChoice) && isSecret(in.ctx, kDisplay), "OCIODisplay, test.ocio: the display is the default one, none, in its menu (%s)", stringValue(in.ctx, kDisplay).c_str());
    checkViews(in, "test.ocio, display none", { "Raw" }, "Raw", true);
    // no valid config: the string params are shown
    check(ok(in.editString(kConfigFile, std::string(testConfig) + ".missing")), "OCIODisplay: set the OCIO config file param to a missing file");
    check(!isSecret(in.ctx, kDisplay) && isSecret(in.ctx, kDisplayChoice) && !isSecret(in.ctx, kView) && isSecret(in.ctx, kViewChoice), "OCIODisplay, no config: the Display and View string params are shown");
}

// an Input Colorspace that the config doesn't have (e.g. a project made with another config)
void
testDisplayUnknownInput()
{
    Instance in;
    if (!in.load("fr.inria.openfx.OCIODisplay")) {
        return;
    }
    setOverrideString(&in.ctx, kInputSpace, "nosuch");
    check(in.create(), "OCIODisplay, unknown Input Colorspace: create instance");
    if (!in.created) {
        return;
    }
    checkViews(in, "unknown Input Colorspace", { "Film", "Video", "Raw", "Always" }, "Film", true);
}

void
testColorSpace(const OCIO::ConstConfigRcPtr& config,
               const char* testConfig,
               bool cascading)
{
    Instance in;
    if (!in.load("fr.inria.openfx.OCIOColorSpace")) {
        return;
    }
    check(in.create(), "OCIOColorSpace: create instance");
    if (!in.created) {
        return;
    }
    std::vector<std::string> expected = colorspaces(config);
    expected.push_back("double");
    expected.push_back("triple");
    expected.push_back("1/4");
    std::vector<std::string> labels = expected; // (with cascading menus: family/name, with no "/" in the name, #724)
    const std::string divisionSlash = "\xE2\x88\x95"; // (U+2215 DIVISION SLASH, in UTF-8)
    if (cascading) {
        for (int i = 0; i < config->getNumColorSpaces(); ++i) {
            const char* family = config->getColorSpace(labels[i].c_str())->getFamily();
            labels[i] = *family ? std::string(family) + "/" + labels[i] : labels[i];
        }
        labels[labels.size() - 3] = "utility/double";
        labels[labels.size() - 2] = "utility/triple";
        labels[labels.size() - 1] = "utility/1" + divisionSlash + "4";
        const auto it = std::find(labels.begin(), labels.end(), "scene/alt/log/alt");
        check(it != labels.end(), "OCIOColorSpace: v2.ocio has the colorspace log/alt, of the family scene/alt");
        if (it != labels.end()) {
            *it = "scene/alt/log" + divisionSlash + "alt";
        }
    }
    for (const char* menu : { kInputSpaceChoice, kOutputSpaceChoice }) {
        check(options(in.ctx, menu) == labels, "OCIOColorSpace: the %s menu is %s (expected %s: the colorspaces, then the named transforms)", menu, join(options(in.ctx, menu)).c_str(), join(labels).c_str());
    }
    if (cascading) {
        // (only the label changes: the entry sets the name)
        check(ok(in.editChoice(kInputSpaceChoice, labels.back())), "OCIOColorSpace: choose the input 1/4 in the menu");
        check(stringValue(in.ctx, kInputSpace) == "1/4", "OCIOColorSpace: the input colorspace is 1/4 (%s)", stringValue(in.ctx, kInputSpace).c_str());
        check(in.renders(0.25), "OCIOColorSpace: 1/4 -> scene_linear renders x1/4");
        // (#754) the config's family separator makes the levels: "|" in ocio_nt/ntS.ocio, where a "/" of a family or
        // a name is not a level
        const std::string testDir = std::string(testConfig).substr(0, std::string(testConfig).find_last_of('/') + 1);
        check(ok(in.editString(kConfigFile, testDir + "ocio_nt/ntS.ocio")), "OCIOColorSpace: set the OCIO config file param to ocio_nt/ntS.ocio");
        const std::vector<std::string> separated { "Scene/Linear/lin", "a" + divisionSlash + "b/raw", "Util/Scale/twice",
                                                   "e" + divisionSlash + "f/g/c" + divisionSlash + "d" };
        for (const char* menu : { kInputSpaceChoice, kOutputSpaceChoice }) {
            check(options(in.ctx, menu) == separated, "OCIOColorSpace, ntS.ocio (family separator \"|\"): the %s menu is %s (expected %s)", menu, join(options(in.ctx, menu)).c_str(), join(separated).c_str());
        }

        return;
    }
    check(stringValue(in.ctx, kOutputSpace) == "scene_linear", "OCIOColorSpace: the default output colorspace is scene_linear (%s)", stringValue(in.ctx, kOutputSpace).c_str());
    // (input: the named transform double, from the menu; the output colorspace is ignored)
    check(ok(in.editChoice(kInputSpaceChoice, "double")), "OCIOColorSpace: choose the input double in the menu");
    check(stringValue(in.ctx, kInputSpace) == "double", "OCIOColorSpace: the input colorspace is double (%s)", stringValue(in.ctx, kInputSpace).c_str());
    check(in.renders(2.), "OCIOColorSpace: double -> scene_linear renders x2");
    // (output: the named transform triple, typed in the string param: it stays, and is shown in the menu)
    check(ok(in.editString(kOutputSpace, "triple")), "OCIOColorSpace: type the output triple");
    check(stringValue(in.ctx, kOutputSpace) == "triple", "OCIOColorSpace: the typed output triple stays (%s)", stringValue(in.ctx, kOutputSpace).c_str());
    const int index = intValue(in.ctx, kOutputSpaceChoice);
    check(!isSecret(in.ctx, kOutputSpaceChoice) && (index == (int)expected.size() - 2), "OCIOColorSpace: the output menu is shown, at triple (%d)", index);
    check(in.renders(2. / 3.), "OCIOColorSpace: double -> triple renders x2/3");
    check(ok(in.editString(kInputSpace, "linear")), "OCIOColorSpace: type the input linear");
    check(in.renders(1. / 3.), "OCIOColorSpace: linear -> triple renders x1/3 (the inverse of triple)");
}

// 5. (Regression, #718) In a host that is not Natron (no Display and View menus), a change of the OCIO config file
// param to a config without the display gives the display the default display of the new config, and the view its
// default view, so that it renders. Before, only Natron's menus did it, and the render failed with "Display 'monitor'
// not found".
void
testDisplayConfigChangeNotNatron(const char* testConfig)
{
    Instance in;
    if (!in.load("fr.inria.openfx.OCIODisplay")) {
        return;
    }
    check(in.create(), "OCIODisplay, not Natron: create instance");
    if (!in.created) {
        return;
    }
    check((stringValue(in.ctx, kDisplay) == "monitor") && (stringValue(in.ctx, kView) == "Film"), "OCIODisplay, not Natron: the display is monitor and the view Film (%s, %s)", stringValue(in.ctx, kDisplay).c_str(), stringValue(in.ctx, kView).c_str());
    check(in.renders(4.), "OCIODisplay, not Natron: the view Film renders x4");
    // a config with the display monitor but not the view Film: the display stays, the view falls back to Raw
    const std::string testDir = std::string(testConfig).substr(0, std::string(testConfig).find_last_of('/') + 1);
    const std::string monitorConfig = testDir + "v2-monitor.ocio";
    check(ok(in.editString(kConfigFile, monitorConfig.c_str())), "OCIODisplay, not Natron: set the OCIO config file param to v2-monitor.ocio");
    check(stringValue(in.ctx, kDisplay) == "monitor", "OCIODisplay, not Natron, v2-monitor.ocio: the display stays monitor (%s)", stringValue(in.ctx, kDisplay).c_str());
    check(stringValue(in.ctx, kView) == "Raw", "OCIODisplay, not Natron, v2-monitor.ocio: the view is the display's default one, Raw (%s)", stringValue(in.ctx, kView).c_str());
    check(in.renders(1.), "OCIODisplay, not Natron, v2-monitor.ocio: the view Raw renders x1");
    check(ok(in.editString(kConfigFile, testConfig)), "OCIODisplay, not Natron: set the OCIO config file param to test.ocio");
    check(stringValue(in.ctx, kDisplay) == "none", "OCIODisplay, not Natron, test.ocio: the display is the default one, none (%s)", stringValue(in.ctx, kDisplay).c_str());
    check(stringValue(in.ctx, kView) == "Raw", "OCIODisplay, not Natron, test.ocio: the view is the default one, Raw (%s)", stringValue(in.ctx, kView).c_str());
    check(in.renders(1.), "OCIODisplay, not Natron, test.ocio: the view Raw renders x1");
}

} // namespace

int
main(int argc,
     char** argv)
{
    const bool cascading = (argc == 3) && (std::string(argv[2]) == "--cascading");
    const bool notNatron = (argc == 3) && (std::string(argv[2]) == "--not-natron");
    if (!std::getenv("OCIO") || ((argc != 2) && !cascading && !notNatron)) {
        std::printf("FAIL: usage: ocio_v2_test <test.ocio> [--cascading | --not-natron], with $OCIO set to v2.ocio (see tests/CMakeLists.txt)\n");

        return 1;
    }
    OCIO::ConstConfigRcPtr config;
    try {
        config = OCIO::Config::CreateFromEnv();
        config->validate();
    } catch (const OCIO::Exception& e) {
        std::printf("FAIL: the config of $OCIO: %s\n", e.what());

        return 1;
    }
    initHost();
    gInstanceChangedOnSetValue = 1;
    if (notNatron) {
        testDisplayConfigChangeNotNatron(argv[1]);
    } else if (cascading) {
        pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, 1);
        pSetInt(PH(&gHostProps), kNatronOfxParamPropChoiceCascading, 0, 1);
        testColorSpace(config, argv[1], true);
    } else {
        pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, 1);
        testDisplay(config, argv[1]);
        testDisplayUnknownInput();
        testColorSpace(config, argv[1], false);
    }

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
