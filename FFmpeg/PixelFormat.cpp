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

#include "PixelFormat.h"

#include <algorithm>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

namespace OFX {
namespace FFmpeg {

    bool
    pixelFormatIsYUV(AVPixelFormat pix_fmt)
    {
        // from swscale_internal.h
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pix_fmt);

        return desc && !(desc->flags & AV_PIX_FMT_FLAG_RGB) && desc->nb_components >= 2;
    }

    bool
    pixelFormatAlpha(AVPixelFormat pix_fmt)
    {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pix_fmt);

        return desc && (desc->flags & AV_PIX_FMT_FLAG_ALPHA);
    }

    // The layers of a layered codec (HEVC: the views of MV-HEVC, or an auxiliary alpha layer) are not in the stream's
    // pixel format, which is that of the base layer. The decoder exports them, from the extradata or the parameters of
    // the stream, in its view_ids_available AVOption, informational after the open (FFmpeg n9.1
    // libavcodec/hevc/hevcdec.c:401-438, 4070-4098 and 4487-4489; doc/decoders.texi:64-72): its size is the number of
    // layers, 0 for the trivial case of one layer (hevcdec.c:409-411). A decoder without that option has no layers
    // (nullopt). The option is read through the AVOption API, so no codec is named.
    std::optional<unsigned>
    decoderLayers(const AVCodecContext* decoder)
    {
        static constexpr const char* kLayers = "view_ids_available";
        // (av_opt_find() and av_opt_get_array_size() take a non-const object, but only read it)
        void* obj = const_cast<AVCodecContext*>(decoder);
        if (!decoder || !av_opt_find(obj, kLayers, nullptr, 0, AV_OPT_SEARCH_CHILDREN)) {
            return std::nullopt;
        }
        unsigned layers = 0;

        return (av_opt_get_array_size(obj, kLayers, AV_OPT_SEARCH_CHILDREN, &layers) >= 0) ? layers : 0u;
    }

    // A decoder offers the pixel formats that it can output to its get_format callback (FFmpeg n9.1
    // libavcodec/avcodec.h:750-774), in its own order. The HEVC decoder lists its hardware formats first, then the
    // format with alpha of a stream with an alpha layer before the format of its base layer (n8.0.1
    // libavcodec/hevc/hevcdec.c:714-716, n9.1 :737-739), and decodes the alpha layer only if that format is chosen
    // (setup_multilayer(), n8.0.1 hevcdec.c:479-489). The ffmpeg CLI takes the first software format (n9.1
    // fftools/ffmpeg_dec.c:1313-1376), and so does the default callback from FFmpeg 9.0 (n9.1
    // libavcodec/decode.c:1054-1060), but FFmpeg 8's default takes the last one when it is a software format (n8.0.1
    // libavcodec/decode.c:1007-1012, n8.1 :1015-1020): the base layer's, so the alpha was dropped (#642). Without a
    // software format (the reader sets no hardware device), the default callback chooses. No codec is named: the
    // choice follows the decoder's order.
    AVPixelFormat
    firstSoftwarePixelFormat(AVCodecContext* decoder,
                             const AVPixelFormat* formats)
    {
        for (const AVPixelFormat* f = formats; f && (*f != AV_PIX_FMT_NONE); ++f) {
            const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*f);
            if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
                return *f;
            }
        }

        return avcodec_default_get_format(decoder, formats);
    }

    int
    pixelFormatBPP(const AVPixelFormat pixelFormat)
    {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pixelFormat);

        return desc ? av_get_bits_per_pixel(desc) : 0;
    } // FFmpeg::pixelFormatBPP

    // The bit depth of a pixel format, from its descriptor (#403): the smallest depth of its components (e.g. 5 for
    // rgb565, whose green has 6 bits), or the bits per pixel of a Bayer format (whose components describe the 2x2
    // pattern: BAYER8_DESC_COMMON, FFmpeg n9.0 libavutil/pixdesc.c:2149-2157). 0 for hardware formats.
    int
    pixelFormatBitDepth(const AVPixelFormat pixelFormat)
    {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pixelFormat);
        if (!desc || (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) || (desc->nb_components == 0)) {
            return 0;
        }
        if (desc->flags & AV_PIX_FMT_FLAG_BAYER) {
            return av_get_bits_per_pixel(desc);
        }
        int depth = desc->comp[0].depth;
        for (int i = 1; i < desc->nb_components; ++i) {
            depth = (std::min)(depth, desc->comp[i].depth);
        }

        return depth;
    } // pixelFormatBitDepth

    // The bit depth of the samples of a decoded pixel format (issue #213): the largest depth of its components
    // (AVComponentDescriptor::depth, libavutil/pixdesc.h:55-57 at n9.0.2). Not AVCodecContext::bits_per_raw_sample, which
    // the vp9, hevc, av1 and libdav1d decoders leave at 0 (h264 sets it, libavcodec/h264_slice.c:1009), nor
    // av_get_bits_per_pixel() / nb_components, the mean bits per pixel, which chroma subsampling lowers
    // (libavutil/pixdesc.c:3408-3419): yuv420p10 gave 15 / 3 = 5, and was decoded to 8 bits.
    // A Bayer format has one sample per pixel, whose depth is split among the components (BAYER16_DESC_COMMON gives them
    // 4, 8 and 4 bits, libavutil/pixdesc.c:2159-2167): its bit depth is the bits per pixel (16 for bayer_rggb16, which
    // the ffv1 and cfhd decoders output, libavcodec/ffv1_parse.c:443 and cfhd.c:567). 0 for an unknown pixel format.
    int
    pixelFormatMaxComponentDepth(const AVPixelFormat pixelFormat)
    {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pixelFormat);
        if (!desc) {
            return 0;
        }
        if (desc->flags & AV_PIX_FMT_FLAG_BAYER) {
            return av_get_bits_per_pixel(desc);
        }
        int depth = 0;
        for (int c = 0; c < desc->nb_components; ++c) {
            depth = (std::max)(depth, desc->comp[c].depth);
        }

        return depth;
    } // pixelFormatMaxComponentDepth

    // The coding of a pixel format, from its descriptor (FFmpeg n9.0 libavutil/pixdesc.h:69-110 and :116-163, the same
    // in n8.0), so that every pixel format that FFmpeg knows is classified, without a list of names (#403):
    // the palette, Bayer, XYZ and RGB flags, then gray (one color component, maybe with alpha), then the chroma
    // subsampling of Y'CbCr (log2_chroma_w and log2_chroma_h, as get_pix_fmt_score() uses them, n9.0
    // libavutil/pixdesc.c:3637-3645). Hardware formats (AV_PIX_FMT_FLAG_HWACCEL) have no coding.
    PixelCodingEnum
    pixelFormatCoding(const AVPixelFormat pixelFormat)
    {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pixelFormat);
        if (!desc || (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) || (desc->nb_components == 0)) {
            return ePixelCodingNone;
        }
        if (desc->flags & AV_PIX_FMT_FLAG_PAL) {
            return ePixelCodingPalette;
        }
        if (desc->flags & AV_PIX_FMT_FLAG_BAYER) { // (Bayer formats also have AV_PIX_FMT_FLAG_RGB)
            return ePixelCodingBayer;
        }
        if (desc->flags & AV_PIX_FMT_FLAG_XYZ) {
            return ePixelCodingXYZ;
        }
        if (desc->flags & AV_PIX_FMT_FLAG_RGB) {
            return ePixelCodingRGB;
        }
        const int colorComponents = desc->nb_components - ((desc->flags & AV_PIX_FMT_FLAG_ALPHA) ? 1 : 0);
        if (colorComponents < 3) {
            return ePixelCodingGray;
        }
        switch ((desc->log2_chroma_w << 4) | desc->log2_chroma_h) {
        case 0x00:
            return ePixelCodingYUV444;
        case 0x10:
            return ePixelCodingYUV422;
        case 0x11:
            return ePixelCodingYUV420;
        case 0x01:
            return ePixelCodingYUV440;
        case 0x20:
            return ePixelCodingYUV411;
        case 0x22:
            return ePixelCodingYUV410;
        default: // (no such format in n8.0 or n9.0)
            return ePixelCodingNone;
        }
    } // pixelFormatCoding

    // #344 (row 18 of #335): the rawvideo pixel formats of a muxer with codec_tag tables are those whose rawvideo tag
    // (avcodec_pix_fmt_to_codec_tag(), the tag that the rawvideo encoder writes, libavcodec/rawenc.c:42-43 in n9.0.2)
    // maps to rawvideo in these tables (av_codec_get_id()): the muxer keeps those, and when the table's own rawvideo tag
    // is 0 or 'raw ' (as in AVI and Matroska), it resets any other tag to it (validate_codec_tag(),
    // libavformat/mux.c:153-183 and 304-313, the same in n8.0.1).
    // For AVI and Matroska, these are the rawvideo FourCCs of the RIFF table (libavformat/riff.c:649 in n9.0.2, the same
    // rawvideo entries in n8.0.1); the mov muxer's table gives none of the formats it really writes (see WriteFFmpeg's
    // rawvideoPixelFormats()). Only the formats that swscale can write are kept (sws_isSupportedOutput(): e.g. not
    // uyyvyy411, libswscale/format.c:69 in n9.0.2, :53 in n8.0.1), since WriteFFmpeg converts every frame with it, and
    // not the deprecated YUVJ formats, which have the tags of their non-J formats.
    // When the table's rawvideo tag is 0 (BI_RGB, riff.c:219), the muxer writes the formats without a FourCC as BI_RGB,
    // which AVI reads as BGR24 or BGRA (avienc.c:788-797); Matroska refuses it ("Raw RGB is not supported Natively in
    // Matroska", matroskaenc.c:2030-2044 in n9.0.2, :1967-1979 in n8.0.1) unless its allow_raw_vfw option is set
    // (off by default): a muxer with that option gets no BI_RGB.
    // The order: first the formats of the lists that WriteFFmpeg 1.4 had (I420, UYVY, and BI_RGB's BGR24 and BGRA), so
    // that its choices with the 8-bit 4:2:0, 4:2:2 and RGB Pref. params stay the same (getPixelFormatsFromList() keeps
    // the first of the formats that fit equally, e.g. UYVY before YUY2), then v410 (V30XLE), which the v410 encoder of a
    // saved project wrote (missingCodecReplacement()), before Y410 (XV30LE), then the others in the order of
    // AVPixelFormat (libavutil/pixfmt.h, whose values are part of FFmpeg's ABI), Y'CbCr before RGB, so that a Y'CbCr
    // Pref. Pixel Coding with Alpha gets a Y'CbCr format (AYUV, not RGBA in Matroska).
    // A format that getPixelFormatsFromList() can not tell from an earlier one (the same coding, depth, alpha and bits
    // per pixel, e.g. YUY2, Y42B and YVYU after UYVY, NV12 and NV21 after I420, RGBA after BGRA in AVI) is left out:
    // it would never be preferred, and could only be picked among equals by avcodec_find_best_pix_fmt_of_list(), by
    // FFmpeg's loss function.
    std::vector<AVPixelFormat>
    rawvideoPixelFormatsOfMuxer(const AVOutputFormat* fmt)
    {
        std::vector<AVPixelFormat> formats;
        if (!fmt || !fmt->codec_tag) {
            return formats;
        }
        auto isRawvideo = [fmt](AVPixelFormat pf) {
            const unsigned int tag = avcodec_pix_fmt_to_codec_tag(pf);
            return tag && (av_codec_get_id(fmt->codec_tag, tag) == AV_CODEC_ID_RAWVIDEO) && sws_isSupportedOutput(pf);
        };
        unsigned int rawvideoTag = 1;
        // (with AV_OPT_SEARCH_FAKE_OBJ, av_opt_find() searches the class without a muxer instance, through a pointer to the
        // AVClass pointer, which it only reads)
        const bool refusesRawVfw = fmt->priv_class
            && av_opt_find(const_cast<const AVClass**>(&fmt->priv_class), "allow_raw_vfw", nullptr, 0, AV_OPT_SEARCH_FAKE_OBJ);
        const bool biRgb = av_codec_get_tag2(fmt->codec_tag, AV_CODEC_ID_RAWVIDEO, &rawvideoTag) && (rawvideoTag == 0) && !refusesRawVfw;
        for (const AVPixelFormat pf : { AV_PIX_FMT_YUV420P, AV_PIX_FMT_UYVY422, AV_PIX_FMT_BGR24, AV_PIX_FMT_BGRA, AV_PIX_FMT_V30XLE }) {
            const bool tag0 = (pf == AV_PIX_FMT_BGR24) || (pf == AV_PIX_FMT_BGRA);
            if (tag0 ? biRgb : isRawvideo(pf)) {
                formats.push_back(pf);
            }
        }
        // a format that getPixelFormatsFromList() can not tell from one before it
        auto isEquivalent = [&formats](AVPixelFormat pf) {
            return std::any_of(formats.begin(), formats.end(), [pf](AVPixelFormat f) {
                return (pixelFormatCoding(f) == pixelFormatCoding(pf)) && (pixelFormatBitDepth(f) == pixelFormatBitDepth(pf))
                    && (pixelFormatAlpha(f) == pixelFormatAlpha(pf)) && (pixelFormatBPP(f) == pixelFormatBPP(pf));
            });
        };
        for (const bool rgb : { false, true }) {
            for (const AVPixFmtDescriptor* desc = av_pix_fmt_desc_next(nullptr); desc; desc = av_pix_fmt_desc_next(desc)) {
                const AVPixelFormat pf = av_pix_fmt_desc_get_id(desc);
                if (!(desc->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BITSTREAM)) && (!(desc->flags & AV_PIX_FMT_FLAG_RGB) == !rgb)
                    && (nonJpegPixelFormat(pf) == pf) && isRawvideo(pf) && !isEquivalent(pf)) {
                    formats.push_back(pf);
                }
            }
        }
        if (!formats.empty()) {
            formats.push_back(AV_PIX_FMT_NONE);
        }

        return formats;
    } // rawvideoPixelFormatsOfMuxer

    int
    pixelFormatBPPFromSpec(PixelCodingEnum coding, int bitdepth, bool alpha)
    {
        int bits = 0;
        switch (coding) {
        case ePixelCodingNone:
            bits = 0;
            break;
        case ePixelCodingGray:
        case ePixelCodingPalette:
        case ePixelCodingBayer:
            bits = bitdepth;
            break;
        case ePixelCodingYUV410:
            bits = (bitdepth * (16 + 2)) / 16;
            break;
        case ePixelCodingYUV411: // 1 Cr & Cb sample per 4x1 Y samples
        case ePixelCodingYUV420: // 1 Cr & Cb sample per 2x2 Y samples
            bits = (bitdepth * (4 + 2)) / 4;
            break;
        case ePixelCodingYUV440: // 1 Cr & Cb sample per 1x2 Y samples
        case ePixelCodingYUV422: // 1 Cr & Cb sample per 2x1 Y samples
            bits = (bitdepth * (2 + 2)) / 2;
            break;
        case ePixelCodingYUV444: // 1 Cr & Cb sample per 1x1 Y samples
        case ePixelCodingRGB: // RGB
        case ePixelCodingXYZ: // XYZ
            bits = bitdepth * 3;
        }
        return alpha ? (bits + bitdepth) : bits;
    }

    // #76: when no format of the list has the Pref. pixel coding or a better one (e.g. h264_amf's nv12, yuv420p and
    // p010, amfenc.c:55-73 in n9.0.2, whose Y'CbCr formats hardware encoders are given, for the default Pref. 4:2:2 8
    // bits), WriteFFmpeg keeps the Pref. bit depth rather than taking the format with the most bits per pixel (p010,
    // which made a 4:2:0 encoder write High 10 for an 8-bit Pref.). Of the formats with the Pref. alpha: those of the
    // Pref. bit depth, the best coding, then the fewest bits per pixel; if there are none, the deeper ones, the best
    // coding, then the smallest bit depth, then the fewest bits per pixel (the first one of equals: e.g. cfhd's gbrp12
    // for XYZ at 8 bits, its yuv422p10 at 10 bits). For a color Pref. coding, a format without color (gray, palette or
    // Bayer) is not one of them: the color is kept before the depth (e.g. jpegls's rgb24, not gray16, for XYZ at 10
    // bits), by the other rules of getPixelFormatsFromList().
    AVPixelFormat
    pixelFormatKeepingBitDepth(const AVPixelFormat* formats,
                               const PixelCodingEnum prefPixelCoding,
                               const int prefBitDepth,
                               const bool prefAlpha)
    {
        const auto isColor = [](PixelCodingEnum coding) { return (int)coding >= (int)ePixelCodingYUV410; };
        // the best of the formats of exactly the Pref. bit depth (deeper == false), or of the deeper ones
        const auto bestOf = [&](const bool deeper) {
            AVPixelFormat best = AV_PIX_FMT_NONE;
            for (const AVPixelFormat* f = formats; f && (*f != AV_PIX_FMT_NONE); ++f) {
                const int depth = pixelFormatBitDepth(*f);
                const PixelCodingEnum coding = pixelFormatCoding(*f);
                if ((pixelFormatAlpha(*f) != prefAlpha) || (deeper ? (depth <= prefBitDepth) : (depth != prefBitDepth))
                    || (coding == ePixelCodingNone) || (isColor(prefPixelCoding) && !isColor(coding))) {
                    continue;
                }
                if (best == AV_PIX_FMT_NONE) {
                    best = *f;
                    continue;
                }
                const int bestCoding = (int)pixelFormatCoding(best), bestDepth = pixelFormatBitDepth(best);
                if (((int)coding > bestCoding)
                    || (((int)coding == bestCoding) && ((depth < bestDepth) || ((depth == bestDepth) && (pixelFormatBPP(*f) < pixelFormatBPP(best)))))) {
                    best = *f;
                }
            }

            return best;
        };
        const AVPixelFormat ofPrefDepth = bestOf(false);

        return (ofPrefDepth != AV_PIX_FMT_NONE) ? ofPrefDepth : bestOf(true);
    }

}
}
