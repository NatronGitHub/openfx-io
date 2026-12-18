/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2023 The Natron Developers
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

// The configure-time check of OpenImageIO's .jph output (cmake/IOCheckOIIOJphOutput.cmake): WriteOIIO offers .jph
// only if this program, linked with the OpenImageIO of the build, exits with status 0. It writes and reads files in
// the directory given as its argument, through OpenImageIO's public API only (black-box), the way WriteOIIO writes
// .jph files (RGBA with associated alpha, uint8, uint16 or float, no compression or WriteOIIO's htj2k256 and
// htj2k32), and checks for the bugs of OpenImageIO 3.2.3 listed in openfx-io #733 (and #732). It prints
// "RUN <check>" before each check, then "FAIL <check>: <why>" or "OK <check>", and "RESULT PASS" or "RESULT FAIL" at
// the end: after an abort or a crash, the last RUN line names the check.
//
// Not checked: #733 point 8 (OpenJPH's message is lost, the error only says "ojph error": a worse message, not a
// wrong file), and what WriteOIIO's .jph output does not use: 64-bit components, upper-case extensions, and the
// OpenJPEG writer (.jp2, .j2k).

#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imageio.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace {

using OIIO::ImageInput;
using OIIO::ImageOutput;
using OIIO::ImageSpec;
using OIIO::TypeDesc;

constexpr int kW = 37, kH = 23; // odd sizes: partial code blocks and tiles
constexpr int kNC = 4; // RGBA, WriteOIIO's default output
constexpr int kTile = 16; // the tile size of the tiled checks
using Bytes = std::vector<unsigned char>;

bool
fail(const char* check, const std::string& why)
{
    std::printf("FAIL %s: %s\n", check, why.c_str());
    return false;
}

bool
pass(const char* check, const char* note = nullptr)
{
    if (note) {
        std::printf("OK %s (%s)\n", check, note);
    } else {
        std::printf("OK %s\n", check);
    }
    return true;
}

// the test image, as uint8: opaque alpha, so that the colour survives the writer's un-association of the alpha
// exactly; uint8 values written to a 16-bit or float file read back exactly as uint8
Bytes
pattern()
{
    Bytes px(static_cast<size_t>(kW) * kH * kNC);
    for (size_t i = 0; i < px.size(); ++i) {
        px[i] = (i % kNC == kNC - 1) ? 255 : static_cast<unsigned char>((i * 7 + i / (kW * kNC) * 13) & 0xff);
    }
    return px;
}

// the spec of the test image; format: that of the file
ImageSpec
makeSpec(TypeDesc format = TypeDesc::UINT8, const char* compression = nullptr, bool tiled = false)
{
    ImageSpec spec(kW, kH, kNC, format);
    spec.alpha_channel = kNC - 1;
    if (format == TypeDesc::FLOAT) {
        spec.attribute("oiio:BitsPerSample", 32); // as WriteOIIO sets it for Bit Depth 32f
    }
    if (compression) {
        spec.attribute("compression", compression);
    }
    if (tiled) {
        spec.tile_width = spec.tile_height = kTile;
    }
    return spec;
}

// the bytes of a file, or nothing if it can't be opened
std::optional<Bytes>
readFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return std::nullopt;
    }
    return Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

uint32_t
be32(const unsigned char* p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

// #733 point 3: a JPH file starts with the JPEG 2000 signature box, then a File Type box (ISO/IEC 15444-1 Annex I,
// I.5.1 and I.5.2, which ISO/IEC 15444-15 uses for the JPH file format: LBox, TBox "ftyp", BR, MinV, CL[n], so LBox
// is 16 + 4n with n >= 1) whose brand BR is "jph " (ISO/IEC 15444-15). OpenImageIO 3.2.3 wrote the bare codestream
// (FF 4F FF 51).
bool
checkJphBoxes(const char* check, const std::optional<Bytes>& file)
{
    static const unsigned char sig[12] = { 0, 0, 0, 12, 'j', 'P', ' ', ' ', 0x0d, 0x0a, 0x87, 0x0a };
    if (!file) {
        return fail(check, "the file was not written");
    }
    const Bytes& b = *file;
    if (b.empty()) {
        return fail(check, "the file is empty");
    }
    if (b.size() < 32 || std::memcmp(b.data(), sig, 12) != 0) {
        return fail(check, "no JPEG 2000 signature box (not a JPH file)");
    }
    const uint32_t lbox = be32(b.data() + 12);
    if (std::memcmp(b.data() + 16, "ftyp", 4) != 0 || lbox < 20 || (lbox - 16) % 4 != 0 || 12 + static_cast<size_t>(lbox) > b.size()) {
        return fail(check, "no valid File Type box after the signature box");
    }
    if (std::memcmp(b.data() + 20, "jph ", 4) != 0) {
        return fail(check, "the File Type box's brand is not \"jph \"");
    }
    return true;
}

// #733 points 2-3: the file is a JPH file, and reads back with its size, channels and pixels (the HTJ2K coding of
// OpenImageIO is reversible by default)
bool
checkReadBack(const char* check, const std::string& path)
{
    if (!checkJphBoxes(check, readFile(path))) {
        return false;
    }
    auto in = ImageInput::open(path);
    if (!in) {
        return fail(check, "ImageInput::open(): " + OIIO::geterror());
    }
    const ImageSpec& spec = in->spec();
    if (spec.width != kW || spec.height != kH || spec.nchannels != kNC) {
        return fail(check, "read back as " + std::to_string(spec.width) + "x" + std::to_string(spec.height) + ", " + std::to_string(spec.nchannels) + " channels");
    }
    Bytes px(static_cast<size_t>(kW) * kH * kNC);
    if (!in->read_image(0, 0, 0, kNC, TypeDesc::UINT8, px.data())) {
        return fail(check, "read_image(): " + in->geterror());
    }
    if (px != pattern()) {
        return fail(check, "the pixels read back differ from those written");
    }
    return true;
}

// #733 points 1-2, 4-5: the image is written without an error; true if every call succeeded
bool
writeJph(const char* check, const std::string& path, const ImageSpec& spec, OIIO::Filesystem::IOProxy* proxy = nullptr) // (nullptr: by name)
{
    auto out = ImageOutput::create(path);
    if (!out) {
        return fail(check, "ImageOutput::create(): " + OIIO::geterror());
    }
    if (proxy && !out->set_ioproxy(proxy)) {
        return fail(check, "set_ioproxy() failed");
    }
    const Bytes px = pattern();
    if (!out->open(path, spec) || !out->write_image(TypeDesc::UINT8, px.data()) || !out->close()) {
        return fail(check, "the write failed: " + out->geterror());
    }
    if (out->has_error()) {
        return fail(check, "an error after a successful write: " + out->geterror());
    }
    return true;
}

std::string
pathOf(const char* check, const std::string& dir)
{
    const std::string path = dir + "/" + check + ".jph";
    std::remove(path.c_str());
    return path;
}

bool
writeRead(const char* check, const std::string& dir, const ImageSpec& spec)
{
    const std::string path = pathOf(check, dir);
    return writeJph(check, path, spec) && checkReadBack(check, path) && pass(check);
}

// #733 points 1-3: .jph without a compression was handed to OpenJPEG, which can't write it, and the failure was
// silent (an empty file)
bool
checkRGBA(const char* check, const std::string& dir)
{
    return writeRead(check, dir, makeSpec());
}

// #733 point 3: with WriteOIIO's htj2k256 or htj2k32 compression, a raw codestream
bool
checkHTJ2K256(const char* check, const std::string& dir)
{
    return writeRead(check, dir, makeSpec(TypeDesc::UINT8, "htj2k256"));
}

bool
checkHTJ2K32(const char* check, const std::string& dir)
{
    return writeRead(check, dir, makeSpec(TypeDesc::UINT8, "htj2k32"));
}

// #733 point 4: a greyscale HTJ2K image asked OpenJPH for a colour transform, which threw (an abort): with htj2k256,
// so that the OpenJPH path is taken even where .jph alone is not routed to it; run last, so that an abort does not
// hide the other checks
bool
checkGrey(const char* check, const std::string& dir)
{
    const std::string path = pathOf(check, dir);
    auto out = ImageOutput::create(path);
    if (!out) {
        return fail(check, "ImageOutput::create(): " + OIIO::geterror());
    }
    const Bytes px(static_cast<size_t>(kW) * kH, 0x5a);
    ImageSpec spec(kW, kH, 1, TypeDesc::UINT8);
    spec.attribute("compression", "htj2k256");
    if (!out->open(path, spec) || !out->write_image(TypeDesc::UINT8, px.data()) || !out->close()) {
        return fail(check, "the write failed: " + out->geterror());
    }
    out.reset();
    if (!checkJphBoxes(check, readFile(path))) {
        return false;
    }
    auto in = ImageInput::open(path);
    Bytes got(px.size());
    if (!in || in->spec().nchannels != 1 || !in->read_image(0, 0, 0, 1, TypeDesc::UINT8, got.data()) || got != px) {
        return fail(check, "the greyscale file does not read back with its pixels");
    }
    return pass(check);
}

// WriteOIIO's Bit Depth 16
bool
checkUInt16(const char* check, const std::string& dir)
{
    return writeRead(check, dir, makeSpec(TypeDesc::UINT16));
}

// WriteOIIO's Bit Depth 32f: float data declared 32-bit components holding 16-bit data, which read back wrong (found
// with the patch of openfx-io #733)
bool
checkFloat(const char* check, const std::string& dir)
{
    return writeRead(check, dir, makeSpec(TypeDesc::FLOAT));
}

// #733 point 6: the HTJ2K writer reopened the file by name, bypassing the caller's IOProxy (WriteOIIO writes through
// one when the writer supports it)
bool
checkIOProxy(const char* check, const std::string& dir)
{
    const std::string path = pathOf(check, dir);
    auto out = ImageOutput::create(path);
    if (!out) {
        return fail(check, "ImageOutput::create(): " + OIIO::geterror());
    }
    if (!out->supports("ioproxy")) {
        return pass(check, "the writer does not support IOProxy");
    }
    out.reset();
    Bytes bytes;
    OIIO::Filesystem::IOVecOutput proxy(bytes);
    if (!writeJph(check, path, makeSpec(), &proxy)) {
        return false;
    }
    if (readFile(path)) {
        return fail(check, "the writer wrote to the file name, not to the IOProxy");
    }
    // the proxy's bytes must be a JPH file that reads back
    const std::string copy = dir + "/" + check + "-copy.jph";
    {
        std::ofstream f(copy, std::ios::binary);
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!f.flush()) {
            return fail(check, "can't write " + copy);
        }
    }
    return checkReadBack(check, copy) && pass(check);
}

// The checks below (but checkOpenJPHError) only require that nothing crashes, aborts or throws: a false return or an
// error message are both fine.

// #733 point 7: a scan line written after the last one, once the image is saved, crashed
bool
checkScanlineAfterImage(const char* check, const std::string& dir)
{
    const std::string path = pathOf(check, dir);
    auto out = ImageOutput::create(path);
    if (!out) {
        return fail(check, "ImageOutput::create(): " + OIIO::geterror());
    }
    const Bytes px = pattern();
    if (!out->open(path, makeSpec()) || !out->write_image(TypeDesc::UINT8, px.data())) {
        return fail(check, "the write failed: " + out->geterror());
    }
    const bool again = out->write_scanline(kH - 1, 0, TypeDesc::UINT8, px.data() + static_cast<size_t>(kH - 1) * kW * kNC);
    (void)out->geterror();
    (void)out->close();
    (void)out->geterror();
    return pass(check, again ? "write_scanline() returned true" : "write_scanline() returned false");
}

// #733 point 9: a tile written after close() wrote into the freed tile buffer (WriteOIIO writes JPEG 2000 by scan
// lines, so only the crash matters)
bool
checkTiles(const char* check, const std::string& dir)
{
    const std::string path = pathOf(check, dir);
    auto out = ImageOutput::create(path);
    if (!out) {
        return fail(check, "ImageOutput::create(): " + OIIO::geterror());
    }
    if (!out->supports("tiles")) {
        return pass(check, "the writer does not write tiles");
    }
    const Bytes px = pattern();
    if (!out->open(path, makeSpec(TypeDesc::UINT8, nullptr, true)) || !out->write_image(TypeDesc::UINT8, px.data()) || !out->close()) {
        return fail(check, "the tiled write failed: " + out->geterror());
    }
    const Bytes tile(static_cast<size_t>(kTile) * kTile * kNC, 0x80);
    const bool again = out->write_tile(0, 0, 0, TypeDesc::UINT8, tile.data());
    (void)out->geterror();
    return pass(check, again ? "write_tile() after close() returned true" : "write_tile() after close() returned false");
}

// an invalid code block size, on the OpenJPH path (htj2k256), so that OpenJPH itself rejects it
ImageSpec
invalidSpec(bool tiled)
{
    ImageSpec spec = makeSpec(TypeDesc::UINT8, "htj2k256", tiled);
    spec.attribute("jph:block_size", "3,3");
    return spec;
}

// #733 point 5: an OpenJPH error was thrown through OpenImageIO (an uncaught exception aborts the program); it must be
// reported instead: a call returns false, with an error message
bool
checkOpenJPHError(const char* check, const std::string& dir)
{
    const std::string path = pathOf(check, dir);
    auto out = ImageOutput::create(path);
    if (!out) {
        return fail(check, "ImageOutput::create(): " + OIIO::geterror());
    }
    const Bytes px = pattern();
    bool ok = out->open(path, invalidSpec(false)) && out->write_image(TypeDesc::UINT8, px.data());
    ok = out->close() && ok;
    if (ok) {
        return fail(check, "a write with an invalid jph:block_size succeeded");
    }
    if (out->geterror().empty()) {
        return fail(check, "the failed write left no error message");
    }
    return pass(check);
}

// #733 point 10: after a failed tiled open(), the tile buffer was kept, and a tile was written into it
bool
checkTileAfterFailedOpen(const char* check, const std::string& dir)
{
    const std::string path = pathOf(check, dir);
    auto out = ImageOutput::create(path);
    if (!out) {
        return fail(check, "ImageOutput::create(): " + OIIO::geterror());
    }
    if (!out->supports("tiles")) {
        return pass(check, "the writer does not write tiles");
    }
    const bool opened = out->open(path, invalidSpec(true));
    const Bytes tile(static_cast<size_t>(kTile) * kTile * kNC, 0x80);
    (void)out->write_tile(0, 0, 0, TypeDesc::UINT8, tile.data());
    (void)out->geterror();
    (void)out->close();
    return pass(check, opened ? "open() succeeded" : "open() failed");
}

} // namespace

int
main(int argc, char* argv[])
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <directory>\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    struct Check {
        const char* name;
        bool (*run)(const char*, const std::string&);
    };
    const Check checks[] = {
        { "rgba", checkRGBA },
        { "rgba-htj2k256", checkHTJ2K256 },
        { "rgba-htj2k32", checkHTJ2K32 },
        { "uint16", checkUInt16 },
        { "float", checkFloat },
        { "ioproxy", checkIOProxy },
        { "tiles", checkTiles },
        { "scanline-after-image", checkScanlineAfterImage },
        { "openjph-error", checkOpenJPHError },
        { "tile-after-failed-open", checkTileAfterFailedOpen },
        { "grey", checkGrey },
    };
    int failures = 0;
    for (const Check& c : checks) {
        std::printf("RUN %s\n", c.name);
        std::fflush(stdout);
        bool ok = false;
        try {
            ok = c.run(c.name, dir);
        } catch (const std::exception& e) {
            ok = fail(c.name, std::string("an exception: ") + e.what());
        } catch (...) {
            ok = fail(c.name, "an exception");
        }
        failures += ok ? 0 : 1;
        std::fflush(stdout);
    }
    std::printf(failures ? "RESULT FAIL\n" : "RESULT PASS\n");
    std::fflush(stdout);
    // _Exit: no static destructors, whose exit-time problems (e.g. oneTBB's on macOS, see tests/CMakeLists.txt) are
    // not those of the .jph output
    std::_Exit(failures ? 1 : 0);
}
