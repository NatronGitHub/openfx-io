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
 * oiio_colorspace_test — the Input Colorspace that ReadOIIO picks from the oiio:ColorSpace of a file (a Color Interop
 * ID, as OpenImageIO 3 names it), and the pixels it renders (#644). The HDR image of an Ultra HDR JPEG file is linear
 * Rec. 709, Display P3 or Rec. 2020 (lin_rec709_scene, lin_p3d65_scene, lin_rec2020_scene); ReadOIIO read the last two
 * as Linear (Rec. 709 primaries) when the OCIO config had no colorspace of that name. Now it finds the colorspace of the
 * config that is the same (by name or alias, by Color Interop ID, or as OCIO's IdentifyBuiltinColorSpace() identifies
 * it with that of its built-in config), also for the sRGB and gamma files of OpenImageIO 3 (srgb_rec709_scene,
 * g22_rec709_scene). If there is none, it keeps the guess (from the bit depth, or the default Input Colorspace) with a
 * persistent warning, set when the file is set and after each render, until the user sets the Input Colorspace (even
 * to the guess).
 *
 * The decision comes from oiio:ColorSpace, not from the file format: the files are OpenEXR files written with OpenEXR,
 * with the attributes that OpenImageIO 3 (colorInteropID) and 2.5 (oiio:ColorSpace) read it from, and Ultra HDR JPEG
 * files when OpenImageIO writes them and reads their oiio:ColorSpace back (else a SKIP line: an OpenImageIO without
 * libuhdr, or without the colorspace of the HDR image in its JPEG reader).
 * The configs: OCIO's built-in ocio://default (names and aliases are the Color Interop IDs), a copy of it without the
 * aliases (Color Interop IDs only), the built-in studio config for OCIO 2.1 (neither: IdentifyBuiltinColorSpace()),
 * the ACES 1.2 config of OpenColorIO-Configs (an OCIO 1 config, also IdentifyBuiltinColorSpace(); a SKIP line unless
 * $IO_TEST_ACES_1_2_OCIO is its config.ocio) and $OCIO, tests/test.ocio (none: the warning). The pixels are checked
 * against the conversion that OCIO computes from the expected Input Colorspace to the Output Colorspace of the
 * instance, except in tests/test.ocio, whose colorspaces are all the identity.
 *
 * Usage: oiio_colorspace_test <scratch dir>   (needs $OCIO, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <ImfHeader.h>
#include <ImfRgbaFile.h>
#include <ImfStringAttribute.h>
#include <OpenColorIO/OpenColorIO.h>
#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace OCIO = OCIO_NAMESPACE;

namespace {

// (libultrahdr encodes images of at least 8x8 pixels)
const int kW = 8;
const int kH = 8;
// the colors of the files, one per pixel in turn: saturated colors, which a change of primaries changes, and white
const float kColors[4][3] = { { 0.7f, 0.4f, 0.02f }, { 0.02f, 0.6f, 0.2f }, { 0.3f, 0.02f, 0.5f }, { 1.f, 1.f, 1.f } };

// the RGBA pixels of the files (alpha 1)
std::vector<float>
filePixels()
{
    std::vector<float> px;
    for (int i = 0; i < kW * kH; ++i) {
        px.insert(px.end(), kColors[i % 4], kColors[i % 4] + 3);
        px.push_back(1.f);
    }

    return px;
}

std::string
persistentWarning()
{
    std::lock_guard<std::mutex> lock(gMessagesMutex);

    return gPersistentWarning;
}

// writes the pixels to the OpenEXR file path, with OpenEXR: OpenImageIO's writer keeps oiio:ColorSpace only as the
// colorInteropID attribute, which only OpenImageIO 3.1 and later write and read (OpenImageIO 3.2.3
// src/openexr.imageio/exrinput.cpp:774-786), while OpenImageIO 2.5 reads a string attribute named oiio:ColorSpace
// (it copies the header attributes over its default "Linear"). False if it can't be written.
bool
writeEXR(const std::string& path, const char* colorspace)
{
    const std::vector<float> px = filePixels();
    std::vector<Imf::Rgba> rgba;
    for (int i = 0; i < kW * kH; ++i) {
        rgba.emplace_back(px[i * 4 + 0], px[i * 4 + 1], px[i * 4 + 2], px[i * 4 + 3]);
    }
    try {
        Imf::Header header(kW, kH);
        header.insert("colorInteropID", Imf::StringAttribute(colorspace));
        header.insert("oiio:ColorSpace", Imf::StringAttribute(colorspace));
        Imf::RgbaOutputFile file(path.c_str(), header, Imf::WRITE_RGBA);
        file.setFrameBuffer(rgba.data(), 1, kW);
        file.writePixels(kH);
    } catch (const std::exception& e) {
        std::printf("  cannot write %s: %s\n", path.c_str(), e.what());

        return false;
    }

    return true;
}

// writes the pixels to path, with oiio:ColorSpace colorspace (an Ultra HDR JPEG file if ultraHDR, else OpenEXR); false
// if it can't
bool
writeFile(const std::string& path, const char* colorspace, bool ultraHDR)
{
    if (!ultraHDR) {
        return writeEXR(path, colorspace);
    }
    OIIO::ImageSpec spec(kW, kH, 4, OIIO::TypeDesc::HALF);
    spec.alpha_channel = 3;
    spec.attribute("oiio:ColorSpace", colorspace);
    spec.attribute("jpeg:ultrahdr", 1);
    auto out = OIIO::ImageOutput::create(path);
    const bool written = out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, filePixels().data());
    if (!out || !out->close() || !written) {
        std::printf("  cannot write %s: %s\n", path.c_str(), out ? out->geterror().c_str() : OIIO::geterror().c_str());

        return false;
    }

    return true;
}

// the RGBA pixels of path as OpenImageIO reads them, and its oiio:ColorSpace; false if it can't be read
bool
readFile(const std::string& path, std::vector<float>* pixels, std::string* colorspace, OIIO::TypeDesc* format)
{
    auto in = OIIO::ImageInput::open(path);
    if (!in || (in->spec().width != kW) || (in->spec().height != kH) || (in->spec().nchannels < 3)) {
        (void)OIIO::geterror();

        return false;
    }
    const int n = in->spec().nchannels;
    std::vector<float> px((size_t)kW * kH * n);
    if (!in->read_image(0, 0, 0, n, OIIO::TypeDesc::FLOAT, px.data())) {
        (void)in->geterror();

        return false;
    }
    pixels->assign((size_t)kW * kH * 4, 1.f);
    for (int i = 0; i < kW * kH; ++i) {
        for (int c = 0; c < std::min(n, 4); ++c) {
            (*pixels)[i * 4 + c] = px[i * n + c];
        }
    }
    *colorspace = in->spec().get_string_attribute("oiio:ColorSpace");
    *format = in->spec().format;

    return true;
}

// a render of the whole image as RGBA float; false on failure
bool
render(OfxPlugin* p, Effect& inst, Clip* out, std::vector<float>* pixels)
{
    setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    float* const data = reinterpret_cast<float*>(out->buffer.data());
    fillUnwritten(data, (size_t)kW * kH * 4);
    PropSet ra = makeRenderInArgs(1., kW, kH);
    if (!ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&ra), nullptr))) {
        std::printf("  render failed: %s\n", persistentError().c_str());

        return false;
    }
    pixels->assign(data, data + kW * kH * 4);

    return true;
}

// the pixels converted by config from inputSpace to outputSpace
std::vector<float>
convert(const std::string& configName, const std::string& inputSpace, const std::string& outputSpace, std::vector<float> pixels)
{
    const OCIO::ConstConfigRcPtr config = OCIO::Config::CreateFromFile(configName.c_str());
    const OCIO::ConstCPUProcessorRcPtr cpu = config->getProcessor(inputSpace.c_str(), outputSpace.c_str())->getDefaultCPUProcessor();
    OCIO::PackedImageDesc img(pixels.data(), kW, kH, 4);
    cpu->apply(img);

    return pixels;
}

// the largest difference between a and b (infinity if a component is not a number or their sizes differ)
float
maxDifference(const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.size() != b.size()) {
        return INFINITY;
    }
    float d = 0.f;
    for (size_t i = 0; i < a.size(); ++i) {
        const float di = std::fabs(a[i] - b[i]);
        d = (di <= d) ? d : di; // (a NaN gives NaN, then infinity below)
    }

    return (d == d) ? d : INFINITY;
}

struct Case {
    const char* config; // the OCIO config of the instance (empty: $OCIO)
    const char* fileColorspace; // the oiio:ColorSpace of the file
    const char* inputSpace; // the expected Input Colorspace (nullptr: the default one)
    bool warning; // the warning that the file's colorspace is not in the config is expected
};

// the configs of the cases, besides $OCIO and $IO_TEST_ACES_1_2_OCIO
std::string gInteropOnlyConfig; // (written by writeInteropOnlyConfig())
const char* const kBuiltin = "ocio://default";
const char* const kStudioV21 = "ocio://studio-config-v1.0.0_aces-v1.3_ocio-v2.1";

// a copy of ocio://default without the aliases of its colorspaces, which are their Color Interop IDs: only the Color
// Interop IDs name them; false if it can't be written
bool
writeInteropOnlyConfig(const std::string& path)
{
    const OCIO::ConfigRcPtr config = OCIO::Config::CreateFromFile(kBuiltin)->createEditableCopy();
    const int n = config->getNumColorSpaces(OCIO::SEARCH_REFERENCE_SPACE_ALL, OCIO::COLORSPACE_ALL);
    std::vector<OCIO::ColorSpaceRcPtr> spaces;
    for (int i = 0; i < n; ++i) {
        const char* name = config->getColorSpaceNameByIndex(OCIO::SEARCH_REFERENCE_SPACE_ALL, OCIO::COLORSPACE_ALL, i);
        spaces.push_back(config->getColorSpace(name)->createEditableCopy());
        spaces.back()->clearAliases();
    }
    for (const OCIO::ColorSpaceRcPtr& cs : spaces) {
        config->addColorSpace(cs); // (replaces the colorspace of that name)
    }
    std::ofstream f(path);
    config->serialize(f);

    return (bool)f;
}

void
testCase(OfxPlugin* p, const std::string& dir, const Case& c, bool ultraHDR)
{
    const std::string configName = *c.config ? c.config : std::getenv("OCIO");
    std::printf("==== %s %s in %s ====\n", ultraHDR ? "Ultra HDR JPEG" : "OpenEXR", c.fileColorspace, configName.c_str());
    const std::string path = dir + "/" + c.fileColorspace + (ultraHDR ? ".jpg" : ".exr");
    const ScopedRemove remove({ path });
    std::vector<float> filePixels;
    std::string readColorspace;
    OIIO::TypeDesc format;
    if (!writeFile(path, c.fileColorspace, ultraHDR) || !readFile(path, &filePixels, &readColorspace, &format)) {
        check(false, "write and read the file");

        return;
    }
    check(readColorspace == c.fileColorspace, "oiio:ColorSpace of the file: %s (expected %s)", readColorspace.c_str(), c.fileColorspace);
    Effect ctx, inst;
    {
        PropSet inArgs;
        pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextReader);
        if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
            check(false, "describeInContext");

            return;
        }
    }
    if (*c.config) {
        setOverrideString(&ctx, "ocioConfigFile", c.config); // (loaded when the instance is created)
    }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, path);
    setOverrideInt(&ctx, "filePremult", 1);
    setOverrideInt(&ctx, "outputPremult", 1);
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "createInstance");

        return;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    // the user sets the file: ReadOIIO guesses the Input Colorspace (guessParamsFromFilename)
    if (out && ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
        out->connected = true;
        setOverrideInt(&ctx, "outputComponents", 0); // RGBA
        const std::string inputSpace = paramString(&ctx.params.at("ocioInputSpace"));
        const std::string outputSpace = paramString(&ctx.params.at("ocioOutputSpace"));
        // (the name, or an alias of it, as a name that the file gives that is an alias)
        const OCIO::ConstConfigRcPtr config = OCIO::Config::CreateFromFile(configName.c_str());
        const char* wantSpace = c.inputSpace;
        if (!wantSpace) {
            pGetString(PH(ctx.params.at("ocioInputSpace").props), kOfxParamPropDefault, 0, &wantSpace);
        }
        const char* const canonical = config->getCanonicalName(inputSpace.c_str());
        const char* const wantCanonical = config->getCanonicalName(wantSpace);
        check(*canonical && !std::strcmp(canonical, wantCanonical), "Input Colorspace: %s (expected %s)", inputSpace.c_str(), wantSpace);
        const std::string guessWarning = persistentWarning();
        check(guessWarning.empty() != c.warning, "warning when the file is set: %s", guessWarning.empty() ? "(none)" : guessWarning.c_str());
        std::vector<float> px;
        const bool rendered = render(p, inst, out, &px);
        if (*c.config) {
            const std::vector<float> want = convert(configName, wantSpace, outputSpace, filePixels);
            const float diff = maxDifference(px, want);
            check(rendered && (diff <= 1e-4f), "pixels, %s to %s: largest difference %g with OCIO's conversion", wantSpace, outputSpace.c_str(), diff);
        } else {
            // (tests/test.ocio: every colorspace is the identity)
            check(rendered, "render");
        }
        const std::string renderWarning = persistentWarning();
        check(renderWarning.empty() != c.warning, "warning after a render: %s", renderWarning.empty() ? "(none)" : renderWarning.c_str());
        if (c.warning) {
            check(renderWarning.find(c.fileColorspace) != std::string::npos, "the warning names %s", c.fileColorspace);
            // the user sets the Input Colorspace, to the guess itself: a render no longer warns
            setOverrideString(&ctx, "ocioInputSpace", inputSpace);
            check(ok(instanceChanged(p, inst, "ocioInputSpace")), "set the Input Colorspace");
            const bool renderedUser = render(p, inst, out, &px);
            const std::string userWarning = persistentWarning();
            check(renderedUser && userWarning.empty(), "no warning after a render with the Input Colorspace %s set by the user: %s", inputSpace.c_str(),
                  userWarning.empty() ? "(none)" : userWarning.c_str());
        }
    } else {
        check(false, "set the file: %s", persistentError().c_str());
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

} // namespace

int
main(int argc,
     char** argv)
{
    if ((argc != 2) || !std::getenv("OCIO")) {
        std::printf("usage: %s <scratch dir>, with $OCIO set (see tests/CMakeLists.txt)\n", argv[0]);

        return 2;
    }
    const std::string dir = argv[1];
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // (the output before a crash)
    gInteropOnlyConfig = dir + "/interop_only.ocio";
    const ScopedRemove removeConfig({ gInteropOnlyConfig });
    if (!writeInteropOnlyConfig(gInteropOnlyConfig)) {
        std::printf("FAIL: cannot write %s\n", gInteropOnlyConfig.c_str());

        return 1;
    }
    initHost();
    OfxPlugin* p = findPlugin("fr.inria.openfx.ReadOIIO");
    if (!p) {
        std::printf("FAIL: fr.inria.openfx.ReadOIIO not found\n");

        return 1;
    }
    Effect desc, ctx;
    if (loadAndDescribe(p, desc, ctx, kOfxImageEffectContextReader) != 0) {
        std::printf("FAIL: load/describe\n");

        return 1;
    }
    const char* const interopOnly = gInteropOnlyConfig.c_str();
    const Case cases[] = {
        // names and aliases
        { kBuiltin, "lin_p3d65_scene", "Linear P3-D65", false },
        { kBuiltin, "lin_rec2020_scene", "Linear Rec.2020", false },
        { kBuiltin, "lin_rec709_scene", "Linear Rec.709 (sRGB)", false },
        // Color Interop IDs
        { interopOnly, "lin_p3d65_scene", "Linear P3-D65", false },
        { interopOnly, "lin_rec2020_scene", "Linear Rec.2020", false },
        // identified by OCIO (and Linear Rec.709, not the scene_linear role, ACEScg)
        { kStudioV21, "lin_p3d65_scene", "Linear P3-D65", false },
        { kStudioV21, "lin_rec2020_scene", "Linear Rec.2020", false },
        { kStudioV21, "lin_rec709_scene", "Linear Rec.709 (sRGB)", false },
        // the sRGB and gamma files of OpenImageIO 3 (the old names of OpenImageIO 2 are not in this config)
        { kStudioV21, "srgb_rec709_scene", "sRGB - Texture", false },
        { kStudioV21, "g22_rec709_scene", "Gamma 2.2 Rec.709 - Texture", false },
        // none: the scene_linear role (the guess from the bit depth, half float), with the warning; lin_rec709_scene is
        // still Linear, srgb_rec709_scene sRGB, without a warning; a gamma 2.4 (no Gamma2.4 colorspace: the guess from
        // the bit depth) and AdobeRGB (not in the config: the default Input Colorspace), with the warning
        { "", "lin_p3d65_scene", OCIO::ROLE_SCENE_LINEAR, true },
        { "", "lin_rec2020_scene", OCIO::ROLE_SCENE_LINEAR, true },
        { "", "lin_rec709_scene", OCIO::ROLE_SCENE_LINEAR, false },
        { "", "srgb_rec709_scene", "sRGB", false },
        { "", "g24_rec709_scene", OCIO::ROLE_SCENE_LINEAR, true },
        { "", "g22_adobergb_scene", nullptr, true },
    };
    for (const Case& c : cases) {
        testCase(p, dir, c, false);
    }
    int skipped = 0;
    // the ACES 1.2 config (OCIO 1, colorspaces without Color Interop IDs or such aliases): identified by OCIO
    const char* const aces12 = std::getenv("IO_TEST_ACES_1_2_OCIO");
    if (aces12 && *aces12) {
        const Case acesCases[] = {
            { aces12, "lin_p3d65_scene", "Utility - Linear - P3-D65", false },
            { aces12, "lin_rec709_scene", "Utility - Linear - Rec.709", false },
            { aces12, "srgb_rec709_scene", "Input - Generic - sRGB - Texture", false },
        };
        for (const Case& c : acesCases) {
            testCase(p, dir, c, false);
        }
    } else {
        std::printf("SKIP: the ACES 1.2 config: $IO_TEST_ACES_1_2_OCIO is not set (the config.ocio of OpenColorIO-Configs' "
                    "aces_1.2, with its luts; IO_TESTS_ACES_1_2_CONFIG in CMake)\n");
        ++skipped;
    }
    // Ultra HDR JPEG files, if OpenImageIO writes them and reads the colorspace of their HDR image
    {
        const std::string probe = dir + "/probe_uhdr.jpg";
        const ScopedRemove remove({ probe });
        std::vector<float> px;
        std::string cs;
        OIIO::TypeDesc format;
        const bool uhdr = writeFile(probe, "lin_p3d65_scene", true) && readFile(probe, &px, &cs, &format)
            && (format == OIIO::TypeDesc::HALF) && (cs == "lin_p3d65_scene");
        if (uhdr) {
            for (const Case& c : cases) {
                if (!std::strcmp(c.fileColorspace, "lin_p3d65_scene") || !std::strcmp(c.fileColorspace, "lin_rec2020_scene")) {
                    testCase(p, dir, c, true);
                }
            }
        } else {
            std::printf("SKIP: Ultra HDR JPEG files: OpenImageIO %s does not write them, or does not read the colorspace of "
                        "their HDR image (read back: %s, oiio:ColorSpace \"%s\"; it needs libuhdr)\n",
                        OIIO_VERSION_STRING, format.c_str(), cs.c_str());
            ++skipped;
        }
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf("%s (%d failure%s", gFailures ? "FAIL" : "PASS", gFailures, gFailures == 1 ? "" : "s");
    if (skipped) {
        std::printf(", %d part%s skipped", skipped, skipped == 1 ? "" : "s");
    }
    std::printf(")\n");

    return gFailures ? 1 : 0;
}
