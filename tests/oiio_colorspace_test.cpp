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
 * oiio_colorspace_test — the File Colorspace (the ocioInputSpace param, its Input Colorspace below) that ReadOIIO
 * picks from the oiio:ColorSpace of a file (a Color Interop ID, as OpenImageIO 3 names it), and the pixels it renders
 * (#644). The HDR image of an Ultra HDR JPEG file is linear
 * Rec. 709, Display P3 or Rec. 2020 (lin_rec709_scene, lin_p3d65_scene, lin_rec2020_scene); ReadOIIO read the last two
 * as Linear (Rec. 709 primaries) when the OCIO config had no colorspace of that name. Now it finds the colorspace of the
 * config that is the same (by name or alias, by Color Interop ID, or as OCIO's IdentifyBuiltinColorSpace() identifies
 * it with that of its built-in config), also for the sRGB and gamma files of OpenImageIO 3 (srgb_rec709_scene,
 * g22_rec709_scene). If there is none, it reads the file as the guess from its bit depth (sRGB for an 8-bit file, the
 * scene_linear role for a float one; the default Input Colorspace if the config lacks that too), with a persistent
 * warning that names the File Colorspace, set when the file is set and after each render, until the user sets the
 * Input Colorspace (even to the guess). The same for a file without oiio:ColorSpace whose photoshop:ICCProfile ReadOIIO
 * knows (e.g. "HDTV (Rec. 709)", read as Rec709).
 *
 * The decision comes from oiio:ColorSpace, not from the file format: the files are OpenEXR files written with OpenEXR,
 * with the attributes that OpenImageIO 3 (colorInteropID) and 2.5 (oiio:ColorSpace) read it from, and Ultra HDR JPEG
 * files when OpenImageIO writes them and reads their oiio:ColorSpace back (else a SKIP line: an OpenImageIO without
 * libuhdr, or without the colorspace of the HDR image in its JPEG reader), an 8-bit PPM file, which OpenImageIO reads
 * as Rec709 (else a SKIP line), and an 8-bit TIFF file with an XMP photoshop:ICCProfile.
 * The configs: OCIO's built-in ocio://default (names and aliases are the Color Interop IDs), a copy of it without the
 * aliases (Color Interop IDs only), the built-in studio config for OCIO 2.1 (neither: IdentifyBuiltinColorSpace()),
 * the ACES 1.2 config of OpenColorIO-Configs (an OCIO 1 config, also IdentifyBuiltinColorSpace(); a SKIP line unless
 * $IO_TEST_ACES_1_2_OCIO is its config.ocio), $OCIO, tests/test.ocio (none: the warning; its rec709 for the TIFF
 * file, without a warning), a copy of it without its rec709 colorspace (for the PPM and TIFF files: the warning), and
 * tests/ocio_default/natron_names.ocio ($IO_TEST_NATRON_NAMES_OCIO), with the names of Natron 2.6's natron config, which
 * ReadOIIO finds through GenericOCIO's usual names (AdobeRGB D65 Compatible Space for an AdobeRGB file).
 * The pixels are checked against the conversion that OCIO computes from the expected Input Colorspace to the Output
 * Colorspace of the instance; in tests/test.ocio and its copy, whose colorspaces are all the identity, that checks only
 * the render, and the Input Colorspace check is the assertion.
 *
 * $OIIO_COLORSPACE_REQUIRE_UHDR=1: the Ultra HDR JPEG part fails instead of its SKIP line (the linux-natron job, whose
 * SDK's OpenImageIO has libuhdr).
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
#include <cctype>
#include <cmath>
#include <cstdint>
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

// the files of the cases
enum class Format {
    EXR, // half float OpenEXR, with oiio:ColorSpace (writeEXR())
    UltraHDR, // Ultra HDR JPEG (half float), with oiio:ColorSpace
    PPM, // 8-bit RGB PPM, which OpenImageIO reads as Rec709, whatever colorspace it is written with
    TIFFICC, // 8-bit RGB TIFF with the colorspace as its XMP photoshop:ICCProfile, without oiio:ColorSpace (writeTIFFICC())
};

const char*
extension(Format format)
{
    switch (format) {
    case Format::EXR:
        return ".exr";
    case Format::UltraHDR:
        return ".jpg";
    case Format::PPM:
        return ".ppm";
    case Format::TIFFICC:
        return ".tif";
    }

    return "";
}

const char*
formatName(Format format)
{
    switch (format) {
    case Format::EXR:
        return "OpenEXR";
    case Format::UltraHDR:
        return "Ultra HDR JPEG";
    case Format::PPM:
        return "8-bit PPM";
    case Format::TIFFICC:
        return "8-bit TIFF with an ICC profile name";
    }

    return "";
}

// writes the pixels to path, an uncompressed 8-bit RGB TIFF file whose XMP packet has the property photoshop:ICCProfile
// iccProfile, as Photoshop writes it (OpenImageIO's TIFF writer writes no such XMP property), and no Exif (so that
// OpenImageIO's TIFF reader sets no oiio:ColorSpace, OpenImageIO 3.2.3 src/tiff.imageio/tiffinput.cpp:1538-1541,
// and reads the XMP property as photoshop:ICCProfile, src/libOpenImageIO/xmp.cpp:457-458). The rdf:Description
// element has an end tag, not "/>": OpenImageIO 2.5 decodes only what lies between "<rdf:Description" and
// "</rdf:Description>" (2.5.19.1 src/libOpenImageIO/xmp.cpp:416-426 and 554-556). False if it can't be written
bool
writeTIFFICC(const std::string& path, const char* iccProfile)
{
    const std::string xmp = std::string("<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
                                        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                                        "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description "
                                        "rdf:about=\"\" xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\" "
                                        "photoshop:ICCProfile=\"")
        + iccProfile + "\"></rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";
    const std::vector<float> px = filePixels();
    std::vector<unsigned char> rgb;
    for (int i = 0; i < kW * kH; ++i) {
        for (int c = 0; c < 3; ++c) {
            rgb.push_back((unsigned char)std::lround(px[i * 4 + c] * 255.f));
        }
    }
    // little-endian TIFF: header, one IFD, then BitsPerSample, the pixels and the XMP packet
    struct Entry {
        uint16_t tag, type; // (type 1: BYTE, 3: SHORT, 4: LONG)
        uint32_t count, value;
    };
    const uint32_t nEntries = 11;
    const uint32_t bitsOffset = 8 + 2 + 12 * nEntries + 4;
    const uint32_t pixelsOffset = bitsOffset + 6;
    const uint32_t xmpOffset = pixelsOffset + (uint32_t)rgb.size();
    const Entry entries[nEntries] = {
        { 256, 3, 1, (uint32_t)kW }, // ImageWidth
        { 257, 3, 1, (uint32_t)kH }, // ImageLength
        { 258, 3, 3, bitsOffset }, // BitsPerSample
        { 259, 3, 1, 1 }, // Compression: none
        { 262, 3, 1, 2 }, // PhotometricInterpretation: RGB
        { 273, 4, 1, pixelsOffset }, // StripOffsets
        { 277, 3, 1, 3 }, // SamplesPerPixel
        { 278, 3, 1, (uint32_t)kH }, // RowsPerStrip
        { 279, 4, 1, (uint32_t)rgb.size() }, // StripByteCounts
        { 284, 3, 1, 1 }, // PlanarConfiguration: contiguous
        { 700, 1, (uint32_t)xmp.size(), xmpOffset }, // XMLPacket (XMP)
    };
    std::string file("II*\0", 4);
    auto put = [&file](uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) {
            file.push_back((char)((v >> (8 * i)) & 0xff));
        }
    };
    put(8, 4); // (the IFD)
    put(nEntries, 2);
    for (const Entry& e : entries) {
        put(e.tag, 2);
        put(e.type, 2);
        put(e.count, 4);
        put(e.value, 4); // (a single SHORT is in the first 2 bytes, little-endian)
    }
    put(0, 4); // (no next IFD)
    put(8, 2);
    put(8, 2);
    put(8, 2);
    file.append(rgb.begin(), rgb.end());
    file += xmp;
    std::ofstream f(path, std::ios::binary);
    f << file;

    return (bool)f;
}

// writes the pixels to path, as format, with oiio:ColorSpace colorspace (the ICC profile name for TIFFICC); false if
// it can't
bool
writeFile(const std::string& path, const char* colorspace, Format format)
{
    if (format == Format::EXR) {
        return writeEXR(path, colorspace);
    }
    if (format == Format::TIFFICC) {
        return writeTIFFICC(path, colorspace);
    }
    const bool ultraHDR = (format == Format::UltraHDR);
    OIIO::ImageSpec spec(kW, kH, ultraHDR ? 4 : 3, ultraHDR ? OIIO::TypeDesc::HALF : OIIO::TypeDesc::UINT8);
    spec.alpha_channel = ultraHDR ? 3 : -1;
    spec.attribute("oiio:ColorSpace", colorspace);
    if (ultraHDR) {
        spec.attribute("jpeg:ultrahdr", 1);
    }
    auto out = OIIO::ImageOutput::create(path);
    // (RGB of the RGBA pixels for a PPM file)
    const bool written = out && out->open(path, spec)
        && out->write_image(OIIO::TypeDesc::FLOAT, filePixels().data(), 4 * sizeof(float));
    if (!out || !out->close() || !written) {
        std::printf("  cannot write %s: %s\n", path.c_str(), out ? out->geterror().c_str() : OIIO::geterror().c_str());

        return false;
    }

    return true;
}

// the RGBA pixels of path as OpenImageIO reads them, and its oiio:ColorSpace (else its photoshop:ICCProfile, the two
// that ReadOIIO reads); false if it can't be read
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
    if (colorspace->empty()) {
        *colorspace = in->spec().get_string_attribute("photoshop:ICCProfile");
    }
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
std::string gNoRec709Config; // (written by writeNoRec709Config())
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

// a copy of $OCIO (tests/test.ocio) without its rec709 colorspace: a config with sRGB but without a Rec. 709 curve
// (none of the names that ReadOIIO maps Rec709 to); false, with a FAIL line, if it can't be written
bool
writeNoRec709Config(const std::string& path)
{
    try {
        const OCIO::ConfigRcPtr config = OCIO::Config::CreateFromFile(std::getenv("OCIO"))->createEditableCopy();
        config->removeColorSpace("rec709");
        if (config->getColorSpace("Rec709") || !config->getColorSpace("sRGB")) {
            std::printf("FAIL: $OCIO (%s) still has Rec709 without its rec709 colorspace, or has no sRGB\n", std::getenv("OCIO"));

            return false;
        }
        std::ofstream f(path);
        config->serialize(f);
        if (!f) {
            std::printf("FAIL: cannot write %s\n", path.c_str());

            return false;
        }
    } catch (const OCIO::Exception& e) {
        std::printf("FAIL: the copy of $OCIO (%s) without rec709: %s\n", std::getenv("OCIO"), e.what());

        return false;
    }

    return true;
}

void
testCase(OfxPlugin* p, const std::string& dir, const Case& c, Format fileFormat)
{
    const std::string configName = *c.config ? c.config : std::getenv("OCIO");
    std::printf("==== %s %s in %s ====\n", formatName(fileFormat), c.fileColorspace, configName.c_str());
    // (the file name: the colorspace, without spaces or parentheses, e.g. of an ICC profile name)
    std::string stem = c.fileColorspace;
    std::replace_if(stem.begin(), stem.end(), [](char ch) { return !std::isalnum((unsigned char)ch); }, '_');
    const std::string path = dir + "/" + stem + extension(fileFormat);
    const ScopedRemove remove({ path });
    std::vector<float> filePixels;
    std::string readColorspace;
    OIIO::TypeDesc format;
    if (!writeFile(path, c.fileColorspace, fileFormat) || !readFile(path, &filePixels, &readColorspace, &format)) {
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
            // (in tests/test.ocio and its copies every colorspace is the identity: there the Input Colorspace check
            // above is the assertion)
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
            // the param is shown to the user as "File Colorspace" (GenericReader's label)
            check(renderWarning.find("File Colorspace") != std::string::npos, "the warning names the File Colorspace param");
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
    gNoRec709Config = dir + "/no_rec709.ocio";
    const ScopedRemove removeConfig({ gInteropOnlyConfig, gNoRec709Config });
    if (!writeInteropOnlyConfig(gInteropOnlyConfig)) {
        std::printf("FAIL: cannot write %s\n", gInteropOnlyConfig.c_str());

        return 1;
    }
    if (!writeNoRec709Config(gNoRec709Config)) {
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
        // still Linear, srgb_rec709_scene sRGB, without a warning; a gamma 2.4 (no Gamma2.4 colorspace) and AdobeRGB
        // (not in the config), with the warning
        { "", "lin_p3d65_scene", OCIO::ROLE_SCENE_LINEAR, true },
        { "", "lin_rec2020_scene", OCIO::ROLE_SCENE_LINEAR, true },
        { "", "lin_rec709_scene", OCIO::ROLE_SCENE_LINEAR, false },
        { "", "srgb_rec709_scene", "sRGB", false },
        { "", "g24_rec709_scene", OCIO::ROLE_SCENE_LINEAR, true },
        { "", "g22_adobergb_scene", OCIO::ROLE_SCENE_LINEAR, true },
    };
    for (const Case& c : cases) {
        testCase(p, dir, c, Format::EXR);
    }
    // the names of Natron 2.6's natron config ($IO_TEST_NATRON_NAMES_OCIO, tests/ocio_default/natron_names.ocio, which
    // has no Color Interop IDs or interchange roles), through GenericOCIO::colorspaceNameInConfig(): an AdobeRGB file is
    // AdobeRGB D65 Compatible Space, without a warning (before: the guess from the bit depth, with the warning), an
    // sRGB one sRGB D65
    {
        const char* const natronNames = std::getenv("IO_TEST_NATRON_NAMES_OCIO");
        if (natronNames && *natronNames) {
            const Case natronCases[] = {
                { natronNames, "g22_adobergb_scene", "AdobeRGB D65 Compatible Space", false },
                { natronNames, "srgb_rec709_scene", "sRGB D65", false },
            };
            for (const Case& c : natronCases) {
                testCase(p, dir, c, Format::EXR);
            }
        } else {
            check(false, "$IO_TEST_NATRON_NAMES_OCIO is set (tests/ocio_default/natron_names.ocio, see tests/CMakeLists.txt)");
        }
    }
    int skipped = 0;
    // 8-bit files whose colorspace the config lacks: the guess from the bit depth, sRGB (not the default Input
    // Colorspace, linear), with the warning. OpenImageIO 3.2 reads no 8-bit file as AdobeRGB (no reader sets
    // g22_adobergb_scene), but reads a PPM file as Rec709 (OpenImageIO 2.5.4 src/pnm.imageio/pnminput.cpp:331, 3.0.1
    // :340, 3.1.17 :404, 3.2.3 :408), which this config lacks, as is the ICC profile "HDTV (Rec. 709)", which ReadOIIO
    // reads as Rec709
    {
        const std::string probe = dir + "/probe.ppm";
        const ScopedRemove remove({ probe });
        std::vector<float> px;
        std::string cs;
        OIIO::TypeDesc format;
        if (writeFile(probe, "", Format::PPM) && readFile(probe, &px, &cs, &format) && (cs == "Rec709")) {
            const Case c = { gNoRec709Config.c_str(), "Rec709", "sRGB", true };
            testCase(p, dir, c, Format::PPM);
        } else {
            std::printf("SKIP: the PPM file: OpenImageIO %s reads it with oiio:ColorSpace \"%s\", not Rec709\n", OIIO_VERSION_STRING, cs.c_str());
            ++skipped;
        }
        const Case icc = { gNoRec709Config.c_str(), "HDTV (Rec. 709)", "sRGB", true };
        testCase(p, dir, icc, Format::TIFFICC);
        // the same file in tests/test.ocio, which has rec709: that colorspace, without a warning
        const Case iccInConfig = { "", "HDTV (Rec. 709)", "rec709", false };
        testCase(p, dir, iccInConfig, Format::TIFFICC);
    }
    // the ACES 1.2 config (OCIO 1, colorspaces without Color Interop IDs or such aliases): identified by OCIO
    const char* const aces12 = std::getenv("IO_TEST_ACES_1_2_OCIO");
    if (aces12 && *aces12) {
        const Case acesCases[] = {
            { aces12, "lin_p3d65_scene", "Utility - Linear - P3-D65", false },
            { aces12, "lin_rec709_scene", "Utility - Linear - Rec.709", false },
            { aces12, "srgb_rec709_scene", "Input - Generic - sRGB - Texture", false },
        };
        for (const Case& c : acesCases) {
            testCase(p, dir, c, Format::EXR);
        }
    } else {
        std::printf("SKIP: the ACES 1.2 config: $IO_TEST_ACES_1_2_OCIO is not set (the config.ocio of OpenColorIO-Configs' "
                    "aces_1.2, with its luts; IO_TESTS_ACES_1_2_CONFIG or IO_TESTS_ACES_1_2_DOWNLOAD in CMake)\n");
        ++skipped;
    }
    // Ultra HDR JPEG files, if OpenImageIO writes them and reads the colorspace of their HDR image
    {
        const std::string probe = dir + "/probe_uhdr.jpg";
        const ScopedRemove remove({ probe });
        std::vector<float> px;
        std::string cs;
        OIIO::TypeDesc format;
        const bool uhdr = writeFile(probe, "lin_p3d65_scene", Format::UltraHDR) && readFile(probe, &px, &cs, &format)
            && (format == OIIO::TypeDesc::HALF) && (cs == "lin_p3d65_scene");
        if (uhdr) {
            for (const Case& c : cases) {
                if (!std::strcmp(c.fileColorspace, "lin_p3d65_scene") || !std::strcmp(c.fileColorspace, "lin_rec2020_scene")) {
                    testCase(p, dir, c, Format::UltraHDR);
                }
            }
        } else {
            const char* const require = std::getenv("OIIO_COLORSPACE_REQUIRE_UHDR");
            const bool required = require && !std::strcmp(require, "1");
            std::printf("%s: Ultra HDR JPEG files: OpenImageIO %s does not write them, or does not read the colorspace of "
                        "their HDR image (read back: %s, oiio:ColorSpace \"%s\"; it needs libuhdr)%s\n",
                        required ? "FAIL" : "SKIP", OIIO_VERSION_STRING, format.c_str(), cs.c_str(),
                        required ? " ($OIIO_COLORSPACE_REQUIRE_UHDR=1)" : "");
            if (required) {
                ++gFailures;
            } else {
                ++skipped;
            }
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
