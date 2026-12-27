/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2021 The Natron Developers
 * (C) 2013-2018 INRIA
 *
 * openfx-io is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * openfx-io is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with openfx-io.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */
/*
 * oiio_ocio_reload_test — a reader renders while the main thread loads another OCIO config. ReadOIIO renders an
 * image file on one thread, without pause, while the main thread sets its OCIO config file param, again and again, to
 * $OCIO and to a file that doesn't exist, so that the instance's config is replaced, and is null half of the time.
 * Each render sets the reader's persistent warning (GenericReaderPlugin::setOrClearPersistentWarning(), then
 * ReadOIIOPlugin::getPersistentWarning(), which asks GenericOCIO::getNewInputColorspace() for the default Input
 * Colorspace). That read the config that only the main thread may read without the lock (mainConfig()), a data race
 * with loadConfig(): Natron crashed on its preview thread while it loaded a project whose OCIO config file was
 * missing (a call on a null config, between newColorspaceName()'s null check and its use of the config). The renders
 * must not crash, and ThreadSanitizer (test-oiio-ocio-reload-tsan) must report no race; without the fix TSan reported
 * the race on every run on macOS, while the plain test crashes only when the timing hits the window (about half the
 * runs on macOS, every run on Linux).
 * getPersistentWarning() reaches getNewInputColorspace() only while the Input Colorspace is not set by the user (the
 * ocioInputSpaceSet param, which this test never sets): a test that sets it would no longer cover the fix.
 * The messages of the renders and changes during the loop (thousands) are not printed, only counted.
 * After the changes, with $OCIO set again, a render must succeed.
 * Then the error of a render with the config of a file that didn't load must name that file, also when the param has
 * changed since (a host that sets the param before its instance changed action loads it).
 *
 * Usage: oiio_ocio_reload_test <scratch dir>   (needs $OCIO, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

const int kW = 8;
const int kH = 8;
// the changes of the config file param (even: the last one sets $OCIO)
const int kChanges = 10000;

// an RGBA float OpenEXR file of kW x kH pixels; false if it can't be written
bool
writeImage(const std::string& path)
{
    auto out = OIIO::ImageOutput::create(path);
    if (!out) {
        return false;
    }
    const OIIO::ImageSpec spec(kW, kH, 4, OIIO::TypeDesc::FLOAT);
    std::vector<float> px((size_t)kW * kH * 4, 0.5f);
    const bool written = out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, px.data());

    return out->close() && written;
}

// a render of the whole image; true if it succeeded
bool
render(OfxPlugin* p, Effect& inst, Clip* out)
{
    float* const data = reinterpret_cast<float*>(out->buffer.data());
    fillUnwritten(data, (size_t)kW * kH * 4);
    PropSet ra = makeRenderInArgs(1., kW, kH);

    return ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&ra), nullptr));
}

} // namespace

int
main(int argc,
     char** argv)
{
    const char* const ocio = std::getenv("OCIO");
    if ((argc != 2) || !ocio || !*ocio) {
        std::printf("usage: %s <scratch dir>, with $OCIO set (see tests/CMakeLists.txt)\n", argv[0]);

        return 2;
    }
    const std::string dir = argv[1];
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // (the output before a crash)
    const std::string image = dir + "/reload.exr";
    const std::string missing = dir + "/missing.ocio"; // (never written)
    const ScopedRemove remove({ image });
    std::remove(missing.c_str());
    if (!writeImage(image)) {
        std::printf("FAIL: cannot write %s\n", image.c_str());

        return 1;
    }
    initHost();
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadOIIO");
    if (!p) {
        std::printf("FAIL: fr.inria.openfx.ReadOIIO not found\n");

        return 1;
    }
    Effect desc, ctx, inst;
    if (loadAndDescribe(p, desc, ctx, kOfxImageEffectContextReader) != 0) {
        std::printf("FAIL: load/describe\n");

        return 1;
    }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, image);
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        std::printf("FAIL: createInstance\n");

        return 1;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (!out || !ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
        std::printf("FAIL: set the file: %s\n", persistentError().c_str());
        p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

        return 1;
    }
    out->connected = true;
    setOverrideInt(&ctx, "outputComponents", 0); // RGBA
    setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    check(render(p, inst, out), "a render with $OCIO: %s", persistentError().c_str());

    // one thread renders while the main thread changes the config (a render may fail with the missing config: only
    // the absence of a crash or a data race is checked)
    std::atomic<bool> stop { false };
    std::atomic<int> renders { 0 };
    std::thread renderer([&] {
        while (!stop) {
            (void)render(p, inst, out);
            ++renders;
        }
    });
    size_t messagesBefore = 0;
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gEchoMessages = false;
        messagesBefore = gMessages.size();
    }
    const int rendersBefore = renders;
    for (int i = 0; i < kChanges; ++i) {
        {
            HostWrite lock; // (the render reads the params meanwhile)
            setOverrideString(&ctx, "ocioConfigFile", (i % 2) == 0 ? missing : std::string(ocio));
        }
        (void)instanceChanged(p, inst, "ocioConfigFile");
    }
    // (the renders that completed while the main thread was still changing the config)
    const int rendersDuring = renders - rendersBefore;
    stop = true;
    renderer.join();
    {
        std::lock_guard<std::mutex> lock(gMessagesMutex);
        gEchoMessages = true;
        const size_t lines = std::count(gMessages.begin() + messagesBefore, gMessages.end(), '\n');
        gMessages.resize(messagesBefore);
        std::printf("%d renders during %d changes of the OCIO config file param (%zu messages, not printed)\n", rendersDuring,
                    kChanges, lines);
    }
    check(rendersDuring > 0, "renders ran during the changes");
    // (kChanges is even: the last change set $OCIO)
    check(render(p, inst, out), "after the changes, a render with $OCIO: %s", persistentError().c_str());

    // The error of a render with a config that didn't load names the file that failed, even after the param changed
    // again: the host sets the param to $OCIO, but the instance changed action that loads it hasn't run yet (as when
    // a render took its copy of the config just before the main thread loaded the next file). Before, the error read
    // the current param, and named a file that loads.
    setOverrideString(&ctx, "ocioConfigFile", missing);
    (void)instanceChanged(p, inst, "ocioConfigFile");
    setOverrideString(&ctx, "ocioConfigFile", ocio);
    const bool renderedMissing = render(p, inst, out);
    const std::string error = persistentError();
    check(!renderedMissing && (error.find(missing) != std::string::npos), "a render with the config of %s fails, naming it: %s",
          missing.c_str(), error.c_str());
    check(ok(instanceChanged(p, inst, "ocioConfigFile")) && render(p, inst, out), "then, once $OCIO is loaded, a render succeeds: %s",
          persistentError().c_str());

    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf("%s (%d failure%s)\n", gFailures ? "FAIL" : "PASS", gFailures, gFailures == 1 ? "" : "s");

    return gFailures ? 1 : 0;
}
