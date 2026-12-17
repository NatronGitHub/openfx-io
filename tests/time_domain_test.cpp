/*
 * time_domain_test — kOfxImageEffectActionGetTimeDomain of the plug-ins whose non-mask inputs are all optional: SeExpr
 * and SeExprSimple (inputs 1 to 10), SeNoise (Source) and RunScript (inputs 1 to 10, if it is built), every registered
 * major version (Natron#3010).
 *
 * OFX ofxImageEffect.h (AcademySoftwareFoundation/openfx main), kOfxImageEffectActionGetTimeDomain: "Only effects
 * instantiated in the General Context can have this called on them. [...] The default is: the union of all the frame
 * ranges of the non optional input clips, infinite if there are no non optional input clips." These plug-ins have no
 * non-optional input in the general context, so the default of a host that follows the spec would be infinite even
 * with inputs connected: they trap the action there and return the union of the frame ranges of the connected non-mask
 * inputs.
 *
 *  - general context, inputs of different ranges connected: the union of their ranges (an unconnected input, whose
 *    range in this host is 1..1000, does not count); a connected Mask does not count either;
 *  - general context, an input whose range is infinite on one side (kOfxFlagInfiniteMax, or kOfxFlagInfiniteMin on an
 *    input after a finite one): the union is infinite on that side;
 *  - general context, no input connected, or only Mask: not trapped (kOfxStatReplyDefault), the host decides;
 *  - other contexts (filter, paint, generator): not trapped, the host is in control of the time domain.
 *
 * The plug-ins are linked directly and driven through the OFX actions by the in-process host of ofx_test_host.h.
 *
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <climits> // INT_MIN, INT_MAX (kOfxFlagInfiniteMin, kOfxFlagInfiniteMax)
#include <cstdio>
#include <cstring> // strcmp
#include <string>
#include <utility>
#include <vector>

namespace {

// a connected input of the given clip name and frame range
struct Input {
    const char* clip;
    double min;
    double max;
};

// The plug-in id, major version major, in context, with the inputs connected: the status of GetTimeDomain, and the
// range it returned (if kOfxStatOK). The plug-in is found again for each call: the Support library frees its OfxPlugin
// on kOfxActionUnload.
OfxStatus
timeDomain(const char* id,
           unsigned int major,
           const char* context,
           const std::vector<Input>& inputs,
           OfxRangeD* range)
{
    OfxPlugin* p = findPlugin(id, (int)major);
    if (!p) {
        check(false, "%s %u not found", id, major);

        return kOfxStatFailed;
    }
    Effect describeEffect, ctx;
    if (loadAndDescribe(p, describeEffect, ctx, context) != 0) {
        check(false, "%s %u, %s: load/describe", p->pluginIdentifier, p->pluginVersionMajor, context);

        return kOfxStatFailed;
    }
    for (const Input& in : inputs) {
        auto it = ctx.clips.find(in.clip);
        if (it == ctx.clips.end()) {
            check(false, "%s %u, %s: no clip %s", p->pluginIdentifier, p->pluginVersionMajor, context, in.clip);
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

            return kOfxStatFailed;
        }
        Clip* c = it->second;
        c->connected = true;
        pSetInt(PH(&c->props), kOfxImageClipPropConnected, 0, 1);
        const double fr[2] = { in.min, in.max };
        pSetDoubleN(PH(&c->props), kOfxImageEffectPropFrameRange, 2, fr);
        if (!std::strcmp(in.clip, "Mask") || !std::strcmp(in.clip, "Brush")) {
            pSetString(PH(&c->props), kOfxImageEffectPropComponents, 0, kOfxImageComponentAlpha); // a mask is Alpha
        }
    }
    ctx.clips[kOfxImageEffectOutputClipName]->connected = true;
    pSetInt(PH(&ctx.clips[kOfxImageEffectOutputClipName]->props), kOfxImageClipPropConnected, 0, 1);
    Effect inst;
    inst.delegate = &ctx;
    setInstanceProps(inst, 8, 8, 100, context);
    OfxStatus st = kOfxStatFailed;
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "%s %u, %s: createInstance", p->pluginIdentifier, p->pluginVersionMajor, context);
    } else {
        PropSet out;
        st = p->mainEntry(kOfxImageEffectActionGetTimeDomain, EH(inst), nullptr, PH(&out));
        if (st == kOfxStatOK) {
            double fr[2] = { 0., 0. };
            check(pGetDoubleN(PH(&out), kOfxImageEffectPropFrameRange, 2, fr) == kOfxStatOK, "%s %u, %s: frame range set",
                  p->pluginIdentifier, p->pluginVersionMajor, context);
            range->min = fr[0];
            range->max = fr[1];
        }
        p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    return st;
}

struct PluginCase {
    const char* id;
    std::vector<unsigned int> majors;
    std::vector<Input> generalInputs;      // non-mask inputs connected in the general context
    std::pair<double, double> union_;      // their union
    const char* mask;                      // its mask input in the general context, or nullptr
    // the other contexts it supports, each with its first input (connected there with frames 5..20)
    std::vector<std::pair<const char*, const char*>> otherContexts;
};

void
testPlugin(const PluginCase& pc)
{
    for (unsigned int major : pc.majors) {
        std::printf("==== %s %u ====\n", pc.id, major);
        OfxRangeD r = { 0., 0. };
        OfxStatus st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, pc.generalInputs, &r);
        check(st == kOfxStatOK, "%s %u, general, inputs connected: trapped (status %d)", pc.id, major, st);
        if (st == kOfxStatOK) {
            check(r.min == pc.union_.first && r.max == pc.union_.second, "%s %u, general: union %g..%g (expected %g..%g)",
                  pc.id, major, r.min, r.max, pc.union_.first, pc.union_.second);
        }
        // a single input: its range
        const Input& last = pc.generalInputs.back();
        st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, { last }, &r);
        check(st == kOfxStatOK && r.min == last.min && r.max == last.max, "%s %u, general, only %s: %g..%g (status %d)",
              pc.id, major, last.clip, r.min, r.max, st);
        // an input infinite at its end: the union is infinite at its end
        std::vector<Input> in = pc.generalInputs;
        in.back().max = kOfxFlagInfiniteMax;
        st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, in, &r);
        check(st == kOfxStatOK && r.min == pc.union_.first && r.max == kOfxFlagInfiniteMax,
              "%s %u, general, %s infinite at its end: %g..%g (status %d)", pc.id, major, last.clip, r.min, r.max, st);
        // a finite first input, then an input infinite at its start: the union is infinite at its start (Natron 2.5's
        // default, which ignored an infinite end of an input after the first, gave a finite start)
        if (pc.generalInputs.size() > 1) {
            in = pc.generalInputs;
            in.back().min = kOfxFlagInfiniteMin;
            st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, in, &r);
            check(st == kOfxStatOK && r.min == kOfxFlagInfiniteMin && r.max == pc.union_.second,
                  "%s %u, general, %s infinite at its start: %g..%g (status %d)", pc.id, major, last.clip, r.min, r.max, st);
        } else {
            in = { pc.generalInputs.front() };
            in.front().min = kOfxFlagInfiniteMin;
            st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, in, &r);
            check(st == kOfxStatOK && r.min == kOfxFlagInfiniteMin && r.max == in.front().max,
                  "%s %u, general, %s infinite at its start: %g..%g (status %d)", pc.id, major, in.front().clip, r.min, r.max, st);
        }
        st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, {}, &r);
        check(st == kOfxStatReplyDefault, "%s %u, general, no input: not trapped (status %d)", pc.id, major, st);
        if (pc.mask) {
            // a connected mask (of a wider range) doesn't count
            in = pc.generalInputs;
            in.push_back({ pc.mask, -100., 500. });
            st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, in, &r);
            check(st == kOfxStatOK && r.min == pc.union_.first && r.max == pc.union_.second,
                  "%s %u, general, with %s: %g..%g, not the mask's (status %d)", pc.id, major, pc.mask, r.min, r.max, st);
            st = timeDomain(pc.id, major, kOfxImageEffectContextGeneral, { { pc.mask, -100., 500. } }, &r);
            check(st == kOfxStatReplyDefault, "%s %u, general, only %s: not trapped (status %d)", pc.id, major, pc.mask, st);
        }
        for (const auto& oc : pc.otherContexts) {
            const char* context = oc.first;
            st = timeDomain(pc.id, major, context, { { oc.second, 5., 20. } }, &r);
            check(st == kOfxStatReplyDefault, "%s %u, %s: not trapped (status %d)", pc.id, major, context, st);
        }
    }
}

} // namespace

int
main(int /*argc*/,
     char** /*argv*/)
{
    initHost();
    const PluginCase cases[] = {
        { "fr.inria.openfx.SeExpr", { 2, 3 }, { { "1", 5., 20. }, { "3", 10., 40. } }, { 5., 40. }, "Mask",
          { { kOfxImageEffectContextFilter, kOfxImageEffectSimpleSourceClipName }, { kOfxImageEffectContextGenerator, "1" } } },
        { "fr.inria.openfx.SeExprSimple", { 2, 3 }, { { "2", 5., 20. }, { "10", 10., 40. } }, { 5., 40. }, "Mask",
          { { kOfxImageEffectContextFilter, kOfxImageEffectSimpleSourceClipName }, { kOfxImageEffectContextGenerator, "1" } } },
        { "net.sf.openfx.SeNoise", { 1, 2 }, { { kOfxImageEffectSimpleSourceClipName, 5., 20. } }, { 5., 20. }, "Mask",
          { { kOfxImageEffectContextFilter, kOfxImageEffectSimpleSourceClipName }, { kOfxImageEffectContextPaint, "Brush" } } },
#ifdef IO_TEST_RUNSCRIPT // RunScript is built (tests/CMakeLists.txt)
        { "fr.inria.openfx.RunScript", { 1 }, { { "1", 5., 20. }, { "2", -7., 2. }, { "10", 30., 40. } }, { -7., 40. }, nullptr,
          { { kOfxImageEffectContextFilter, kOfxImageEffectSimpleSourceClipName }, { kOfxImageEffectContextGenerator, "1" } } },
#endif
    };
    for (const PluginCase& pc : cases) {
        testPlugin(pc);
    }
    if (gFailures) {
        std::printf("FAIL: %d check(s) failed\n", gFailures);

        return 1;
    }
    std::printf("PASS\n");

    return 0;
}
