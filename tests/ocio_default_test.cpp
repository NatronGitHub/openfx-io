/*
 * ocio_default_test — the colorspaces, display and view of a new instance of the OCIO plug-ins (#720), with the
 * config of $OCIO, in a Natron-like host (kNatronOfxHostIsNatron, a param that the plug-in sets is reported to it) or,
 * with --not-natron, another host. ctest test-ocio-default-*.
 *
 * Version 2 of OCIOColorSpace, OCIOLookTransform and OCIODisplay gives its colorspaces the role scene_linear, as the
 * reference host's OCIO nodes do with every config (black-box runs of its OCIOColorSpace, OCIOLookTransform,
 * OCIODisplay, OCIOCDLTransform and OCIOFileTransform, 2026-12-19: the knobs are scene_linear, with the configs
 * natron, its cg config v3.0.0 and nuke-default, and with configs without scene_linear, where its nodes then fail).
 * Without scene_linear, the plug-ins take the config's default role, else its first colorspace, as when the OCIO
 * config file param loads a config that lacks the colorspace. Version 1, which Natron 2.5.0 shipped, keeps the role
 * reference: a 2.5.0 project, which didn't save a colorspace left at that default, loads as before with a config that
 * has that role (with one that lacks it, 2.5.0's default was the unresolved role name scene_linear or default; the
 * unresolved name reference is kept).
 *
 * The params (the colorspaces, OCIODisplay's Display and View) have no declared default, so that their names, which
 * depend on the config, are always saved (a host saves a param only if it differs from its default); the instance
 * fills them when it is created, and a reset (the empty default), by the user or by a plug-in, fills them again, as a
 * reset of the colorspace menu, whose default is the same colorspace. OCIODisplay 2's View is the display's default
 * view for the Input Colorspace (a.ocio has a viewing rule that makes it differ from the display's own, which
 * version 1 keeps). A saved value stays, in both versions. Each
 * new instance renders at its defaults: before, with a config without the role reference, OCIOLookTransform and
 * OCIODisplay failed, and OCIOColorSpace rendered an identity of an unknown colorspace.
 *
 * Modes (the config of $OCIO, tests/ocio_default/; the colorspace of a new version 2 instance):
 *   a: the roles scene_linear and reference name different colorspaces (as Natron's natron config): scene_linear
 *   b: no role reference and no role default (as the cg configs): scene_linear
 *   c1: no role scene_linear, a role default (Raw): Raw
 *   c2: no role scene_linear, reference or default: First, the first colorspace
 *   builtin: OCIO's built-in ocio://cg-config-v2.2.0_aces-v1.3_ocio-v2.4 (OpenColorIO 2.4 and later, else exit
 *     status 77, a ctest skip), without the role reference: scene_linear
 *
 * Usage: ocio_default_test <a | b | c1 | c2 | builtin> [--not-natron]
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <OpenColorIO/OpenColorIO.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace OCIO = OCIO_NAMESPACE;

namespace {

const int kW = 2;
const int kH = 2;

// the params (GenericOCIO.h, OCIO/OCIODisplay.cpp)
const char* const kInputSpace = "ocioInputSpace";
const char* const kOutputSpace = "ocioOutputSpace";
const char* const kInputSpaceChoice = "ocioInputSpaceIndex";
const char* const kOutputSpaceChoice = "ocioOutputSpaceIndex";
const char* const kDisplay = "display";
const char* const kView = "view";

const char* const kColorSpace = "fr.inria.openfx.OCIOColorSpace";
const char* const kLookTransform = "fr.inria.openfx.OCIOLookTransform";
const char* const kDisplayPlugin = "fr.inria.openfx.OCIODisplay";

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

// the declared default of the string param name (kOfxParamPropDefault)
std::string
declaredDefault(Effect& ctx,
                const char* name)
{
    const char* v = "";
    pGetString(PH(param(ctx, name).props), kOfxParamPropDefault, 0, &v);

    return v;
}

// an instance of major version major of a plug-in, in the filter context, with its source and output images
struct Instance {
    OfxPlugin* p = nullptr; // (non-null: loaded, to be unloaded)
    bool created = false; // (to be destroyed)
    Effect describe, ctx, inst;
    std::string what;

    Instance(const char* id,
             int major)
        : what(std::string(id + std::strlen("fr.inria.openfx.")) + " " + std::to_string(major))
    {
        OfxPlugin* plugin = findPlugin(id, major);
        if (!plugin || (loadAndDescribe(plugin, describe, ctx, kOfxImageEffectContextFilter) != 0)) {
            check(false, "%s: load and describe", what.c_str());

            return;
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
    }

    // create the instance; then the plug-in's setValue() sends kOfxActionInstanceChanged, as in Natron
    bool create()
    {
        if (!p) {
            return false;
        }
        created = ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr));
        check(created, "%s: create instance", what.c_str());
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

    // the value of the string param name: what the plug-in set (or what the host restored), else "(unset: <default>)"
    std::string value(const char* name)
    {
        ParamRec& r = param(ctx, name);

        return (r.hasOv && !r.ov.s.empty()) ? r.ov.s[0] : ("(unset: " + declaredDefault(ctx, name) + ")");
    }

    // the user (or, with kOfxChangePluginEdited, a plug-in or a script) resets the string param name to its default
    void reset(const char* name,
               const char* reason)
    {
        setOverrideString(&ctx, name, declaredDefault(ctx, name));
        check(ok(instanceChanged(p, inst, name, reason)), "%s: reset %s (%s)", what.c_str(), name, reason);
    }

    // the user resets the choice param name to its default
    void resetChoice(const char* name)
    {
        int v = 0;
        pGetInt(PH(param(ctx, name).props), kOfxParamPropDefault, 0, &v);
        setOverrideInt(&ctx, name, v);
        check(ok(instanceChanged(p, inst, name, kOfxChangeUserEdited)), "%s: reset %s", what.c_str(), name);
    }

    bool renders()
    {
        PropSet a = makeRenderInArgs(1., kW, kH);

        return ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&a), nullptr));
    }
};

// the colorspace string params of a plug-in
std::vector<const char*>
colorspaceParams(const char* id)
{
    if (!std::strcmp(id, kDisplayPlugin)) {
        return { kInputSpace };
    }

    return { kInputSpace, kOutputSpace };
}

// the params that a new instance fills: the colorspaces, and OCIODisplay's Display and View
std::vector<const char*>
filledParams(const char* id)
{
    std::vector<const char*> params = colorspaceParams(id);
    if (!std::strcmp(id, kDisplayPlugin)) {
        params.push_back(kDisplay);
        params.push_back(kView);
    }

    return params;
}

// the menu of a colorspace string param
const char*
menuOf(const char* name)
{
    return !std::strcmp(name, kInputSpace) ? kInputSpaceChoice : kOutputSpaceChoice;
}

// the colorspace of a name in config (a role is its colorspace), or the name
std::string
colorspaceOf(const OCIO::ConstConfigRcPtr& config,
             const std::string& name)
{
    const OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(name.c_str());

    return cs ? std::string(cs->getName()) : name;
}

// the value of each param that a new instance of major version major of plug-in id gets, by name: the colorspace of
// version 2 (or the role reference), the config's default display, and its default view: for version 2, that of the
// display for the Input Colorspace (the viewing rules), for version 1, the display's own
std::string
expectedValue(const char* name,
              int major,
              const std::string& colorspace,
              const OCIO::ConstConfigRcPtr& config)
{
    const std::string display = config->getDefaultDisplay();
    if (!std::strcmp(name, kDisplay)) {
        return display;
    }
    if (!std::strcmp(name, kView)) {
        return (major >= 2) ? std::string(config->getDefaultView(display.c_str(), colorspaceOf(config, colorspace).c_str()))
                            : std::string(config->getDefaultView(display.c_str()));
    }

    return (major >= 2) ? colorspace : std::string("reference");
}

// a new instance of major version major of plug-in id: the params have no declared default; the instance gets the
// values of expectedValue() (version 1: as a 2.5.0 project that didn't save them, the params being unset in both
// cases), renders (version 2), and gets them again after a reset of the string param by the user or by a plug-in
// (kOfxChangePluginEdited, e.g. a script), or of the colorspace menu (the same colorspace)
void
testNewInstance(const char* id,
                int major,
                const std::string& colorspace,
                const OCIO::ConstConfigRcPtr& config)
{
    Instance in(id, major);
    const std::vector<const char*> params = filledParams(id);
    if (!in.p) {
        return;
    }
    for (const char* name : params) {
        check(declaredDefault(in.ctx, name).empty(), "%s: %s has no default (got \"%s\"), so that it is always saved", in.what.c_str(), name,
              declaredDefault(in.ctx, name).c_str());
    }
    if (!in.create()) {
        return;
    }
    auto expected = [&](const char* name) { return expectedValue(name, major, colorspace, config); };
    for (const char* name : params) {
        check(in.value(name) == expected(name), "%s: a new instance's %s (also that of a project that didn't save it) is %s (got %s)",
              in.what.c_str(), name, expected(name).c_str(), in.value(name).c_str());
    }
    if (major < 2) {
        return;
    }
    check(in.renders(), "%s: a new instance renders", in.what.c_str());
    for (const char* reason : { kOfxChangeUserEdited, kOfxChangePluginEdited }) {
        for (const char* name : params) {
            in.reset(name, reason);
            check(in.value(name) == expected(name), "%s: %s reset to its default (%s) is %s (got %s)", in.what.c_str(), name, reason,
                  expected(name).c_str(), in.value(name).c_str());
        }
    }
    for (const char* name : colorspaceParams(id)) {
        // (the user resets the menu, which shows the colorspace in a Natron-like host and in the other hosts, whose
        // menu is that of $OCIO: the menu's entry is a colorspace's name, which the string param gets canonicalized)
        in.resetChoice(menuOf(name));
        check(colorspaceOf(config, in.value(name)) == colorspaceOf(config, expected(name)), "%s: the menu of %s reset to its default is %s (got %s)",
              in.what.c_str(), name, colorspaceOf(config, expected(name)).c_str(), in.value(name).c_str());
    }
}

// an instance of major version major of plug-in id whose params were saved: they stay
void
testSaved(const char* id,
          int major,
          const OCIO::ConstConfigRcPtr& config)
{
    Instance in(id, major);
    if (!in.p) {
        return;
    }
    const std::string display = config->getDefaultDisplay();
    auto saved = [&](const char* name) {
        return !std::strcmp(name, kDisplay) ? display : std::string("Raw"); // (Raw: a colorspace, and a view of display)
    };
    for (const char* name : filledParams(id)) {
        setOverrideString(&in.ctx, name, saved(name));
    }
    if (!in.create()) {
        return;
    }
    for (const char* name : filledParams(id)) {
        check(in.value(name) == saved(name), "%s: a saved %s stays, %s (got %s)", in.what.c_str(), name, saved(name).c_str(), in.value(name).c_str());
    }
}

} // namespace

int
main(int argc,
     char** argv)
{
    const std::string mode = (argc >= 2) ? argv[1] : "";
    const bool notNatron = (argc == 3) && (std::string(argv[2]) == "--not-natron");
    const char* colorspace = (mode == "c1") ? "Raw" : ((mode == "c2") ? "First" : "scene_linear");
    if (!((mode == "a") || (mode == "b") || (mode == "c1") || (mode == "c2") || (mode == "builtin")) || ((argc == 3) && !notNatron) || (argc > 3)
        || !std::getenv("OCIO")) {
        std::printf("FAIL: usage: ocio_default_test <a | b | c1 | c2 | builtin> [--not-natron], with $OCIO set (see tests/CMakeLists.txt)\n");

        return 1;
    }
    OCIO::ConstConfigRcPtr config;
    try {
        config = OCIO::Config::CreateFromEnv();
    } catch (const OCIO::Exception& e) {
        if (mode == "builtin") {
            std::printf("SKIP: the built-in config of $OCIO (OpenColorIO 2.4 and later): %s\n", e.what());

            return 77;
        }
        std::printf("FAIL: the config of $OCIO: %s\n", e.what());

        return 1;
    }
    initHost();
    gInstanceChangedOnSetValue = 1;
    if (!notNatron) {
        pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, 1);
    }
    if (mode == "a") {
        // (a.ocio's viewing rule: the default view for scene_linear is not the display's, so that version 2's differs)
        check(std::string(config->getDefaultView("Disp", "SceneLin")) != config->getDefaultView("Disp"),
              "a.ocio: the default view for SceneLin (the viewing rules) is not the display's");
    }
    for (const char* id : { kColorSpace, kLookTransform, kDisplayPlugin }) {
        for (int major : { 2, 1 }) {
            testNewInstance(id, major, colorspace, config);
            testSaved(id, major, config);
        }
    }

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
