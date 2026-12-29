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
 *   d: scene_linear and a role default, no role reference: scene_linear (version 1: reference, whose menu's default
 *     entry is then the role default, Raw, as for an unknown name, not the first colorspace); and OCIOLookTransform's
 *     Look (testLook())
 *
 * The readers and writers (ReadPFM, WritePFM: their colorspaces of a new instance, scene_linear, are recorded in secret
 * params; no declared default either, so that the colorspaces are always saved; as before, no fallback), and with
 * mode a, the node's own OCIO config file (c1.ocio): the default entry of a colorspace menu comes from it, not from
 * $OCIO (#783).
 *
 * With mode a, the lookup of the usual names (sRGB, Rec709, KodakLog, AdobeRGB) that the readers and writers use for
 * their defaults and the colorspaces of files, OFX::IO::GenericOCIO::colorspaceNameInConfig(), in natron_names.ocio, which has
 * the names of Natron 2.6's natron config (testUsualNames()).
 *
 *   nonascii: a.ocio, copied into a folder whose name is not ASCII ("ocio é日本"), which $OCIO then names (on
 *     Windows, in the wide environment): the default of the OCIO config file param is that file, in UTF-8, and the
 *     plug-ins load it (they read $OCIO as OpenColorIO does; on Windows, getenv() gives it in the ANSI code page):
 *     scene_linear
 *
 * Usage: ocio_default_test <a | b | c1 | c2 | d | builtin | nonascii> [--not-natron]
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include "GenericOCIO.h"
#include "ofxsFileOpen.h"

#include <OpenColorIO/OpenColorIO.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>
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

const char* const kInputSpaceNew = "ocioInputSpaceNew";
const char* const kOutputSpaceNew = "ocioOutputSpaceNew";
const char* const kConfigFile = "ocioConfigFile";
const char* const kLook = "look";
const char* const kLookChoice = "lookChoice";
const char* const kSingleLook = "singleLook";
const char* const kLookAppend = "append";

const char* const kColorSpace = "fr.inria.openfx.OCIOColorSpace";
const char* const kLookTransform = "fr.inria.openfx.OCIOLookTransform";
const char* const kDisplayPlugin = "fr.inria.openfx.OCIODisplay";
const char* const kReadPFM = "fr.inria.openfx.ReadPFM";
const char* const kWritePFM = "fr.inria.openfx.WritePFM";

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

// an int property of the param name (e.g. the default of a choice param, which the instance may set)
int
intProp(Effect& ctx,
        const char* name,
        const char* prop)
{
    int v = -1;
    pGetInt(PH(param(ctx, name).props), prop, 0, &v);

    return v;
}

// an instance of major version major of a plug-in, in the filter context, with its source and output images
struct Instance {
    OfxPlugin* p = nullptr; // (non-null: loaded, to be unloaded)
    bool created = false; // (to be destroyed)
    Effect describe, ctx, inst;
    std::string what;

    Instance(const char* id,
             int major,
             const char* context = kOfxImageEffectContextFilter)
        : what(std::string(id + std::strlen("fr.inria.openfx.")) + " " + std::to_string(major))
    {
        OfxPlugin* plugin = findPlugin(id, major);
        if (!plugin || (loadAndDescribe(plugin, describe, ctx, context) != 0)) {
            check(false, "%s: load and describe", what.c_str());

            return;
        }
        p = plugin;
        inst.delegate = &ctx;
        setInstanceProps(inst, kW, kH, 1, context);
        for (const char* name : { kOfxImageEffectSimpleSourceClipName, kOfxImageEffectOutputClipName }) {
            // (a reader has no source clip)
            auto it = ctx.clips.find(name);
            if ((it != ctx.clips.end()) && it->second) {
                it->second->connected = true;
                setupClipImage(it->second, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
            }
        }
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

// the colorspace of the default entry of a colorspace menu, whose string param gets name: that of name; if the config
// doesn't have it (version 1's reference, or a reader's or writer's colorspace, which have no fallback), the one that
// an unknown name gets, the config's default role, else its first colorspace (#783: before, the first colorspace)
std::string
menuColorspace(const OCIO::ConstConfigRcPtr& config,
               const std::string& name)
{
    if (config->getColorSpace(name.c_str())) {
        return colorspaceOf(config, name);
    }
    const OCIO::ConstColorSpaceRcPtr def = config->getColorSpace("default");

    return def ? std::string(def->getName()) : std::string(config->getColorSpaceNameByIndex(0));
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
    if (major >= 2) {
        check(in.renders(), "%s: a new instance renders", in.what.c_str());
    }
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
        check(colorspaceOf(config, in.value(name)) == menuColorspace(config, expected(name)), "%s: the menu of %s reset to its default is %s (got %s)",
              in.what.c_str(), name, menuColorspace(config, expected(name)).c_str(), in.value(name).c_str());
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

// A reader or a writer (ReadPFM, WritePFM, #783): its colorspace params have no declared default either; the
// colorspaces of a new instance (both scene_linear, a role, here) are recorded in secret params that are not saved; a
// new instance gets them in its config, as the declared default that they replace (also without the role: no
// fallback, as before), a reset gets them again, a reset of a menu gives the colorspace of menuColorspace(), and saved
// colorspaces stay.
void
testReaderWriter(const char* id,
                 const char* context,
                 const OCIO::ConstConfigRcPtr& config)
{
    const std::string expected = "scene_linear";
    {
        Instance in(id, 1, context);
        if (!in.p) {
            return;
        }
        for (const char* name : { kInputSpace, kOutputSpace }) {
            check(declaredDefault(in.ctx, name).empty(), "%s: %s has no default (got \"%s\")", in.what.c_str(), name, declaredDefault(in.ctx, name).c_str());
        }
        for (const char* name : { kInputSpaceNew, kOutputSpaceNew }) {
            check(declaredDefault(in.ctx, name) == expected, "%s: %s records %s (got \"%s\")", in.what.c_str(), name, expected.c_str(), declaredDefault(in.ctx, name).c_str());
            check(intProp(in.ctx, name, kOfxParamPropPersistant) == 0, "%s: %s is not saved", in.what.c_str(), name);
            check(intProp(in.ctx, name, kOfxParamPropSecret) == 1, "%s: %s is secret", in.what.c_str(), name);
        }
        if (!in.create()) {
            return;
        }
        for (const char* name : { kInputSpace, kOutputSpace }) {
            check(in.value(name) == expected, "%s: a new instance's %s (also that of a project that didn't save it) is %s (got %s)", in.what.c_str(), name,
                  expected.c_str(), in.value(name).c_str());
            for (const char* reason : { kOfxChangeUserEdited, kOfxChangePluginEdited }) {
                in.reset(name, reason);
                check(in.value(name) == expected, "%s: %s reset to its default (%s) is %s (got %s)", in.what.c_str(), name, reason, expected.c_str(),
                      in.value(name).c_str());
            }
            in.resetChoice(menuOf(name));
            check(colorspaceOf(config, in.value(name)) == menuColorspace(config, expected), "%s: the menu of %s reset to its default is %s (got %s)",
                  in.what.c_str(), name, menuColorspace(config, expected).c_str(), in.value(name).c_str());
        }
    }
    {
        Instance in(id, 1, context);
        for (const char* name : { kInputSpace, kOutputSpace }) {
            setOverrideString(&in.ctx, name, "Raw");
        }
        if (!in.create()) {
            return;
        }
        for (const char* name : { kInputSpace, kOutputSpace }) {
            check(in.value(name) == "Raw", "%s: a saved %s stays, Raw (got %s)", in.what.c_str(), name, in.value(name).c_str());
        }
    }
}

// The node's own OCIO Config File (#783): the default entry of a colorspace menu is the colorspace of a new instance
// in that config (before, in the config of $OCIO), in a Natron-like host, which rebuilds the menus. With $OCIO a.ocio
// and the config file c1.ocio, which has no scene_linear: OCIOColorSpace 2 gets c1's default role, "default" (Raw),
// under the name that a menu edit gives it.
void
testNodeConfig(const std::string& nodeConfig)
{
    Instance in(kColorSpace, 2);
    if (!in.p) {
        return;
    }
    setOverrideString(&in.ctx, kConfigFile, nodeConfig);
    if (!in.create()) {
        return;
    }
    OCIO::ConstConfigRcPtr config;
    try {
        config = OCIO::Config::CreateFromFile(nodeConfig.c_str());
    } catch (const OCIO::Exception& e) {
        check(false, "the config %s: %s", nodeConfig.c_str(), e.what());

        return;
    }
    const int raw = config->getIndexForColorSpace("Raw");
    for (const char* name : colorspaceParams(kColorSpace)) {
        check(in.value(name) == "default", "%s with its own config: %s is default (got %s)", in.what.c_str(), name, in.value(name).c_str());
        check(intProp(in.ctx, menuOf(name), kOfxParamPropDefault) == raw, "%s with its own config: the default entry of the menu of %s is Raw, %d (got %d)",
              in.what.c_str(), name, raw, intProp(in.ctx, menuOf(name), kOfxParamPropDefault));
        setOverrideString(&in.ctx, name, "First");
        check(ok(instanceChanged(in.p, in.inst, name, kOfxChangeUserEdited)), "%s: set %s", in.what.c_str(), name);
        in.resetChoice(menuOf(name));
        check(in.value(name) == "default", "%s with its own config: the menu of %s reset to its default is default (got %s)", in.what.c_str(), name,
              in.value(name).c_str());
    }
}

// the red value of the output of an instance that renders a source of 1
float
renderedRed(Instance& in)
{
    Clip* src = in.ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = in.ctx.clips[kOfxImageEffectOutputClipName];
    for (size_t i = 0; i + sizeof(float) <= src->buffer.size(); i += sizeof(float)) {
        const float one = 1.f;
        std::memcpy(src->buffer.data() + i, &one, sizeof(float));
    }
    if (!in.renders()) {
        return -1.f;
    }
    float r = -1.f;
    std::memcpy(&r, dst->buffer.data(), sizeof(float));

    return r;
}

// OFX::IO::GenericOCIO::colorspaceNameInConfig(), the lookup of the usual names that the readers and writers use for their
// defaults and the colorspaces of files, in natron_names.ocio, which has the names of Natron 2.6's natron config: the
// usual names give those (before, colorSpaceName() had no "Rec 709 Curve", "Cineon Log Curve" or "AdobeRGB D65
// Compatible Space"); a colorspace is returned under the name that a menu edit and a new node's default save
// (newColorspaceName()): its own name for an alias, or its role's name for a role's colorspace (Linear, an alias of
// the scene_linear colorspace, is scene_linear; KodakLog, Cineon Log Curve, is compositing_log); an unknown name stays.
// In a config where "sRGB" is an alias of "sRGB D65" (as in natron/config.ocio of OpenColorIO-Configs Natron-v2.6_r2,
// whose sRGB D65 has the aliases sRGB and sRGBf; natron_names.ocio leaves them out, to check the pick), "sRGB" gives
// "sRGB D65", the name that a new reader starts with: before, the alias stayed, so that picking a file changed the
// saved name of the same colorspace.
void
testUsualNames(const std::string& path)
{
    OCIO::ConstConfigRcPtr config;
    try {
        config = OCIO::Config::CreateFromFile(path.c_str());
    } catch (const OCIO::Exception& e) {
        check(false, "the config %s: %s", path.c_str(), e.what());

        return;
    }
    const struct {
        const char* name;
        const char* expected;
    } cases[] = {
        { "sRGB", "sRGB D65" },
        { "srgb", "sRGB D65" },
        { "Rec709", "Rec 709 Curve" },
        { "rec709", "Rec 709 Curve" },
        { "KodakLog", "compositing_log" }, // (Cineon Log Curve, the colorspace of the compositing_log role)
        { "Cineon Log Curve", "compositing_log" },
        { "AdobeRGB", "AdobeRGB D65 Compatible Space" },
        { "Linear", "scene_linear" }, // (an alias of the scene_linear colorspace)
        { "Linear sRGB / REC.709 D65", "scene_linear" }, // (the scene_linear colorspace)
        { "sRGB D65", "sRGB D65" },
        { "scene_linear", "scene_linear" }, // (a role)
        { "NoSuchSpace", "NoSuchSpace" },
        { "", "" },
    };
    for (const auto& c : cases) {
        const std::string got = OFX::IO::GenericOCIO::colorspaceNameInConfig(config, c.name);
        check(got == c.expected, "natron_names.ocio: the usual name \"%s\" is \"%s\" (got \"%s\")", c.name, c.expected, got.c_str());
    }
    check(OFX::IO::GenericOCIO::colorspaceNameInConfig(OCIO::ConstConfigRcPtr(), "sRGB") == "sRGB", "without a config, the usual name sRGB stays");
    // "sRGB" an alias of "sRGB D65"
    {
        std::istringstream text("ocio_profile_version: 2\n"
                                "roles:\n"
                                "  scene_linear: Linear\n"
                                "  default: Linear\n"
                                "colorspaces:\n"
                                "  - !<ColorSpace>\n"
                                "    name: Linear\n"
                                "  - !<ColorSpace>\n"
                                "    name: sRGB D65\n"
                                "    aliases: [sRGB]\n"
                                "    to_scene_reference: !<MatrixTransform> {matrix: [0.5, 0, 0, 0, 0, 0.5, 0, 0, 0, 0, 0.5, 0, 0, 0, 0, 1]}\n");
        OCIO::ConstConfigRcPtr aliased;
        try {
            aliased = OCIO::Config::CreateFromStream(text);
        } catch (const OCIO::Exception& e) {
            check(false, "the config with the alias sRGB: %s", e.what());
        }
        if (aliased) {
            for (const char* name : { "sRGB", "srgb", "sRGB D65" }) {
                const std::string got = OFX::IO::GenericOCIO::colorspaceNameInConfig(aliased, name);
                check(got == "sRGB D65", "sRGB an alias of sRGB D65: \"%s\" is \"sRGB D65\", the name a menu edit saves (got \"%s\")", name, got.c_str());
            }
        }
    }
    check(OFX::IO::GenericOCIO::colorspaceNameInConfig(config, nullptr).empty(), "a null name gives an empty string");
    // the exact name first: in a config whose colorspaces "Linear" and "KodakLog" are not those of the usual picks
    // (scene_linear's, and the Cineon curve), a file's Linear or KodakLog gives the config's own colorspace of that
    // name. (The colorspace of a new instance maps the usual names first, OCIONewColorspace::name in GenericOCIO.h:
    // "linear" gives scene_linear there; no plug-in declares Linear or KodakLog as the colorspace of a new instance.)
    {
        std::istringstream text("ocio_profile_version: 2\n"
                                "roles:\n"
                                "  scene_linear: lin\n"
                                "  default: lin\n"
                                "  compositing_log: Cineon\n"
                                "colorspaces:\n"
                                "  - !<ColorSpace>\n"
                                "    name: lin\n"
                                "  - !<ColorSpace>\n"
                                "    name: Linear\n"
                                "    to_scene_reference: !<MatrixTransform> {matrix: [0.5, 0, 0, 0, 0, 0.5, 0, 0, 0, 0, 0.5, 0, 0, 0, 0, 1]}\n"
                                "  - !<ColorSpace>\n"
                                "    name: Cineon\n"
                                "    to_scene_reference: !<MatrixTransform> {matrix: [0.25, 0, 0, 0, 0, 0.25, 0, 0, 0, 0, 0.25, 0, 0, 0, 0, 1]}\n"
                                "  - !<ColorSpace>\n"
                                "    name: KodakLog\n"
                                "    to_scene_reference: !<MatrixTransform> {matrix: [0.75, 0, 0, 0, 0, 0.75, 0, 0, 0, 0, 0.75, 0, 0, 0, 0, 1]}\n");
        OCIO::ConstConfigRcPtr own;
        try {
            own = OCIO::Config::CreateFromStream(text);
        } catch (const OCIO::Exception& e) {
            check(false, "the config with its own Linear and KodakLog: %s", e.what());
        }
        if (own) {
            const struct {
                const char* name;
                const char* expected;
            } ownCases[] = {
                { "Linear", "Linear" },
                { "linear", "Linear" }, // (OCIO's names are case-insensitive)
                { "KodakLog", "KodakLog" },
                { "scene_linear", "scene_linear" },
            };
            for (const auto& c : ownCases) {
                const std::string got = OFX::IO::GenericOCIO::colorspaceNameInConfig(own, c.name);
                check(got == c.expected, "a config with its own Linear and KodakLog: \"%s\" is its colorspace \"%s\" (got \"%s\")", c.name, c.expected,
                      got.c_str());
            }
        }
    }
}

// OCIOLookTransform's Look (#783, with d.ocio, whose looks are Half and Same): a string param without a declared
// default, which a new instance fills with the first look, so that it is always saved; its menu is saved only by
// version 1 (by index, as Natron 2.5.0 did): a version 1 project without the string param gets the look of its index.
// A reset of the string param gives the first look again, the menu sets it, a saved look stays, and the render applies
// it. Single Look's default no longer depends on $OCIO (checked).
void
testLook()
{
    for (int major : { 2, 1 }) {
        {
            Instance in(kLookTransform, major);
            if (!in.p) {
                return;
            }
            check(declaredDefault(in.ctx, kLook).empty(), "%s: %s has no default", in.what.c_str(), kLook);
            check(intProp(in.ctx, kLookChoice, kOfxParamPropPersistant) == ((major < 2) ? 1 : 0), "%s: %s is saved only by version 1", in.what.c_str(),
                  kLookChoice);
            check(intProp(in.ctx, kSingleLook, kOfxParamPropDefault) == 1, "%s: %s defaults to checked", in.what.c_str(), kSingleLook);
            if (!in.create()) {
                return;
            }
            check(in.value(kLook) == "Half", "%s: a new instance's look is the first one, Half (got %s)", in.what.c_str(), in.value(kLook).c_str());
            if (major >= 2) {
                const float r = renderedRed(in);
                check(std::fabs(r - 0.5f) < 1e-5f, "%s: renders Half (0.5, got %g)", in.what.c_str(), r);
            }
            setOverrideInt(&in.ctx, kLookChoice, 1);
            check(ok(instanceChanged(in.p, in.inst, kLookChoice, kOfxChangeUserEdited)), "%s: choose a look", in.what.c_str());
            check(in.value(kLook) == "Same", "%s: the menu sets the look, Same (got %s)", in.what.c_str(), in.value(kLook).c_str());
            if (major >= 2) {
                const float r = renderedRed(in);
                check(std::fabs(r - 1.f) < 1e-5f, "%s: renders Same (1, got %g)", in.what.c_str(), r);
            }
            for (const char* reason : { kOfxChangeUserEdited, kOfxChangePluginEdited }) {
                in.reset(kLook, reason);
                check(in.value(kLook) == "Half", "%s: the look reset to its default (%s) is Half (got %s)", in.what.c_str(), reason, in.value(kLook).c_str());
            }
        }
        {
            // a saved look stays, and the menu shows it
            Instance in(kLookTransform, major);
            setOverrideString(&in.ctx, kLook, "Same");
            if (!in.create()) {
                return;
            }
            check(in.value(kLook) == "Same", "%s: a saved look stays, Same (got %s)", in.what.c_str(), in.value(kLook).c_str());
            const ParamRec& r = param(in.ctx, kLookChoice);
            check(r.hasOv && !r.ov.i.empty() && (r.ov.i[0] == 1), "%s: the menu shows the saved look", in.what.c_str());
        }
    }
    {
        // a version 1 project saved by Natron 2.5.0: no Look string param, the menu's index
        Instance in(kLookTransform, 1);
        setOverrideInt(&in.ctx, kLookChoice, 1);
        if (!in.create()) {
            return;
        }
        check(in.value(kLook) == "Same", "%s: a 2.5.0 project's look is that of its saved index, Same (got %s)", in.what.c_str(), in.value(kLook).c_str());
    }
    {
        // a version 1 project whose menu has an expression (restored after the instance is created, as Natron does;
        // Natron reports it as keys): the render follows the menu's index at time, as version 1 did
        Instance in(kLookTransform, 1);
        setOverrideInt(&in.ctx, kLookChoice, 0);
        for (const char* name : { kInputSpace, kOutputSpace }) {
            setOverrideString(&in.ctx, name, "SceneLin"); // (version 1's new reference: d.ocio has no such role)
        }
        if (!in.create()) {
            return;
        }
        ParamRec& menu = param(in.ctx, kLookChoice);
        menu.numKeys = 2;
        menu.numberAtTime = [](double) { return 1.; };
        const float r = renderedRed(in);
        check(std::fabs(r - 1.f) < 1e-5f, "%s: a menu with an expression renders the look of its index, Same (1, got %g; error \"%s\")", in.what.c_str(), r,
              persistentError().c_str());
    }
    {
        // a version 1 project whose saved index is past the config's looks: the render fails, as version 1 did
        Instance in(kLookTransform, 1);
        setOverrideInt(&in.ctx, kLookChoice, 5);
        if (!in.create()) {
            return;
        }
        check(!in.renders(), "%s: a saved index past the looks fails the render", in.what.c_str());
        check(persistentError().find("No OCIO look is selected") != std::string::npos, "%s: the error of an empty look (\"%s\")", in.what.c_str(),
              persistentError().c_str());
    }
}

// In Natron, an instance created with a config file that doesn't load has the Look menu, Append and Single Look
// hidden; once a config file that loads is set, they are shown.
void
testLookConfigLoads(const std::string& config)
{
    Instance in(kLookTransform, 2);
    if (!in.p) {
        return;
    }
    setOverrideString(&in.ctx, kConfigFile, config + ".nosuch");
    if (!in.create()) {
        return;
    }
    auto secret = [&](const char* name) { return intProp(in.ctx, name, kOfxParamPropSecret) == 1; };
    check(secret(kLookChoice) && secret(kLookAppend) && secret(kSingleLook), "%s: without a config, the menu, Append and Single Look are hidden",
          in.what.c_str());
    setOverrideString(&in.ctx, kConfigFile, config);
    check(ok(instanceChanged(in.p, in.inst, kConfigFile, kOfxChangeUserEdited)), "%s: set a config file that loads", in.what.c_str());
    check(!secret(kLookChoice) && !secret(kLookAppend) && !secret(kSingleLook), "%s: with a config that loads, the menu, Append and Single Look are shown",
          in.what.c_str());
    check(in.value(kLook) == "Half", "%s: the look of the config that loads is its first one, Half (got %s)", in.what.c_str(), in.value(kLook).c_str());
}

// In Natron, the Look menu is rebuilt with the looks of the new config on any change of the config file, by the user
// or by a plug-in or a script (kOfxChangePluginEdited, as Natron reports a project script's change): to otherConfig,
// which has no look, and back to config, which has two (Half, Same).
void
testLookMenuRebuilt(const std::string& config,
                    const std::string& otherConfig)
{
    for (const char* reason : { kOfxChangeUserEdited, kOfxChangePluginEdited }) {
        Instance in(kLookTransform, 2);
        if (!in.p || !in.create()) {
            return;
        }
        auto options = [&]() {
            int n = -1;
            pGetDimension(PH(in.ctx.params[kLookChoice].props), kOfxParamPropChoiceOption, &n);

            return n;
        };
        check(options() == 2, "%s: the Look menu has the two looks of the config (got %d)", in.what.c_str(), options());
        setOverrideString(&in.ctx, kConfigFile, otherConfig);
        check(ok(instanceChanged(in.p, in.inst, kConfigFile, reason)), "%s: set a config file without looks (%s)", in.what.c_str(), reason);
        check(options() == 0, "%s: the Look menu of a config without looks is empty (%s, got %d options)", in.what.c_str(), reason, options());
        setOverrideString(&in.ctx, kConfigFile, config);
        check(ok(instanceChanged(in.p, in.inst, kConfigFile, reason)), "%s: back to the config (%s)", in.what.c_str(), reason);
        check(options() == 2, "%s: the Look menu has the two looks again (%s, got %d)", in.what.c_str(), reason, options());
    }
}

// In a host that is not Natron, whose Look menu keeps the looks of $OCIO: with another config file, the menu, Append
// and Single Look are hidden (and Single Look checked); back to the config of $OCIO, they are shown again.
void
testLookNotNatron(const std::string& otherConfig)
{
    Instance in(kLookTransform, 2);
    if (!in.p || !in.create()) {
        return;
    }
    auto secret = [&](const char* name) { return intProp(in.ctx, name, kOfxParamPropSecret) == 1; };
    setOverrideString(&in.ctx, kConfigFile, otherConfig);
    check(ok(instanceChanged(in.p, in.inst, kConfigFile, kOfxChangeUserEdited)), "%s: set another config file", in.what.c_str());
    check(secret(kLookChoice) && secret(kLookAppend) && secret(kSingleLook), "%s: with another config file, the menu, Append and Single Look are hidden",
          in.what.c_str());
    setOverrideString(&in.ctx, kConfigFile, std::getenv("OCIO"));
    check(ok(instanceChanged(in.p, in.inst, kConfigFile, kOfxChangeUserEdited)), "%s: back to the config of $OCIO", in.what.c_str());
    check(!secret(kLookChoice) && !secret(kLookAppend) && !secret(kSingleLook), "%s: back to the config of $OCIO, the menu, Append and Single Look are shown",
          in.what.c_str());
}

} // namespace

// a folder removed, with what it contains, when this is destroyed
struct ScratchDir {
    ScratchDir() = default;
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    ~ScratchDir()
    {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }

    std::filesystem::path path;
};

// mode nonascii: copies the config of $OCIO into a folder whose name is not ASCII, in a new folder of the temporary
// directory, *scratch, and sets $OCIO to the copy (on Windows, in the wide environment). Returns the copy's path in UTF-8,
// "" if it fails.
static std::string
setOcioInNonAsciiFolder(ScratchDir* scratch)
{
    const std::string name = "ocio \xc3\xa9\xe6\x97\xa5\xe6\x9c\xac"; // "ocio é日本" (not a u8 literal: char8_t in C++20)
#ifdef _WIN32
    const std::filesystem::path from(_wgetenv(L"OCIO"));
    const std::filesystem::path folder(OFX::utf8_to_utf16(name));
#else
    const std::filesystem::path from(std::getenv("OCIO"));
    const std::filesystem::path folder(name);
#endif
    std::error_code ec;
    std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
    if (!ec) {
        dir /= "ocio_default_test." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        if (!std::filesystem::create_directory(dir, ec) || ec) {
            std::printf("FAIL: cannot create a new folder in the temporary directory\n");

            return std::string();
        }
        scratch->path = dir;
        std::filesystem::create_directory(dir / folder, ec);
    }
    const std::filesystem::path to = dir / folder / "a.ocio";
    if (!ec) {
        std::filesystem::copy_file(from, to, ec);
    }
    if (ec) {
        std::printf("FAIL: copy the config of $OCIO into a folder whose name is not ASCII: %s\n", ec.message().c_str());

        return std::string();
    }
#ifdef _WIN32
    const std::string file = OFX::utf16_to_utf8(to.wstring());
    const bool set = (_wputenv_s(L"OCIO", to.c_str()) == 0);
#else
    const std::string file = to.string();
    const bool set = (setenv("OCIO", file.c_str(), 1) == 0);
#endif
    if (!set) {
        std::printf("FAIL: set $OCIO to %s\n", file.c_str());

        return std::string();
    }

    return file;
}

int
main(int argc,
     char** argv)
{
    const std::string mode = (argc >= 2) ? argv[1] : "";
    const bool notNatron = (argc == 3) && (std::string(argv[2]) == "--not-natron");
    const char* colorspace = (mode == "c1") ? "default" : ((mode == "c2") ? "First" : "scene_linear");
    if (!((mode == "a") || (mode == "b") || (mode == "c1") || (mode == "c2") || (mode == "d") || (mode == "builtin") || (mode == "nonascii"))
        || ((argc == 3) && !notNatron) || (argc > 3) || !std::getenv("OCIO")) {
        std::printf("FAIL: usage: ocio_default_test <a | b | c1 | c2 | d | builtin | nonascii> [--not-natron], with $OCIO set (see "
                    "tests/CMakeLists.txt)\n");

        return 1;
    }
    static ScratchDir scratch; // (static: also removed by std::exit())
    std::string nonAsciiConfig;
    if (mode == "nonascii") {
        nonAsciiConfig = setOcioInNonAsciiFolder(&scratch);
        if (nonAsciiConfig.empty()) {
            return 1;
        }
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
    testReaderWriter(kReadPFM, kOfxImageEffectContextReader, config);
    testReaderWriter(kWritePFM, kOfxImageEffectContextWriter, config);
    if (mode == "nonascii") {
        Instance in(kColorSpace, 2);
        if (in.p) {
            check(declaredDefault(in.ctx, kConfigFile) == nonAsciiConfig, "%s: the default of %s is $OCIO, %s (got %s)", in.what.c_str(),
                  kConfigFile, nonAsciiConfig.c_str(), declaredDefault(in.ctx, kConfigFile).c_str());
        }
    }
    if ((mode == "a") && !notNatron) {
        // (c1.ocio, next to a.ocio)
        const std::string ocio = std::getenv("OCIO");
        testNodeConfig(ocio.substr(0, ocio.size() - std::strlen("a.ocio")) + "c1.ocio");
        testUsualNames(ocio.substr(0, ocio.size() - std::strlen("a.ocio")) + "natron_names.ocio");
    }
    if (mode == "d") {
        if (notNatron) {
            // (c1.ocio, next to d.ocio)
            const std::string ocio = std::getenv("OCIO");
            testLookNotNatron(ocio.substr(0, ocio.size() - std::strlen("d.ocio")) + "c1.ocio");
        } else {
            testLook();
            testLookConfigLoads(std::getenv("OCIO"));
            // (c1.ocio, next to d.ocio)
            const std::string ocio = std::getenv("OCIO");
            testLookMenuRebuilt(ocio, ocio.substr(0, ocio.size() - std::strlen("d.ocio")) + "c1.ocio");
        }
    }

    std::printf("Result: failures=%d\n", gFailures);
    std::printf(gFailures == 0 ? "PASS\n" : "FAIL\n");

    return gFailures == 0 ? 0 : 1;
}
