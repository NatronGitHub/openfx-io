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
 * oiio_layer_menu_test — ReadOIIO's output-layer menu, rebuilt on the main thread while render threads render the
 * same instance and call isIdentity (#298), in a Natron-like host of ofx_test_host.h (dynamic choices, plane suite).
 *
 * The OFX spec (Thread and Recursion Safety) allows it: "An instance must be able to handle simultaneous actions
 * called on the main and render threads", and render and isIdentity may run on render threads. ReadOIIO is
 * kOfxImageEffectRenderFullySafe: 4 threads render the bands of one output image, and call isIdentity on the color
 * plane, while the main thread switches the file param between two EXR files with 2 and 3 layers and calls
 * instanceChanged, which rebuilds the menu (buildOutputLayerMenu). Checks: every render and isIdentity succeeds, the
 * image has the files' pixels, and the menu has the layers of the last file. Then the same with the diffuse layer
 * selected, and isIdentity only: an identity on the diffuse plane. Before the fix, decodePlane() and
 * isIdentity() read the menu without its lock: the assert on the menu's size in decodePlane() may fail, and
 * ThreadSanitizer (ctest test-oiio-layer-menu-tsan) reports the data race.
 *
 * And which subimages are layers (#563): a subimage after the first is a layer only if it has an oiio:subimagename or
 * a view. A pyramid TIFF (4 pages that halve) and a multi-page TIFF (3 pages of the same size), whose pages have no
 * names, have one layer, their first page (tests/nuke); each page was a layer (Part1.Color...). A 2-part OpenEXR file
 * with named parts has both, and its R, G, B without a layer name are the first option, Color.RGB, whatever the name of
 * their part and wherever it is in the file (they were rgba.RGB, or subimage01.RGB after the other layer).
 *
 * And a multi-part stereo file with a part per layer and view (depth.left, depth.right): one layer, depth, for both
 * views, which is selected in a project where Natron 2.5.0 saved depth.left.Z or depth.right.Z.
 *
 * Usage: oiio_layer_menu_test <scratch dir>   (needs $OCIO, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <OpenImageIO/imageio.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

const int kW = 32;
const int kH = 32;

// the files' R, G, B, A at pixel (x, y) of the file (y down from the top line); the other layers' channels are 0.25
float
fileValue(int x, int y, int c)
{
    switch (c) {
    case 0:
        return (x + 1) / 64.f;
    case 1:
        return (y + 1) / 64.f;
    case 2:
        return 0.5f;
    default:
        return 1.f;
    }
}

// an EXR file with R, G, B, A and the other layers' channels (e.g. "diffuse.R")
bool
writeFile(const std::string& path, const std::vector<std::string>& layers)
{
    std::vector<std::string> names = { "R", "G", "B", "A" };
    for (const std::string& l : layers) {
        for (const char* c : { "R", "G", "B" }) {
            names.push_back(l + "." + c);
        }
    }
    OIIO::ImageSpec spec(kW, kH, (int)names.size(), OIIO::TypeDesc::FLOAT);
    spec.channelnames = names;
    spec.alpha_channel = 3;
    std::vector<float> pix;
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            for (int c = 0; c < (int)names.size(); ++c) {
                pix.push_back((c < 4) ? fileValue(x, y, c) : 0.25f);
            }
        }
    }
    auto out = OIIO::ImageOutput::create(path);
    const bool written = out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pix.data());
    if (!out || !out->close() || !written) {
        std::printf("  cannot write %s: %s\n", path.c_str(), out ? out->geterror().c_str() : OIIO::geterror().c_str());

        return false;
    }

    return true;
}

// the number of options of the output-layer menu
int
nLayerOptions(Effect& ctx)
{
    int n = -1;
    pGetDimension(PH(ctx.params.at("outputLayer").props), kOfxParamPropChoiceOption, &n);

    return n;
}

// the name of option i of the output-layer menu ("" if there is none)
std::string
layerOption(Effect& ctx, int i)
{
    const char* v = nullptr;
    if ((pGetString(PH(ctx.params.at("outputLayer").props), kOfxParamPropChoiceOption, i, &v) != kOfxStatOK) || !v) {
        return std::string();
    }

    return v;
}

// a multi-part EXR file of two views; false if it can't be written
bool
writeStereo(const std::string& path)
{
    // the parts of OpenEXR's sample Stereo/composited.exr, and a part of 5 channels in the view right
    const struct {
        const char* name;
        const char* view;
        std::vector<std::string> channels;
    } parts[] = {
        { "rgba.left", "left", { "R", "G", "B", "A" } },
        { "depth.left", "left", { "Z" } },
        { "rgba.right", "right", { "R", "G", "B", "A" } },
        { "depth.right", "right", { "Z" } },
        { "deep.right", "right", { "R", "G", "B", "A", "Z" } },
    };
    std::vector<OIIO::ImageSpec> specs;
    for (const auto& part : parts) {
        OIIO::ImageSpec spec(kW, kH, (int)part.channels.size(), OIIO::TypeDesc::FLOAT);
        spec.channelnames = part.channels;
        spec.attribute("oiio:subimagename", part.name);
        spec.attribute("view", part.view);
        specs.push_back(spec);
    }
    auto out = OIIO::ImageOutput::create(path);
    bool written = out && out->open(path, (int)specs.size(), specs.data());
    for (std::size_t i = 0; written && (i < specs.size()); ++i) {
        const std::vector<float> pix((size_t)kW * kH * specs[i].nchannels, 0.5f);
        written = ((i == 0) || out->open(path, specs[i], OIIO::ImageOutput::AppendSubimage)) && out->write_image(OIIO::TypeDesc::FLOAT, pix.data());
    }

    return out && out->close() && written;
}

// a file of RGB subimages of the given sizes, named by names (if not empty), whose channels are R, G, B in the subimage
// colourPart and name.R, name.G, name.B in the others; false if it can't be written
bool
writeSubimages(const std::string& path, const std::vector<std::pair<int, int>>& sizes, const std::vector<std::string>& names = { }, int colourPart = 0)
{
    std::vector<OIIO::ImageSpec> specs;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        OIIO::ImageSpec spec(sizes[i].first, sizes[i].second, 3, OIIO::TypeDesc::FLOAT);
        if (!names.empty()) {
            spec.attribute("oiio:subimagename", names[i]);
            if ((int)i != colourPart) {
                spec.channelnames = { names[i] + ".R", names[i] + ".G", names[i] + ".B" };
            }
        }
        specs.push_back(spec);
    }
    auto out = OIIO::ImageOutput::create(path);
    bool written = out && out->supports("multiimage") && out->open(path, (int)specs.size(), specs.data());
    for (std::size_t i = 0; written && (i < specs.size()); ++i) {
        const std::vector<float> pix((size_t)specs[i].width * specs[i].height * 3, 0.5f);
        written = ((i == 0) || out->open(path, specs[i], OIIO::ImageOutput::AppendSubimage)) && out->write_image(OIIO::TypeDesc::FLOAT, pix.data());
    }
    if (!out || !out->close() || !written) {
        std::printf("  cannot write %s: %s\n", path.c_str(), out ? out->geterror().c_str() : OIIO::geterror().c_str());

        return false;
    }

    return true;
}

} // namespace

int
main(int argc,
     char** argv)
{
    if (argc != 2) {
        std::printf("usage: %s <scratch dir>\n", argv[0]);

        return 2;
    }
    const std::string dir = argv[1];
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // (the output before a crash)
    initHost();
    // a Natron-like host: ReadOIIO has the output-layer menu if the host supports dynamic choices and the plane suite
    setMultiPlanarHost();

    const std::string files[2] = { dir + "/layers2.exr", dir + "/layers3.exr" };
    const int nLayers[2] = { 2, 3 }; // Color and the other layers
    if (!writeFile(files[0], { "diffuse" }) || !writeFile(files[1], { "diffuse", "specular" })) {
        std::printf("FAIL: files\n");

        return 1;
    }

    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadOIIO");
    if (!p) {
        std::printf("FAIL: fr.inria.openfx.ReadOIIO not found\n");

        return 1;
    }
    int status = 0;
    {
        Effect desc, ctx, inst;
        if (loadAndDescribe(p, desc, ctx, kOfxImageEffectContextReader) != 0 || !ctx.params.count("outputLayer")) {
            std::printf("FAIL: load/describe (or no output-layer menu)\n");

            return 1;
        }
        std::printf("==== ReadOIIO: the output-layer menu rebuilt during renders and isIdentity (#298) ====\n");
        setOverrideString(&ctx, kOfxImageEffectFileParamName, files[0]);
        inst.delegate = &ctx;
        setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextReader);
        bool created = ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr));
        Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
        bool ready = created && out && ok(instanceChanged(p, inst, kOfxImageEffectFileParamName));
        if (ready) {
            setOverrideInt(&ctx, "outputComponents", 0); // RGBA
            out->connected = true;
            setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
            PropSet o;
            ready = ok(p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&o)));
        }
        check(ready, "create the instance, read %s", files[0].c_str());
        if (ready) {
            check(nLayerOptions(ctx) == nLayers[0], "%d layers in the menu (expected %d)", nLayerOptions(ctx), nLayers[0]);
            // a proxy threshold of 1/2: at scale 1, GenericReader::render() doesn't read the file param a second time
            // (for a proxy file), and doesn't assert that it is still the same (another race with a file change, #373)
            {
                ParamRec& r = ctx.params.at("proxyThreshold");
                r.hasOv = true;
                r.ov.d = { 0.5, 0.5 };
            }
            float* const data = reinterpret_cast<float*>(out->buffer.data());
            fillUnwritten(data, (size_t)kW * kH * 4);

            const int kThreads = 4;
            const int kRenders = 100; // per thread
            // isIdentity on the color plane, for the rows [y1, y2)
            auto isIdentity = [&](int y1, int y2, PropSet& io) {
                PropSet ia;
                OfxPropertySetHandle iap = PH(&ia);
                pSetDouble(iap, kOfxPropTime, 0, 1.);
                double rs[2] = { 1., 1. };
                pSetDoubleN(iap, kOfxImageEffectPropRenderScale, 2, rs);
                int win[4] = { 0, y1, kW, y2 };
                pSetIntN(iap, kOfxImageEffectPropRenderWindow, 4, win);
                pSetString(iap, kOfxImageEffectPropFieldToRender, 0, kOfxImageFieldNone);
                pSetInt(iap, kFnOfxImageEffectPropView, 0, 0);
                pSetString(iap, kOfxImageEffectPropIdentityPlane, 0, kFnOfxImagePlaneColour);

                return p->mainEntry(kOfxImageEffectActionIsIdentity, EH(inst), iap, PH(&io));
            };
            // the main thread: the user switches files while the renders run (instanceChanged rebuilds the menu)
            ParamRec& fileParam = ctx.params.at(kOfxImageEffectFileParamName);
            int rebuilds = 0, wrongMenus = 0;
            auto switchFilesWhile = [&](const std::atomic<int>& running) {
                do {
                    const int next = (rebuilds + 1) % 2;
                    {
                        HostWrite lock;
                        fileParam.ov.s = { files[next] };
                    }
                    if (!ok(instanceChanged(p, inst, kOfxImageEffectFileParamName)) || (nLayerOptions(ctx) != nLayers[next])) {
                        ++wrongMenus;
                    }
                    ++rebuilds;
                } while (running > 0);
            };
            std::atomic<int> running(kThreads), renders(0), failedRenders(0), failedIdentities(0);
            std::vector<std::thread> threads;
            for (int t = 0; t < kThreads; ++t) {
                threads.emplace_back([&, t]() {
                    const int y1 = t * kH / kThreads;
                    const int y2 = (t + 1) * kH / kThreads;
                    for (int i = 0; i < kRenders; ++i) {
                        // the color plane is the Color layer (the menu's first option): not an identity
                        PropSet io;
                        if (isIdentity(y1, y2, io) != kOfxStatReplyDefault) {
                            ++failedIdentities;
                        }
                        PropSet ra = makeRenderInArgs(1., kW, kH);
                        int win[4] = { 0, y1, kW, y2 };
                        pSetIntN(PH(&ra), kOfxImageEffectPropRenderWindow, 4, win);
                        if (!ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&ra), nullptr))) {
                            ++failedRenders;
                        }
                        ++renders;
                    }
                    --running;
                });
            }
            switchFilesWhile(running);
            for (std::thread& t : threads) {
                t.join();
            }
            check(failedRenders == 0 && failedIdentities == 0, "%d renders and isIdentity (%d failed renders, %d isIdentity not on the color plane)",
                  (int)renders, (int)failedRenders, (int)failedIdentities);
            check(wrongMenus == 0, "%d menus rebuilt, alternately %d and %d layers (%d wrong)", rebuilds, nLayers[0], nLayers[1], wrongMenus);
            int bad = 0;
            for (int y = 0; y < kH; ++y) {
                for (int x = 0; x < kW; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        const float v = fileValue(x, kH - 1 - y, c);
                        const float* px = data + ((size_t)y * kW + x) * 4 + c;
                        if (isUnwritten(px) || !(std::fabs(*px - v) <= 1e-6f)) {
                            if (bad < 3) {
                                std::printf("  pixel (%d,%d) channel %d: %.9g, expected %.9g\n", x, y, c, *px, v);
                            }
                            ++bad;
                        }
                    }
                }
            }
            check(bad == 0, "the image is the files' color layer (%d wrong values)", bad);
            check(gPersistentError.empty(), "no error message%s%s", gPersistentError.empty() ? "" : ": ", gPersistentError.c_str());

            // the user selects the diffuse layer (in both files): isIdentity on the color plane is an identity on the
            // diffuse plane of the output clip, while the main thread switches files
            // (the menu, rebuilt before the threads start, selects it)
            setOverrideString(&ctx, "outputLayerChoice", "diffuse.RGB");
            const int before = rebuilds;
            std::atomic<int> none(0);
            switchFilesWhile(none);
            std::atomic<int> runningIdentities(kThreads), identities(0), wrongIdentities(0);
            threads.clear();
            for (int t = 0; t < kThreads; ++t) {
                threads.emplace_back([&, t]() {
                    for (int i = 0; i < kRenders; ++i) {
                        PropSet io;
                        const char* plane = "";
                        if (isIdentity(t * kH / kThreads, (t + 1) * kH / kThreads, io) != kOfxStatOK
                            || pGetString(PH(&io), kOfxImageEffectPropIdentityPlane, 0, &plane) != kOfxStatOK
                            || std::string(plane).find("diffuse") == std::string::npos) {
                            ++wrongIdentities;
                        }
                        ++identities;
                    }
                    --runningIdentities;
                });
            }
            switchFilesWhile(runningIdentities);
            for (std::thread& t : threads) {
                t.join();
            }
            check(wrongIdentities == 0 && wrongMenus == 0, "diffuse layer: %d isIdentity, %d menus rebuilt (%d not an identity on the diffuse plane, %d wrong menus)",
                  (int)identities, rebuilds - before, (int)wrongIdentities, wrongMenus);

            std::printf("==== ReadOIIO: subimages that are layers, and pages that are not (#563) ====\n");
            const struct {
                const char* what;
                std::string path;
                std::vector<std::pair<int, int>> sizes;
                std::vector<std::string> names;
                int colourPart;
                int layers;
            } files[] = {
                { "a pyramid TIFF (4 pages that halve, no names)", dir + "/pyramid.tif", { { 64, 48 }, { 32, 24 }, { 16, 12 }, { 8, 6 } }, { }, 0, 1 },
                { "a multi-page TIFF (3 pages of the same size, no names)", dir + "/pages.tif", { { 32, 32 }, { 32, 32 }, { 32, 32 } }, { }, 0, 1 },
                { "a 2-part OpenEXR file (parts rgba and aov)", dir + "/parts.exr", { { 32, 32 }, { 32, 32 } }, { "rgba", "aov" }, 0, 2 },
                // (as WriteOIIO's Split Views,Layers wrote it when the host gave the colour plane last: OpenImageIO
                // names the parts)
                { "a 2-part OpenEXR file, the colour in the second part (parts subimage00 and subimage01)", dir + "/parts2.exr", { { 32, 32 }, { 32, 32 } },
                  { "subimage00", "subimage01" }, 1, 2 },
            };
            for (const auto& f : files) {
                if (!writeSubimages(f.path, f.sizes, f.names, f.colourPart)) {
                    check(false, "%s: write it", f.what);
                    continue;
                }
                {
                    HostWrite lock;
                    fileParam.ov.s = { f.path };
                }
                const bool changed = ok(instanceChanged(p, inst, kOfxImageEffectFileParamName));
                check(changed && (nLayerOptions(ctx) == f.layers), "%s: %d layer(s) in the menu (expected %d)", f.what, nLayerOptions(ctx), f.layers);
                // (the R, G, B without a layer are the Color layer, whatever the name of their part, and it is the
                // first option, the default)
                const std::string first = layerOption(ctx, 0);
                check(first == "Color.RGB", "%s: the first option is %s (expected Color.RGB)", f.what, first.c_str());
            }

            std::printf("==== ReadOIIO: a multi-part stereo file, and the layers that Natron 2.5.0 saved ====\n");
            const std::string stereo = dir + "/stereo.exr";
            if (writeStereo(stereo)) {
                // the layer saved in a project, and the option that it selects
                const struct {
                    const char* saved;
                    const char* option;
                } layers[] = {
                    { "depth.Z", "depth.Z" },
                    { "depth.left.Z", "depth.Z" }, // (Natron 2.5.0: the layer of each part, with its view)
                    { "depth.right.Z", "depth.Z" },
                    { "deep.right.RGBAZ", "deep.RGBA" }, // (it read the first 4 channels)
                    { "rgba.right.RGBA", "Color.RGBA" }, // (not found: the first option)
                    { "depth.left.RGB", "Color.RGBA" }, // (likewise: not the channels of that part)
                };
                for (const auto& l : layers) {
                    setOverrideString(&ctx, "outputLayerChoice", l.saved);
                    {
                        HostWrite lock;
                        fileParam.ov.s = { stereo };
                    }
                    const bool changed = ok(instanceChanged(p, inst, kOfxImageEffectFileParamName));
                    const ParamRec& menu = ctx.params.at("outputLayer");
                    const std::string option = menu.ov.i.empty() ? std::string() : layerOption(ctx, menu.ov.i[0]);
                    const ParamRec& name = ctx.params.at("outputLayerChoice");
                    const std::string saved = name.ov.s.empty() ? std::string() : name.ov.s[0];
                    check(changed && (nLayerOptions(ctx) == 4) && (option == l.option) && (saved == l.option),
                          "a project with the layer %s: %d layers in the menu (expected 4), %s selected and %s saved (expected %s)", l.saved,
                          nLayerOptions(ctx), option.c_str(), saved.c_str(), l.option);
                }
                // and in a new instance, as when a project is loaded
                setOverrideString(&ctx, "outputLayerChoice", "depth.right.Z");
                Effect loaded;
                loaded.delegate = &ctx;
                setInstanceProps(loaded, kW, kH, 1, kOfxImageEffectContextReader);
                const bool loadedOk = ok(p->mainEntry(kOfxActionCreateInstance, EH(loaded), nullptr, nullptr));
                const ParamRec& menu = ctx.params.at("outputLayer");
                const std::string option = menu.ov.i.empty() ? std::string() : layerOption(ctx, menu.ov.i[0]);
                check(loadedOk && (option == "depth.Z"), "an instance created with the layer depth.right.Z: %s selected (expected depth.Z)", option.c_str());
                if (loadedOk) {
                    p->mainEntry(kOfxActionDestroyInstance, EH(loaded), nullptr, nullptr);
                }
            } else {
                check(false, "write %s", stereo.c_str());
            }
        }
        if (created) {
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
    status = gFailures ? 1 : 0;
    std::printf("%s (%d failure%s)\n", gFailures ? "FAIL" : "PASS", gFailures, gFailures == 1 ? "" : "s");

    return status;
}
