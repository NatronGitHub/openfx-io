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

#ifndef PixelFormat_h
#define PixelFormat_h

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

namespace OFX {
namespace FFmpeg {

    // 16-bit white
    constexpr unsigned kWhite16 = 65535;

    // A buffer allocated by av_malloc() or av_image_alloc(), freed by av_free() (C++ Core Guidelines R.20
    // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rr-owner)
    using AvBuffer = std::unique_ptr<uint8_t, decltype(&av_free)>;

    // These are ordered: a pixel format whose coding is not less than the Pref. Pixel Coding fits that preference
    // (WriteFFmpegPlugin::getPixelFormatsFromList()).
    enum PixelCodingEnum {
        ePixelCodingNone = 0,
        ePixelCodingGray, // Grayscale
        ePixelCodingPalette, // Palette (color-capable)
        ePixelCodingBayer, // Bayer mosaic
        ePixelCodingYUV410, // 1 Cr & Cb sample per 4x4 Y samples
        ePixelCodingYUV411, // 1 Cr & Cb sample per 4x1 Y samples
        ePixelCodingYUV420, // 1 Cr & Cb sample per 2x2 Y samples
        // 4:4:0 fits only a 4:2:0 preference. FFmpeg scores it the same as 4:2:2 from RGB (get_pix_fmt_score(),
        // libavutil/pixdesc.c:3637-3645 in n9.0.2), so it must not be ordered with 4:2:2 (#218).
        ePixelCodingYUV440, // 1 Cr & Cb sample per 1x2 Y samples
        ePixelCodingYUV422, // 1 Cr & Cb sample per 2x1 Y samples
        ePixelCodingYUV444, // 1 Cr & Cb sample per 1x1 Y samples
        ePixelCodingRGB, // RGB
        ePixelCodingXYZ, // XYZ
    };

    bool pixelFormatIsYUV(AVPixelFormat pixelFormat);
    // The bit depth of a pixel format: the smallest depth of its components for WriteFFmpeg (the precision of the
    // encoded samples), the largest for ReadFFmpeg (the decode buffer must keep every component). See PixelFormat.cpp.
    int pixelFormatBitDepth(AVPixelFormat pixelFormat);
    int pixelFormatMaxComponentDepth(AVPixelFormat pixelFormat);
    int pixelFormatBPP(AVPixelFormat pixelFormat);
    PixelCodingEnum pixelFormatCoding(AVPixelFormat pixelFormat);
    bool pixelFormatAlpha(AVPixelFormat pixelFormat);
    // The number of layers of the stream that an opened decoder exports (an alpha layer is one), or nullopt if the
    // decoder exports none (its codec has no layers). See PixelFormat.cpp.
    std::optional<unsigned> decoderLayers(const AVCodecContext* decoder);
    // The get_format callback (AVCodecContext::get_format) of every decoder that the reader opens, and of the writer's
    // check of what it wrote: the first software pixel format that the decoder offers, as the ffmpeg CLI chooses
    // (a format with alpha before the one without, e.g. for HEVC with an alpha layer). See PixelFormat.cpp.
    AVPixelFormat firstSoftwarePixelFormat(AVCodecContext* decoder, const AVPixelFormat* formats);

    int pixelFormatBPPFromSpec(PixelCodingEnum coding, int bitdepth, bool alpha);

    // WriteFFmpeg's choice when no format of a list (terminated by AV_PIX_FMT_NONE) has the Pref. pixel coding or a
    // better one: the format that keeps the Pref. bit depth and alpha, or AV_PIX_FMT_NONE. See PixelFormat.cpp.
    AVPixelFormat pixelFormatKeepingBitDepth(const AVPixelFormat* formats, PixelCodingEnum prefPixelCoding, int prefBitDepth, bool prefAlpha);

    // The pixel formats in which rawvideo can be written in a muxer that checks its tags against its own codec_tag
    // tables (AVOutputFormat::codec_tag), e.g. AVI and Matroska (and asf and wtv, which WriteFFmpeg does not offer), in
    // WriteFFmpeg's order of preference, terminated by AV_PIX_FMT_NONE, or an empty vector if there is none.
    // WriteFFmpeg (rawvideoPixelFormats()) and its test (test-writeffmpeg-rawvideo-riff) both use this. See
    // PixelFormat.cpp.
    std::vector<AVPixelFormat> rawvideoPixelFormatsOfMuxer(const AVOutputFormat* fmt);

    // The swscale Y'CbCr coefficient table (the SWS_CS_* argument of sws_getCoefficients(), libswscale/swscale.h)
    // for a Y'CbCr matrix (AVColorSpace, libavutil/pixfmt.h), or -1 if swscale has no table for it (unspecified,
    // RGB, YCgCo, ICtCp...).
    // The SWS_CS_* values are the AVColorSpace values, which index ff_yuv2rgb_coeffs[] in libswscale/yuv2rgb.c
    // (FFmpeg n9.0 libswscale/swscale.h:458-465, libswscale/yuv2rgb.c:47-59; the same in n8.0, swscale.h:369-376).
    // That table has BT.2020 NCL and CL (entries 9 and 10, the same coefficients: swscale does not implement the constant
    // luminance system, so a BT.2020 CL stream is converted as NCL), FCC (4, Kr = 0.30, Kb = 0.11, which differ from
    // BT.601's) and SMPTE 240M (7); BT.470BG and SMPTE 170M are both BT.601 (5 and 6). Entry 8 (YCgCo) is empty:
    // sws_getCoefficients() gives the default (BT.601) table for it, which would be wrong.
    inline int swsColorspaceFromAVColorSpace(int colorspace)
    {
        switch (colorspace) {
        case AVCOL_SPC_BT709:
            return SWS_CS_ITU709;
        case AVCOL_SPC_FCC:
            return SWS_CS_FCC;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
            return SWS_CS_ITU601;
        case AVCOL_SPC_SMPTE240M:
            return SWS_CS_SMPTE240M;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:
            return SWS_CS_BT2020;
        default:
            return -1;
        }
    }

    // The Y' code of nominal white (E'Y = 1) at a bit depth (8 to 16): 219·2^(depth-8) + 16·2^(depth-8) in video
    // range, 2^depth - 1 in full range (ITU-T H.273 §8.3)
    constexpr unsigned nominalWhite(int depth, bool fullRange)
    {
        return fullRange ? ((1u << depth) - 1) : (235u << (depth - 8));
    }

    // The pixel format of a deprecated, full-range YUVJ pixel format without the J (libavutil/pixfmt.h), or the pixel
    // format itself if it is not a YUVJ one
    inline AVPixelFormat nonJpegPixelFormat(AVPixelFormat pixelFormat)
    {
        switch (pixelFormat) {
        case AV_PIX_FMT_YUVJ420P:
            return AV_PIX_FMT_YUV420P;
        case AV_PIX_FMT_YUVJ422P:
            return AV_PIX_FMT_YUV422P;
        case AV_PIX_FMT_YUVJ444P:
            return AV_PIX_FMT_YUV444P;
        case AV_PIX_FMT_YUVJ440P:
            return AV_PIX_FMT_YUV440P;
        default:
            return pixelFormat;
        }
    }

}
}

#endif /* defined(PixelFormat_h) */
