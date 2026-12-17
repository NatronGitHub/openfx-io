/*
 * ocio_static_params_test — the colorspace params of GenericOCIO (IOSupport/GenericOCIO.cpp) and the like don't
 * animate (#544), in OCIOColorSpace, OCIODisplay, OCIOLookTransform, ReadOIIO, WriteOIIO, ReadFFmpeg and WriteFFmpeg;
 * and OCIONamedTransform's named transform string param (its descriptor, and an expression that the plug-in doesn't
 * rewrite, on an edit of the string param or of its menu, nor fill when its value is empty and the user changes the
 * config file).
 *
 * The colorspace string params (ocioInputSpace, ocioOutputSpace) are rendered and saved; the choice params
 * (ocioInputSpaceIndex, ocioOutputSpaceIndex) are their menus, which are not saved. Checks:
 * - the descriptors: these params, the OCIO context variables, OCIODisplay's Display and View and OCIOLookTransform's
 *   Look and Look Combination have kOfxParamPropAnimates 0;
 * - a project saved when they animated: kOfxActionCreateInstance gives a param that has keys the value of its first
 *   key, and deletes its keys (best effort: a host that refuses paramDeleteAllKeys there keeps them), and doesn't
 *   change a param with an expression;
 * - the menus show the string params and edit them, Swap Colorspaces swaps them in one edit block, and the plug-ins
 *   never set a key.
 *
 * The plug-ins are linked directly and driven by the in-process host of ofx_test_host.h, whose parameter suite is
 * replaced here by one that animates string and choice params like Natron does (Engine/Knob*.cpp,
 * Engine/OfxParamInstance.cpp), and which declares kNatronOfxHostIsNatron:
 * - string and choice params have keys, and their value is held from a key to the next one (and before the first
 *   key, it is that of the first key); a string param is read at floor(time + 0.5) (OfxStringInstance::get());
 * - a param that doesn't animate keeps the keys of a project saved when it animated (Node::loadKnob() clones the
 *   saved curves, before kOfxActionCreateInstance), and follows them: its paramSetValue only sets its static value;
 * - a param with an expression reports two keys, at times 0 and 1, whatever its keys, and its value is that of the
 *   expression;
 * - a plug-in's change of a param calls kOfxActionInstanceChanged (kOfxChangePluginEdited) before the call returns,
 *   once the instance is created; paramDeleteAllKeys gives the param its value at the current time.
 * The colorspaces are those of swap.ocio, where xN is N times the reference (x1, the default): the image (0.25) is
 * rendered as 0.25 * N / M from xN to xM.
 *
 * Usage: ocio_static_params_test   (needs $OCIO=swap.ocio, see tests/CMakeLists.txt;
 *                                   OCIO_STATIC_NOT_NATRON=1: a host that is not Natron, which reads string params at
 *                                   the given time and has no OCIODisplay menus)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include "ofxsImageEffect.h" // OFX::getImageEffectHostDescription()

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace {

// from IOSupport/GenericOCIO.h, GenericReader.cpp, GenericWriter.cpp, OCIO/OCIODisplay.cpp, OCIO/OCIOLookTransform.cpp
const char* const kIS = "ocioInputSpace";
const char* const kIC = "ocioInputSpaceIndex";
const char* const kOS = "ocioOutputSpace";
const char* const kOC = "ocioOutputSpaceIndex";
const char* const kSwap = "ocioSwapColorspaces";
const char* const kConfigFile = "ocioConfigFile";
const char* const kKey1 = "key1"; // an OCIO context variable
const char* const kValue1 = "value1";
const char* const kInputSpaceSet = "ocioInputSpaceSet";
const char* const kOutputSpaceSet = "ocioOutputSpaceSet";
const char* const kGuessedParams = "ParamExistingInstance";
const char* const kFilename = "filename";
const char* const kDisplay = "display";
const char* const kDisplayChoice = "displayIndex";
const char* const kView = "view";
const char* const kViewChoice = "viewIndex";
const char* const kGain = "gain";
const char* const kLookChoice = "lookChoice";
const char* const kLookCombination = "lookCombination";
const char* const kNamedTransform = "namedTransform";
const char* const kNamedTransformChoice = "namedTransformIndex";

const int W = 4;
const int H = 2;
const double kInput = 0.25;

// ------------------------------------------------------------------ the Natron-like parameter suite
bool gStringAnimation = true; // kOfxParamHostPropSupportsStringAnimation
bool gRoundStringTime = true; // Natron reads a string param at floor(time + 0.5) (OfxStringInstance::get())
double gCurrentTime = 0.; // the time of the host's timeline

// the keys of a string or choice param (time -> value), and its expression, by param
struct Anim {
    std::map<double, std::string> s;
    std::map<double, int> i;
    std::function<std::string(double)> expr; // a string param's expression (optional)
    std::function<int(double)> iexpr; // a choice param's expression, or link (optional)
    size_t size() const { return s.size() + i.size(); }
};
std::map<ParamRec*, Anim> gAnim;

struct Plug {
    const char* id;
    const char* context;
    OfxPlugin* p = nullptr;
    Effect describe;
    Effect ctx;
};
Plug* gPlug = nullptr; // the plug-in of the instance
Effect* gInst = nullptr; // the instance, once created: the param suite then calls its instance changed action
int gCalls = 0; // the number of kOfxActionInstanceChanged calls
int gDepth = 0;
const int kMaxDepth = 16; // a deeper re-entry is a loop
bool gLoop = false;
int gKeysSet = 0; // keys set by the plug-in (none may be: the params don't animate)
int gDeleteAllKeys = 0; // the plug-in's paramDeleteAllKeys calls on a param that has keys
int gEditBlocks = 0; // the plug-in's edit blocks (paramEditBegin) ...
std::vector<std::string> gBlockParams; // ... and the params it set in the last one
bool gInBlock = false;

bool
isString(ParamRec* r)
{
    return r->type == kOfxParamTypeString;
}

bool
isChoice(ParamRec* r)
{
    return r->type == kOfxParamTypeChoice;
}

// a host that doesn't animate strings fails to give their keys
bool
hostAnimatesType(ParamRec* r)
{
    return !isString(r) || gStringAnimation;
}

template <typename T>
const T&
heldValue(const std::map<double, T>& keys,
          double t)
{
    typename std::map<double, T>::const_iterator it = keys.upper_bound(t);
    if (it == keys.begin()) {
        return it->second;
    }
    --it;

    return it->second;
}

std::string
stringAt(ParamRec* r,
         double t)
{
    const Anim& k = gAnim[r];
    if (k.expr) {
        return k.expr(t);
    }

    return k.s.empty() ? std::string(paramString(r)) : heldValue(k.s, t);
}

int
intAt(ParamRec* r,
      double t)
{
    const Anim& k = gAnim[r];
    if (k.iexpr) {
        return k.iexpr(t);
    }

    return k.i.empty() ? paramInt(r, 0) : heldValue(k.i, t);
}

void
setStatic(ParamRec* r,
          const std::string& s)
{
    r->hasOv = true;
    r->ov.s = { s };
}

void
setStatic(ParamRec* r,
          int v)
{
    r->hasOv = true;
    r->ov.i = { v };
}

// the key times that the host reports (0 and 1 for a param with an expression)
std::vector<double>
keyTimes(ParamRec* r)
{
    const Anim& k = gAnim[r];
    if (k.expr || k.iexpr) {
        return { 0., 1. };
    }
    std::vector<double> times;
    for (std::map<double, std::string>::const_iterator it = k.s.begin(); it != k.s.end(); ++it) {
        times.push_back(it->first);
    }
    for (std::map<double, int>::const_iterator it = k.i.begin(); it != k.i.end(); ++it) {
        times.push_back(it->first);
    }

    return times;
}

// kOfxActionInstanceChanged, as the host calls it (only once the instance is created)
void
instanceChanged(const char* name,
                const char* reason,
                double t)
{
    if (!gInst) {
        return;
    }
    if (gDepth >= kMaxDepth) {
        gLoop = true;

        return;
    }
    ++gCalls;
    ++gDepth;
    PropSet a;
    OfxPropertySetHandle ap = PH(&a);
    pSetString(ap, kOfxPropType, 0, kOfxTypeParameter);
    pSetString(ap, kOfxPropName, 0, name);
    pSetString(ap, kOfxPropChangeReason, 0, reason);
    pSetDouble(ap, kOfxPropTime, 0, t);
    double rs[2] = { 1., 1. };
    pSetDoubleN(ap, kOfxImageEffectPropRenderScale, 2, rs);
    OfxStatus st = gPlug->p->mainEntry(kOfxActionInstanceChanged, reinterpret_cast<OfxImageEffectHandle>(gInst), ap, nullptr);
    if (!ok(st)) {
        check(false, "instanceChanged(%s, %s, %g) returns %d", name, reason, t, st);
    }
    --gDepth;
}

// a copy of s that stays valid until 16 more calls (the plug-in copies the value of a string param at once)
const char*
keepString(const std::string& s)
{
    static std::string ring[16];
    static int n = 0;
    std::string& r = ring[n++ % 16];
    r = s;

    return r.c_str();
}

OfxStatus
aGetValueAtTime(OfxParamHandle ph,
                OfxTime time,
                ...)
{
    ParamRec* r = reinterpret_cast<ParamRec*>(ph);
    va_list ap;
    va_start(ap, time);
    OfxStatus s = kOfxStatOK;
    if (isString(r)) {
        *va_arg(ap, const char**) = keepString(stringAt(r, gRoundStringTime ? std::floor(time + 0.5) : time));
    } else if (isChoice(r)) {
        *va_arg(ap, int*) = intAt(r, time);
    } else {
        s = prmGetV(ph, ap);
    }
    va_end(ap);

    return s;
}

OfxStatus
aGetValue(OfxParamHandle ph,
          ...)
{
    ParamRec* r = reinterpret_cast<ParamRec*>(ph);
    va_list ap;
    va_start(ap, ph);
    OfxStatus s = kOfxStatOK;
    if (isString(r)) {
        *va_arg(ap, const char**) = keepString(stringAt(r, gCurrentTime));
    } else if (isChoice(r)) {
        *va_arg(ap, int*) = intAt(r, gCurrentTime);
    } else {
        s = prmGetV(ph, ap);
    }
    va_end(ap);

    return s;
}

// The plug-in sets a string or choice param: paramSetValue sets its static value (the params don't animate: no key at the current
// time, Knob<T>::setValue()); paramSetValueAtTime sets a key (Natron's Knob<T>::setValueAtTime() does, even if the
// param doesn't animate), which is counted (gKeysSet). Reported if it changed.
OfxStatus
aSet(ParamRec* r,
     bool atTime,
     double time,
     va_list ap)
{
    if (!isString(r) && !isChoice(r)) {
        return prmSetV(reinterpret_cast<OfxParamHandle>(r), ap);
    }
    Anim& k = gAnim[r];
    if (atTime) {
        ++gKeysSet;
        check(false, "the plug-in sets a key on %s at t=%g", r->name.c_str(), time);
    } else {
        time = gCurrentTime;
    }
    bool changed;
    if (isString(r)) {
        const char* c = va_arg(ap, const char*);
        const std::string v = c ? c : "";
        if (atTime) {
            k.s[time] = v;
            changed = true;
        } else {
            changed = (paramString(r) != v);
            setStatic(r, v);
        }
    } else {
        const int v = va_arg(ap, int);
        if (atTime) {
            k.i[time] = v;
            changed = true;
        } else {
            changed = (paramInt(r, 0) != v);
            setStatic(r, v);
        }
    }
    if (gInBlock) {
        gBlockParams.push_back(r->name);
    }
    if (changed) {
        instanceChanged(r->name.c_str(), kOfxChangePluginEdited, time);
    }

    return kOfxStatOK;
}

OfxStatus
aSetValue(OfxParamHandle ph,
          ...)
{
    va_list ap;
    va_start(ap, ph);
    OfxStatus s = aSet(reinterpret_cast<ParamRec*>(ph), false, 0., ap);
    va_end(ap);

    return s;
}

OfxStatus
aSetValueAtTime(OfxParamHandle ph,
                OfxTime time,
                ...)
{
    va_list ap;
    va_start(ap, time);
    OfxStatus s = aSet(reinterpret_cast<ParamRec*>(ph), true, time, ap);
    va_end(ap);

    return s;
}

OfxStatus
aGetNumKeys(OfxParamHandle ph,
            unsigned int* n)
{
    if (!hostAnimatesType(reinterpret_cast<ParamRec*>(ph))) {
        return kOfxStatErrUnsupported;
    }
    *n = (unsigned int)keyTimes(reinterpret_cast<ParamRec*>(ph)).size();

    return kOfxStatOK;
}

OfxStatus
aGetKeyTime(OfxParamHandle ph,
            unsigned int nth,
            OfxTime* time)
{
    if (!hostAnimatesType(reinterpret_cast<ParamRec*>(ph))) {
        return kOfxStatErrUnsupported;
    }
    const std::vector<double> times = keyTimes(reinterpret_cast<ParamRec*>(ph));
    if (nth >= times.size()) {
        return kOfxStatErrBadIndex;
    }
    *time = times[nth];

    return kOfxStatOK;
}

OfxStatus
aDeleteKey(OfxParamHandle ph,
           OfxTime)
{
    check(false, "the plug-in deletes a key of %s", reinterpret_cast<ParamRec*>(ph)->name.c_str());

    return kOfxStatOK;
}

// Natron's removeAnimation(): the param gets its value at the current time, and loses its keys
OfxStatus
aDeleteAllKeys(OfxParamHandle ph)
{
    ParamRec* r = reinterpret_cast<ParamRec*>(ph);
    Anim& k = gAnim[r];
    if (k.size() == 0) {
        return kOfxStatOK;
    }
    ++gDeleteAllKeys;
    if (isString(r)) {
        setStatic(r, stringAt(r, gCurrentTime));
    } else {
        setStatic(r, intAt(r, gCurrentTime));
    }
    k.s.clear();
    k.i.clear();
    instanceChanged(r->name.c_str(), kOfxChangeUserEdited, gCurrentTime);

    return kOfxStatOK;
}

OfxStatus
aEditBegin(OfxParamSetHandle,
           const char*)
{
    ++gEditBlocks;
    gInBlock = true;
    gBlockParams.clear();

    return kOfxStatOK;
}

OfxStatus
aEditEnd(OfxParamSetHandle)
{
    gInBlock = false;

    return kOfxStatOK;
}

void
installParamSuite()
{
    gParamSuite.paramGetValue = aGetValue;
    gParamSuite.paramGetValueAtTime = aGetValueAtTime;
    gParamSuite.paramSetValue = aSetValue;
    gParamSuite.paramSetValueAtTime = aSetValueAtTime;
    gParamSuite.paramGetNumKeys = aGetNumKeys;
    gParamSuite.paramGetKeyTime = aGetKeyTime;
    gParamSuite.paramDeleteKey = aDeleteKey;
    gParamSuite.paramDeleteAllKeys = aDeleteAllKeys;
    gParamSuite.paramEditBegin = aEditBegin;
    gParamSuite.paramEditEnd = aEditEnd;
}

// ------------------------------------------------------------------ the test session
ParamRec*
P(const char* name)
{
    std::map<std::string, ParamRec>::iterator it = gPlug->ctx.params.find(name);
    if (it == gPlug->ctx.params.end()) {
        std::printf("FAIL: no param %s in %s\n", name, gPlug->id);
        std::exit(1);
    }

    return &it->second;
}

// the scale N of a colorspace xN of swap.ocio (a role is x1), or 0
int
scaleOf(const std::string& name)
{
    if ((name == "x1") || (name == "scene_linear") || (name == "reference") || (name == "default") || (name == "data")) {
        return 1;
    }
    if ((name.size() == 2) && (name[0] == 'x') && (name[1] >= '1') && (name[1] <= '4')) {
        return name[1] - '0';
    }

    return 0;
}

// a colorspace param, as "=N" (no keys: for a string, its colorspace xN; for a menu, its entry N - 1, the menu being
// x1 x2 x3 x4), or "keys" if it has keys
std::string
anim(const char* name)
{
    ParamRec* r = P(name);
    if (gAnim[r].size() > 0) {
        return "keys";
    }

    return "=" + std::to_string(isString(r) ? scaleOf(paramString(r)) : paramInt(r, 0) + 1);
}

void
checkAnim(const char* name,
          const std::string& expected)
{
    const std::string got = anim(name);
    check(got == expected, "%s: %s (expected %s)", name, got.c_str(), expected.c_str());
}

// the string and choice params of both sides (without the menus if !menus)
void
checkSides(const std::string& input,
           const std::string& output,
           bool menus = true)
{
    checkAnim(kIS, input);
    checkAnim(kOS, output);
    if (menus) {
        checkAnim(kIC, input);
        checkAnim(kOC, output);
    }
}

// a string param without keys, and its value
void
checkString(const char* name,
            const std::string& expected)
{
    ParamRec* r = P(name);
    check((gAnim[r].size() == 0) && (paramString(r) == expected), "%s: \"%s\", %d keys (expected \"%s\", no keys)", name, paramString(r), (int)gAnim[r].size(), expected.c_str());
}

// a choice param without keys, and its value
void
checkInt(const char* name,
         int expected)
{
    ParamRec* r = P(name);
    check((gAnim[r].size() == 0) && (paramInt(r, 0) == expected), "%s: %d, %d keys (expected %d, no keys)", name, paramInt(r, 0), (int)gAnim[r].size(), expected);
}

// a user action (an instance changed action at the current time): checks that there was no loop
void
userAction(const char* name)
{
    gLoop = false;
    instanceChanged(name, kOfxChangeUserEdited, gCurrentTime);
    check(!gLoop, "%s at t=%g: no loop of instance changed actions", name, gCurrentTime);
}

// the user sets a param (its static value: the param doesn't animate)
void
userSet(const char* name,
        int v)
{
    ParamRec* r = P(name);
    if (paramInt(r, 0) != v) {
        setStatic(r, v);
        userAction(name);
    }
}

void
userSetString(const char* name,
              const std::string& v)
{
    ParamRec* r = P(name);
    if (paramString(r) != v) {
        setStatic(r, v);
        userAction(name);
    }
}

void
destroyInstance()
{
    if (gInst) {
        Effect* inst = gInst;
        gInst = nullptr;
        gPlug->p->mainEntry(kOfxActionDestroyInstance, reinterpret_cast<OfxImageEffectHandle>(inst), nullptr, nullptr);
        delete inst;
    }
}

// The params of an instance, as restored by the host before kOfxActionCreateInstance: keys of string and choice
// params (from a project saved when they animated), expressions, and values
struct Restored {
    std::map<std::string, std::map<double, std::string>> stringKeys;
    std::map<std::string, std::map<double, int>> choiceKeys;
    std::function<std::string(double)> inputExpr;
    std::vector<std::pair<std::string, int>> ints; // (name, value)
    std::vector<std::pair<std::string, std::string>> strings;
};

// A new instance of the plug-in, as when creating a node (nothing restored) or loading a project
void
newInstance(Plug& plug,
            const Restored& restored = Restored())
{
    destroyInstance();
    gPlug = &plug;
    for (std::map<std::string, ParamRec>::iterator it = plug.ctx.params.begin(); it != plug.ctx.params.end(); ++it) {
        gAnim[&it->second] = Anim();
        it->second.hasOv = false;
        it->second.ov = Value();
    }
    for (const auto& kv : restored.stringKeys) {
        gAnim[P(kv.first.c_str())].s = kv.second;
    }
    for (const auto& kv : restored.choiceKeys) {
        gAnim[P(kv.first.c_str())].i = kv.second;
    }
    if (restored.inputExpr) {
        gAnim[P(kIS)].expr = restored.inputExpr;
    }
    for (size_t i = 0; i < restored.ints.size(); ++i) {
        setOverrideInt(&plug.ctx, restored.ints[i].first.c_str(), restored.ints[i].second);
    }
    for (size_t i = 0; i < restored.strings.size(); ++i) {
        setOverrideString(&plug.ctx, restored.strings[i].first.c_str(), restored.strings[i].second);
    }
    gCurrentTime = 0.;
    gDeleteAllKeys = 0;
    gEditBlocks = 0;
    Effect* inst = new Effect();
    inst->delegate = &plug.ctx;
    setInstanceProps(*inst, W, H, 100, plug.context);
    // (no instance changed action during kOfxActionCreateInstance)
    if (!ok(plug.p->mainEntry(kOfxActionCreateInstance, reinterpret_cast<OfxImageEffectHandle>(inst), nullptr, nullptr))) {
        std::printf("FAIL: createInstance of %s\n", plug.id);
        std::exit(1);
    }
    gInst = inst;
}

// render at time t: the output value of the 0.25 image
double
render(double t)
{
    Clip* src = gPlug->ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = gPlug->ctx.clips[kOfxImageEffectOutputClipName];
    src->connected = true;
    dst->connected = true;
    setupClipImage(src, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    setupClipImage(dst, W, H, kOfxImageComponentRGBA, kOfxBitDepthFloat, true);
    float* p = reinterpret_cast<float*>(src->buffer.data());
    for (int i = 0; i < W * H; ++i) {
        p[4 * i] = p[4 * i + 1] = p[4 * i + 2] = (float)kInput;
        p[4 * i + 3] = 1.f;
    }
    PropSet a = makeRenderInArgs(t, W, H);
    if (!ok(gPlug->p->mainEntry(kOfxImageEffectActionRender, reinterpret_cast<OfxImageEffectHandle>(gInst), PH(&a), nullptr))) {
        return -1.;
    }

    return reinterpret_cast<float*>(dst->buffer.data())[0];
}

// render at time t from xN to xM
void
checkRender(double t,
            int n,
            int m)
{
    const double expected = kInput * n / m;
    const double got = render(t);
    check(std::fabs(got - expected) < 1e-5, "render at t=%g: %g (expected x%d -> x%d: %g)", t, got, n, m, expected);
}

Plug gColorSpace = { "fr.inria.openfx.OCIOColorSpace", kOfxImageEffectContextFilter };
Plug gDisplay = { "fr.inria.openfx.OCIODisplay", kOfxImageEffectContextFilter };
Plug gLook = { "fr.inria.openfx.OCIOLookTransform", kOfxImageEffectContextFilter };
Plug gWriter = { "fr.inria.openfx.WriteOIIO", kOfxImageEffectContextWriter };
Plug gReader = { "fr.inria.openfx.ReadOIIO", kOfxImageEffectContextReader };
Plug gFFmpegWriter = { "fr.inria.openfx.WriteFFmpeg", kOfxImageEffectContextWriter };
Plug gFFmpegReader = { "fr.inria.openfx.ReadFFmpeg", kOfxImageEffectContextReader };
Plug gNamedTransform = { "fr.inria.openfx.OCIONamedTransform", kOfxImageEffectContextFilter };
std::string gTmpDir;

// ------------------------------------------------------------------ the tests (menu entries: x1=0 ... x4=3)
void
testDescriptors()
{
    std::printf("==== The descriptors: these params don't animate ====\n");
    const char* const names[] = { kIS, kIC, kOS, kOC, kConfigFile, "key1", "value1", "key2", "value2", "key3", "value3", "key4", "value4", kDisplay, kDisplayChoice, kView, kViewChoice, kLookChoice, kLookCombination, kNamedTransform, kNamedTransformChoice };
    Plug* const plugs[] = { &gColorSpace, &gDisplay, &gLook, &gWriter, &gReader, &gFFmpegWriter, &gFFmpegReader, &gNamedTransform };
    for (Plug* plug : plugs) {
        int n = 0;
        for (const char* name : names) {
            std::map<std::string, ParamRec>::iterator it = plug->ctx.params.find(name);
            if (it == plug->ctx.params.end()) {
                continue;
            }
            ++n;
            int a = 1;
            pGetInt(PH(it->second.props), kOfxParamPropAnimates, 0, &a);
            check(a == 0, "%s: %s has kOfxParamPropAnimates %d (expected 0)", plug->id, name, a);
        }
        // (every plug-in has the config file, the input or output colorspace and its menu)
        check(n >= 3, "%s: %d of these params", plug->id, n);
    }
    // (the property is read: a param that animates)
    int a = 0;
    pGetInt(PH(gDisplay.ctx.params[kGain].props), kOfxParamPropAnimates, 0, &a);
    check(a == 1, "OCIODisplay: %s animates", kGain);
}

void
testNewInstance()
{
    std::printf("==== A new instance: no key is deleted ====\n");
    newInstance(gColorSpace);
    check(gDeleteAllKeys == 0, "createInstance deletes no keys (%d)", gDeleteAllKeys);
    checkSides("=1", "=1");
    checkRender(0., 1, 1);

    std::printf("==== A menu edit sets the string param, a string edit sets the menu ====\n");
    gCurrentTime = 5.;
    userSet(kIC, 1);
    checkSides("=2", "=1");
    userSetString(kOS, "x3");
    checkSides("=2", "=3");
    checkRender(0., 2, 3);
    checkRender(20., 2, 3);
}

void
testProjectLoad()
{
    std::printf("==== Loading a project saved when the colorspaces animated: the value of the first key ====\n");
    Restored restored;
    restored.stringKeys[kIS] = { { 5., "x2" }, { 10., "x4" } };
    restored.stringKeys[kOS] = { { 2.4, "x3" }, { 8., "x1" } }; // (a key at a fractional time, e.g. from a script)
    restored.stringKeys[kKey1] = { { 0., "SHOT" }, { 10., "" } };
    restored.stringKeys[kValue1] = { { 0., "a" }, { 10., "b" } };
    newInstance(gColorSpace, restored);
    checkSides("=2", "=3");
    checkString(kKey1, "SHOT");
    checkString(kValue1, "a");
    check(gDeleteAllKeys == 4, "createInstance deletes the keys of the 4 params that have keys (%d)", gDeleteAllKeys);
    checkRender(0., 2, 3);
    checkRender(10., 2, 3);

    std::printf("==== ... then a menu edit ====\n");
    gCurrentTime = 7.;
    userSet(kIC, 3);
    checkSides("=4", "=3");
    checkRender(0., 4, 3);
}

void
testSwap()
{
    std::printf("==== Swap Colorspaces: one edit block ====\n");
    newInstance(gColorSpace);
    userSet(kIC, 1);
    userSet(kOC, 2);
    checkSides("=2", "=3");
    gCurrentTime = 5.;
    gEditBlocks = 0;
    userAction(kSwap);
    checkSides("=3", "=2");
    checkRender(0., 3, 2);
    check((gEditBlocks == 1) && (gBlockParams == std::vector<std::string> { kIS, kOS }), "one edit block, which sets %s and %s (%d blocks, %d params)", kIS, kOS, gEditBlocks, (int)gBlockParams.size());

    std::printf("==== Swap Colorspaces, the same colorspace on both sides: nothing to do ====\n");
    userSet(kIC, 1);
    checkSides("=2", "=2");
    gEditBlocks = 0;
    userAction(kSwap);
    checkSides("=2", "=2");
    check(gEditBlocks == 0, "no edit block (%d)", gEditBlocks);
}

void
testExpression()
{
    // (as in a duplicated node: during a Natron project load, expressions are restored after kOfxActionCreateInstance)
    std::printf("==== A string param with an expression (Natron reports keys at 0 and 1) ====\n");
    Restored restored;
    restored.stringKeys[kIS] = { { 0., "x2" }, { 10., "x4" } }; // (its real keys, which the plug-in doesn't see)
    restored.inputExpr = [](double t) { return std::string(t < 5. ? "x2" : "x3"); };
    newInstance(gColorSpace, restored);
    check(gDeleteAllKeys == 0, "createInstance keeps its keys (%d keys deleted)", gDeleteAllKeys);
    check(gAnim[P(kIS)].s.size() == 2, "the string param keeps its keys");
    gCurrentTime = 7.;
    userSet(kIC, 0);
    check(gAnim[P(kIS)].s.size() == 2, "a menu edit doesn't set the string param");
    checkAnim(kIC, "=3"); // the expression's value at t=7
    checkRender(7., 3, 1);
    userAction(kSwap);
    check(gAnim[P(kIS)].s.size() == 2, "Swap Colorspaces doesn't set the side with an expression");
    checkAnim(kOS, "=3"); // the expression's value at t=7

    std::printf("==== A menu with an expression, e.g. that of Link to (reported as a user edit) ====\n");
    newInstance(gColorSpace);
    gCurrentTime = 3.;
    gAnim[P(kIC)].iexpr = [](double t) { return t < 5. ? 1 : 2; };
    userAction(kIC);
    // the string gets the menu's colorspace at that time
    checkAnim(kIS, "=2");
    gAnim[P(kIC)].iexpr = nullptr;
}

void
testNamedTransform()
{
    // (as GenericOCIO: the plug-in doesn't set a string param that has an expression or a link)
    std::printf("==== OCIONamedTransform: a name with an expression is not rewritten ====\n");
    const std::string config = gTmpDir + "/nt.ocio";
    {
        FILE* f = std::fopen(config.c_str(), "w");
        check(f != nullptr, "write %s", config.c_str());
        if (!f) {
            return;
        }
        std::fputs("ocio_profile_version: 2.1\n"
                   "roles: {default: lin, reference: lin, scene_linear: lin, data: lin}\n"
                   "displays:\n"
                   "  d1:\n"
                   "    - !<View> {name: v1, colorspace: lin}\n"
                   "colorspaces:\n"
                   "  - !<ColorSpace> {name: lin, bitdepth: 32f}\n"
                   "named_transforms:\n"
                   "  - !<NamedTransform> {name: nt_x2, aliases: [two], transform: !<MatrixTransform> {matrix: [2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1]}}\n"
                   "  - !<NamedTransform> {name: nt_x3, transform: !<MatrixTransform> {matrix: [3, 0, 0, 0, 0, 3, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1]}}\n",
                   f);
        std::fclose(f);
    }
    Restored restored;
    restored.strings = { { kConfigFile, config }, { kNamedTransform, "nt_x3" } };
    newInstance(gNamedTransform, restored);
    checkString(kNamedTransform, "nt_x3");
    checkRender(0., 3, 1);
    // the expression (restored after createInstance) gives an alias in another case before t = 5, then nt_x3
    gAnim[P(kNamedTransform)].expr = [](double t) { return std::string(t < 5. ? "TWO" : "nt_x3"); };
    gCurrentTime = 2.;
    userAction(kNamedTransform);
    ParamRec* r = P(kNamedTransform);
    check(paramString(r) == std::string("nt_x3"), "the plug-in doesn't set the string param that has an expression (\"%s\")", paramString(r));
    checkRender(2., 2, 1);
    checkRender(7., 3, 1);
    // (at t = 7, the expression gives nt_x3; the menu's nt_x2 would set the string param)
    gCurrentTime = 7.;
    userSet(kNamedTransformChoice, 0);
    check(paramString(r) == std::string("nt_x3"), "a menu edit doesn't set the string param that has an expression (\"%s\")", paramString(r));
    checkRender(7., 3, 1);
    // an expression that gives an empty name before t = 5: the user's change of the config file doesn't fill it with
    // the first named transform (selectFirstIfEmpty() is skipped for a string param with an expression)
    const std::string config2 = gTmpDir + "/nt2.ocio";
    std::error_code ec;
    std::filesystem::copy_file(config, config2, std::filesystem::copy_options::overwrite_existing, ec);
    check(!ec, "write %s", config2.c_str());
    gAnim[r].expr = [](double t) { return std::string(t < 5. ? "" : "nt_x3"); };
    gCurrentTime = 2.;
    userSetString(kConfigFile, config2);
    check(paramString(r) == std::string("nt_x3"), "a config file edit doesn't fill the string param that has an expression with an empty value (\"%s\")", paramString(r));
    checkRender(7., 3, 1);
    gAnim[r].expr = nullptr;
}

int gDeleteAllKeysRefused = 0; // the calls of refuseDeleteAllKeys() on a param that has keys

// paramDeleteAllKeys returns kOfxStatErrUnsupported (a host that refuses it outside of kOfxActionInstanceChanged)
OfxStatus
refuseDeleteAllKeys(OfxParamHandle ph)
{
    if (gAnim[reinterpret_cast<ParamRec*>(ph)].size() > 0) {
        ++gDeleteAllKeysRefused;
    }

    return kOfxStatErrUnsupported;
}

void
testDeleteAllKeysRefused()
{
    // ofxParam.h, paramDeleteAllKeys: "V1.4: This function can be called the ::kOfxActionInstanceChanged action"
    OfxStatus (*const suites[])(OfxParamHandle) = { refuseDeleteAllKeys, nullptr };
    const char* const what[] = { "fails", "is NULL" };
    for (int i = 0; i < 2; ++i) {
        std::printf("==== A host whose paramDeleteAllKeys %s: best effort ====\n", what[i]);
        gParamSuite.paramDeleteAllKeys = suites[i];
        const bool counted = (suites[i] != nullptr); // (a NULL function can't count the plug-in's attempts)
        gDeleteAllKeysRefused = 0;
        Restored restored;
        restored.stringKeys[kIS] = { { 5., "x2" }, { 10., "x4" } };
        restored.stringKeys[kKey1] = { { 0., "SHOT" }, { 10., "" } };
        newInstance(gColorSpace, restored); // (exits if kOfxActionCreateInstance fails)
        check(gAnim[P(kIS)].s.size() == 2, "%s keeps its keys", kIS);
        check(gAnim[P(kKey1)].s.size() == 2, "%s keeps its keys", kKey1);
        checkRender(7., 2, 1);
        if (counted) {
            // (the plug-in tried, for both params that have keys, and went on)
            check(gDeleteAllKeysRefused == 2, "the plug-in tries to delete the keys of the 2 params that have keys (%d)", gDeleteAllKeysRefused);
        }
        gDeleteAllKeysRefused = 0;
        restored = Restored();
        restored.stringKeys[kView] = { { 3., "Raw" }, { 10., "Other" } };
        const bool menus = (gDisplay.ctx.params.count(kViewChoice) > 0); // (only in Natron)
        if (menus) {
            restored.choiceKeys[kViewChoice] = { { 0., 0 }, { 10., 1 } };
        }
        newInstance(gDisplay, restored);
        check(gAnim[P(kView)].s.size() == 2, "OCIODisplay: %s keeps its keys", kView);
        if (menus) {
            check(gAnim[P(kViewChoice)].i.size() == 2, "OCIODisplay: %s keeps its keys", kViewChoice);
        }
        if (counted) {
            check(gDeleteAllKeysRefused == (menus ? 2 : 1), "OCIODisplay: the plug-in tries to delete the keys of the %d params that have keys (%d)", menus ? 2 : 1, gDeleteAllKeysRefused);
        }
    }
    gParamSuite.paramDeleteAllKeys = aDeleteAllKeys;
}

void
testDisplay()
{
    std::printf("==== OCIODisplay: loading a project saved when the View animated ====\n");
    Restored restored;
    restored.stringKeys[kIS] = { { 0., "x2" }, { 10., "x4" } };
    restored.stringKeys[kView] = { { 3., "Raw" }, { 10., "Other" } };
    const bool menus = (gDisplay.ctx.params.count(kViewChoice) > 0); // (only in Natron)
    if (menus) {
        // (saved by Natron 2.5, where the menu was saved and animated)
        restored.choiceKeys[kViewChoice] = { { 0., 0 }, { 10., 1 } };
    }
    newInstance(gDisplay, restored);
    check(gDeleteAllKeys == (menus ? 3 : 2), "createInstance deletes the keys of the %d params that have keys (%d)", menus ? 3 : 2, gDeleteAllKeys);
    checkAnim(kIS, "=2");
    checkString(kView, "Raw");
    if (menus) {
        checkInt(kViewChoice, 0);
        checkInt(kDisplayChoice, 0);
    }
    checkString(kDisplay, "none");
}

void
testLook()
{
    std::printf("==== OCIOLookTransform: loading a project saved when the Look animated ====\n");
    Restored restored;
    restored.choiceKeys[kLookChoice] = { { 0., 1 }, { 10., 0 } };
    restored.stringKeys[kLookCombination] = { { 3., "a" }, { 9., "b" } };
    newInstance(gLook, restored);
    check(gDeleteAllKeys == 2, "createInstance deletes the keys of the 2 params that have keys (%d)", gDeleteAllKeys);
    checkInt(kLookChoice, 1);
    checkString(kLookCombination, "a");
}

void
testWriter()
{
    std::printf("==== WriteOIIO: loading a project saved when the colorspaces animated ====\n");
    Restored restored;
    restored.stringKeys[kIS] = { { 0., "x3" }, { 10., "x1" } };
    restored.stringKeys[kOS] = { { 0., "x2" }, { 10., "x4" } };
    restored.strings = { { kFilename, gTmpDir + "/out.exr" } };
    restored.ints = { { kOutputSpaceSet, 1 }, { kGuessedParams, 1 } }; // (the user set the output colorspace)
    newInstance(gWriter, restored);
    checkSides("=3", "=2");

    std::printf("==== ... a new file name with a colorspace: the output colorspace set by the user is kept ====\n");
    gCurrentTime = 7.;
    userSetString(kFilename, gTmpDir + "/out_x4.exr");
    checkSides("=3", "=2");

    std::printf("==== WriteOIIO: an output colorspace that had keys, not set by the user: a new file name sets it ====\n");
    restored.strings = { { kFilename, gTmpDir + "/out_x3.exr" } };
    restored.ints = { { kGuessedParams, 1 } };
    newInstance(gWriter, restored);
    check(gAnim[P(kOS)].size() == 0, "%s has no keys", kOS);
    gCurrentTime = 7.;
    userSetString(kFilename, gTmpDir + "/out_x4.exr");
    checkSides("=3", "=4");
}

void
testReader()
{
    std::printf("==== ReadOIIO: loading a project saved when the colorspace animated ====\n");
    Restored restored;
    restored.stringKeys[kIS] = { { 0., "x3" }, { 10., "x1" } };
    restored.ints = { { kGuessedParams, 1 } };
    newInstance(gReader, restored);
    checkSides("=3", "=1");
    check(paramInt(P(kInputSpaceSet), 0) == 0, "%s is not set by createInstance", kInputSpaceSet);
    gCurrentTime = 10.;
    userSet(kIC, 1);
    checkSides("=2", "=1");
    check(paramInt(P(kInputSpaceSet), 0) == 1, "%s is set by a user edit of the menu", kInputSpaceSet);
}

void
testHostWithoutStringAnimation()
{
    std::printf("==== A host that doesn't animate strings (e.g. hostDemo) ====\n");
    gStringAnimation = false;
    OFX::getImageEffectHostDescription()->supportsStringAnimation = false;
    newInstance(gColorSpace);
    userSet(kIC, 3);
    checkSides("=4", "=1");
    gCurrentTime = 2.;
    userAction(kSwap);
    checkSides("=1", "=4");
    checkRender(0., 1, 4);
    gStringAnimation = true;
    OFX::getImageEffectHostDescription()->supportsStringAnimation = true;
}

void
testNoConfig()
{
    std::printf("==== Without a config (no menus) ====\n");
    Restored restored;
    restored.stringKeys[kIS] = { { 0., "x2" }, { 10., "x4" } };
    restored.strings = { { kConfigFile, gTmpDir + "/no such config.ocio" } };
    newInstance(gColorSpace, restored);
    gCurrentTime = 5.;
    userAction(kSwap);
    checkSides("=1", "=2", false);
}

void
load(Plug& plug)
{
    plug.p = findPlugin(plug.id);
    if (!plug.p) {
        std::printf("FAIL: plugin %s not found\n", plug.id);
        std::exit(1);
    }
    if (loadAndDescribe(plug.p, plug.describe, plug.ctx, plug.context) != 0) {
        std::printf("FAIL: load/describe %s\n", plug.id);
        std::exit(1);
    }
}

} // namespace

int
main(int, char**)
{
    const char* ocio = std::getenv("OCIO");
    if (!ocio) {
        std::printf("FAIL: $OCIO is not set (see tests/CMakeLists.txt)\n");

        return 1;
    }
    initHost();
    // Natron (e.g. OCIODisplay then has its menus), or another host, which reads string params at the given time
    const bool natron = (std::getenv("OCIO_STATIC_NOT_NATRON") == nullptr);
    gRoundStringTime = natron;
    if (natron) {
        pSetInt(PH(&gHostProps), kNatronOfxHostIsNatron, 0, 1);
    }
    std::printf("Natron: %s\n", natron ? "yes" : "no");
    installParamSuite();
    Plug* const plugs[] = { &gColorSpace, &gDisplay, &gLook, &gWriter, &gReader, &gFFmpegWriter, &gFFmpegReader, &gNamedTransform };
    for (Plug* plug : plugs) {
        load(*plug);
    }

    std::error_code ec;
    std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
    if (ec) {
        dir = ".";
    }
    dir /= "ocio_static_params_test." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if (!std::filesystem::create_directory(dir, ec) || ec) {
        std::printf("FAIL: cannot create directory %s\n", dir.string().c_str());

        return 1;
    }
    gTmpDir = dir.generic_string();

    testDescriptors();
    testNewInstance();
    testProjectLoad();
    testSwap();
    testExpression();
    testNamedTransform();
    testDisplay();
    testLook();
    testDeleteAllKeysRefused();
    testWriter();
    testReader();
    testHostWithoutStringAnimation();
    testNoConfig();
    check(gKeysSet == 0, "the plug-ins set no key (%d)", gKeysSet);

    destroyInstance();
    for (Plug* plug : plugs) {
        plug->p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
    std::filesystem::remove_all(dir, ec);

    std::printf("\n%s (%d failure%s)\n", gFailures ? "FAILED" : "ALL PASSED", gFailures, gFailures == 1 ? "" : "s");

    return gFailures ? 1 : 0;
}
