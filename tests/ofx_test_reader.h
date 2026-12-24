/*
 * ofx_test_reader.h — a reader instance driven through the OFX actions by the in-process host of ofx_test_host.h,
 * shared by the reader tests (reader_hooks_test, reader_window_test, exr_read_test, png_corrupt_test, #499): its
 * context descriptor, its instance and output clip, and the actions that every reader test calls. Each test program
 * derives its own Reader from it, with the output image and the checks that it needs.
 *
 * Like ofx_test_host.h, everything is in an anonymous namespace: include it in a single translation unit of each test
 * program.
 */
#ifndef IO_TESTS_OFX_TEST_READER_H
#define IO_TESTS_OFX_TEST_READER_H

#include "ofx_test_host.h"

#include <cstdio>
#include <functional>
#include <string>

namespace {

struct ReaderInstance {
    OfxPlugin* p = nullptr;
    Effect ctx; // context descriptor: clips and params
    Effect inst;
    Clip* out = nullptr; // the output clip
    bool created = false; // createInstance succeeded (destroy() destroys it)

    ReaderInstance() = default;
    ReaderInstance(const ReaderInstance&) = delete;
    ReaderInstance& operator=(const ReaderInstance&) = delete;

protected:
    // Only a base class (C.35). Runs after the members of the derived class are gone (their output-image buffers
    // included): kOfxActionDestroyInstance must not fetch the output image.
    ~ReaderInstance() { destroy(); }

public:

    // describeInContext, then createInstance with the file param set to filename, in a project of w x h pixels and
    // nFrames frames. beforeCreate, if set, sets other param values before createInstance (as a host loading a
    // project does). Prints the action that failed, and returns false (a caller may expect the failure).
    bool createInstance(OfxPlugin* plugin,
                        const std::string& filename,
                        const char* context = kOfxImageEffectContextReader,
                        int w = 100,
                        int h = 100,
                        int nFrames = 1,
                        const std::function<void(Effect& ctx)>& beforeCreate = nullptr)
    {
        p = plugin;
        PropSet inArgs;
        pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, context);
        if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
            std::printf("  describeInContext failed\n");

            return false;
        }
        setOverrideString(&ctx, kOfxImageEffectFileParamName, filename);
        if (beforeCreate) {
            beforeCreate(ctx);
        }
        inst.delegate = &ctx;
        setInstanceProps(inst, w, h, nFrames, context);
        if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
            std::printf("  createInstance failed\n");

            return false;
        }
        created = true;
        out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
        if (!out) {
            std::printf("  no output clip\n");

            return false;
        }

        return true;
    }

    // instanceChanged of the param name (by default a user edit at time 1); false if an action fails
    bool changed(const char* name,
                 const char* reason = kOfxChangeUserEdited,
                 double t = 1.)
    {
        return ok(instanceChanged(p, inst, name, reason, kOfxTypeParameter, t));
    }

    // the output clip is connected, with images of w x h pixels of the given components (float)
    void connectOutput(const char* comps = kOfxImageComponentRGBA,
                       int w = 1,
                       int h = 1)
    {
        out->connected = true;
        setupClipImage(out, w, h, comps, kOfxBitDepthFloat, false);
    }

    // getClipPreferences, its out args in o
    OfxStatus clipPreferences(PropSet* o) { return p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(o)); }

    // getRegionOfDefinition at time t and the render scale (view 0), in canonical coordinates
    OfxStatus regionOfDefinition(double t,
                                 const OfxPointD& scale,
                                 OfxRectD* rod)
    {
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, t);
        const double rs[2] = { scale.x, scale.y };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, 0);
        PropSet o;
        const OfxStatus st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(inst), PH(&a), PH(&o));
        if (!ok(st)) {
            return st;
        }
        double r[4] = { 0., 0., 0., 0. };
        pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, r);
        *rod = { r[0], r[1], r[2], r[3] };

        return kOfxStatOK;
    }

    // The output image: its pixel data, bounds, RoD (in pixels at the render scale), row bytes and render scale; and
    // the RoD of the output clip, in canonical coordinates (as the host got it from getRegionOfDefinition)
    void setOutputImage(void* data,
                        const OfxRectI& bounds,
                        const OfxRectI& imageRoD,
                        int rowBytes,
                        const OfxPointD& scale,
                        const OfxRectD& clipRoD)
    {
        OfxPropertySetHandle ip = PH(&out->image);
        pSetPointer(ip, kOfxImagePropData, 0, data);
        const int b[4] = { bounds.x1, bounds.y1, bounds.x2, bounds.y2 };
        pSetIntN(ip, kOfxImagePropBounds, 4, b);
        const int r[4] = { imageRoD.x1, imageRoD.y1, imageRoD.x2, imageRoD.y2 };
        pSetIntN(ip, kOfxImagePropRegionOfDefinition, 4, r);
        pSetInt(ip, kOfxImagePropRowBytes, 0, rowBytes);
        const double rs[2] = { scale.x, scale.y };
        pSetDoubleN(ip, kOfxImageEffectPropRenderScale, 2, rs);
        const double rd[4] = { clipRoD.x1, clipRoD.y1, clipRoD.x2, clipRoD.y2 };
        pSetDoubleN(PH(&out->props), kOfxImageEffectPropRegionOfDefinition, 4, rd);
    }

    // the render action at time t of a window (in pixels at the render scale) of a plane (kFnOfxImagePlaneColour, or
    // the string of a plane) and view, into the output image
    OfxStatus renderWindow(double t,
                           const OfxRectI& window,
                           const OfxPointD& scale,
                           const char* plane = kFnOfxImagePlaneColour,
                           int view = 0)
    {
        PropSet ra = makeRenderInArgs(t, 0, 0);
        const int win[4] = { window.x1, window.y1, window.x2, window.y2 };
        pSetIntN(PH(&ra), kOfxImageEffectPropRenderWindow, 4, win);
        const double rs[2] = { scale.x, scale.y };
        pSetDoubleN(PH(&ra), kOfxImageEffectPropRenderScale, 2, rs);
        pSetString(PH(&ra), kOfxImageEffectPropRenderPlanes, 0, plane);
        pSetInt(PH(&ra), kFnOfxImageEffectPropView, 0, view);

        return p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&ra), nullptr);
    }

    // destroys the instance, if it was created
    void destroy()
    {
        if (created) {
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
            created = false;
        }
    }
};

} // namespace

#endif // IO_TESTS_OFX_TEST_READER_H
