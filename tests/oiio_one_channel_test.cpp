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
 * oiio_one_channel_test — the output components and pixels of ReadOIIO for files of one channel, and of a grey or
 * color channel and alpha, by the names of their channels (as the reference host reads them, tests/nuke): A (or
 * alpha) is Alpha; R, G or B is RGB with that color only; any other channel (Y, also the only channel of a grey TIFF,
 * PNG, JPEG or PNM file, which OpenImageIO names Y, a depth Z, a mask) is RGB, grey (R = G = B); a channel and alpha is
 * RGBA.
 * (The reference reads the channel of a grey TIFF, PNG or JPEG file into red only: a maintainer decision, 2026-12-04,
 * keeps it grey, see tests/nuke/cases.py.)
 * ReadOIIO 2.0 (Natron 2.5.0) made every file of one channel Alpha, which a host that maps Alpha to (0, 0, 0, a) in a
 * color input shows black.
 *
 * For each file: the components of getClipPreferences (as guessed when the file is set), the pixels of a render with
 * them, and the pixels of renders as RGBA and as Alpha (Output Components set by the user). Grey TIFF files whose
 * PhotometricInterpretation is MinIsWhite (0 is white) are read inverted, in 8, 16 and 32 bits, and their alpha is not
 * (#595: OpenImageIO 2.5 to 3.2 inverts only 8-bit files, alpha included; ReadOIIO works around what it finds that the
 * running OpenImageIO does, so these checks hold with and without the bugs, and the test prints what OpenImageIO does);
 * a floating-point one is read as it is, and in a JPEG-compressed one ReadOIIO inverts nothing. A one-channel layer
 * next to another layer (Y and Z, R and Z) is read as its layer, in both hosts. In a Natron-like host (`--multiplane`:
 * dynamic choices and the plane suite), also the first option of the Output Layer menu, a layer picked in that menu
 * (depth.Z of an RGBA and Z file: RGB, grey), and a Read restored from a Natron 2.5.0 project (Output Layer
 * "Color.Alpha" and Output Components Alpha: RGB for a Y file, unchanged for an alpha file or after a file change),
 * and a layer of two channels without alpha (uv) read into Alpha: 1, as every layer without alpha (#741). And a 2-part
 * OpenEXR file whose colour is in the second part reads its Color layer, components and pixels, in both hosts (a host
 * without the menu read the components of Color and the channels of the first part).
 *
 * Usage: oiio_one_channel_test <scratch dir> [--multiplane]   (needs $OCIO, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <OpenImageIO/imageio.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

const int kW = 8;
const int kH = 4;
const float kColor = 0.6f; // the value of the color (or grey, or only) channel: exact in 8 and 16 bits
// the grey of the MinIsWhite TIFF files: exact in 8 bits, and neither it nor its inverse (0.2) is kAlpha, so that the
// grey and the alpha of a grey and alpha file can't be mistaken for each other
const float kMinIsWhiteGrey = 0.8f;
const float kAlpha = 0.4f; // the value of the alpha channel (also of a file of one alpha channel)
const float kOther = 0.2f; // the value of the other channels (Z of a Y and Z file)

// The expected value of a channel of a pixel
enum Expect {
    eZero, // 0
    eColor, // the color channel (kColor, 1 for the white PBM file)
    eAlpha, // kAlpha
    eOne, // 1
    eOther, // kOther
};

// a file of the channels names, with the values color (the first channel that is not alpha), kAlpha (the alpha
// channel) and kOther (the others); unassociated: the values are written as they are, with unassociated alpha (a PNG
// file: else OpenImageIO's writer divides them by alpha); false if it can't be written
bool
writeFile(const std::string& path, const std::vector<std::string>& names, OIIO::TypeDesc type, int alphaChannel, bool unassociated,
          float color = kColor)
{
    OIIO::ImageSpec spec(kW, kH, (int)names.size(), type);
    spec.channelnames = names;
    spec.alpha_channel = alphaChannel;
    if (unassociated) {
        spec.attribute("oiio:UnassociatedAlpha", 1);
    }
    std::vector<float> pix;
    const int firstColor = (alphaChannel == 0) ? 1 : 0;
    for (int i = 0; i < kW * kH; ++i) {
        for (int c = 0; c < (int)names.size(); ++c) {
            pix.push_back((c == alphaChannel) ? kAlpha : ((c == firstColor) ? color : kOther));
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

// sets the PhotometricInterpretation of the TIFF file path to MinIsWhite (0), as `tiffset -s 262 0` does: OpenImageIO's
// writer can't write it. False if the file is not a TIFF file with that tag in its first directory.
bool
setMinIsWhite(const std::string& path)
{
    std::vector<unsigned char> b;
    {
        std::ifstream f(path, std::ios::binary);
        b.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if ((b.size() < 8) || !((b[0] == 'I' && b[1] == 'I') || (b[0] == 'M' && b[1] == 'M'))) {
        return false;
    }
    const bool little = (b[0] == 'I');
    auto u16 = [&](size_t o) { return little ? (unsigned)(b[o] | (b[o + 1] << 8)) : (unsigned)((b[o] << 8) | b[o + 1]); };
    auto u32 = [&](size_t o) { return little ? (u16(o) | ((size_t)u16(o + 2) << 16)) : (((size_t)u16(o) << 16) | u16(o + 2)); };
    const unsigned kClassicTIFF = 42; // (43 is BigTIFF, whose offsets have 8 bytes)
    if (u16(2) != kClassicTIFF) {
        return false;
    }
    const size_t ifd = u32(4);
    if (ifd + 2 > b.size()) {
        return false;
    }
    const unsigned n = u16(ifd);
    for (unsigned i = 0; i < n && ifd + 2 + 12 * (i + 1) <= b.size(); ++i) {
        const size_t e = ifd + 2 + 12 * i;
        const unsigned kTagPhotometric = 262;
        const unsigned kTypeShort = 3;
        if ((u16(e) == kTagPhotometric) && (u16(e + 2) == kTypeShort)) {
            b[e + 8] = b[e + 9] = 0; // (a SHORT value is in the first 2 bytes of the value field)
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            f.write((const char*)b.data(), (std::streamsize)b.size());

            return (bool)f;
        }
    }

    return false;
}

// a white PBM file (P4, one bit per pixel: 0 is white), which OpenImageIO's writer can't write
bool
writePBM(const std::string& path)
{
    std::ofstream f(path, std::ios::binary);
    f << "P4\n"
      << kW << ' ' << kH << '\n';
    const std::string rows((size_t)((kW + 7) / 8) * kH, '\0');
    f.write(rows.data(), (std::streamsize)rows.size());

    return (bool)f;
}

// prints (does not check) what OpenImageIO itself does to the samples of the MinIsWhite TIFF file path, whose grey is
// grey and alpha (if any) kAlpha, as stored: ReadOIIO works around what it finds (#595), so the result holds either
// way, and the CI log shows which branch of the workaround ran
void
printOiioMinIsWhiteReading(const std::string& path, float grey)
{
    OIIO::ImageSpec config;
    config.attribute("oiio:UnassociatedAlpha", 1); // (as ReadOIIO reads it: not premultiplied)
    auto in = OIIO::ImageInput::open(path, &config);
    std::vector<float> px; // (the first scanline)
    if (in) {
        px.resize((size_t)in->spec().width * in->spec().nchannels);
    }
    if (!in || (in->spec().nchannels > 2) || !in->read_scanline(0, 0, OIIO::TypeDesc::FLOAT, px.data())) {
        std::printf("  OpenImageIO: cannot read %s\n", path.c_str());
        (void)OIIO::geterror();

        return;
    }
    auto inverted = [](float v, float stored) { return std::fabs(v - (1.f - stored)) < std::fabs(v - stored) ? "yes" : "no"; };
    std::printf("  OpenImageIO inverts the grey: %s", inverted(px[0], grey));
    if (in->spec().nchannels == 2) {
        std::printf(", the alpha: %s", inverted(px[1], kAlpha));
    }
    std::printf("\n");
}

struct Case {
    const char* what;
    const char* file; // in the scratch dir
    std::vector<std::string> names; // the channels of the file (empty: a PBM file)
    OIIO::TypeDesc type;
    int alphaChannel; // spec.alpha_channel
    const char* comps; // the expected output components
    Expect rgba[4]; // the expected pixel as RGBA
    const char* option; // the expected first option of the Output Layer menu
    bool unassociated; // see writeFile()
    float tolerance = 1e-3f; // of the pixel values (half-float files: 0.6 is 0.60009765625)
    bool minIsWhite = false; // a TIFF file, see setMinIsWhite(), of grey kMinIsWhiteGrey, which reads as its inverse
};

float
expected(Expect e, float color)
{
    switch (e) {
    case eColor:
        return color;
    case eAlpha:
        return kAlpha;
    case eOne:
        return 1.f;
    case eOther:
        return kOther;
    case eZero:
    default:
        return 0.f;
    }
}

const char*
compsName(const std::string& comps)
{
    if (comps == kOfxImageComponentRGBA) {
        return "RGBA";
    } else if (comps == kOfxImageComponentRGB) {
        return "RGB";
    } else if (comps == kOfxImageComponentAlpha) {
        return "Alpha";
    }

    return comps.empty() ? "(none)" : "other";
}

// a render of the whole image with the given output components; the first pixel as RGBA (of an RGB image: alpha 1, of
// an Alpha image: color 0), or false
bool
renderPixel(OfxPlugin* p, Effect& inst, Clip* out, const char* comps, float px[4])
{
    setupClipImage(out, kW, kH, comps, kOfxBitDepthFloat, false);
    float* const data = reinterpret_cast<float*>(out->buffer.data());
    const int n = componentCount(comps);
    fillUnwritten(data, (size_t)kW * kH * n);
    PropSet ra = makeRenderInArgs(1., kW, kH);
    if (!ok(p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&ra), nullptr))) {
        std::printf("  render failed: %s\n", persistentError().c_str());

        return false;
    }
    // (every pixel is the same: check that they are all written and equal to the first one)
    for (int i = 1; i < kW * kH; ++i) {
        for (int c = 0; c < n; ++c) {
            if (isUnwritten(data + i * n + c) || std::memcmp(data + i * n + c, data + c, sizeof(float))) {
                std::printf("  pixel %d differs from pixel 0\n", i);

                return false;
            }
        }
    }
    px[0] = px[1] = px[2] = 0.f;
    px[3] = 1.f;
    if (n == 1) {
        px[3] = data[0];
    } else {
        for (int c = 0; c < n; ++c) {
            px[c] = data[c];
        }
    }

    return true;
}

bool
samePixel(const float a[4], const float b[4], float tolerance)
{
    for (int c = 0; c < 4; ++c) {
        if (!(std::fabs(a[c] - b[c]) <= tolerance)) {
            return false;
        }
    }

    return true;
}

// the index of the option named option of the choice param name, or -1
int
optionIndex(Effect& ctx, const char* name, const char* option)
{
    if (!ctx.params.count(name)) {
        return -1;
    }
    PropSet* props = ctx.params.at(name).props;
    int n = 0;
    pGetDimension(PH(props), kOfxParamPropChoiceOption, &n);
    for (int i = 0; i < n; ++i) {
        const char* o = "";
        if (ok(pGetString(PH(props), kOfxParamPropChoiceOption, i, &o)) && !std::strcmp(o, option)) {
            return i;
        }
    }

    return -1;
}

// the value of the string param name, or ""
std::string
stringValue(Effect& ctx, const char* name)
{
    return ctx.params.count(name) ? paramString(&ctx.params.at(name)) : "";
}

// the components of getClipPreferences of the output clip, or ""
std::string
clipPreferences(OfxPlugin* p, Effect& inst)
{
    PropSet o;
    const char* comps = "";
    const bool prefs = ok(p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&o)))
        && ok(pGetString(PH(&o), "OfxImageClipPropComponents_" kOfxImageEffectOutputClipName, 0, &comps));

    return prefs ? comps : "";
}

// describes ReadOIIO in the reader context, in ctx; false on failure
bool
describeReader(OfxPlugin* p, Effect& ctx)
{
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextReader);
    const bool described = ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr));
    check(described, "describeInContext");

    return described;
}

// sets the file of the described ctx to path and creates the instance (with the other params of ctx, as the host sets
// them before, e.g. those of a saved project); false on failure
bool
createReader(OfxPlugin* p, const std::string& path, Effect& ctx, Effect& inst)
{
    setOverrideString(&ctx, kOfxImageEffectFileParamName, path);
    inst.delegate = &ctx;
    setInstanceProps(inst, kW, kH, 1, kOfxImageEffectContextReader);
    if (!ok(p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "createInstance");

        return false;
    }

    return true;
}

void
testCase(OfxPlugin* p, const std::string& dir, const Case& c, bool multiplane)
{
    std::printf("==== %s (%s) ====\n", c.what, c.file);
    const std::string path = dir + "/" + c.file;
    const ScopedRemove remove({ path });
    const float written = c.minIsWhite ? kMinIsWhiteGrey : kColor;
    if (!(c.names.empty() ? writePBM(path) : writeFile(path, c.names, c.type, c.alphaChannel, c.unassociated, written))
        || (c.minIsWhite && !setMinIsWhite(path))) {
        check(false, "write the file");

        return;
    }
    if (c.minIsWhite && !c.type.is_floating_point()) {
        printOiioMinIsWhiteReading(path, written);
    }
    // the PBM file is white; a MinIsWhite TIFF file is inverted, if it has a largest value (not a float file)
    const float color = c.names.empty() ? 1.f : ((c.minIsWhite && !c.type.is_floating_point()) ? 1.f - written : written);
    Effect ctx, inst;
    if (!describeReader(p, ctx) || !createReader(p, path, ctx, inst)) {
        return;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    // the user sets the file: ReadOIIO guesses the output components (guessParamsFromFilename)
    if (out && ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
        out->connected = true;
        setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        // (the file's colors as they are: no premultiplication by GenericReader)
        setOverrideInt(&ctx, "filePremult", 1);
        setOverrideInt(&ctx, "outputPremult", 1);
        const std::string guessed = clipPreferences(p, inst);
        check(guessed == c.comps, "output components %s (expected %s)", compsName(guessed), compsName(c.comps));
        float want[4];
        for (int k = 0; k < 4; ++k) {
            want[k] = expected(c.rgba[k], color);
        }
        // as the components were guessed: an RGB image has no alpha (1 above), an Alpha image no color
        float wantGuessed[4] = { want[0], want[1], want[2], want[3] };
        if (guessed == kOfxImageComponentRGB) {
            wantGuessed[3] = 1.f;
        } else if (guessed == kOfxImageComponentAlpha) {
            wantGuessed[0] = wantGuessed[1] = wantGuessed[2] = 0.f;
        }
        float px[4] = { 0.f, 0.f, 0.f, 0.f };
        if (!guessed.empty()) {
            const bool rendered = renderPixel(p, inst, out, guessed.c_str(), px);
            check(rendered && samePixel(px, wantGuessed, c.tolerance), "%s render: (%g, %g, %g, %g) (expected (%g, %g, %g, %g))", compsName(guessed), px[0], px[1], px[2], px[3],
                  wantGuessed[0], wantGuessed[1], wantGuessed[2], wantGuessed[3]);
        }
        // the user sets Output Components to RGBA
        setOverrideInt(&ctx, "outputComponents", 0);
        const bool rendered = renderPixel(p, inst, out, kOfxImageComponentRGBA, px);
        check(rendered && samePixel(px, want, c.tolerance), "RGBA render: (%g, %g, %g, %g) (expected (%g, %g, %g, %g))", px[0], px[1], px[2], px[3], want[0], want[1], want[2], want[3]);
        // the user sets Output Components to Alpha: the alpha channel, or else the only channel (of the first layer)
        const int alphaOption = optionIndex(ctx, "outputComponents", "Alpha");
        check(alphaOption >= 0, "Output Components has Alpha");
        if (alphaOption >= 0) {
            setOverrideInt(&ctx, "outputComponents", alphaOption);
            const float wantAlpha = (want[3] == kAlpha) ? kAlpha : color;
            const bool renderedAlpha = renderPixel(p, inst, out, kOfxImageComponentAlpha, px);
            check(renderedAlpha && (std::fabs(px[3] - wantAlpha) <= c.tolerance), "Alpha render: %g (expected %g)", px[3], wantAlpha);
        }
        if (multiplane) {
            const char* option = "";
            const bool hasMenu = ctx.params.count("outputLayer") && ok(pGetString(PH(ctx.params.at("outputLayer").props), kOfxParamPropChoiceOption, 0, &option));
            check(hasMenu && !std::strcmp(option, c.option), "Output Layer: %s (expected %s)", hasMenu ? option : "(no menu)", c.option);
        }
    } else {
        check(false, "set the file: %s", persistentError().c_str());
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

// A 2-part OpenEXR file whose colour is in the second part, as WriteOIIO's Split Views,Layers wrote it when the host gave
// the colour plane last (parts subimage00: Extra.A, Extra.U, Extra.V, all kOther; subimage01: R, G, B, A = kColor,
// kOther, kOther, kAlpha): in both hosts, the output components and the pixels are those of the Color layer, RGBA and
// (kColor, kOther, kOther, kAlpha); and with the menu, Color.RGBA is its first option. (A host without the menu got the
// components of Color and the channels of the first part, Extra's.)
void
testColourPartSecond(OfxPlugin* p, const std::string& dir, bool multiplane)
{
    std::printf("==== a 2-part OpenEXR file, the colour in the second part (parts2.exr) ====\n");
    const std::string path = dir + "/parts2.exr";
    const ScopedRemove remove({ path });
    OIIO::ImageSpec specs[2] = { OIIO::ImageSpec(kW, kH, 3, OIIO::TypeDesc::HALF), OIIO::ImageSpec(kW, kH, 4, OIIO::TypeDesc::HALF) };
    specs[0].channelnames = { "Extra.A", "Extra.U", "Extra.V" };
    specs[0].attribute("oiio:subimagename", "subimage00");
    specs[1].channelnames = { "R", "G", "B", "A" };
    specs[1].alpha_channel = 3;
    specs[1].attribute("oiio:subimagename", "subimage01");
    const float values[2][4] = { { kOther, kOther, kOther, 0.f }, { kColor, kOther, kOther, kAlpha } };
    auto out = OIIO::ImageOutput::create(path);
    bool written = out && out->open(path, 2, specs);
    for (int i = 0; written && (i < 2); ++i) {
        std::vector<float> pix;
        for (int k = 0; k < kW * kH; ++k) {
            pix.insert(pix.end(), values[i], values[i] + specs[i].nchannels);
        }
        written = ((i == 0) || out->open(path, specs[i], OIIO::ImageOutput::AppendSubimage)) && out->write_image(OIIO::TypeDesc::FLOAT, pix.data());
    }
    if (!out || !out->close() || !written) {
        check(false, "write the file: %s", out ? out->geterror().c_str() : OIIO::geterror().c_str());

        return;
    }
    Effect ctx, inst;
    if (!describeReader(p, ctx) || !createReader(p, path, ctx, inst)) {
        return;
    }
    Clip* outClip = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (outClip && ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
        outClip->connected = true;
        setupClipImage(outClip, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        setOverrideInt(&ctx, "filePremult", 1);
        setOverrideInt(&ctx, "outputPremult", 1);
        const std::string guessed = clipPreferences(p, inst);
        check(guessed == kOfxImageComponentRGBA, "output components %s (expected RGBA)", compsName(guessed));
        const float want[4] = { kColor, kOther, kOther, kAlpha };
        float px[4] = { 0.f, 0.f, 0.f, 0.f };
        const bool rendered = renderPixel(p, inst, outClip, kOfxImageComponentRGBA, px);
        check(rendered && samePixel(px, want, 1e-3f), "RGBA render: (%g, %g, %g, %g) (expected (%g, %g, %g, %g))", px[0], px[1], px[2], px[3], want[0], want[1], want[2],
              want[3]);
        if (multiplane) {
            const char* option = "";
            const bool hasMenu = ctx.params.count("outputLayer") && ok(pGetString(PH(ctx.params.at("outputLayer").props), kOfxParamPropChoiceOption, 0, &option));
            check(hasMenu && !std::strcmp(option, "Color.RGBA"), "Output Layer: %s (expected Color.RGBA)", hasMenu ? option : "(no menu)");
        }
    } else {
        check(false, "set the file: %s", persistentError().c_str());
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

// --multiplane: a file of R, G, B, A and Z (depth.Z): the user picks depth.Z in the Output Layer menu, which sets the
// Output Components to RGB, and the render is Z in R, G and B
void
testLayerPick(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Output Layer depth.Z picked (RGBAZ.exr) ====\n");
    const std::string path = dir + "/RGBAZ.exr";
    const ScopedRemove remove({ path });
    // (R is kColor, G, B and Z kOther)
    if (!writeFile(path, { "R", "G", "B", "A", "Z" }, OIIO::TypeDesc::HALF, 3, false)) {
        check(false, "write the file");

        return;
    }
    Effect ctx, inst;
    if (!describeReader(p, ctx) || !createReader(p, path, ctx, inst)) {
        return;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (out && ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
        out->connected = true;
        setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        setOverrideInt(&ctx, "filePremult", 1);
        setOverrideInt(&ctx, "outputPremult", 1);
        check(clipPreferences(p, inst) == kOfxImageComponentRGBA, "output components of the file: RGBA");
        const int depth = optionIndex(ctx, "outputLayer", "depth.Z");
        check(depth >= 0, "Output Layer has depth.Z");
        if (depth >= 0) {
            setOverrideInt(&ctx, "outputLayer", depth);
            check(ok(instanceChanged(p, inst, "outputLayer")), "pick depth.Z");
            const std::string comps = clipPreferences(p, inst);
            check(comps == kOfxImageComponentRGB, "output components %s (expected RGB)", compsName(comps));
            float px[4] = { 0.f, 0.f, 0.f, 0.f };
            const float want[4] = { kOther, kOther, kOther, 1.f };
            const bool rendered = renderPixel(p, inst, out, kOfxImageComponentRGB, px);
            check(rendered && samePixel(px, want, 1e-3f), "RGB render: (%g, %g, %g, %g) (expected (%g, %g, %g, 1))", px[0], px[1], px[2], px[3], kOther, kOther, kOther);
        }
    } else {
        check(false, "set the file: %s", persistentError().c_str());
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

// --multiplane: a file of R, G, B, A and a layer of two channels without alpha (uv.u and uv.v): the user picks the uv
// layer in the Output Layer menu and renders it as RGBA, (u, v, 0, 1), then sets Output Components to Alpha. A layer
// without alpha is opaque: alpha 1, as for an RGB layer and in the RGBA render (#741: it was its first channel).
void
testTwoChannelLayerAlpha(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== Output Layer uv picked, Output Components Alpha (RGBAuv.exr) ====\n");
    const std::string path = dir + "/RGBAuv.exr";
    const ScopedRemove remove({ path });
    // (R is kColor, G, B, uv.u and uv.v kOther)
    if (!writeFile(path, { "R", "G", "B", "A", "uv.u", "uv.v" }, OIIO::TypeDesc::HALF, 3, false)) {
        check(false, "write the file");

        return;
    }
    Effect ctx, inst;
    if (!describeReader(p, ctx) || !createReader(p, path, ctx, inst)) {
        return;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (out && ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
        out->connected = true;
        setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        setOverrideInt(&ctx, "filePremult", 1);
        setOverrideInt(&ctx, "outputPremult", 1);
        const int uv = optionIndex(ctx, "outputLayer", "uv.uv");
        check(uv >= 0, "Output Layer has uv.uv");
        const int alphaOption = optionIndex(ctx, "outputComponents", "Alpha");
        check(alphaOption >= 0, "Output Components has Alpha");
        if ((uv >= 0) && (alphaOption >= 0)) {
            setOverrideInt(&ctx, "outputLayer", uv);
            check(ok(instanceChanged(p, inst, "outputLayer")), "pick uv.uv");
            float px[4] = { 0.f, 0.f, 0.f, 0.f };
            // the same layer as RGBA: (u, v, 0, 1)
            setOverrideInt(&ctx, "outputComponents", 0);
            const float want[4] = { kOther, kOther, 0.f, 1.f };
            const bool renderedRGBA = renderPixel(p, inst, out, kOfxImageComponentRGBA, px);
            check(renderedRGBA && samePixel(px, want, 1e-3f), "RGBA render: (%g, %g, %g, %g) (expected (%g, %g, 0, 1))", px[0], px[1], px[2], px[3], kOther, kOther);
            setOverrideInt(&ctx, "outputComponents", alphaOption);
            const bool rendered = renderPixel(p, inst, out, kOfxImageComponentAlpha, px);
            check(rendered && (std::fabs(px[3] - 1.f) <= 1e-3f), "Alpha render: %g (expected 1)", px[3]);
        }
    } else {
        check(false, "set the file: %s", persistentError().c_str());
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

// --multiplane: a Read restored from a Natron 2.5.0 project, which saved Output Components Alpha and Output Layer
// "Color.Alpha" for a file of one channel (the file is not set by the user: nothing is guessed). For a Y file, the
// saved layer, no longer an option, is replaced by Color.Y, and the Output Components by RGB, as a new Read guesses.
// For an alpha file, the project is unchanged; if the user then sets a Y file, the menu is rebuilt with Color.Y, but
// the Output Components stay Alpha (after a file change, they are the user's choice).
void
testRestoreOldProject(OfxPlugin* p, const std::string& dir, const char* file, const std::vector<std::string>& names, int alphaChannel,
                      const char* wantComps, const char* wantLayer, const char* newFile)
{
    std::printf("==== restored from a Natron 2.5.0 project: Color.Alpha, Alpha (%s%s%s) ====\n", file, newFile ? ", then " : "", newFile ? newFile : "");
    const std::string path = dir + "/" + file;
    const std::string newPath = newFile ? dir + "/" + newFile : "";
    const ScopedRemove remove({ path, newPath }); // (std::remove("") does nothing)
    if (!writeFile(path, names, OIIO::TypeDesc::HALF, alphaChannel, false) || (newFile && !writeFile(newPath, { "Y" }, OIIO::TypeDesc::HALF, -1, false))) {
        check(false, "write the files");

        return;
    }
    Effect ctx, inst;
    if (!describeReader(p, ctx)) {
        return;
    }
    // the saved params, set before createInstance (the factory restores the state from them)
    const int alphaOption = optionIndex(ctx, "outputComponents", "Alpha");
    check(alphaOption >= 0, "Output Components has Alpha");
    setOverrideInt(&ctx, "outputComponents", (alphaOption >= 0) ? alphaOption : 0);
    setOverrideString(&ctx, "outputLayerChoice", "Color.Alpha");
    setOverrideInt(&ctx, "ParamExistingInstance", 1); // (guessed: nothing is guessed again)
    setOverrideInt(&ctx, "filePremult", 1);
    setOverrideInt(&ctx, "outputPremult", 1);
    if (!createReader(p, path, ctx, inst)) {
        return;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (out) {
        out->connected = true;
        setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        if (newFile) {
            // the user sets the other file
            setOverrideString(&ctx, kOfxImageEffectFileParamName, newPath);
            check(ok(instanceChanged(p, inst, kOfxImageEffectFileParamName)), "set the file %s", newFile);
        }
        const std::string layer = stringValue(ctx, "outputLayerChoice");
        check(layer == wantLayer, "Output Layer %s (expected %s)", layer.c_str(), wantLayer);
        const std::string comps = clipPreferences(p, inst);
        check(comps == wantComps, "output components %s (expected %s)", compsName(comps), compsName(wantComps));
        // (the value of the only channel: kColor for Y, kAlpha for A)
        const float v = ((alphaChannel == 0) && !newFile) ? kAlpha : kColor;
        float px[4] = { 0.f, 0.f, 0.f, 0.f };
        const bool rgb = !std::strcmp(wantComps, kOfxImageComponentRGB);
        const float want[4] = { rgb ? v : 0.f, rgb ? v : 0.f, rgb ? v : 0.f, rgb ? 1.f : v };
        const bool rendered = renderPixel(p, inst, out, wantComps, px);
        check(rendered && samePixel(px, want, 1e-3f), "%s render: (%g, %g, %g, %g) (expected (%g, %g, %g, %g))", compsName(wantComps), px[0], px[1], px[2], px[3],
              want[0], want[1], want[2], want[3]);
    } else {
        check(false, "no output clip");
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

// --multiplane: a Read restored from a Natron 2.5.0 project whose Output Layer was a layer of more than 4 channels.
// ReadOIIO 2.0 named its option after all its channels ("depth.RGBAZ", OIIO/ReadOIIO.cpp:1280-1285 at tag
// Natron-2.5.0) and read its first 4 (:2105-2135); the layer is now split ("depth" for R, G, B, A, and "depth.2" for
// Z), and the saved option selects depth.RGBA, which renders the same 4 channels, not the first option (Color.RGBA).
void
testRestoreWideLayer(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== restored from a Natron 2.5.0 project: depth.RGBAZ ====\n");
    const std::string path = dir + "/wide_depth.exr";
    const ScopedRemove remove({ path });
    // depth.R is kColor, A is kAlpha, the others kOther: the color layer renders (kOther, kOther, kOther, kAlpha), depth
    // (kColor, kOther, kOther, kOther)
    if (!writeFile(path, { "depth.R", "depth.G", "depth.B", "depth.A", "depth.Z", "R", "G", "B", "A" }, OIIO::TypeDesc::HALF, 8, false)) {
        check(false, "write the file");

        return;
    }
    Effect ctx, inst;
    if (!describeReader(p, ctx)) {
        return;
    }
    const int rgbaOption = optionIndex(ctx, "outputComponents", "RGBA");
    check(rgbaOption >= 0, "Output Components has RGBA");
    setOverrideInt(&ctx, "outputComponents", (rgbaOption >= 0) ? rgbaOption : 0);
    setOverrideString(&ctx, "outputLayerChoice", "depth.RGBAZ");
    setOverrideInt(&ctx, "ParamExistingInstance", 1);
    setOverrideInt(&ctx, "filePremult", 1);
    setOverrideInt(&ctx, "outputPremult", 1);
    if (!createReader(p, path, ctx, inst)) {
        return;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (out) {
        out->connected = true;
        setupClipImage(out, kW, kH, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
        const std::string layer = stringValue(ctx, "outputLayerChoice");
        check(layer == "depth.RGBA", "Output Layer %s (expected depth.RGBA)", layer.c_str());
        const std::string comps = clipPreferences(p, inst);
        check(comps == kOfxImageComponentRGBA, "output components %s (expected RGBA)", compsName(comps));
        float px[4] = { 0.f, 0.f, 0.f, 0.f };
        const float want[4] = { kColor, kOther, kOther, kOther };
        const bool rendered = renderPixel(p, inst, out, kOfxImageComponentRGBA, px);
        check(rendered && samePixel(px, want, 1e-3f), "RGBA render: (%g, %g, %g, %g) (expected (%g, %g, %g, %g): depth.R, G, B, A)", px[0], px[1], px[2], px[3],
              want[0], want[1], want[2], want[3]);
    } else {
        check(false, "no output clip");
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

} // namespace

// A MinIsWhite grey and alpha TIFF file, JPEG-compressed, 8x4 (kW x kH), grey stored 0.8 (kMinIsWhiteGrey) and alpha
// 0.4 (kAlpha); OpenImageIO can't write JPEG in TIFF, so it is made with libtiff 4.7.2's tools:
//   oiiotool --nosoftwareattrib --pattern constant:color=0.8,0.4 8x4 2 --chnames Y,A -d uint8 --eraseattrib ".*" \
//       --compression none -o a.tif
//   tiffcp -c jpeg:95 a.tif b.tif; tiffset -s 262 0 b.tif; tiffset -u 306 b.tif; tiffcp b.tif jpeg.tif; xxd -i jpeg.tif
const unsigned char kMinIsWhiteJpegTif[] = {
    0x49, 0x49, 0x2a, 0x00, 0x2c, 0x00, 0x00, 0x00, 0xff, 0xd8, 0xff, 0xc0, 0x00, 0x0e, 0x08, 0x00, 0x04, 0x00, 0x08, 0x02,
    0x00, 0x11, 0x00, 0x01, 0x11, 0x00, 0xff, 0xda, 0x00, 0x0a, 0x02, 0x00, 0x00, 0x01, 0x00, 0x00, 0x3f, 0x00, 0xf4, 0xca,
    0xc5, 0xaf, 0xff, 0xd9, 0x0e, 0x00, 0x00, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x01, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00,
    0x08, 0x00, 0x03, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x06, 0x01, 0x03, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x12, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x15, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00,
    0x00, 0x00, 0x16, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x17, 0x01, 0x04, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x24, 0x00, 0x00, 0x00, 0x1c, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x52, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x53, 0x01, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x01, 0x00, 0x5b, 0x01, 0x07, 0x00, 0x21, 0x01, 0x00, 0x00, 0xda, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xd8,
    0xff, 0xdb, 0x00, 0x43, 0x00, 0x08, 0x06, 0x06, 0x07, 0x06, 0x05, 0x08, 0x07, 0x07, 0x07, 0x09, 0x09, 0x08, 0x0a, 0x0c,
    0x14, 0x0d, 0x0c, 0x0b, 0x0b, 0x0c, 0x19, 0x12, 0x13, 0x0f, 0x14, 0x1d, 0x1a, 0x1f, 0x1e, 0x1d, 0x1a, 0x1c, 0x1c, 0x20,
    0x24, 0x2e, 0x27, 0x20, 0x22, 0x2c, 0x23, 0x1c, 0x1c, 0x28, 0x37, 0x29, 0x2c, 0x30, 0x31, 0x34, 0x34, 0x34, 0x1f, 0x27,
    0x39, 0x3d, 0x38, 0x32, 0x3c, 0x2e, 0x33, 0x34, 0x32, 0xff, 0xc4, 0x00, 0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
    0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00,
    0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22,
    0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82,
    0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66,
    0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a,
    0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3,
    0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5,
    0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5,
    0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xd9
};

// OpenImageIO reads a JPEG TIFF file of other than 3 channels through libtiff's TIFFReadRGBAImage(), which applies
// MinIsWhite to the grey (and not to the alpha), so ReadOIIO must invert nothing (#595): the first channel is 1 - 0.8,
// and ReadOIIO renders the channels as OpenImageIO reads them. Today OpenImageIO names them R and G and reads the grey
// in both (it copies the first two channels of libtiff's RGBA, #595), so ReadOIIO renders (grey, grey, 0, 1); if
// OpenImageIO names them Y and A, (grey, grey, grey, alpha).
void
testMinIsWhiteJpeg(OfxPlugin* p, const std::string& dir)
{
    std::printf("==== MinIsWhite TIFF, grey and alpha, JPEG (miwAjpeg.tif) ====\n");
    const std::string path = dir + "/miwAjpeg.tif";
    const ScopedRemove remove({ path });
    {
        std::ofstream f(path, std::ios::binary);
        f.write((const char*)kMinIsWhiteJpegTif, (std::streamsize)sizeof(kMinIsWhiteJpegTif));
        if (!f) {
            check(false, "write the file");

            return;
        }
    }
    std::vector<float> oiio((size_t)kW * 2, -1.f); // the first scanline, as OpenImageIO reads it
    bool hasAlpha = false;
    {
        OIIO::ImageSpec config;
        config.attribute("oiio:UnassociatedAlpha", 1);
        auto in = OIIO::ImageInput::open(path, &config);
        const bool read = in && (in->spec().width == kW) && (in->spec().nchannels == 2)
            && in->read_scanline(0, 0, OIIO::TypeDesc::FLOAT, oiio.data());
        check(read, "OpenImageIO reads the file");
        if (!read) {
            (void)OIIO::geterror();

            return;
        }
        hasAlpha = (in->spec().alpha_channel == 1);
    }
    const float grey = 1.f - kMinIsWhiteGrey;
    check(std::fabs(oiio[0] - grey) <= 2.f / 255, "OpenImageIO reads the grey %g (expected %g)", oiio[0], grey);
    Effect ctx, inst;
    if (!describeReader(p, ctx) || !createReader(p, path, ctx, inst)) {
        return;
    }
    Clip* out = ctx.clips.count(kOfxImageEffectOutputClipName) ? ctx.clips[kOfxImageEffectOutputClipName] : nullptr;
    if (out && ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
        out->connected = true;
        setOverrideInt(&ctx, "filePremult", 1);
        setOverrideInt(&ctx, "outputPremult", 1);
        setOverrideInt(&ctx, "outputComponents", 0); // RGBA
        const float want[4] = { oiio[0], hasAlpha ? oiio[0] : oiio[1], hasAlpha ? oiio[0] : 0.f, hasAlpha ? oiio[1] : 1.f };
        float px[4] = { 0.f, 0.f, 0.f, 0.f };
        const bool rendered = renderPixel(p, inst, out, kOfxImageComponentRGBA, px);
        check(rendered && samePixel(px, want, 2.f / 255), "RGBA render: (%g, %g, %g, %g) (expected (%g, %g, %g, %g))", px[0], px[1], px[2], px[3], want[0], want[1], want[2], want[3]);
    } else {
        check(false, "set the file: %s", persistentError().c_str());
    }
    p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

int
main(int argc,
     char** argv)
{
    if ((argc != 2) && !((argc == 3) && !std::strcmp(argv[2], "--multiplane"))) {
        std::printf("usage: %s <scratch dir> [--multiplane]\n", argv[0]);

        return 2;
    }
    const std::string dir = argv[1];
    const bool multiplane = (argc == 3);
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // (the output before a crash)
    initHost();
    if (multiplane) {
        setMultiPlanarHost();
    }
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
    const OIIO::TypeDesc half = OIIO::TypeDesc::HALF;
    const OIIO::TypeDesc u8 = OIIO::TypeDesc::UINT8;
    const OIIO::TypeDesc u16 = OIIO::TypeDesc::UINT16;
    const OIIO::TypeDesc u32 = OIIO::TypeDesc::UINT32;
    const OIIO::TypeDesc f32 = OIIO::TypeDesc::FLOAT;
    const auto rgb = kOfxImageComponentRGB;
    const auto rgba = kOfxImageComponentRGBA;
    const Case cases[] = {
        { "OpenEXR, Y (luminance)", "one_Y.exr", { "Y" }, half, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false },
        { "OpenEXR, R", "one_R.exr", { "R" }, half, -1, kOfxImageComponentRGB, { eColor, eZero, eZero, eOne }, "Color.R", false },
        { "OpenEXR, G", "one_G.exr", { "G" }, half, -1, kOfxImageComponentRGB, { eZero, eColor, eZero, eOne }, "Color.G", false },
        { "OpenEXR, B", "one_B.exr", { "B" }, half, -1, kOfxImageComponentRGB, { eZero, eZero, eColor, eOne }, "Color.B", false },
        { "OpenEXR, A", "one_A.exr", { "A" }, half, 0, kOfxImageComponentAlpha, { eZero, eZero, eZero, eAlpha }, "Color.Alpha", false },
        { "OpenEXR, alpha", "one_alpha.exr", { "alpha" }, half, 0, kOfxImageComponentAlpha, { eZero, eZero, eZero, eAlpha }, "Color.Alpha", false },
        { "OpenEXR, Z (depth)", "one_Z.exr", { "Z" }, half, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "depth.Z", false },
        { "OpenEXR, mask", "one_mask.exr", { "mask" }, half, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "mask", false },
        { "grey TIFF, 16 bits", "grey.tif", { "Y" }, u16, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false },
        { "grey PNG, 16 bits", "grey16.png", { "Y" }, u16, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false },
        { "grey JPEG", "grey.jpg", { "Y" }, u8, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false, 2.f / 255 },
        { "grey PNG", "grey.png", { "Y" }, u8, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false },
        { "PGM", "grey.pgm", { "Y" }, u8, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false },
        { "PBM (white)", "white.pbm", {}, u8, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false },
        { "grey and alpha PNG", "greyA.png", { "Y", "A" }, u8, 1, kOfxImageComponentRGBA, { eColor, eColor, eColor, eAlpha }, "Color.YA", true },
        { "OpenEXR, Y and A", "YA.exr", { "Y", "A" }, half, 1, kOfxImageComponentRGBA, { eColor, eColor, eColor, eAlpha }, "Color.YA", false },
        { "OpenEXR, R and A", "RA.exr", { "R", "A" }, half, 1, kOfxImageComponentRGBA, { eColor, eZero, eZero, eAlpha }, "Color.RA", false },
        // a channel of the color layer and one of another layer: the color layer
        { "OpenEXR, Y and Z", "YZ.exr", { "Y", "Z" }, half, -1, kOfxImageComponentRGB, { eColor, eColor, eColor, eOne }, "Color.Y", false },
        { "OpenEXR, R and Z", "RZ.exr", { "R", "Z" }, half, -1, kOfxImageComponentRGB, { eColor, eZero, eZero, eOne }, "Color.R", false },
        // TIFF MinIsWhite (#595): the grey is inverted (also not twice in 8 bits), the alpha is not
        { "MinIsWhite TIFF, 8 bits", "miw8.tif", { "Y" }, u8, -1, rgb, { eColor, eColor, eColor, eOne }, "Color.Y", false, 1e-3f, true },
        { "MinIsWhite TIFF, 16 bits", "miw16.tif", { "Y" }, u16, -1, rgb, { eColor, eColor, eColor, eOne }, "Color.Y", false, 1e-3f, true },
        { "MinIsWhite TIFF, 32 bits", "miw32.tif", { "Y" }, u32, -1, rgb, { eColor, eColor, eColor, eOne }, "Color.Y", false, 1e-3f, true },
        { "MinIsWhite TIFF, float (as it is)", "miwf.tif", { "Y" }, f32, -1, rgb, { eColor, eColor, eColor, eOne }, "Color.Y", false, 1e-3f, true },
        { "MinIsWhite TIFF, grey and alpha, 8 bits", "miwA8.tif", { "Y", "A" }, u8, 1, rgba, { eColor, eColor, eColor, eAlpha }, "Color.YA", true, 1e-3f, true },
        { "MinIsWhite TIFF, grey and alpha, 16 bits", "miwA16.tif", { "Y", "A" }, u16, 1, rgba, { eColor, eColor, eColor, eAlpha }, "Color.YA", true, 1e-3f, true },
        { "MinIsWhite TIFF, grey and alpha, 32 bits", "miwA32.tif", { "Y", "A" }, u32, 1, rgba, { eColor, eColor, eColor, eAlpha }, "Color.YA", true, 1e-3f, true },
    };
    for (const Case& c : cases) {
        testCase(p, dir, c, multiplane);
    }
    testMinIsWhiteJpeg(p, dir);
    testColourPartSecond(p, dir, multiplane);
    if (multiplane) {
        testLayerPick(p, dir);
        testTwoChannelLayerAlpha(p, dir);
        testRestoreOldProject(p, dir, "one_Y.exr", { "Y" }, -1, kOfxImageComponentRGB, "Color.Y", nullptr);
        testRestoreOldProject(p, dir, "one_A.exr", { "A" }, 0, kOfxImageComponentAlpha, "Color.Alpha", nullptr);
        testRestoreOldProject(p, dir, "one_A.exr", { "A" }, 0, kOfxImageComponentAlpha, "Color.Y", "one_Y.exr");
        testRestoreWideLayer(p, dir);
    }
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    std::printf("%s (%d failure%s)\n", gFailures ? "FAIL" : "PASS", gFailures, gFailures == 1 ? "" : "s");

    return gFailures ? 1 : 0;
}
