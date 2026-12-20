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
 * reader_window_test — render windows and render scales of ReadOIIO, ReadPFM and ReadPNG (issues #160, #163, #232,
 * #234, #371), driven by the in-process host (ofx_test_host.h). Built with AddressSanitizer and UBSan's
 * signed-integer-overflow check (ctest test-reader-window), and the output image is between two guard pages (PROT_NONE), flush against one of them, so that a write out of it
 * crashes.
 *
 *  - render scale 1/2: GenericReader decodes a full-resolution window into its buffer, then downscales it; decode()
 *    gets a render scale of 1 (ReadPFM asserts it, #160; ReadOIIO gets the scale of the MIP level it reads, #73)
 *  - ReadOIIO, multi-resolution files (tiled MIP-mapped EXR and TIFF, a pyramid TIFF whose levels are subimages) at
 *    render scales 1/2, 1/4 and 1/8: the pixels of the file's MIP level, where its pixels are exactly the boxes that
 *    GenericReader halves into one (#73), else level 0 downscaled (odd sizes, the black border of Edge Pixels, a
 *    pyramid TIFF); also with a pixel aspect ratio of 2 (#566)
 *  - ReadOIIO, the reduced resolutions of JPEG, JPEG 2000, HTJ2K and DNG files (the oiio:ReducedResolutions hint,
 *    #73), and the levels of an untiled DDS file, at render scales 1 to 1/8: the level that OpenImageIO gives with the
 *    hint, where it is exact (none without Natron's OpenImageIO patches, except DDS), else level 0 downscaled; close
 *    to level 0 downscaled, with the same mean brightness
 *  - render windows narrower than the image (a few columns, a few rows, a box, a pixel, at the edges), at scale 1
 *    (decode() writes in the output image, or in GenericReader's buffer if the image is premultiplied by
 *    GenericReader) and 1/2 (GenericReader's buffer): only the window is written, with the pixels of the whole
 *    image's render (#163). ReadOIIO supports tiles: also with an output image that is the render window only.
 *    (ReadOIIO reads with OpenImageIO's ImageInput.)
 *  - render windows partly or entirely out of the RoD, in an image that covers the RoD and the window (and, for
 *    ReadOIIO, of the window): transparent black out of the RoD (#232)
 *  - the files: ReadOIIO, float TIFF (grey, RGB, RGBA), scanline and tiled EXR with a data window smaller than the
 *    display window, and an EXR whose data window has a negative origin and extends past the display window; ReadPFM,
 *    an RGB and a grey PFM; ReadPNG (if built with libpng), 8-bit RGB and RGBA, 16-bit grey and RGBA, interlaced 8-bit
 *    RGB and 16-bit RGBA PNG. Each one with two filePremult values: decode() writes in the output image at scale 1
 *    (Opaque RGB, PreMultiplied RGBA), or in GenericReader's buffer, which GenericReader then premultiplies
 *    (UnPreMultiplied). At scale 1, the whole image is the file's pixels, and alpha is checked (1 for Opaque files,
 *    also in the black border that ReadOIIO adds around a data window).
 *  - files without alpha (RGB and grey PFM and TIFF, RGB PNG), read as RGBA with each filePremult, without and with
 *    an OCIO conversion (x2 to x1 of swap.ocio, next to $OCIO): the file's colours (times 2) and alpha 1 (#234); the
 *    same in the generator context, where the host chooses the output components (RGBA) whatever Output Components
 *    (guessed from the file: RGB) asks (#692: the render failed); an RGBA TIFF and PNG with Output Components
 *    RGB into an RGBA output (Opaque, as declared: the file's colours, not premultiplied, and alpha 1), and Output
 *    Components RGBA into an RGB output; RGB, RGBA and grey files into an Alpha output that the host chooses (#694:
 *    one rule for every reader): 1 with Output Components RGB (Opaque), else the file's alpha, the grey of a grey
 *    file, and 1 for an RGB file
 *  - the Output Components guessed when the file is set: RGB for a grey file in ReadPFM, ReadOIIO (TIFF) and ReadPNG
 *    (#740: ReadPFM guessed Alpha)
 *  - ReadPNG files with an offset (oFFs) near the limits of an int, at scales 1/2 and 1/4: the render of the file
 *    without an offset, translated (#371)
 *  - ReadOIIO, tiled data windows that end near INT_MAX, in a synthetic OpenImageIO format: the windows are the ones
 *    of the same pixels at x = y = 128 if the last tile ends at INT_MAX, and the renders fail with an error message
 *    if it ends past it (#466: the rounding to the tiles overflowed an int, and so does OpenImageIO's read_tiles()
 *    before 3.1.19 and 3.2.2); windows at the limits of int (ends past INT_MAX, an X offset of 2^31, a y flip past
 *    INT_MAX, a negative size): the RoD and the renders fail with an error message, and windows that end at INT_MAX
 *    (also 300 rows, more than a block of scanlines) read the same pixels as at the origin (#485: these overflowed)
 *  - ReadOIIO's display window params (Edge Pixels, Offset Negative Display Window): shown for the formats that have
 *    a display window (EXR, DPX), hidden for TIFF (#335: they were shown for the ".exr" extension only)
 *  - render scales that are not a power of two (0.75, 1/3), not the same in x and y (0.5 x 0.75, 1 x 0.5), or above 1
 *    (2): the file's image, scaled (the mean of the pixels that each pixel covers, premultiplied after the mean for an
 *    UnPreMultiplied file), and the windows as above (#194); and the PNG offsets above at scale 0.75
 *  - a file rewritten with a smaller or larger image, rendered with the RoD that the host got before (decode() then
 *    gets a render window that is not the file's): only the window is written, and for an Opaque file, alpha is 1 in
 *    the new image and the rest of the window is transparent black (#232)
 *  - concurrent renders while another thread replaces the file by smaller and larger ones (#163): only the
 *    windows are written, alpha is 1 in the image and 0 in the black (Opaque files); ReadOIIO also while the TIFF
 *    file is overwritten in place (#242): the renders may fail, but must not crash or write out of their windows
 *
 * Usage: reader_window_test <scratch dir>   (needs $OCIO, see tests/CMakeLists.txt, and swap.ocio in its directory)
 *        $READER_WINDOW_ONLY: run only the tests whose title contains it (e.g. "ReadPFM", "rewrite", "scale 0.5")
 *        $READER_WINDOW_MULTIPLANE=1: only the 2-part EXR tests, in a Natron-like host (dynamic choices, plane suite):
 *        a part smaller than the other, and (with OpenEXR, HAVE_OPENEXR) MIP-mapped parts at render scales 1 to 1/8
 *        $READER_WINDOW_REQUIRE_REDUCED=1: fail if OpenImageIO decodes no reduced resolution of a JPEG, JPEG 2000 or
 *        RAW file (with Natron's OpenImageIO patches)
 *        $READER_WINDOW_DUMP: a directory where the render of the whole RoD of each test is written (raw RGBA float)
 * Exit status: 0 = all checks passed.
 */
#include "dng_writer.h"
#include "ofx_test_host.h"
#include "ofxsCoords.h"
#include "ofxsMacros.h"

#include <OpenImageIO/imageio.h>
#ifdef HAVE_OPENEXR
// (OpenImageIO can't write the MIP levels of a multi-part file: its AppendMIPLevel needs a single-part output,
// OpenImageIO 3.1.17 exroutput.cpp:680-684)
#include <ImfChannelList.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfMultiPartOutputFile.h>
#include <ImfPartType.h>
#include <ImfTileDescription.h>
#include <ImfTiledOutputPart.h>
#endif
#ifdef HAVE_PNG
#include <png.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

// the number of times that ReadOIIO opened a file (OIIO/ReadOIIO.cpp, built with READ_OIIO_COUNT_OPENS, #73)
extern std::atomic<unsigned> gReadOIIOFileOpens;

namespace {

// $READER_WINDOW_ONLY: run only the tests whose title contains it (e.g. "ReadPFM", "rewrite", "scale 0.5")
bool
selected(const std::string& title)
{
    const char* only = std::getenv("READER_WINDOW_ONLY");

    return !only || title.find(only) != std::string::npos;
}

// Whether the environment variable name is "1".
bool
envIsOne(const char* name)
{
    const char* value = std::getenv(name);

    return value && !std::strcmp(value, "1");
}

std::string
strprintf(const char* fmt, ...)
{
    char buf[512];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, a);
    va_end(a);

    return buf;
}

// ------------------------------------------------------------------ an output image between guard pages

// A buffer of n bytes between two pages that can't be accessed, flush against the second one (atEnd) or the
// first one: a write just out of the buffer, after or before it, crashes.
class GuardedBuffer {
public:
    GuardedBuffer() = default;
    GuardedBuffer(const GuardedBuffer&) = delete;
    GuardedBuffer& operator=(const GuardedBuffer&) = delete;
    ~GuardedBuffer() { release(); }

    char* alloc(size_t n, bool atEnd)
    {
        release();
        const size_t page = pageSize();
        const size_t inside = ((n + page - 1) / page) * page;
        _size = inside + 2 * page;
#ifdef _WIN32
        _base = (char*)VirtualAlloc(nullptr, _size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        DWORD old;
        if (_base) {
            VirtualProtect(_base, page, PAGE_NOACCESS, &old);
            VirtualProtect(_base + page + inside, page, PAGE_NOACCESS, &old);
        }
#else
        void* p = mmap(nullptr, _size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        _base = (p == MAP_FAILED) ? nullptr : (char*)p;
        if (_base) {
            mprotect(_base, page, PROT_NONE);
            mprotect(_base + page + inside, page, PROT_NONE);
        }
#endif
        if (!_base) {
            std::printf("FAIL: cannot allocate %zu bytes\n", _size);
            std::exit(1);
        }

        return atEnd ? _base + page + inside - n : _base + page;
    }

private:
    static size_t pageSize()
    {
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);

        return si.dwPageSize;
#else
        return (size_t)sysconf(_SC_PAGESIZE);
#endif
    }

    void release()
    {
        if (_base) {
#ifdef _WIN32
            VirtualFree(_base, 0, MEM_RELEASE);
#else
            munmap(_base, _size);
#endif
            _base = nullptr;
        }
    }

    char* _base = nullptr;
    size_t _size = 0;
};

// The value of the pixels that the plug-in did not write (see fillUnwritten()), compared on its bits (never as a float)
const uint32_t kUnwrittenBits = 0xc49a5a5au; // -1234.8...

bool
isUnwrittenBits(const float* p)
{
    return hasBits(p, kUnwrittenBits);
}

bool
sameBits(const float* a,
         const float* b)
{
    return !std::memcmp(a, b, sizeof(float));
}

// ------------------------------------------------------------------ a reader instance

// An instance of a reader in the Reader context, with its own clips and params (separate instances can render
// concurrently), and an RGBA float output image.
struct Reader {
    OfxPlugin* p = nullptr;
    Effect ctx; // context descriptor: clips and params
    Effect inst;
    bool created = false;
    Clip* out = nullptr;
    OfxRectI rod = { 0, 0, 0, 0 }; // in pixels at the scale of prepare()
    // the output's pixel aspect ratio: the one of getClipPreferences(), set on the output clip and images by create()
    double par = 1.;
    OfxRectI img = { 0, 0, 0, 0 }; // the bounds of the output image
    int rowBytes = 0;
    float* data = nullptr;
    GuardedBuffer buffer;

    // filePremult: 0 Opaque, 1 PreMultiplied, 2 UnPreMultiplied (the output is premultiplied)
    // outputLayer: if not empty, ReadOIIO's output layer (its kParamChannelOutputLayerChoice string param, in a host
    // that supports dynamic choices and multiple planes)
    // ocioConfig, ocioInput, ocioOutput: if not empty, the OCIO config file (instead of $OCIO), and the input and
    // output colorspaces (set after the reader guessed them from the file)
    std::string ocioConfig, ocioInput, ocioOutput;
    // the context of the instance, Output Components (its index in the menu: 0 RGBA, 1 RGB for these readers; -1:
    // the value guessed from the file), and the components of the output image (in the generator context, the host
    // chooses them whatever getClipPreferences asks)
    const char* context = kOfxImageEffectContextReader;
    int outputComponents = 0;
    const char* outComps = kOfxImageComponentRGBA;
    std::string preferredComponents; // the Output components that getClipPreferences asks for
    std::string preferredPremult; // the premultiplication that getClipPreferences declares

    bool create(OfxPlugin* plugin, const std::string& filename, int filePremult, const std::string& outputLayer = std::string())
    {
        p = plugin;
        PropSet inArgs;
        pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, context);
        if (!ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
            std::printf("  describeInContext failed\n");

            return false;
        }
        setOverrideString(&ctx, kOfxImageEffectFileParamName, filename);
        if (!ocioConfig.empty()) {
            setOverrideString(&ctx, "ocioConfigFile", ocioConfig); // GenericOCIO loads it when the instance is created
        }
        if (!outputLayer.empty()) {
            setOverrideString(&ctx, "outputLayerChoice", outputLayer);
        }
        inst.delegate = &ctx;
        setInstanceProps(inst, 100, 100, 1, context);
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
        // the user set the filename: guessParamsFromFilename, frame range...
        if (!ok(instanceChanged(p, inst, kOfxImageEffectFileParamName))) {
            std::printf("  instanceChanged(filename) failed\n");

            return false;
        }
        // UnPreMultiplied: GenericReader premultiplies the image, from its buffer; Opaque or PreMultiplied (the
        // output's premultiplication): decode() writes in the output image, at scale 1
        setOverrideInt(&ctx, "filePremult", filePremult);
        setOverrideInt(&ctx, "outputPremult", 1);
        if (!ocioInput.empty()) {
            setOverrideString(&ctx, "ocioInputSpace", ocioInput);
            setOverrideString(&ctx, "ocioOutputSpace", ocioOutput);
        }
        if (outputComponents >= 0) {
            setOverrideInt(&ctx, "outputComponents", outputComponents);
        }
        out->connected = true;
        setupClipImage(out, 1, 1, outComps, kOfxBitDepthFloat, false);
        PropSet o;
        if (!ok(p->mainEntry(kOfxImageEffectActionGetClipPreferences, EH(inst), nullptr, PH(&o)))) {
            std::printf("  getClipPreferences failed\n");

            return false;
        }
        const char* prefsComponents = nullptr;
        if (ok(pGetString(PH(&o), "OfxImageClipPropComponents_" kOfxImageEffectOutputClipName, 0, &prefsComponents)) && prefsComponents) {
            preferredComponents = prefsComponents;
        }
        const char* prefsPremult = nullptr;
        if (ok(pGetString(PH(&o), kOfxImageEffectPropPreMultiplication, 0, &prefsPremult)) && prefsPremult) {
            preferredPremult = prefsPremult;
        }
        // (as the host does with the clip preferences)
        double prefsPar = 0.;
        if (ok(pGetDouble(PH(&o), "OfxImageClipPropPAR_" kOfxImageEffectOutputClipName, 0, &prefsPar)) && (prefsPar > 0.)) {
            par = prefsPar;
        }
        pSetDouble(PH(&out->props), kOfxImagePropPixelAspectRatio, 0, par);
        pSetDouble(PH(&out->image), kOfxImagePropPixelAspectRatio, 0, par);

        return true;
    }

    // getRegionOfDefinition at the given render scale (rod, in pixels at that scale)
    OfxStatus getRoD(double scale) { return getRoD(OfxPointD { scale, scale }); }
    OfxStatus getRoD(const OfxPointD& scale)
    {
        PropSet a;
        pSetDouble(PH(&a), kOfxPropTime, 0, 1.);
        double rs[2] = { scale.x, scale.y };
        pSetDoubleN(PH(&a), kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(PH(&a), kFnOfxImageEffectPropView, 0, 0);
        PropSet o;
        OfxStatus st = p->mainEntry(kOfxImageEffectActionGetRegionOfDefinition, EH(inst), PH(&a), PH(&o));
        if (!ok(st)) {
            return st;
        }
        double r[4] = { 0., 0., 0., 0. };
        pGetDoubleN(PH(&o), kOfxImageEffectPropRegionOfDefinition, 4, r);
        // (canonical x = pixel x * PAR / render scale)
        rod = { (int)std::floor(r[0] * scale.x / par), (int)std::floor(r[1] * scale.y), (int)std::ceil(r[2] * scale.x / par), (int)std::ceil(r[3] * scale.y) };

        return kOfxStatOK;
    }

    // an output image with the given bounds (in pixels at the render scale), between guard pages, every value
    // unwritten; the RoD of the image is rod
    void setImage(const OfxRectI& bounds, double scale, bool atEnd) { setImage(bounds, OfxPointD { scale, scale }, atEnd); }
    void setImage(const OfxRectI& bounds, const OfxPointD& scale, bool atEnd)
    {
        img = bounds;
        double rs[2] = { scale.x, scale.y };
        const int w = img.x2 - img.x1;
        const int h = img.y2 - img.y1;
        rowBytes = w * componentCount(outComps) * (int)sizeof(float);
        const size_t n = (size_t)rowBytes * h;
        data = (float*)buffer.alloc(n, atEnd);
        fillUnwritten(data, n / sizeof(float), kUnwrittenBits);
        OfxPropertySetHandle ip = PH(&out->image);
        pSetPointer(ip, kOfxImagePropData, 0, data);
        int b[4] = { img.x1, img.y1, img.x2, img.y2 };
        pSetIntN(ip, kOfxImagePropBounds, 4, b);
        int r[4] = { rod.x1, rod.y1, rod.x2, rod.y2 };
        pSetIntN(ip, kOfxImagePropRegionOfDefinition, 4, r);
        pSetInt(ip, kOfxImagePropRowBytes, 0, rowBytes);
        pSetDoubleN(ip, kOfxImageEffectPropRenderScale, 2, rs);
        double rd[4] = { rod.x1 * par / scale.x, rod.y1 / scale.y, rod.x2 * par / scale.x, rod.y2 / scale.y };
        pSetDoubleN(PH(&out->props), kOfxImageEffectPropRegionOfDefinition, 4, rd);
    }

    // render a window (in pixels at the render scale)
    OfxStatus render(const OfxRectI& window, double scale, bool sequential) { return render(window, OfxPointD { scale, scale }, sequential); }
    OfxStatus render(const OfxRectI& window, const OfxPointD& scale, bool sequential)
    {
        PropSet ra = makeRenderInArgs(1., 0, 0);
        int win[4] = { window.x1, window.y1, window.x2, window.y2 };
        pSetIntN(PH(&ra), kOfxImageEffectPropRenderWindow, 4, win);
        double rs[2] = { scale.x, scale.y };
        pSetDoubleN(PH(&ra), kOfxImageEffectPropRenderScale, 2, rs);
        pSetInt(PH(&ra), kOfxImageEffectPropSequentialRenderStatus, 0, sequential ? 1 : 0);

        return p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&ra), nullptr);
    }

    const float* pixel(int x, int y) const
    {
        return reinterpret_cast<const float*>(reinterpret_cast<const char*>(data) + (size_t)(y - img.y1) * rowBytes) + (size_t)(x - img.x1) * componentCount(outComps);
    }

    ~Reader()
    {
        if (created) {
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
    }
};

// A whole image (RGBA float), copied from a render of the RoD
struct Image {
    OfxRectI bounds = { 0, 0, 0, 0 };
    std::vector<float> pixels;

    const float* pixel(int x, int y) const { return &pixels[((size_t)(y - bounds.y1) * (bounds.x2 - bounds.x1) + (x - bounds.x1)) * 4]; }
};

// ------------------------------------------------------------------ the files

// The files' values, at pixel (x, y) of the file (y down from the top line), channel c (3: alpha)
float
floatValue(int x,
           int y,
           int c)
{
    if (c == 3) {
        return 0.25f + (((x + 2 * y) % 4 + 4) % 4) * 0.25f; // 0.25 to 1 (also for negative x or y)
    }

    return (((x + 3 * y + 7 * c) % 97 + 97) % 97) / 16.f + c * 0.0625f;
}

unsigned char
byteValue(int x,
          int y,
          int c)
{
    if (c == 3) {
        return (unsigned char)(64 + ((x + 2 * y) % 3) * 64);
    }

    return (unsigned char)((x * 5 + y * 11 + c * 67) & 0xff);
}

unsigned short
shortValue(int x,
           int y,
           int c)
{
    return (unsigned short)((byteValue(x, y, c) << 8) | ((x * 3 + y * 5 + c * 11) & 0xff));
}

enum FileKind {
    eTIFF, // float TIFF
    eEXR, // float EXR, scanlines, data window in the display window
    eEXRTiled, // the same, tiled
    ePFM,
    ePNG, // 8-bit PNG
};

struct File {
    const char* plugin;
    FileKind kind;
    int width, height; // the display window (the image of PNG, TIFF and PFM)
    int nchannels;
    int dataX, dataY, dataW, dataH; // EXR: the data window, in the display window (y down)
    int pngBits = 8; // PNG: 8 or 16 bits
    bool pngInterlaced = false; // PNG: Adam7 interlacing
    int pngOffsetX = 0, pngOffsetY = 0; // PNG: the image offset (oFFs chunk, in pixels), the origin of the bounds

    bool isFloat() const { return kind != ePNG; }
    bool isEXR() const { return (kind == eEXR) || (kind == eEXRTiled); }

    // the frame bounds of the file in OFX pixels: the image, or the data window of an EXR (y flipped), with the
    // 1-pixel black border that ReadOIIO adds around a data window that is not the display window (Edge Pixels: Auto)
    OfxRectI frameBounds() const
    {
        if (!isEXR()) {
            return { 0, 0, width, height };
        }
        OfxRectI b = { dataX, height - (dataY + dataH), dataX + dataW, height - dataY };
        if ((dataX != 0) || (dataY != 0) || (dataW != width) || (dataH != height)) {
            b.x1 -= 1;
            b.y1 -= 1;
            b.x2 += 1;
            b.y2 += 1;
        }

        return b;
    }

    // the value of the file's channel c at file pixel (fx, fy) (y down), as the reader reads it
    float fileValue(int fx, int fy, int c) const
    {
        if (isFloat()) {
            return floatValue(fx, fy, c);
        }
        if (pngBits == 16) {
            return shortValue(fx, fy, c) * (1.f / 65535);
        }

        return byteValue(fx, fy, c) * (1.f / 255);
    }
    bool hasData(int fx, int fy) const
    {
        if ((kind != eEXR) && (kind != eEXRTiled)) {
            return fx >= 0 && fx < width && fy >= 0 && fy < height;
        }

        return fx >= dataX && fx < dataX + dataW && fy >= dataY && fy < dataY + dataH;
    }

    // the value of OFX pixel (x, y) at render scale 1 of the RGBA output, channel c, read with the given filePremult
    // (premultiplied by GenericReader if 2)
    float expected(int x, int y, int c, int filePremult) const
    {
        // PFM is stored bottom-up, the others top-down
        const int fx = x;
        const int fy = (kind == ePFM) ? y : height - 1 - y;
        if (!hasData(fx, fy)) {
            // black, out of the data window (e.g. the border that ReadOIIO adds around it): transparent, unless the
            // file is Opaque (it is in the RoD: GenericReader sets alpha to 1)
            return ((c == 3) && (nchannels < 4) && (filePremult == 0)) ? 1.f : 0.f;
        }
        // the alpha of the output: 1 for a file without alpha, whatever filePremult is (#234)
        const float alpha = (nchannels == 4) ? fileValue(fx, fy, 3) : 1.f;
        if (c == 3) {
            return alpha;
        }
        // a grey file (1 channel): R = G = B
        const int fc = (nchannels == 1) ? 0 : c;
        const float value = fileValue(fx, fy, fc);

        return (filePremult == 2) ? value * alpha : value;
    }
};

bool
writePFM(const std::string& path,
         const File& f)
{
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) {
        return false;
    }
    // a negative scale: little-endian
    const uint16_t one = 1;
    const bool littleEndian = *(const unsigned char*)&one == 1;
    // "PF": RGB, "Pf": grey
    const int C = (f.nchannels == 1) ? 1 : 3;
    std::fprintf(file, "P%c\n%d %d\n%s\n", (C == 1) ? 'f' : 'F', f.width, f.height, littleEndian ? "-1.0" : "1.0");
    std::vector<float> line((size_t)f.width * C);
    for (int y = 0; y < f.height; ++y) { // bottom-up
        for (int x = 0; x < f.width; ++x) {
            for (int c = 0; c < C; ++c) {
                line[(size_t)x * C + c] = floatValue(x, y, c);
            }
        }
        std::fwrite(line.data(), sizeof(float), line.size(), file);
    }

    return std::fclose(file) == 0;
}

bool
writeOIIO(const std::string& path,
          const File& f)
{
    const bool isExr = (f.kind == eEXR) || (f.kind == eEXRTiled);
    const int w = isExr ? f.dataW : f.width;
    const int h = isExr ? f.dataH : f.height;
    OIIO::ImageSpec spec(w, h, f.nchannels, f.isFloat() ? OIIO::TypeDesc::FLOAT : OIIO::TypeDesc::UINT8);
    if (isExr) {
        spec.x = f.dataX;
        spec.y = f.dataY;
        spec.full_x = 0;
        spec.full_y = 0;
        spec.full_width = f.width;
        spec.full_height = f.height;
        if (f.kind == eEXRTiled) {
            spec.tile_width = 16;
            spec.tile_height = 16;
        }
    }
    if (f.nchannels == 4) {
        spec.alpha_channel = 3;
        if (!isExr) {
            // the values are not premultiplied: TIFF and PNG store them as is (EXR files are always premultiplied:
            // the test reads them as unpremultiplied anyway)
            spec.attribute("oiio:UnassociatedAlpha", 1);
        }
    }
    std::vector<float> fpix;
    std::vector<unsigned char> bpix;
    const int x0 = isExr ? f.dataX : 0;
    const int y0 = isExr ? f.dataY : 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < f.nchannels; ++c) {
                if (f.isFloat()) {
                    fpix.push_back(floatValue(x + x0, y + y0, c));
                } else {
                    bpix.push_back(byteValue(x, y, c));
                }
            }
        }
    }
    auto out = OIIO::ImageOutput::create(path);
    if (!out || !out->open(path, spec)) {
        std::printf("  cannot write %s: %s\n", path.c_str(), out ? out->geterror().c_str() : OIIO::geterror().c_str());

        return false;
    }
    const bool written = f.isFloat() ? out->write_image(OIIO::TypeDesc::FLOAT, fpix.data()) : out->write_image(OIIO::TypeDesc::UINT8, bpix.data());

    return out->close() && written;
}

#ifdef HAVE_PNG
// A PNG file (8 or 16 bits, interlaced or not), written with libpng (OpenImageIO does not write interlaced PNG files)
bool
writePNG(const std::string& path,
         const File& f)
{
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) {
        return false;
    }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!info || setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, info ? &info : nullptr);
        std::fclose(file);

        return false;
    }
    png_init_io(png, file);
    static const int colorTypes[] = { PNG_COLOR_TYPE_GRAY, PNG_COLOR_TYPE_GRAY_ALPHA, PNG_COLOR_TYPE_RGB, PNG_COLOR_TYPE_RGB_ALPHA };
    png_set_IHDR(png, info, f.width, f.height, f.pngBits, colorTypes[f.nchannels - 1],
                 f.pngInterlaced ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    if ((f.pngOffsetX != 0) || (f.pngOffsetY != 0)) {
        png_set_oFFs(png, info, f.pngOffsetX, f.pngOffsetY, PNG_OFFSET_PIXEL);
    }
    png_write_info(png, info);
    const size_t bytes = (f.pngBits == 16) ? 2 : 1;
    const size_t rowBytes = (size_t)f.width * f.nchannels * bytes;
    std::vector<unsigned char> pixels(rowBytes * f.height);
    std::vector<png_bytep> rows(f.height);
    for (int y = 0; y < f.height; ++y) { // top-down
        rows[y] = &pixels[rowBytes * y];
        for (int x = 0; x < f.width; ++x) {
            for (int c = 0; c < f.nchannels; ++c) {
                unsigned char* px = rows[y] + ((size_t)x * f.nchannels + c) * bytes;
                if (f.pngBits == 16) {
                    const unsigned short v = shortValue(x, y, c);
                    px[0] = (unsigned char)(v >> 8); // big-endian
                    px[1] = (unsigned char)(v & 0xff);
                } else {
                    px[0] = byteValue(x, y, c);
                }
            }
        }
    }
    png_write_image(png, rows.data());
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);

    return std::fclose(file) == 0;
}
#endif

bool
writeFile(const std::string& path,
          const File& f)
{
#ifdef HAVE_PNG
    if (f.kind == ePNG) {
        return writePNG(path, f);
    }
#endif

    return (f.kind == ePFM) ? writePFM(path, f) : writeOIIO(path, f);
}

const char*
extension(FileKind k)
{
    switch (k) {
    case eTIFF:
        return ".tif";
    case eEXR:
    case eEXRTiled:
        return ".exr";
    case ePFM:
        return ".pfm";
    case ePNG:
        return ".png";
    }

    return "";
}

// ------------------------------------------------------------------ tests

// render windows: at scale 1, in pixels of the image (w x h); at scale 1/2 they are halved
std::vector<OfxRectI>
windows(const OfxRectI& r)
{
    const int w = r.x2 - r.x1;
    const int h = r.y2 - r.y1;
    std::vector<OfxRectI> v = {
        { r.x1 + w / 2, r.y1, r.x1 + w / 2 + 3, r.y2 }, // a few columns
        { r.x1, r.y1, r.x1 + 1, r.y2 }, // the left column
        { r.x2 - 1, r.y1, r.x2, r.y2 }, // the right column
        { r.x1, r.y1 + h / 2, r.x2, r.y1 + h / 2 + 2 }, // a few rows
        { r.x1, r.y1, r.x2, r.y1 + 1 }, // the bottom row
        { r.x1, r.y2 - 1, r.x2, r.y2 }, // the top row
        { r.x1 + w / 4, r.y1 + h / 4, r.x1 + w / 2, r.y1 + h / 2 }, // a box
        { r.x1 + w / 3, r.y1 + h / 3, r.x1 + w / 3 + 1, r.y1 + h / 3 + 1 }, // a pixel
        { r.x1, r.y1, r.x1 + 2, r.y1 + 2 }, // the bottom left corner
        { r.x2 - 2, r.y2 - 2, r.x2, r.y2 }, // the top right corner
    };

    return v;
}

// render windows partly or entirely out of the RoD r (in an image that covers them): the OFX spec says that "If an
// effect is asked to render outside of its region of definition, it should fill those pixels in with black
// transparent pixels"
std::vector<OfxRectI>
outsideWindows(const OfxRectI& r)
{
    const int w = r.x2 - r.x1;
    const int h = r.y2 - r.y1;
    std::vector<OfxRectI> v = {
        { r.x1 - 3, r.y1 + h / 3, r.x1 + 2, r.y1 + h / 2 }, // across the left edge
        { r.x2 - 2, r.y2 - 2, r.x2 + 5, r.y2 + 4 }, // across the top right corner
        { r.x1 + w / 2, r.y1 - 4, r.x1 + w / 2 + 3, r.y2 + 3 }, // a few columns, longer than the RoD
        { r.x1 - 4, r.y1 - 4, r.x2 + 4, r.y2 + 4 }, // the RoD and a border
        { r.x2 + 2, r.y1, r.x2 + 6, r.y1 + 3 }, // right of the RoD
        { r.x1, r.y1 - 5, r.x1 + 4, r.y1 - 1 }, // below the RoD
    };

    return v;
}

OfxRectI
boundingBox(const OfxRectI& a,
            const OfxRectI& b)
{
    return { (std::min)(a.x1, b.x1), (std::min)(a.y1, b.y1), (std::max)(a.x2, b.x2), (std::max)(a.y2, b.y2) };
}

// The pixels of a render of window into r's image, compared to ref (the render of the whole RoD): the same bits in
// the window (transparent black out of the RoD), unwritten elsewhere. Returns the number of wrong values.
int
compareWindow(const Reader& r,
              const Image& ref,
              const OfxRectI& window)
{
    int bad = 0;
    const float zero = 0.f;
    for (int y = r.img.y1; y < r.img.y2; ++y) {
        for (int x = r.img.x1; x < r.img.x2; ++x) {
            const bool inWindow = x >= window.x1 && x < window.x2 && y >= window.y1 && y < window.y2;
            const bool inRoD = x >= ref.bounds.x1 && x < ref.bounds.x2 && y >= ref.bounds.y1 && y < ref.bounds.y2;
            const float* px = r.pixel(x, y);
            for (int c = 0; c < 4; ++c) {
                const bool good = inWindow ? sameBits(&px[c], inRoD ? &ref.pixel(x, y)[c] : &zero) : isUnwrittenBits(&px[c]);
                if (!good) {
                    if (bad < 3) {
                        std::printf("  pixel (%d,%d) channel %d (%s the window): %.9g\n", x, y, c, inWindow ? "in" : "out of", px[c]);
                    }
                    ++bad;
                }
            }
        }
    }

    return bad;
}

// "0.5" for a render scale of 0.5 in x and y, "1x0.5" for 1 in x and 0.5 in y
std::string
scaleName(const OfxPointD& scale)
{
    return (scale.x == scale.y) ? strprintf("%g", scale.x) : strprintf("%gx%g", scale.x, scale.y);
}

// $READER_WINDOW_DUMP: a directory where the whole renders are written (raw RGBA float, one file per test), to
// compare the images of two builds bit by bit (e.g. "cmp -s").
void
dumpImage(const std::string& title,
          const Image& image)
{
    const char* dir = std::getenv("READER_WINDOW_DUMP");
    if (!dir || !*dir) {
        return;
    }
    std::string name;
    for (char ch : title) {
        name.push_back((std::isalnum((unsigned char)ch) || ch == '.') ? ch : '_');
    }
    std::FILE* file = std::fopen((std::string(dir) + "/" + name + ".raw").c_str(), "wb");
    if (file) {
        std::fwrite(image.pixels.data(), sizeof(float), image.pixels.size(), file);
        std::fclose(file);
    }
}

// Returns the render of the whole RoD (empty if the instance or the RoD failed).
Image
testFileRenders(OfxPlugin* p,
                const std::string& path,
                const File& f,
                bool isOIIO,
                int filePremult,
                const OfxPointD& scale)
{
    Reader r;
    if (!r.create(p, path, filePremult)) {
        check(false, "create");

        return Image();
    }
    OfxStatus st = r.getRoD(scale);
    if (!ok(st)) {
        check(false, "getRegionOfDefinition = %d", st);

        return Image();
    }
    // the whole image
    r.setImage(r.rod, scale, true);
    gPersistentError.clear();
    st = r.render(r.rod, scale, false);
    check(ok(st) && gPersistentError.empty(), "render %d,%d,%d,%d = %d%s%s", r.rod.x1, r.rod.y1, r.rod.x2, r.rod.y2, st,
          gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
    Image ref;
    ref.bounds = r.rod;
    ref.pixels.assign(r.data, r.data + (size_t)(r.rod.x2 - r.rod.x1) * (r.rod.y2 - r.rod.y1) * 4);
    dumpImage(strprintf("%s %s filePremult %d scale %s", f.plugin + 16, path.substr(path.find_last_of("/\\") + 1).c_str(), filePremult, scaleName(scale).c_str()), ref);
    // the readers don't depend on kOfxImageEffectPropSequentialRenderStatus ("whether the effect is currently being
    // rendered in frame order on a single effect instance", not playback): the same image with 1
    {
        r.setImage(r.rod, scale, false);
        st = r.render(r.rod, scale, true);
        int differ = 0;
        for (size_t k = 0; k < ref.pixels.size(); ++k) {
            differ += sameBits(&ref.pixels[k], &r.data[k]) ? 0 : 1;
        }
        check(ok(st) && differ == 0, "the same render with a sequential render status of 1 (%d values differ)", differ);
    }
    if ((scale.x == 1.) && (scale.y == 1.)) {
        int bad = 0;
        for (int y = r.rod.y1; y < r.rod.y2; ++y) {
            for (int x = r.rod.x1; x < r.rod.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    const float v = f.expected(x, y, c, filePremult);
                    const float* px = ref.pixel(x, y);
                    if (!(std::fabs(px[c] - v) <= 1e-6f * (1.f + std::fabs(v)))) {
                        if (bad < 3) {
                            std::printf("  pixel (%d,%d) channel %d: %.9g, expected %.9g\n", x, y, c, px[c], v);
                        }
                        ++bad;
                    }
                }
            }
        }
        check(bad == 0, "the file's pixels, and alpha (%d wrong)", bad);
    } else {
        int unwritten = 0;
        for (float v : ref.pixels) {
            unwritten += isUnwrittenBits(&v) ? 1 : 0;
        }
        check(unwritten == 0, "every value written (%d not)", unwritten);
    }
    // the windows, in an image of the RoD (flush against the guard page after or before it) and, for a
    // reader that supports tiles, in an image of the window
    int failed = 0, bad = 0, n = 0;
    for (const OfxRectI& w : windows(r.rod)) {
        for (int k = 0; k < (isOIIO ? 4 : 2); ++k) {
            r.setImage((k < 2) ? r.rod : w, scale, (k % 2) == 0);
            gPersistentError.clear();
            st = r.render(w, scale, false);
            failed += (ok(st) && gPersistentError.empty()) ? 0 : 1;
            const int b = compareWindow(r, ref, w);
            if (b) {
                std::printf("  (window %d,%d,%d,%d, %s image%s: %d wrong)\n", w.x1, w.y1, w.x2, w.y2, (k < 2) ? "RoD" : "window",
                            (k % 2) == 0 ? " at the end guard" : " at the start guard", b);
            }
            bad += b;
            ++n;
        }
    }
    check(failed == 0 && bad == 0, "%d renders of narrow windows: %d failed, %d wrong values", n, failed, bad);
    // windows partly or entirely out of the RoD, in an image that covers the RoD and the window (a reader that does
    // not support tiles gets an image that has the whole RoD, kOfxImageEffectPropSupportsTiles: "If a clip or plugin
    // does not support tiled images, then the host should supply full RoD images to the effect whenever it fetches
    // one") and, for ReadOIIO, which supports tiles, in an image of the window: transparent black out of the RoD
    failed = bad = n = 0;
    for (const OfxRectI& w : outsideWindows(r.rod)) {
        for (int k = 0; k < (isOIIO ? 4 : 2); ++k) {
            r.setImage((k < 2) ? boundingBox(r.rod, w) : w, scale, (k % 2) == 0);
            gPersistentError.clear();
            st = r.render(w, scale, false);
            failed += (ok(st) && gPersistentError.empty()) ? 0 : 1;
            const int b = compareWindow(r, ref, w);
            if (b) {
                std::printf("  (window %d,%d,%d,%d, %s image%s: %d wrong)\n", w.x1, w.y1, w.x2, w.y2, (k < 2) ? "RoD+window" : "window",
                            (k % 2) == 0 ? " at the end guard" : " at the start guard", b);
            }
            bad += b;
            ++n;
        }
    }
    check(failed == 0 && bad == 0, "%d renders of windows out of the RoD: %d failed, %d wrong values", n, failed, bad);

    return ref;
}

// The filePremult values that testScales() renders f with, at each of its scales (1/2 included).
std::vector<int>
scaleFilePremults(const File& f)
{
    std::vector<int> filePremults = { (f.nchannels == 4) ? 1 : 0 };
    if (f.nchannels == 4) {
        filePremults.push_back(2);
    }

    return filePremults;
}

// leaveHalfScaleToTestScales: only for testFileAndScales(), which then calls testScales(): the renders at scale 1/2
// with the filePremult values of testScales() are left to it, since it makes the same renders (testFileRenders()) and
// also checks their values (#499).
void
testFile(OfxPlugin* p,
         const std::string& dir,
         const char* name,
         const File& f,
         bool leaveHalfScaleToTestScales = false)
{
    const std::string path = dir + "/" + name + extension(f.kind);
    if (!writeFile(path, f)) {
        check(false, "%s: write the file", name);

        return;
    }
    const bool isOIIO = !std::strcmp(f.plugin, "fr.inria.openfx.ReadOIIO");
    // Both paths of GenericReader::render() at scale 1: decode() into the output image (Opaque RGB files,
    // PreMultiplied RGBA files), and into GenericReader's buffer, which it then premultiplies (UnPreMultiplied
    // files). At scale 1/2, decode() always writes in the buffer.
    const int filePremults[2] = { (f.nchannels == 4) ? 2 : 0, (f.nchannels == 4) ? 1 : 2 };
    const std::vector<int> scaled = leaveHalfScaleToTestScales ? scaleFilePremults(f) : std::vector<int>();
    for (int filePremult : filePremults) {
        for (double scale : { 1., 0.5 }) {
            if ((scale == 0.5) && (std::find(scaled.begin(), scaled.end(), filePremult) != scaled.end())) {
                continue;
            }
            const std::string title = strprintf("%s %s, filePremult %d, scale %g", f.plugin + 16, name, filePremult, scale);
            if (!selected(title)) {
                continue;
            }
            std::printf("==== %s ====\n", title.c_str());
            testFileRenders(p, path, f, isOIIO, filePremult, OfxPointD { scale, scale });
        }
    }
}

// Render scales that are not a power of two, or not the same in x and y, or above 1 (#194). kOfxImageEffectPropRenderScale
// is "The proxy render scale currently being applied" (ofxImageEffect.h), and nothing in OFX restricts it to powers of
// two. GenericReader decoded the image at the nearest power of two and wrote it as is: at 0.75 or 2, a crop of the
// image; at 1/3, the image at 1/4; at 0.5 x 0.75 or 1 x 0.5, the image at 1/2 in x and y. Each pixel at render scale
// s must be the mean of the file's pixels that it covers (areaMean(), on the frame bounds), computed from the file's
// values (File::expected()):
//  - Opaque (RGB) or PreMultiplied (RGBA) files: the mean of the output values at scale 1 (GenericReader resamples
//    the decoded image into the output image);
//  - UnPreMultiplied RGBA files: GenericReader resamples the unpremultiplied image, then premultiplies it: the mean
//    colour times the mean alpha.
// Scale 1/2 is the power-of-two path (GenericReader halves the image), which already gives that mean: it checks the
// reference. Scale 2 covers part of one pixel: the file's pixel. The tolerance, 1e-6 relative (plus 1e-6 absolute),
// is a few float ulps of the values (up to 7): the reader computes in float (the conversion of 8-bit values, the
// halving, the premultiplication), the reference in double.
void
testScales(OfxPlugin* p,
           const std::string& dir,
           const char* name,
           const File& f)
{
    const std::string path = dir + "/scales-" + name + extension(f.kind);
    if (!writeFile(path, f)) {
        check(false, "%s: write the file", name);

        return;
    }
    const bool isOIIO = !std::strcmp(f.plugin, "fr.inria.openfx.ReadOIIO");
    const OfxRectI bounds = f.frameBounds();
    const OfxPointD scales[] = { { 0.5, 0.5 }, { 0.75, 0.75 }, { 1. / 3, 1. / 3 }, { 0.5, 0.75 }, { 1., 0.5 }, { 2., 2. } };
    for (int filePremult : scaleFilePremults(f)) {
        for (const OfxPointD& scale : scales) {
            const std::string title = strprintf("%s %s, filePremult %d, scale %s", f.plugin + 16, (std::string("scales-") + name).c_str(), filePremult,
                                                scaleName(scale).c_str());
            if (!selected(title)) {
                continue;
            }
            std::printf("==== %s ====\n", title.c_str());
            // the renders at this scale: the whole RoD, narrow windows and windows out of the RoD
            const Image scaled = testFileRenders(p, path, f, isOIIO, filePremult, scale);
            if (scaled.pixels.empty()) {
                continue;
            }
            // UnPreMultiplied: the mean of the file's (unpremultiplied) values, premultiplied
            const int meanPremult = (filePremult == 2) ? 1 : filePremult;
            int bad = 0;
            for (int y = scaled.bounds.y1; y < scaled.bounds.y2; ++y) {
                for (int x = scaled.bounds.x1; x < scaled.bounds.x2; ++x) {
                    double mean[4];
                    for (int c = 0; c < 4; ++c) {
                        mean[c] = areaMean(bounds, scale, x, y, [&](int i, int j) { return (double)f.expected(i, j, c, meanPremult); });
                    }
                    for (int c = 0; c < 4; ++c) {
                        const double v = ((filePremult == 2) && (c < 3)) ? mean[c] * mean[3] : mean[c];
                        const float got = scaled.pixel(x, y)[c];
                        if (!(std::fabs(got - v) <= 1e-6 * (1. + std::fabs(v)))) {
                            if (bad < 3) {
                                std::printf("  pixel (%d,%d) channel %d: %.9g, expected %.9g\n", x, y, c, got, v);
                            }
                            ++bad;
                        }
                    }
                }
            }
            check(bad == 0, "the render at scale %s is the file's image, scaled (%d wrong values)", scaleName(scale).c_str(), bad);
        }
    }
}

// testFile() and testScales() of one file: its renders at scale 1, at 1/2 (in testScales() for its filePremult
// values, in testFile() for the others) and at the scales of testScales().
void
testFileAndScales(OfxPlugin* p,
                  const std::string& dir,
                  const char* name,
                  const File& f)
{
    testFile(p, dir, name, f, true);
    testScales(p, dir, name, f);
}

#ifdef HAVE_PNG
// A PNG file with an offset (oFFs) near the limits of an int, at render scales 1/2 and 1/4 (#371): GenericReader's
// proxy path computed the frame window at the render scale, the full-resolution render window and the offset of the
// buffer's origin in int, which overflowed (undefined behaviour: this test is built with
// -fsanitize=signed-integer-overflow). The offsets are multiples of 4, so the render is the one of the file without
// an offset, translated, bit for bit.
void
testLargeOffsets(OfxPlugin* p,
                 const std::string& dir,
                 const File& f)
{
    const std::string path0 = dir + "/offset-none" + extension(f.kind);
    if (!writeFile(path0, f)) {
        check(false, "offset-none: write the file");

        return;
    }
    struct Offset {
        const char* name;
        int x, y;
    };
    // offset-min: x1 = -2^31 + 4 (an oFFs offset is at least -INT_MAX) and y1 = 2^24, for which the offset of the
    // buffer's origin (x1 * 4 + row size * y1) is out of the int range; offset-max: x2 and y2 just below INT_MAX
    // (kOfxFlagInfiniteMax), for which x2 + 3 (the smallest enclosing window at scale 1/4) and the window at scale 1/4
    // times 4 are out of it
    const Offset offsets[] = {
        { "offset-min", -2147483644, 16777216 },
        { "offset-max", 2147483584, 2147483584 },
    };
    const int filePremult = (f.nchannels == 4) ? 2 : 0;
    for (const Offset& o : offsets) {
        File fo = f;
        fo.pngOffsetX = o.x;
        fo.pngOffsetY = o.y;
        const std::string path = dir + "/" + o.name + extension(f.kind);
        if (!writeFile(path, fo)) {
            check(false, "%s: write the file", o.name);

            continue;
        }
        // and 0.75 (#194): the offsets times 0.75 are integers, but the footprints of the pixels at scale 1 (x / 0.75)
        // are computed in double near 2^31, where an ulp is 5e-7 pixel: the weights, and the means, may differ by
        // about 1e-6 (the values are 0 to 1). The tolerance, 1e-5 relative, is a 10x margin over that.
        for (double scale : { 0.5, 0.25, 0.75 }) {
            const bool sameBitsExpected = (scale != 0.75);
            const std::string title = strprintf("%s %s, scale %g", f.plugin + 16, o.name, scale);
            if (!selected(title)) {
                continue;
            }
            std::printf("==== %s ====\n", title.c_str());
            Reader r0, r;
            if (!r0.create(p, path0, filePremult) || !r.create(p, path, filePremult)) {
                check(false, "create");

                continue;
            }
            OfxStatus st0 = r0.getRoD(scale);
            OfxStatus st = r.getRoD(scale);
            if (!ok(st0) || !ok(st)) {
                check(false, "getRegionOfDefinition = %d, %d", st0, st);

                continue;
            }
            const int dx = (int)(o.x * scale);
            const int dy = (int)(o.y * scale);
            const bool sameRoD = r.rod.x1 == r0.rod.x1 + dx && r.rod.y1 == r0.rod.y1 + dy && r.rod.x2 == r0.rod.x2 + dx && r.rod.y2 == r0.rod.y2 + dy;
            check(sameRoD, "RoD %d,%d,%d,%d (the RoD without an offset, translated)", r.rod.x1, r.rod.y1, r.rod.x2, r.rod.y2);
            if (!sameRoD) {
                continue; // the pixel loop below would read out of r's image
            }
            r0.setImage(r0.rod, scale, true);
            r.setImage(r.rod, scale, true);
            gPersistentError.clear();
            st0 = r0.render(r0.rod, scale, false);
            st = r.render(r.rod, scale, false);
            check(ok(st0) && ok(st) && gPersistentError.empty(), "render = %d, %d%s%s", st0, st,
                  gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
            int bad = 0;
            for (int y = r0.rod.y1; y < r0.rod.y2; ++y) {
                for (int x = r0.rod.x1; x < r0.rod.x2; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        const float got = r.pixel(x + dx, y + dy)[c];
                        const float v = r0.pixel(x, y)[c];
                        if (sameBitsExpected ? !sameBits(&got, &v) : !(std::fabs(got - v) <= 1e-5f * (1.f + std::fabs(v)))) {
                            if (bad < 3) {
                                std::printf("  pixel (%d,%d) channel %d: %.9g, expected %.9g\n", x, y, c, r.pixel(x + dx, y + dy)[c], r0.pixel(x, y)[c]);
                            }
                            ++bad;
                        }
                    }
                }
            }
            check(bad == 0, "the pixels of the file without an offset (%d wrong)", bad);
        }
    }
}
#endif

// A synthetic image format for testTiledNearIntMax() (#466) and testWindowIntLimits() (#485), registered with
// OIIO::declare_imageio_format(): a file "*.rw466tile" holds the origin of the data window in x and y, the tile size
// (0: a scanline image), and optionally the height of the image (default kTiledH), its display window (full_x,
// full_y, full_width, full_height; default: the data window) and its "tiff:RowsPerStrip" attribute. The image is kTiledW wide, 3 float channels, with the
// pixel values floatValue(x - x origin, y - y origin, c).
// No real format can carry such an origin on every OpenImageIO: OpenEXR rejects data windows beyond INT_MAX / 2, the
// TIFF reader drops origins of 2^30 or more from OpenImageIO 3.1.18, and check_open() rejects origin + size >
// INT_MAX from 3.1.19 and 3.2.2 (this reader doesn't call it).
const int kTiledW = 37, kTiledH = 9, kTiledNch = 3;

class NearIntMaxInput : public OIIO::ImageInput {
public:
    const char* format_name() const override { return "rw466tile"; }
    using OIIO::ImageInput::open; // (the other overloads, not hidden by the override below)
    bool open(const std::string& name, OIIO::ImageSpec& newspec) override
    {
        std::FILE* file = std::fopen(name.c_str(), "r");
        if (!file) {
            return false;
        }
        int full[4];
        int rowsPerStrip = 0;
        const int n = std::fscanf(file, "%d %d %d %d %d %d %d %d %d", &_x, &_y, &_tile, &_h, &full[0], &full[1], &full[2], &full[3], &rowsPerStrip);
        std::fclose(file);
        if (((n != 3) && (n != 4) && (n != 8) && (n != 9)) || (_tile < 0) || (_h < 0)) {
            return false;
        }
        if (n == 3) {
            _h = kTiledH;
        }
        m_spec = OIIO::ImageSpec(kTiledW, _h, kTiledNch, OIIO::TypeDesc::FLOAT);
        m_spec.x = m_spec.full_x = _x;
        m_spec.y = m_spec.full_y = _y;
        if (n >= 8) {
            m_spec.full_x = full[0];
            m_spec.full_y = full[1];
            m_spec.full_width = full[2];
            m_spec.full_height = full[3];
        }
        if (n == 9) {
            // (the attribute that OpenImageIO's read_scanlines() rounds its chunks up to, for every format)
            m_spec.attribute("tiff:RowsPerStrip", rowsPerStrip);
        }
        if (_tile > 0) {
            m_spec.tile_width = m_spec.tile_height = _tile;
            m_spec.tile_depth = 1;
        }
        newspec = m_spec;

        return true;
    }
    bool close() override { return true; }
    bool read_native_scanline(int subimage, int miplevel, int y, int /*z*/, void* data) override
    {
        if ((subimage != 0) || (miplevel != 0) || (_tile > 0)) {
            return false;
        }
        const std::int64_t fy = (std::int64_t)y - _y;
        float* out = static_cast<float*>(data);
        for (int i = 0; i < kTiledW; ++i) {
            for (int c = 0; c < kTiledNch; ++c) {
                *out++ = (fy >= 0 && fy < _h) ? floatValue(i, (int)fy, c) : 0.f;
            }
        }

        return true;
    }
    bool read_native_tile(int subimage, int miplevel, int x, int y, int /*z*/, void* data) override
    {
        if ((subimage != 0) || (miplevel != 0) || (_tile == 0)) {
            return false;
        }
        // (in 64 bits: past the data window, x + i and y + j may be past INT_MAX)
        float* out = static_cast<float*>(data);
        for (int j = 0; j < _tile; ++j) {
            for (int i = 0; i < _tile; ++i) {
                const std::int64_t fx = (std::int64_t)x + i - _x;
                const std::int64_t fy = (std::int64_t)y + j - _y;
                const bool in = fx >= 0 && fx < kTiledW && fy >= 0 && fy < _h;
                for (int c = 0; c < kTiledNch; ++c) {
                    *out++ = in ? floatValue((int)fx, (int)fy, c) : 0.f;
                }
            }
        }

        return true;
    }

private:
    int _x = 0, _y = 0, _tile = 0, _h = kTiledH;
};

OIIO::ImageInput*
createNearIntMaxInput()
{
    return new NearIntMaxInput;
}

// (once: OpenImageIO keeps the formats it was told)
void
declareNearIntMaxFormat()
{
    static const bool declared = []() {
        static const char* extensions[] = { "rw466tile", nullptr };
        OIIO::declare_imageio_format("rw466tile", createNearIntMaxInput, extensions, nullptr, nullptr, "1");

        return true;
    }();
    (void)declared;
}

// Tiled data windows that end near INT_MAX (#466), in x and in y, read through the synthetic format above. The display
// window is the data window, which ReadOIIO shifts to the origin.
//  - origin INT_MAX - 128, tiles of 128: the last tile ends at INT_MAX (the data window at INT_MAX - 91). The renders of the narrow windows and of the
//    RoD are the ones of the same pixels at x = y = 128, bit for bit.
//  - origin INT_MAX - 128, tiles of 129: the last tile ends past INT_MAX. ReadOIIO rounded a render window that is not
//    on the tile grid to the tiles in int, which overflowed (undefined behaviour: this test is built with
//    -fsanitize=signed-integer-overflow), and OpenImageIO's read_tiles() before 3.1.19 and 3.2.2 steps from tile to
//    tile in int too: every render must fail, with an error message, and write nothing.
void
testTiledNearIntMax(OfxPlugin* p,
                    const std::string& dir)
{
    const std::string title = "ReadOIIO tiled data window near INT_MAX";
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s ====\n", title.c_str());
    declareNearIntMaxFormat();
    struct TiledFile {
        const char* name;
        int origin, tile;
    };
    const TiledFile files[] = {
        { "tiled128-origin128", 128, 128 },
        { "tiled128-near-intmax", INT_MAX - 128, 128 },
        { "tiled129-near-intmax", INT_MAX - 128, 129 },
    };
    Reader r[3];
    for (int k = 0; k < 3; ++k) {
        const std::string path = dir + "/" + files[k].name + ".rw466tile";
        std::FILE* file = std::fopen(path.c_str(), "w");
        const bool written = file && (std::fprintf(file, "%d %d %d\n", files[k].origin, files[k].origin, files[k].tile) > 0);
        if (!file || (std::fclose(file) != 0) || !written) {
            check(false, "write %s", path.c_str());

            return;
        }
        if (!r[k].create(p, path, 0)) {
            check(false, "create %s", files[k].name);

            return;
        }
        const OfxStatus st = r[k].getRoD(1.);
        const bool rodOK = ok(st) && r[k].rod.x1 == 0 && r[k].rod.y1 == 0 && r[k].rod.x2 == kTiledW && r[k].rod.y2 == kTiledH;
        check(rodOK, "%s: RoD %d,%d,%d,%d (status %d)", files[k].name, r[k].rod.x1, r[k].rod.y1, r[k].rod.x2, r[k].rod.y2, st);
        if (!rodOK) {
            return;
        }
    }
    std::vector<OfxRectI> wins = windows(r[0].rod);
    wins.push_back(r[0].rod);
    int failed = 0, bad = 0, succeeded = 0, noError = 0, written = 0;
    for (const OfxRectI& win : wins) {
        for (int k = 0; k < 3; ++k) {
            r[k].setImage(win, 1., true);
            gPersistentError.clear();
            const OfxStatus st = r[k].render(win, 1., false);
            if (k < 2) {
                failed += (ok(st) && gPersistentError.empty()) ? 0 : 1;
            } else {
                succeeded += ok(st) ? 1 : 0;
                noError += gPersistentError.empty() ? 1 : 0;
                const size_t n = (size_t)(win.x2 - win.x1) * (win.y2 - win.y1) * 4;
                for (size_t i = 0; i < n; ++i) {
                    written += isUnwrittenBits(&r[k].data[i]) ? 0 : 1;
                }
            }
        }
        for (int y = win.y1; y < win.y2; ++y) {
            for (int x = win.x1; x < win.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    if (!sameBits(&r[1].pixel(x, y)[c], &r[0].pixel(x, y)[c])) {
                        if (bad < 3) {
                            std::printf("  window %d,%d,%d,%d pixel (%d,%d) channel %d: %.9g, expected %.9g\n", win.x1, win.y1,
                                        win.x2, win.y2, x, y, c, r[1].pixel(x, y)[c], r[0].pixel(x, y)[c]);
                        }
                        ++bad;
                    }
                }
            }
        }
    }
    check(failed == 0 && bad == 0, "tiles of 128, ending at INT_MAX: %d renders, %d failed, %d values differ from the file at 128",
          (int)wins.size() * 2, failed, bad);
    check(succeeded == 0 && noError == 0 && written == 0,
          "tiles of 129, ending past INT_MAX: %d renders, %d succeeded, %d without an error message, %d values written", (int)wins.size(),
          succeeded, noError, written);
}

// Windows at the limits of int (#485), read through the synthetic format above. ReadOIIO computed the windows in OFX
// coordinates in int (x + width, full_y + full_height - y, -full_x, ...), and read the scanlines in blocks whose ends
// went past the last one, which overflowed (undefined behaviour: this test is built with
// -fsanitize=signed-integer-overflow -fno-sanitize-recover, so it stopped on master). The rule is now: the windows of
// the file end at INT_MAX at most, and its sizes are not negative; the X offset and the format fit in an int; the
// data window in OFX coordinates is strictly inside (INT_MIN, INT_MAX), for the one-pixel black border.
//  - The files that break it: the RoD and the render fail, with an error message, and the render writes nothing.
//  - The files at the limit: the RoD is the one of the same image at the origin, and so are the pixels of the
//    renders of the RoD and of narrow windows (which read the scanlines in blocks), bit for bit. With OpenImageIO
//    before 3.1.19 and 3.2.2, whose read_scanlines() overflows if a chunk of rows that starts on the last row ends past
//    INT_MAX, the render of those files fails with an error message (the chunk is rounded up to "tiff:RowsPerStrip").
void
testWindowIntLimits(OfxPlugin* p,
                    const std::string& dir)
{
    // (each file is a test of its own: "ReadOIIO windows at the limits of int, <name>")
    const std::string title = "ReadOIIO windows at the limits of int";
    declareNearIntMaxFormat();
    // OpenImageIO's read_scanlines() steps safely near INT_MAX from 3.1.19 and 3.2.2 (OpenImageIO#5494): before, ReadOIIO
    // refuses to read the scanlines of a file if a chunk of read_scanlines() that starts on its last row ends past
    // INT_MAX. The chunk of the 37-pixel RGB float lines of these files, as read_scanlines() computes it (see
    // oiioScanlineReadChunk() in ReadOIIO.cpp): 2^26 bytes of lines, at least "read_chunk", rounded up to 64 rows.
    const int oiioVersion = OIIO::openimageio_version();
    const bool oiioReadsScanlinesNearIntMax = (oiioVersion >= 30202) || ((oiioVersion >= 30119) && (oiioVersion < 30200));
    int readChunk = 256;
    (void)OIIO::getattribute("read_chunk", readChunk);
    const int chunk = ((std::max)((1 << 26) / (kTiledW * kTiledNch * (int)sizeof(float)), readChunk) + 63) / 64 * 64;
    const auto num = [](long long v) { return std::to_string(v); };
    struct WindowFile {
        std::string name;
        std::string contents; // x y tile [height [full_x full_y full_width full_height [rows per strip]]] (see NearIntMaxInput)
        const char* reference; // a file with the same image at the origin, or nullptr: the file can't be read
        bool limit = false; // at the limit of OpenImageIO's read_scanlines() before 3.1.19 and 3.2.2: its render fails there
        bool offsetNegative = true; // Offset Negative Display Window
    };
    // (kTiledW = 37, and a height of kTiledH = 9 unless given)
    const WindowFile files[] = {
        // the windows end 21 and 5 pixels past INT_MAX, scanline and tiled
        { "scanline-x-past-intmax", num(INT_MAX - 16) + " 0 0", nullptr },
        { "scanline-y-past-intmax", "0 " + num(INT_MAX - 4) + " 0", nullptr },
        { "tiled-x-past-intmax", num(INT_MAX - 16) + " 0 16", nullptr },
        { "tiled-y-past-intmax", "0 " + num(INT_MAX - 4) + " 16", nullptr },
        // full_x = INT_MIN: the X offset (-full_x, with Offset Negative Display Window, the default) is 2^31
        { "offset-intmin", num(INT_MIN) + " 0 0", nullptr },
        // x = INT_MIN and full_x = 5: OFX x1 = x - full_x is below INT_MIN
        { "data-x1-below-intmin", num(INT_MIN) + " 0 0 9 5 0 10 9", nullptr },
        // a data window that ends at INT_MAX, with the display window at 0: OFX x2 = INT_MAX leaves no room for the
        // black border of the edge pixels mode
        { "ofx-x2-at-intmax", num(INT_MAX - 37) + " 0 0 9 0 0 37 9", nullptr },
        // a data window far below the display window: OFX y2 = full_y + full_height - y is past INT_MAX
        { "flip-past-intmax", "0 " + num(INT_MIN + 8) + " 0 9 0 0 37 100", nullptr },
        // a negative display window height (refused as a negative size; full_y + full_height overflowed on master)
        { "negative-full-height", "0 " + num(INT_MIN + 5) + " 0 9 0 " + num(INT_MIN + 5) + " 37 -10", nullptr },
        // full_x near INT_MIN without Offset Negative Display Window: the format is shrunk on both sides, its x2 =
        // full_width + 2 * full_x is below INT_MIN
        { "format-below-intmin", "0 0 0 9 " + num(INT_MIN + 10) + " 0 37 9", nullptr, false, false },
        // a data window that ends at INT_MAX, and so does the display window (shifted to the origin): read
        { "scanline-at-intmax", num(INT_MAX - 37) + " " + num(INT_MAX - 9) + " 0", "0 0 0", true },
        // 300 rows that end at INT_MAX (more than a block of 256 rows): read
        { "scanline-300-at-intmax", "0 " + num(INT_MAX - 300) + " 0 300", "0 0 0 300", true },
        // the last row plus a chunk of read_scanlines() ends at INT_MAX: read, also with OpenImageIO before 3.1.19
        { "chunk-ends-at-intmax", "0 " + num((long long)INT_MAX - chunk + 1 - 9) + " 0", "0 0 0" },
        // one row later: the chunk ends past INT_MAX
        { "chunk-ends-past-intmax", "0 " + num((long long)INT_MAX - chunk + 2 - 9) + " 0", "0 0 0", true },
        // far from INT_MAX for a chunk of about 2^26 bytes, but read_scanlines() rounds the chunk up to a rows per strip
        // of 2^27 rows. (OpenImageIO 3.1.19 and 3.2.2, which read it, clamp the chunk to the image height,
        // scanline_read_chunk() at imageinput.cpp:73 of v3.2.2.0 and :56 of v3.1.19.0: no 2^27-row buffer.)
        { "rows-per-strip", "0 " + num((long long)INT_MAX - (1 << 26) - 100) + " 0 9 0 " + num((long long)INT_MAX - (1 << 26) - 100) + " 37 9 " + num(1 << 27), "0 0 0", true },
        // a rows per strip of INT_MAX - 1000: OpenImageIO's rounding of the chunk to it (chunk + rows per strip - 1)
        // overflows an int, although the last row plus the rows per strip still fits (y = -2^30)
        { "rows-per-strip-rounding-overflow", "0 " + num(-(1 << 30)) + " 0 9 0 " + num(-(1 << 30)) + " 37 9 " + num(INT_MAX - 1000), "0 0 0", true },
    };
    for (const WindowFile& f : files) {
        const std::string& name = f.name;
        const char* const reference = f.reference;
        if (!selected(title + ", " + name)) {
            continue;
        }
        std::printf("==== %s, %s ====\n", title.c_str(), name.c_str());
        Reader r, r0;
        bool created = true;
        for (int j = 0; j < (reference ? 2 : 1); ++j) {
            const std::string path = dir + "/" + name + (j ? "-ref" : "") + ".rw466tile";
            std::FILE* file = std::fopen(path.c_str(), "w");
            const bool written = file && (std::fprintf(file, "%s\n", j ? reference : f.contents.c_str()) > 0);
            if (!file || (std::fclose(file) != 0) || !written) {
                check(false, "write %s", path.c_str());
                created = false;
            } else if (!(j ? r0 : r).create(p, path, 0)) {
                check(false, "create %s", path.c_str());
                created = false;
            }
        }
        if (!created) {
            continue;
        }
        if (!f.offsetNegative) {
            setOverrideInt(&r.ctx, "offsetNegativeDispWindow", 0);
        }
        gPersistentError.clear();
        OfxStatus st = r.getRoD(1.);
        if (!reference) {
            check(st == kOfxStatFailed && !gPersistentError.empty(), "%s: RoD fails with an error message (status %d%s%s)", name.c_str(), st,
                  gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
            const OfxRectI win = { 0, 0, kTiledW, kTiledH };
            r.setImage(win, 1., true);
            gPersistentError.clear();
            st = r.render(win, 1., false);
            int writtenValues = 0;
            const size_t n = (size_t)kTiledW * kTiledH * 4;
            for (size_t i = 0; i < n; ++i) {
                writtenValues += isUnwrittenBits(&r.data[i]) ? 0 : 1;
            }
            check(st == kOfxStatFailed && !gPersistentError.empty() && writtenValues == 0,
                  "%s: render fails with an error message and writes nothing (status %d, %d values written%s%s)", name.c_str(), st, writtenValues,
                  gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
            continue;
        }
        const OfxStatus st0 = r0.getRoD(1.);
        const bool rodOK = ok(st) && ok(st0) && (r.rod.x1 == r0.rod.x1) && (r.rod.y1 == r0.rod.y1) && (r.rod.x2 == r0.rod.x2) && (r.rod.y2 == r0.rod.y2);
        check(rodOK, "%s: RoD %d,%d,%d,%d (status %d), expected %d,%d,%d,%d%s%s", name.c_str(), r.rod.x1, r.rod.y1, r.rod.x2, r.rod.y2, st,
              r0.rod.x1, r0.rod.y1, r0.rod.x2, r0.rod.y2, gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
        if (!rodOK) {
            continue;
        }
        if (f.limit && !oiioReadsScanlinesNearIntMax) {
            // OpenImageIO's read_scanlines() overflows on these files (see decodePlane()): the render fails instead
            r.setImage(r0.rod, 1., true);
            gPersistentError.clear();
            st = r.render(r0.rod, 1., false);
            int writtenValues = 0;
            const size_t n = (size_t)(r0.rod.x2 - r0.rod.x1) * (r0.rod.y2 - r0.rod.y1) * 4;
            for (size_t i = 0; i < n; ++i) {
                writtenValues += isUnwrittenBits(&r.data[i]) ? 0 : 1;
            }
            check(st == kOfxStatFailed && !gPersistentError.empty() && writtenValues == 0,
                  "%s, OpenImageIO older than 3.1.19 or 3.2.2: render fails with an error message and writes nothing (status %d, %d values written%s%s)",
                  name.c_str(), st, writtenValues, gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
            continue;
        }
        std::vector<OfxRectI> wins = windows(r0.rod);
        wins.push_back(r0.rod);
        int failed = 0, bad = 0;
        for (const OfxRectI& win : wins) {
            r.setImage(win, 1., true);
            r0.setImage(win, 1., true);
            gPersistentError.clear();
            failed += (ok(r.render(win, 1., false)) && ok(r0.render(win, 1., false)) && gPersistentError.empty()) ? 0 : 1;
            for (int y = win.y1; y < win.y2; ++y) {
                for (int x = win.x1; x < win.x2; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        bad += sameBits(&r.pixel(x, y)[c], &r0.pixel(x, y)[c]) ? 0 : 1;
                    }
                }
            }
        }
        check(failed == 0 && bad == 0, "%s: %d renders, %d failed, %d values differ from the file at the origin", name.c_str(), (int)wins.size(), failed, bad);
    }
}

// ReadOIIO's Edge Pixels and Offset Negative Display Window params are shown for the formats that have a display
// window, which ReadOIIO now asks OpenImageIO (ImageOutput::supports("displaywindow"), #335) instead of testing the
// ".exr" extension: hidden for TIFF, shown for EXR and DPX (DPX has a display window, and the params were hidden).
void
testDisplayWindowParams(OfxPlugin* p,
                        const std::string& dir,
                        const File& tiff,
                        const File& exr)
{
    const std::string title = "ReadOIIO display window params";
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s ====\n", title.c_str());
    const std::string tiffPath = dir + "/dispwin" + extension(tiff.kind);
    const std::string exrPath = dir + "/dispwin" + extension(exr.kind);
    const std::string dpxPath = dir + "/dispwin.dpx";
    bool written = writeFile(tiffPath, tiff) && writeFile(exrPath, exr);
    {
        std::unique_ptr<OIIO::ImageOutput> out(OIIO::ImageOutput::create(dpxPath));
        OIIO::ImageSpec spec(8, 8, 3, OIIO::TypeDesc::UINT16);
        std::vector<unsigned short> pixels(8 * 8 * 3, 1000);
        written = written && out && out->open(dpxPath, spec) && out->write_image(OIIO::TypeDesc::UINT16, pixels.data()) && out->close();
        (void)OIIO::geterror();
    }
    if (!written) {
        check(false, "write the files");

        return;
    }
    const struct {
        const std::string& path;
        bool shown;
    } cases[] = { { tiffPath, false }, { exrPath, true }, { dpxPath, true } };
    for (const auto& c : cases) {
        Reader r;
        if (!r.create(p, c.path, 0)) {
            check(false, "create %s", c.path.c_str());

            continue;
        }
        for (const char* name : { "edgePixels", "offsetNegativeDispWindow" }) {
            const auto it = r.ctx.params.find(name);
            int secret = -1;
            if (it != r.ctx.params.end()) {
                pGetInt(PH(it->second.props), kOfxParamPropSecret, 0, &secret);
            }
            check(secret == (c.shown ? 0 : 1), "%s: %s is %s (expected %s)", c.path.c_str() + dir.size() + 1, name,
                  (secret < 0) ? "missing" : (secret ? "hidden" : "shown"), c.shown ? "shown" : "hidden");
        }
    }
}

// An RGB or grey file (no alpha) read as RGBA with every filePremult, without and with an OCIO conversion (#234): the
// output is the file's colours (converted, if OCIO is not identity; R = G = B for a grey file) and alpha is 1, as
// GenericReader sets it for Opaque files. ReadPFM used to write alpha = 0, which GenericReader premultiplied by
// (UnPreMultiplied, or PreMultiplied with OCIO: unpremultiply, convert, premultiply), so the colours were 0. The conversion is from x2 to x1 of swap.ocio (next to $OCIO): the colours are multiplied by 2.
void
testRGBAlpha(OfxPlugin* p,
             const std::string& dir,
             const char* name,
             const File& f)
{
    const std::string path = dir + "/" + name + extension(f.kind);
    if (!writeFile(path, f)) {
        check(false, "%s: write the file", name);

        return;
    }
    const std::string ocio = std::getenv("OCIO") ? std::getenv("OCIO") : "";
    const size_t slash = ocio.find_last_of("/\\");
    const std::string swapOCIO = ((slash == std::string::npos) ? std::string() : ocio.substr(0, slash + 1)) + "swap.ocio";
    for (int filePremult : { 0, 1, 2 }) {
        for (bool withOCIO : { false, true }) {
            for (bool generator : { false, true }) {
                const std::string title = strprintf("%s %s alpha, filePremult %d%s%s", f.plugin + 16, name, filePremult, withOCIO ? ", OCIO x2 to x1" : "",
                                                    generator ? ", generator context, Output Components from the file" : "");
                if (!selected(title)) {
                    continue;
                }
                std::printf("==== %s ====\n", title.c_str());
                Reader r;
                if (generator) {
                    r.context = kOfxImageEffectContextGenerator;
                    r.outputComponents = -1;
                }
                if (withOCIO) {
                    r.ocioConfig = swapOCIO;
                    r.ocioInput = "x2";
                    r.ocioOutput = "x1";
                }
                if (!r.create(p, path, filePremult)) {
                    check(false, "create");

                    continue;
                }
                if (generator) {
                    // (else the test checks nothing that the reader context does not)
                    check(r.preferredComponents != kOfxImageComponentRGBA, "getClipPreferences asks for %s, not RGBA",
                          r.preferredComponents.c_str());
                }
                OfxStatus st = r.getRoD(1.);
                if (!ok(st)) {
                    check(false, "getRegionOfDefinition = %d", st);

                    continue;
                }
                r.setImage(r.rod, 1., true);
                gPersistentError.clear();
                st = r.render(r.rod, 1., false);
                check(ok(st) && gPersistentError.empty(), "render = %d%s%s", st, gPersistentError.empty() ? "" : ", error: ",
                      gPersistentError.c_str());
                const float k = withOCIO ? 2.f : 1.f;
                int bad = 0;
                for (int y = r.rod.y1; y < r.rod.y2; ++y) {
                    for (int x = r.rod.x1; x < r.rod.x2; ++x) {
                        // PFM is stored bottom-up, the others top-down
                        const int fy = (f.kind == ePFM) ? y : f.height - 1 - y;
                        for (int c = 0; c < 4; ++c) {
                            const float v = (c == 3) ? 1.f : k * f.fileValue(x, fy, (f.nchannels == 1) ? 0 : c);
                            const float px = r.pixel(x, y)[c];
                            if (!(std::fabs(px - v) <= 1e-6f * (1.f + std::fabs(v)))) {
                                if (bad < 3) {
                                    std::printf("  pixel (%d,%d) channel %d: %.9g, expected %.9g\n", x, y, c, px, v);
                                }
                                ++bad;
                            }
                        }
                    }
                }
                check(bad == 0, "the file's colours%s, and alpha 1 (%d wrong)", withOCIO ? " times 2" : "", bad);
            }
        }
    }
}

// An RGBA file (with alpha) in the generator context, where the host chooses the output components whatever Output
// Components asks (#692): Output Components RGB into an RGBA output is Opaque, as getClipPreferences declares it (the
// file's colours, not premultiplied, and alpha 1, as into an RGB output), and Output Components RGBA into an RGB
// output gives the file's colours (an RGB output is Opaque); with File Premult PreMultiplied and UnPreMultiplied,
// without and with an OCIO conversion (x2 to x1 of swap.ocio)
void
testGivenComponents(OfxPlugin* p,
                    const std::string& dir,
                    const char* name,
                    const File& f)
{
    const std::string path = dir + "/" + name + "-given" + extension(f.kind);
    if (!writeFile(path, f)) {
        check(false, "%s: write the file", name);

        return;
    }
    const std::string ocio = std::getenv("OCIO") ? std::getenv("OCIO") : "";
    const size_t slash = ocio.find_last_of("/\\");
    const std::string swapOCIO = ((slash == std::string::npos) ? std::string() : ocio.substr(0, slash + 1)) + "swap.ocio";
    const struct {
        int outputComponents; // 0 RGBA, 1 RGB
        const char* outComps;
        const char* what;
    } cases[] = {
        { 1, kOfxImageComponentRGBA, "Output Components RGB, the host gives RGBA" },
        { 0, kOfxImageComponentRGB, "Output Components RGBA, the host gives RGB" },
    };
    for (const auto& c : cases) {
        for (int filePremult : { 1, 2 }) {
            for (bool withOCIO : { false, true }) {
                const std::string title = strprintf("%s %s, generator context, %s, filePremult %d%s", f.plugin + 16, name, c.what, filePremult,
                                                    withOCIO ? ", OCIO x2 to x1" : "");
                if (!selected(title)) {
                    continue;
                }
                std::printf("==== %s ====\n", title.c_str());
                Reader r;
                r.context = kOfxImageEffectContextGenerator;
                r.outputComponents = c.outputComponents;
                r.outComps = c.outComps;
                if (withOCIO) {
                    r.ocioConfig = swapOCIO;
                    r.ocioInput = "x2";
                    r.ocioOutput = "x1";
                }
                if (!r.create(p, path, filePremult)) {
                    check(false, "create");

                    continue;
                }
                // (else the test checks nothing that the reader context does not)
                check(r.preferredComponents != c.outComps, "getClipPreferences asks for %s, not %s", r.preferredComponents.c_str(), c.outComps);
                OfxStatus st = r.getRoD(1.);
                if (!ok(st)) {
                    check(false, "getRegionOfDefinition = %d", st);

                    continue;
                }
                r.setImage(r.rod, 1., true);
                gPersistentError.clear();
                st = r.render(r.rod, 1., false);
                check(ok(st) && gPersistentError.empty(), "render = %d%s%s", st, gPersistentError.empty() ? "" : ", error: ",
                      gPersistentError.c_str());
                const float k = withOCIO ? 2.f : 1.f;
                const int n = componentCount(c.outComps);
                int bad = 0;
                for (int y = r.rod.y1; y < r.rod.y2; ++y) {
                    for (int x = r.rod.x1; x < r.rod.x2; ++x) {
                        // (PNG and TIFF are stored top-down)
                        const int fy = f.height - 1 - y;
                        for (int ch = 0; ch < n; ++ch) {
                            const float v = (ch == 3) ? 1.f : k * f.fileValue(x, fy, ch);
                            const float px = r.pixel(x, y)[ch];
                            if (!(std::fabs(px - v) <= 1e-6f * (1.f + std::fabs(v)))) {
                                if (bad < 3) {
                                    std::printf("  pixel (%d,%d) channel %d: %.9g, expected %.9g\n", x, y, ch, px, v);
                                }
                                ++bad;
                            }
                        }
                    }
                }
                check(bad == 0, "the file's colours%s, not premultiplied%s (%d wrong)", withOCIO ? " times 2" : "", (n == 4) ? ", and alpha 1" : "", bad);
            }
        }
    }
}

// A file read into an Alpha output in the generator context, where the host chooses the output components whatever
// Output Components asks (#692, #694): one rule for every reader. Output Components from the file (RGB for a file
// without alpha) is Opaque, as getClipPreferences declares it: alpha 1. Output Components RGBA is the file's alpha:
// that of a file with alpha, the grey of a grey file, and 1 for an RGB file, which is opaque (#694: ReadPFM gave its
// red channel, and GenericReader's conversion of ReadPNG and ReadFFmpeg gave 0; ReadOIIO gave 1). ReadPNG does not
// list Alpha in its supported components: its case checks GenericReader's conversion, which ReadFFmpeg also uses.
// alphaOption: if not negative, the index of Alpha in the Output Components menu: also Output Components Alpha set by
// the user, in the reader context (the case that 2.5.0 reaches: ReadPFM gave the red channel of an RGB file),
// declared PreMultiplied.
void
testAlphaOutput(OfxPlugin* p,
                const std::string& dir,
                const char* name,
                const File& f,
                int alphaOption = -1)
{
    const std::string path = dir + "/" + name + "-alphaout" + extension(f.kind);
    if (!writeFile(path, f)) {
        check(false, "%s: write the file", name);

        return;
    }
    for (int k = 0; k < 3; ++k) {
        // from the file, RGBA (the host gives Alpha), and Alpha (the user's choice)
        const bool userAlpha = (k == 2);
        const int outputComponents = (k == 0) ? -1 : (userAlpha ? alphaOption : 0);
        if (userAlpha && (alphaOption < 0)) {
            continue;
        }
        const std::string title = userAlpha ? strprintf("%s %s, Output Components Alpha", f.plugin + 16, name)
                                            : strprintf("%s %s, generator context, Output Components %s, the host gives Alpha", f.plugin + 16, name,
                                                        (outputComponents < 0) ? "from the file" : "RGBA");
        if (!selected(title)) {
            continue;
        }
        std::printf("==== %s ====\n", title.c_str());
        Reader r;
        r.context = userAlpha ? kOfxImageEffectContextReader : kOfxImageEffectContextGenerator;
        r.outputComponents = outputComponents;
        r.outComps = kOfxImageComponentAlpha;
        if (!r.create(p, path, 0)) {
            check(false, "create");

            continue;
        }
        // (else the test checks nothing that a host which follows getClipPreferences does not)
        if (userAlpha) {
            check((r.preferredComponents == kOfxImageComponentAlpha) && (r.preferredPremult == kOfxImagePreMultiplied),
                  "getClipPreferences asks for %s, %s (expected Alpha, PreMultiplied)", r.preferredComponents.c_str(), r.preferredPremult.c_str());
        } else if (outputComponents >= 0) {
            check(r.preferredComponents != kOfxImageComponentAlpha, "getClipPreferences asks for %s, not Alpha", r.preferredComponents.c_str());
        }
        const bool opaque = (r.preferredComponents == kOfxImageComponentRGB);
        OfxStatus st = r.getRoD(1.);
        if (!ok(st)) {
            check(false, "getRegionOfDefinition = %d", st);

            continue;
        }
        r.setImage(r.rod, 1., true);
        gPersistentError.clear();
        st = r.render(r.rod, 1., false);
        check(ok(st) && gPersistentError.empty(), "render = %d%s%s", st, gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str());
        int bad = 0;
        for (int y = r.rod.y1; y < r.rod.y2; ++y) {
            for (int x = r.rod.x1; x < r.rod.x2; ++x) {
                // PFM is stored bottom-up, the others top-down
                const int fy = (f.kind == ePFM) ? y : f.height - 1 - y;
                const float v = (opaque || (f.nchannels == 3)) ? 1.f : f.fileValue(x, fy, (f.nchannels == 1) ? 0 : 3);
                const float px = r.pixel(x, y)[0];
                if (!(std::fabs(px - v) <= 1e-6f * (1.f + std::fabs(v)))) {
                    if (bad < 3) {
                        std::printf("  pixel (%d,%d): %.9g, expected %.9g\n", x, y, px, v);
                    }
                    ++bad;
                }
            }
        }
        check(bad == 0, "alpha is %s (%d wrong)", (opaque || (f.nchannels == 3)) ? "1" : ((f.nchannels == 1) ? "the grey" : "the file's"), bad);
    }
}

// The Output Components guessed when the user sets the file (#740): a grey file (one channel, luminance) is RGB in
// ReadPFM, ReadOIIO and ReadPNG, R = G = B (ReadPFM guessed Alpha, so that the same request gave the grey in a ReadPFM
// alpha and 1 in a ReadOIIO one). Only a file that names its channel alpha is Alpha (oiio_one_channel_test checks
// ReadOIIO's names).
void
testGuessedComponents(OfxPlugin* p,
                      const std::string& dir,
                      const char* name,
                      const File& f,
                      const char* expected)
{
    const std::string title = strprintf("%s %s, Output Components guessed from the file", f.plugin + 16, name);
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s ====\n", title.c_str());
    const std::string path = dir + "/" + name + "-guess" + extension(f.kind);
    if (!writeFile(path, f)) {
        check(false, "%s: write the file", name);

        return;
    }
    Reader r;
    r.outputComponents = -1; // (as guessed)
    r.outComps = expected;
    if (!r.create(p, path, 0)) {
        check(false, "create");

        return;
    }
    check(r.preferredComponents == expected, "getClipPreferences asks for %s (expected %s)", r.preferredComponents.c_str(), expected);
}

// The file is replaced by a smaller or a larger one after the host got the RoD: the renders with the old RoD only
// write their window (GenericReader fills the part out of the new frame bounds with black, decode() gets a window
// that may not be in the file it opened).
void
testRewrite(OfxPlugin* p,
            const std::string& dir,
            const char* name,
            const File& a,
            const File& b)
{
    const std::string path = dir + "/" + name + extension(a.kind);
    for (double scale : { 1., 0.5 }) {
        const std::string title = strprintf("%s %s, file rewritten, scale %g", a.plugin + 16, name, scale);
        if (!selected(title)) {
            continue;
        }
        std::printf("==== %s ====\n", title.c_str());
        Reader r;
        if (!writeFile(path, a) || !r.create(p, path, (a.nchannels == 4) ? 2 : 0) || !ok(r.getRoD(scale))) {
            check(false, "first file");

            return;
        }
        const OfxRectI rod = r.rod;
        if (!writeFile(path, b)) {
            check(false, "second file");

            return;
        }
        std::vector<OfxRectI> ws = windows(rod);
        ws.push_back(rod);
        // the frame bounds of the new file, in full-resolution pixels
        const OfxRectI nb = b.frameBounds();
        int bad = 0, badAlpha = 0, n = 0;
        for (const OfxRectI& w : ws) {
            for (int k = 0; k < 2; ++k) {
                r.rod = rod;
                r.setImage(rod, scale, k == 0);
                gPersistentError.clear();
                const bool rendered = ok(r.render(w, scale, false)); // (the render may fail)
                for (int y = r.img.y1; y < r.img.y2; ++y) {
                    for (int x = r.img.x1; x < r.img.x2; ++x) {
                        if (x >= w.x1 && x < w.x2 && y >= w.y1 && y < w.y2) {
                            // An RGB file is Opaque: alpha is 1 in the new file's image, and the part of the
                            // window out of it is transparent black (it is out of the RoD of the file). At
                            // scale 1/2, only the pixels entirely in or out of the image.
                            if (!rendered || (b.nchannels == 4)) {
                                continue;
                            }
                            const double fx1 = x / scale, fy1 = y / scale, fx2 = (x + 1) / scale, fy2 = (y + 1) / scale;
                            const bool in = (fx1 >= nb.x1) && (fy1 >= nb.y1) && (fx2 <= nb.x2) && (fy2 <= nb.y2);
                            const bool out = (fx2 <= nb.x1) || (fy2 <= nb.y1) || (fx1 >= nb.x2) || (fy1 >= nb.y2);
                            const float* px = r.pixel(x, y);
                            if ((in && (px[3] != 1.f)) || (out && ((px[0] != 0.f) || (px[1] != 0.f) || (px[2] != 0.f) || (px[3] != 0.f)))) {
                                if (badAlpha < 3) {
                                    std::printf("  window %d,%d,%d,%d: pixel (%d,%d) %s the new image: (%g,%g,%g,%g)\n", w.x1, w.y1, w.x2, w.y2, x, y, in ? "in" : "out of",
                                                px[0], px[1], px[2], px[3]);
                                }
                                ++badAlpha;
                            }
                            continue;
                        }
                        for (int c = 0; c < 4; ++c) {
                            if (!isUnwrittenBits(&r.pixel(x, y)[c])) {
                                if (bad < 3) {
                                    std::printf("  window %d,%d,%d,%d: pixel (%d,%d) channel %d out of the window was written\n", w.x1, w.y1, w.x2, w.y2, x, y, c);
                                }
                                ++bad;
                            }
                        }
                    }
                }
                ++n;
            }
        }
        check(bad == 0, "%d renders with the old RoD: %d values written out of the window", n, bad);
        if (b.nchannels < 4) {
            check(badAlpha == 0, "Opaque file: alpha = 1 in the new image, transparent black out of it (%d wrong pixels)", badAlpha);
        }
    }
}

// Concurrent renders of narrow windows by several instances, while another thread replaces the file by a smaller
// and a larger one (rename(), atomic): no render writes out of its window (#163). inPlace: the file is overwritten in
// place instead (truncated, then written), so that a reader may see either file, or a part of one: renders may fail,
// but they must not crash or write out of their window (#242). A render that a write overlapped may have read the
// header of one file and pixels of the other, which no reader can detect without locking the file: its pixels (alpha)
// are only checked if no write overlapped it. At least one replacement must succeed (on MS Windows,
// a file that is open can't be replaced, nor maybe written: there, the test is reported as skipped if none did).
void
testConcurrentRewrite(OfxPlugin* p,
                      const std::string& dir,
                      const char* name,
                      const File& a,
                      const File& b,
                      bool inPlace = false)
{
    const std::string title = strprintf("%s %s, concurrent renders while the file is %s", a.plugin + 16, name,
                                        inPlace ? "overwritten in place" : "replaced");
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s ====\n", title.c_str());
    const std::string path = dir + "/" + name + extension(a.kind);
    const std::string pathA = dir + "/" + name + ".a" + extension(a.kind);
    const std::string pathB = dir + "/" + name + ".b" + extension(a.kind);
    if (!writeFile(path, a) || !writeFile(pathA, a) || !writeFile(pathB, b)) {
        check(false, "files");

        return;
    }
    const int kThreads = 4;
    const int kRenders = 50;
    std::vector<Reader> readers(kThreads);
    for (Reader& r : readers) {
        if (!r.create(p, path, (a.nchannels == 4) ? 2 : 0) || !ok(r.getRoD(1.))) {
            check(false, "create");

            return;
        }
    }
    std::atomic<bool> done(false);
    std::atomic<int> rewrites(0);
    // in place: the writes started and finished (a render that none overlapped is one that began with them equal,
    // and ended with the same number of writes started)
    std::atomic<int> writesBegun(0), writesEnded(0);
    std::thread rewriter([&]() {
        // copy one of the files and rename it over the file read, or copy it over the file read (in place)
        for (int i = 0; !done; ++i) {
            const std::string tmp = inPlace ? path : path + ".tmp";
            std::FILE* in = std::fopen(((i % 2) ? pathA : pathB).c_str(), "rb");
            ++writesBegun;
            std::FILE* out = std::fopen(tmp.c_str(), "wb");
            bool written = in && out;
            if (written) {
                char buf[65536];
                size_t n;
                while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) {
                    written = written && (std::fwrite(buf, 1, n, out) == n);
                }
            }
            if (in) {
                std::fclose(in);
            }
            if (out) {
                written = (std::fclose(out) == 0) && written;
            }
            if (written && !inPlace) {
#ifdef _WIN32
                // (std::rename() fails if the file exists on MS Windows)
                written = MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
                written = std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
            }
            ++writesEnded;
            if (written) {
                ++rewrites;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::atomic<int> bad(0), badAlpha(0), renders(0), failed(0), raced(0), racedBadAlpha(0);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            Reader& r = readers[t];
            const OfxRectI rod = r.rod;
            const std::vector<OfxRectI> ws = windows(rod);
            for (int i = 0; i < kRenders; ++i) {
                const OfxRectI& w = ws[(size_t)(i + t) % ws.size()];
                r.setImage(rod, 1., (i % 2) == 0);
                const int begunBefore = writesBegun;
                const bool quiet = (begunBefore == writesEnded); // (no write in progress)
                const bool rendered = ok(r.render(w, 1., (i + t) % 2)); // (the render may fail)
                const bool overlapped = inPlace && !(quiet && (writesBegun == begunBefore));
                if (!rendered) {
                    ++failed;
                } else if (overlapped) {
                    ++raced;
                }
                for (int y = r.img.y1; y < r.img.y2; ++y) {
                    for (int x = r.img.x1; x < r.img.x2; ++x) {
                        if (x >= w.x1 && x < w.x2 && y >= w.y1 && y < w.y2) {
                            // Opaque RGB files, whose green is never 0 (floatValue()): a pixel of one of the files
                            // has alpha 1, the black out of the file that decode() opened (rewritten smaller since
                            // getFrameBounds()) is transparent
                            const float* px = r.pixel(x, y);
                            if (rendered && (a.nchannels < 4) && (px[3] != ((px[1] != 0.f) ? 1.f : 0.f))) {
                                ++(overlapped ? racedBadAlpha : badAlpha);
                            }
                            continue;
                        }
                        for (int c = 0; c < 4; ++c) {
                            if (!isUnwrittenBits(&r.pixel(x, y)[c])) {
                                ++bad;
                            }
                        }
                    }
                }
                ++renders;
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    done = true;
    rewriter.join();
    std::printf("  %d renders, %d failed, %d files %s\n", (int)renders, (int)failed, (int)rewrites,
                inPlace ? "overwritten" : "replaced");
    if (inPlace) {
        // (e.g. the header of the small file and the first strip of the large one, if it is at the same offset,
        // decode without an error into garbage)
        std::printf("  %d renders succeeded with no write in between (checked), %d while the file was written (not "
                    "checked: %d pixels with alpha != (green != 0))\n",
                    (int)renders - (int)failed - (int)raced, (int)raced, (int)racedBadAlpha);
    }
#ifdef _WIN32
    if (rewrites == 0) {
        std::printf("  SKIPPED: the file could not be %s while it was read\n", inPlace ? "overwritten" : "replaced");
    }
#else
    check(rewrites > 0, "the file was %s (%d times)", inPlace ? "overwritten" : "replaced", (int)rewrites);
#endif
    check(bad == 0, "%d renders: %d values written out of the windows", (int)renders, (int)bad);
    if (a.nchannels < 4) {
        check(badAlpha == 0, "Opaque files: alpha = 1 in the image, 0 in the black (%d wrong pixels)", (int)badAlpha);
    }
}

// A 2-part EXR (in a Natron-like host: dynamic choices and the plane suite): part 0 is a full-frame RGB image, part 1
// ("aov") a smaller RGB one. ReadOIIO reads part 1 into the color plane, Opaque. The frame bounds are the union of the
// parts' (with the black border of part 1's data window), as getFrameBounds() computes them: alpha is 1 in the whole
// RoD, also out of part 1, and the colors are part 1's, black out of its data window (#232 review: decodePlane() must
// not compute the frame bounds of the file from the spec that seek_subimage() wrote over subimages[0]).
void
testMultiPart(OfxPlugin* p,
              const std::string& dir)
{
    const std::string path = dir + "/multipart.exr";
    const int W = 61, H = 47;
    const int ax = 9, ay = 7, aw = 23, ah = 17; // part 1's data window, in the display window (y down)
    {
        OIIO::ImageSpec specs[2] = { OIIO::ImageSpec(W, H, 3, OIIO::TypeDesc::FLOAT), OIIO::ImageSpec(aw, ah, 3, OIIO::TypeDesc::FLOAT) };
        specs[0].attribute("oiio:subimagename", "rgba");
        specs[1].x = ax;
        specs[1].y = ay;
        specs[1].full_x = specs[1].full_y = 0;
        specs[1].full_width = W;
        specs[1].full_height = H;
        specs[1].channelnames = { "aov.R", "aov.G", "aov.B" };
        specs[1].attribute("oiio:subimagename", "aov");
        auto out = OIIO::ImageOutput::create(path);
        bool written = out && out->open(path, 2, specs);
        for (int part = 0; written && (part < 2); ++part) {
            if (part == 1) {
                written = out->open(path, specs[1], OIIO::ImageOutput::AppendSubimage);
            }
            std::vector<float> pix;
            for (int y = 0; y < specs[part].height; ++y) {
                for (int x = 0; x < specs[part].width; ++x) {
                    for (int c = 0; c < 3; ++c) {
                        pix.push_back(floatValue(x + specs[part].x, y + specs[part].y, c) + (part ? 10.f : 0.f));
                    }
                }
            }
            written = written && out->write_image(OIIO::TypeDesc::FLOAT, pix.data());
        }
        if (!out || !out->close() || !written) {
            check(false, "write a 2-part EXR: %s", out ? out->geterror().c_str() : OIIO::geterror().c_str());

            return;
        }
    }
    const std::string title = "ReadOIIO 2-part EXR, part 1 (smaller) in the color plane, Opaque";
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s ====\n", title.c_str());
    Reader r;
    if (!r.create(p, path, 0, "aov.RGB") || !ok(r.getRoD(1.))) {
        check(false, "create");

        return;
    }
    check(r.rod.x1 == 0 && r.rod.y1 == 0 && r.rod.x2 == W && r.rod.y2 == H, "RoD %d,%d,%d,%d (the union of the parts)", r.rod.x1, r.rod.y1, r.rod.x2, r.rod.y2);
    r.setImage(r.rod, 1., true);
    gPersistentError.clear();
    const OfxStatus st = r.render(r.rod, 1., false);
    {
        Image image;
        image.bounds = r.rod;
        image.pixels.assign(r.data, r.data + (size_t)(r.rod.x2 - r.rod.x1) * (r.rod.y2 - r.rod.y1) * 4);
        dumpImage("ReadOIIO multipart.exr aov", image);
    }
    int bad = 0;
    for (int y = r.rod.y1; y < r.rod.y2; ++y) {
        for (int x = r.rod.x1; x < r.rod.x2; ++x) {
            const int fy = H - 1 - y;
            const bool inAOV = (x >= ax) && (x < ax + aw) && (fy >= ay) && (fy < ay + ah);
            const float* px = r.pixel(x, y);
            for (int c = 0; c < 4; ++c) {
                const float v = (c == 3) ? 1.f : inAOV ? floatValue(x, fy, c) + 10.f : 0.f;
                if (!(std::fabs(px[c] - v) <= 1e-6f * (1.f + std::fabs(v)))) {
                    if (bad < 3) {
                        std::printf("  pixel (%d,%d) channel %d: %.9g, expected %.9g\n", x, y, c, px[c], v);
                    }
                    ++bad;
                }
            }
        }
    }
    check(ok(st) && gPersistentError.empty() && bad == 0, "render = %d%s%s: part 1's pixels, alpha 1 in the whole RoD (%d wrong)", st,
          gPersistentError.empty() ? "" : ", error: ", gPersistentError.c_str(), bad);
}

// The expected image of a multi-resolution test at the render scale 1/2^L: in the frame bounds (frame: the data window
// with ReadOIIO's black border, if any), the pixels levelPixel(i, j, k) of level 0 in its data window (data; (i, j) from
// its top-left pixel, k the channel), and black elsewhere (alpha 1 for an Opaque RGB file, 0 for RGBA), halved L times
// with a 2x2 box cut by the edges (as GenericReader's halving), then premultiplied (RGBA: the mean colour times the mean
// alpha).
void
mipReference(const OfxRectI& data,
             const OfxRectI& frame,
             int L,
             int nchannels,
             const std::function<double(int i, int j, int k)>& levelPixel,
             OfxRectI* bounds,
             std::vector<double>* values)
{
    const OfxRectI& d = data;
    OfxRectI b = frame;
    std::vector<double> v((size_t)(b.x2 - b.x1) * (b.y2 - b.y1) * 4);
    for (int y = b.y1; y < b.y2; ++y) {
        for (int x = b.x1; x < b.x2; ++x) {
            const bool inData = (x >= d.x1) && (x < d.x2) && (y >= d.y1) && (y < d.y2);
            for (int k = 0; k < 4; ++k) {
                double value = (k == 3) ? ((nchannels == 4) ? 0. : 1.) : 0.; // (the black border)
                if (inData) {
                    value = (k < nchannels) ? levelPixel(x - d.x1, d.y2 - 1 - y, k) : 1.;
                }
                v[((size_t)(y - b.y1) * (b.x2 - b.x1) + (x - b.x1)) * 4 + k] = value;
            }
        }
    }
    for (int l = 0; l < L; ++l) {
        const OfxRectI nb = OFX::Coords::downscalePowerOfTwoSmallestEnclosing(b, 1);
        std::vector<double> nv((size_t)(nb.x2 - nb.x1) * (nb.y2 - nb.y1) * 4);
        for (int y = nb.y1; y < nb.y2; ++y) {
            for (int x = nb.x1; x < nb.x2; ++x) {
                for (int k = 0; k < 4; ++k) {
                    double sum = 0.;
                    int n = 0;
                    for (int dy = 0; dy < 2; ++dy) {
                        for (int dx = 0; dx < 2; ++dx) {
                            const int sx = 2 * x + dx, sy = 2 * y + dy;
                            if ((sx >= b.x1) && (sx < b.x2) && (sy >= b.y1) && (sy < b.y2)) {
                                sum += v[((size_t)(sy - b.y1) * (b.x2 - b.x1) + (sx - b.x1)) * 4 + k];
                                ++n;
                            }
                        }
                    }
                    nv[((size_t)(y - nb.y1) * (nb.x2 - nb.x1) + (x - nb.x1)) * 4 + k] = sum / n;
                }
            }
        }
        b = nb;
        v.swap(nv);
    }
    if (nchannels == 4) {
        for (size_t i = 0; i < v.size(); i += 4) {
            v[i] *= v[i + 3];
            v[i + 1] *= v[i + 3];
            v[i + 2] *= v[i + 3];
        }
    }
    *bounds = b;
    values->swap(v);
}

// The pixels of a render of r's RoD, or of a window in it, compared to the expected values v in the bounds b (see
// mipReference()): unwritten out of the window. Returns the number of wrong values (and prints the first ones).
int
compareMip(const Reader& r,
           const OfxRectI& window,
           const OfxRectI& b,
           const std::vector<double>& v)
{
    int bad = 0;
    for (int y = r.rod.y1; y < r.rod.y2; ++y) {
        for (int x = r.rod.x1; x < r.rod.x2; ++x) {
            const float* px = r.pixel(x, y);
            const bool inside = (x >= window.x1) && (x < window.x2) && (y >= window.y1) && (y < window.y2);
            for (int k = 0; k < 4; ++k) {
                if (!inside) {
                    if (!isUnwrittenBits(px + k) && (++bad <= 3)) {
                        std::printf("    (%d,%d) channel %d: %g, out of the window\n", x, y, k, px[k]);
                    }
                    continue;
                }
                const bool inB = (x >= b.x1) && (x < b.x2) && (y >= b.y1) && (y < b.y2);
                const double expected = inB ? v[((size_t)(y - b.y1) * (b.x2 - b.x1) + (x - b.x1)) * 4 + k] : 0.;
                if ((std::fabs(px[k] - expected) > 1e-4 * (std::max)(1., std::fabs(expected))) && (++bad <= 3)) {
                    std::printf("    (%d,%d) channel %d: %g, expected %g\n", x, y, k, px[k], expected);
                }
            }
        }
    }

    return bad;
}

// The number of levels of a MIP-mapped file whose level 0 is w x h: every level, down to 1 pixel wide or high,
// rounded down (OpenEXR's MIPMAP_LEVELS and ROUND_DOWN, which OpenImageIO writes for a "Plain Texture"), or up
// (ROUND_UP)
int
mipLevelCount(int w,
              int h,
              bool roundUp = false)
{
    int nLevels = 1;
    for (; (w > 1) && (h > 1); w = roundUp ? (w + 1) / 2 : w / 2, h = roundUp ? (h + 1) / 2 : h / 2) {
        ++nLevels;
    }

    return nLevels;
}

} // namespace

// ReadOIIO, multi-resolution files (#73): at the render scale 1/2^L, ReadOIIO reads the file's MIP level L (or the
// largest one below that it can), which GenericReader then halves, instead of GenericReader halving level 0 L times.
// Each level of the files has its own pixels (level 0's plus 10 * level), so the output shows which level was read. A
// level is read only if its pixels are exactly the boxes of 2^L pixels of level 0 that GenericReader halves into one:
// the left and top edges of the data window (in OFX coordinates, y up) on multiples of 2^L, its size 2^L times the
// level's (no rounding), and no black border of Edge Pixels. The RoD at each scale is the full-resolution file's, and
// the render at scale 1 is level 0. Also narrow windows at scale 1/2 (partial tiles), an UnPreMultiplied RGBA file
// (premultiplied after the level), a data window smaller than the display window (without and with the black border
// of Edge Pixels Auto), odd sizes, a pixel aspect ratio of 2, which doesn't depend on the scale (#566), and a pyramid
// TIFF whose reduced images are plain subimages (no texture format: OpenImageIO doesn't report them as MIP levels,
// #563), read from level 0.
void
testMultiResolution(OfxPlugin* p,
                    const std::string& dir)
{
    const std::string title = "ReadOIIO multi-resolution files";
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s (#73, #563, #566) ====\n", title.c_str());
    struct Case {
        const char* name;
        const char* ext;
        int width, height; // the display window
        int dataW, dataH; // the size of the data window, at (dataX, dataY) (y down)
        int nchannels; // 3: RGB, read Opaque; 4: RGBA, read UnPreMultiplied
        int edgePixels; // ReadOIIO's Edge Pixels param (0: Auto, a black border around a data window smaller than the
                        // display window; 2: Repeat, no black border)
        bool narrow; // also narrow windows at scale 1/2
        float par = 1.f; // the PixelAspectRatio attribute
        bool pyramid = false; // the levels are plain subimages (#563)
        int dataX = 0, dataY = 0; // the origin of the data window in the file (y down)
        bool roundUp = false; // OpenEXR's ROUND_UP: the sizes of the levels are rounded up (else down)
    };
    const Case cases[] = {
        // levels 1 to 3 exact
        { "exr", ".exr", 64, 48, 64, 48, 3, 0, false },
        { "tiff", ".tif", 64, 48, 64, 48, 3, 0, true },
        { "exr-rgba", ".exr", 64, 48, 64, 48, 4, 0, false },
        // a data window smaller than the display window, y from 8 to 48 (y up), without black border (Edge Pixels
        // Repeat): levels 1 and 2, then level 2 halved (60 is not a multiple of 8)
        { "exr-datawindow", ".exr", 64, 48, 60, 40, 3, 2, false },
        // a data window off the origin, 48x40 at (8,8) in 64x64 (Repeat): its edges on multiples of 8, levels 1 to 3
        // (the level's origin in the file is level 0's in OpenEXR, which the windows of the level must undo)
        { "exr-offset", ".exr", 64, 64, 48, 40, 3, 2, false, 1.f, false, 8, 8 },
        // 60x48 at x = 2 (Repeat): level 1 (2 is even), then level 1 halved (2 is not a multiple of 4)
        { "exr-x2", ".exr", 64, 48, 60, 48, 3, 2, false, 1.f, false, 2, 0 },
        // the same with the black border of Edge Pixels Auto: no level (a level has no border), level 0 halved
        { "exr-datawindow-border", ".exr", 64, 48, 60, 40, 3, 0, false },
        // an odd width: no level (the levels were rounded), level 0 halved
        { "exr-oddwidth", ".exr", 61, 44, 61, 44, 3, 0, false },
        // the same, rounded up (ROUND_UP): no level either (a stored level of a rounded size is stretched over the
        // image by the tools that write it, so its pixels are not GenericReader's boxes), level 0 halved
        { "exr-oddwidth-roundup", ".exr", 61, 44, 61, 44, 3, 0, false, 1.f, false, 0, 0, true },
        // 46 rows: level 1, then level 1 halved (46 is not a multiple of 4)
        { "exr-height46", ".exr", 64, 46, 64, 46, 3, 0, false },
        // a pixel aspect ratio of 2 (#566)
        { "exr-par2", ".exr", 64, 48, 64, 48, 3, 0, false, 2.f },
        // a pyramid TIFF (#563): no MIP level, level 0 halved
        { "tiff-pyramid", ".tif", 64, 48, 64, 48, 3, 0, true, 1.f, true },
    };
    // the value of the level `level`, at its pixel (i, j) (j down from the top row), channel c (alpha: no offset)
    const auto levelValue = [](int level, int i, int j, int c) { return floatValue(i, j, c) + ((c == 3) ? 0.f : 10.f * level); };
    for (const Case& c : cases) {
        const std::string path = dir + "/miplevels-" + c.name + c.ext;
        const int nLevels = mipLevelCount(c.dataW, c.dataH, c.roundUp);
        {
            std::unique_ptr<OIIO::ImageOutput> out(OIIO::ImageOutput::create(path));
            // (else, e.g. TIFF in some OpenImageIO versions: subimages marked as reduced images, as maketx writes them)
            const bool mipmap = out && out->supports("mipmap") && !c.pyramid;
            bool written = out && (mipmap || out->supports("appendsubimage"));
            std::printf("  %s: levels written as %s\n", c.name, mipmap ? "MIP levels" : (c.pyramid ? "plain subimages" : "reduced-image subimages"));
            for (int level = 0; written && (level < nLevels); ++level) {
                const int round = c.roundUp ? (1 << level) - 1 : 0;
                const int w = (std::max)(1, (c.dataW + round) >> level), h = (std::max)(1, (c.dataH + round) >> level);
                OIIO::ImageSpec spec(w, h, c.nchannels, OIIO::TypeDesc::FLOAT);
                if (c.roundUp) {
                    spec.attribute("openexr:roundingmode", 1); // (Imf::ROUND_UP)
                }
                if (level == 0) {
                    spec.x = c.dataX;
                    spec.y = c.dataY;
                }
                spec.full_width = level ? w : c.width; // (OpenEXR has one display window, level 0's)
                spec.full_height = level ? h : c.height;
                spec.tile_width = 16;
                spec.tile_height = 16;
                if (!c.pyramid) {
                    // (a pyramid has no texture format, with which OpenImageIO's TIFF reader would report MIP levels)
                    spec.attribute("textureformat", "Plain Texture");
                }
                if (c.par != 1.f) {
                    spec.attribute("PixelAspectRatio", c.par);
                }
                if (c.nchannels == 4) {
                    spec.alpha_channel = 3;
                }
                if (level && !mipmap) {
                    spec.attribute("tiff:SubFileType", 1); // FILETYPE_REDUCEDIMAGE
                }
                std::vector<float> pixels;
                for (int j = 0; j < h; ++j) {
                    for (int i = 0; i < w; ++i) {
                        for (int k = 0; k < c.nchannels; ++k) {
                            pixels.push_back(levelValue(level, i, j, k));
                        }
                    }
                }
                written = out->open(path, spec, level ? (mipmap ? OIIO::ImageOutput::AppendMIPLevel : OIIO::ImageOutput::AppendSubimage) : OIIO::ImageOutput::Create)
                    && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data());
            }
            written = written && out->close();
            if (!written) {
                check(false, "%s: write the MIP-mapped file: %s", c.name, out ? out->geterror().c_str() : OIIO::geterror().c_str());

                continue;
            }
        }
        if (c.roundUp) {
            // the file has ROUND_UP levels (else the case would test ROUND_DOWN again): OpenImageIO reads back the
            // rounding mode and a level 1 of the rounded-up size
            std::unique_ptr<OIIO::ImageInput> in(OIIO::ImageInput::open(path));
            const int rounding = in ? in->spec().get_int_attribute("openexr:roundingmode", -1) : -1;
            const OIIO::ImageSpec l1 = in ? in->spec_dimensions(0, 1) : OIIO::ImageSpec();
            const int w1 = (c.dataW + 1) / 2, h1 = (c.dataH + 1) / 2;
            if (in) {
                (void)in->geterror();
            }
            (void)OIIO::geterror();
            check((rounding == 1) && (l1.width == w1) && (l1.height == h1), "%s: OpenImageIO reads back openexr:roundingmode %d (expected 1, ROUND_UP) and a %dx%d level 1 (expected %dx%d)",
                  c.name, rounding, l1.width, l1.height, w1, h1);
        }
        if (c.pyramid) {
            // OpenImageIO reads back the levels written as plain subimages: as many subimages, each half the size of
            // the one before, none with MIP levels (the file is a pyramid without MIP levels, which ReadOIIO sees as
            // pages, not as levels). (With seek_subimage(), not
            // spec(subimage, miplevel): OpenImageIO 2.5's TIFFInput::spec() returns the cached spec of the subimage
            // whatever the MIP level, for a file without MIP levels, tiffinput.cpp:861-887 in v2.5.19.1.)
            std::unique_ptr<OIIO::ImageInput> in(OIIO::ImageInput::open(path));
            int nSubimages = 0;
            bool halving = true, noMipLevels = true;
            while (in && in->seek_subimage(nSubimages, 0)) {
                const OIIO::ImageSpec spec = in->spec(); // (the current subimage's)
                halving = halving && (spec.width == (std::max)(1, c.dataW >> nSubimages)) && (spec.height == (std::max)(1, c.dataH >> nSubimages));
                noMipLevels = noMipLevels && !in->seek_subimage(nSubimages, 1);
                ++nSubimages;
            }
            if (in) {
                (void)in->geterror(); // (the failed seeks)
            }
            (void)OIIO::geterror();
            check((nSubimages == nLevels) && halving && noMipLevels,
                  "%s: OpenImageIO reads the %d levels written as %d subimages (%s), %s", c.name, nLevels, nSubimages,
                  halving ? "each half the size of the one before" : "not each half the size of the one before",
                  noMipLevels ? "without MIP levels" : "with MIP levels");
        }
        // the data window and the frame bounds at full resolution (OFX, y up): with Edge Pixels Auto, a black border
        // around a data window smaller than the display window
        const OfxRectI data = { c.dataX, c.height - c.dataY - c.dataH, c.dataX + c.dataW, c.height - c.dataY };
        const int border = ((c.edgePixels == 0) && ((c.dataW != c.width) || (c.dataH != c.height))) ? 1 : 0;
        const OfxRectI frame = { data.x1 - border, data.y1 - border, data.x2 + border, data.y2 + border };
        for (int L = 0; L <= 3; ++L) {
            const int pot = 1 << L;
            // the level m that is read: the largest one up to L whose pixels are exactly GenericReader's boxes (none
            // for a pyramid TIFF, whose reduced images are not MIP levels, or with a black border)
            int m = (c.pyramid || border) ? 0 : (std::min)(L, nLevels - 1);
            while ((m > 0)
                   && (((data.x1 % (1 << m)) != 0) || ((data.y2 % (1 << m)) != 0) || ((c.dataW % (1 << m)) != 0) || ((c.dataH % (1 << m)) != 0))) {
                --m;
            }
            // The expected image: level m (in its pixel coordinates, the data window downscaled exactly), halved L - m
            // times
            const OfxRectI dataM = OFX::Coords::downscalePowerOfTwoSmallestEnclosing(data, (unsigned int)m);
            OfxRectI b;
            std::vector<double> v;
            mipReference(dataM, (m > 0) ? dataM : frame, L - m, c.nchannels, [&](int i, int j, int k) { return (double)levelValue(m, i, j, k); }, &b, &v);
            // the whole RoD, and at scale 1/2 narrow windows: a box across tiles, the bottom rows, the last column
            std::vector<std::pair<const char*, OfxRectI>> windows = { { "the RoD", OfxRectI() } };
            if (c.narrow && (L == 1)) {
                windows.push_back({ "a box", OfxRectI { 5, 7, 21, 19 } });
                windows.push_back({ "the bottom rows", OfxRectI { b.x1, b.y1, b.x2, b.y1 + 3 } });
                windows.push_back({ "the last column", OfxRectI { b.x2 - 1, b.y1, b.x2, b.y2 } });
            }
            for (auto& w : windows) {
                Reader r;
                if (!r.create(p, path, (c.nchannels == 4) ? 2 : 0)) { // (Opaque, or UnPreMultiplied)
                    check(false, "%s: create", c.name);

                    continue;
                }
                setOverrideInt(&r.ctx, "edgePixels", c.edgePixels);
                const double scale = 1. / pot;
                // the output's PAR is the file's, whatever the level (#566)
                check(r.par == c.par, "%s, scale 1/%d: pixel aspect ratio %g, expected %g", c.name, pot, r.par, c.par);
                const OfxStatus st = r.getRoD(scale);
                // the full-resolution frame bounds at the scale (enclosing)
                const OfxRectI e = OFX::Coords::downscalePowerOfTwoSmallestEnclosing(frame, (unsigned int)L);
                check(ok(st) && (r.rod.x1 == e.x1) && (r.rod.y1 == e.y1) && (r.rod.x2 == e.x2) && (r.rod.y2 == e.y2),
                      "%s, scale 1/%d: RoD (%d,%d)-(%d,%d), expected (%d,%d)-(%d,%d)", c.name, pot, r.rod.x1, r.rod.y1, r.rod.x2,
                      r.rod.y2, e.x1, e.y1, e.x2, e.y2);
                if (!ok(st)) {
                    continue;
                }
                const OfxRectI window = (w.first == windows[0].first) ? r.rod : w.second;
                r.setImage(r.rod, scale, false);
                const OfxStatus rst = r.render(window, scale, false);
                check(ok(rst), "%s, scale 1/%d, %s: render = %d %s", c.name, pot, w.first, rst, gPersistentError.c_str());
                if (!ok(rst)) {
                    continue;
                }
                const int bad = compareMip(r, window, b, v);
                check(bad == 0, "%s, scale 1/%d, %s: the pixels of level %d%s (%d wrong)", c.name, pot, w.first, m,
                      (m < L) ? ", halved" : "", bad);
            }
        }
    }
}

namespace {

// An uncompressed 24-bit RGB DDS file with MIP levels (no OpenImageIO writer writes DDS): level 0 is
// value8(i, j, c), (i, j) from the top left, and each level below is the 2x2 box mean of the level above, rounded,
// down to nLevels levels (the sizes halve, rounded down). Returns false if it can't be written.
bool
writeDDS(const std::string& path,
         int width,
         int height,
         int nLevels,
         const std::function<unsigned char(int i, int j, int c)>& value8)
{
    std::vector<unsigned char> b;
    const auto put32 = [&b](unsigned v) {
        for (int k = 0; k < 4; ++k) {
            b.push_back((unsigned char)((v >> (8 * k)) & 0xff));
        }
    };
    b.insert(b.end(), { 'D', 'D', 'S', ' ' });
    put32(124); // DDS_HEADER: dwSize
    put32(0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | 0x20000); // CAPS, HEIGHT, WIDTH, PITCH, PIXELFORMAT, MIPMAPCOUNT
    put32((unsigned)height);
    put32((unsigned)width);
    put32((unsigned)width * 3); // the pitch of level 0
    put32(0); // depth
    put32((unsigned)nLevels);
    for (int k = 0; k < 11; ++k) {
        put32(0); // reserved
    }
    put32(32); // DDS_PIXELFORMAT: dwSize
    put32(0x40); // DDPF_RGB
    put32(0); // no FourCC
    put32(24); // bits per pixel, B G R in memory order
    put32(0x00ff0000);
    put32(0x0000ff00);
    put32(0x000000ff);
    put32(0); // no alpha
    put32(0x1000 | 0x8 | 0x400000); // TEXTURE, COMPLEX, MIPMAP
    for (int k = 0; k < 4; ++k) {
        put32(0); // caps 2 to 4, reserved
    }
    std::vector<unsigned char> level((size_t)width * height * 3);
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            for (int c = 0; c < 3; ++c) {
                level[((size_t)j * width + i) * 3 + c] = value8(i, j, c);
            }
        }
    }
    int w = width, h = height;
    for (int l = 0; l < nLevels; ++l) {
        for (int j = 0; j < h; ++j) {
            for (int i = 0; i < w; ++i) {
                for (int c = 2; c >= 0; --c) { // B G R
                    b.push_back(level[((size_t)j * w + i) * 3 + c]);
                }
            }
        }
        const int nw = (std::max)(1, w / 2), nh = (std::max)(1, h / 2);
        std::vector<unsigned char> next((size_t)nw * nh * 3);
        for (int j = 0; j < nh; ++j) {
            for (int i = 0; i < nw; ++i) {
                for (int c = 0; c < 3; ++c) {
                    int sum = 0;
                    for (int dj = 0; dj < 2; ++dj) {
                        for (int di = 0; di < 2; ++di) {
                            sum += level[((size_t)(std::min)(2 * j + dj, h - 1) * w + (std::min)(2 * i + di, w - 1)) * 3 + c];
                        }
                    }
                    next[((size_t)j * nw + i) * 3 + c] = (unsigned char)((sum + 2) / 4);
                }
            }
        }
        level.swap(next);
        w = nw;
        h = nh;
    }
    std::ofstream f(path, std::ios::binary);
    f.write((const char*)b.data(), (std::streamsize)b.size());

    return f.good();
}

} // namespace

// ReadOIIO's OpenImageIO open config with its default params: keep in sync with ReadOIIOPlugin::getConfig()'s
// defaults
void
setReadOIIODefaultConfig(OIIO::ImageSpec* s,
                         int autoBright)
{
    s->attribute("oiio:UnassociatedAlpha", 1);
    s->attribute("raw:adjust_maximum_thr", 0.f);
    s->attribute("raw:ColorSpace", "sRGB");
    s->attribute("raw:use_camera_matrix", 1);
    s->attribute("raw:Demosaic", "AHD");
    if (autoBright) {
        s->attribute("raw:auto_bright", 1);
    }
}

// ReadOIIO, the reduced resolutions that the JPEG, JPEG 2000, HTJ2K and RAW decoders make, and the MIP levels of an
// untiled DDS file (#73). ReadOIIO opens files with the oiio:ReducedResolutions hint, with which an OpenImageIO with
// Natron's patches (NatronGitHub/Natron#2622, #632) reports the decoded resolutions as MIP levels of an untiled file;
// others ignore it (a NOTE line says so; $READER_WINDOW_REQUIRE_REDUCED=1 makes it a failure, for the jobs that build
// against Natron's SDKs). At the render scale 1/2^L, the output is the level m that OpenImageIO gives (the largest m <=
// L whose size is level 0's divided by 2^m, rounded up for a decoded level, exact for DDS's stored levels, with the top
// edge, y = height in OFX's coordinates, on the 2^m grid: 61x44 has levels 1 and 2, 64x45 none), read with OpenImageIO
// with the hint and ReadOIIO's open config, and halved L - m times; m = 0 without the patch (except for DDS, whose
// levels are stored). A decoded level of a size that is not a multiple of 2^m has a last column (or row) that covers
// the rest of the image, as when GenericReader halves level 0. The samples of a JPEG 2000 level are on the
// full-resolution pixels 2^m k, the top-left pixel of each box (#647): the output is the level interpolated bilinearly
// at the middle of the boxes (the nearest sample at the edges), then halved. RAW's half-size level is read too: with a
// stock LibRaw, its R and B are half a full-resolution pixel off (Bayer quads) before the colour matrix mixes them,
// which the tolerance allows for on these gradients (test-reader-window-raw-fringes checks the edges). Where m > 0, the
// output differs from level 0 halved L times (the decoders' filters are not a 2x2 box), but on these linear gradients
// it is within 2/255 of it, except on the edge pixels of the output (the decoders' extension at the edges, and the
// nearest sample): there, within 2/255 plus the shift of the level's samples times the image's gradient. The mean
// brightness at scale 1/2 is that of scale 1, also for flat DNG files, without and with Auto Bright. At scale 1, the
// output is the file read without the hint. The files are RGB (8-bit, a 16-bit CFA DNG), read Opaque, with an identity
// OCIO conversion (x1 to x1 of swap.ocio).
void
testReducedResolutions(OfxPlugin* p,
                       const std::string& dir)
{
    const std::string title = "ReadOIIO reduced resolutions";
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s (#73) ====\n", title.c_str());
    const bool requireReduced = envIsOne("READER_WINDOW_REQUIRE_REDUCED");
    enum class Siting {
        eBox,
        eEven,
        eCFA,
    };
    enum class Writer {
        eOIIO, // OpenImageIO's writer for the extension
        eDDS, // writeDDS(), 4 levels
        eDNG, // dng_writer.h
    };
    struct Case {
        const char* name;
        const char* ext; // (OpenImageIO writes HTJ2K for .j2c, with OpenJPH)
        int width, height;
        Writer writer = Writer::eOIIO;
        const char* compression = nullptr; // the Compression attribute
        // where the samples of level m are, in full-resolution pixels from the middle of their 2^m boxes:
        // eBox, there (JPEG, and our box-mean DDS levels); eEven, on the pixels 2^m k, (2^m - 1) / 2 towards the
        // box's first pixel (JPEG 2000's low-pass, which ReadOIIO interpolates at the middle); eCFA, half a pixel off
        // it on either side for R and B (each pixel of RAW's half-size level is a 2x2 Bayer quad, R at its top left, B
        // at its bottom right, with a stock LibRaw; in the middle with the half-size centring patch)
        Siting siting = Siting::eBox;
        bool decoded = true; // the levels are decoded with the hint (not stored)
        int autoBright = 0; // ReadOIIO's Auto Bright param (RAW)
        bool flat = false; // a flat image (DNG): the mean brightness, without siting
    };
    std::vector<Case> cases = {
        { "jpeg", ".jpg", 64, 48, Writer::eOIIO, "jpeg:100" },
        { "jpeg2000", ".jp2", 64, 48, Writer::eOIIO, nullptr, Siting::eEven },
        { "htj2k", ".j2c", 64, 48, Writer::eOIIO, nullptr, Siting::eEven },
        // levels 1 and 2 are exact, level 3 is rounded: level 2, halved at 1/8
        { "jpeg2000-60x44", ".jp2", 60, 44, Writer::eOIIO, nullptr, Siting::eEven },
        // an odd width: the levels are rounded up, levels 1 and 2 (44 is not a multiple of 8: level 2 halved at 1/8)
        { "jpeg2000-61x44", ".jp2", 61, 44, Writer::eOIIO, nullptr, Siting::eEven },
        { "htj2k-61x44", ".j2c", 61, 44, Writer::eOIIO, nullptr, Siting::eEven },
        { "jpeg-61x48", ".jpg", 61, 48, Writer::eOIIO, "jpeg:100" },
        // an odd height: the top edge (y = 45) is on no grid, level 0 halved
        { "jpeg2000-64x45", ".jp2", 64, 45, Writer::eOIIO, nullptr, Siting::eEven },
        { "dds", ".dds", 64, 48, Writer::eDDS, nullptr, Siting::eBox, false },
    };
#ifdef OFX_IO_USING_LIBRAW
    for (int autoBright : { 0, 1 }) {
        for (bool flat : { false, true }) {
            static const char* const names[2][2] = { { "dng", "dng-flat" }, { "dng-autobright", "dng-flat-autobright" } };
            cases.push_back({ names[autoBright][flat ? 1 : 0], ".dng", 64, 48, Writer::eDNG, nullptr, Siting::eCFA, true, autoBright, flat });
        }
    }
    // an odd width: LibRaw's half size is rounded up, with the cut 2x2 blocks missing colours, and a flip would move
    // them to the left edge: ReadOIIO uses RAW levels only if they halve exactly, level 0 halved
    cases.push_back({ "dng-63x48", ".dng", 63, 48, Writer::eDNG, nullptr, Siting::eCFA });
#else
    std::printf("  SKIP: dng: ReadOIIO is built without LibRaw\n");
#endif
    // a smooth image (8-bit values), so that the levels are close to a 2x2 box downscale; the DNG's CFA samples are
    // smooth too (16 bits, the same in every channel)
    const auto value8 = [](int i, int j, int c) { return (unsigned char)(i + 2 * j + 40 * c); };
    const auto sample16 = [](int x, int y) { return (unsigned)(4096 + 200 * x + 300 * y); };
    const std::string ocio = std::getenv("OCIO") ? std::getenv("OCIO") : "";
    const size_t slash = ocio.find_last_of("/\\");
    const std::string swapOCIO = ((slash == std::string::npos) ? std::string() : ocio.substr(0, slash + 1)) + "swap.ocio";
    for (const Case& c : cases) {
        const std::string path = dir + "/reduced-" + c.name + c.ext;
        bool written = false;
        std::string writeError;
        if (c.writer == Writer::eDDS) {
            written = writeDDS(path, c.width, c.height, 4, value8);
        } else if (c.writer == Writer::eDNG) {
            written = dng_writer::writeDNG(path, c.width, c.height, [&](int x, int y) { return c.flat ? 20000u : sample16(x, y); });
        } else {
            std::vector<unsigned char> pixels;
            for (int j = 0; j < c.height; ++j) {
                for (int i = 0; i < c.width; ++i) {
                    for (int k = 0; k < 3; ++k) {
                        pixels.push_back(value8(i, j, k));
                    }
                }
            }
            OIIO::ImageSpec spec(c.width, c.height, 3, OIIO::TypeDesc::UINT8);
            if (c.compression) {
                spec.attribute("Compression", c.compression);
            }
            std::unique_ptr<OIIO::ImageOutput> out(OIIO::ImageOutput::create(path));
            written = out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::UINT8, pixels.data()) && out->close();
            writeError = out ? out->geterror() : OIIO::geterror();
        }
        if (!written) {
            // (e.g. an OpenImageIO without OpenJPEG or OpenJPH)
            std::printf("  SKIP: %s: this OpenImageIO can't write it: %s\n", c.name, writeError.c_str());

            continue;
        }
        // ReadOIIO's open config with its default params (the RAW params change the image, so a drift fails
        // compareMip); config has the hint, plain hasn't
        OIIO::ImageSpec config, plain;
        for (OIIO::ImageSpec* s : { &config, &plain }) {
            setReadOIIODefaultConfig(s, c.autoBright);
        }
        config.attribute("oiio:ReducedResolutions", 1);
        // the pixels of each level that OpenImageIO gives with the hint (levels[0]: the file read without it), and
        // their sizes
        std::vector<std::vector<float>> levels;
        std::vector<std::pair<int, int>> sizes;
        {
            std::unique_ptr<OIIO::ImageInput> in(OIIO::ImageInput::open(path, &plain));
            const bool read = in && (in->spec().width == c.width) && (in->spec().height == c.height) && (in->spec().nchannels >= 3);
            levels.emplace_back((size_t)c.width * c.height * 3);
            if (read && !in->read_image(0, 0, 0, 3, OIIO::TypeDesc::FLOAT, levels[0].data())) {
                check(false, "%s: read the file with OpenImageIO: %s", c.name, in->geterror().c_str());

                continue;
            }
            sizes.push_back({ c.width, c.height });
            in = OIIO::ImageInput::open(path, &config);
            for (int m = 1; read && in && (m <= 3) && in->seek_subimage(0, m); ++m) {
                const OIIO::ImageSpec ls = in->spec();
                levels.emplace_back((size_t)ls.width * ls.height * 3);
                sizes.push_back({ ls.width, ls.height });
                if (!in->read_image(0, m, 0, 3, OIIO::TypeDesc::FLOAT, levels.back().data())) {
                    check(false, "%s: read level %d with OpenImageIO: %s", c.name, m, in->geterror().c_str());
                }
            }
            if (in) {
                (void)in->geterror(); // (the failed seek past the last level)
            }
            (void)OIIO::geterror();
            if (!read) {
                check(false, "%s: read the %dx%d file with OpenImageIO", c.name, c.width, c.height);

                continue;
            }
        }
        const size_t nReduced = levels.size() - 1;
        std::printf("  %s: OpenImageIO gives %zu reduced resolution%s with the hint\n", c.name, nReduced, (nReduced == 1) ? "" : "s");
        if (c.decoded && (nReduced == 0)) {
            // (an OpenImageIO without Natron's patches: the level path is not tested)
            std::printf("  NOTE: %s: this OpenImageIO decodes no reduced resolution: level 0 is downscaled\n", c.name);
            if (requireReduced) {
                check(false, "%s: reduced resolutions decoded ($READER_WINDOW_REQUIRE_REDUCED=1)", c.name);
            }
        }
        const OfxRectI frame = { 0, 0, c.width, c.height };
        // the largest change of level 0 from a pixel to the next one in x plus in y (inside, away from the edges)
        double gradient = 0.;
        for (int j = 2; j + 3 < c.height; ++j) {
            for (int i = 2; i + 3 < c.width; ++i) {
                for (int k = 0; k < 3; ++k) {
                    const auto at = [&](int ii, int jj) { return (double)levels[0][((size_t)jj * c.width + ii) * 3 + k]; };
                    gradient = (std::max)(gradient, std::fabs(at(i + 1, j) - at(i, j)) + std::fabs(at(i, j + 1) - at(i, j)));
                }
            }
        }
        // the mean of each colour channel of the output at scale 1, and the number of file opens of its render
        double mean1[3] = { 0., 0., 0. };
        unsigned opens1 = 0;
        bool cfaChecked = false; // (RAW: the CFA was checked, once per file)
        for (int L = 0; L <= 3; ++L) {
            const int pot = 1 << L;
            // the level m that is read: the largest one up to L whose size is level 0's divided by 2^m (rounded up for
            // a decoded level, exactly for a stored one and for RAW's), whose top edge (y = c.height) is on the 2^m
            // grid
            int m = (std::min)(L, (int)nReduced);
            const auto levelFits = [&](int level) {
                const int n = 1 << level;
                const bool size = (c.decoded && (c.siting != Siting::eCFA))
                    ? ((sizes[level].first == (c.width + n - 1) / n) && (sizes[level].second == (c.height + n - 1) / n))
                                            : (((sizes[level].first << level) == c.width) && ((sizes[level].second << level) == c.height));
                return size && ((c.height % n) == 0);
            };
            while ((m > 0) && !levelFits(m)) {
                --m;
            }
            const auto pixelOf = [&](int level, int i, int j, int k) {
                return (double)levels[level][((size_t)j * sizes[level].first + i) * 3 + k];
            };
            // a pixel of level m at the middle of its box: for JPEG 2000, interpolated bilinearly between the samples
            // of the level at (i + o, j + o) from the top left, o = (1 - 2^-m) / 2, the nearest sample at the edges
            const double o = ((m > 0) && (c.siting == Siting::eEven)) ? (1. - std::ldexp(1., -m)) / 2. : 0.;
            const auto resited = [&](int i, int j, int k) {
                const int w = sizes[m].first, h = sizes[m].second;
                const auto at = [&](int ii, int jj) { return pixelOf(m, (std::min)(ii, w - 1), (std::min)(jj, h - 1), k); };
                const double top = (1. - o) * at(i, j) + o * at(i + 1, j);
                const double bottom = (1. - o) * at(i, j + 1) + o * at(i + 1, j + 1);
                return (1. - o) * top + o * bottom;
            };
            // the expected image: level m at the middle of its boxes, halved L - m times; and level 0 halved L times
            const OfxRectI dataM = OFX::Coords::downscalePowerOfTwoSmallestEnclosing(frame, (unsigned int)m);
            OfxRectI b, b0;
            std::vector<double> v, v0;
            mipReference(dataM, dataM, L - m, 3, resited, &b, &v);
            mipReference(frame, frame, L, 3, [&](int i, int j, int k) { return pixelOf(0, i, j, k); }, &b0, &v0);
            Reader r;
            r.ocioConfig = swapOCIO;
            r.ocioInput = "x1";
            r.ocioOutput = "x1";
            if (!r.create(p, path, 0)) { // (Opaque)
                check(false, "%s: create", c.name);

                continue;
            }
            setOverrideInt(&r.ctx, "rawAutoBright", c.autoBright);
            const double scale = 1. / pot;
            const OfxStatus st = r.getRoD(scale);
            const OfxRectI e = OFX::Coords::downscalePowerOfTwoSmallestEnclosing(frame, (unsigned int)L);
            check(ok(st) && (r.rod.x1 == e.x1) && (r.rod.y1 == e.y1) && (r.rod.x2 == e.x2) && (r.rod.y2 == e.y2),
                  "%s, scale 1/%d: RoD (%d,%d)-(%d,%d), expected (%d,%d)-(%d,%d)", c.name, pot, r.rod.x1, r.rod.y1, r.rod.x2,
                  r.rod.y2, e.x1, e.y1, e.x2, e.y2);
            if (!ok(st)) {
                continue;
            }
            r.setImage(r.rod, scale, false);
            const unsigned opensBefore = gReadOIIOFileOpens;
            const OfxStatus rst = r.render(r.rod, scale, false);
            const unsigned opens = gReadOIIOFileOpens - opensBefore;
            check(ok(rst), "%s, scale 1/%d: render = %d %s", c.name, pot, rst, gPersistentError.c_str());
            if (!ok(rst)) {
                continue;
            }
            // A level is found while the file is open for the frame bounds: a render calls ImageInput::open() on the
            // file as many times at every scale (#73), except the first one of a RAW file at a level, which also opens
            // it for its CFA, once per file (ReadOIIO keeps the answer while the file doesn't change).
            if (L == 0) {
                opens1 = opens;
            } else {
                const unsigned cfaOpen = ((m > 0) && (c.siting == Siting::eCFA) && !cfaChecked) ? 1 : 0;
                cfaChecked = cfaChecked || (cfaOpen > 0);
                check(opens == opens1 + cfaOpen, "%s, scale 1/%d: the render calls ImageInput::open() %u times, at scale 1 %u%s", c.name, pot, opens, opens1,
                      cfaOpen ? " (plus 1 for its CFA)" : "");
            }
            const int bad = compareMip(r, r.rod, b, v);
            check(bad == 0, "%s, scale 1/%d: the pixels of level %d%s (%d wrong)", c.name, pot, m, (m < L) ? ", halved" : "", bad);
            // the difference to level 0 halved L times, inside and on the edge pixels, and the mean (the colour
            // channels)
            double maxDiff = 0., maxEdgeDiff = 0., mean[3] = { 0., 0., 0. };
            for (int y = b0.y1; y < b0.y2; ++y) {
                for (int x = b0.x1; x < b0.x2; ++x) {
                    const bool edge = (x == b0.x1) || (x == b0.x2 - 1) || (y == b0.y1) || (y == b0.y2 - 1);
                    for (int k = 0; k < 3; ++k) {
                        const double d = std::fabs(r.pixel(x, y)[k] - v0[((size_t)(y - b0.y1) * (b0.x2 - b0.x1) + (x - b0.x1)) * 4 + k]);
                        (edge ? maxEdgeDiff : maxDiff) = (std::max)(edge ? maxEdgeDiff : maxDiff, d);
                        mean[k] += r.pixel(x, y)[k] / ((double)(b0.x2 - b0.x1) * (b0.y2 - b0.y1));
                    }
                }
            }
            if (L == 0) {
                std::copy(mean, mean + 3, mean1);

                continue;
            }
            // The tolerance: 2/255 inside, for the rounding of the 8-bit levels and the decoders' filters (measured:
            // 1.3/255 for JPEG 2000 level 3, whose samples, not interpolated, would be 10.5/255 off); on the edge
            // pixels, plus the shift of the samples of a JPEG 2000 level times the image's gradient (the decoder's
            // extension at the edges, and the nearest sample there). (A level of a flat image is level 0 halved.)
            // RAW (a stock LibRaw) on a gradient: R and B are half a full-resolution pixel off, in the camera's colours,
            // before the camera-to-sRGB matrix mixes them into each output channel with coefficients up to 3.24 (R row
            // 3.24, -1.54, -0.50): 3.2 x 0.5 times the gradient, inside and on the edges (a LibRaw that centres them is
            // closer). A level misregistered by one level pixel (a Bayer quad parity or flip error) is about twice that.
            const double shift = ((m > 0) && (c.siting == Siting::eEven)) ? ((1 << m) - 1) / 2. : 0.;
            const double cfaShift = ((m > 0) && (c.siting == Siting::eCFA)) ? 3.2 * 0.5 * gradient : 0.;
            const double tolerance = 2. / 255. + cfaShift + 1e-6;
            const double edgeTolerance = 2. / 255. + shift * gradient + cfaShift + 1e-6;
            std::printf("  %s, scale 1/%d: level %d, difference to level 0 halved: max %.4f inside (tolerance %.4f), %.4f on the edges (tolerance %.4f)\n",
                        c.name, pot, m, maxDiff, tolerance, maxEdgeDiff, edgeTolerance);
            const bool exact = (std::max)(maxDiff, maxEdgeDiff) <= 1e-4;
            const bool close = (maxDiff <= tolerance) && (maxEdgeDiff <= edgeTolerance);
            check((m == 0) ? exact : ((!exact || c.flat) && close),
                  "%s, scale 1/%d: level %d is %s level 0 halved (max difference %g inside, %g on the edges)", c.name, pot, m,
                  (m == 0) ? "exactly" : (c.flat ? "close to" : "close to, and not exactly,"), maxDiff, maxEdgeDiff);
            if (L == 1) {
                // the mean brightness doesn't depend on the level (LibRaw's Auto Bright computes it on the image it
                // processes)
                for (int k = 0; k < 3; ++k) {
                    check(std::fabs(mean[k] - mean1[k]) <= 2. / 255. + cfaShift + 1e-3 * mean1[k],
                          "%s, scale 1/2: mean of channel %d %.5f, at scale 1 %.5f", c.name, k, mean[k], mean1[k]);
                }
            }
        }
    }
}

#ifdef OFX_IO_USING_LIBRAW
// The colour fringes at a near-vertical neutral edge, dark on the left, bright on the right, of an RGB image (at(x, y,
// k), on rows y1 to y2 - 1): each channel k is normalised, n_k, from 0 on the dark flat (the left eighth) to 1 on the
// bright flat (the right eighth), so that an edge without fringes has the same n_k in every channel.
struct EdgeFringe {
    double fringe = 0.; // the largest max_k n_k - min_k n_k: the colour of the fringes, relative to the edge contrast
    double shiftR = 0., shiftB = 0.; // the mean edge position of R, and of B, minus that of G, in pixels
};

EdgeFringe
measureEdgeFringe(int w,
                  int y1,
                  int y2,
                  const std::function<double(int x, int y, int k)>& at)
{
    double lo[3] = { 0., 0., 0. }, hi[3] = { 0., 0., 0. };
    int n = 0;
    for (int y = y1; y < y2; ++y) {
        for (int x = 2; x < w / 8; ++x, ++n) {
            for (int k = 0; k < 3; ++k) {
                lo[k] += at(x, y, k);
                hi[k] += at(w - 1 - x, y, k);
            }
        }
    }
    EdgeFringe e;
    double pos[3] = { 0., 0., 0. };
    for (int y = y1; y < y2; ++y) {
        for (int x = 2; x < w - 2; ++x) {
            double nk[3];
            for (int k = 0; k < 3; ++k) {
                nk[k] = (at(x, y, k) - lo[k] / n) / ((hi[k] - lo[k]) / n);
                pos[k] += 1. - nk[k];
            }
            e.fringe = (std::max)(e.fringe, (std::max)({ nk[0], nk[1], nk[2] }) - (std::min)({ nk[0], nk[1], nk[2] }));
        }
    }
    e.shiftR = (pos[0] - pos[1]) / (y2 - y1);
    e.shiftB = (pos[2] - pos[1]) / (y2 - y1);

    return e;
}

// Renders file with ReadOIIO at the render scale 1/2 (an identity OCIO conversion) into r. False if it fails.
bool
renderHalf(OfxPlugin* p,
           const std::string& path,
           int w,
           int h,
           Reader* r)
{
    const std::string ocio = std::getenv("OCIO") ? std::getenv("OCIO") : "";
    const size_t slash = ocio.find_last_of("/\\");
    r->ocioConfig = ((slash == std::string::npos) ? std::string() : ocio.substr(0, slash + 1)) + "swap.ocio";
    r->ocioInput = "x1";
    r->ocioOutput = "x1";
    if (!r->create(p, path, 0)) { // (Opaque)
        check(false, "%s: create", path.c_str());

        return false;
    }
    const OfxStatus st = r->getRoD(0.5);
    check(ok(st) && (r->rod.x1 == 0) && (r->rod.y1 == 0) && (r->rod.x2 == w) && (r->rod.y2 == h), "%s, scale 1/2: RoD (%d,%d)-(%d,%d)", path.c_str(),
          r->rod.x1, r->rod.y1, r->rod.x2, r->rod.y2);
    if (!ok(st)) {
        return false;
    }
    r->setImage(r->rod, 0.5, false);
    const OfxStatus rst = r->render(r->rod, 0.5, false);
    check(ok(rst), "%s, scale 1/2: render = %d %s", path.c_str(), rst, gPersistentError.c_str());

    return ok(rst);
}

// The pixels of file (RGB float, top-down) read with OpenImageIO and ReadOIIO's default config, at MIP level `level`
// with the oiio:ReducedResolutions hint (level > 0), or with raw:half_size (halfSize), or level 0. Empty if there is no
// such level.
std::vector<float>
readRaw(const std::string& path,
        int level,
        bool halfSize,
        int* w,
        int* h)
{
    OIIO::ImageSpec config;
    setReadOIIODefaultConfig(&config, 0);
    if (halfSize) {
        config.attribute("raw:half_size", 1);
    }
    if (level > 0) {
        config.attribute("oiio:ReducedResolutions", 1);
    }
    std::vector<float> pixels;
    std::unique_ptr<OIIO::ImageInput> in(OIIO::ImageInput::open(path, &config));
    if (in && in->seek_subimage(0, level) && (in->spec().nchannels >= 3)) {
        *w = in->spec().width;
        *h = in->spec().height;
        pixels.resize((size_t)*w * *h * 3);
        if (!in->read_image(0, level, 0, 3, OIIO::TypeDesc::FLOAT, pixels.data())) {
            pixels.clear();
        }
    }
    if (in) {
        (void)in->geterror();
    }
    (void)OIIO::geterror();

    return pixels;
}

// RAW files at scale 1/2 (#647, #704). ReadOIIO reads the half-size image that LibRaw makes (MIP level 1 of Natron's
// OpenImageIO, with the oiio:ReducedResolutions hint) of Bayer and X-Trans CFA files, and level 0 of the others.
// - A CFA DNG of a neutral edge (dark to bright, 5 degrees from the vertical, so that it crosses the CFA cells at every
//   phase), blurred as by a lens (a Gaussian of 1 sensor pixel), with a 2x2 Bayer CFA (128x128), and with the 6x6
//   X-Trans CFA of the X-Pro1 (dng_writer.h; 512x512, the smallest that LibRaw demosaics at full resolution). LibRaw's
//   half-size image (raw:half_size) is either:
//   - a stock LibRaw's (0.22.3 src/preprocessing/raw2image.cpp:49-56 and copy_bayer(), src/demosaic/misc_demosaic.cpp
//     pre_interpolate()): each pixel is a 2x2 block with the block's own sensor pixels of each colour (in an X-Trans
//     block, the last one of its colour in row order, or either row's with OpenMP, a data race: the test runs with
//     OMP_NUM_THREADS=1; or the mean of the neighbour blocks), off the middle of the block, which the
//     colour matrix mixes into every channel: for Bayer, R and B at least 0.25 pixel apart at the edge (1.21
//     measured, fringes 1.02); for X-Trans, fringes of at least 1 of the edge contrast (1.88 measured); colour fringes
//     at scales below 1 (accepted: final renders are at scale 1). A NOTE says so;
//   - or one with the half-size centring patch of Natron's SDKs (#702), which interpolates the colours at the middle
//     of each block: R and B within 0.2 pixel of G (Bayer 0.102, X-Trans 0.046 measured), and fringes of at most 0.3
//     of the edge contrast for Bayer (0.23 measured), 0.5 for X-Trans (0.34 measured).
//   Anything between fails, and a stock LibRaw fails with $READER_WINDOW_REQUIRE_CENTRED=1 (linux-natron). The
//   raw:FilterPattern that OpenImageIO 3.1 or later reports must be the file's ("RGGB", or the 6 rows of the X-Trans
//   CFA), as ReadOIIO's check reads it. ReadOIIO at scale 1/2 is level 1 with the hint (Natron's OpenImageIO), else
//   level 0 halved, with fringes of at most 0.1 and R and B within 0.05 pixel of G (Bayer 0.016 and 0.009, X-Trans
//   0.002 and 0.001 measured; the log has them for level 0 halved in every case).
// - A LinearRaw DNG (no CFA), which LibRaw doesn't halve, so that OpenImageIO 3.2.3's half-size image of it is garbled
//   (#703): ReadOIIO at scale 1/2 is level 0 halved.
void
testRawHalfSizeFringes(OfxPlugin* p,
                       const std::string& dir)
{
    const std::string title = "ReadOIIO RAW half-size fringes";
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s (#647, #704) ====\n", title.c_str());
    const double slope = std::tan(5. * OFXS_PI / 180.);
    struct CfaCase {
        const char* name;
        const char* file;
        dng_writer::Layout layout;
        int size; // the width and height (LibRaw 0.22.3 demosaics X-Trans files of at least 512x512 only,
        // xtrans_demosaic.cpp:39)
        const char* filterPattern; // the raw:FilterPattern that OpenImageIO reports for the file
        double centredMaxFringe; // a centred LibRaw: fringes of at most that (and R and B within 0.2 pixel of G)
        bool stockByApart; // a stock LibRaw: R and B at least stockMin pixel apart (else fringes of at least stockMin)
        double stockMin;
    };
    const CfaCase cfaCases[] = {
        { "Bayer", "raw-edge.dng", dng_writer::Layout::eBayer, 128, "RGGB", 0.3, true, 0.25 },
        { "X-Trans", "raw-edge-xtrans.dng", dng_writer::Layout::eXTrans, 512, "GGRGGB GGBGGR BRGRBG GGBGGR GGRGGB RBGBRG", 0.5,
          false, 1. },
    };
    // $READER_WINDOW_REQUIRE_CENTRED=1 (linux-natron, whose SDK's LibRaw has the half-size centring patch): a stock
    // LibRaw fails
    const bool requireCentred = envIsOne("READER_WINDOW_REQUIRE_CENTRED");
    for (const CfaCase& c : cfaCases) {
        std::printf("  %s CFA\n", c.name);
        const int W = c.size, H = c.size, w = W / 2, h = H / 2;
        const std::string path = dir + "/" + c.file;
        // each sensor pixel: the mean over 8x8 points of the edge blurred by a Gaussian of 1 pixel, from 4000 to 24000
        const bool written = dng_writer::writeDNGImage(path, W, H, c.layout, [&](int x, int y, int) {
            double bright = 0.;
            for (int sy = 0; sy < 8; ++sy) {
                for (int sx = 0; sx < 8; ++sx) {
                    const double px = x + (sx + 0.5) / 8., py = y + (sy + 0.5) / 8.;
                    const double d = (px - (W / 2. + 0.3 + (py - H / 2.) * slope)) * std::cos(5. * OFXS_PI / 180.);
                    bright += 0.5 * (1. + std::erf(d / std::sqrt(2.)));
                }
            }
            return (unsigned)std::lround(4000. + 20000. * bright / 64.);
        });
        if (!written) {
            check(false, "write %s", path.c_str());

            continue;
        }
        {
            // the CFA that LibRaw and OpenImageIO read, as ReadOIIO's check (rawFileHasBayerOrXTransCfa()) reads it,
            // with an OpenImageIO 3.1 or later, whose raw:FilterPattern that check parses (3.2.3 rawinput.cpp:260-292
            // and :795-813; Natron's patch, which makes the RAW levels, is on 3.2.3). 3.1 sets the same strings with the
            // same code (3.1.17 rawinput.cpp:259-291 and :778-796, unchanged since 3.1.4). Older ones report something
            // else (OpenImageIO 2.5.19 of Ubuntu 26.04, libraw_filter_to_str(): "GMCY" for the Bayer file, "unknown"
            // for the X-Trans one), but they make no RAW level either, so the check is not reached there: a NOTE gives
            // the pattern.
            OIIO::ImageSpec config;
            config.attribute("raw:Demosaic", "none");
            std::unique_ptr<OIIO::ImageInput> in(OIIO::ImageInput::open(path, &config));
            const std::string pattern = in ? std::string(in->spec().get_string_attribute("raw:FilterPattern")) : std::string();
#if OIIO_VERSION >= OIIO_MAKE_VERSION(3, 1, 0)
            check(pattern == c.filterPattern, "%s: raw:FilterPattern \"%s\" (expected \"%s\")", c.name, pattern.c_str(), c.filterPattern);
#else
            std::printf("  NOTE: %s: raw:FilterPattern \"%s\" (OpenImageIO %s, before 3.1: not checked)\n", c.name, pattern.c_str(),
                        OIIO_VERSION_STRING);
#endif
            (void)OIIO::geterror();
        }
        int hw = 0, hh = 0;
        const std::vector<float> half = readRaw(path, 0, true, &hw, &hh);
        check(!half.empty() && (hw == w) && (hh == h), "%s: read the half-size image (raw:half_size), %dx%d", c.name, hw, hh);
        if (half.empty() || (hw != w) || (hh != h)) {
            continue;
        }
        const EdgeFringe e = measureEdgeFringe(w, h / 4, 3 * h / 4, [&](int x, int y, int k) { return (double)half[((size_t)y * w + x) * 3 + k]; });
        const double apart = std::fabs(e.shiftR - e.shiftB);
        const bool centred = (std::fabs(e.shiftR) < 0.2) && (std::fabs(e.shiftB) < 0.2) && (e.fringe <= c.centredMaxFringe);
        std::printf("  LibRaw's half-size image: fringe %.3f, R %+.3f and B %+.3f pixel from G\n", e.fringe, e.shiftR, e.shiftB);
        {
            // (for the log: level 0, halved)
            int fw = 0, fh = 0;
            const std::vector<float> full = readRaw(path, 0, false, &fw, &fh);
            if (!full.empty() && (fw == W) && (fh == H)) {
                const EdgeFringe f = measureEdgeFringe(w, h / 4, 3 * h / 4, [&](int x, int y, int k) {
                    const auto at = [&](int xx, int yy) { return (double)full[((size_t)yy * W + xx) * 3 + k]; };

                    return (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) / 4.;
                });
                std::printf("  full resolution, halved: fringe %.3f, R %+.3f and B %+.3f pixel from G\n", f.fringe, f.shiftR, f.shiftB);
            }
        }
        const double stockValue = c.stockByApart ? apart : e.fringe;
        const char* const stockWhat = c.stockByApart ? "R and B apart by" : "fringes of";
        if (centred) {
            std::printf("  NOTE: LibRaw centres the colours of its %s half-size image (the half-size centring patch)\n", c.name);
        } else if (stockValue >= c.stockMin) {
            std::printf("  NOTE: stock LibRaw: the colours of its %s half-size image are off the middle of the 2x2 blocks (a "
                        "known defect, %s %.3f, at least %.2f): colour fringes at scales below 1\n",
                        c.name, stockWhat, stockValue, c.stockMin);
            if (requireCentred) {
                check(false, "%s: LibRaw's half-size image is centred ($READER_WINDOW_REQUIRE_CENTRED=1)", c.name);
            }
        } else {
            check(false,
                  "%s: LibRaw's half-size image is neither stock (%s %.3f, at least %.2f) nor centred (R and B less than 0.2 "
                  "pixel from G, fringes of at most %.2f)",
                  c.name, stockWhat, stockValue, c.stockMin, c.centredMaxFringe);
        }
        // ReadOIIO at scale 1/2: level 1 with the hint (Natron's OpenImageIO), else level 0 halved
        int lw = 0, lh = 0;
        const std::vector<float> level1 = readRaw(path, 1, false, &lw, &lh);
        if (level1.empty()) {
            std::printf("  NOTE: this OpenImageIO decodes no reduced resolution of RAW files\n");
            if (envIsOne("READER_WINDOW_REQUIRE_REDUCED")) {
                check(false, "%s: the RAW half-size level decoded ($READER_WINDOW_REQUIRE_REDUCED=1)", c.name);
            }
        } else {
            double maxDiff = 0.;
            for (size_t i = 0; i < level1.size(); ++i) {
                maxDiff = (std::max)(maxDiff, (double)std::fabs(level1[i] - half[i]));
            }
            check((lw == w) && (lh == h) && (maxDiff == 0.), "%s: level 1 with the oiio:ReducedResolutions hint is LibRaw's half-size image (max difference %g)",
                  c.name, maxDiff);
        }
        Reader r;
        if (!renderHalf(p, path, w, h, &r)) {
            continue;
        }
        if (!level1.empty()) {
            double maxDiff = 0.;
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    for (int k = 0; k < 3; ++k) {
                        // (OFX's y is bottom-up)
                        maxDiff = (std::max)(maxDiff, std::fabs((double)r.pixel(x, h - 1 - y)[k] - level1[((size_t)y * w + x) * 3 + k]));
                    }
                }
            }
            check(maxDiff <= 1e-6, "%s: ReadOIIO at scale 1/2 is level 1 (max difference %g)", c.name, maxDiff);
        } else {
            const EdgeFringe f = measureEdgeFringe(w, h / 4, 3 * h / 4, [&](int x, int y, int k) { return (double)r.pixel(x, y)[k]; });
            check((f.fringe <= 0.1) && (std::fabs(f.shiftR) <= 0.05) && (std::fabs(f.shiftB) <= 0.05),
                  "%s: ReadOIIO at scale 1/2 (level 0, halved): fringe %.3f (at most 0.1), R %+.3f and B %+.3f pixel from G (at most 0.05)",
                  c.name, f.fringe, f.shiftR, f.shiftB);
        }
    }
    // a LinearRaw DNG: level 0 halved (#703)
    const int W = 128, H = 128, w = W / 2, h = H / 2;
    const std::string linearPath = dir + "/raw-linear.dng";
    if (!dng_writer::writeDNGImage(linearPath, W, H, dng_writer::Layout::eLinearRaw, [](int x, int y, int c) { return (unsigned)(2000 + 150 * x + 100 * y + 3000 * c); })) {
        check(false, "write %s", linearPath.c_str());

        return;
    }
    int fw = 0, fh = 0;
    const std::vector<float> full = readRaw(linearPath, 0, false, &fw, &fh);
    check(!full.empty() && (fw == W) && (fh == H), "LinearRaw DNG: read level 0, %dx%d", fw, fh);
    Reader r;
    if (full.empty() || !renderHalf(p, linearPath, w, h, &r)) {
        return;
    }
    double maxDiff = 0.;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            for (int k = 0; k < 3; ++k) {
                const auto at = [&](int xx, int yy) { return (double)full[((size_t)yy * W + xx) * 3 + k]; };
                const double box = (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) / 4.;
                maxDiff = (std::max)(maxDiff, std::fabs((double)r.pixel(x, h - 1 - y)[k] - box));
            }
        }
    }
    check(maxDiff <= 1e-5, "LinearRaw DNG (no CFA), scale 1/2: level 0 halved, not its half-size image (#703; max difference %g)", maxDiff);
}
#endif // OFX_IO_USING_LIBRAW

#ifdef HAVE_OPENEXR
// ReadOIIO, a 2-part tiled OpenEXR file (#73), in a Natron-like host: a level is read only if every part that ReadOIIO
// reads has it (ReadOIIOPlugin::getFrameBoundsAndMipmapLevel()), and the part of the Output Layer is read at that level, through
// its index in the file. Both parts MIP-mapped: at the render scale 1/2^L, the pixels of level L of the part (levels 1
// to 3 of 64x48); part 1 without levels: level 0 of either part, halved L times. Each part and level has its own
// pixels (100 * part + 10 * level more than level 0's), so the output shows which was read.
void
testMultiPartMipLevels(OfxPlugin* p,
                       const std::string& dir)
{
    const std::string title = "ReadOIIO 2-part MIP-mapped EXR";
    if (!selected(title)) {
        return;
    }
    std::printf("==== %s (#73) ====\n", title.c_str());
    const int W = 64, H = 48;
    const char* const partNames[2] = { "rgba", "aov" };
    const char* const channelNames[2][3] = { { "R", "G", "B" }, { "aov.R", "aov.G", "aov.B" } };
    const auto value = [](int part, int level, int i, int j, int c) { return floatValue(i, j, c) + 10.f * level + 100.f * part; };
    for (const bool bothMip : { true, false }) {
        const std::string path = dir + (bothMip ? "/multipart-mip.exr" : "/multipart-mip-part0.exr");
        try {
            Imf::Header headers[2];
            for (int part = 0; part < 2; ++part) {
                headers[part] = Imf::Header(W, H);
                headers[part].setName(partNames[part]);
                headers[part].setType(Imf::TILEDIMAGE);
                const bool mip = (part == 0) || bothMip;
                headers[part].setTileDescription(Imf::TileDescription(16, 16, mip ? Imf::MIPMAP_LEVELS : Imf::ONE_LEVEL, Imf::ROUND_DOWN));
                for (const char* name : channelNames[part]) {
                    headers[part].channels().insert(name, Imf::Channel(Imf::FLOAT));
                }
            }
            Imf::MultiPartOutputFile file(path.c_str(), headers, 2);
            for (int part = 0; part < 2; ++part) {
                Imf::TiledOutputPart out(file, part);
                for (int level = 0; level < out.numLevels(); ++level) {
                    const int w = out.levelWidth(level), h = out.levelHeight(level);
                    std::vector<float> pixels((size_t)w * h * 3);
                    for (int j = 0; j < h; ++j) {
                        for (int i = 0; i < w; ++i) {
                            for (int c = 0; c < 3; ++c) {
                                pixels[((size_t)j * w + i) * 3 + c] = value(part, level, i, j, c);
                            }
                        }
                    }
                    Imf::FrameBuffer fb;
                    for (int c = 0; c < 3; ++c) {
                        fb.insert(channelNames[part][c], Imf::Slice(Imf::FLOAT, (char*)(pixels.data() + c), 3 * sizeof(float), (size_t)w * 3 * sizeof(float)));
                    }
                    out.setFrameBuffer(fb);
                    out.writeTiles(0, out.numXTiles(level) - 1, 0, out.numYTiles(level) - 1, level);
                }
            }
        } catch (const std::exception& e) {
            check(false, "write %s: %s", path.c_str(), e.what());

            continue;
        }
        const OfxRectI data = { 0, 0, W, H };
        for (int part = 0; part < 2; ++part) {
            for (int L = 0; L <= 3; ++L) {
                const int pot = 1 << L;
                const int m = bothMip ? L : 0; // (64x48: levels 1 to 3 are exact)
                const OfxRectI dataM = OFX::Coords::downscalePowerOfTwoSmallestEnclosing(data, (unsigned int)m);
                OfxRectI b;
                std::vector<double> v;
                mipReference(dataM, dataM, L - m, 3, [&](int i, int j, int k) { return (double)value(part, m, i, j, k); }, &b, &v);
                Reader r;
                if (!r.create(p, path, 0, part ? "aov.RGB" : "")) {
                    check(false, "%s: create", path.c_str());

                    continue;
                }
                const double scale = 1. / pot;
                const OfxStatus st = r.getRoD(scale);
                check(ok(st) && (r.rod.x1 == b.x1) && (r.rod.y1 == b.y1) && (r.rod.x2 == b.x2) && (r.rod.y2 == b.y2),
                      "%s, part %d, scale 1/%d: RoD (%d,%d)-(%d,%d), expected (%d,%d)-(%d,%d)", bothMip ? "both parts MIP-mapped" : "part 0 MIP-mapped", part,
                      pot, r.rod.x1, r.rod.y1, r.rod.x2, r.rod.y2, b.x1, b.y1, b.x2, b.y2);
                if (!ok(st)) {
                    continue;
                }
                r.setImage(r.rod, scale, true);
                gPersistentError.clear();
                const OfxStatus rst = r.render(r.rod, scale, false);
                const int bad = ok(rst) ? compareMip(r, r.rod, b, v) : -1;
                check(ok(rst) && (bad == 0), "%s, part %d, scale 1/%d: render = %d%s%s, the pixels of the part's level %d%s (%d wrong)",
                      bothMip ? "both parts MIP-mapped" : "part 0 MIP-mapped", part, pot, rst, gPersistentError.empty() ? "" : ", error: ",
                      gPersistentError.c_str(), m, (m < L) ? ", halved" : "", bad);
            }
        }
    }
}
#endif // HAVE_OPENEXR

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
    // $READER_WINDOW_MULTIPLANE=1: a Natron-like host (dynamic choices, multiple planes), for the 2-part EXR test only
    const bool multiPlane = envIsOne("READER_WINDOW_MULTIPLANE");
    if (multiPlane) {
        setMultiPlanarHost();
    }
    // $READER_WINDOW_RAW_FRINGES=1: the RAW half-size fringe test only (test-reader-window-raw-fringes)
    const bool rawFringes = envIsOne("READER_WINDOW_RAW_FRINGES");
    std::vector<const char*> ids = { "fr.inria.openfx.ReadOIIO", "fr.inria.openfx.ReadPFM" };
#ifdef HAVE_PNG
    ids.push_back("fr.inria.openfx.ReadPNG");
#endif
    std::vector<Effect> descs(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        OfxPlugin* p = findPlugin(ids[i]);
        if (!p) {
            std::printf("FAIL: %s not found\n", ids[i]);

            return 1;
        }
        p->setHost(&gOfxHost);
        if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr)) || !ok(p->mainEntry(kOfxActionDescribe, EH(descs[i]), nullptr, nullptr))) {
            std::printf("FAIL: %s load/describe\n", ids[i]);

            return 1;
        }
    }
    OfxPlugin* oiio = findPlugin("fr.inria.openfx.ReadOIIO");
    OfxPlugin* pfm = findPlugin("fr.inria.openfx.ReadPFM");
    if (rawFringes) {
#ifdef OFX_IO_USING_LIBRAW
        testRawHalfSizeFringes(oiio, dir);
#else
        std::printf("SKIP: the RAW half-size fringe test (#647): ReadOIIO is built without LibRaw\n");
#endif
        for (size_t i = 0; i < ids.size(); ++i) {
            findPlugin(ids[i])->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
        std::printf("%s (%d failure%s)\n", gFailures ? "FAIL" : "PASS", gFailures, gFailures == 1 ? "" : "s");

        return gFailures ? 1 : 0;
    }
    if (multiPlane) {
        testMultiPart(oiio, dir);
#ifdef HAVE_OPENEXR
        testMultiPartMipLevels(oiio, dir);
#else
        std::printf("SKIP: the 2-part MIP-mapped EXR test (#73): built without OpenEXR\n");
#endif
        for (size_t i = 0; i < ids.size(); ++i) {
            findPlugin(ids[i])->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        }
        std::printf("%s (%d failure%s)\n", gFailures ? "FAIL" : "PASS", gFailures, gFailures == 1 ? "" : "s");

        return gFailures ? 1 : 0;
    }

    // (odd sizes: the windows at scale 1/2 are rounded)
    const File tiffRGB = { "fr.inria.openfx.ReadOIIO", eTIFF, 61, 47, 3, 0, 0, 0, 0 };
    const File tiffRGBA = { "fr.inria.openfx.ReadOIIO", eTIFF, 61, 47, 4, 0, 0, 0, 0 };
    const File exr = { "fr.inria.openfx.ReadOIIO", eEXR, 80, 60, 4, 7, 5, 51, 41 };
    const File exrTiled = { "fr.inria.openfx.ReadOIIO", eEXRTiled, 80, 60, 3, 9, 6, 53, 39 };
    const File pfmRGB = { "fr.inria.openfx.ReadPFM", ePFM, 61, 47, 3, 0, 0, 0, 0 };
    // testFileAndScales(): also at render scales that are not a power of two, or not the same in x and y (#194)
    testFileAndScales(oiio, dir, "rgb", tiffRGB);
    testFile(oiio, dir, "rgba", tiffRGBA);
    testFileAndScales(oiio, dir, "datawindow", exr);
    testFileAndScales(oiio, dir, "datawindow-tiled", exrTiled);
    // a tiled data window that ends near INT_MAX (#466)
    testTiledNearIntMax(oiio, dir);
    // data windows that end past INT_MAX (#485)
    testWindowIntLimits(oiio, dir);
    // the display window params, for the formats that have one (#335)
    testDisplayWindowParams(oiio, dir, tiffRGB, exr);
    // grey (R = G = B: the duplicated channels), and a data window with a negative origin that extends past the
    // display window (overscan)
    const File tiffGrey = { "fr.inria.openfx.ReadOIIO", eTIFF, 61, 47, 1, 0, 0, 0, 0 };
    const File exrOverscan = { "fr.inria.openfx.ReadOIIO", eEXR, 80, 60, 4, -6, -4, 95, 70 };
    testFile(oiio, dir, "grey", tiffGrey);
    testFile(oiio, dir, "overscan", exrOverscan);
    testFileAndScales(pfm, dir, "rgb", pfmRGB);
    // a grey PFM ("Pf"), read as RGBA
    const File pfmGrey = { "fr.inria.openfx.ReadPFM", ePFM, 61, 47, 1, 0, 0, 0, 0 };
    testFile(pfm, dir, "grey", pfmGrey);
    // RGB and grey files: alpha 1 with any filePremult, also with an OCIO conversion (#234)
    testRGBAlpha(pfm, dir, "rgb", pfmRGB);
    testRGBAlpha(pfm, dir, "grey", pfmGrey);
    testRGBAlpha(oiio, dir, "rgb", tiffRGB);
    testRGBAlpha(oiio, dir, "grey", tiffGrey);
    testGivenComponents(oiio, dir, "rgba", tiffRGBA);
    // into an Alpha output (#694)
    testAlphaOutput(oiio, dir, "rgb", tiffRGB);
    testAlphaOutput(oiio, dir, "rgba", tiffRGBA);
    testAlphaOutput(oiio, dir, "grey", tiffGrey);
    testAlphaOutput(pfm, dir, "rgb", pfmRGB, /*alphaOption=*/2); // (RGBA, RGB, Alpha)
    testAlphaOutput(pfm, dir, "grey", pfmGrey);
    // a grey file is RGB in ReadPFM, ReadOIIO and ReadPNG (#740)
    testGuessedComponents(pfm, dir, "grey", pfmGrey, kOfxImageComponentRGB);
    testGuessedComponents(oiio, dir, "grey", tiffGrey, kOfxImageComponentRGB);
#ifdef HAVE_PNG
    OfxPlugin* png = findPlugin("fr.inria.openfx.ReadPNG");
    const File pngRGB = { "fr.inria.openfx.ReadPNG", ePNG, 61, 47, 3, 0, 0, 0, 0 };
    const File pngRGBA = { "fr.inria.openfx.ReadPNG", ePNG, 61, 47, 4, 0, 0, 0, 0 };
    testFile(png, dir, "rgb", pngRGB);
    testRGBAlpha(png, dir, "rgb", pngRGB);
    testGivenComponents(png, dir, "rgba", pngRGBA);
    testAlphaOutput(png, dir, "rgb", pngRGB);
    testAlphaOutput(png, dir, "rgba", pngRGBA);
    testFileAndScales(png, dir, "rgba", pngRGBA);
    // read row by row, only down to the window, unless interlaced (read whole)
    const File pngGrey16 = { "fr.inria.openfx.ReadPNG", ePNG, 61, 47, 1, 0, 0, 0, 0, 16 };
    const File pngRGBA16 = { "fr.inria.openfx.ReadPNG", ePNG, 61, 47, 4, 0, 0, 0, 0, 16 };
    const File pngInterlaced = { "fr.inria.openfx.ReadPNG", ePNG, 61, 47, 3, 0, 0, 0, 0, 8, true };
    const File pngInterlaced16 = { "fr.inria.openfx.ReadPNG", ePNG, 61, 47, 4, 0, 0, 0, 0, 16, true };
    testFile(png, dir, "grey16", pngGrey16);
    testGuessedComponents(png, dir, "grey16", pngGrey16, kOfxImageComponentRGB);
    testFile(png, dir, "rgba16", pngRGBA16);
    testFile(png, dir, "interlaced", pngInterlaced);
    testFile(png, dir, "interlaced16", pngInterlaced16);
    // offsets near the limits of an int, at scales 1/2 and 1/4 (#371)
    testLargeOffsets(png, dir, pngRGBA);
#endif

    // multi-resolution files, at scales 1/2, 1/4 and 1/8: their MIP levels, where they can be used (#73)
    testMultiResolution(oiio, dir);
    // the reduced resolutions that the JPEG, JPEG 2000 and RAW decoders make, and DDS levels, as MIP levels (#73)
    testReducedResolutions(oiio, dir);

    // files rewritten: smaller, then larger
    const File tiffSmall = { "fr.inria.openfx.ReadOIIO", eTIFF, 23, 19, 3, 0, 0, 0, 0 };
    const File tiffLarge = { "fr.inria.openfx.ReadOIIO", eTIFF, 97, 71, 3, 0, 0, 0, 0 };
    testRewrite(oiio, dir, "rewrite-smaller", tiffRGB, tiffSmall);
    testRewrite(oiio, dir, "rewrite-larger", tiffRGB, tiffLarge);
    const File exrSmall = { "fr.inria.openfx.ReadOIIO", eEXR, 80, 60, 4, 20, 15, 11, 9 };
    testRewrite(oiio, dir, "rewrite-datawindow", exr, exrSmall);
    // RGB (Opaque): alpha = 1 in the black border of the data window, which is in the RoD
    const File exrTiledSmall = { "fr.inria.openfx.ReadOIIO", eEXRTiled, 80, 60, 3, 20, 15, 11, 9 };
    testRewrite(oiio, dir, "rewrite-datawindow-rgb", exrTiled, exrTiledSmall);
    const File pfmSmall = { "fr.inria.openfx.ReadPFM", ePFM, 23, 19, 3, 0, 0, 0, 0 };
    const File pfmLarge = { "fr.inria.openfx.ReadPFM", ePFM, 97, 71, 3, 0, 0, 0, 0 };
    testRewrite(pfm, dir, "rewrite-smaller", pfmRGB, pfmSmall);
    testRewrite(pfm, dir, "rewrite-larger", pfmRGB, pfmLarge);
#ifdef HAVE_PNG
    const File pngSmall = { "fr.inria.openfx.ReadPNG", ePNG, 23, 19, 3, 0, 0, 0, 0 };
    const File pngLarge = { "fr.inria.openfx.ReadPNG", ePNG, 97, 71, 3, 0, 0, 0, 0 };
    testRewrite(png, dir, "rewrite-smaller", pngRGB, pngSmall);
    testRewrite(png, dir, "rewrite-larger", pngRGB, pngLarge);
    const File pngInterlacedSmall = { "fr.inria.openfx.ReadPNG", ePNG, 23, 19, 3, 0, 0, 0, 0, 8, true };
    testRewrite(png, dir, "rewrite-interlaced-smaller", pngInterlaced, pngInterlacedSmall);
#endif
    testConcurrentRewrite(oiio, dir, "concurrent", tiffSmall, tiffLarge);
    testConcurrentRewrite(pfm, dir, "concurrent", pfmSmall, pfmLarge);
    testConcurrentRewrite(oiio, dir, "concurrent-in-place", tiffSmall, tiffLarge, true);

    for (size_t i = 0; i < ids.size(); ++i) {
        findPlugin(ids[i])->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
    std::printf("%s (%d failure%s)\n", gFailures ? "FAIL" : "PASS", gFailures, gFailures == 1 ? "" : "s");

    return gFailures ? 1 : 0;
}
