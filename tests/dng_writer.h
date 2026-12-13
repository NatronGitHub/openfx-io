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
 * dng_writer.h: writes a minimal uncompressed little-endian DNG file, one 16-bit Bayer (RGGB) or Fuji X-Trans CFA
 * image, or a 16-bit RGB LinearRaw image (no CFA), which LibRaw reads. For the tests that need a RAW file
 * (test-raw-unload, test-reader-window, test-reader-window-raw-fringes): no RAW file can be committed or downloaded
 * reliably.
 */
#ifndef IO_TESTS_DNG_WRITER_H
#define IO_TESTS_DNG_WRITER_H

#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace dng_writer {

inline void
put16(std::vector<unsigned char>& b, unsigned v)
{
    b.push_back((unsigned char)(v & 0xff));
    b.push_back((unsigned char)((v >> 8) & 0xff));
}

inline void
put32(std::vector<unsigned char>& b, unsigned v)
{
    put16(b, v & 0xffff);
    put16(b, v >> 16);
}

enum class Layout {
    eBayer, // a 2x2 CFA, R G / G B
    eXTrans, // the 6x6 CFA of xTransCfa (Fuji's X-Trans), with a Make of "FUJIFILM": OpenImageIO 3.2.3 reports an
    // X-Trans "raw:FilterPattern" only for that make (rawinput.cpp:797-799)
    eLinearRaw, // RGB, no CFA
};

// The X-Trans CFA of the X-Pro1 (0 R, 1 G, 2 B), 6 rows of 6 from the top: 8 R, 20 G and 8 B, an all-green 2x2
// block at the top left.
constexpr unsigned char xTransCfa[36] = {
    1, 1, 0, 1, 1, 2, //
    1, 1, 2, 1, 1, 0, //
    2, 0, 1, 0, 2, 1, //
    1, 1, 2, 1, 1, 0, //
    1, 1, 0, 1, 1, 2, //
    0, 2, 1, 2, 0, 1, //
};

// Writes the DNG file path: width x height 16-bit samples, sample(x, y, c) at (x, y) from the top left (0 to 65535,
// the white level), c = 0 for a CFA, or 0 to 2 (R, G, B) for a LinearRaw image. Returns false if it can't be written.
inline bool
writeDNGImage(const std::string& path,
              int width,
              int height,
              Layout layout,
              const std::function<unsigned(int x, int y, int c)>& sample)
{
    const bool linearRaw = (layout == Layout::eLinearRaw);
    const unsigned spp = linearRaw ? 3u : 1u;
    struct Entry {
        unsigned tag, type, count, value; // value: the value (<= 4 bytes) or the offset of the data
        std::vector<unsigned char> data; // more than 4 bytes
    };
    std::vector<Entry> e;
    auto add = [&e](unsigned tag, unsigned type, unsigned count, unsigned value) { e.push_back(Entry { tag, type, count, value, { } }); };
    auto addData = [&e](unsigned tag, unsigned type, unsigned count, const std::vector<unsigned char>& data) {
        e.push_back(Entry { tag, type, count, 0, data });
    };
    auto ascii = [](const char* s) {
        std::vector<unsigned char> d(s, s + std::strlen(s) + 1);
        return d;
    };
    const unsigned SHORT = 3, LONG = 4, ASCII = 2, BYTE = 1, SRATIONAL = 10;
    const unsigned imageBytes = (unsigned)width * (unsigned)height * 2 * spp;
    add(254, LONG, 1, 0); // NewSubFileType: main image
    add(256, LONG, 1, (unsigned)width);
    add(257, LONG, 1, (unsigned)height);
    if (linearRaw) {
        std::vector<unsigned char> bps;
        for (unsigned c = 0; c < spp; ++c) {
            put16(bps, 16);
        }
        addData(258, SHORT, spp, bps); // BitsPerSample
    } else {
        add(258, SHORT, 1, 16); // BitsPerSample
    }
    add(259, SHORT, 1, 1); // Compression: none
    add(262, SHORT, 1, linearRaw ? 34892u : 32803u); // PhotometricInterpretation: LinearRaw or CFA
    if (layout == Layout::eXTrans) {
        addData(271, ASCII, 9, ascii("FUJIFILM")); // Make
    } else {
        addData(271, ASCII, 10, ascii("openfx-io")); // Make
    }
    addData(272, ASCII, 5, ascii("test")); // Model
    add(273, LONG, 1, 0); // StripOffsets (set below)
    add(274, SHORT, 1, 1); // Orientation
    add(277, SHORT, 1, spp); // SamplesPerPixel
    add(278, LONG, 1, (unsigned)height); // RowsPerStrip
    add(279, LONG, 1, imageBytes); // StripByteCounts
    add(284, SHORT, 1, 1); // PlanarConfiguration
    if (layout == Layout::eBayer) {
        add(33421, SHORT, 2, 2 | (2u << 16)); // CFARepeatPatternDim: 2x2
        add(33422, BYTE, 4, 0 | (1u << 8) | (1u << 16) | (2u << 24)); // CFAPattern: R G / G B
    } else if (layout == Layout::eXTrans) {
        add(33421, SHORT, 2, 6 | (6u << 16)); // CFARepeatPatternDim: 6x6
        addData(33422, BYTE, 36, std::vector<unsigned char>(std::begin(xTransCfa), std::end(xTransCfa))); // CFAPattern
    }
    add(50706, BYTE, 4, 1 | (4u << 8)); // DNGVersion 1.4.0.0
    add(50707, BYTE, 4, 1 | (1u << 8)); // DNGBackwardVersion 1.1.0.0
    addData(50708, ASCII, 15, ascii("openfx-io test")); // UniqueCameraModel
    add(50717, LONG, 1, 65535); // WhiteLevel
    {
        std::vector<unsigned char> m; // ColorMatrix1: identity
        for (int i = 0; i < 9; ++i) {
            put32(m, (i % 4 == 0) ? 1u : 0u);
            put32(m, 1u);
        }
        addData(50721, SRATIONAL, 9, m);
    }
    add(50778, SHORT, 1, 21); // CalibrationIlluminant1: D65
    // layout: header (8), IFD, the data of the entries, the image
    const unsigned ifdSize = 2 + 12 * (unsigned)e.size() + 4;
    unsigned offset = 8 + ifdSize;
    for (Entry& x : e) {
        if (!x.data.empty()) {
            x.value = offset;
            offset += (unsigned)x.data.size() + (x.data.size() & 1);
        }
    }
    const unsigned imageOffset = offset;
    for (Entry& x : e) {
        if (x.tag == 273) {
            x.value = imageOffset;
        }
    }
    std::vector<unsigned char> b;
    b.push_back('I');
    b.push_back('I');
    put16(b, 42);
    put32(b, 8);
    put16(b, (unsigned)e.size());
    for (const Entry& x : e) {
        put16(b, x.tag);
        put16(b, x.type);
        put32(b, x.count);
        if ((x.type == SHORT) && (x.count == 1)) {
            put16(b, x.value);
            put16(b, 0);
        } else {
            put32(b, x.value);
        }
    }
    put32(b, 0); // no next IFD
    for (const Entry& x : e) {
        if (!x.data.empty()) {
            b.insert(b.end(), x.data.begin(), x.data.end());
            if (x.data.size() & 1) {
                b.push_back(0);
            }
        }
    }
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            for (unsigned c = 0; c < spp; ++c) {
                put16(b, sample(x, y, (int)c));
            }
        }
    }
    std::ofstream f(path, std::ios::binary);
    f.write((const char*)b.data(), (std::streamsize)b.size());

    return f.good();
}

// Writes the DNG file path: width x height 16-bit CFA samples (R G / G B), sample(x, y) at (x, y) from the top left
// (0 to 65535, the white level). Returns false if it can't be written.
inline bool
writeDNG(const std::string& path,
         int width,
         int height,
         const std::function<unsigned(int x, int y)>& sample)
{
    return writeDNGImage(path, width, height, Layout::eBayer, [&](int x, int y, int) { return sample(x, y); });
}

} // namespace dng_writer

#endif // IO_TESTS_DNG_WRITER_H
