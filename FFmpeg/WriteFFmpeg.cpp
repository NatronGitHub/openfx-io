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
 * OFX ffmpegWriter plugin.
 * Writes a video output file using the libav library.
 * Synced with mov64Writer 12.2v5
 */

// to test writing a codec with ffmpeg (e.g. DNxHD with dnxhr_lb profile):
// ffmpeg -f lavfi  -i testsrc=size=2048x1152 -vframes 2 -vcodec dnxhd -profile:v dnxhr_lb out.mov

// to see private options of a codec:
// ffmpeg -h encoder=mjpeg

#if (defined(_STDINT_H) || defined(_STDINT_H_) || defined(_MSC_STDINT_H_)) && !defined(UINT64_C)
#warning "__STDC_CONSTANT_MACROS has to be defined before including <stdint.h>, this file will probably not compile."
#endif
#ifndef __STDC_CONSTANT_MACROS
#define __STDC_CONSTANT_MACROS // ...or stdint.h wont' define UINT64_C, needed by libavutil
#endif

#include <algorithm>
#include <array>
#include <cctype> // ::tolower
#include <cfloat> // DBL_MAX
#include <chrono> // std::chrono::milliseconds
#include <climits> // INT_MAX
#include <cmath> // std::ceil, std::fabs
#include <condition_variable>
#include <cstdio>
#include <cstring> // strncpy
#include <filesystem> // std::filesystem::weakly_canonical
#include <initializer_list>
#include <iterator> // std::size
#include <map>
#include <mutex>
#include <new> // std::bad_alloc
#include <optional>
#include <random> // std::random_device
#include <system_error> // std::error_code
#include <thread> // std::this_thread::sleep_for
#include <sstream>
#include <string>
#include <tuple>
#include <utility> // std::move
#include <vector>
#ifdef DEBUG
#include <cstdio>
#define DBG(x) x
#else
#define DBG(x) (void)0
#endif

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#define NOMINMAX 1
// windows - defined for both Win32 and Win64
#include <windows.h> // for GetSystemInfo()
#if defined(_MSC_VER) && _MSC_VER < 1900
#define snprintf _snprintf
#endif
#else
#include <time.h>
#include <unistd.h> // for sysconf()
#endif

extern "C" {
#include <errno.h>
#include <libavcodec/avcodec.h>
#include <libavcodec/version.h> // LIBAVCODEC_IDENT
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/avstring.h> // av_match_name
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/mathematics.h>
#include <libavutil/opt.h>
#include <libavutil/timecode.h>
#include <libswscale/swscale.h>
}
#include "IOMutex.h"
#include "IOUtility.h"
#include "ofxsFileOpen.h"
#include "ofxsMacros.h"
#include "ofxsRGBAProcessing.h" // ofxsPremultDescribeParamChanged

#ifdef OFX_IO_USING_OCIO
#include "GenericOCIO.h"
#endif
#include "FFmpegFile.h"
#include "GenericWriter.h"
#include "PixelFormat.h"

#define OFX_FFMPEG_PRINT_CODECS 0 // print list of supported/ignored codecs and formats
#define OFX_FFMPEG_AUDIO 0 // audio support
#define OFX_FFMPEG_MBDECISION 0 // add the macroblock decision parameter

#if OFX_FFMPEG_PRINT_CODECS
#include <iostream>
#endif

#include "ofxsMultiThread.h"

using namespace OFX;
using namespace OFX::IO;

using std::map;
using std::max;
using std::string;
using std::stringstream;
using std::vector;

OFXS_NAMESPACE_ANONYMOUS_ENTER

// The pixel formats supported by an encoder, terminated by AV_PIX_FMT_NONE, or nullptr if unknown.
// AVCodec::pix_fmts is deprecated (n8.0 libavcodec/codec.h:200: "use avcodec_get_supported_config()") and removed in
// FFmpeg 9.
static const AVPixelFormat*
supportedPixelFormats(const AVCodec* codec)
{
    if (!codec) {
        return nullptr;
    }
    const void* configs = nullptr;
    int numConfigs = 0;
    if ((avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_PIX_FORMAT, 0, &configs, &numConfigs) < 0) || (numConfigs <= 0)) {
        return nullptr;
    }

    return static_cast<const AVPixelFormat*>(configs);
}

// Whether an encoder uses hardware (AV_CODEC_CAP_HARDWARE, e.g. NVENC and AMF, FFmpeg n9.0.2
// libavcodec/nvenc_h264.c:229, amfenc_h264.c:662) or may use it (AV_CODEC_CAP_HYBRID, e.g. VideoToolbox, QSV and
// MediaFoundation, videotoolboxenc.c:2857, qsvenc_h264.c:201, mfenc.c:1444); codec.h:127-134 (#76). Such an encoder
// may fail to open on a computer that has no device it supports, or whose device has no free encoding session.
// An encoder that has neither flag but takes a hardware device or frames context (a hw config, avcodec_get_hw_config(),
// with AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX or AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX, n9.1 codec.h:282-295) is a
// hardware encoder too: FFmpeg 8 does not flag h264_videotoolbox (n8.1 videotoolboxenc.c:2854, n8.0.1 :2993), which
// has the hw configs of the other VideoToolbox encoders (n8.1 :2794-2797, :2863); n9.0 flags it (:2856-2857). No
// software encoder has a hw config (checked in the n8.0.1, n8.1, n9.0 and n9.1 sources, not an API guarantee): there,
// h264_videotoolbox of FFmpeg 8 is the only encoder with hw configs (FFCodec::hw_configs) and neither flag. The
// decoders' hw configs are those of their hwaccels (e.g. h264dec.c), so a decoder is never taken for hardware by them.
static bool
isHardwareEncoder(const AVCodec* codec)
{
    if (!codec) {
        return false;
    }
    if (codec->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)) {
        return true;
    }
    if (!av_codec_is_encoder(codec)) {
        return false;
    }
    for (int i = 0; const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i); ++i) {
        if (config->methods & (AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX | AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX)) {
            return true;
        }
    }

    return false;
}

// The pixel formats of an encoder that are in system memory, terminated by AV_PIX_FMT_NONE, or nullptr if unknown or
// if there is none. WriteFFmpeg converts the image with swscale, so it can not give frames in a hardware pixel format
// (AV_PIX_FMT_FLAG_HWACCEL, FFmpeg n9.0.2 libavutil/pixdesc.h:128, e.g. videotoolbox_vld or cuda), which the hardware
// encoders also list (e.g. libavcodec/videotoolboxenc.c:2723-2728, qsvenc_h264.c:202): they are removed (#76).
// The RGB formats of a hardware encoder are removed too: the hardware encoders convert RGB to Y'CbCr themselves, and the
// stream keeps the RGB tags that WriteFFmpeg gives an RGB format (setColorTags()), which the bitstream contradicts, e.g.
// hevc_videotoolbox with BGRA writes Y'CbCr tagged GBR (ReadFFmpeg then decodes it as RGB), and NVENC writes BT.470BG
// in the VUI of packed RGB (nvenc.c:1147-1151). They get the Y'CbCr formats, which swscale converts to exactly.
// NVENC's planar RGB formats (GBRP, GBRP10MSB, GBRP16), which it does code as 4:4:4 RGB (nvenc.c:1153), are removed too,
// on purpose: the rule stays one generic flag, and no hardware encoder gets an RGB format.
static const AVPixelFormat*
codecPixelFormats(const AVCodec* codec)
{
    const AVPixelFormat* const formats = supportedPixelFormats(codec);
    if (!formats) {
        return nullptr;
    }
    // The lists of the encoders that list a format that is removed, without it, computed once (the encoders of an
    // FFmpeg build do not change), when first used (thread-safe: C++ Core Guidelines I.22,
    // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#ri-global-init). Never freed, so that no static
    // destructor runs when the plug-in is unloaded (see #503).
    static const std::map<const AVCodec*, vector<AVPixelFormat>>* const kSoftwareFormats = [] {
        auto* lists = new std::map<const AVCodec*, vector<AVPixelFormat>>();
        void* opaque = nullptr;
        while (const AVCodec* c = av_codec_iterate(&opaque)) {
            const AVPixelFormat* all = av_codec_is_encoder(c) ? supportedPixelFormats(c) : nullptr;
            if (!all) {
                continue;
            }
            const unsigned removed = AV_PIX_FMT_FLAG_HWACCEL | (isHardwareEncoder(c) ? AV_PIX_FMT_FLAG_RGB : 0u);
            vector<AVPixelFormat> software;
            bool hasRemoved = false;
            for (const AVPixelFormat* f = all; *f != AV_PIX_FMT_NONE; ++f) {
                const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*f);
                if (desc && (desc->flags & removed)) {
                    hasRemoved = true;
                } else {
                    software.push_back(*f);
                }
            }
            if (hasRemoved) {
                software.push_back(AV_PIX_FMT_NONE);
                (*lists)[c] = std::move(software);
            }
        }
        return lists;
    }();
    const auto it = kSoftwareFormats->find(codec);
    if (it == kSoftwareFormats->end()) {
        return formats;
    }

    return (it->second.size() > 1) ? it->second.data() : nullptr;
}

// Whether a hardware encoder (isHardwareEncoder()) is offered in the Codec menu (#76): it takes frames in system memory
// (codecPixelFormats() has a format), and it is not experimental (avcodec_open2() refuses those at the default
// strictness). This excludes the encoders that only take hardware frames, which need a device and frames context that
// WriteFFmpeg does not create (e.g. VAAPI, libavcodec/vaapi_encode_h264.c:1182, Vulkan and D3D12), and the encoders
// that list no pixel format, whose input WriteFFmpeg can not choose (the V4L2 mem2mem encoders, the device tells
// which formats it takes at run time: libavcodec/v4l2_m2m_enc.c:422-440 has no pixel format list). The encoders' hw
// configs (avcodec_get_hw_config()) do not tell whether an encoder takes frames in system memory: an encoder's config
// never has AV_CODEC_HW_CONFIG_METHOD_INTERNAL (libavcodec/hwconfig.h:83-99), and a device config of a system-memory
// format is optional, e.g. QSV, which creates its own session without one (qsvenc.c:2764, :1626), and NVENC
// (nvenc.c:87).
static bool
isHardwareEncoderOffered(const AVCodec* codec)
{
    return isHardwareEncoder(codec) && !(codec->capabilities & AV_CODEC_CAP_EXPERIMENTAL) && (codecPixelFormats(codec) != nullptr);
}

// Whether the decoder of a codec has layers (FFmpeg::decoderLayers()), where the alpha is a layer (HEVC: an auxiliary
// layer) that an encoder given a pixel format with alpha may not write, with no error (#668; see decodesWithoutAlpha())
static bool
hasLayeredDecoder(AVCodecID codecId)
{
    const AVCodec* decoder = avcodec_find_decoder(codecId);
    AVCodecContext* ctx = decoder ? avcodec_alloc_context3(decoder) : nullptr;
    const bool layered = ctx && FFmpeg::decoderLayers(ctx); // (before the open, the option is there, empty)
    avcodec_free_context(&ctx);

    return layered;
}

// The first sentence of the hint of a hardware encoder's Codec menu entry (isHardwareEncoder()), or "" for another
// encoder (#660). The menu lists the encoders of the FFmpeg that the plug-in is linked with, so a plug-in reference
// generated from one build (Natron's --export-docs prints each option's hint) would show that platform's hardware
// encoders as if every build had them. The hint says where the encoder works, from the device types of its hw configs
// (avcodec_get_hw_config(), AVCodecHWConfig::device_type, FFmpeg n9.1 libavcodec/codec.h:330-345). FFmpeg has no API
// that names the platform or vendor of a device type (av_hwdevice_get_type_name() gives "cuda", "qsv",
// libavutil/hwcontext.h:238), hence this table, keyed on the device type (not on encoder names), in order of
// preference: the vendor APIs come before the MS Windows ones that the same encoders also list (NVENC: CUDA then
// D3D11VA, libavcodec/nvenc.c:92-102; AMF: D3D11VA and DXVA2 then AMF, amfenc.c:720-731). An encoder with no hw config
// in the table (e.g. MediaFoundation, which has none, mfenc.c:1527-1533) gets the hint without a platform.
static string
hardwareEncoderHint(const AVCodec* codec)
{
    if (!isHardwareEncoder(codec)) {
        return string();
    }
    static const struct {
        AVHWDeviceType type;
        const char* platform;
    } kPlatforms[] = {
        { AV_HWDEVICE_TYPE_VIDEOTOOLBOX, "macOS only" },
        { AV_HWDEVICE_TYPE_CUDA, "NVIDIA GPUs only" },
        { AV_HWDEVICE_TYPE_QSV, "Intel GPUs only" },
        { AV_HWDEVICE_TYPE_AMF, "AMD GPUs only" },
        { AV_HWDEVICE_TYPE_MEDIACODEC, "Android only" },
        { AV_HWDEVICE_TYPE_D3D11VA, "Windows only" },
        { AV_HWDEVICE_TYPE_D3D12VA, "Windows only" },
        { AV_HWDEVICE_TYPE_DXVA2, "Windows only" },
    };
    const size_t kNone = std::size(kPlatforms);
    size_t best = kNone;
    for (int i = 0; const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i); ++i) {
        for (size_t p = 0; p < best; ++p) {
            if (kPlatforms[p].type == config->device_type) {
                best = p;
                break;
            }
        }
    }
    const string platform = (best == kNone) ? string() : string(" (") + kPlatforms[best].platform + ')';
    string hint = "Hardware encoder" + platform + ": only in some FFmpeg builds, and it only opens on a computer with a device that it supports.";
    // #668: the paravirtualized VideoToolbox of a macOS virtual machine writes no alpha layer (hevc_videotoolbox), with
    // no error; WriteFFmpeg warns after the first frame (decodesWithoutAlpha(), for a codec with layers only)
    if ((best != kNone) && (kPlatforms[best].type == AV_HWDEVICE_TYPE_VIDEOTOOLBOX) && hasLayeredDecoder(codec->id)) {
        const AVPixelFormat* fmts = supportedPixelFormats(codec);
        for (; fmts && (*fmts != AV_PIX_FMT_NONE); ++fmts) {
            if (FFmpeg::pixelFormatAlpha(*fmts)) {
                hint += " In a macOS virtual machine, it may write no alpha.";
                break;
            }
        }
    }

    return hint;
}

// The pixel formats that WriteFFmpeg writes rawvideo with in a container, terminated by AV_PIX_FMT_NONE, or nullptr if
// rawvideo is not written in this container. The rawvideo encoder takes any pixel format (it lists none), but a
// container can only store the ones it has a tag for. getPixelFormatsFromList() selects one of them from the Pref.
// Pixel Coding, Bit Depth and Alpha params, as for the other encoders; when two have the same coding, depth and alpha,
// the first one is selected.
// - QuickTime: only the pixel formats of the mov muxer's rawvideo tag table (mov_pix_fmt_tags, FFmpeg n9.0
//   libavformat/movenc.c:2052-2075, n8.0 movenc.c:1955-1978), which the demuxer maps back to
//   rawvideo (libavformat/isom_tags.c:32-38 in n9.0): 2vuy (UYVY422, 8-bit 4:2:2), 'raw ' (RGB24, and ARGB for RGBA:
//   it is QuickTime's k32ARGBPixelFormat, the RGBA, BGRA and ABGR tags are not as widely read), and
//   v308 (VYU444), v408 (UYVA) and v410 (V30XLE), which give the same files as the v308, v408 and v410 encoders that
//   FFmpeg 9 removed (the mov muxer tags them from FFmpeg 8.0).
//   There is no RGB with more than 8 bits: b48r (RGB48BE) is not listed, because AVFoundation (QuickTime Player, macOS
//   27.2) reads its 16-bit samples byte-swapped (FFmpeg reads them correctly), and movenc has no b64a tag. RGB with
//   10 to 16 bits gets 8-bit RGB ('raw '), with a warning (rawvideoFallbackMessage()).
//   Any other pixel format would get the 'raw ' tag and be unreadable (movenc.c:2101-2108 in n9.0).
//   'raw ' RGB24 rows are padded to an even number of bytes by the muxer (is_unaligned_qt_rgb, movenc.c:8503-8516 and
//   7686-7692 in n9.0, libavformat/rawutils.c:27-67), but the rawvideo decoder only realigns RGB24 rows to 4 bytes
//   (rawdec.c:172 and 382-392 in n8.0 and n9.0; the mov demuxer only gives it the depth, from which it
//   gets the pixel format, mov.c:2871, rawdec.c:77-80), so that with an odd width FFmpeg reads sheared images when
//   the width is 3 modulo 4, and QuickTime reads none. With an odd width, ARGB (whose rows are never padded) is
//   written instead (see rawvideoPixelFormatForWidth()).
// - NUT: the usual planar Y'CbCr and packed RGB formats, which the rawvideo encoder tags with
//   avcodec_pix_fmt_to_codec_tag() (libavcodec/rawenc.c:42-43, libavcodec/raw_pix_fmt_tags.h in n9.0), which the
//   NUT muxer keeps (its default rawvideo tag is not 0, libavformat/nut.c:44-50, so mux.c:304-313 does not reset
//   them), and which the demuxer gives back to the rawvideo decoder.
//   All the formats of these lists were checked to round-trip exactly with FFmpeg 9.
// - The other muxers of the Container menu (FFmpegFile::isFormatAllowedForWriting()) whose own codec_tag tables
//   (AVOutputFormat::codec_tag) map rawvideo tags, i.e. AVI and Matroska (#344): the pixel formats that
//   FFmpeg::rawvideoPixelFormatsOfMuxer() computes from those tables, in WriteFFmpeg's order of preference
//   (PixelFormat.cpp). Matroska writes them as the ColourSpace of the V_UNCOMPRESSED codec
//   (libavformat/matroskaenc.c:1921-1925 in n9.0.2), AVI in the BITMAPINFOHEADER, and AVI also has BI_RGB (BGR24 and
//   BGRA, tag 0, whose rows the muxer writes bottom-up, avienc.c:788-797).
// The mov and NUT muxers are named: mov tags rawvideo with its own table (mov_pix_fmt_tags), which is not public and
// differs from its codec_tag tables; NUT's tables (ff_nut_video_tags) map about 150 formats, of which the list above
// is the set that was checked to round-trip.
static const AVPixelFormat*
rawvideoPixelFormats(const AVOutputFormat* fmt)
{
    if (!fmt || !fmt->name) {
        return nullptr;
    }
    static const AVPixelFormat movFormats[] = {
        AV_PIX_FMT_UYVY422, // 2vuy
        AV_PIX_FMT_VYU444, // v308
        AV_PIX_FMT_UYVA, // v408
        AV_PIX_FMT_V30XLE, // v410
        AV_PIX_FMT_RGB24, // raw (24 bits)
        AV_PIX_FMT_ARGB, // raw (32 bits)
        AV_PIX_FMT_NONE
    };
    static const AVPixelFormat nutFormats[] = {
        AV_PIX_FMT_YUV420P,
        AV_PIX_FMT_YUV422P,
        AV_PIX_FMT_YUV444P,
        AV_PIX_FMT_YUVA444P,
        AV_PIX_FMT_YUV422P10LE,
        AV_PIX_FMT_YUV444P10LE,
        AV_PIX_FMT_YUVA444P10LE,
        AV_PIX_FMT_YUV422P16LE,
        AV_PIX_FMT_YUV444P16LE,
        AV_PIX_FMT_YUVA444P16LE,
        AV_PIX_FMT_RGB24,
        AV_PIX_FMT_RGBA,
        AV_PIX_FMT_RGB48LE,
        AV_PIX_FMT_RGBA64LE,
        AV_PIX_FMT_NONE
    };
    if (!strcmp(fmt->name, "mov")) {
        return movFormats;
    }
    if (!strcmp(fmt->name, "nut")) {
        return nutFormats;
    }
    // The other muxers, computed once (the pixel formats and the tag tables of an FFmpeg build do not change), when
    // first used (thread-safe: C++ Core Guidelines I.22,
    // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#ri-global-init). Never freed, so that no static
    // destructor runs when the plug-in is unloaded (see #503).
    static const std::map<const AVOutputFormat*, vector<AVPixelFormat>>* const kMuxerFormats = [] {
        auto* formats = new std::map<const AVOutputFormat*, vector<AVPixelFormat>>();
        void* opaque = nullptr;
        while (const AVOutputFormat* muxer = av_muxer_iterate(&opaque)) {
            // only the muxers of the Container menu: others have such tables too (asf, wtv), but were never checked,
            // and a file name with their extension must not select them for rawvideo
            if (!muxer->name || !FFmpegFile::isFormatAllowedForWriting(muxer->name)) {
                continue;
            }
            vector<AVPixelFormat> list = FFmpeg::rawvideoPixelFormatsOfMuxer(muxer);
            if (!list.empty()) {
                (*formats)[muxer] = std::move(list);
            }
        }
        return formats;
    }();
    const auto it = kMuxerFormats->find(fmt);
    if (it != kMuxerFormats->end()) {
        return it->second.data();
    }

    return nullptr;
}

// The pixel formats that an encoder can write in a container (see codecPixelFormats() and rawvideoPixelFormats()).
// nullptr does not mean "any format": the list is unknown, or the encoder only takes hardware frames (and is not in the
// Codec menu, #76).
static const AVPixelFormat*
encoderPixelFormats(const AVCodec* codec,
                    const AVOutputFormat* fmt)
{
    if (codec && (codec->id == AV_CODEC_ID_RAWVIDEO)) {
        return rawvideoPixelFormats(fmt);
    }

    return codecPixelFormats(codec);
}

// The pixel format that rawvideo writes for an image of this width (see rawvideoPixelFormats()): in QuickTime, RGB24
// with an odd width is replaced by ARGB (opaque if there is no alpha), because the muxer pads the 'raw ' RGB24 rows
// to an even number of bytes, which neither FFmpeg nor QuickTime reads correctly.
static AVPixelFormat
rawvideoPixelFormatForWidth(const AVOutputFormat* fmt,
                            const AVCodec* codec,
                            AVPixelFormat pixelFormat,
                            int width)
{
    if (codec && (codec->id == AV_CODEC_ID_RAWVIDEO) && fmt && fmt->name && !strcmp(fmt->name, "mov")
        && (pixelFormat == AV_PIX_FMT_RGB24) && (width % 2 != 0)) {
        return AV_PIX_FMT_ARGB;
    }

    return pixelFormat;
}

static const char*
pixelCodingName(FFmpeg::PixelCodingEnum coding)
{
    switch (coding) {
    case FFmpeg::ePixelCodingYUV420:
        return "Y'CbCr 4:2:0";
    case FFmpeg::ePixelCodingYUV440:
        return "Y'CbCr 4:4:0";
    case FFmpeg::ePixelCodingYUV422:
        return "Y'CbCr 4:2:2";
    case FFmpeg::ePixelCodingYUV444:
        return "Y'CbCr 4:4:4";
    case FFmpeg::ePixelCodingRGB:
        return "RGB";
    case FFmpeg::ePixelCodingXYZ:
        return "XYZ";
    default:
        return "?";
    }
}

// rawvideo: the warning shown when the container has no pixel format with the Pref. Pixel Coding, Bit Depth and
// Alpha (see rawvideoPixelFormats(): e.g. QuickTime has no RGB with more than 8 bits, and Matroska has no RGB without
// alpha and no alpha above 8 bits, where 8-bit AYUV is written), or an empty string.
static string
rawvideoFallbackMessage(const AVOutputFormat* fmt,
                        const AVCodec* codec,
                        FFmpeg::PixelCodingEnum prefCoding,
                        int prefBitDepth,
                        bool prefAlpha,
                        AVPixelFormat target)
{
    const char* name = av_get_pix_fmt_name(target);
    if (!fmt || !fmt->name || !codec || (codec->id != AV_CODEC_ID_RAWVIDEO) || !name) {
        return string();
    }
    const int depth = FFmpeg::pixelFormatBitDepth(target);
    const FFmpeg::PixelCodingEnum coding = FFmpeg::pixelFormatCoding(target);
    const bool alpha = FFmpeg::pixelFormatAlpha(target);
    if ((depth >= prefBitDepth) && ((int)coding >= (int)prefCoding) && (alpha || !prefAlpha)) {
        return string();
    }
    string msg = string("rawvideo has no pixel format with ") + pixelCodingName(prefCoding) + ", " + std::to_string(prefBitDepth)
        + " bits" + (prefAlpha ? " and alpha" : "") + " in the " + fmt->name + " container: the " + name + " pixel format ("
        + pixelCodingName(coding) + ", " + std::to_string(depth) + " bits" + (alpha ? ", with alpha" : "") + ") is written.";
    if (depth < prefBitDepth) {
        // e.g. Matroska with Alpha above 8 bits, which writes 8-bit AYUV
        msg += " The bit depth is reduced from " + std::to_string(prefBitDepth) + " to " + std::to_string(depth) + " bits.";
    }
    if (!strcmp(fmt->name, "mov") && (prefCoding == FFmpeg::ePixelCodingRGB) && (prefBitDepth > 8)) {
        msg += " (16-bit RGB, b48r, is not written: QuickTime reads it byte-swapped.)";
    }

    return msg;
}


#define kPluginName "WriteFFmpeg"
#define kPluginGrouping "Image/Writers"
#define kPluginDescription                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                \
    "Write a video sequence using FFmpeg.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              \
    "\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "This plugin can be used to produce entheir digital intermediates, i.e. videos with very high resolution and quality which can be read frame by frame for further processing, or highly compressed videos to distribute on the web. Note that this plug-in does not support audio, but audi can easily be added to the video using the ffmpeg command-line tool (see note below).  In a VFX context, it is often preferable to save processed images as a sequence of individual frames (using WriteOIIO), if disk space and real-time playing are not an issue.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   \
    "\n"                                                                                                                         \
    "A movie is written to a temporary file next to it (its name with \".writing-\" and letters before the extension), which replaces the file only when the movie is complete: a render that fails or is cancelled keeps the previous movie and leaves no partial movie. The directory must be writable, and the disk must hold both movies during the render. A *.writing-* file is a movie that is being written, an unfinished one left by a crash (which can be deleted if no render is writing it), or a complete one that could not replace the file (the error of its render names it).\n" \
    "\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "The preferred pixel coding (Pref. Pixel Coding) and bit depth (Pref. Bit Depth) can be selected. This is especially useful for codecs that propose multiple pixel formats (e.g. ffv1, ffvhuff, huffyuv, jpeg2000, mjpeg, mpeg2video, vc2, libopenjpeg, png, qtrle, targa, tiff, libtheora, libvpx, libvpx-vp9, libx264, libx265).\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                \
    "The pixel format is selected from the available choices for the chosen codec using the following rules:\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           \
    "- First, try to find the format with the smallest BPP (bits per pixel) that fits into the preferences.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            \
    "- Second, if the bit depth is not available (e.g. with a libx265 compiled for 8-bit only), get the format that fits the pixel coding and alpha preferences with the highest bit depth.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            \
    "- Third, if no format fits, get the format that has a BPP equal or a bit higher that the one computed from the preferences.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                       \
    "- Last, if no such format is found, get the format that has the highest BPP.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      \
    "A format with alpha is only selected if Alpha is checked (or if the codec only has formats with alpha).\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           \
    "The selected pixel coding, bit depth, and BPP are displayed in the Selected Pixel Coding, Bit Depth, and BPP parameters.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          \
    "\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "The recommended Codec/Container configurations for encoding digital intermediates are (see also https://trac.ffmpeg.org/wiki/Encode/VFX):\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         \
    "- ProRes inside QuickTime: all ProRes profiles are 10-bit and are intra-frame (each frame is encoded separately). ProRes 4444 and 4444 XQ can also encode the alpha channel.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      \
    "- Avid DNxHR inside QuickTime: the codec is intra-frame. DNxHR profiles are resolution-independent and are available with 8-bit or 10-bit depth. The alpha channel cannot be encoded.\n" \
    "- Uncompressed inside QuickTime: v210 (10-bit 4:2:2, even widths only), or raw (rawvideo), whose pixel format is selected with the Pref. Pixel Coding, Bit Depth and Alpha params among the ones QuickTime has a tag for: 2vuy (8-bit 4:2:2), raw (8-bit RGB, or ARGB with alpha or if the width is odd), v308 (8-bit 4:4:4), v408 (8-bit 4:4:4:4) and v410 (10-bit 4:4:4), which replace the v308, v408 and v410 encoders that FFmpeg 9 removed. QuickTime has no uncompressed RGB with more than 8 bits that it reads correctly (it reads b48r byte-swapped): 8-bit RGB is written, with a warning. QuickTime Player (AVFoundation) only decodes 2vuy, raw and v410 if the width is a multiple of 8, and does not decode v308 and v408. In NUT, rawvideo writes planar Y'CbCr 4:2:0, 4:2:2 or 4:4:4 (8, 10 or 16 bits, with or without alpha) or packed RGB (8 or 16 bits, with or without alpha); in AVI and Matroska, the formats of their tag tables: I420 (8-bit 4:2:0), UYVY (8-bit 4:2:2), Y210 and Y216 (10- and 16-bit 4:2:2), v308 (8-bit 4:4:4), v410 and Y416 (10- and 16-bit 4:4:4), and AYUV (8-bit 4:4:4:4); in Matroska also RGBA, and in AVI also BI_RGB (BGR, BGRA), which comes first for 8-bit 4:4:4 and alpha.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             \
    "- HEVC (hev1/libx265) inside Matroska, MP4, QuickTime or MPEG-TS and Output Quality set to Lossless or Perceptually Lossless. libx265 supports 8-bit, 10-bit and 12-bit depth (if libx265 was compiled with high bit depth support). Lossless may not be playable in real-time for high resolutions. Set the Encoding Speed to Ultra Fast for faster encoding but worse compression, or Very Slow for best compression.\n" /*"- Photo JPEG inside MP4 (or QuickTime) and Global Quality set to 1: intra-frame and 8-bit. qscale=1 ensure almost lossless encoding.\n"*/ /*"- H.264 (avc1/libx264/libx264rgb) inside MP4 or QuickTime and Output Quality set to Lossless or Perceptually Lossless: 10-bit(*), and can be made intra-frame by setting Keyframe Interval to 1 and Max B-Frames to 0. Lossless may not be playable in real-time for high resolutions. Set the Encoding Speed to Ultra Fast for faster encoding but worse compression, or Very Slow for best compression.\n"*/ /*"\n"*/ /*"(*) The H.264 output may be 8-bit if libx264 was not compiled with 10-bit support. Check the information displayed by clicking on the Show Avail. button.\n"*/ \
    "\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "To write videos intended for distribution (as media files or for streaming), the most popular codecs are mp4v (mpeg4 or libxvid), avc1 (libx264), H264 (libopenh264), hev1 (libx265), VP80 (libvpx) and VP90 (libvpx-vp9). The quality of mp4v may be set using the Global Quality parameter (between 1 and 31, 1 being the highest quality), and the quality of avc1, hev1, VP80 and VP90 may be set using the Output Quality parameter. More information can be found at https://trac.ffmpeg.org/wiki#Encoding\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "If the output video should be encoded with specific FFmpeg options, such as a given pixel format or encoding option, it is better to write the output as individual frames in an image format that has a sufficient bit depth, and to encode the set of individual frames to a video using the command-line ffmpeg tool.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          \
    "\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "The settings for the \"Global Quality\" and \"Quality\" parameters may have different meanings for different codecs. See http://slhck.info/video/2017/02/24/vbr-settings.html for a summary of recommended values. Using these settings should be preferred over constant bitrate-based encoding, as it usually gives a much better result.\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                       \
    "\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  \
    "Adding audio\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      \
    "If synchronized audio is available as a separate file, encoded with the right codec, it can be easily added to the video using a command like: ffmpeg -i input.mp4 -i input.mp3 -c copy -map 0:0 -map 1:0 output.mp4 (in this example, input.mp4 contains the video, input.mp3 contains the audio, and output.mp4 co,ntains both tracks).\n"                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         \
    "This command does not re-encode the video or audio, but simply copies the data from each source file and places it in separate streams in the output."

#define kPluginIdentifier "fr.inria.openfx.WriteFFmpeg"
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 6 // Increment this when you have fixed a bug or made it faster.
#define kPluginEvaluation 0 // plugin quality from 0 (bad) to 100 (perfect) or -1 if not evaluated

#define kSupportsRGBA true
#define kSupportsRGB true
#define kSupportsAlpha false
#define kSupportsXY false

#define kParamFormat "format"
#define kParamFormatLabel "Container"
#define kParamFormatHint "Output format/container."

#define kParamCodec "codec"
#define kParamCodecName "Codec"
#define kParamCodecHint "Output codec used for encoding. "                                                                     \
                        "The general recommendation is to write either separate frames (using WriteOIIO), "                    \
                        "or an uncompressed video format, or a \"digital intermediate\" format (ProRes, DNxHD), "              \
                        "and to transcode the output and mux with audio with a separate tool (such as the ffmpeg or mencoder " \
                        "command-line tools).\n"                                                                               \
                        "The FFmpeg encoder codec name is given between brackets at the end of each codec description.\n"      \
                        "Uncompressed in QuickTime: v210 needs an even width. QuickTime Player (AVFoundation) only decodes "    \
                        "rawvideo (2vuy, raw, v410) if the width is a multiple of 8 pixels (v210 pads its rows, so any even "  \
                        "width works), and does not decode v308 and v408 (FFmpeg reads all of them).\n"                        \
                        "Hardware encoders (e.g. h264_videotoolbox, hevc_nvenc, h264_qsv, h264_amf) are at the end of the "    \
                        "menu, if this FFmpeg has them. They are faster, but only open on a computer that has a device and "  \
                        "driver that they support, and their output differs between devices. When the selected one does not " \
                        "open here without the Codec Options, a warning says so (Hardware Encoders... checks all of them), "   \
                        "and with Software Fallback a render whose device is not available uses a software encoder of the "  \
                        "same codec instead. The H.264, HEVC and AV1 ones "     \
                        "take the Bitrate, Quality (min/max quantizer), Keyframe Interval and Max B-Frames settings (not all " \
                        "of them read each one); prores_videotoolbox takes none of them, and its profile is set in the Codec " \
                        "Options (e.g. profile=hq). Their quality modes are options of each encoder, set in the Codec Options " \
                        "with Bitrate set to 0 (e.g. global_quality=65, from 0 to 100, for VideoToolbox H.264 and HEVC, cq=23 " \
                        "for NVENC, global_quality=25 for the constant quality mode of QSV, from 1 to 51): see the FFmpeg "     \
                        "documentation of the encoder. They are given Y'CbCr only (the RGB Pref. Pixel Coding gives a Y'CbCr "     \
                        "format), and may drop the alpha channel, which a warning then says (e.g. hevc_videotoolbox only "  \
                        "writes it with alpha_quality=0.5 or another value above 0 in the Codec Options, and not at all in " \
                        "some macOS virtual machines). With Alpha "     \
                        "checked, hevc_videotoolbox is given an 8-bit format (instead of 10-bit), even if it writes no alpha.\n" \
                        "Please refer to the FFmpeg documentation http://ffmpeg.org/ffmpeg-codecs.html for codec options."

// a string param holding the short name of the codec (used to disambiguiate the codec choice when using different
// versions of FFmpeg)
#define kParamCodecShortName "codecShortName"
#define kParamCodecShortNameLabel "Codec Name"
#define kParamCodecShortNameHint "The codec used when the writer was configured. If this parameter is visible, this means that this codec may not be supported by this version of the plugin."

#define kParamFPS "fps"
#define kParamFPSLabel "FPS"
#define kParamFPSHint "File frame rate"

#define kParamFieldOrder "fieldOrder"
#define kParamFieldOrderLabel "Field Order"
#define kParamFieldOrderHint                                                                                                  \
    "The field order of the video. The images are written as they are: each image holds both fields, interleaved "  \
    "(WriteFFmpeg does not interlace them). With Top Field First or Bottom Field First, the stream is marked interlaced "   \
    "(e.g. the 'fiel' atom in QuickTime), and the encoders that can code interlaced pictures (e.g. DNxHD, ProRes, H.264, "  \
    "MPEG-2) code each image as two fields: the DNxHD Codec Profiles then write their 1080i compression IDs. DNxHR has no " \
    "interlaced profile. An encoder that can not code interlaced pictures (e.g. mjpeg, mpeg1video, h263p) codes each "   \
    "image as one picture, and the stream is only marked interlaced: with a warning if it refuses the flags of field "  \
    "coding, without one if it takes and ignores them (e.g. some HEVC, VP9 and AV1 encoders); png writes Adam7-interlaced " \
    "images. The images are converted to the pixel format of the encoder (and resized for DNxHD) field by field, so "  \
    "the number of lines must be even (a multiple of 4 with 4:2:0 chroma). The top field holds the first line of the " \
    "image (from the top).\n"                               \
    "If the input is interlaced (its field order is set by the host), the Field Order must not be Progressive."
#define kParamFieldOrderOptionProgressive "Progressive", "Progressive video (no fields).", "progressive"
#define kParamFieldOrderOptionTFF "Top Field First", "Interlaced video, the top field first (e.g. 1080i HD).", "tff"
#define kParamFieldOrderOptionBFF "Bottom Field First", "Interlaced video, the bottom field first (e.g. NTSC DV).", "bff"
enum FieldOrderEnum {
    eFieldOrderProgressive = 0,
    eFieldOrderTFF,
    eFieldOrderBFF,
};

#define kParamPrefPixelCoding "prefPixelCoding"
#define kParamPrefPixelCodingLabel "Pref. Pixel Coding", "Preferred pixel coding."
#define kParamPrefPixelCodingOptionYUV420 "YUV420", "1 Cr & Cb sample per 2x2 Y samples.", "yuv420"
#define kParamPrefPixelCodingOptionYUV422 "YUV422", "1 Cr & Cb sample per 2x1 Y samples.", "yuv422"
#define kParamPrefPixelCodingOptionYUV444 "YUV444", "1 Cr & Cb sample per Y sample.", "yuv444"
#define kParamPrefPixelCodingOptionRGB "RGB", "Separate r, g, b.", "rgb"
#define kParamPrefPixelCodingOptionXYZ "XYZ", "CIE XYZ compressed with gamma=2.6, used for Digital Cinema.", "xyz"
enum PrefPixelCodingEnum {
    ePrefPixelCodingYUV420 = 0, // 1 Cr & Cb sample per 2x2 Y samples
    ePrefPixelCodingYUV422, // 1 Cr & Cb sample per 2x1 Y samples
    ePrefPixelCodingYUV444, // 1 Cr & Cb sample per 1x1 Y samples
    ePrefPixelCodingRGB, // RGB
    ePrefPixelCodingXYZ, // XYZ
};

#define kParamPrefBitDepth "prefBitDepth"
#define kParamPrefBitDepthLabel "Bit Depth", "Preferred bit depth (number of bits per component)."
enum PrefBitDepthEnum {
    ePrefBitDepth8 = 0,
    ePrefBitDepth10,
    ePrefBitDepth12,
    ePrefBitDepth16,
};

// rawvideo, with the Pref. params that give the pixel layout of a missing encoder of a project (see
// replaceMissingCodec()).
struct MissingCodecReplacement {
    string codecShortName; // the missing encoder (v308, v408, v410 or ayuv)
    PrefPixelCodingEnum pixelCoding;
    PrefBitDepthEnum bitDepth;
    bool alpha;
};

// The replacement of codecShortName, if it is one of these encoders.
static std::optional<MissingCodecReplacement>
missingCodecReplacement(const string& codecShortName)
{
    // these encoders only took one pixel format: yuv444p, yuva444p (v408, ayuv), yuv444p10
    if (codecShortName == "v308") {
        return MissingCodecReplacement { codecShortName, ePrefPixelCodingYUV444, ePrefBitDepth8, false };
    }
    if ((codecShortName == "v408") || (codecShortName == "ayuv")) {
        return MissingCodecReplacement { codecShortName, ePrefPixelCodingYUV444, ePrefBitDepth8, true };
    }
    if (codecShortName == "v410") {
        return MissingCodecReplacement { codecShortName, ePrefPixelCodingYUV444, ePrefBitDepth10, false };
    }

    return std::nullopt;
}

// The warning about a project saved with an encoder that this FFmpeg does not have, which checkCodec() replaced by
// rawvideo (see replaceMissingCodec()), with the pixel format that rawvideo writes in the container fmt (if known).
static string
codecReplacedMessage(const MissingCodecReplacement& replacement,
                     const AVOutputFormat* fmt,
                     AVPixelFormat target)
{
    const string& oldCodec = replacement.codecShortName;
    const bool ayuv = (oldCodec == "ayuv");
    // the Pref. params of every replacement (missingCodecReplacement())
    assert(replacement.pixelCoding == ePrefPixelCodingYUV444);
    assert((replacement.bitDepth == ePrefBitDepth8) || (replacement.bitDepth == ePrefBitDepth10));
    // v308, v408 and v410: FFmpeg n8.0 libavcodec/allcodecs.c:354-359 lists them, n9.0 does not.
    // ayuv: n8.0 libavcodec/allcodecs.c does not list it.
    string msg = string("The ") + oldCodec + " encoder of this project is not available in this version of FFmpeg (FFmpeg "
        + (ayuv ? "8.0 and later do not have it" : "9 removed it") + "): the codec was replaced by rawvideo, with Pref. Pixel Coding YUV444, Bit Depth "
        + (replacement.bitDepth == ePrefBitDepth10 ? "10" : "8") + " and Alpha " + (replacement.alpha ? "checked" : "unchecked") + ".";
    const char* name = av_get_pix_fmt_name(target);
    if (fmt && fmt->name && name) {
        const char* tag = nullptr;
        if (!strcmp(fmt->name, "mov")) {
            tag = (target == AV_PIX_FMT_VYU444) ? "v308" : (target == AV_PIX_FMT_UYVA) ? "v408" : (target == AV_PIX_FMT_V30XLE) ? "v410" : nullptr;
        }
        msg += string(" In the ") + fmt->name + " container, rawvideo writes the " + name + " pixel format";
        if (tag) {
            msg += string(" with the ") + tag + " tag";
            if (oldCodec == tag) {
                msg += ", as the " + oldCodec + " encoder did";
            }
        }
        msg += ".";
    }

    return msg;
}

#define kParamPrefAlpha "enableAlpha" // enableAlpha rather than prefAlpha for backward compat
#define kParamPrefAlphaLabel "Alpha", "If checked, and the input contains alpha, formats with an alpha channel are preferred. If the movie gets no alpha channel, a premultiplied input is written as it is, over black."

#define kParamPrefShow "prefShow"
#define kParamPrefShowLabel "Show Avail.", "Show available pixel codings for this codec."

#define kParamInfoPixelFormat "infoPixelFormat"
#define kParamInfoPixelFormatLabel "Selected Pixel Coding", "Pixel coding of images passed to the encoder, chosen among the encoder's pixel formats from Pref. Pixel Coding, Bit Depth and Alpha (except where the profile sets it, as for ProRes and DNxHD): the one with the fewest bits per pixel that has at least the preferred coding and bit depth, or, if none has that bit depth, the deepest one of at least the preferred coding. If the encoder has no format of the preferred coding (or a better one), the preferred bit depth is kept, among the color formats for a color preference (not gray, palette or Bayer): of the formats of that bit depth, the best coding, then the fewest bits per pixel; if there is none, of the deeper ones, the best coding, then the smallest bit depth. Otherwise, the format closest in bits per pixel is selected. With Software Fallback, the software encoder writes the chroma subsampling, bit depth and alpha of the hardware encoder's format, shown here (for ProRes, those of the profile). An encoder may not write the alpha of a format that has it (e.g. hevc_videotoolbox writes it only with alpha_quality above 0 in the Codec Options): a warning then says that the alpha channel is dropped. Other pixel formats may be available by transcoding with ffmpeg on the command-line, as can be seen by executing 'ffmpeg --help encoder=codec_name' on the command-line."

#define kParamInfoBitDepth "infoBitDepth"
#define kParamInfoBitDepthLabel "Bit Depth", "Bit depth (number of bits per component) of the pixel format."

#define kParamInfoBPP "infoBpp"
#define kParamInfoBPPLabel "BPP", "Bits per pixel of the pixel format."

#define kParamFPSDefault 24.
// was the FPS set by the user (an edit of FPS, or Reset FPS)? Then connecting the input does not change it (#548)
#define kParamFPSSet "fpsSet"

#define kParamResetFPS "resetFps"
#define kParamResetFPSLabel "Reset FPS"
#define kParamResetFPSHint "Reset FPS from the input FPS."

#define kParamFastStart "fastStart"
#define kParamFastStartLabel "Fast Start"
#define kParamFastStartHint                                                     \
    "Write decoding critical metadata (moov atom) at beginning of the file to " \
    "allow playback when streaming."

#define kParamStartTimecode "startTimecode"
#define kParamStartTimecodeLabel "Start Timecode"
#define kParamStartTimecodeHint                                                        \
    "Timecode of the first frame of the movie, as HH:MM:SS:FF (hours, minutes, "       \
    "seconds, frames), or HH:MM:SS;FF for a drop-frame timecode (only at 29.97 fps "   \
    "and its multiples). The frame number FF must be less than the frame rate, "       \
    "rounded to the nearest integer.\n"                                                \
    "It is written as the \"timecode\" metadata of the file and of its video stream: " \
    "QuickTime (mov) and MP4 files get a timecode (tmcd) track (unless the Format "    \
    "Options contain write_tmcd=0), and other formats that support it (e.g. MXF) "     \
    "write it in their own way. A tmcd track can not have a timecode above 255 fps.\n" \
    "Leave empty to write no timecode."

#define kParamSoftwareFallback "softwareFallback"
#define kParamSoftwareFallbackLabel "Software Fallback"
#define kParamSoftwareFallbackHint                                                                                      \
    "When the hardware encoder selected in the Codec menu can not be opened at render because the device is not "      \
    "available (it does not open without the Codec Options either: no device or driver that it supports, or no free "  \
    "encoding session), encode with a software encoder of the same codec instead: the first one of the Codec menu "   \
    "(e.g. libx264 for H.264, libx265 for HEVC, and for ProRes the prores_ks entry of the hardware encoder's profile, "  \
    "the profile option of the Codec Options or the one it chooses by default), in a pixel format "                    \
    "of the chroma subsampling, bit depth and alpha of the hardware encoder's (the Info's Selected Pixel Coding; for " \
    "ProRes, the profile's), "                                                                                        \
    "and say so in a warning. It is given the settings shown for the hardware "                                        \
    "encoder (Bitrate, Quality, Keyframe Interval, Max B-Frames; with Bitrate 0, its own default rate control), but "  \
    "not the Codec Options, which are for the hardware encoder. Any other failure to open (e.g. a wrong Codec Option) " \
    "still fails the render. Uncheck to make the render fail instead. Only shown for hardware encoders."

#define kParamAdvanced "advanced"
#define kParamAdvancedLabel "Advanced"

#define kParamCRF "crf"
#define kParamCRFLabel "Output Quality"
#define kParamCRFHint "Constant Rate Factor (CRF); tradeoff between video quality and file size. Used by the encoders with a crf option, e.g. libx264 and libx264rgb (avc1), libx265 (hev1), libvpx (VP80), libvpx-vp9 (VP9) and libaom-av1 (AV1). libvpx and libaom-av1 use a 0-63 scale. Lossless (CRF 0) is only lossless with the encoders that have a lossless mode, e.g. libx264 and libvpx-vp9.\n" \
                      "Option -crf in ffmpeg."
#define kParamCRFOptionNone "None", "Use constant bit-rate rather than constant output quality", "none"
#define kParamCRFOptionLossless "Lossless", "Corresponds to CRF = 0.", "crf0"
#define kParamCRFOptionPercLossless "Perceptually Lossless", "Corresponds to CRF = 17.", "crf17"
#define kParamCRFOptionHigh "High Quality", "Corresponds to CRF = 20.", "crf20"
#define kParamCRFOptionMedium "Medium Quality", "Corresponds to CRF = 23.", "crf23"
#define kParamCRFOptionLow "Low Quality", "Corresponds to CRF = 26.", "crf26"
#define kParamCRFOptionVeryLow "Very Low Quality", "Corresponds to CRF = 29.", "crf29"
#define kParamCRFOptionLowest "Lowest Quality", "Corresponds to CRF = 32.", "crf32"
enum CRFEnum {
    eCRFNone = 0,
    eCRFLossless,
    eCRFPercLossless,
    eCRFHigh,
    eCRFMedium,
    eCRFLow,
    eCRFVeryLow,
    eCRFLowest,
};

#define kParamX26xSpeed "x26xSpeed"
#define kParamX26xSpeedLabel "Encoding Speed"
#define kParamX26xSpeedHint "Trade off performance for compression efficiency. Available for avc1 and hev1.\n" \
                            "Option -preset in ffmpeg."
#define kParamX26xSpeedOptionUltrafast "Ultra Fast", "Fast encoding, but larger file size.", "ultrafast"
#define kParamX26xSpeedOptionVeryfast "Very Fast", "", "veryfast"
#define kParamX26xSpeedOptionFaster "Faster", "", "faster"
#define kParamX26xSpeedOptionFast "Fast", "", "fast"
#define kParamX26xSpeedOptionMedium "Medium", "", "medium"
#define kParamX26xSpeedOptionSlow "Slow", "", "slow"
#define kParamX26xSpeedOptionSlower "Slower", "", "slower"
#define kParamX26xSpeedOptionVerySlow "Very Slow", "Slow encoding, but smaller file size.", "veryslow"
enum X26xSpeedEnum {
    eX26xSpeedUltrafast = 0,
    eX26xSpeedVeryfast,
    eX26xSpeedFaster,
    eX26xSpeedFast,
    eX26xSpeedMedium,
    eX26xSpeedSlow,
    eX26xSpeedSlower,
    eX26xSpeedVeryslow,
};

#define kParamQScale "qscale"
#define kParamQScaleLabel "Global Quality"
#define kParamQScaleHint "For lossy encoding, this controls image quality, from 0 to 100 (the lower, the better, 0 being near-lossless). For lossless encoding, this controls the effort and time spent at compressing more. -1 or negative value means to use the codec default or CBR (constant bit rate). Used for example by FLV1, mjp2, theo, jpeg, m2v1, mp4v MP42, 3IVD, codecs.\n" \
                         "Option -qscale in ffmpeg."

#define kParamBitrate "bitrateMbps"
#define kParamBitrateLabel "Bitrate"
#define kParamBitrateHint                                                                                                     \
    "The target bitrate the codec will attempt to reach (in Megabits/s), within the confines of the bitrate tolerance and "   \
    "quality min/max settings. Only supported by certain codecs (e.g. hev1, m2v1, MP42, 3IVD, but not mp4v, avc1 or H264).\n" \
    "Option -b in ffmpeg (multiplied by 1000000)."
#define kParamBitrateDefault 185
#define kParamBitrateMax 4000

#define kParamBitrateTolerance "bitrateToleranceMbps"
#define kParamBitrateToleranceLabel "Bitrate Tolerance"
#define kParamBitrateToleranceHint                                                                                                                                     \
    "Set video bitrate tolerance (in Megabits/s). In 1-pass mode, bitrate "                                                                                            \
    "tolerance specifies how far ratecontrol is willing to deviate from "                                                                                              \
    "the target average bitrate value. This is not related to min/max "                                                                                                \
    "bitrate. Lowering tolerance too much has an adverse effect on "                                                                                                   \
    "quality. "                                                                                                                                                        \
    "As a guideline, the minimum slider range of target bitrate/target fps is the lowest advisable setting. Anything below this value may result in failed renders.\n" \
    "Only supported by certain codecs (e.g. MP42, 3IVD, but not avc1, hev1, m2v1, mp4v or H264).\n"                                                                    \
    "A reasonable value is 5 * bitrateMbps / fps.\n"                                                                                                                   \
    "Option -bt in ffmpeg (multiplied by 1000000)."
#define kParamBitrateToleranceMax ((int)(INT_MAX / 1000000)) // tol*1000000 is stored in an int

#define kParamQuality "quality"
#define kParamQualityLabel "Quality"
#define kParamQualityHint                                                                                 \
    "The quality range the codec is allowed to vary the image data quantizer "                            \
    "between to attempt to hit the desired bitrate. The lower, the better: higher values mean increased " \
    "image degradation is possible, but with the upside of lower bit rates. "                             \
    "Only supported by certain codecs (e.g. VP80, VP90, avc1, but not hev1 or mp4v).\n"                   \
    "-1 means to use the codec default.\n"                                                                \
    "Good values are 12-23 for the least quality, 6-15 for low quality, 3-7 for medium quality, "         \
    "1-3 for high quality, and 1-1 for the best quality.\n"                                               \
    "Options -qmin and -qmax in ffmpeg."

#define kParamGopSize "gopSize"
#define kParamGopSizeLabel "Keyframe Interval"
#define kParamGopSizeHint                                                                                                                                                                    \
    "The keyframe intervale, also called GOP size, specifies how many frames may be grouped together by the codec to form a compression GOP. Exercise caution "                              \
    "with this control as it may impact whether the resultant file can be opened in other packages. Only supported by "                                                                      \
    "certain codecs.\n"                                                                                                                                                                      \
    "-1 means to use the codec default if bFrames is not 0, or 1 if bFrames is 0 to ensure only intra (I) frames are produced, producing a video which is easier to scrub frame-by-frame.\n" \
    "Option -g in ffmpeg."

#define kParamBFrames "bFrames"
#define kParamBFramesLabel "Max B-Frames"
#define kParamBFramesHint                                                                                                                                                                                                                                                                        \
    "Set max number of B frames between non-B-frames. Must be an integer between -1 and 16. 0 means that B-frames are disabled. If a value of -1 is used, it will choose an automatic value depending on the encoder. Influences file size and seekability. Only supported by certain codecs.\n" \
    "-1 means to use the codec default if Keyframe Interval is not 1, or 0 if Keyframe Interval is 1 to ensure only intra (I) frames are produced, producing a video which is easier to scrub frame-by-frame.\n"                                                                                 \
    "Option -bf in ffmpeg."

#define kParamWriteNCLC "writeNCLC"
#define kParamWriteNCLCLabel "Write NCLC"
#define kParamWriteNCLCHint                                                                                            \
    "Write the NCLC codes (color primaries, transfer function and Y'CbCr matrix) of a Y'CbCr stream as the "          \
    "fn_primaries, fn_transfer_function and fn_matrix metadata of the video stream, which only the containers that "  \
    "store stream metadata keep (e.g. Matroska and NUT; QuickTime and MP4 only with the movflags use_metadata_tags). " \
    "The same codes are always written in the stream itself where the container or codec has them (e.g. the colr "   \
    "atom of QuickTime and MP4, or the VUI of H.264)."

#define kParamOptionsSyntaxHint                                                                                                              \
    "Syntax: a list of key=value pairs, separated by colons or spaces, e.g. \"g=1:bf=0\" or \"g=1 bf=0\". "                                 \
    "This is FFmpeg's own option string syntax (see av_dict_parse_string), not the ffmpeg command line: write \"g=1\", not \"-g 1\". "     \
    "Every key must be followed by '=' and a value, and values cannot be empty (\"tune preset=slow\" and \"tune= preset=slow\" are errors). " \
    "Spaces around '=' are allowed (\"g = 1\" is \"g=1\"), but a value after a space cannot contain an unquoted '='. "                    \
    "A value that contains a colon, a space or a quote must be enclosed in single quotes (inside which a backslash is literal), "          \
    "or each such character escaped with a backslash, e.g. x264-params='keyint=1:bframes=0'. Double quotes are not supported.\n"          \
    "These options are applied last, so they override the values that the plug-in sets from its own parameters. "                         \
    "Options that the encoder or muxer does not apply (unknown keys, or generic options that it ignores) are reported in a warning "      \
    "message when the render starts (which may show a dialog in interactive hosts), and the file is written without them. "              \
    "An option that has an invalid value, or a syntax error, makes the render fail."

#define kParamCodecOptions "codecOptions"
#define kParamCodecOptionsLabel "Codec Options"
#define kParamCodecOptionsHint                                                                                                                   \
    "Extra options for the video encoder, passed to avcodec_open2(). Both generic options (e.g. g, bf, b, qmin, flags) and the private "       \
    "options of the selected encoder (e.g. preset, tune, crf, x264-params for libx264; vendor for prores_ks) are accepted. "                    \
    "See https://ffmpeg.org/ffmpeg-codecs.html for the list of options. They override the options set by the plug-in, "                        \
    "e.g. g overrides Keyframe Interval, bf overrides Max B-Frames, b overrides Bitrate, and crf overrides Output Quality. "                    \
    "Settings that FFmpeg's encoders mishandle are corrected, with a warning: bf for an encoder that cannot delay frames (e.g. libxvid, "    \
    "which would lose the last frames), and for dnxhd a qmax above 256 (a frame that needs more then fails to encode) or mbd=rd in 10 bits.\n" kParamOptionsSyntaxHint

#define kParamFormatOptions "formatOptions"
#define kParamFormatOptionsLabel "Format Options"
#define kParamFormatOptionsHint                                                                                                                  \
    "Extra options for the muxer (container format), passed to avformat_init_output()/avformat_write_header(), "                                \
    "e.g. \"movflags=+frag_keyframe\" or \"write_tmcd=0\" for QuickTime/MP4. "                                                                   \
    "See https://ffmpeg.org/ffmpeg-formats.html for the list of options. They override the options set by the plug-in. "                       \
    "The plug-in sets movflags to write_colr (plus faststart if Fast Start is checked): a movflags value that starts with + or - is "          \
    "appended to these flags (e.g. \"movflags=+frag_keyframe\" keeps write_colr), any other value replaces them.\n" kParamOptionsSyntaxHint

#define kParamLibraryInfo "libraryInfo"
#define kParamLibraryInfoLabel "FFmpeg Info...", "Display information about the underlying library."

#define kParamHardwareEncoders "hardwareEncoders"
#define kParamHardwareEncodersLabel "Hardware Encoders..."
#define kParamHardwareEncodersHint                                                                                     \
    "Check which hardware encoders in the Codec menu can be used on this computer: each one is opened once, without " \
    "the Codec Options, and reported as available or unavailable, with FFmpeg's reason. A driver that hangs or "       \
    "crashes when its encoder is opened also hangs or crashes the host here, as it would at render."

// Removed from panel - should never have been exposed as very low level control.
#if OFX_FFMPEG_MBDECISION
#define kParamMBDecision "mbDecision"
#endif

#define kProresCodec "prores_ks"
#define kProresProfileProxy 0
#define kProresProfileProxyName "Apple ProRes 422 Proxy"
#define kProresProfileProxyFourCC "apco"
#define kProresProfileLT 1
#define kProresProfileLTName "Apple ProRes 422 LT"
#define kProresProfileLTFourCC "apcs"
#define kProresProfileSQ 2
#define kProresProfileSQName "Apple ProRes 422"
#define kProresProfileSQFourCC "apcn"
#define kProresProfileHQ 3
#define kProresProfileHQName "Apple ProRes 422 HQ"
#define kProresProfileHQFourCC "apch"
#define kProresProfile4444 4
#define kProresProfile4444Name "Apple ProRes 4444"
#define kProresProfile4444FourCC "ap4h"
#define kProresProfile4444XQ 5
#define kProresProfile4444XQName "Apple ProRes 4444 XQ"
#define kProresProfile4444XQFourCC "ap4x"

// Valid DNxHD profiles, as FFmpeg's dnxhd encoder prints them when no compression ID (CID) matches
// (ff_dnxhd_print_profiles(), libavcodec/dnxhddata.c:1157, from dnxhd_cid_table, dnxhddata.c:937; the same list in
// n8.0, n9.0.2 and n9.1). FFmpeg neither checks nor prints the frame rate (ba79a101a2, "lavc/dnxhddata: Do not print
// frame rates with supported profiles"): the frame rates in the profile hints are only Avid's names, see
// dnxhdBitrateMbps(). The yuv444p10/gbrp10 entries are CID 1256 (DNxHD 444), which ff_dnxhd_find_cid() never selects.
// Frame size: 1920x1080p; bitrate: 175Mbps; pixel format: yuv422p10
// Frame size: 1920x1080p; bitrate: 185Mbps; pixel format: yuv422p10
// Frame size: 1920x1080p; bitrate: 365Mbps; pixel format: yuv422p10
// Frame size: 1920x1080p; bitrate: 440Mbps; pixel format: yuv422p10
// Frame size: 1920x1080p; bitrate: 115Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 120Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 145Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 240Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 290Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 175Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 185Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 220Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 365Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 440Mbps; pixel format: yuv422p
// Frame size: 1920x1080i; bitrate: 185Mbps; pixel format: yuv422p10
// Frame size: 1920x1080i; bitrate: 220Mbps; pixel format: yuv422p10
// Frame size: 1920x1080i; bitrate: 120Mbps; pixel format: yuv422p
// Frame size: 1920x1080i; bitrate: 145Mbps; pixel format: yuv422p
// Frame size: 1920x1080i; bitrate: 185Mbps; pixel format: yuv422p
// Frame size: 1920x1080i; bitrate: 220Mbps; pixel format: yuv422p
// Frame size: 1440x1080i; bitrate: 120Mbps; pixel format: yuv422p
// Frame size: 1440x1080i; bitrate: 145Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 90Mbps; pixel format: yuv422p10
// Frame size: 1280x720p; bitrate: 180Mbps; pixel format: yuv422p10
// Frame size: 1280x720p; bitrate: 220Mbps; pixel format: yuv422p10
// Frame size: 1280x720p; bitrate: 90Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 110Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 180Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 220Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 60Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 75Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 120Mbps; pixel format: yuv422p
// Frame size: 1280x720p; bitrate: 145Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 36Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 45Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 75Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 90Mbps; pixel format: yuv422p
// Frame size: 1920x1080p; bitrate: 350Mbps; pixel format: yuv444p10, gbrp10
// Frame size: 1920x1080p; bitrate: 390Mbps; pixel format: yuv444p10, gbrp10
// Frame size: 1920x1080p; bitrate: 440Mbps; pixel format: yuv444p10, gbrp10
// Frame size: 1920x1080p; bitrate: 730Mbps; pixel format: yuv444p10, gbrp10
// Frame size: 1920x1080p; bitrate: 880Mbps; pixel format: yuv444p10, gbrp10
// Frame size: 960x720p; bitrate: 42Mbps; pixel format: yuv422p
// Frame size: 960x720p; bitrate: 60Mbps; pixel format: yuv422p
// Frame size: 960x720p; bitrate: 75Mbps; pixel format: yuv422p
// Frame size: 960x720p; bitrate: 115Mbps; pixel format: yuv422p
// Frame size: 1440x1080p; bitrate: 63Mbps; pixel format: yuv422p
// Frame size: 1440x1080p; bitrate: 84Mbps; pixel format: yuv422p
// Frame size: 1440x1080p; bitrate: 100Mbps; pixel format: yuv422p
// Frame size: 1440x1080p; bitrate: 110Mbps; pixel format: yuv422p
// Frame size: 1440x1080i; bitrate: 80Mbps; pixel format: yuv422p
// Frame size: 1440x1080i; bitrate: 90Mbps; pixel format: yuv422p
// Frame size: 1440x1080i; bitrate: 100Mbps; pixel format: yuv422p
// Frame size: 1440x1080i; bitrate: 110Mbps; pixel format: yuv422p

#define AVID_DNXHD_422_440X_NAME "DNxHD 422 10-bit 440Mbit"
#define AVID_DNXHD_422_220X_NAME "DNxHD 422 10-bit 220Mbit"
#define AVID_DNXHD_422_220_NAME "DNxHD 422 8-bit 220Mbit"
#define AVID_DNXHD_422_145_NAME "DNxHD 422 8-bit 145Mbit"
#define AVID_DNXHD_422_36_NAME "DNxHD 422 8-bit 36Mbit"

#define kParamDNxHDCodecProfile "DNxHDCodecProfile"
#define kParamDNxHDCodecProfileLabel "DNxHD Codec Profile"
#define kParamDNxHDCodecProfileHint "Only for the Avid DNxHD codec, select the target bit rate for the encoded movie. DNxHD only encodes 1920x1080 and 1280x720 (DNxHD 440x and 36: 1920x1080 only), and the stream is resized to 1920x1080 if its size is neither; its bitrate depends on the frame rate. With the Field Order Top or Bottom Field First, DNxHD 220x, 220 and 145 write 1920x1080i (1080i/50 at 25 fps, 1080i/59.94 at 29.97 fps). DNxHD 145 also writes the thin-raster HDV sizes 1440x1080 (progressive or interlaced) and 960x720 as they are (their pixel aspect ratio, 4/3, is the one of the input); the other DNxHD profiles resize them to 1920x1080. DNxHR is resolution-independent and progressive, but FFmpeg's encoder needs at least 256x120 pixels.\nA frame that does not fit in the bit rate (e.g. noise in DNxHR 444) fails to encode. A qmax above 256 in Codec Options is reduced to 256 (FFmpeg's encoder may crash above it; a frame that needs more then fails to encode), and mbd=rd is ignored in 10 bits (FFmpeg's encoder damages the image with it)."
// The smallest image FFmpeg's dnxhd encoder accepts (libavcodec/dnxhdenc.c:406-410 at n9.1, :407-411 at n8.0)
constexpr int kDNxHRMinWidth = 256;
constexpr int kDNxHRMinHeight = 120;
// The largest qmax with which FFmpeg's dnxhd encoder can not abort (see correctEncoderSettings(), #267, #330)
constexpr int kDNxHDMaxQmax = 256;
#define kParamDNxHDCodecProfileOptionHR444 "DNxHR 444", "DNxHR 4:4:4 (10 bit, RGB, 4.5:1 compression)", "dnxhr444"
#define kParamDNxHDCodecProfileOptionHR444YUV "DNxHR 444 Y'CbCr", "DNxHR 4:4:4 (10 bit, Y'CbCr 4:4:4 with the BT.709 matrix, 4.5:1 compression). DNxHR 444 is RGB.", "dnxhr444yuv"
#define kParamDNxHDCodecProfileOptionHRHQX "DNxHR HQX", "DNxHR High Quality (10 bit, 4:2:2 chroma sub-sampling, 5.5:1 compression)", "dnxhrhqx"
#define kParamDNxHDCodecProfileOptionHRHQ "DNxHR HQ", "DNxHR High Quality (8 bit, 4:2:2 chroma sub-sampling, 4.5:1 compression)", "dnxhrhq"
#define kParamDNxHDCodecProfileOptionHRSQ "DNxHR SQ", "DNxHR Standard Quality (8 bit, 4:2:2 chroma sub-sampling, 7:1 compression)", "dnxhrsq"
#define kParamDNxHDCodecProfileOptionHRLB "DNxHR LB", "DNxHR Low Bandwidth (8 bit, 4:2:2 chroma sub-sampling, 22:1 compression)", "dnxhrlb"
#define kParamDNxHDCodecProfileOption440x AVID_DNXHD_422_440X_NAME, "10 bit, 4:2:2, 1920x1080 only: the same stream as DNxHD 220x in 1080p (CID 1235), which is 440x in 1080p/59.94 or 1080p/60. FFmpeg cannot write DNxHD 444 (CID 1256, 880 Mbit/s in 1080p/60): use DNxHR 444.", "dnxhd422_440x"
#define kParamDNxHDCodecProfileOption220x AVID_DNXHD_422_220X_NAME, "10 bit, 4:2:2. 1080p (CID 1235): 175x in 1080p/23.976 or 1080p/24, 185x in 1080p/25, 220x in 1080p/29.97 or 1080p/30, 365x in 1080p/50, 440x in 1080p/59.94 or 1080p/60. 720p (CID 1250): 90x in 720p/23.976 to 720p/25, 110x in 720p/29.97 or 720p/30, 175x in 720p/50, 220x in 720p/59.94 or 720p/60", "dnxhd422_220x"
#define kParamDNxHDCodecProfileOption220 AVID_DNXHD_422_220_NAME, "8 bit, 4:2:2. 1080p (CID 1238): 175 in 1080p/23.976 or 1080p/24, 185 in 1080p/25, 220 in 1080p/29.97 or 1080p/30, 365 in 1080p/50, 440 in 1080p/59.94 or 1080p/60. 720p (CID 1251): 90 in 720p/23.976 to 720p/25, 110 in 720p/29.97 or 720p/30, 175 in 720p/50, 220 in 720p/59.94 or 720p/60", "dnxhd422_220"
#define kParamDNxHDCodecProfileOption145 AVID_DNXHD_422_145_NAME, "8 bit, 4:2:2. 1080p (CID 1237): 115 in 1080p/23.976 or 1080p/24, 120 in 1080p/25, 145 in 1080p/29.97 or 1080p/30, 240 in 1080p/50, 290 in 1080p/59.94 or 1080p/60. 720p (CID 1252): 60 in 720p/23.976 to 720p/25, 75 in 720p/29.97 or 720p/30, 115 in 720p/50, 145 in 720p/59.94 or 720p/60", "dnxhd422_145"
#define kParamDNxHDCodecProfileOption36 AVID_DNXHD_422_36_NAME, "8 bit, 4:2:2, 1920x1080 only (CID 1253): 36 in 1080p/23.976 to 1080p/25, 45 in 1080p/29.97 or 1080p/30, 75 in 1080p/50, 90 in 1080p/59.94 or 1080p/60. In 720p, use DNxHD 145.", "dnxhd422_36"

enum DNxHDCodecProfileEnum {
    eDNxHDCodecProfileHR444,
    eDNxHDCodecProfileHRHQX,
    eDNxHDCodecProfileHRHQ,
    eDNxHDCodecProfileHRSQ,
    eDNxHDCodecProfileHRLB,
    eDNxHDCodecProfile440x,
    eDNxHDCodecProfile220x,
    eDNxHDCodecProfile220,
    eDNxHDCodecProfile145,
    eDNxHDCodecProfile36,
    // #315: after the others, so that the indices of the options of WriteFFmpeg 1.3 do not change
    eDNxHDCodecProfileHR444YUV,
};

// Is the profile one of DNxHR, which is resolution-independent?
static bool
isDNxHR(DNxHDCodecProfileEnum profile)
{
    switch (profile) {
    case eDNxHDCodecProfileHR444:
    case eDNxHDCodecProfileHR444YUV:
    case eDNxHDCodecProfileHRHQX:
    case eDNxHDCodecProfileHRHQ:
    case eDNxHDCodecProfileHRSQ:
    case eDNxHDCodecProfileHRLB:
        return true;
    case eDNxHDCodecProfile440x:
    case eDNxHDCodecProfile220x:
    case eDNxHDCodecProfile220:
    case eDNxHDCodecProfile145:
    case eDNxHDCodecProfile36:
        break;
    }

    return false;
}

// The name of a DNxHD profile (not DNxHR), as in the DNxHD Codec Profile menu.
static const char*
dnxhdProfileName(DNxHDCodecProfileEnum profile)
{
    switch (profile) {
    case eDNxHDCodecProfile440x:
        return AVID_DNXHD_422_440X_NAME;
    case eDNxHDCodecProfile220x:
        return AVID_DNXHD_422_220X_NAME;
    case eDNxHDCodecProfile220:
        return AVID_DNXHD_422_220_NAME;
    case eDNxHDCodecProfile145:
        return AVID_DNXHD_422_145_NAME;
    case eDNxHDCodecProfile36:
        return AVID_DNXHD_422_36_NAME;
    case eDNxHDCodecProfileHR444:
    case eDNxHDCodecProfileHR444YUV:
    case eDNxHDCodecProfileHRHQX:
    case eDNxHDCodecProfileHRHQ:
    case eDNxHDCodecProfileHRSQ:
    case eDNxHDCodecProfileHRLB:
        break;
    }

    return "DNxHR";
}

// #305: the bitrate (in Mbit/s) that makes FFmpeg's dnxhd encoder use the compression ID (CID) of a DNxHD profile.
// FFmpeg's encoder only uses the bitrate to choose the CID: ff_dnxhd_find_cid() (libavcodec/dnxhddata.c:1127, the
// same in n8.0, n9.0.2 and n9.1) returns the first CID of the frame size, interlacing (AV_CODEC_FLAG_INTERLACED_DCT)
// and bit depth (8 for yuv422p, 10 for yuv422p10) whose bit_rates (dnxhd_cid_table, dnxhddata.c:937) contain
// bit_rate / 1000000, and avcodec_open2() fails if there is none. It never checks the frame rate: the bitrate of the
// stream is the frame size of the CID times the frame rate (SMPTE ST 2019-1:2016, section 7.1 and Table C.1). The
// bitrates below are those of FFmpeg's bit_rates, by frame rate; the hints use Avid's names (the table "Avid DNxHD
// family of mastering resolutions" in "Avid DNxHD Technology", 2012, p. 9,
// https://web.archive.org/web/20160304091149/http://www.avid.com/static/resources/US/documents/DNxHD.pdf).
// FFmpeg lists no 220 for CID 1235 and no 110 for CID 1250 (the 29.97 fps bitrates): another bitrate of the same CID
// gives the same stream. The CIDs of each profile:
// - 1080p: the full-raster CIDs 1235, 1238, 1237 and 1253; 720p: 1250, 1251 and 1252;
// - 1080i (#332): 1241 (10 bit), 1243 and 1242 (8 bit), at 25 fps (1080i/50) or 29.97 fps (1080i/59.94);
// - thin raster (#314, the HDV raster sizes of SMPTE ST 2019-1 Table C.1, whose pixels are 4/3 wide): only the 8-bit
//   CIDs 1244 (1440x1080i, the same bitrates as 1242), 1259 (1440x1080p) and 1258 (960x720p). They are written by
//   DNxHD 145, the profile of CID 1244; FFmpeg's encoder only writes CID 1260 (1440x1080i, the other thin-raster
//   CID) with strict_std_compliance at experimental (DNXHD_MBAFF, dnxhddata.c:1143-1147).
//   FFmpeg's bit_rates of CID 1259 and 1258 do not follow the frame rate: the closest ones are used.
struct DNxHDCidEntry {
    DNxHDCodecProfileEnum profile;
    int width;
    int height;
    bool interlaced;
    int cid;
    std::array<int, 5> mbps; // at 23.976/24, 25, 29.97/30, 50 and 59.94/60 fps
};
static const DNxHDCidEntry kDNxHDCids[] = {
    { eDNxHDCodecProfile440x, 1920, 1080, false, 1235, { 175, 185, 185, 365, 440 } },
    { eDNxHDCodecProfile220x, 1920, 1080, false, 1235, { 175, 185, 185, 365, 440 } },
    { eDNxHDCodecProfile220x, 1280, 720, false, 1250, { 90, 90, 90, 180, 220 } },
    { eDNxHDCodecProfile220x, 1920, 1080, true, 1241, { 185, 185, 220, 220, 220 } },
    { eDNxHDCodecProfile220, 1920, 1080, false, 1238, { 175, 185, 220, 365, 440 } },
    { eDNxHDCodecProfile220, 1280, 720, false, 1251, { 90, 90, 110, 180, 220 } },
    { eDNxHDCodecProfile220, 1920, 1080, true, 1243, { 185, 185, 220, 220, 220 } },
    { eDNxHDCodecProfile145, 1920, 1080, false, 1237, { 115, 120, 145, 240, 290 } },
    { eDNxHDCodecProfile145, 1280, 720, false, 1252, { 60, 60, 75, 120, 145 } },
    { eDNxHDCodecProfile145, 1920, 1080, true, 1242, { 120, 120, 145, 145, 145 } },
    { eDNxHDCodecProfile145, 1440, 1080, true, 1244, { 120, 120, 145, 145, 145 } },
    { eDNxHDCodecProfile145, 1440, 1080, false, 1259, { 84, 84, 100, 110, 110 } },
    { eDNxHDCodecProfile145, 960, 720, false, 1258, { 42, 42, 60, 75, 115 } },
    { eDNxHDCodecProfile36, 1920, 1080, false, 1253, { 36, 36, 45, 75, 90 } },
};

// The CID of a DNxHD profile in this size and interlacing (see kDNxHDCids), or nullptr if there is none (and for the
// DNxHR profiles, which are resolution-independent: their CID is chosen by the profile option).
static const DNxHDCidEntry*
dnxhdCid(DNxHDCodecProfileEnum profile,
         int width,
         int height,
         bool interlaced)
{
    for (const DNxHDCidEntry& e : kDNxHDCids) {
        if ((e.profile == profile) && (e.width == width) && (e.height == height) && (e.interlaced == interlaced)) {
            return &e;
        }
    }

    return nullptr;
}

// Does a DNxHD profile have a CID in this interlacing, in any size?
static bool
dnxhdHasInterlacing(DNxHDCodecProfileEnum profile,
                    bool interlaced)
{
    for (const DNxHDCidEntry& e : kDNxHDCids) {
        if ((e.profile == profile) && (e.interlaced == interlaced)) {
            return true;
        }
    }

    return false;
}

// The bitrate (in Mbit/s) of a CID at the frame rate frameRate (rounded down).
static int
dnxhdBitrateMbps(const DNxHDCidEntry& cid,
                 int frameRate)
{
    size_t i = 0; // 23.976 or 24 fps
    if (frameRate > 50) {
        i = 4;
    } else if (frameRate >= 40) {
        i = 3;
    } else if (frameRate > 25) {
        i = 2;
    } else if (frameRate == 25) {
        i = 1;
    }

    return cid.mbps[i];
}

#define kParamDNxHDEncodeVideoRange "DNxHDEncodeVideoRange"
#define kParamDNxHDEncodeVideoRangeLabel "DNxHD Output Range"
#define kParamDNxHDEncodeVideoRangeHint                                                                              \
    "When encoding using DNxHD this is used to select between full scale data range "                                \
    "and 'video/legal' data range.\nFull scale data range is 0-255 for 8-bit and 0-1023 for 10-bit. "                \
    "'Video/legal' data range is a reduced range, 16-235 (luma) and 16-240 (chroma) for 8-bit, "                     \
    "and 64-940 (luma) and 64-960 (chroma) for 10-bit.\n"                                                            \
    "The pixel values are written in this range, and the stream is tagged with it (in the ACLR atom in QuickTime). " \
    "Full Range writes full-range samples tagged as \"RGB\" in the ACLR atom, which is how FFmpeg reads them back, " \
    "but FFmpeg's DNxHD encoder only declares the legal range, and Avid tools may expect legal-range samples.\n"     \
    "DNxHR 444 is written as RGB, which is always full range (DNxHR 444 Y'CbCr is written in this range)."
#define kParamDNxHDEncodeVideoRangeOptionFull "Full Range", "", "full"
#define kParamDNxHDEncodeVideoRangeOptionVideo "Video Range", "", "video"

#define kParamHapFormat "HapFormat"
#define kParamHapFormatLabelText "Hap Format"
#define kParamHapFormatLabel kParamHapFormatLabelText, "Only for the Hap codec, select the target format."
#define kParamHapFormatOptionHap "Hap 1", "DXT1 textures (FourCC Hap1)", "hap"
#define kHapAlphaLabel "Hap Alpha"
#define kHapFormatOptionAlpha "hap_alpha" // the value of the "format" option of the encoder
#define kParamHapFormatOptionHapAlpha kHapAlphaLabel, "DXT5 textures (FourCC Hap5)", kHapFormatOptionAlpha
#define kParamHapFormatOptionHapQ "Hap Q", "DXT5-YCoCg textures (FourCC HapY)", "hap_q"
enum HapFormatEnum {
    eHapFormatHap = 0,
    eHapFormatHapAlpha,
    eHapFormatHapQ,
};

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)

// A bitrate in Mbit/s (a param, at least 0) in bit/s, as an int64_t (AVCodecContext::bit_rate, rc_max_rate), clamped to
// [0, INT_MAX kbit/s] before the conversion: some encoders (e.g. libx264) take the bitrate in kbit/s as an int, and
// fail ("Invalid argument") above.
static int64_t
bitrateToInt64(double mbps)
{
    const double bps = mbps * 1000000;
    const double maxBps = (double)INT_MAX * 1000.;
    if ((bps > 0.) && (bps < maxBps)) {
        return (int64_t)bps;
    }

    // bps <= 0, or NaN, which fails every comparison (not a NaN test, as in clampToInt())
    return (bps >= maxBps) ? (int64_t)maxBps : 0;
}

// Trap fractional frame rates so that they can be specified correctly
// in a QuickTime movie. The rational number representation of fractional
// frame rates is 24000/1001, 30000/1001, 60000/1001, etc.
// WARNING: There are some big assumptions here. The assumption is
//          that by specifying 23.98, 29.97 on the UI the intended
//          frame rate is 24/1.001, 30/1.001, etc. so the frame rate
//          is corrected here.
// The NTSC rates of SMPTE ST 12-1 and ST 12-3 (47.952, 95.904, 119.88 and 239.76, which are 48, 96,
// 120 and 240 divided by 1.001) are corrected too: av_d2q() would give e.g. 2997/25 for 119.88.
// The host gives the frame rate as a double (kOfxImageEffectPropFrameRate), which may be either the
// rounded value (119.88) or the exact one (119.88011988...).
// This is the frame rate of the video stream (AVStream::avg_frame_rate).
static AVRational
frameRateFromFps(double fps)
{
    AVRational frame_rate;
    if (((23.969 < fps) && (fps < 23.981)) || ((29.969 < fps) && (fps < 29.981)) || ((59.939 < fps) && (fps < 59.941)) ||
        ((47.951 < fps) && (fps < 47.953)) || ((95.903 < fps) && (fps < 95.905)) || ((119.879 < fps) && (fps < 119.881)) || ((239.759 < fps) && (fps < 239.761))) {
        frame_rate.num = std::ceil(fps) * 1000;
        frame_rate.den = 1001;
    } else {
        // integers are represented exactly as float, so most of the time the denominator will be 1
        frame_rate = av_d2q(fps, INT_MAX);
    }
    return frame_rate;
}

// The minimum bitrate tolerance (in Mbit/s), bitrate / min(fps, 4) rounded up to 1 bit/s, from ffserver.c
// (bit_rate_tolerance = FFMAX(bit_rate / 4, bit_rate * time_base)). The frame rate param may be 0: bitrate / 0 was inf
// (or NaN for a bitrate of 0), converted to int. A frame rate of 0 or less gives bitrate / 4, and the result is at
// most maxTolerance.
static double
bitrateToleranceMin(double bitrate,
                    double fps,
                    double maxTolerance)
{
    const double divisor = ((0. < fps) && (fps < 4.)) ? fps : 4.;
    const double tolerance = std::ceil((bitrate / divisor) * 1000000) / 1000000.;

    return (tolerance < maxTolerance) ? tolerance : maxTolerance;
}

// The frame rate of the encoded video (the inverse of the codec and stream time bases).
// MPEG-4 part 2 can not have a time base denominator above 65535 (libavcodec/mpeg4videoenc.c:
// "timebase %d/%d not supported by MPEG 4 standard, the maximum admitted value for the timebase
// denominator is 65535"), e.g. 120000/1001 for 119.88 fps. The frame rate is then reduced as the
// ffmpeg CLI does (fftools/ffmpeg_filter.c: "reduce frame rate for mpeg4 to be within the spec
// limits", framerate_clip = 65535, then av_reduce(&fr.num, &fr.den, fr.num, fr.den, framerate_clip)),
// e.g. to 40999/342 for 120000/1001.
// The stream's avg_frame_rate stays the unreduced frameRateFromFps(): the mov muxer derives the
// timecode (tmcd) track from it (see configureVideoStream()).
static AVRational
clipFrameRate(AVRational rate,
              AVCodecID codecId)
{
    if (codecId == AV_CODEC_ID_MPEG4) {
        av_reduce(&rate.num, &rate.den, rate.num, rate.den, 65535);
    }

    return rate;
}

// Read 1 to maxDigits decimal digits at p (and nothing else: no sign or whitespace), and advance p.
static bool
parseDigits(const char*& p,
            int maxDigits,
            int* value)
{
    int n = 0;
    int v = 0;
    while (n < maxDigits && '0' <= *p && *p <= '9') {
        v = v * 10 + (*p - '0');
        ++p;
        ++n;
    }
    if (n == 0 || ('0' <= *p && *p <= '9')) {
        return false;
    }
    *value = v;

    return true;
}

// Does the muxer have the private option name (an AVOption of its AVClass, not an AV_OPT_TYPE_CONST)? With
// AV_OPT_SEARCH_FAKE_OBJ, av_opt_find() searches the class without a muxer instance (see encoderOption()).
static bool
muxerHasOption(const AVOutputFormat* fmt,
               const char* name)
{
    if (!fmt || !fmt->priv_class) {
        return false;
    }

    return av_opt_find(const_cast<const AVClass**>(&fmt->priv_class), name, nullptr, 0, AV_OPT_SEARCH_FAKE_OBJ) != nullptr;
}

// Parse and validate a start timecode, HH:MM:SS:FF (or HH:MM:SS;FF for drop-frame), at the given
// frame rate, using libavutil's timecode API (which is also what the muxers use to parse it).
// av_timecode_init_from_string() uses sscanf("%d") and only checks the frame rate and the drop-frame
// flag, so the syntax (digits only), the ranges of the fields, and drop-frame are checked here too.
// tmcdMuxer is the name of the output format if it writes a timecode (tmcd) track, which can not
// have a timecode above 255 fps, or null.
// On success, returns true and sets canonical to the normalized timecode (as written by
// av_timecode_make_string()); otherwise returns false and sets error.
static bool
parseTimecode(const string& str,
              AVRational rate,
              const char* tmcdMuxer,
              string* canonical,
              string* error)
{
    int hh = 0, mm = 0, ss = 0, ff = 0;
    const char* p = str.c_str();
    char c = 0;
    if (!parseDigits(p, 2, &hh) || *p++ != ':' || !parseDigits(p, 2, &mm) || *p++ != ':' || !parseDigits(p, 2, &ss) || ((c = *p++) != ':' && c != ';') || !parseDigits(p, 3, &ff) || *p != '\0') {
        *error = "cannot parse \"" + str + "\": expected HH:MM:SS:FF, or HH:MM:SS;FF for drop-frame";

        return false;
    }
    const bool dropFrame = (c == ';');
    char rateStr[64];
    std::snprintf(rateStr, sizeof(rateStr), "%g", av_q2d(rate));
    // the timecode frame rate, as computed by libavutil/timecode.c
    const int64_t fps = (rate.num > 0 && rate.den > 0) ? (rate.num + rate.den / 2LL) / rate.den : 0;
    // FFmpeg only checks that the rounded frame rate is a multiple of 30, but drop-frame timecode is
    // only meaningful at the NTSC rates, 30000/1001 and its multiples (or a close approximation)
    if (dropFrame && ((fps <= 0) || (fps % 30 != 0) || (std::fabs(av_q2d(rate) * 1001. / (fps * 1000.) - 1.) > 1e-6))) {
        *error = "\"" + str + "\" is not valid at " + rateStr + " fps (drop-frame timecodes require 29.97 fps or a multiple of it)";

        return false;
    }
    if (tmcdMuxer && fps > 255) {
        // movenc.c: mov_write_tmcd_tag() fails ("fps is too large") when writing the moov atom
        *error = string("the ") + tmcdMuxer + " format can not write a timecode at more than 255 fps (" + rateStr + " fps)";

        return false;
    }
    AVTimecode tc;
    if (av_timecode_init_from_string(&tc, rate, str.c_str(), nullptr) < 0) {
        *error = "\"" + str + "\" is not valid at " + rateStr + " fps";

        return false;
    }
    if ((hh > 23) || (mm > 59) || (ss > 59) || (ff >= (int)tc.fps)) {
        *error = "\"" + str + "\" is out of range: hours must be 0-23, minutes and seconds 0-59, and frames 0-" + std::to_string(tc.fps - 1);

        return false;
    }
    // in drop-frame timecode, the first frame numbers of each minute are skipped, except every tenth minute
    const int droppedFrames = (int)(tc.fps / 30 * 2);
    if (dropFrame && (ss == 0) && (mm % 10 != 0) && (ff < droppedFrames)) {
        *error = "\"" + str + "\" does not exist in drop-frame timecode: frames 0-" + std::to_string(droppedFrames - 1) + " are skipped at the start of each minute, except every tenth minute";

        return false;
    }
    char buf[AV_TIMECODE_STR_SIZE];
    *canonical = av_timecode_make_string(&tc, buf, 0);

    return true;
}

// JPEG (Photo JPEG, MJPEG-A and MJPEG-B) is always Rec. 601 (JFIF, https://www.w3.org/Graphics/JPEG/jfif3.pdf, p. 3):
// tested on the codec ID (#340), which FFmpeg has no property for.
static bool
isJpegCodec(AVCodecID codecId)
{
    return (codecId == AV_CODEC_ID_MJPEG) || (codecId == AV_CODEC_ID_MJPEGB);
}

// Whether the muxer ofmt can store the codec. avformat_query_codec() (libavformat/mux_utils.c:32-68 in FFmpeg n9.0.2)
// is negative if the muxer can not tell (it has no query_codec and no codec_tag table, and the codec is not one of its
// defaults), and only a trial avformat_init_output() could answer: the mxf, mpegts and mpeg muxers then accept the
// codecs that are known to work in them.
static bool
codecCompatible(const AVOutputFormat* ofmt,
                enum AVCodecID codec_id)
{
    string fmt = string(ofmt->name);

    // rawvideo is only written in the containers where a pixel format can be tagged (see rawvideoPixelFormats())
    if ((codec_id == AV_CODEC_ID_RAWVIDEO) && !rawvideoPixelFormats(ofmt)) {
        return false;
    }
    return (avformat_query_codec(ofmt, codec_id, FF_COMPLIANCE_NORMAL) == 1 || (fmt == "mxf" && (codec_id == AV_CODEC_ID_MPEG2VIDEO || codec_id == AV_CODEC_ID_DNXHD || codec_id == AV_CODEC_ID_DVVIDEO || codec_id == AV_CODEC_ID_H264)) || (fmt == "mpegts" && (codec_id == AV_CODEC_ID_MPEG1VIDEO || codec_id == AV_CODEC_ID_MPEG2VIDEO || codec_id == AV_CODEC_ID_MPEG4 || codec_id == AV_CODEC_ID_H264 || codec_id == AV_CODEC_ID_HEVC || codec_id == AV_CODEC_ID_CAVS || codec_id == AV_CODEC_ID_DIRAC)) || (fmt == "mpeg" && (codec_id == AV_CODEC_ID_MPEG1VIDEO || codec_id == AV_CODEC_ID_H264)));
}

// The description of an encoder in the Codec menu, if it is not its long name: the QuickTime name of JPEG, and what
// rawvideo writes, which its long name ("raw video") does not say, and DNxHR, which the long name of the dnxhd encoder
// ("VC3/DNxHD") does not name although the encoder writes it (the DNxHD Codec Profile menu).
static const char*
codecMenuDescription(const AVCodec* codec)
{
    if (codec->id == AV_CODEC_ID_MJPEG) {
        return "Photo JPEG";
    }
    if (codec->id == AV_CODEC_ID_RAWVIDEO) {
        return "Uncompressed RGB or Y'CbCr (pixel format from the container and the Pref. params)";
    }
    if (codec->id == AV_CODEC_ID_DNXHD) {
        return "Avid DNxHD / DNxHR / SMPTE VC-3";
    }

    return codec->long_name ? codec->long_name : codec->name;
}

// The label of an encoder in the Codec menu (#344): the FourCC of its codec in QuickTime, or else in AVI (the tag
// tables of the mov and avi muxers, FFmpeg n9.0.2 libavformat/isom_tags.c:370 and riff.c:649), a tab, its description
// and its name in brackets, e.g. "avc1\tlibx264 H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 [libx264]". A codec with no
// tag in either table gets no FourCC.
static string
codecMenuLabel(const AVCodec* codec)
{
    const AVCodecTag* const movTags[] = { avformat_get_mov_video_tags(), nullptr };
    const AVCodecTag* const riffTags[] = { avformat_get_riff_video_tags(), nullptr };
    unsigned int tag = 0;
    if (!av_codec_get_tag2(movTags, codec->id, &tag) || !tag) {
        tag = 0;
        if (!av_codec_get_tag2(riffTags, codec->id, &tag)) {
            tag = 0;
        }
    }
    char fourcc[AV_FOURCC_MAX_STRING_SIZE] = { 0 };

    return string(tag ? av_fourcc_make_string(fourcc, tag) : "") + '\t' + codecMenuDescription(codec) + " [" + codec->name + ']';
}

// Whether the encoder is prores_ks, whose ProRes profiles are Codec menu entries (prores_ksapch, ...): WriteFFmpeg sets
// its pixel format and options from the profile (a profile menu, #335). Another ProRes encoder (prores_videotoolbox,
// #76) gets the generic settings, and its own options in the Codec Options (e.g. profile=hq).
static bool
isProresKs(const AVCodec* codec)
{
    return codec && !std::strcmp(codec->name, kProresCodec);
}

static const char*
getCodecFromShortName(const string& name)
{
    string prefix(kProresCodec);

    if (!name.compare(0, prefix.size(), prefix)) {
        return kProresCodec;
    }

    return name.c_str();
}

static int
getProfileFromShortName(const string& name)
{
    string prefix(kProresCodec);

    if (!name.compare(0, prefix.size(), prefix)) {
        if (!name.compare(prefix.size(), string::npos, kProresProfile4444XQFourCC)) {
            return kProresProfile4444XQ;
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfile4444FourCC)) {
            return kProresProfile4444;
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileHQFourCC)) {
            return kProresProfileHQ;
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileSQFourCC)) {
            return kProresProfileSQ;
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileLTFourCC)) {
            return kProresProfileLT;
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileProxyFourCC)) {
            return kProresProfileProxy;
        }
    }

    return -1;
}

// see libavcodec/proresenc_kostya.c for the list of profiles
static const char*
getProfileStringFromShortName(const string& name)
{
    string prefix(kProresCodec);

    if (!name.compare(0, prefix.size(), prefix)) {
        if (!name.compare(prefix.size(), string::npos, kProresProfile4444XQFourCC)) {
            return "4444xq";
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfile4444FourCC)) {
            return "4444";
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileHQFourCC)) {
            return "hq";
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileSQFourCC)) {
            return "standard";
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileLTFourCC)) {
            return "lt";
        }
        if (!name.compare(prefix.size(), string::npos, kProresProfileProxyFourCC)) {
            return "proxy";
        }
    }

    return "auto";
}

////////////////////////////////////////////////////////////////////////////////
// MyAVFrame
// Wrapper class for the FFmpeg AVFrame structure.
// In order negate the chances of memory leaks when using FFmpeg this class
// provides the initialisation, allocation and release of memory associated
// with an AVFrame structure.
//
// Note that this has been designed to be a drop in replacement for host
// managed memory for colourspace, pixel format and sample format conversions.
// It is not designed to be used with avcodec_decode_video2 as the underlying
// decoder usually manages memory.
//
// Example usage:
//
// Audio
//
//    MyAVFrame avFrame;
//    ret = avFrame.alloc(channels, nb_samples, _avSampleFormat, 1);
//    :
//    ret = swr_convert(_swrContext, avFrame->data, ...);
//    :
//    ret = avcodec_send_frame(avCodecContext, avFrame);
//    ret = avcodec_receive_packet(avCodecContext, pkt);
//    :
//
// Video
//
//    MyAVFrame avFrame;
//    ret = avFrame.alloc(width(), height(), pixelFormatCodec, 1);
//    if (!ret) {
//      :
//      sws_scale(convertCtx, ..., avFrame->data, avFrame->linesize);
//      :
//    }
//
// IMPORTANT
// This class has been purposefully designed NOT to have parameterised
// constructors or assignment operators. The reason for this is due to the
// complexity of managing the lifetime of the structure and its associated
// memory buffers.
//
class MyAVFrame {
public:
    ////////////////////////////////////////////////////////////////////////////////
    // Ctor. Initialise the AVFrame structure.
    MyAVFrame()
        : _avFrame(nullptr)
    {
    }

    ////////////////////////////////////////////////////////////////////////////////
    // Dtor. Release all resources. Release the AVFrame buffers and the
    // AVFrame structure.
    ~MyAVFrame();

    ////////////////////////////////////////////////////////////////////////////////
    // alloc
    // VIDEO SPECIFIC.
    // Allocate a buffer or buffers for the AVFrame structure. How many
    // buffers depends upon |avPixelFormat| which is a VIDEO format.
    //
    // @param width Frame width in pixels.
    // @param height Frame height in pixels.
    // @param avPixelFormat An AVPixelFormat enumeration for the frame pixel format.
    // @param align Buffer byte alignment.
    //
    // @return 0 if successful.
    //         <0 otherwise.
    //
    int alloc(int width, int height, enum AVPixelFormat avPixelFormat, int align);

    ////////////////////////////////////////////////////////////////////////////////
    // alloc
    // AUDIO SPECIFIC.
    // Allocate a buffer or buffers for the AVFrame structure. How many
    // buffers depends upon |avSampleFormat| which is an AUDIO format.
    //
    // @param nbChannels The number of audio channels.
    // @param nbSamples The number of audio samples that the buffer will hold.
    // @param avSampleFormat An AVSampleFormat enumeration for the audio format.
    // @param align Buffer byte alignment.
    //
    // @return 0 if successful.
    //         <0 otherwise.
    //
    int alloc(int nbChannels, int nbSamples, enum AVSampleFormat avSampleFormat, int align);

    // operator dereference overload.
    AVFrame* operator->() const { return _avFrame; }

    // operator type cast overload.
    operator AVFrame*() { return _avFrame; }

private:
    AVFrame* _avFrame;

    // Release any memory allocated to the data member variable of
    // the AVFrame structure.
    void deallocateAVFrameData();

    // Probably do not need the following or the headaches
    // of trying to support the functionality.
    // Hide the copy constructor. Who would manage memory?
    MyAVFrame(MyAVFrame& avFrame);
    // Hide the assignment operator. Who would manage memory?
    MyAVFrame& operator=(const MyAVFrame& /* rhs*/) { return *this; }
};

typedef struct MyAVStream {
    AVStream* stream;
    AVCodecContext* codecContext;
} MyAVStream;

////////////////////////////////////////////////////////////////////////////////
// Dtor. Release all resources. Release the AVFrame buffers and the
// AVFrame structure.
MyAVFrame::~MyAVFrame()
{
    // The most important part of this class.
    // Two deallocations may be required, one from the AVFrame structure
    // and one for any image data, AVFrame::data.
    deallocateAVFrameData();
    av_frame_free(&_avFrame);
}

////////////////////////////////////////////////////////////////////////////////
// alloc
// VIDEO SPECIFIC.
// Allocate a buffer or buffers for the AVFrame structure. How many
// buffers depends upon |avPixelFormat| which is a VIDEO format.
//
// @param width Frame width in pixels.
// @param height Frame height in pixels.
// @param avPixelFormat An AVPixelFormat enumeration for the frame pixel format.
// @param align Buffer byte alignment.
//
// @return 0 if successful.
//         <0 otherwise.
//
int
MyAVFrame::alloc(int width,
                 int height,
                 enum AVPixelFormat avPixelFormat,
                 int align)
{
    int ret = 0;

    if (!_avFrame) {
        _avFrame = av_frame_alloc();
    }
    if (_avFrame) {
        deallocateAVFrameData(); // In case this method is called multiple times on the same object.
        // av_image_alloc will return the size of the buffer in bytes if successful,
        // otherwise it will return <0.
        int bufferSize = av_image_alloc(_avFrame->data, _avFrame->linesize, width, height, avPixelFormat, align);
        if (bufferSize > 0) {
            // Set the frame fields for a video buffer as some
            // encoders rely on them, e.g. Lossless JPEG.
            _avFrame->width = width;
            _avFrame->height = height;
            _avFrame->format = (int)avPixelFormat;
            ret = 0;
        } else {
            ret = -1;
        }
    } else {
        // Failed to allocate an AVFrame.
        ret = -2;
    }

    return ret;
}

////////////////////////////////////////////////////////////////////////////////
// alloc
// AUDIO SPECIFIC.
// Allocate a buffer or buffers for the AVFrame structure. How many
// buffers depends upon |avSampleFormat| which is an AUDIO format.
//
// @param nbChannels The number of audio channels.
// @param nbSamples The number of audio samples that the buffer will hold.
// @param avSampleFormat An AVSampleFormat enumeration for the audio format.
// @param align Buffer byte alignment.
//
// @return 0 if successful.
//         <0 otherwise.
//
int
MyAVFrame::alloc(int nbChannels,
                 int nbSamples,
                 enum AVSampleFormat avSampleFormat,
                 int align)
{
    int ret = 0;

    if (!_avFrame) {
        _avFrame = av_frame_alloc();
    }
    if (_avFrame) {
        deallocateAVFrameData(); // In case this method is called multiple times on the same object.
        // av_samples_alloc will return >= if successful, otherwise it will return <0.
        ret = av_samples_alloc(_avFrame->data, _avFrame->linesize, nbChannels, nbSamples, avSampleFormat, align);
        if (ret >= 0) {
            // Set the frame fields for an audio buffer as some
            // encoders rely on them.
            _avFrame->nb_samples = nbSamples;
            _avFrame->format = (int)avSampleFormat;
            ret = 0;
        } else {
            ret = -1;
        }
    } else {
        // Failed to allocate an AVFrame.
        ret = -2;
    }

    return ret;
}

// Release any memory allocated to the data member variable of
// the AVFrame structure.
void
MyAVFrame::deallocateAVFrameData()
{
    if (_avFrame) {
        av_freep(_avFrame->data);
    }
}

// Owns an AVDictionary, so that it is freed on every path, including exceptions.
class AVDictionaryHolder
{
public:
    AVDictionaryHolder() = default;
    AVDictionaryHolder(const AVDictionaryHolder&) = delete;
    AVDictionaryHolder& operator=(const AVDictionaryHolder&) = delete;
    ~AVDictionaryHolder() { av_dict_free(&_dict); }

    AVDictionary* get() const { return _dict; }
    AVDictionary** ptr() { return &_dict; }

private:
    AVDictionary* _dict = nullptr;
};

// #255: the timecode (tmcd) track that the mov muxers write does not always run at the rate of the timecode (the video
// stream's avg_frame_rate). Its sample description has a timescale and a frame duration, which is that timescale times
// den / num, rounded (mov_write_tmcd_tag(), FFmpeg n9.1 libavformat/movenc.c:3214), and for a non-drop-frame timecode
// the timescale depends on the release (mov_create_timecode_track(), n9.1 movenc.c:8044-8049):
// - FFmpeg 9.1 (commit 30359442a7) uses the rounded rate unless the denominator is 1 or 1001: 13 fps for 12.5 fps (25/2);
// - FFmpeg 8.0.4, 8.1.4 and 9.0.3 (commit c5f7919a2c, backported) copy the timescale of the video track, as the earlier
//   releases do, only if it is at most 100000; above it, they use the rounded rate unless the denominator is 1
//   (num <= 1000) or 1001 (num <= 100000) (n9.0.3 movenc.c:7863-7872, n8.0.4 movenc.c:7572-7581): 120 fps for
//   119.88 fps (120000/1001), whose video track timescale is 120000;
// - a patched FFmpeg, such as that of Natron's SDKs, may use rate.num.
// The track then runs at the rounded rate, and players that read it show a timecode that drifts from the frames. A
// copied video track timescale is right, even where the encoder's rate is not the timecode's (MPEG-4 part 2 at 119.88
// fps, whose time base is reduced to 342/40999, clipFrameRate()): the tmcd track then runs at the video's frame rate.
// The tmcd track is also a single sample that lasts the whole movie, in ticks of its timescale, and the muxer aborts the
// process if that is above INT_MAX ticks (av_assert0(next_dts <= INT_MAX) in get_cluster_duration(), n9.1
// movenc.c:1343, through the stts of the tmcd track, whose duration mov_write_moov_tag() sets to the video track's,
// movenc.c:5549-5557): with a timescale of 120000 (119.88 fps), past about 4.97 hours.
// Instead of a table of the FFmpeg versions, which a patched or later FFmpeg makes wrong, the muxer in use writes a
// movie with the same timecode, rate and video track timescale in memory, and the demuxer reads its tmcd track back.

// A seekable file in memory, for the AVIOContext of that probe: the mov muxer refuses a non-seekable output unless it
// writes a fragmented movie (mov_init(), n9.1 movenc.c:8443-8450), and it seeks back to write the mdat size.
struct MemoryFile {
    std::vector<uint8_t> data;
    size_t pos = 0;
};

static int
memoryFileRead(void* opaque,
               uint8_t* buf,
               int size)
{
    MemoryFile* f = static_cast<MemoryFile*>(opaque);
    if ((size <= 0) || (f->pos >= f->data.size())) {
        return AVERROR_EOF;
    }
    const size_t n = std::min((size_t)size, f->data.size() - f->pos);
    std::memcpy(buf, f->data.data() + f->pos, n);
    f->pos += n;

    return (int)n;
}

static int
memoryFileWrite(void* opaque,
                const uint8_t* buf,
                int size)
{
    MemoryFile* f = static_cast<MemoryFile*>(opaque);
    if (size <= 0) {
        return 0;
    }
    try {
        if (f->pos + size > f->data.size()) {
            f->data.resize(f->pos + size);
        }
    } catch (const std::bad_alloc&) {
        return AVERROR(ENOMEM);
    }
    std::memcpy(f->data.data() + f->pos, buf, size);
    f->pos += size;

    return size;
}

static int64_t
memoryFileSeek(void* opaque,
               int64_t offset,
               int whence)
{
    MemoryFile* f = static_cast<MemoryFile*>(opaque);
    int64_t base;
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE:
        return (int64_t)f->data.size();
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = (int64_t)f->pos;
        break;
    case SEEK_END:
        base = (int64_t)f->data.size();
        break;
    default:
        return AVERROR(EINVAL);
    }
    if ((offset < -base) || (offset > INT64_MAX - base)) {
        return AVERROR(EINVAL);
    }
    f->pos = (size_t)(base + offset);

    return (int64_t)f->pos;
}

// An AVIOContext on file, or null if it can't be allocated; freeMemoryIO() frees it.
static AVIOContext*
allocMemoryIO(MemoryFile* file,
              bool write)
{
    const int bufferSize = 4096;
    unsigned char* buffer = static_cast<unsigned char*>(av_malloc(bufferSize));
    if (!buffer) {
        return nullptr;
    }
    AVIOContext* pb = avio_alloc_context(buffer, bufferSize, write ? 1 : 0, file, write ? nullptr : memoryFileRead, write ? memoryFileWrite : nullptr, memoryFileSeek);
    if (!pb) {
        av_free(buffer);
    }

    return pb;
}

static void
freeMemoryIO(AVIOContext** pb)
{
    if (*pb) {
        av_freep(&(*pb)->buffer); // the buffer may have been replaced (avio_alloc_context() doc)
        avio_context_free(pb);
    }
}

// The tmcd track of a movie: its timescale, and its frame duration in ticks of that timescale (0 if unknown)
struct TimecodeTrack {
    int timescale = 0;
    int frameDuration = 0;
};

// The tmcd track that the muxer fmt writes for the timecode at rate, of a video stream with the codec parameters par
// in a video track of timescale videoTimescale (see above), with the strictness strict of the real muxer (a codec that
// has no official tag in the format needs it, e.g. n9.1 movenc.c:2209-2216), or 0/0 if the probe fails.
// The movie has no video packet: the muxer writes the tmcd track and its one sample in avformat_write_header()
// (mov_create_timecode_track(), n9.1 movenc.c:8064-8072, called by mov_write_header(), movenc.c:9087-9106), and its
// sample description in av_write_trailer() (mov_write_moov_tag(), which skips the empty video track, movenc.c:5565-5567).
// The mov demuxer gives the tmcd track's timescale and frame duration as its avg_frame_rate (mov_parse_stsd_data(),
// n9.1 libavformat/mov.c:3159-3173). The muxer and the demuxer log their usual warnings for that movie (e.g. a
// non-standard frame rate, or the tmcd track's zero duration), once per cached probe (see timecodeTrackOf()). They
// can't be silenced for these contexts only: AVFormatContext's class has no log level offset (n9.1
// libavformat/options.c:130-139, which av_log() would apply, libavutil/log.c:471), and av_log_set_level() and
// av_log_set_callback() are process-wide (they would change the host's log and that of the other threads).
static TimecodeTrack
probeTimecodeTrack(const AVOutputFormat* fmt,
                   const AVCodecParameters* par,
                   AVRational rate,
                   int videoTimescale,
                   const char* timecode,
                   int strict)
{
    MemoryFile file;
    {
        AVFormatContext* oc = nullptr;
        if ((avformat_alloc_output_context2(&oc, fmt, nullptr, nullptr) < 0) || !oc) {
            return {};
        }
        ScopeExit freeOutput([&oc] { freeMemoryIO(&oc->pb); avformat_free_context(oc); });
        oc->strict_std_compliance = strict;
        AVStream* st = avformat_new_stream(oc, nullptr);
        if (!st || (avcodec_parameters_copy(st->codecpar, par) < 0)) {
            return {};
        }
        st->time_base = AVRational { 1, videoTimescale };
        st->avg_frame_rate = rate;
        AVDictionaryHolder options;
        if ((av_dict_set(&st->metadata, "timecode", timecode, 0) < 0)
            // the video track timescale of the movie: mov_init() takes the video_track_timescale option, else the
            // time base, doubled while it is below 10000 (n9.1 movenc.c:8704-8711)
            || (muxerHasOption(fmt, "video_track_timescale") && (av_dict_set_int(options.ptr(), "video_track_timescale", videoTimescale, 0) < 0))
            // the tmcd track, also in the formats that write one only with write_tmcd=1 (see writesTimecodeTrack())
            || (muxerHasOption(fmt, "write_tmcd") && (av_dict_set(options.ptr(), "write_tmcd", "1", 0) < 0))) {
            return {};
        }
        oc->pb = allocMemoryIO(&file, true);
        if (!oc->pb || (avformat_write_header(oc, options.ptr()) < 0) || (av_write_trailer(oc) < 0)) {
            return {};
        }
    }

    TimecodeTrack tmcd;
    file.pos = 0;
    AVIOContext* pb = allocMemoryIO(&file, false);
    AVFormatContext* ic = pb ? avformat_alloc_context() : nullptr;
    if (ic) {
        ic->pb = pb; // a custom AVIOContext, which avformat_open_input() and avformat_close_input() do not free
        if (avformat_open_input(&ic, nullptr, nullptr, nullptr) >= 0) { // (it frees ic on failure)
            for (unsigned i = 0; i < ic->nb_streams; ++i) {
                const AVStream* st = ic->streams[i];
                if ((st->codecpar->codec_tag == MKTAG('t', 'm', 'c', 'd')) && (st->avg_frame_rate.num > 0) && (st->avg_frame_rate.den > 0)) {
                    tmcd.timescale = st->avg_frame_rate.num;
                    tmcd.frameDuration = st->avg_frame_rate.den;
                }
            }
            avformat_close_input(&ic);
        }
    }
    freeMemoryIO(&pb);

    return tmcd;
}

// probeTimecodeTrack(), cached per muxer, rate, drop-frame flag and video track timescale, which are all that the tmcd
// timescale depends on (the codec parameters only make the muxer accept the video stream, and the start of the
// timecode only sets the frame number of its sample). The probe runs without the lock (CP.22: the muxer logs through
// the host's av_log callback, if it set one), so that two renders may probe the same key, which is harmless; a probe
// that failed is not cached.
static TimecodeTrack
timecodeTrackOf(const AVOutputFormat* fmt,
                const AVCodecParameters* par,
                AVRational rate,
                int videoTimescale,
                const char* timecode,
                int strict)
{
    if ((rate.num <= 0) || (rate.den <= 0) || (videoTimescale <= 0)) {
        return {};
    }
    static std::mutex cacheMutex;
    static std::map<std::tuple<const AVOutputFormat*, int, int, bool, int>, TimecodeTrack> cache;
    const auto key = std::make_tuple(fmt, rate.num, rate.den, std::strchr(timecode, ';') != nullptr, videoTimescale);
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(key);
        if (it != cache.end()) {
            return it->second;
        }
    }
    const TimecodeTrack tmcd = probeTimecodeTrack(fmt, par, rate, videoTimescale, timecode, strict);
    if (tmcd.timescale > 0) {
        std::lock_guard<std::mutex> lock(cacheMutex);
        cache.emplace(key, tmcd);
    }

    return tmcd;
}

// The timescale of the video track, and the strictness, that the muxer fmt gets with the options of the real movie
// (a copy: avformat_init_output() removes the ones it applies), for a video stream with the codec parameters par and the
// time base timeBase: a muxer initialized in memory and freed (avformat_init_output() sets the stream's time base to
// that of the track, mov_init(), n9.1 movenc.c:8850), or 0 if it fails. This is done before the real muxer is
// initialized, since its tmcd track is decided then (write_tmcd, mov_init(), movenc.c:8558-8588).
struct MuxerVideoTrack {
    int timescale = 0; // the timescale of the video track, or 0 if unknown
    int strict = 0; // the muxer's strict_std_compliance
};

static MuxerVideoTrack
muxerVideoTimescale(const AVOutputFormat* fmt,
                    const AVCodecParameters* par,
                    AVRational timeBase,
                    const AVDictionary* realOptions)
{
    MemoryFile file;
    AVFormatContext* oc = nullptr;
    if ((avformat_alloc_output_context2(&oc, fmt, nullptr, nullptr) < 0) || !oc) {
        return {};
    }
    ScopeExit freeOutput([&oc] { freeMemoryIO(&oc->pb); avformat_free_context(oc); });
    AVStream* st = avformat_new_stream(oc, nullptr);
    AVDictionaryHolder options;
    if (!st || (avcodec_parameters_copy(st->codecpar, par) < 0) || (av_dict_copy(options.ptr(), realOptions, 0) < 0)) {
        return {};
    }
    st->time_base = timeBase;
    oc->pb = allocMemoryIO(&file, true);
    if (!oc->pb || (avformat_init_output(oc, options.ptr()) < 0)) {
        return {};
    }
    MuxerVideoTrack video;
    video.timescale = st->time_base.den;
    video.strict = oc->strict_std_compliance;

    return video;
}

static bool
isOptionSeparator(char c)
{
    return c == ':' || c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// " at character N", for the 0-based byte position pos in the user option string str, which is UTF-8 (as are OFX
// strings): N counts the characters, not the bytes (UTF-8 continuation bytes are 10xxxxxx), #127.
static string
optionCharPos(const string& str,
              size_t pos)
{
    size_t chars = 1;
    for (size_t j = 0; (j < pos) && (j < str.size()); ++j) {
        if ((static_cast<unsigned char>(str[j]) & 0xC0) != 0x80) {
            ++chars;
        }
    }

    return " at character " + std::to_string(chars);
}

// In a user option string str: the position of the last character of the escape sequence (a backslash and the next
// character) or of the single-quoted string that starts at j, or j if neither starts there, or string::npos if the
// single quote is unterminated (as read by av_get_token()).
static size_t
skipEscapeOrQuote(const string& str,
                  size_t j)
{
    if (str[j] == '\\') {
        return (j + 1 < str.size()) ? j + 1 : j;
    }
    if (str[j] == '\'') {
        return str.find('\'', j + 1);
    }

    return j;
}

// Normalize a user option string (see kParamOptionsSyntaxHint) to the strict syntax of
// av_dict_parse_string(dict, str, "=", ":", 0), whose keys and values are read by av_get_token(),
// and check its syntax: av_dict_parse_string() gives an unexpected meaning to some strings once
// whitespace also separates pairs (e.g. "tune preset=slow" would be {"tune:preset": "slow"}).
// The tokens are copied verbatim, so that av_get_token() unquotes them: outside single quotes, a
// backslash escapes the next character; inside single quotes, every character (including a
// backslash) is literal.
// - Pairs are separated by unquoted runs of separators (colons and whitespace), which become a
//   single colon. Leading and trailing separators are ignored: "g=1 bf=0" and "g=1::bf=0:" both
//   mean "g=1:bf=0".
// - As in av_get_token(), whitespace around '=' is ignored ("g = 1" is "g=1"), except where it
//   would be ambiguous, since whitespace also separates pairs: a token after "key= " that contains
//   an unquoted '=' is an error ("tune= preset=slow" is not {tune: "preset=slow"}, as it would be
//   for av_dict_parse_string with a ':' separator), and so is a '=' after a complete pair ("g=1 =2"
//   is not {g: "1=2"}).
// - Errors: a key without '=' ("tune preset=slow", "g:=1", "a :=1"; "-preset slow" and "preset slow" get a hint
//   about the ffmpeg command line), a '=' without a key, an empty value (rejected by av_dict_parse_string), also
//   quoted ("''=x", "g=''"), an unterminated single quote (av_get_token() would take the rest of the string), and
//   double quotes (not a quoting character for av_get_token(), reported before any other error).
// Returns false and sets *error (which says what is wrong and where) on error.
static bool
normalizeOptionString(const string& str,
                      string* out,
                      string* error)
{
    out->clear();
    const size_t n = str.size();
    enum State {
        eBetweenPairs, // expecting a key
        eKey, // in a key
        eAfterKey, // whitespace after a key, expecting '='
        eAfterEqual, // after '=' (and maybe whitespace), expecting a value
        eValue, // in a value
    };
    State state = eBetweenPairs;
    size_t keyPos = 0; // position in str of the current key
    size_t keyOut = 0; // position in *out of the current key
    size_t valueOut = 0; // position in *out of the current value (after its '=')
    bool spaceAfterEqual = false; // whitespace was skipped after the '=' of the current pair
    size_t tokenChars = 0; // the characters of the current key or value, once unquoted by av_get_token()
    size_t i = 0; // position in str

    auto fail = [&](const string& msg) {
        *error = msg;

        return false;
    };
    // A double quote (outside single quotes, not escaped) is reported first: the errors that it causes later (a value
    // after a space with an '=', or a key followed by a space) would not say what is wrong (#127).
    for (size_t j = 0; j < n; ++j) {
        if (str[j] == '"') {
            return fail("double quote" + optionCharPos(str, j) + ": double quotes are not supported, use single quotes, e.g. x264-params='keyint=1:bframes=0'");
        }
        j = skipEscapeOrQuote(str, j);
        if (j == string::npos) {
            break; // an unterminated single quote, reported below
        }
    }
    // the token (up to the next unquoted separator) that starts at pos, for error messages
    auto tokenAt = [&](size_t pos) {
        size_t j = pos;
        while (j < n && !isOptionSeparator(str[j])) {
            j = skipEscapeOrQuote(str, j);
            if (j == string::npos) {
                return str.substr(pos);
            }
            ++j;
        }

        return str.substr(pos, j - pos);
    };
    // does the token that starts at pos contain an unquoted, unescaped '='?
    auto tokenHasEqual = [&](size_t pos) {
        for (size_t j = pos; j < n && !isOptionSeparator(str[j]); ++j) {
            if (str[j] == '=') {
                return true;
            }
            j = skipEscapeOrQuote(str, j);
            if (j == string::npos) {
                return false;
            }
        }

        return false;
    };
    auto missingEqual = [&]() {
        const string found = (i >= n) ? string("the end of the string")
            : (str[i] == ':')         ? "':'" + optionCharPos(str, i)
                                      : "\"" + tokenAt(i) + "\"" + optionCharPos(str, i);

        const string key = out->substr(keyOut);
        // the ffmpeg command line ("-preset slow" or "preset slow"): a key that starts with '-', or that is followed
        // by a single token without '=' (#127)
        const bool bareValue = (i < n) && (str[i] != ':') && !tokenHasEqual(i);
        string hint;
        if ((!key.empty() && (key[0] == '-')) || bareValue) {
            const size_t nameStart = key.find_first_not_of('-');
            const string name = (nameStart == string::npos) ? key : key.substr(nameStart);
            const string value = bareValue ? tokenAt(i) : string("value");
            hint = " (this is not the ffmpeg command line: write \"" + name + "=" + value + "\", not \"" + key
                + (bareValue ? " " + value : string()) + "\")";
        } else if (i < n) {
            hint = " (a key cannot contain a colon or a space, unless it is quoted or escaped)";
        }

        return fail("missing '=' after the key \"" + key + "\"" + optionCharPos(str, keyPos) + ", found " + found + hint);
    };
    // a '=' without a value, and why
    auto missingValue = [&](const string& why) {
        return fail("missing value after \"" + out->substr(keyOut, valueOut - keyOut) + "\"" + optionCharPos(str, keyPos) + why);
    };
    const string kValuesCannotBeEmpty = " (values cannot be empty)";
    // copy the token character (or escape sequence, or single-quoted string) at i to *out
    auto copyTokenChar = [&]() {
        const char c = str[i];
        assert(c != '"'); // reported first, above
        if (c == '\'') {
            const size_t end = str.find('\'', i + 1);
            if (end == string::npos) {
                return fail("unterminated single quote" + optionCharPos(str, i));
            }
            *out += str.substr(i, end + 1 - i);
            tokenChars += end - i - 1;
            i = end + 1;

            return true;
        }
        *out += c;
        ++tokenChars;
        ++i;
        if (c == '\\' && i < n) {
            *out += str[i];
            ++i;
        }

        return true;
    };
    // an empty quoted value ("g=''"), which av_dict_parse_string() rejects with a generic message (#127)
    auto emptyValue = [&]() {
        return missingValue(" (values cannot be empty, '' is an empty value)");
    };

    while (i < n) {
        const char c = str[i];
        const bool sep = isOptionSeparator(c);
        switch (state) {
        case eBetweenPairs:
            if (sep) {
                ++i;
                break;
            }
            if (c == '=') {
                return fail("missing key before '='" + optionCharPos(str, i));
            }
            if (!out->empty()) {
                *out += ':';
            }
            keyPos = i;
            keyOut = out->size();
            tokenChars = 0;
            state = eKey;
            if (!copyTokenChar()) {
                return false;
            }
            break;
        case eKey:
        case eAfterKey:
            if (c == '=') {
                if (tokenChars == 0) { // ''=x
                    return fail("missing key before '='" + optionCharPos(str, i) + " ('' is an empty key)");
                }
                *out += '=';
                valueOut = out->size();
                ++i;
                state = eAfterEqual;
                spaceAfterEqual = false;
            } else if (c == ':' || (state == eAfterKey && !sep)) {
                return missingEqual();
            } else if (sep) { // whitespace
                ++i;
                state = eAfterKey;
            } else if (!copyTokenChar()) {
                return false;
            }
            break;
        case eAfterEqual:
            if (c == ':') {
                return missingValue(kValuesCannotBeEmpty);
            }
            if (sep) { // whitespace
                ++i;
                spaceAfterEqual = true;
                break;
            }
            if (spaceAfterEqual && tokenHasEqual(i)) {
                return missingValue(", found the pair \"" + tokenAt(i) + "\"" + optionCharPos(str, i)
                                    + " (values cannot be empty, and a value after a space cannot contain an unquoted '=')");
            }
            state = eValue;
            tokenChars = 0;
            if (!copyTokenChar()) {
                return false;
            }
            break;
        case eValue:
            if (sep) {
                if (tokenChars == 0) {
                    return emptyValue();
                }
                ++i;
                state = eBetweenPairs;
            } else if (!copyTokenChar()) {
                return false;
            }
            break;
        }
    }
    if (state == eKey || state == eAfterKey) {
        return missingEqual();
    }
    if (state == eAfterEqual) {
        return missingValue(kValuesCannotBeEmpty);
    }
    if ((state == eValue) && (tokenChars == 0)) {
        return emptyValue();
    }

    return true;
}

// The description of an FFmpeg error code.
static string
avErrorString(int errnum)
{
    char szError[1024] = { 0 };
    av_strerror(errnum, szError, sizeof(szError));

    return szError;
}

// #76: whether a hardware encoder opens on this computer (probeHardwareEncoder()).
struct HardwareEncoderProbe
{
    bool opens = false;
    string error; // FFmpeg's reason, if it does not open
};

// The probes of the hardware encoders for the process, under hardwareEncoderProbesMutex(): the devices and drivers of
// a computer do not change while it runs, and a probe opens the device. Created when first used (thread-safe: C++
// Core Guidelines I.22), never freed (see #503).
static IOMutex&
hardwareEncoderProbesMutex()
{
    static IOMutex* const mutex = new IOMutex();

    return *mutex;
}

static std::map<const AVCodec*, HardwareEncoderProbe>&
hardwareEncoderProbes()
{
    static auto* const probes = new std::map<const AVCodec*, HardwareEncoderProbe>();

    return *probes;
}

// #76: whether the hardware encoder opens on this computer: one avcodec_open2() without options, at 320x240 (some
// encoders refuse smaller images, e.g. NVENC's HEVC), with its first system-memory pixel format (codecPixelFormats()),
// cached for the process, or done again if fresh (the Hardware Encoders button). It opens the device on the calling
// thread, the main thread (instance creation, changedParam()): it is only done for the encoder selected in the Codec
// menu, and for the button, not for the whole menu (which stays the same on every computer). No time limit is set: a
// driver that hangs or crashes in avcodec_open2() does so here as at render (the hint of the button says so).
// The lock is held across avcodec_open2(), so that two probes (e.g. the button and a render's, see beginEncode()) do
// not open the same device at once: a slow driver delays the others, which is acceptable for these rare calls. No other
// lock is taken under it, and the open logs nothing (log_level_offset), so it takes no lock of the host.
static HardwareEncoderProbe
probeHardwareEncoder(const AVCodec* codec,
                     bool fresh = false)
{
    IOAutoMutex lock(hardwareEncoderProbesMutex());
    std::map<const AVCodec*, HardwareEncoderProbe>& probes = hardwareEncoderProbes();
    if (!fresh) {
        const auto it = probes.find(codec);
        if (it != probes.end()) {
            return it->second;
        }
    }
    HardwareEncoderProbe probe;
    const AVPixelFormat* const formats = codecPixelFormats(codec);
    AVCodecContext* ctx = formats ? avcodec_alloc_context3(codec) : nullptr;
    if (!ctx) {
        probe.error = formats ? "could not allocate the codec context" : "no pixel format in system memory";
    } else {
        ctx->width = 320;
        ctx->height = 240;
        ctx->pix_fmt = formats[0];
        ctx->time_base = av_make_q(1, 25);
        ctx->framerate = av_make_q(25, 1);
        ctx->bits_per_raw_sample = FFmpeg::pixelFormatBitDepth(formats[0]);
        ctx->log_level_offset = 1000; // (above AV_LOG_TRACE: nothing is printed, as encoderOpens())
        const int error = avcodec_open2(ctx, codec, nullptr);
        probe.opens = (error >= 0);
        if (!probe.opens) {
            probe.error = avErrorString(error);
        }
        avcodec_free_context(&ctx);
    }
    probes[codec] = probe;

    return probe;
}

// #76: the hardware encoder opened at render (with the Codec Options, which the probe does not use): its probe says so
// from now on, for this process.
static void
setHardwareEncoderOpens(const AVCodec* codec)
{
    IOAutoMutex lock(hardwareEncoderProbesMutex());
    hardwareEncoderProbes()[codec] = HardwareEncoderProbe { true, string() };
}

// Parse a user option string (see kParamOptionsSyntaxHint) into dict.
// Returns false and sets *error on a syntax error.
static bool
parseOptionString(const string& str,
                  AVDictionary** dict,
                  string* error)
{
    string normalized;
    if (!normalizeOptionString(str, &normalized, error)) {
        return false;
    }
    if (normalized.empty()) {
        return true;
    }
    int ret = av_dict_parse_string(dict, normalized.c_str(), "=", ":", 0);
    if (ret < 0) {
        *error = string("expected key=value pairs separated by colons or spaces (") + avErrorString(ret) + ")";

        return false;
    }

    return true;
}

// Parse the user option string of param (the Codec Options or Format Options, whose label is label) into dict.
// Returns false and sets *error to the message of a syntax error.
static bool
parseOptionsParam(StringParam* param,
                  const char* label,
                  AVDictionary** dict,
                  string* error)
{
    string str;
    param->getValue(str);
    string syntaxError;
    if (!parseOptionString(str, dict, &syntaxError)) {
        *error = string("Syntax error in ") + label + " \"" + str + "\": " + syntaxError;

        return false;
    }

    return true;
}

// "key=value, key=value" for the entries of dict.
// If userOptions is not NULL, only the keys of dict that are also in userOptions are listed, with
// the value from userOptions (the plug-in may have merged its own value, e.g. for movflags).
static string
dictToString(const AVDictionary* dict,
             const AVDictionary* userOptions = nullptr)
{
    string ret;
    for (const AVDictionaryEntry* e = av_dict_iterate(dict, nullptr); e; e = av_dict_iterate(dict, e)) {
        const char* value = e->value;
        if (userOptions) {
            const AVDictionaryEntry* u = av_dict_get(userOptions, e->key, nullptr, 0);
            if (!u) {
                continue;
            }
            value = u->value;
        }
        if (!ret.empty()) {
            ret += ", ";
        }
        ret += e->key;
        ret += '=';
        ret += value;
    }

    return ret;
}

class WriteFFmpegPlugin
    : public GenericWriterPlugin {
private:
    enum WriterError { SUCCESS = 0,
                       IGNORE_FINISH,
                       CLEANUP };

    struct CodecParams {
        CodecParams()
            : crf(false)
            , x26xSpeed(false)
            , bitrate(false)
            , bitrateTol(false)
            , qscale(false)
            , qrange(false)
            , interGOP(false)
            , interB(false)
            , crfLossless(false)
        {
        }

        // crf, bitrate, and qscale are exclusive: only one of the three may be used, even if the codec supports several
        bool crf; // "crf" option
        bool x26xSpeed; // "preset" option, specific to x264 and x265
        bool bitrate; // bit_rate
        bool bitrateTol; // bit_rate_tolerance
        bool qscale; // "global_quality" option
        bool qrange; // qmin, qmax
        bool interGOP; // gop_size
        bool interB; // "bf" option or max_b_frames
        bool crfLossless; // the Output Quality Lossless (CRF 0) may be lossless
    };

public:
    WriteFFmpegPlugin(OfxImageEffectHandle handle, const vector<string>& extensions);

    virtual ~WriteFFmpegPlugin();

    // Called by createInstance(). GenericWriterPlugin::restoreStateFromParams() guesses the format and
    // the codec from the filename (onOutputFileChanged()): the pixel format and the persistent message
    // are only updated then, or e.g. a new writer for a .mp4 file would check the default codec (ProRes)
    // in mp4, and fail. An error in the settings (e.g. a codec that the container guessed from a .m4v
    // file does not support) is shown in the persistent message, and must not make the creation fail.
    virtual void restoreStateFromParams() OVERRIDE FINAL
    {
        // (an exception would escape from the factory's createInstance(), which would leak the instance)
        try {
            GenericWriterPlugin::restoreStateFromParams(); // may throw, e.g. checkCodec() for an unavailable codec
            syncPrivateData();
        } catch (const OFX::Exception::Suite&) {
            // already reported (by checkCodec() or updatePixelFormat())
        }
    }

private:
    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;
    virtual void changedClip(const InstanceChangedArgs& args, const string& clipName) OVERRIDE FINAL;
    virtual void onOutputFileChanged(const string& filename, bool setColorSpace) OVERRIDE FINAL;
    virtual void checkChoiceParams(std::optional<double> time) OVERRIDE FINAL;
    // the options of these Choice params, or their defaults for a value out of range (checkChoiceParams())
    FieldOrderEnum fieldOrderOption() const;
    DNxHDCodecProfileEnum dnxhdCodecProfileOption() const;
    CRFEnum crfOption() const;
    /** @brief The sync private data action, called when the effect needs to sync any private data to persistent
     * parameters */
    virtual void syncPrivateData(void) OVERRIDE FINAL
    {
        updateVisibility();
        updatePixelFormat();
    }

    /**
     * @brief Does the given filename support alpha channel.
     **/
    virtual bool supportsAlpha(const std::string&) const OVERRIDE FINAL;

    /** @brief the effect is about to be actively edited by a user, called when the first user interface is opened on an
     * instance */
    virtual void beginEdit(void) OVERRIDE FINAL;
    // The render sets and clears the persistent message from beginSequenceRender to endSequenceRender, also in
    // GenericWriterPlugin (e.g. "Another render is currently active"): see _shownSettingsMessage.
    virtual void beginSequenceRender(const BeginSequenceRenderArguments& args) OVERRIDE FINAL
    {
        setRenderActive(true);
        GenericWriterPlugin::beginSequenceRender(args);
    }
    virtual void endSequenceRender(const EndSequenceRenderArguments& args) OVERRIDE FINAL
    {
        ScopeExit renderInactive([this] { setRenderActive(false); });
        GenericWriterPlugin::endSequenceRender(args);
    }
    virtual void beginEncode(const string& filename, const OfxRectI& rodPixel, float pixelAspectRatio, const BeginSequenceRenderArguments& args) OVERRIDE FINAL;
    virtual void endEncode(const EndSequenceRenderArguments& args) OVERRIDE FINAL;
    virtual void encode(const string& filename,
                        const OfxTime time,
                        const string& viewName,
                        const float* pixelData,
                        const OfxRectI& bounds,
                        const OfxPointD& renderScale,
                        const float pixelAspectRatio,
                        const int pixelDataNComps,
                        const int dstNCompsStartIndex,
                        const int dstNComps,
                        const int rowBytes) OVERRIDE FINAL;
    virtual bool isImageFile(const string& fileExtension) const OVERRIDE FINAL;
    // a movie has a single video stream: only the view of the sequence render is encoded (#116, #129)
    virtual bool encodesSequenceViewOnly() const OVERRIDE FINAL { return true; }
    virtual void setOutputFrameRate(double fps) OVERRIDE FINAL;
    virtual PreMultiplicationEnum getExpectedInputPremultiplication() const OVERRIDE FINAL { return eImageUnPreMultiplied; }

private:
    void updateVisibility();
    // The Codec menu entry that the params select (see selectedCodec()).
    struct CodecSelection {
        int index = -1; // in getCodecsShortNames(), or -1 if the codec is unavailable
        // if the codec of the project is missing, rawvideo (index) replaces it with these Pref. params
        // (replaceMissingCodec())
        std::optional<MissingCodecReplacement> replacement;
    };
    CodecSelection selectedCodec() const;
    int selectedCodecIndex() const { return selectedCodec().index; }
    const string& selectedCodecShortName() const;
    string unavailableCodecError() const;
    void checkCodec();
    void replaceMissingCodec(const MissingCodecReplacement& replacement, int rawvideoIndex);
    string codecReplaced() const;
    void setCodecReplaced(const string& codecShortName);
    int freeFormat(bool commitOutput = false, string* commitError = nullptr);
    void getColorInfo(AVColorPrimaries* color_primaries, AVColorTransferCharacteristic* color_trc) const;
    const AVOutputFormat* initFormat(const string* filename = nullptr) const;
    bool writesTimecodeTrack(const AVOutputFormat* fmt) const;
    bool getStartTimecode(const AVOutputFormat* fmt, string* canonical, string* error) const;
    string fieldOrderError() const;
    string fieldOrderWarnings(const AVCodec* videoCodec, AVPixelFormat target) const;
    string hardwareEncoderWarning(const AVCodec* videoCodec) const;
    bool setFieldCoding(AVCodecContext* avCodecContext, const AVCodec* videoCodec) const;
    string getSettingsErrors() const;
    string getSettingsWarnings() const;
    const char* hapFormatOption() const;
    string alphaDroppedBySettings(const AVOutputFormat* fmt,
                                  const AVCodec* videoCodec,
                                  const string& codecShortName,
                                  const string& codecOptions) const;
    string encodeWarnings(const AVOutputFormat* fmt,
                          const AVCodec* videoCodec,
                          FFmpeg::PixelCodingEnum prefPixelCoding,
                          int prefBitDepth,
                          bool prefAlpha,
                          AVPixelFormat target,
                          AVPixelFormat alphaFormat,
                          const string& alphaDropped,
                          bool* checkFirstPacketAlpha = nullptr) const;
    void updatePersistentMessage();
    void forgetShownSettingsMessage();
    void setRenderActive(bool active);
    const AVCodec* initCodec(const AVOutputFormat* fmt) const;
    string missingEncoderError() const;

    void getPixelPreferences(FFmpeg::PixelCodingEnum* pixelCoding, int* bitdepth) const;
    void getPixelFormats(const AVOutputFormat* fmt,
                         const AVCodec* videoCodec,
                         FFmpeg::PixelCodingEnum pixelCoding,
                         int bitdepth,
                         bool alpha,
                         AVPixelFormat& outRgbBufferPixelFormat,
                         AVPixelFormat& outTargetPixelFormat,
                         AVPixelFormat* outDroppedAlphaFormat = nullptr,
                         const string* codecShortName = nullptr) const;
    void getPixelFormatsFromList(const AVOutputFormat* fmt,
                                 const AVCodec* videoCodec,
                                 FFmpeg::PixelCodingEnum pixelCoding,
                                 int bitdepth,
                                 bool alpha,
                                 AVPixelFormat& outRgbBufferPixelFormat,
                                 AVPixelFormat& outTargetPixelFormat,
                                 const string* codecShortName = nullptr) const;

    void updateBitrateToleranceRange();
    static bool isRec709Format(AVCodecID codecId, int height);
    static bool isInterlaced(const AVCodecContext* avCodecContext)
    {
        return (avCodecContext->field_order == AV_FIELD_TB) || (avCodecContext->field_order == AV_FIELD_BT);
    }
    bool isPalFormat(const AVRational& displayRatio) const;
    void setColorTags(AVCodecContext* avCodecContext, AVStream* avStream, AVPixelFormat pixelFormat) const;
    static AVPixelFormat GetRGBPixelFormatFromBitDepth(const int bitDepth, const bool hasAlpha);
    static CodecParams GetCodecSupportedParams(const AVCodec* codec);
    struct ActiveRateControl {
        bool crf = false; // the CRF is set (not None)
        CRFEnum crfValue = eCRFNone; // the CRF param, read once (when the codec has it)
        double qscaleValue = -1.; // the Quality Scale param, read once (with qscale)
        bool qscale = false; // without a CRF: the Quality Scale is set if it is at least 0
        bool bitrate = false; // without a CRF or a Quality Scale: the bitrate is set
    };
    ActiveRateControl activeRateControl(const CodecParams& p) const;

    void configureAudioStream(const AVCodec* avCodec, AVStream* avStream);
    void configureVideoStream(const AVCodec* avCodec, MyAVStream* avStream, const AVCodec* settingsOf = nullptr);
    void addStream(AVFormatContext* avFormatContext, const AVCodec* avCodec, MyAVStream* myStreamOut);
    int openCodec(AVFormatContext* avFormatContext, const AVCodec* avCodec, MyAVStream* myAVStream, AVDictionary** options = nullptr,
                  string* warnings = nullptr, string* failureMessage = nullptr);
    int writeAudio(AVFormatContext* avFormatContext, AVStream* avStream, bool flush);
    int writeVideo(AVFormatContext* avFormatContext, MyAVStream* myAVStream, bool flush, double time, const float* pixelData = nullptr, const OfxRectI* bounds = nullptr, int pixelDataNComps = 0, int dstNComps = 0, int rowBytes = 0);
    int writeToFile(AVFormatContext* avFormatContext, bool finalise, double time, const float* pixelData = nullptr, const OfxRectI* bounds = nullptr, int pixelDataNComps = 0, int dstNComps = 0, int rowBytes = 0);

    // Creates _convertCtx, which converts the images (srcPixelFormat) to the frames of the encoder (dstPixelFormat),
    // and sets _rgb16White. Returns a negative value on error (then _convertCtx is null).
    int initConvertCtx(AVPixelFormat srcPixelFormat, AVPixelFormat dstPixelFormat, AVCodecContext* avCodecContext);
    int colourSpaceConvert(AVFrame* avFrameIn, AVFrame* avFrameOut, AVPixelFormat srcPixelFormat, AVPixelFormat dstPixelFormat, AVCodecContext* avCodecContext);

    // Returns true if the selected channels contain alpha and that the channel is valid
    bool alphaEnabled() const;

    // Returns the nmber of destination channels this will write into.
    int numberOfDestChannels() const;

    void updatePixelFormat(); // update info for output pixel format
    void availPixelFormats();

    /// These members are not protected and only read/written by/to by the same thread.
    OfxRectI _rodPixel;
    float _pixelAspectRatio;
    bool _isOpen; // Flag for the configuration state of the FFmpeg components.
    uint64_t _pts_counter;
    int64_t _lastDts; // the dts of the last video packet written, in the codec time base (AV_NOPTS_VALUE if none)
    // the canonical path of the file that beginEncode() opened (canonicalLocalPath(), empty if it is not a local file),
    // written by beginEncode() and freeFormat(), and read by encode(), which the host calls between them (as
    // _formatContext)
    std::filesystem::path _openPath;
    // the file param of beginEncode() (encode() compares the file of each frame with it), and, for a local file, the
    // temporary file that the movie is written to (_tempPath, temporaryOutputPath() of _openPath with _tempInfix),
    // which endEncode() renames to _openPath once the movie is complete; written by beginEncode() and freeFormat(), as
    // _openPath
    string _openUrl;
    std::filesystem::path _tempPath;
    string _tempInfix;
    int64_t _packetsWritten; // the number of video packets written since beginEncode()
    // #650: whether writeVideo() checks that the next video packet decodes with alpha (set by beginEncode(), see
    // encodeWarnings(), and cleared at the first packet)
    bool _checkFirstPacketAlpha;
    // #868: whether the movie being written has an alpha channel, for supportsAlpha() (set by beginEncode())
    bool _writesAlpha;
    WriterError _error;
    AVFormatContext* _formatContext;
    SwsContext* _convertCtx;
    // the value of the 16-bit R', G' and B' of the images that _convertCtx converts to white (see MeasureRgb16White()):
    // like _convertCtx, set by the encoding of a frame (writeToFile(), under _nextFrameToEncodeMutex) and endEncode()
    unsigned _rgb16White;
    MyAVStream _streamVideo;
    MyAVStream _streamAudio;
    // _nextFrameToEncodeMutex guards _nextFrameToEncode, _firstFrameToEncode, _lastFrameToEncode, _frameStep, and,
    // in encode(), _error and the encoding of a frame (writeToFile()), which the render threads do one at a time and in
    // order; _nextFrameToEncodeCond is notified when _nextFrameToEncode changes. beginEncode() and endEncode()
    // (beginSequenceRender and endSequenceRender) are not concurrent with the renders (C++ Core Guidelines CP.50
    // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rconc-mutex).
    std::mutex _nextFrameToEncodeMutex;
    std::condition_variable _nextFrameToEncodeCond;
    // the frame index we need to encode next, INT_MIN means uninitialized; a long long, since the last frame plus the
    // step may be above INT_MAX (the frames are ints from INT_MIN + 1 to INT_MAX, see isEncodableFrame())
    long long _nextFrameToEncode;
    int _firstFrameToEncode;
    int _lastFrameToEncode;
    int _frameStep;
    ChoiceParam* _format;
    DoubleParam* _fps;
    BooleanParam* _fpsSet;
    // the FPS was taken from an input in this session (not saved): a reconnection follows the new input (#548)
    bool _fpsFromInput = false;
    ChoiceParam* _fieldOrder;
    ChoiceParam* _prefPixelCoding;
    ChoiceParam* _prefBitDepth;
    BooleanParam* _prefAlpha;
    StringParam* _infoPixelFormat;
    IntParam* _infoBitDepth;
    IntParam* _infoBPP;
    ChoiceParam* _dnxhdCodecProfile;
    ChoiceParam* _encodeVideoRange;
    ChoiceParam* _hapFormat;

    ChoiceParam* _codec;
    StringParam* _codecShortName;
    // if not empty, the codec of the project that this FFmpeg does not have, which was replaced by rawvideo (see
    // checkCodec()): reported in the persistent message until the user chooses a codec. Read and written only through
    // codecReplaced() and setCodecReplaced(): the main thread writes it (changedParam(), checkCodec()) while a render
    // thread may read it in beginEncode() (encodeWarnings()), #319 (C++ Core Guidelines CP.2
    // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rconc-races). It can not be recomputed from the
    // params: replaceMissingCodec() sets the codecShortName param to rawvideo.
    string _codecReplaced;
    // guards _codecReplaced only; a leaf lock, held only to copy or assign the string (no other lock is taken and the
    // host is not called while it is held)
    mutable std::mutex _codecReplacedMutex;
    // the warnings about the file being written (see encodeWarnings()), shown again at the end of the render, since
    // GenericWriterPlugin::render() clears the persistent message after each frame
    string _encodeWarnings;
    // #149: the persistent message that updatePersistentMessage() last set (an error, or a warning, or cleared if the
    // text is empty), if known, so that it is not set again when it did not change. It is only known while nothing else
    // sets or clears the message: forgetShownSettingsMessage() makes it unknown, before the other code of the main
    // thread actions that may change it (checkCodec(), GenericWriterPlugin::changedParam(), changedClip(), which a host
    // may call after it cleared the message itself, e.g. Natron when a deleted node is restored), and it is never known
    // during a sequence render (_renderDepth, the number of sequence renders from beginSequenceRender to
    // endSequenceRender, whatever their result: a host that does not call endSequenceRender after a failed
    // beginSequenceRender leaves it above 0, and the message is then always set, as before #149) or after encode() (a
    // render that a host does not bracket with beginSequenceRender and endSequenceRender; GenericWriterPlugin::render()
    // clears the message after encode(), so a message set by the main thread meanwhile is lost: accepted).
    struct ShownSettingsMessage {
        bool known = false;
        bool isError = false;
        string text;
    };
    ShownSettingsMessage _shownSettingsMessage;
    unsigned long _shownSettingsMessageGeneration = 0; // incremented each time it is made unknown
    int _renderDepth = 0;
    // guards _shownSettingsMessage, _shownSettingsMessageGeneration and _renderDepth only: a leaf lock (the host is
    // not called while it is held), since the render threads make the message unknown while the main thread sets it
    mutable std::mutex _shownSettingsMessageMutex;
    ChoiceParam* _crf;
    ChoiceParam* _x26xSpeed;
    DoubleParam* _qscale;
    DoubleParam* _bitrate;
    DoubleParam* _bitrateTolerance;
    Int2DParam* _quality;
    IntParam* _gopSize;
    IntParam* _bFrames;
    BooleanParam* _writeNCLC;
#if OFX_FFMPEG_MBDECISION
    ChoiceParam* _mbDecision;
#endif
    BooleanParam* _fastStart;
    BooleanParam* _softwareFallback; // (#76)
    StringParam* _codecOptions;
    StringParam* _formatOptions;
    StringParam* _startTimecode;

    // we use shared_ptr here as both frames can point to the same AVFrame (ProRes, DNxHD case)
    std::shared_ptr<AVFrame> inputFrame_;
    std::shared_ptr<AVFrame> outputFrame_;
};

class FFmpegSingleton {
public:
    static FFmpegSingleton& Instance()
    {
        return m_instance;
    };
    const vector<string>& getFormatsShortNames() const { return _formatsShortNames; }

    const vector<string>& getFormatsLongNames() const { return _formatsLongNames; }

    const vector<vector<size_t>>& getFormatsCodecs() const { return _formatsCodecs; }

    const vector<string>& getCodecsShortNames() const { return _codecsShortNames; }

    const vector<string>& getCodecsLongNames() const { return _codecsLongNames; }

    const vector<string>& getCodecsKnobLabels() const { return _codecsKnobLabels; }

    const vector<AVCodecID>& getCodecsIds() const { return _codecsIds; }

    const vector<vector<size_t>>& getCodecsFormats() const { return _codecsFormats; }

private:
    FFmpegSingleton& operator=(const FFmpegSingleton&)
    {
        return *this;
    }

    FFmpegSingleton(const FFmpegSingleton&) { }

    static FFmpegSingleton m_instance;

    FFmpegSingleton();

    ~FFmpegSingleton();

    vector<string> _formatsLongNames;
    vector<string> _formatsShortNames;
    vector<vector<size_t>> _formatsCodecs; // for each format, give the list of compatible codecs (indices in the codecs list)
    vector<string> _codecsLongNames;
    vector<string> _codecsShortNames;
    vector<string> _codecsKnobLabels;
    vector<AVCodecID> _codecsIds;
    vector<vector<size_t>> _codecsFormats; // for each codec, give the list of compatible formats (indices in the formats list)
};

FFmpegSingleton FFmpegSingleton::m_instance = FFmpegSingleton();

FFmpegSingleton::FFmpegSingleton()
{
    // TODO: add a log buffer and a way to display it / clear it.
    av_log_set_level(AV_LOG_WARNING);
    // av_log_set_level(AV_LOG_DEBUG);

    _formatsLongNames.push_back("guess from filename");
    _formatsShortNames.push_back("default");
    void* opaqueMuxerIter = nullptr;
    const AVOutputFormat* fmt = nullptr;
    while ((fmt = av_muxer_iterate(&opaqueMuxerIter))) {
        if (fmt->video_codec != AV_CODEC_ID_NONE) { // if this is a video format, it should have a default video codec
            if (FFmpegFile::isFormatAllowedForWriting(fmt->name)) {
                if (fmt->long_name) {
                    _formatsLongNames.push_back(string(fmt->long_name) + string(" [") + string(fmt->name) + string("]"));
                } else {
                    _formatsLongNames.push_back(fmt->name);
                }
                _formatsShortNames.push_back(fmt->name);
#if OFX_FFMPEG_PRINT_CODECS
                std::cout << "Format: " << fmt->name << " = " << fmt->long_name << std::endl;
#endif //  FFMPEG_PRINT_CODECS
            }
#if OFX_FFMPEG_PRINT_CODECS
            else {
                std::cout << "Disallowed Format: " << fmt->name << " = " << fmt->long_name << std::endl;
            }
#endif //  FFMPEG_PRINT_CODECS
        }
    }
    assert(_formatsLongNames.size() == _formatsShortNames.size());

    // Apple ProRes support.
    // short name must start with prores_ap
    // knoblabel must start with FourCC
    _codecsShortNames.push_back(kProresCodec kProresProfile4444FourCC);
    _codecsLongNames.push_back(kProresProfile4444Name);
    _codecsKnobLabels.push_back(kProresProfile4444FourCC "\t" kProresProfile4444Name);
    _codecsIds.push_back(AV_CODEC_ID_PRORES);
    _codecsShortNames.push_back(kProresCodec kProresProfileHQFourCC);
    _codecsLongNames.push_back(kProresProfileHQName);
    _codecsKnobLabels.push_back(kProresProfileHQFourCC "\t" kProresProfileHQName);
    _codecsIds.push_back(AV_CODEC_ID_PRORES);

    _codecsShortNames.push_back(kProresCodec kProresProfileSQFourCC);
    _codecsLongNames.push_back(kProresProfileSQName);
    _codecsKnobLabels.push_back(kProresProfileSQFourCC "\t" kProresProfileSQName);
    _codecsIds.push_back(AV_CODEC_ID_PRORES);

    _codecsShortNames.push_back(kProresCodec kProresProfileLTFourCC);
    _codecsLongNames.push_back(kProresProfileLTName);
    _codecsKnobLabels.push_back(kProresProfileLTFourCC "\t" kProresProfileLTName);
    _codecsIds.push_back(AV_CODEC_ID_PRORES);

    _codecsShortNames.push_back(kProresCodec kProresProfileProxyFourCC);
    _codecsLongNames.push_back(kProresProfileProxyName);
    _codecsKnobLabels.push_back(kProresProfileProxyFourCC "\t" kProresProfileProxyName);
    _codecsIds.push_back(AV_CODEC_ID_PRORES);

    // ProRes 4444 XQ comes after the other ProRes profiles, so that their indices, including the default codec
    // (ProRes 4444), do not change. The index of every codec after it increases by one: the codec of a saved
    // project is restored by its option ID (in Natron), or by checkCodec() from the codecShortName param.
    _codecsShortNames.push_back(kProresCodec kProresProfile4444XQFourCC);
    _codecsLongNames.push_back(kProresProfile4444XQName);
    _codecsKnobLabels.push_back(kProresProfile4444XQFourCC "\t" kProresProfile4444XQName);
    _codecsIds.push_back(AV_CODEC_ID_PRORES);

    // The hardware encoders (#76) are selected by their capabilities (isHardwareEncoderOffered()), not by the
    // allowlist of FFmpegFile.cpp, and come after all the other entries, so that the index of every other entry does
    // not change. The menu depends on the FFmpeg build (and the hardware encoders also on its configuration): a saved
    // project gets its codec from the codecShortName param (selectedCodec()) or, in Natron, from the option ID, which
    // is the same name.
    vector<const AVCodec*> hardwareEncoders;
    void* opaqueCodecIter = nullptr;
    const AVCodec* c = nullptr;
    while ((c = av_codec_iterate(&opaqueCodecIter))) {
        if ((c->type == AVMEDIA_TYPE_VIDEO) && av_codec_is_encoder(c)) {
            if (isHardwareEncoder(c)) {
                if (isHardwareEncoderOffered(c) && c->long_name) {
                    hardwareEncoders.push_back(c);
                }
            } else if (FFmpegFile::isCodecAllowedForWriting(c->name) && (c->long_name)) {
#if OFX_FFMPEG_PRINT_CODECS
                std::cout << "Codec[" << _codecsLongNames.size() << "]: " << c->name << " = " << c->long_name << std::endl;
#endif //  FFMPEG_PRINT_CODECS
                _codecsLongNames.push_back(c->long_name);
                _codecsShortNames.push_back(c->name);
                _codecsKnobLabels.push_back(codecMenuLabel(c));
                _codecsIds.push_back(c->id);
                assert(_codecsLongNames.size() == _codecsShortNames.size());
                assert(_codecsLongNames.size() == _codecsKnobLabels.size());
                assert(_codecsLongNames.size() == _codecsIds.size());
            }
#if OFX_FFMPEG_PRINT_CODECS
            else {
                std::cout << "Disallowed Codec: " << c->name << " = " << c->long_name << std::endl;
            }
#endif //  FFMPEG_PRINT_CODECS
        }
    }
    for (const AVCodec* hw : hardwareEncoders) {
#if OFX_FFMPEG_PRINT_CODECS
        std::cout << "Hardware Codec[" << _codecsLongNames.size() << "]: " << hw->name << " = " << hw->long_name << std::endl;
#endif //  FFMPEG_PRINT_CODECS
        _codecsLongNames.push_back(hw->long_name);
        _codecsShortNames.push_back(hw->name);
        _codecsKnobLabels.push_back(codecMenuLabel(hw));
        _codecsIds.push_back(hw->id);
    }

    // find out compatible formats/codecs
    vector<vector<string>> codecsFormatStrings(_codecsIds.size());
    vector<vector<AVCodecID>> formatsCodecIDs(_formatsShortNames.size());
    for (size_t f = 1; f < _formatsShortNames.size(); ++f) { // format 0 is "default"
        fmt = av_guess_format(_formatsShortNames[f].c_str(), nullptr, nullptr);
        if (fmt) {
            for (size_t c = 0; c < _codecsIds.size(); ++c) {
                if (codecCompatible(fmt, _codecsIds[c])) {
                    codecsFormatStrings[c].push_back(_formatsShortNames[f]);
                    formatsCodecIDs[f].push_back(_codecsIds[c]);
                }
            }
        }
    }

    // remove formats that have no codecs
    const vector<string> formatsLongNamesOrig = _formatsLongNames;
    const vector<string> formatsShortNamesOrig = _formatsShortNames;
    const vector<vector<AVCodecID>> formatsCodecIDsOrig = formatsCodecIDs;
    _formatsLongNames.resize(1);
    _formatsShortNames.resize(1);
    formatsCodecIDs.resize(1);
    for (size_t f = 1; f < formatsShortNamesOrig.size(); ++f) { // format 0 is "default"
        if (!formatsCodecIDsOrig[f].empty()) {
            _formatsLongNames.push_back(formatsLongNamesOrig[f]);
            _formatsShortNames.push_back(formatsShortNamesOrig[f]);
            formatsCodecIDs.push_back(formatsCodecIDsOrig[f]);
        }
    }
    // remove codecs that have no format
    const vector<string> codecsLongNamesOrig = _codecsLongNames;
    const vector<string> codecsShortNamesOrig = _codecsShortNames;
    const vector<string> codecsKnobLabelsOrig = _codecsKnobLabels;
    const vector<AVCodecID> codecsIdsOrig = _codecsIds;
    const vector<vector<string>> codecsFormatStringsOrig = codecsFormatStrings;
    _codecsLongNames.clear();
    _codecsShortNames.clear();
    _codecsKnobLabels.clear();
    _codecsIds.clear();
    codecsFormatStrings.clear();
    for (size_t c = 0; c < codecsIdsOrig.size(); ++c) {
        if (!codecsFormatStringsOrig[c].empty()) {
            _codecsLongNames.push_back(codecsLongNamesOrig[c]);
            _codecsShortNames.push_back(codecsShortNamesOrig[c]);
            _codecsKnobLabels.push_back(codecsKnobLabelsOrig[c]);
            _codecsIds.push_back(codecsIdsOrig[c]);
            codecsFormatStrings.push_back(codecsFormatStringsOrig[c]);
        }
    }

    // fill the entries in _codecsFormats and _formatsCodecs
    _codecsFormats.resize(_codecsIds.size());
    _formatsCodecs.resize(_formatsShortNames.size());
    for (size_t f = 1; f < _formatsShortNames.size(); ++f) { // format 0 is "default"
        fmt = av_guess_format(_formatsShortNames[f].c_str(), nullptr, nullptr);
        if (fmt) {
            for (size_t c = 0; c < _codecsIds.size(); ++c) {
                if (std::find(formatsCodecIDs[f].begin(), formatsCodecIDs[f].end(), _codecsIds[c]) != formatsCodecIDs[f].end()) {
                    _codecsFormats[c].push_back(f);
                    _formatsCodecs[f].push_back(c);
                }
            }
        }
    }
}

FFmpegSingleton::~FFmpegSingleton()
{
}

// The error when the container does not support the codec (!codecCompatible(ofmt, codec->id)), uncapitalized, with
// the reason (#209) and the containers of the Container menu that support it.
static string
codecNotInContainerError(const AVCodec* codec,
                         const AVOutputFormat* ofmt)
{
    string msg = string("codec ") + codec->name + " is not supported in container " + ofmt->name;
    if ((codec->id == AV_CODEC_ID_RAWVIDEO) && !rawvideoPixelFormats(ofmt)) {
        msg += ": a rawvideo stream needs a container that can store its pixel format";
    } else {
        // avformat_query_codec() (libavformat/mux_utils.c:32-68 in FFmpeg n9.0.2) is 0 if the muxer can not store the
        // codec, and negative if the muxer can not tell (it has no query_codec and no codec_tag table):
        // codecCompatible() then only accepts the codecs that are known to work in it
        const int query = avformat_query_codec(ofmt, codec->id, FF_COMPLIANCE_NORMAL);
        if (query == 0) {
            msg += string(": the ") + ofmt->name + " muxer can not store it";
        } else if (query < 0) {
            msg += string(": the ") + ofmt->name + " muxer does not tell which codecs it can store, and " + codec->name
                + " is not one of those known to work in it";
        }
    }
    // the containers that support the codec (by its ID, as codecCompatible())
    const FFmpegSingleton& ffmpeg = FFmpegSingleton::Instance();
    const vector<AVCodecID>& ids = ffmpeg.getCodecsIds();
    const vector<AVCodecID>::const_iterator it = std::find(ids.begin(), ids.end(), codec->id);
    if (it != ids.end()) {
        const vector<size_t>& formats = ffmpeg.getCodecsFormats()[it - ids.begin()];
        string list;
        for (size_t f : formats) {
            list += (list.empty() ? "" : ", ") + ffmpeg.getFormatsShortNames()[f];
        }
        if (!list.empty()) {
            msg += ". It is supported in: " + list;
        }
    }

    return msg;
}

WriteFFmpegPlugin::WriteFFmpegPlugin(OfxImageEffectHandle handle,
                                     const vector<string>& extensions)
    : GenericWriterPlugin(handle, extensions, kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha)
    , _pixelAspectRatio(1.)
    , _isOpen(false)
    , _pts_counter(0)
    , _lastDts(AV_NOPTS_VALUE)
    , _packetsWritten(0)
    , _checkFirstPacketAlpha(false)
    , _writesAlpha(false)
    , _error(IGNORE_FINISH)
    , _formatContext(nullptr)
    , _convertCtx(nullptr)
    , _rgb16White(FFmpeg::kWhite16)
    , _streamVideo({ nullptr, nullptr })
    , _streamAudio({ nullptr, nullptr })
    , _nextFrameToEncodeMutex()
    , _nextFrameToEncodeCond()
    , _nextFrameToEncode(INT_MIN)
    , _firstFrameToEncode(1)
    , _lastFrameToEncode(1)
    , _frameStep(1)
    , _format(nullptr)
    , _fps(nullptr)
    , _fpsSet(nullptr)
    , _fieldOrder(nullptr)
    , _prefPixelCoding(nullptr)
    , _prefBitDepth(nullptr)
    , _prefAlpha(nullptr)
    , _infoPixelFormat(nullptr)
    , _infoBitDepth(nullptr)
    , _infoBPP(nullptr)
    , _dnxhdCodecProfile(nullptr)
    , _encodeVideoRange(nullptr)
    , _hapFormat(nullptr)
    , _codec(nullptr)
    , _codecShortName(nullptr)
    , _crf(nullptr)
    , _x26xSpeed(nullptr)
    , _qscale(nullptr)
    , _bitrate(nullptr)
    , _bitrateTolerance(nullptr)
    , _quality(nullptr)
    , _gopSize(nullptr)
    , _bFrames(nullptr)
    , _writeNCLC(nullptr)
#if OFX_FFMPEG_MBDECISION
    , _mbDecision(nullptr)
#endif
    , _softwareFallback(nullptr)
    , _codecOptions(nullptr)
    , _formatOptions(nullptr)
{
    // also on the instance: Resolve and Nuke ignore it on the descriptor (ignored if the host lacks it)
    setSequentialRender(eSequentialRenderYes);
    _rodPixel.x1 = _rodPixel.y1 = 0;
    _rodPixel.x2 = _rodPixel.y2 = -1;
    _format = fetchChoiceParam(kParamFormat);
    _fps = fetchDoubleParam(kParamFPS);
    _fpsSet = fetchBooleanParam(kParamFPSSet);
    _fieldOrder = fetchChoiceParam(kParamFieldOrder);
    _prefPixelCoding = fetchChoiceParam(kParamPrefPixelCoding);
    _prefBitDepth = fetchChoiceParam(kParamPrefBitDepth);
    _prefAlpha = fetchBooleanParam(kParamPrefAlpha);
    _infoPixelFormat = fetchStringParam(kParamInfoPixelFormat);
    _infoBitDepth = fetchIntParam(kParamInfoBitDepth);
    _infoBPP = fetchIntParam(kParamInfoBPP);
    _dnxhdCodecProfile = fetchChoiceParam(kParamDNxHDCodecProfile);
    _encodeVideoRange = fetchChoiceParam(kParamDNxHDEncodeVideoRange);
    _hapFormat = fetchChoiceParam(kParamHapFormat);
    _codec = fetchChoiceParam(kParamCodec);
    _codecShortName = fetchStringParam(kParamCodecShortName);
    _crf = fetchChoiceParam(kParamCRF);
    _x26xSpeed = fetchChoiceParam(kParamX26xSpeed);
    _qscale = fetchDoubleParam(kParamQScale);
    _bitrate = fetchDoubleParam(kParamBitrate);
    _bitrateTolerance = fetchDoubleParam(kParamBitrateTolerance);
    _quality = fetchInt2DParam(kParamQuality);
    _gopSize = fetchIntParam(kParamGopSize);
    _bFrames = fetchIntParam(kParamBFrames);
    _writeNCLC = fetchBooleanParam(kParamWriteNCLC);
#if OFX_FFMPEG_MBDECISION
    _mbDecision = fetchChoiceParam(kParamMBDecision);
#endif
    _fastStart = fetchBooleanParam(kParamFastStart);
    _softwareFallback = fetchBooleanParam(kParamSoftwareFallback);
    _codecOptions = fetchStringParam(kParamCodecOptions);
    _formatOptions = fetchStringParam(kParamFormatOptions);
    _startTimecode = fetchStringParam(kParamStartTimecode);

    // syncPrivateData() is called by restoreStateFromParams()
}

WriteFFmpegPlugin::~WriteFFmpegPlugin()
{
    // a host may destroy the instance without endSequenceRender, e.g. after a failed render (#289)
    freeFormat();
}

bool
WriteFFmpegPlugin::isImageFile(const string& ext) const
{
    return FFmpegFile::isImageFile("." + ext);
}

/*static*/
bool
WriteFFmpegPlugin::isRec709Format(AVCodecID codecId,
                                  int height)
{
    // First check for codecs which require special handling:
    //  * JPEG codecs always use Rec 601.
    if (isJpegCodec(codecId)) {
        return false;
    }

    // Using method described in step 5 of QuickTimeCodecReader::setPreferredMetadata
    // #cristian: height >= 720 (HD); height < 720 (SD)
    return (height >= 720);
}

bool
WriteFFmpegPlugin::isPalFormat(const AVRational& displayRatio) const
{
    const AVRational palRatio = { 5, 4 };
    const bool isPAL = (displayRatio.num == 576) || (av_cmp_q(palRatio, displayRatio) == 0);

    return isPAL;
}

// Set the color tags of the video stream, once its pixel format is known. configureVideoStream() set the primaries
// and transfer function of the OCIO output colorspace (getColorInfo()), which are kept.
// - For a Y'CbCr pixel format (#340: from its descriptor, FFmpeg::pixelFormatIsYUV(), not from a list of encoders,
//   which missed e.g. libx264 and libx265), if getColorInfo() does not know the OCIO colorspace (the
//   transfer function is unspecified), the primaries and transfer function are those of the usual video formats:
//   BT.709 primaries for HD, EBU 3213 (BT.470BG) for PAL and SMPTE C (SMPTE 170M) for other SD formats, and the BT.709
//   transfer function. If it knows the colorspace but not its primaries (e.g. ACES or ACEScg), they stay
//   unspecified.
// - ProRes: the frame header (where prores_ks writes the transfer function of the frame as is, FFmpeg n9.0
//   libavcodec/proresenc_kostya.c:786-788) only allows the transfer_characteristic codes 0, 1 (BT.709), 2
//   (unspecified), 16 (PQ) and 18 (HLG) (SMPTE RDD 36): the BT.601 and BT.2020 transfer functions are the BT.709 one
//   (ITU-T H.273 codes 6, 14 and 15 are "functionally the same" as code 1), the others (sRGB, linear, log, gamma 2.2)
//   are unspecified.
// - The Y'CbCr matrix (AVCodecContext.colorspace, which the encoders and muxers write, e.g. libx264 in the VUI, FFmpeg
//   n9.0 libavcodec/libx264.c:1340-1341, and the mov muxer in the 'colr' atom, libavformat/movenc.c:2648-2650) is the
//   one that colourSpaceConvert() converts with: for a Y'CbCr pixel format, BT.2020 non-constant luminance with the
//   BT.2020 primaries (except for JPEG, which is always BT.601, and DNxHD/DNxHR, which is always BT.709, see
//   below), else BT.709 for HD and BT.601 (SMPTE 170M) for SD, and for an RGB pixel format, AVCOL_SPC_RGB
//   (libavutil/pixfmt.h: "order of coefficients is actually GBR"), so that every Y'CbCr stream and every RGB stream
//   is tagged.
void
WriteFFmpegPlugin::setColorTags(AVCodecContext* avCodecContext,
                                AVStream* avStream,
                                AVPixelFormat pixelFormat) const
{
    const bool isYUV = FFmpeg::pixelFormatIsYUV(pixelFormat);
    const bool isHD = isRec709Format(avCodecContext->codec_id, avCodecContext->height); // false for JPEG

    if (isYUV && (avCodecContext->color_trc == AVCOL_TRC_UNSPECIFIED)) {
        // getColorInfo() sets the transfer function of every colorspace it knows, except gamma 1.8
        if (avCodecContext->color_primaries == AVCOL_PRI_UNSPECIFIED) {
            const AVRational displayRatio = { avCodecContext->width, avCodecContext->height };
            if (isHD) {
                avCodecContext->color_primaries = AVCOL_PRI_BT709; // kQTPrimaries_ITU_R709_2
            } else if (isPalFormat(displayRatio)) {
                avCodecContext->color_primaries = AVCOL_PRI_BT470BG; // kQTPrimaries_EBU_3213
            } else {
                avCodecContext->color_primaries = AVCOL_PRI_SMPTE170M; // kQTPrimaries_SMPTE_C
            }
        }
        avCodecContext->color_trc = AVCOL_TRC_BT709; // kQTTransferFunction_ITU_R709_2
    }
    if (avCodecContext->codec_id == AV_CODEC_ID_PRORES) {
        switch (avCodecContext->color_trc) {
        case AVCOL_TRC_BT709:
        case AVCOL_TRC_UNSPECIFIED:
        case AVCOL_TRC_SMPTE2084:
        case AVCOL_TRC_ARIB_STD_B67:
            break;
        case AVCOL_TRC_SMPTE170M:
        case AVCOL_TRC_BT2020_10:
        case AVCOL_TRC_BT2020_12:
            avCodecContext->color_trc = AVCOL_TRC_BT709;
            break;
        default:
            avCodecContext->color_trc = AVCOL_TRC_UNSPECIFIED;
            break;
        }
    }

    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pixelFormat);
    if (isYUV) {
        const bool isJpeg = isJpegCodec(avCodecContext->codec_id);
        if (avCodecContext->codec_id == AV_CODEC_ID_DNXHD) {
            // DNxHD/DNxHR: the matrix is in the frame header, which FFmpeg's encoder always writes as BT.709 (bits 1-2
            // of byte 0x2c are 0, FFmpeg n8.0 libavcodec/dnxhdenc.c:545, n9.0.2 :544), and FFmpeg's decoder sets
            // the frame's matrix from it (n8.0 and n9.0.2 libavcodec/dnxhddec.c:237-242), so the stream's one (the
            // MOV 'colr' atom) is ignored: fill_frame_props() only uses it if the frame's is unspecified (n8.0
            // libavcodec/decode.c:564-565, n9.0.2 :582-583). So the BT.709 matrix, at all sizes and with the
            // BT.2020 primaries too: the one every decoder assumes for this file.
            avCodecContext->colorspace = AVCOL_SPC_BT709;
        } else if ((avCodecContext->color_primaries == AVCOL_PRI_BT2020) && !isJpeg) {
            avCodecContext->colorspace = AVCOL_SPC_BT2020_NCL;
        } else {
            avCodecContext->colorspace = isHD ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
        }
    } else if (desc && (desc->flags & AV_PIX_FMT_FLAG_RGB)) {
        avCodecContext->colorspace = AVCOL_SPC_RGB;
    }

    if (isYUV && _writeNCLC->getValue()) {
        // the codes as decimal numbers (they may have two digits, e.g. 13 for the sRGB transfer function)
        av_dict_set_int(&avStream->metadata, kNCLCPrimariesKey, (int64_t)avCodecContext->color_primaries, 0);
        av_dict_set_int(&avStream->metadata, kNCLCTransferKey, (int64_t)avCodecContext->color_trc, 0);
        av_dict_set_int(&avStream->metadata, kNCLCMatrixKey, (int64_t)avCodecContext->colorspace, 0);
    }
} // WriteFFmpegPlugin::setColorTags

// The primaries and transfer function of the OCIO output colorspace, or AVCOL_PRI_UNSPECIFIED and
// AVCOL_TRC_UNSPECIFIED if it is unknown. Every colorspace it knows gets a transfer function, even when its
// primaries stay unspecified (e.g. ACES), so setColorTags() reads an unspecified transfer function as "unknown
// colorspace".
void
WriteFFmpegPlugin::getColorInfo(AVColorPrimaries* color_primaries,
                                AVColorTransferCharacteristic* color_trc) const
{
    // AVCOL_PRI_RESERVED0   = 0,
    // AVCOL_PRI_BT709       = 1, ///< also ITU-R BT1361 / IEC 61966-2-4 / SMPTE RP177 Annex B
    // AVCOL_PRI_UNSPECIFIED = 2,
    // AVCOL_PRI_RESERVED    = 3,
    // AVCOL_PRI_BT470M      = 4, ///< also FCC Title 47 Code of Federal Regulations 73.682 (a)(20)
    //
    // AVCOL_PRI_BT470BG     = 5, ///< also ITU-R BT601-6 625 / ITU-R BT1358 625 / ITU-R BT1700 625 PAL & SECAM
    // AVCOL_PRI_SMPTE170M   = 6, ///< also ITU-R BT601-6 525 / ITU-R BT1358 525 / ITU-R BT1700 NTSC
    // AVCOL_PRI_SMPTE240M   = 7, ///< functionally identical to above
    // AVCOL_PRI_FILM        = 8, ///< colour filters using Illuminant C
    // AVCOL_PRI_BT2020      = 9, ///< ITU-R BT2020
    // AVCOL_PRI_SMPTE428    = 10, ///< SMPTE ST 428-1 (CIE 1931 XYZ)
    // AVCOL_PRI_SMPTE431    = 11, ///< SMPTE ST 431-2 (2011) / DCI P3
    // AVCOL_PRI_SMPTE432    = 12, ///< SMPTE ST 432-1 (2010) / P3 D65 / Display P3
    // (FFmpeg n9.0.2 libavutil/pixfmt.h:636-654)

    // AVCOL_TRC_RESERVED0    = 0,
    // AVCOL_TRC_BT709        = 1,  ///< also ITU-R BT1361
    // AVCOL_TRC_UNSPECIFIED  = 2,
    // AVCOL_TRC_RESERVED     = 3,
    // AVCOL_TRC_GAMMA22      = 4,  ///< also ITU-R BT470M / ITU-R BT1700 625 PAL & SECAM
    // AVCOL_TRC_GAMMA28      = 5,  ///< also ITU-R BT470BG
    // AVCOL_TRC_SMPTE170M    = 6,  ///< also ITU-R BT601-6 525 or 625 / ITU-R BT1358 525 or 625 / ITU-R BT1700 NTSC
    // AVCOL_TRC_SMPTE240M    = 7,
    // AVCOL_TRC_LINEAR       = 8,  ///< "Linear transfer characteristics"
    // AVCOL_TRC_LOG          = 9,  ///< "Logarithmic transfer characteristic (100:1 range)"
    // AVCOL_TRC_LOG_SQRT     = 10, ///< "Logarithmic transfer characteristic (100 * Sqrt(10) : 1 range)"
    // AVCOL_TRC_IEC61966_2_4 = 11, ///< IEC 61966-2-4
    // AVCOL_TRC_BT1361_ECG   = 12, ///< ITU-R BT1361 Extended Colour Gamut
    // AVCOL_TRC_IEC61966_2_1 = 13, ///< IEC 61966-2-1 (sRGB or sYCC)
    // AVCOL_TRC_BT2020_10    = 14, ///< ITU-R BT2020 for 10 bit system
    // AVCOL_TRC_BT2020_12    = 15, ///< ITU-R BT2020 for 12 bit system

    *color_primaries = AVCOL_PRI_UNSPECIFIED;
    *color_trc = AVCOL_TRC_UNSPECIFIED;

#ifdef OFX_IO_USING_OCIO
    string saved;
    assert(_ocio.get());
    _ocio->getOutputColorspace(saved);
    // the primaries and transfer function of the colorspace named selection; false if no test below matches its name
    auto colorInfoOfName = [&](const string& selection) {
        // The linear colorspaces first: their names often contain the name of their primaries ("Linear sRGB / REC.709
        // D65" in natron, "Linear Rec.709 (sRGB)" and lin_rec709_srgb in the OCIO 2 configs), which the other tests below
        // would take for a transfer function. The primaries are only those that the name gives, else unspecified: ITU-T
        // H.273 has no code for ACES AP0 and AP1, and no tag is better than a wrong one. The exceptions are "linear"
        // (nuke-default) and "Linear" (blender, Natron 2.5's default config), whose primaries are those of the config's
        // sRGB and rec709.
        const bool isLinear = (selection.find("linear") != string::npos) || (selection.find("Linear") != string::npos) || // natron, blender, OCIO 2
                              (selection.compare(0, 4, "lin_") == 0) || // lin_rec709_srgb, lin_ap0, ... in the OCIO 2 configs
                              (selection.find("ACES2065-1") != string::npos) || (selection.find("ACEScg") != string::npos) || // aces 1.x, OCIO 2
                              (selection == "aces") || // aces in aces
                              (selection == "lnf") || // lnf, lnh, ln16 in spi-anim and spi-vfx
                              (selection == "lnh") || (selection == "ln16");
        const bool isP3D65 = (selection.find("P3-D65") != string::npos) || (selection.find("P3 D65") != string::npos) || (selection.find("p3d65") != string::npos);
        if (isLinear) {
            *color_trc = AVCOL_TRC_LINEAR;
            if (selection.find("2020") != string::npos) {
                *color_primaries = AVCOL_PRI_BT2020;
            } else if (isP3D65) {
                *color_primaries = AVCOL_PRI_SMPTE432; // Display P3
            } else if ((selection.find("709") != string::npos) || (selection.find("sRGB") != string::npos) || (selection.find("srgb") != string::npos)) {
                *color_primaries = AVCOL_PRI_BT709;
            } else if ((selection == "linear") || (selection == "Linear")) {
                // reference of nuke-default and blender: Rec.709 primaries, like their sRGB/rec709
                *color_primaries = AVCOL_PRI_BT709;
            }
        } else if ((selection == "Gamma1.8") || (selection.compare(0, 4, "g18_") == 0)) {
            // Gamma1.8 in nuke-default, g18_rec709_tx in the OCIO 2 configs: ITU-T H.273 has no code for a gamma of
            // 1.8, so getColorInfo() leaves the tags unspecified, and setColorTags() gives a Y'CbCr stream the usual
            // video defaults (tested before Rec709: the alias names the primaries too)
        } else if (selection.compare(0, 4, "g22_") == 0) {
            // g22_rec709, g22_encoded_rec709, ... (aliases of "Gamma 2.2 Encoded Rec.709" in natron), g22_ap1_tx in the
            // OCIO 2 configs (tested before Rec709, which the name of the primaries would match)
            *color_primaries = (selection.find("rec709") != string::npos) ? AVCOL_PRI_BT709 : AVCOL_PRI_UNSPECIFIED;
            *color_trc = AVCOL_TRC_GAMMA22; ///< also ITU-R BT470M / ITU-R BT1700 625 PAL & SECAM
        } else if ((selection.find("sRGB") != string::npos) || // sRGB in nuke-default and blender
            (selection.find("srgb") != string::npos) || (selection == "sRGB Curve") || // natron
            (selection == "sRGB D65") || // blender-cycles
            (selection == "sRGB (D60 sim.)") || // out_srgbd60sim or "sRGB (D60 sim.)" in aces 1.0.0
            (selection == "out_srgbd60sim") || (selection == "rrt_srgb") || // rrt_srgb in aces
            (selection == "srgb8")) { // srgb8 in spi-vfx
            // "sRGB Encoded P3-D65" (Display P3) in natron; "sRGB Encoded AP1" (srgb_encoded_ap1, ...) in OCIO's studio
            // configs: ITU-T H.273 has no code for the ACES AP1 primaries, so they stay unspecified (this tests the
            // colorspace's name, not a codec or container name)
            const bool isAP1 = (selection.find("AP1") != string::npos) || (selection.find("ap1") != string::npos);
            *color_primaries = isP3D65 ? AVCOL_PRI_SMPTE432 : isAP1 ? AVCOL_PRI_UNSPECIFIED : AVCOL_PRI_BT709;
            *color_trc = AVCOL_TRC_IEC61966_2_1; ///< IEC 61966-2-1 (sRGB or sYCC)
        } else if ((selection.find("Rec709") != string::npos) || // Rec709 in nuke-default
                   (selection.find("rec709") != string::npos) || (selection == "Rec 709 Curve") || // natron
                   // BT.1886, the EOTF of BT.709 displays, has no code in ITU-T H.273, and BT.709 is the usual tag
                   // for it (as for natron's "Gamma 2.4 Encoded Rec.709", by its alias g24_encoded_rec709)
                   (selection == "Rec 1886 Curve") || // natron
                   (selection == "BT1886") || (selection == "Gamma2.4") || // nuke-default
                   (selection == "Rec.1886 - Curve") || // OCIO's built-in studio configs
                   (selection == "nuke_rec709") || // nuke_rec709 in blender
                   (selection == "Rec.709 - Full") || // aces 1.0.0
                   (selection == "out_rec709full") || // aces 1.0.0
                   (selection == "rrt_rec709_full_100nits") || // aces 0.7.1
                   (selection == "rrt_rec709") || // rrt_rec709 in aces
                   (selection == "hd10")) { // hd10 in spi-anim and spi-vfx
            *color_primaries = AVCOL_PRI_BT709;
            *color_trc = AVCOL_TRC_BT709; ///< also ITU-R BT1361
        } else if ((selection.find("KodakLog") != string::npos) || (selection.find("kodaklog") != string::npos) || (selection.find("Cineon") != string::npos) || // Cineon in nuke-default, blender
                   (selection.find("cineon") != string::npos) || (selection == "Cineon Log Curve") || // natron
                   (selection == "REDlogFilm") || // REDlogFilm in aces 1.0.0
                   (selection == "adx10") || (selection == "lg10") || // lg10 in spi-vfx and blender
                   (selection == "lm10") || (selection == "lgf")) {
            *color_primaries = AVCOL_PRI_BT709;
            *color_trc = AVCOL_TRC_LOG; ///< "Logarithmic transfer characteristic (100:1 range)"
        } else if ((selection.find("Gamma2.2") != string::npos) || (selection == "rrt_Gamma2.2") || (selection == "vd8") || // vd8, vd10, vd16 in spi-anim and spi-vfx
                   (selection == "vd10") || (selection == "vd16") || (selection == "VD16")) { // VD16 in blender
            *color_primaries = AVCOL_PRI_BT709;
            *color_trc = AVCOL_TRC_GAMMA22; ///< also ITU-R BT470M / ITU-R BT1700 625 PAL & SECAM
        } else if ((selection.find("Rec2020") != string::npos) || (selection == "Rec 2020 12 Bit Curve")) { // natron
            *color_primaries = AVCOL_PRI_BT2020;
            *color_trc = AVCOL_TRC_BT2020_12;
        } else {
            return false;
        }

        return true;
    };
    // the tags of the first of the names of the param's value (a role, as a menu edit saves it, an alias or a
    // colorspace) that the tests above match (GenericOCIO::colorspaceNamesToMatch(): its colorspace's own name, e.g.
    // compositing_log is Cineon Log Curve in Natron's natron config, then its aliases, e.g. g24_encoded_rec709 for
    // "Gamma 2.4 Encoded Rec.709" and g22_encoded_rec709 for "Gamma 2.2 Encoded Rec.709" in Natron's natron config,
    // then the value), the names that WriteOIIO and WritePNG match too
    for (const string& name : _ocio->colorspaceNamesToMatch(saved)) {
        if (colorInfoOfName(name)) {
            break;
        }
    }
#endif // ifdef OFX_IO_USING_OCIO
} // WriteFFmpegPlugin::getColorInfo

// Is fmt one of the named muxers of libavformat/movenc.c? The muxers of movenc.c are those with a write_tmcd option
// (#344: their AVClass has it, FFmpeg n9.1 movenc.c:130, rather than a list of their names). mov_init() sets the mode
// of each from its name (n9.1 movenc.c:8343-8354), and the modes change what the muxer writes (the tmcd track, the
// compressor name). FFmpeg has no flag or option that tells the modes apart, so the names that select a mode are
// tested here, as movenc does (an exception to the format-agnostic rule).
static bool
isMovencMuxerNamed(const AVOutputFormat* fmt,
                   std::initializer_list<const char*> names)
{
    if (!muxerHasOption(fmt, "write_tmcd")) {
        return false;
    }
    for (const char* name : names) {
        if (!std::strcmp(fmt->name, name)) {
            return true;
        }
    }

    return false;
}

// Does the output format write the start timecode as a timecode (tmcd) track?
// The muxers that can are those of libavformat/movenc.c (isMovencMuxerNamed()).
// In mov_init() (n8.0 movenc.c:7999-8000, n9.0.2 movenc.c:8341-8342), the write_tmcd muxer
// option is -1 (auto) by default, which writes a tmcd track only in the mov and mp4 formats ("mov->write_tmcd == -1
// && (mov->mode == MODE_MOV || mov->mode == MODE_MP4) || mov->write_tmcd == 1"), and the user may set
// it in the Format Options: write_tmcd=0 writes no tmcd track, and write_tmcd=1 writes one in every
// format of the mov family (e.g. 3gp). That default is resolved by the muxer's init, which needs an output file, so the
// names of the two formats are tested here, as movenc does (isMovencMuxerNamed()).
bool
WriteFFmpegPlugin::writesTimecodeTrack(const AVOutputFormat* fmt) const
{
    if (!muxerHasOption(fmt, "write_tmcd")) {
        return false;
    }
    int64_t writeTmcd = -1; // auto
    string str;
    _formatOptions->getValue(str);
    AVDictionaryHolder options;
    string error;
    const AVDictionaryEntry* e = nullptr;
    // a syntax error in the Format Options is reported when rendering
    if (parseOptionString(str, options.ptr(), &error) && (e = av_dict_get(options.get(), "write_tmcd", nullptr, 0))) {
        // let the muxer parse the value, as avformat_init_output() does (an invalid value makes it fail)
        AVFormatContext* ctx = nullptr;
        if ((avformat_alloc_output_context2(&ctx, fmt, nullptr, nullptr) >= 0) && ctx) {
            if (ctx->priv_data && (av_opt_set(ctx->priv_data, "write_tmcd", e->value, 0) >= 0)) {
                av_opt_get_int(ctx->priv_data, "write_tmcd", 0, &writeTmcd);
            }
            avformat_free_context(ctx);
        }
    }

    return (writeTmcd == 1) || ((writeTmcd == -1) && isMovencMuxerNamed(fmt, { "mov", "mp4" }));
}

// The validated and normalized Start Timecode, or an empty string if it is empty.
// fmt is the output format (may be null if unknown).
// Returns false and sets error if it is invalid.
bool
WriteFFmpegPlugin::getStartTimecode(const AVOutputFormat* fmt,
                                    string* canonical,
                                    string* error) const
{
    canonical->clear();
    string str;
    _startTimecode->getValue(str);
    const char* const whitespace = " \t\r\n";
    const size_t first = str.find_first_not_of(whitespace);
    if (first == string::npos) {
        return true;
    }
    str = str.substr(first, str.find_last_not_of(whitespace) - first + 1);
    // the avg_frame_rate of the video stream (see configureVideoStream()), which the muxer uses for the timecode
    const AVRational rate = frameRateFromFps(_fps->getValue());
    if (!parseTimecode(str, rate, writesTimecodeTrack(fmt) ? fmt->name : nullptr, canonical, error)) {
        *error = string("Invalid ") + kParamStartTimecodeLabel + ": " + *error;

        return false;
    }

    return true;
}

namespace {
// The AVOption of an encoder's private class (not an AV_OPT_TYPE_CONST), or nullptr. With AV_OPT_SEARCH_FAKE_OBJ,
// av_opt_find() searches the class without an encoder instance: its first argument is then a pointer to a pointer
// to the AVClass, which it only reads, but whose type is void* (FFmpeg n9.1 libavutil/opt.h), hence the const_cast.
const AVOption*
encoderOption(const AVCodec* codec,
              const char* name)
{
    if (!codec->priv_class) {
        return nullptr;
    }

    return av_opt_find(const_cast<const AVClass**>(&codec->priv_class), name, nullptr, 0, AV_OPT_SEARCH_FAKE_OBJ);
}

// The rate control settings that a lossy encoder reads from AVCodecContext: bit_rate, bit_rate_tolerance,
// global_quality (with AV_CODEC_FLAG_QSCALE), and qmin and qmax. FFmpeg exposes no property for which of these generic
// fields an encoder reads: they are AVCodecContext fields, which every encoder has, and the encoder defaults that would
// tell (FFCodecDefault) are internal to libavcodec. The mpegvideo encoders are detected by their shared options (see
// GetCodecSupportedParams()); the others are in kEncoderRateControl.
enum class RateControl : unsigned
{
    eNone = 0,
    eBitrate = 1u << 0,
    eBitrateTol = 1u << 1,
    eQScale = 1u << 2,
    eQRange = 1u << 3,
};

constexpr RateControl
operator|(RateControl a,
          RateControl b)
{
    return static_cast<RateControl>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

constexpr bool
hasRateControl(RateControl set,
               RateControl flag)
{
    return (static_cast<unsigned>(set) & static_cast<unsigned>(flag)) != 0;
}

struct EncoderRateControl {
    const char* encoder; // AVCodec::name
    RateControl flags;
};

// The lossy encoders that are not in this table and not mpegvideo encoders get RateControl::eBitrate |
// RateControl::eQRange. This is wrong for snow (mpegvideo rate control without mpv_flags, FFmpeg n9.1
// libavcodec/snowenc.c:236 and :1833), asv1/asv2 (global_quality, asvenc.c:384-388) and a64multi
// (a64multienc.c:217-220), which are not in the Codec menu (FFmpegFile.cpp's allowlist). Only the mpegvideo encoders
// (ratecontrol.c:994) read bit_rate_tolerance; libopenh264 reads bit_rate, qmax and qmin
// (libopenh264enc.c:142-148). svq1, jpeg2000, cinepak and libxvid read Global Quality from the quality of each frame
// (AVFrame.quality), which encode() copies from global_quality, as fftools does (fftools/ffmpeg_enc.c:887).
const EncoderRateControl kEncoderRateControl[] = {
    { "svq1", RateControl::eQScale }, // svq1enc.c:641 (svq1 has its own AVClass, without mpv_flags, svq1enc.c:700)
    { "jpeg2000", RateControl::eQScale }, // j2kenc.c:1487
    { "cinepak", RateControl::eQScale }, // cinepakenc.c:1173
    { "libxvid", RateControl::eBitrate | RateControl::eQScale | RateControl::eQRange }, // libxvid.c:548-551, 607, 799
    { "libtheora", RateControl::eBitrate | RateControl::eQScale }, // libtheoraenc.c:232-241
    { "vc2", RateControl::eBitrate }, // vc2enc.c:969
    // no rate control field: options of their own, or none
    { "libopenjpeg", RateControl::eNone }, // its rate is compression_level (libopenjpegenc.c:339)
    { "hap", RateControl::eNone }, // its "format", "chunks" and "compressor" options (hapenc.c:334)
    { "jpegls", RateControl::eNone }, // its "pred" option (jpeglsenc.c:460)
    { "cfhd", RateControl::eNone }, // its "quality" option (cfhdenc.c:831)
    { "exr", RateControl::eNone }, // its "compression" option (exrenc.c:526)
};
} // namespace

void
WriteFFmpegPlugin::checkChoiceParams(std::optional<double> time)
{
    // (read as beginEncode() reads them, with getValue(); the visibility of the hidden ones follows the Codec, which
    // doesn't animate)
    // (not the Codec: a project may select it by its codecShortName, out of the menu of this FFmpeg build, see
    // selectedCodec(); the hidden ones are not used)
    for (ChoiceParam* param : { _format, _fieldOrder, _prefPixelCoding, _prefBitDepth, _dnxhdCodecProfile, _encodeVideoRange, _hapFormat, _crf, _x26xSpeed }) {
        if ( param && !param->getIsSecret() ) {
            checkChoiceValue(*this, *param, param->getValue());
        }
    }
    GenericWriterPlugin::checkChoiceParams(time);
}

FieldOrderEnum
WriteFFmpegPlugin::fieldOrderOption() const
{
    const FieldOrderEnum fieldOrder = ofxsChoiceToEnum(_fieldOrder->getValue(), eFieldOrderBFF).value_or(eFieldOrderProgressive);

    return fieldOrder;
}

DNxHDCodecProfileEnum
WriteFFmpegPlugin::dnxhdCodecProfileOption() const
{
    const DNxHDCodecProfileEnum profile = ofxsChoiceToEnum(_dnxhdCodecProfile->getValue(), eDNxHDCodecProfileHR444YUV).value_or(eDNxHDCodecProfileHR444);

    return profile;
}

CRFEnum
WriteFFmpegPlugin::crfOption() const
{
    const CRFEnum crf = ofxsChoiceToEnum(_crf->getValue(), eCRFLowest).value_or(eCRFMedium);

    return crf;
}

// The error of a Field Order that the input or the DNxHD Codec Profile can not have (whatever the image size), or an
// empty string (#332): an interlaced input written as progressive, an interlaced DNxHR (FFmpeg's encoder: "Interlaced
// encoding is not supported for DNxHR profiles.", libavcodec/dnxhdenc.c:454-458 in n9.0.2), and DNxHD 440x and 36,
// which have no interlaced CID (kDNxHDCids).
string
WriteFFmpegPlugin::fieldOrderError() const
{
    const bool interlaced = (fieldOrderOption() != eFieldOrderProgressive);
    if (!interlaced) {
        if (_inputClip && (_inputClip->getFieldOrder() != eFieldNone)) {
            return string("The input is interlaced, and the ") + kParamFieldOrderLabel
                + " is Progressive: set it to the field order of the input (Top Field First or Bottom Field First).";
        }

        return string();
    }
    const int codec = selectedCodecIndex();
    if ((codec < 0) || (FFmpegSingleton::Instance().getCodecsIds()[codec] != AV_CODEC_ID_DNXHD)) {
        return string();
    }
    const DNxHDCodecProfileEnum profile = dnxhdCodecProfileOption();
    if (isDNxHR(profile)) {
        return string("DNxHR has no interlaced profile: choose a DNxHD profile (") + AVID_DNXHD_422_220X_NAME + ", "
            + AVID_DNXHD_422_220_NAME + " or " + AVID_DNXHD_422_145_NAME + " write 1080i), or set the " + kParamFieldOrderLabel
            + " to Progressive.";
    }
    if (!dnxhdHasInterlacing(profile, true)) {
        return string(dnxhdProfileName(profile)) + " has no interlaced variant: use "
            + (profile == eDNxHDCodecProfile36 ? AVID_DNXHD_422_145_NAME : AVID_DNXHD_422_220X_NAME) + " in 1920x1080i, or set the "
            + kParamFieldOrderLabel + " to Progressive.";
    }

    return string();
}

// The errors in the current settings that make beginEncode() fail, one per line, or an empty string.
string
WriteFFmpegPlugin::getSettingsErrors() const
{
    string errors;
    auto addError = [&errors](const string& error) {
        if (!errors.empty()) {
            errors += '\n';
        }
        errors += error;
    };
    // the same message as in beginEncode()
    {
        string error;
        AVDictionaryHolder codecOptions;
        if (!parseOptionsParam(_codecOptions, kParamCodecOptionsLabel, codecOptions.ptr(), &error)) {
            addError(error);
        }
        AVDictionaryHolder formatOptions;
        if (!parseOptionsParam(_formatOptions, kParamFormatOptionsLabel, formatOptions.ptr(), &error)) {
            addError(error);
        }
    }
    const AVOutputFormat* fmt = initFormat();
    if (fmt) {
        const AVCodec* videoCodec = initCodec(fmt);
        if (!videoCodec) {
            addError(missingEncoderError());
        } else if (!codecCompatible(fmt, videoCodec->id)) {
            addError("The " + codecNotInContainerError(videoCodec, fmt));
        }
    }
    string canonical, error;
    if (!getStartTimecode(fmt, &canonical, &error)) {
        addError(error);
    }
    const string fieldError = fieldOrderError();
    if (!fieldError.empty()) {
        addError(fieldError);
    }

    return errors;
}

// Show the errors in the current settings in the persistent message, or clear it if there are none.
// A persistent message stays "until explicitly cleared by an effect" (ofxMessage.h), and each new one
// replaces the previous one, so all the current errors are checked and shown together, whatever
// param changed. The persistent message must also be cleared when there is no error, "or render() is
// not called by Nuke after an error" (GenericWriterPlugin::changedParam()). beginEncode() checks the
// same settings again.
// The message is not set again if it is the one that this function last set, and nothing else may have changed it
// since (#149: e.g. the warning that the encoder can not write alpha was set again on each param change, and Natron
// updates the node at each call): see _shownSettingsMessage.
void
WriteFFmpegPlugin::updatePersistentMessage()
{
    ShownSettingsMessage message;
    message.known = true;
    message.text = getSettingsErrors();
    message.isError = !message.text.empty();
    if (!message.isError) {
        message.text = getSettingsWarnings(); // (empty: the message is cleared)
    }
    unsigned long generation = 0;
    {
        std::lock_guard<std::mutex> guard(_shownSettingsMessageMutex);
        if ((_renderDepth == 0) && _shownSettingsMessage.known && (_shownSettingsMessage.isError == message.isError)
            && (_shownSettingsMessage.text == message.text)) {
            return;
        }
        generation = _shownSettingsMessageGeneration;
    }
    if (message.text.empty()) {
        clearPersistentMessage();
    } else {
        setPersistentMessage(message.isError ? Message::eMessageError : Message::eMessageWarning, "", message.text);
    }
    std::lock_guard<std::mutex> guard(_shownSettingsMessageMutex);
    if ((_renderDepth == 0) && (generation == _shownSettingsMessageGeneration)) {
        _shownSettingsMessage = message;
    }
}

// Something else than updatePersistentMessage() may set or clear the persistent message (see _shownSettingsMessage).
void
WriteFFmpegPlugin::forgetShownSettingsMessage()
{
    std::lock_guard<std::mutex> guard(_shownSettingsMessageMutex);
    _shownSettingsMessage = ShownSettingsMessage();
    ++_shownSettingsMessageGeneration;
}

// A sequence render sets and clears the persistent message from beginSequenceRender to endSequenceRender: see
// _shownSettingsMessage. Sequence renders may overlap (the second one fails), so this counts them.
void
WriteFFmpegPlugin::setRenderActive(bool active)
{
    std::lock_guard<std::mutex> guard(_shownSettingsMessageMutex);
    _renderDepth = active ? (_renderDepth + 1) : (std::max)(0, _renderDepth - 1);
    _shownSettingsMessage = ShownSettingsMessage();
    ++_shownSettingsMessageGeneration;
}

// #650, #668: whether the first packet pkt of the opened encoder, given a pixel format with alpha, decodes without
// alpha. An encoder may write no alpha layer without an error (hevc_videotoolbox in a macOS virtual machine), and the
// parameter sets may still list one, so the packet is decoded, single-threaded, with the parameters of the written
// stream: the format is the decoded frame's, or, if the decoder delays its output, the one it selected. Only for a
// decoder with layers (hasLayeredDecoder()): elsewhere the alpha is a channel of the pixel format, or side data that
// the decoder ignores (VP9 in WebM), which this would report as dropped. False if it does not decode.
static bool
decodesWithoutAlpha(const AVCodecParameters* written,
                    const AVPacket* pkt)
{
    if (!written || !pkt) {
        return false;
    }
    if (!hasLayeredDecoder(written->codec_id)) {
        return false;
    }
    const AVCodec* decoder = avcodec_find_decoder(written->codec_id);
    AVCodecContext* ctx = avcodec_alloc_context3(decoder);
    bool noAlpha = false;
    if (ctx) {
        ctx->thread_count = 1;
        ctx->get_format = FFmpeg::firstSoftwarePixelFormat; // (as ReadFFmpeg's decoders: the format with alpha, #642)
        AVFrame* frame = av_frame_alloc();
        if (frame && (avcodec_parameters_to_context(ctx, written) >= 0) && (avcodec_open2(ctx, decoder, nullptr) >= 0)
            && (avcodec_send_packet(ctx, pkt) >= 0)) {
            const AVPixelFormat decoded = (avcodec_receive_frame(ctx, frame) >= 0) ? AVPixelFormat(frame->format) : ctx->pix_fmt;
            noAlpha = (decoded != AV_PIX_FMT_NONE) && !FFmpeg::pixelFormatAlpha(decoded);
        }
        av_frame_free(&frame);
    }
    avcodec_free_context(&ctx);

    return noAlpha;
}

// #650: the warning when the encoder, given the pixel format target with alpha, writes a stream without alpha (see
// decodesWithoutAlpha())
static string
noAlphaWrittenMessage(const AVCodec* videoCodec,
                      AVPixelFormat target)
{
    const char* targetName = av_get_pix_fmt_name(target);

    return string("Alpha is checked, but the ") + (videoCodec ? videoCodec->name : "?") + " encoder, given the " + (targetName ? targetName : "?")
        + " pixel format, writes no alpha layer: the alpha channel is dropped. This encoder may not write alpha on this"
          " computer (e.g. in a virtual machine): choose another codec to keep the alpha.";
}

// The message shown when the encoder can not write alpha (see getPixelFormats()).
static string
alphaDroppedMessage(const AVCodec* videoCodec,
                    AVPixelFormat alphaFormat,
                    AVPixelFormat targetFormat)
{
    const char* alphaName = av_get_pix_fmt_name(alphaFormat);
    const char* targetName = av_get_pix_fmt_name(targetFormat);

    return string("The ") + videoCodec->name + " encoder can not write alpha: it can not be opened with the pixel format "
        + (alphaName ? alphaName : "?") + ", although it lists it. The alpha channel is dropped, and the pixel format "
        + (targetName ? targetName : "?") + " is written.";
}

// The value of the "format" option of the Hap encoder that the Hap Format param selects.
const char*
WriteFFmpegPlugin::hapFormatOption() const
{
    switch (ofxsChoiceToEnum(_hapFormat->getValue(), eHapFormatHapQ).value_or(eHapFormatHap)) {
    case eHapFormatHap:
        break;
    case eHapFormatHapAlpha:
        return kHapFormatOptionAlpha;
    case eHapFormatHapQ:
        return "hap_q";
    }

    return "hap";
}

// #76, #868: the warning that says why the alpha is dropped although the encoder is given a pixel format with alpha, or an
// empty string if it is written. The settings are read on a context that gets the ones of the plug-in that matter here,
// then the Codec Options that the encoder is opened with (codecOptions, which take precedence, as in openCodec()):
// - alpha_quality (hevc_videotoolbox, whose default is 0: videotoolboxenc.c:589-597, 1420-1432 and 2963 in FFmpeg n9.1)
//   and alpha_bits (prores_ks, whose default is 16: proresenc_kostya.c:798 and 1019): an encoder with one of these
//   options writes the alpha only if it is above 0;
// - Hap: the only pixel format is RGBA (hapenc.c:364), but only the textures of Hap Alpha hold the alpha;
// - ProRes: the 422 profiles have no alpha, whatever the pixel format (prores_ks and prores_videotoolbox);
// - VP8 and VP9: the alpha is a second stream in the side data of the packets, which only the Matroska and WebM muxers
//   write (matroskaenc.c); the others drop it without an error.
// FFmpeg has no query for the last three, hence the tests on the codec (#335).
// codecShortName: the Codec menu entry (a prores_ks profile).
string
WriteFFmpegPlugin::alphaDroppedBySettings(const AVOutputFormat* fmt,
                                          const AVCodec* videoCodec,
                                          const string& codecShortName,
                                          const string& codecOptions) const
{
    const string dropped = ": the alpha channel is dropped. ";
    if (((videoCodec->id == AV_CODEC_ID_VP8) || (videoCodec->id == AV_CODEC_ID_VP9)) && !av_match_name(fmt->name, "matroska,webm")) {
        return string("Alpha is checked, but the ") + fmt->name + " container can not store the alpha of the " + videoCodec->name + " encoder"
            + dropped + "Write a .webm or .mkv file to keep it.";
    }
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> ctx(avcodec_alloc_context3(videoCodec), [](AVCodecContext* c) { avcodec_free_context(&c); });
    if (!ctx) {
        return string();
    }
    if (videoCodec->id == AV_CODEC_ID_HAP) {
        av_opt_set(ctx->priv_data, "format", hapFormatOption(), 0);
    }
    if (isProresKs(videoCodec)) {
        av_opt_set(ctx->priv_data, "profile", getProfileStringFromShortName(codecShortName), 0);
    }
    AVDictionaryHolder options;
    string error;
    if (!parseOptionString(codecOptions, options.ptr(), &error)) {
        av_dict_free(options.ptr()); // (the render fails with this error)
    }
    for (const char* name : { "alpha_quality", "alpha_bits", "format", "profile" }) {
        const AVDictionaryEntry* entry = av_dict_get(options.get(), name, nullptr, 0);
        if (entry) {
            av_opt_set(ctx.get(), name, entry->value, AV_OPT_SEARCH_CHILDREN);
        }
    }
    for (const char* name : { "alpha_quality", "alpha_bits" }) {
        double value = 0.;
        if ((av_opt_get_double(ctx.get(), name, AV_OPT_SEARCH_CHILDREN, &value) >= 0) && !(value > 0.)) {
            return string("Alpha is checked, but the ") + videoCodec->name + " encoder writes no alpha channel with its " + name + " option at 0"
                + (av_dict_get(options.get(), name, nullptr, 0) ? "" : " (its default)") + dropped + "Set " + name + " above 0 in the "
                + kParamCodecOptionsLabel + (std::strcmp(name, "alpha_quality") ? "" : " (e.g. alpha_quality=0.5)") + " to write it.";
        }
    }
    int64_t value = 0;
    if (videoCodec->id == AV_CODEC_ID_HAP) {
        const AVOption* const withAlpha = av_opt_find(ctx->priv_data, kHapFormatOptionAlpha, "format", 0, 0);
        if (withAlpha && (av_opt_get_int(ctx->priv_data, "format", 0, &value) >= 0) && (value != withAlpha->default_val.i64)) {
            return string("Alpha is checked, but only ") + kHapAlphaLabel + " has an alpha channel" + dropped + "Set " + kParamHapFormatLabelText + " to "
                + kHapAlphaLabel + (av_dict_get(options.get(), "format", nullptr, 0) ? string(", and remove format from the ") + kParamCodecOptionsLabel + "," : string())
                + " to write it.";
        }
    } else if ((videoCodec->id == AV_CODEC_ID_PRORES) && (av_opt_get_int(ctx.get(), "profile", AV_OPT_SEARCH_CHILDREN, &value) >= 0)
               && (value >= AV_PROFILE_PRORES_PROXY) && (value < AV_PROFILE_PRORES_4444)) {
        // (a negative value: the profile is chosen from the pixel format)
        return string("Alpha is checked, but the ProRes 422 profile set in the ") + kParamCodecOptionsLabel + " has no alpha channel" + dropped
            + "Set profile to 4444 to write it.";
    }

    return string();
}

// The warnings about the file that is written with the pixel format target (one per line, or an empty string): the
// codec of the project was replaced (codecReplacedMessage()), rawvideo has no pixel format with the Pref. params in
// this container (rawvideoFallbackMessage()), or the encoder can not write alpha (alphaDroppedMessage(), if
// alphaFormat, the format with alpha that it lists, is not AV_PIX_FMT_NONE), or alpha is wanted (prefAlpha) and target
// has none, or the settings drop it (alphaDropped: the warning of alphaDroppedBySettings(), or an empty string). If
// alpha is wanted and target has it, with no such warning, *checkFirstPacketAlpha (if not null, once the encoder is
// open) is set: whether the alpha is written is then checked on the first packet (noAlphaWrittenMessage()).
string
WriteFFmpegPlugin::encodeWarnings(const AVOutputFormat* fmt,
                                  const AVCodec* videoCodec,
                                  FFmpeg::PixelCodingEnum prefPixelCoding,
                                  int prefBitDepth,
                                  bool prefAlpha,
                                  AVPixelFormat target,
                                  AVPixelFormat alphaFormat,
                                  const string& alphaDropped,
                                  bool* checkFirstPacketAlpha) const
{
    if (checkFirstPacketAlpha) {
        *checkFirstPacketAlpha = false;
    }
    string warnings;
    const string replaced = codecReplaced();
    if (!replaced.empty()) {
        const std::optional<MissingCodecReplacement> replacement = missingCodecReplacement(replaced);
        assert(replacement); // replaceMissingCodec() only replaces these encoders
        if (replacement) {
            warnings += codecReplacedMessage(*replacement, fmt, target) + "\n";
        }
    }
    warnings += rawvideoFallbackMessage(fmt, videoCodec, prefPixelCoding, prefBitDepth, prefAlpha, target);
    if (!warnings.empty() && (warnings.back() != '\n')) {
        warnings += "\n";
    }
    if (videoCodec && (alphaFormat != AV_PIX_FMT_NONE)) {
        warnings += alphaDroppedMessage(videoCodec, alphaFormat, target);
    } else if (!alphaDropped.empty()) {
        warnings += alphaDropped;
    } else if (videoCodec && prefAlpha && FFmpeg::pixelFormatAlpha(target) && checkFirstPacketAlpha) {
        // #650: the encoder opens with a format with alpha: whether it writes the alpha is known from its first packet
        // (see decodesWithoutAlpha() and writeVideo())
        *checkFirstPacketAlpha = true;
    } else if (videoCodec && prefAlpha && (target != AV_PIX_FMT_NONE) && !FFmpeg::pixelFormatAlpha(target)
               && (videoCodec->id != AV_CODEC_ID_RAWVIDEO)) {
        // #149: alpha is wanted, but the pixel format has none (the encoder, or the profile, lists no pixel format with
        // alpha, e.g. libx265 without alpha support, or ProRes 422), which was not reported (rawvideo: see
        // rawvideoFallbackMessage())
        const char* targetName = av_get_pix_fmt_name(target);
        warnings += string("Alpha is checked, but the ") + videoCodec->name + " encoder writes the " + (targetName ? targetName : "?")
            + " pixel format, which has no alpha channel: the alpha channel is dropped.";
    }
    if (!warnings.empty() && (warnings.back() == '\n')) {
        warnings.pop_back();
    }

    return warnings;
}

// The warnings about the current settings, shown in the persistent message if there is no error (see
// encodeWarnings()). They do not depend on the size of the image (beginEncode() knows it).
string
WriteFFmpegPlugin::getSettingsWarnings() const
{
    const AVOutputFormat* fmt = initFormat();
    const AVCodec* videoCodec = initCodec(fmt);
    if (!videoCodec) {
        return encodeWarnings(nullptr, nullptr, FFmpeg::ePixelCodingNone, 0, false, AV_PIX_FMT_NONE, AV_PIX_FMT_NONE, string());
    }
    const bool alpha = alphaEnabled();
    // #76: a hardware encoder is probed once (probeHardwareEncoder()), when it is selected or loaded
    const bool hardwareUnavailable = isHardwareEncoder(videoCodec) && !probeHardwareEncoder(videoCodec).opens;
    if (!alpha && codecReplaced().empty() && (videoCodec->id != AV_CODEC_ID_RAWVIDEO)
        && (fieldOrderOption() == eFieldOrderProgressive) && !hardwareUnavailable) {
        // (no warning)
        return string();
    }
    FFmpeg::PixelCodingEnum pixelCoding;
    int bitdepth;
    getPixelPreferences(&pixelCoding, &bitdepth);
    AVPixelFormat alphaFormat = AV_PIX_FMT_NONE;
    AVPixelFormat targetPixelFormat = AV_PIX_FMT_NONE;
    AVPixelFormat rgbBufferPixelFormat = AV_PIX_FMT_NONE;
    getPixelFormats(fmt, videoCodec, pixelCoding, bitdepth, alpha, rgbBufferPixelFormat, targetPixelFormat, &alphaFormat);
    string warnings = hardwareEncoderWarning(videoCodec);
    string codecOptions;
    _codecOptions->getValue(codecOptions);
    const string alphaDropped = (alpha && FFmpeg::pixelFormatAlpha(targetPixelFormat))
        ? alphaDroppedBySettings(fmt, videoCodec, selectedCodecShortName(), codecOptions)
        : string();
    const string otherWarnings = encodeWarnings(fmt, videoCodec, pixelCoding, bitdepth, alpha, targetPixelFormat, alphaFormat, alphaDropped);
    if (!otherWarnings.empty()) {
        warnings += (warnings.empty() ? "" : "\n") + otherWarnings;
    }
    const string fieldWarnings = fieldOrderWarnings(videoCodec, targetPixelFormat);
    if (!fieldWarnings.empty()) {
        warnings += (warnings.empty() ? "" : "\n") + fieldWarnings;
    }

    return warnings;
}

// The output format. If the Format is "Default", it is guessed from filename, which is the file being
// rendered (beginEncode()), or by default the value of the filename param (e.g. when a param changes).
const AVOutputFormat*
WriteFFmpegPlugin::initFormat(const string* filename) const
{
    assert(_format);
    int format = _format->getValue();
    const AVOutputFormat* fmt = nullptr;

    if (!format) { // first item is "Default"
        string fileParam;
        if (!filename) {
            _fileParam->getValue(fileParam);
            filename = &fileParam;
        }
        const char* file = filename->c_str();
        const bool fileSpecified = strlen(file);
        // If a file name has not yet been set, assume mov format by default
        fmt = av_guess_format(fileSpecified ? nullptr : "mov", file, nullptr);
    } else {
        const vector<string>& formatsShortNames = FFmpegSingleton::Instance().getFormatsShortNames();
        // (none for a value out of range: checkChoiceParams())
        if ( (format > 0) && ( format < static_cast<int>( formatsShortNames.size() ) ) ) {
            fmt = av_guess_format(formatsShortNames[format].c_str(), nullptr, nullptr);
        }
    }

    return fmt;
}

// The encoder of the selected Codec menu entry, or nullptr if fmt is nullptr, or if the params select no codec of this
// FFmpeg (unavailableCodecError()), or if the encoder is missing (missingEncoderError()).
const AVCodec*
WriteFFmpegPlugin::initCodec(const AVOutputFormat* fmt) const
{
    if (!fmt) {
        return nullptr;
    }
    assert(_codec);
    const int codec = selectedCodecIndex();
    if (codec < 0) {
        return nullptr;
    }

    // The encoder of the menu entry, and no other one: if it is missing from this FFmpeg build (e.g. the ProRes
    // entries without prores_ks), the render fails, instead of using the default encoder of the container (#388).
    return avcodec_find_encoder_by_name(getCodecFromShortName(FFmpegSingleton::Instance().getCodecsShortNames()[codec]));
}

// The error when initCodec() fails on a container: the encoder of the selected Codec menu entry is missing.
string
WriteFFmpegPlugin::missingEncoderError() const
{
    const int codec = selectedCodecIndex();
    if (codec < 0) {
        return "Unable to find codec";
    }

    return string("Unable to find codec \"") + getCodecFromShortName(FFmpegSingleton::Instance().getCodecsShortNames()[codec])
        + "\": this encoder is not in the FFmpeg build";
}

// The Pref. Pixel Coding and Bit Depth params.
void
WriteFFmpegPlugin::getPixelPreferences(FFmpeg::PixelCodingEnum* pixelCoding,
                                       int* bitdepth) const
{
    // the Pref. params that replaceMissingCodec() sets, if the params still select the replacement of a missing codec
    // (a render that no main thread action preceded, #398)
    const std::optional<MissingCodecReplacement> replacement = selectedCodec().replacement;
    // (a value out of range is the default, ePrefPixelCodingYUV422, and ePrefBitDepth8 below)
    const PrefPixelCodingEnum prefPixelCoding = ofxsChoiceToEnum(_prefPixelCoding->getValue(), ePrefPixelCodingXYZ).value_or(ePrefPixelCodingYUV422);
    const PrefBitDepthEnum prefBitDepth = ofxsChoiceToEnum(_prefBitDepth->getValue(), ePrefBitDepth16).value_or(ePrefBitDepth8);
    switch (replacement ? replacement->pixelCoding : prefPixelCoding) {
    case ePrefPixelCodingYUV420:
        *pixelCoding = FFmpeg::ePixelCodingYUV420;
        break;
    case ePrefPixelCodingYUV422:
    default:
        *pixelCoding = FFmpeg::ePixelCodingYUV422;
        break;
    case ePrefPixelCodingYUV444:
        *pixelCoding = FFmpeg::ePixelCodingYUV444;
        break;
    case ePrefPixelCodingRGB:
        *pixelCoding = FFmpeg::ePixelCodingRGB;
        break;
    case ePrefPixelCodingXYZ:
        *pixelCoding = FFmpeg::ePixelCodingXYZ;
        break;
    }
    switch (replacement ? replacement->bitDepth : prefBitDepth) {
    case ePrefBitDepth8:
    default:
        *bitdepth = 8;
        break;
    case ePrefBitDepth10:
        *bitdepth = 10;
        break;
    case ePrefBitDepth12:
        *bitdepth = 12;
        break;
    case ePrefBitDepth16:
        *bitdepth = 16;
        break;
    }
}

// The Codec Options that correctEncoderSettings() may correct, and whether the user set each of them (only those are
// worth a warning: the others are the encoder's or WriteFFmpeg's values).
struct UserEncoderOptions {
    bool bf = false;
    bool qmax = false;
    bool mbd = false;
};

// Corrects the settings of ctx (after the Codec Options were applied) that FFmpeg's encoders accept but mishandle, so
// that neither WriteFFmpeg nor the Codec Options can trigger those bugs. Returns the warnings about the Codec Options
// that were corrected (user), one per line, or "".
static string
correctEncoderSettings(AVCodecContext* ctx,
                       const AVCodec* codec,
                       const UserEncoderOptions& user)
{
    string warnings;
    // #389: an encoder without AV_CODEC_CAP_DELAY never gets the flush (NULL) frame (FFmpeg n9.0.2
    // libavcodec/encode.c:359-363), so the frames that it holds back for B-frames are lost at the end of the movie,
    // e.g. libxvid, which writes B-frames (libxvid.c:675) without that capability (:912). The mpegvideo encoders
    // refuse B-frames without it (mpegvideo_enc.c:605-608), and the others ignore max_b_frames. The Max B-Frames param
    // is hidden for them (GetCodecSupportedParams()), but "bf" in the Codec Options sets them.
    if ((ctx->max_b_frames > 0) && !(codec->capabilities & AV_CODEC_CAP_DELAY)) {
        if (user.bf) {
            const AVCodecDescriptor* desc = avcodec_descriptor_get(codec->id);
            const bool reorders = desc && (desc->props & AV_CODEC_PROP_REORDER);
            warnings += string("bf=") + std::to_string(ctx->max_b_frames) + " in " + kParamCodecOptionsLabel + " is ignored: the "
                        + codec->name + " encoder cannot delay frames, so "
                        + (reorders ? "the last frames of a movie with B-frames would be lost.\n" : "it cannot write B-frames.\n");
        }
        ctx->max_b_frames = 0;
    }
    if (codec->id == AV_CODEC_ID_DNXHD) {
        // Two bugs of FFmpeg's dnxhd encoder (still in n9.1), which no option of the encoder avoids:
        // - #267, #330: it stores the qscale of each macroblock in a uint8_t (n9.0.2 libavcodec/dnxhdenc.h:101,
        //   mb_qscale), but its default qmax is 1024 (dnxhdenc.c:1340): a qscale above 255 wraps, the slices overflow,
        //   and libavcodec aborts (put_bits.h assertion) on high-entropy images (e.g. binary noise in DNxHR 444), or
        //   with mbd=rd in 10 bits. Its rate control keeps the qscale below qmax (dnxhdenc.c:1001, 1022 and 1119), so
        //   256 is the largest safe qmax. A frame that needs a qscale near 255 or more then fails cleanly ("Cannot
        //   encode frame"). Natron's FFmpeg port carries a local fix (mb_qscale in 16 bits, not upstream yet), with
        //   which a higher qmax would be safe, but it can not be detected at run time, and the other FFmpeg builds
        //   abort the host. Once upstream fixes it, apply this only below that LIBAVCODEC_VERSION.
        // - #269: in 10 bits (the only depth above 8 of the encoder's pixel formats), the rate-distortion macroblock
        //   decision (mbd=rd) badly damages the image (its distortion estimate in dnxhd_calc_bits_thread() is wrong,
        //   and overflows 32 bits in dnxhd_encode_rdo(), dnxhdenc.c:1025): the default decision is used instead. In 8
        //   bits, it is fine.
        if (ctx->qmax > kDNxHDMaxQmax) {
            if (user.qmax) {
                warnings += string("qmax=") + std::to_string(ctx->qmax) + " in " + kParamCodecOptionsLabel + " is reduced to "
                            + std::to_string(kDNxHDMaxQmax) + ": above it, FFmpeg's dnxhd encoder may crash. A frame that needs a higher qmax"
                            " then fails to encode.\n";
            }
            ctx->qmax = kDNxHDMaxQmax;
        }
        if ((ctx->mb_decision == FF_MB_DECISION_RD) && (FFmpeg::pixelFormatBitDepth(ctx->pix_fmt) > 8)) {
            if (user.mbd) {
                warnings += string("mbd=rd in ") + kParamCodecOptionsLabel
                            + " is ignored: in 10 bits, FFmpeg's dnxhd encoder damages the image with it.\n";
            }
            ctx->mb_decision = FF_MB_DECISION_SIMPLE;
        }
    }
    if (!warnings.empty()) {
        warnings.pop_back();
    }

    return warnings;
}

// Opens the encoder as avcodec_open2(ctx, codec, options) does, but applies the options first (as avcodec_open2() does,
// with av_opt_set_dict2(avctx, options, AV_OPT_SEARCH_CHILDREN), FFmpeg n9.0.2 libavcodec/avcodec.c:226, and as the
// ffmpeg CLI does, fftools/ffmpeg_mux_init.c:1373), so that correctEncoderSettings() corrects what they set. The
// recognized options are removed from *options. If warnings is not null, it gets the warnings of
// correctEncoderSettings().
static int
openEncoder(AVCodecContext* ctx,
            const AVCodec* codec,
            AVDictionary** options,
            string* warnings = nullptr)
{
    UserEncoderOptions user;
    if (options) {
        user.bf = av_dict_get(*options, "bf", nullptr, 0) != nullptr;
        user.qmax = av_dict_get(*options, "qmax", nullptr, 0) != nullptr;
        user.mbd = av_dict_get(*options, "mbd", nullptr, 0) != nullptr;
        const int ret = av_opt_set_dict2(ctx, options, AV_OPT_SEARCH_CHILDREN);
        if (ret < 0) {
            return ret;
        }
    }
    const string w = correctEncoderSettings(ctx, codec, user);
    if (warnings) {
        *warnings = w;
    }

    return avcodec_open2(ctx, codec, options);
}

// Whether the encoder can be opened with this pixel format and these AVCodecContext flags (on a small image, with the
// user's Codec Options, #149). Encoders may list pixel formats that they can not encode, e.g. libx265 lists yuva420p if
// FFmpeg was built with a libx265 that has alpha support, but fails in avcodec_open2() with "Loaded libx265 does not
// support alpha layer encoding" if the libx265 loaded at run time does not have it. The result is cached for the
// process, by encoder, pixel format, flags and Codec Options (codecOptions, the param's string: an option string with a
// syntax error is probed without options, and fails at render), so it grows with each Codec Options string that is
// probed. The encoder is opened outside of a render, on the main thread, with the user's Codec Options: an option that
// makes the encoder create a file when it opens (e.g. x265-params=csv=... or pass=1:stats=...) creates it then too.
// The probe is silent (#149): its av_log() messages get a log level offset that hides them (log_level_offset, which
// av_vlog() adds, FFmpeg n9.0.2 libavutil/log.c:465-467), and an encoder with an "x265-params" option (libx265, which
// logs through x265's own logger, at the level that get_x265_log_level() derives from the same offset, in the other
// direction: libavcodec/libx265.c:254-268 and 307) gets log-level=none, which x265-params applies after it (:520-536).
// A hardware encoder (isHardwareEncoder()) is not opened, and is said to open: this probe would open the device on the
// main thread for each pixel format and Codec Options (which may be slow, crash in a driver, or take one of the
// device's limited encoding sessions), whereas probeHardwareEncoder() opens it once per process; and on a computer
// without the device both probes of the alpha check would fail, which gives the same answer (#76). The field coding
// check does not ask (encoderCodesFields()).
static bool
encoderOpens(const AVCodec* codec,
             AVPixelFormat pixelFormat,
             const string& codecOptions,
             int flags = 0)
{
    if (isHardwareEncoder(codec)) {
        return true;
    }
    static IOMutex mutex;
    static std::map<std::tuple<const AVCodec*, int, string, int>, bool> cache;
    IOAutoMutex lock(mutex);
    const std::tuple<const AVCodec*, int, string, int> key(codec, (int)pixelFormat, codecOptions, flags);
    const auto it = cache.find(key);
    if (it != cache.end()) {
        return it->second;
    }
    AVDictionaryHolder options;
    {
        string error;
        if (!parseOptionString(codecOptions, options.ptr(), &error)) {
            av_dict_free(options.ptr());
        }
    }
    if (encoderOption(codec, "x265-params")) {
        const AVDictionaryEntry* e = av_dict_get(options.get(), "x265-params", nullptr, 0);
        const string params = (e ? string(e->value) + ":" : string()) + "log-level=none";
        av_dict_set(options.ptr(), "x265-params", params.c_str(), 0);
    }
    bool opens = false;
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (ctx) {
        ctx->width = 64;
        ctx->height = 64;
        ctx->pix_fmt = pixelFormat;
        ctx->time_base = av_make_q(1, 25);
        ctx->framerate = av_make_q(25, 1);
        ctx->bits_per_raw_sample = FFmpeg::pixelFormatBitDepth(pixelFormat);
        ctx->flags |= flags;
        ctx->log_level_offset = 1000; // (above AV_LOG_TRACE: nothing is printed)
        opens = openEncoder(ctx, codec, options.ptr()) >= 0;
        avcodec_free_context(&ctx);
    }
    cache[key] = opens;

    return opens;
}

// The flags of field coding (#332), which "ffmpeg -flags +ildct+ilme" sets: FFmpeg has no capability flag that says
// which encoders take them. Those that code interlaced pictures read them (e.g. mpeg2video and mpeg4,
// libavcodec/mpegvideo_enc.c:766-770 in n9.0.2, dnxhd, prores_ks, libx264), the other mpegvideo encoders (mjpeg,
// mpeg1video, h263p, flv, msmpeg4, msmpeg4v2) fail to open with them ("interlacing not supported by codec"), and the
// others ignore them, except png, which then writes Adam7-interlaced images (pngenc.c:1200). An encoder that takes them
// and ignores them (e.g. libx265, libvpx-vp9, libaom-av1) codes progressive pictures, tagged interlaced, and no warning
// says it: an open test can not tell it from an encoder that codes fields.
constexpr int kFieldCodingFlags = AV_CODEC_FLAG_INTERLACED_DCT | AV_CODEC_FLAG_INTERLACED_ME;

// Whether the encoder takes the flags of field coding with this pixel format: it opens with them, or it does not open
// without them either on the small image of encoderOpens() (e.g. dnxhd, whose sizes are fixed), which says nothing.
// A hardware encoder is not asked for field coding (#76): it can not be probed (encoderOpens()), some refuse to open with
// the flags on a device that has no field coding (NVENC, nvenc.c:483-488 in n9.0.2), and VideoToolbox ignores them
// (videotoolboxenc.c reads neither flag). Its stream is then only marked interlaced, with the warning of
// fieldOrderWarnings(); flags=+ildct+ilme in the Codec Options asks for field coding.
static bool
encoderCodesFields(const AVCodec* codec,
                   AVPixelFormat pixelFormat,
                   const string& codecOptions)
{
    if (isHardwareEncoder(codec)) {
        return false;
    }
    return encoderOpens(codec, pixelFormat, codecOptions, kFieldCodingFlags) || !encoderOpens(codec, pixelFormat, codecOptions);
}

// For an interlaced Field Order, sets the flags of field coding on the codec context of the encoder, if it takes them
// (encoderCodesFields()); returns false if it does not (the stream and the frames are then only marked interlaced, as
// "ffmpeg -vf setfield=tff" does for an encoder without -flags +ildct).
bool
WriteFFmpegPlugin::setFieldCoding(AVCodecContext* avCodecContext,
                                  const AVCodec* videoCodec) const
{
    if ((avCodecContext->field_order != AV_FIELD_TB) && (avCodecContext->field_order != AV_FIELD_BT)) {
        return true;
    }
    string codecOptions;
    _codecOptions->getValue(codecOptions);
    if (!encoderCodesFields(videoCodec, avCodecContext->pix_fmt, codecOptions)) {
        return false;
    }
    avCodecContext->flags |= kFieldCodingFlags;

    return true;
}

// The warnings about the Field Order (#332), one per line, or an empty string: the encoder can not code fields (see
// setFieldCoding()), or the input has the other field order. An OFX image counts its rows from the bottom
// (kOfxImageFieldLower: "rows 0,2,4.... occuring first", ofxImageEffect.h:1715-1716), and an interlaced image has an
// even number of lines: Lower is the bottom field first, Upper the top field first.
string
WriteFFmpegPlugin::fieldOrderWarnings(const AVCodec* videoCodec,
                                      AVPixelFormat target) const
{
    const FieldOrderEnum fieldOrder = fieldOrderOption();
    if (fieldOrder == eFieldOrderProgressive) {
        return string();
    }
    string warnings;
    string codecOptions;
    _codecOptions->getValue(codecOptions);
    if (videoCodec && (target != AV_PIX_FMT_NONE) && !encoderCodesFields(videoCodec, target, codecOptions)) {
        if (isHardwareEncoder(videoCodec)) {
            warnings = string("The ") + videoCodec->name + " encoder uses hardware, and is not asked to code interlaced pictures: "
                "each image is coded as one progressive picture, and the stream is only marked interlaced (unless "
                "flags=+ildct+ilme is in the Codec Options, which some hardware encoders take to code fields).";
        } else {
            warnings = string("The ") + videoCodec->name + " encoder can not code interlaced pictures: each image is coded as one "
                "progressive picture, and the stream is only marked interlaced.";
        }
    }
    const FieldEnum inputFieldOrder = _inputClip ? _inputClip->getFieldOrder() : eFieldNone;
    if (((inputFieldOrder == eFieldLower) && (fieldOrder == eFieldOrderTFF)) || ((inputFieldOrder == eFieldUpper) && (fieldOrder == eFieldOrderBFF))) {
        warnings += string(warnings.empty() ? "" : "\n") + "The input is " + (inputFieldOrder == eFieldLower ? "bottom" : "top")
            + " field first, and the " + kParamFieldOrderLabel + " is " + (fieldOrder == eFieldOrderTFF ? "Top" : "Bottom")
            + " Field First: the fields are written in the order of the " + kParamFieldOrderLabel + ".";
    }

    return warnings;
}

// #76: the Codec menu entry that a render with the hardware encoder hw falls back to (Software Fallback), or "" if
// there is none: the first entry of the Codec menu (so only the encoders that WriteFFmpeg writes with, FFmpegFile's
// allowlist) that is an encoder of the same codec ID, by its own name, and is neither a hardware nor an experimental
// encoder. "By its own name" reuses the menu's mapping (getCodecFromShortName()) and names no codec: it skips the
// entries that map to another encoder, whose settings come from the entry. Chosen by capabilities and codec ID, never
// by name; the fallback's pixel format follows the hardware encoder's (beginEncode()).
// The one exception is ProRes (#335, #637): prores_ks's entries are its profiles (prores_ksapch, ...), and there is no
// generic way to choose one, so a hardware ProRes encoder falls back to the prores_ks entry of proresKsProfile
// (proresKsProfileOfHardware()), or with -1 to the first one.
static string
softwareFallbackShortName(const AVCodec* hw,
                          const int proresKsProfile)
{
    if (!hw) {
        return string();
    }
    for (const string& shortName : FFmpegSingleton::Instance().getCodecsShortNames()) {
        const char* const name = getCodecFromShortName(shortName);
        const AVCodec* c = name ? avcodec_find_encoder_by_name(name) : nullptr;
        if (!c || (c->id != hw->id) || isHardwareEncoder(c) || (c->capabilities & AV_CODEC_CAP_EXPERIMENTAL)) {
            continue;
        }
        if (shortName == name) {
            return shortName;
        }
        if ((hw->id == AV_CODEC_ID_PRORES) && isProresKs(c) && ((proresKsProfile < 0) || (getProfileFromShortName(shortName) == proresKsProfile))) {
            return shortName;
        }
    }

    return string();
}

// The encoder of softwareFallbackShortName() (for ProRes, prores_ks), or nullptr.
static const AVCodec*
softwareFallbackEncoder(const AVCodec* hw)
{
    const string shortName = softwareFallbackShortName(hw, -1);

    return shortName.empty() ? nullptr : avcodec_find_encoder_by_name(getCodecFromShortName(shortName));
}

// #637 (a #335 case): the prores_ks profile (kProresProfile*) of the profile that the hardware ProRes encoder hw writes
// with these Codec Options and its pixel format hwTarget: its "profile" AVOption, read through the AVOption API
// (prores_videotoolbox: proxy, lt, standard, hq, 4444, xq, videotoolboxenc.c:2913-2920 in n9.0.2), and for its
// default, auto, the profile it resolves it to: 4444 for a format with alpha or 4:4:4 chroma, else 422
// (videotoolboxenc.c:553-559). An encoder without that option counts as auto.
static int
proresKsProfileOfHardware(const AVCodec* hw,
                          const AVDictionary* codecOptions,
                          const AVPixelFormat hwTarget)
{
    int64_t profile = AV_PROFILE_UNKNOWN;
    AVCodecContext* ctx = hw ? avcodec_alloc_context3(hw) : nullptr;
    if (ctx && ctx->priv_data) {
        const AVDictionaryEntry* entry = av_dict_get(codecOptions, "profile", nullptr, 0);
        if (entry) {
            av_opt_set(ctx->priv_data, "profile", entry->value, 0); // (a named constant or a number)
        }
        if (av_opt_get_int(ctx->priv_data, "profile", 0, &profile) < 0) {
            profile = AV_PROFILE_UNKNOWN;
        }
    }
    avcodec_free_context(&ctx);
    switch (profile) {
    case AV_PROFILE_PRORES_PROXY:
        return kProresProfileProxy;
    case AV_PROFILE_PRORES_LT:
        return kProresProfileLT;
    case AV_PROFILE_PRORES_STANDARD:
        return kProresProfileSQ;
    case AV_PROFILE_PRORES_HQ:
        return kProresProfileHQ;
    case AV_PROFILE_PRORES_4444:
        return kProresProfile4444;
    case AV_PROFILE_PRORES_XQ:
        return kProresProfile4444XQ;
    default: {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(hwTarget);

        return (desc && ((desc->flags & AV_PIX_FMT_FLAG_ALPHA) || (desc->log2_chroma_w == 0))) ? kProresProfile4444 : kProresProfileSQ;
    }
    }
}

// #76: the warning about the selected hardware encoder, if it does not open on this computer without the Codec Options
// (probeHardwareEncoder(), which does not use them: they may make it open, e.g. require_sw=1 for VideoToolbox), and
// what a render does then (Software Fallback, softwareFallbackEncoder()), or "".
string
WriteFFmpegPlugin::hardwareEncoderWarning(const AVCodec* videoCodec) const
{
    if (!isHardwareEncoder(videoCodec)) {
        return string();
    }
    const HardwareEncoderProbe probe = probeHardwareEncoder(videoCodec);
    if (probe.opens) {
        return string();
    }
    string warning = string(videoCodec->name) + " does not open on this computer without " + kParamCodecOptionsLabel
        + " (no device or driver?): " + probe.error + ".";
    const AVCodec* fallback = _softwareFallback->getValue() ? softwareFallbackEncoder(videoCodec) : nullptr;
    if (fallback) {
        warning += string(" If it does not open at render, the movie is encoded with ") + fallback->name + " (" + kParamSoftwareFallbackLabel
            + "), with the settings shown here but without the " + kParamCodecOptionsLabel + ".";
    } else if (_softwareFallback->getValue()) {
        warning += string(" If it does not open at render, the render fails: the Codec menu has no software encoder of ")
            + avcodec_get_name(videoCodec->id) + " to fall back to.";
    } else {
        warning += string(" If it does not open at render, the render fails (") + kParamSoftwareFallbackLabel + " is unchecked).";
    }

    return warning;
}

// #76: the report of the Hardware Encoders button: each hardware encoder of the Codec menu, probed again
// (probeHardwareEncoder(), whose results the warning of the selected encoder uses too).
static string
hardwareEncodersReport()
{
    string report;
    for (const string& shortName : FFmpegSingleton::Instance().getCodecsShortNames()) {
        const AVCodec* codec = avcodec_find_encoder_by_name(getCodecFromShortName(shortName));
        if (!isHardwareEncoder(codec)) {
            continue;
        }
        const HardwareEncoderProbe probe = probeHardwareEncoder(codec, /*fresh=*/true);
        report += string(codec->name) + " (" + (codec->long_name ? codec->long_name : "") + "): "
            + (probe.opens ? string("available") : "unavailable: " + probe.error) + "\n";
    }
    if (report.empty()) {
        return "This FFmpeg has no hardware encoder in the Codec menu.";
    }

    return report + "These are opened without the " + kParamCodecOptionsLabel + ". A render whose hardware encoder is unavailable uses a software"
        " encoder of the same codec instead when " + kParamSoftwareFallbackLabel + " is checked.";
}

// The pixel format to encode with, and the RGB pixel format to convert from.
// If alpha is wanted, but the encoder can not be opened with the selected format with alpha, whereas it can
// with the format selected without alpha, the latter is selected, and *outDroppedAlphaFormat is set to the format with
// alpha (else to AV_PIX_FMT_NONE). codecShortName: the Codec menu entry, if not the selected one (a prores_ks profile
// entry of Software Fallback, #637).
void
WriteFFmpegPlugin::getPixelFormats(const AVOutputFormat* fmt,
                                   const AVCodec* videoCodec,
                                   FFmpeg::PixelCodingEnum prefPixelCoding,
                                   int prefBitDepth,
                                   bool prefAlpha,
                                   AVPixelFormat& outRgbBufferPixelFormat,
                                   AVPixelFormat& outTargetPixelFormat,
                                   AVPixelFormat* outDroppedAlphaFormat,
                                   const string* codecShortName) const
{
    if (outDroppedAlphaFormat) {
        *outDroppedAlphaFormat = AV_PIX_FMT_NONE;
    }
    getPixelFormatsFromList(fmt, videoCodec, prefPixelCoding, prefBitDepth, prefAlpha, outRgbBufferPixelFormat, outTargetPixelFormat, codecShortName);
    // (not for prores_ks: its profile sets the pixel format, with or without alpha, see getPixelFormatsFromList())
    if (!videoCodec || !prefAlpha || !FFmpeg::pixelFormatAlpha(outTargetPixelFormat) || isProresKs(videoCodec)) {
        return;
    }
    AVPixelFormat rgbBufferPixelFormat = AV_PIX_FMT_NONE;
    AVPixelFormat targetPixelFormat = AV_PIX_FMT_NONE;
    getPixelFormatsFromList(fmt, videoCodec, prefPixelCoding, prefBitDepth, false, rgbBufferPixelFormat, targetPixelFormat);
    string codecOptions;
    _codecOptions->getValue(codecOptions);
    if (FFmpeg::pixelFormatAlpha(targetPixelFormat) || encoderOpens(videoCodec, outTargetPixelFormat, codecOptions)
        || !encoderOpens(videoCodec, targetPixelFormat, codecOptions)) {
        // keep the format with alpha if it opens, or if the one without alpha does not open either (the
        // error is then reported when rendering)
        return;
    }
    if (outDroppedAlphaFormat) {
        *outDroppedAlphaFormat = outTargetPixelFormat;
    }
    outRgbBufferPixelFormat = rgbBufferPixelFormat;
    outTargetPixelFormat = targetPixelFormat;
}

// The pixel format selected from the formats that the encoder lists (or the ones it is known to use), in the container
// fmt (which gives the pixel formats of rawvideo, see encoderPixelFormats()).
void
WriteFFmpegPlugin::getPixelFormatsFromList(const AVOutputFormat* fmt,
                                           const AVCodec* videoCodec,
                                           FFmpeg::PixelCodingEnum prefPixelCoding,
                                           int prefBitDepth,
                                           bool prefAlpha,
                                           AVPixelFormat& outRgbBufferPixelFormat,
                                           AVPixelFormat& outTargetPixelFormat,
                                           const string* codecShortName) const
{
    assert(videoCodec);
    if (!videoCodec) {
        outRgbBufferPixelFormat = AV_PIX_FMT_NONE;
        outTargetPixelFormat = AV_PIX_FMT_NONE;

        return;
    }
    if (isProresKs(videoCodec)) {
        const int profile = getProfileFromShortName(codecShortName ? *codecShortName : selectedCodecShortName());
        if (profile == kProresProfile4444 || profile == kProresProfile4444XQ) {
            // ProRes 4444 and 4444 XQ are Y'CbCr 4:4:4, with an optional alpha channel
            if (prefAlpha) {
                outTargetPixelFormat = AV_PIX_FMT_YUVA444P10;
            } else {
                outTargetPixelFormat = AV_PIX_FMT_YUV444P10;
            }
        } else {
            // in prores_ks, all other profiles use AV_PIX_FMT_YUV422P10
            outTargetPixelFormat = AV_PIX_FMT_YUV422P10;
        }
    } else if (AV_CODEC_ID_DNXHD == videoCodec->id) {
        DNxHDCodecProfileEnum dnxhdCodecProfile = dnxhdCodecProfileOption();
        // FFmpeg's dnxhd encoder takes yuv422p (8 bit), and yuv422p10, yuv444p10 and gbrp10 (10 bit), and
        // dnxhd_encode_init() checks the pixel format of each DNxHR profile (libavcodec/dnxhdenc.c:358-390 and :1355
        // in n9.1, the same one line further in n8.0)
        if (dnxhdCodecProfile == eDNxHDCodecProfileHR444) {
            // yuv444p10 or gbrp10 (dnxhdenc.c:369-376): RGB, as decided in #135
            outTargetPixelFormat = AV_PIX_FMT_GBRP10;
        } else if (dnxhdCodecProfile == eDNxHDCodecProfileHR444YUV) {
            // #315: Y'CbCr 4:4:4, which the frame header says (bit 0 of byte 0x2c, dnxhdenc.c:544 in n9.0.2)
            outTargetPixelFormat = AV_PIX_FMT_YUV444P10;
        } else if (dnxhdCodecProfile == eDNxHDCodecProfileHRHQX) {
            // yuv422p10 only (dnxhdenc.c:378-382)
            outTargetPixelFormat = AV_PIX_FMT_YUV422P10;
        } else if ((dnxhdCodecProfile == eDNxHDCodecProfileHRHQ) || (dnxhdCodecProfile == eDNxHDCodecProfileHRSQ) || (dnxhdCodecProfile == eDNxHDCodecProfileHRLB)) {
            // yuv422p only (dnxhdenc.c:384-390)
            outTargetPixelFormat = AV_PIX_FMT_YUV422P;
        } else if ((dnxhdCodecProfile == eDNxHDCodecProfile220x) || (dnxhdCodecProfile == eDNxHDCodecProfile440x)) {
            // DNxHD: the bit depth of the pixel format selects the CID (ff_dnxhd_find_cid()): 10 bit for CIDs 1235
            // and 1250
            outTargetPixelFormat = AV_PIX_FMT_YUV422P10;
        } else {
            // 8 bit for CIDs 1237, 1238, 1251, 1252 and 1253
            outTargetPixelFormat = AV_PIX_FMT_YUV422P;
        }
    } else if (encoderPixelFormats(videoCodec, fmt) != nullptr) {
        // This is the most frequent path, where we can guess best pix format using ffmpeg.
        // find highest bit depth pix fmt.
        const AVPixelFormat* const pixFormats = encoderPixelFormats(videoCodec, fmt);
        const AVPixelFormat* currPixFormat = pixFormats;

        int prefBPP = FFmpeg::pixelFormatBPPFromSpec(prefPixelCoding, prefBitDepth, prefAlpha);

        // A format with alpha is never selected if alpha is not wanted (unless the codec only has formats with
        // alpha): the encoder may not support it (e.g. libx265 compiled without alpha support, whose only 10-bit
        // or 4:2:2-compatible format with BPP >= 20 is yuva420p if it is 8-bit only), and it is useless.
        bool hasFormatWithoutAlpha = false;
        for (const AVPixelFormat* f = currPixFormat; *f != -1; ++f) {
            if (!FFmpeg::pixelFormatAlpha(*f)) {
                hasFormatWithoutAlpha = true;
                break;
            }
        }
        const bool excludeAlpha = !prefAlpha && hasFormatWithoutAlpha;

        // First, try to find the format with the smallest BPP that fits into the preferences
        bool prefFound = false;
        int prefFoundBPP = 1024; // large number
        int prefFoundBitDepth = 1024; // large number
        AVPixelFormat prefFoundFormat = AV_PIX_FMT_NONE;

        // Then, if the bit depth is not available (e.g. a libx265 compiled for 8-bit only), get the format that fits
        // the pixel coding and alpha preferences with the highest bit depth, and the smallest BPP.
        bool depthFound = false;
        int depthFoundBPP = 1024; // large number
        int depthFoundBitDepth = 0;
        AVPixelFormat depthFoundFormat = AV_PIX_FMT_NONE;

        // Second, If no format is found that fits the prefs, get the format that has a BPP equal or a bit higher.
        bool higherFound = false;
        int higherFoundBPP = 1024; // large number
        int higherFoundBitDepth = 1024; // large number
        AVPixelFormat higherFoundFormat = AV_PIX_FMT_NONE;

        // Third, if no such format is found, get the format that has the highest BPP
        int highestBPP = 0;
        int highestBPPBitDepth = 0;
        AVPixelFormat highestBPPFormat = AV_PIX_FMT_NONE;

        while (*currPixFormat != -1) {
            FFmpeg::PixelCodingEnum currCoding = FFmpeg::pixelFormatCoding(*currPixFormat);
            int currBitDepth = FFmpeg::pixelFormatBitDepth(*currPixFormat);
            int currBPP = FFmpeg::pixelFormatBPP(*currPixFormat);
            bool currAlpha = FFmpeg::pixelFormatAlpha(*currPixFormat);
            if (excludeAlpha && currAlpha) {
                currPixFormat++;
                continue;
            }

            // First, try to find the format with the smallest BPP that fits into the preferences
            if ((int)currCoding >= (int)prefPixelCoding && currBitDepth >= prefBitDepth && currAlpha == prefAlpha && currBPP < prefFoundBPP) {
                prefFound = true;
                prefFoundBPP = currBPP;
                prefFoundBitDepth = currBitDepth;
                prefFoundFormat = *currPixFormat;
            }

            // Then, the format that fits the pixel coding and alpha preferences, with the highest bit depth
            if ((int)currCoding >= (int)prefPixelCoding && currAlpha == prefAlpha
                && (currBitDepth > depthFoundBitDepth || (currBitDepth == depthFoundBitDepth && currBPP < depthFoundBPP))) {
                depthFound = true;
                depthFoundBPP = currBPP;
                depthFoundBitDepth = currBitDepth;
                depthFoundFormat = *currPixFormat;
            }

            // Second, If no format is found that fits the prefs, get the format that has a BPP equal or a bit higher.
            if (currBPP >= prefBPP && currBPP < higherFoundBPP) {
                higherFound = true;
                higherFoundBPP = currBPP;
                higherFoundBitDepth = currBitDepth;
                higherFoundFormat = *currPixFormat;
            }

            // Third, if no such format is found, get the format that has the highest BPP
            if (currBPP > highestBPP) {
                highestBPP = currBPP;
                highestBPPBitDepth = currBitDepth;
                highestBPPFormat = *currPixFormat;
            }
            currPixFormat++;
        }

        // get the pixel depth for the selected format
        int selectedBitDepth;
        int selectedBPP;
        AVPixelFormat selectedFormat;

        // no format has the Pref. pixel coding (or a better one): keep the Pref. bit depth (#76)
        const AVPixelFormat keptDepthFormat = (prefFound || depthFound) ? AV_PIX_FMT_NONE : FFmpeg::pixelFormatKeepingBitDepth(pixFormats, prefPixelCoding, prefBitDepth, prefAlpha);
        if (prefFound) {
            selectedBitDepth = prefFoundBitDepth;
            selectedBPP = prefFoundBPP;
            selectedFormat = prefFoundFormat;
        } else if (depthFound) {
            selectedBitDepth = depthFoundBitDepth;
            selectedBPP = depthFoundBPP;
            selectedFormat = depthFoundFormat;
        } else if (keptDepthFormat != AV_PIX_FMT_NONE) {
            selectedBitDepth = FFmpeg::pixelFormatBitDepth(keptDepthFormat);
            selectedBPP = FFmpeg::pixelFormatBPP(keptDepthFormat);
            selectedFormat = keptDepthFormat;
        } else if (higherFound) {
            selectedBitDepth = higherFoundBitDepth;
            selectedBPP = higherFoundBPP;
            selectedFormat = higherFoundFormat;
        } else {
            selectedBitDepth = highestBPPBitDepth;
            selectedBPP = highestBPP;
            selectedFormat = highestBPPFormat;
        }

        // figure out rgbBufferPixelFormat from this.
        outRgbBufferPixelFormat = GetRGBPixelFormatFromBitDepth(selectedBitDepth, prefAlpha);

        // call best_pix_fmt using the full list.
        const int hasAlphaInt = prefAlpha ? 1 : 0;

        if (prefFound || depthFound || (keptDepthFormat != AV_PIX_FMT_NONE)) {
            outTargetPixelFormat = selectedFormat;
        } else {
            // gather the formats that have the target BPP (avcodec_find_best_pix_fmt_of_list doesn't do the best job:
            // it prefers yuv422p over yuv422p10)
            vector<AVPixelFormat> bestFormats;
            currPixFormat = pixFormats;
            while (*currPixFormat != -1) {
                int currBPP = FFmpeg::pixelFormatBPP(*currPixFormat);
                if (currBPP == selectedBPP && !(excludeAlpha && FFmpeg::pixelFormatAlpha(*currPixFormat))) {
                    bestFormats.push_back(*currPixFormat);
                }
                currPixFormat++;
            }
            bestFormats.push_back(AV_PIX_FMT_NONE);

            // FFmpeg bug https://trac.ffmpeg.org/ticket/5223 : do not pass &loss as the last parameter:
            // there is a bug in avcodec_find_best_pix_fmt_of_list: the loss mask is not the same for all pixel formats
            // (the loss of first format is used a a mask for the second, etc) so that if the first pixel format
            // loses resolution, resolution loss is not considered for other formats.
            // If we pass NULL, the considered loss is ~0 for all formats
            outTargetPixelFormat = avcodec_find_best_pix_fmt_of_list(/*codecPixelFormats(videoCodec)*/ &bestFormats[0], outRgbBufferPixelFormat, hasAlphaInt, nullptr);
        }

#ifdef DEBUG
        int loss = av_get_pix_fmt_loss(outTargetPixelFormat, outRgbBufferPixelFormat, hasAlphaInt);
        // loss is a combination of
        // FF_LOSS_RESOLUTION
        // FF_LOSS_DEPTH
        // FF_LOSS_COLORSPACE
        // FF_LOSS_ALPHA
        // FF_LOSS_COLORQUANT
        // FF_LOSS_CHROMA
        std::printf("WriteFFmpeg: pixel format selected: %s->%s\n", av_get_pix_fmt_name(outRgbBufferPixelFormat),
                    av_get_pix_fmt_name(outTargetPixelFormat));
        if (loss & FF_LOSS_RESOLUTION) {
            std::printf("WriteFFmpeg: pixel format loses RESOLUTION\n");
        }
        if (loss & FF_LOSS_DEPTH) {
            std::printf("WriteFFmpeg: pixel format loses DEPTH\n");
        }
        if (loss & FF_LOSS_COLORSPACE) {
            std::printf("WriteFFmpeg: pixel format loses COLORSPACE\n");
        }
        if (loss & FF_LOSS_ALPHA) {
            std::printf("WriteFFmpeg: pixel format loses ALPHA\n");
        }
        if (loss & FF_LOSS_COLORQUANT) {
            std::printf("WriteFFmpeg: pixel format loses COLORQUANT\n");
        }
        if (loss & FF_LOSS_CHROMA) {
            std::printf("WriteFFmpeg: pixel format loses CHROMA\n");
        }
#endif

        // Alpha is wanted, and the format selected above has none, although the encoder has formats with alpha:
        // select the best one of those that fit the pixel coding and bit depth preferences, or else of all of them
        // (avcodec_find_best_pix_fmt_of_list() above may prefer a format without alpha, e.g. rgb24 for qtrle, which
        // has rgb24, rgb555be, argb and gray).
        if (hasAlphaInt && !FFmpeg::pixelFormatAlpha(outTargetPixelFormat)) {
            vector<AVPixelFormat> alphaFormats;
            vector<AVPixelFormat> prefAlphaFormats;
            for (currPixFormat = pixFormats; *currPixFormat != AV_PIX_FMT_NONE; ++currPixFormat) {
                if (FFmpeg::pixelFormatAlpha(*currPixFormat)) {
                    alphaFormats.push_back(*currPixFormat);
                    if (((int)FFmpeg::pixelFormatCoding(*currPixFormat) >= (int)prefPixelCoding) && (FFmpeg::pixelFormatBitDepth(*currPixFormat) >= prefBitDepth)) {
                        prefAlphaFormats.push_back(*currPixFormat);
                    }
                }
            }
            vector<AVPixelFormat>& candidates = prefAlphaFormats.empty() ? alphaFormats : prefAlphaFormats;
            if (!candidates.empty()) {
                candidates.push_back(AV_PIX_FMT_NONE);
                outTargetPixelFormat = avcodec_find_best_pix_fmt_of_list(candidates.data(), outRgbBufferPixelFormat, hasAlphaInt, nullptr);
            }
        }

        // Unlike the other cases, we're now done figuring out all aspects, so return.
        // (no return here: avcodec_find_best_pix_fmt_of_list may have returned a lower bitdepth than
        // infoBitDepth)
    } else {
        // Lowest common denominator defaults.
        outTargetPixelFormat = AV_PIX_FMT_YUV420P;
    }

    // update outRGBPixelFormat from the selected format (do not need alpha if format does not have it)
    outRgbBufferPixelFormat = GetRGBPixelFormatFromBitDepth(FFmpeg::pixelFormatBitDepth(outTargetPixelFormat),
                                                            FFmpeg::pixelFormatAlpha(outTargetPixelFormat));
} // WriteFFmpegPlugin::getPixelFormatsFromList

/*static*/
AVPixelFormat
WriteFFmpegPlugin::GetRGBPixelFormatFromBitDepth(const int bitDepth,
                                                 const bool hasAlpha)
{
    if (bitDepth == 0) {
        return AV_PIX_FMT_NONE;
    }
    AVPixelFormat pixelFormat;
    if (hasAlpha) {
        pixelFormat = (bitDepth > 8) ? AV_PIX_FMT_RGBA64 : AV_PIX_FMT_RGBA;
    } else {
        pixelFormat = (bitDepth > 8) ? AV_PIX_FMT_RGB48 : AV_PIX_FMT_RGB24;
    }

    return pixelFormat;
}

/*static*/
WriteFFmpegPlugin::CodecParams
WriteFFmpegPlugin::GetCodecSupportedParams(const AVCodec* codec)
{
    assert(codec);
    CodecParams p;
    const AVCodecDescriptor* codecDesc = codec ? avcodec_descriptor_get(codec->id) : nullptr;
    if (!codecDesc) {
        return p;
    }

    // ProRes and DNxHD are profile-based: they do not use the rate control params
    // (https://trac.ffmpeg.org/wiki/Encode/VFX)
    const bool profileBased = (codec->id == AV_CODEC_ID_PRORES) || (codec->id == AV_CODEC_ID_DNXHD);
    const bool lossy = !profileBased && (codecDesc->props & AV_CODEC_PROP_LOSSY);
    const string codecShortName = codec->name;

    p.interGOP = !(codecDesc->props & AV_CODEC_PROP_INTRA_ONLY);
    // The png, vc2 (Dirac) and cfhd encoders only write intra frames (they do not read gop_size), but their codecs
    // are not AV_CODEC_PROP_INTRA_ONLY (their decoders read inter frames), and FFmpeg has no encoder property for it.
    if ((codec->id == AV_CODEC_ID_PNG) || (codec->id == AV_CODEC_ID_DIRAC) || (codec->id == AV_CODEC_ID_CFHD)) {
        p.interGOP = false;
    }
    // B-frames: the codec reorders frames (AV_CODEC_PROP_REORDER), and the encoder can delay its output
    // (AV_CODEC_CAP_DELAY), which is what the mpegvideo encoders check (FFmpeg n9.1 libavcodec/mpegvideo_enc.c:605:
    // "B-frames not supported by codec"). This is necessary, not sufficient: libkvazaar and libvvenc have both and
    // ignore max_b_frames, and the AV1 hardware encoders write B-frames without AV_CODEC_PROP_REORDER (e.g. av1_nvenc,
    // av1_qsv and av1_amf, which are in the Codec menu when FFmpeg has them, #76: their Max B-Frames is hidden, and
    // "bf" in the Codec Options sets it). libxvid writes B-frames (libxvid.c:675) without AV_CODEC_CAP_DELAY (:912), so the frames
    // that it holds back are never flushed, and lost at the end of the movie: it gets no B-frames.
    p.interB = (codecDesc->props & AV_CODEC_PROP_REORDER) && (codec->capabilities & AV_CODEC_CAP_DELAY);

    if (!lossy) {
        return p;
    }
    // the encoders that have a "crf" option, e.g. libx264.c:1544, libx265.c:1047, libvpxenc.c:2011, libaomenc.c:1599
    p.crf = (encoderOption(codec, "crf") != nullptr);
    // CRF 0 may be lossless if the encoder has a "lossless" option (libvpxenc.c:2049, which configureVideoStream()
    // sets), or if the codec has a lossless mode (e.g. H.264; HEVC and AV1 since FFmpeg 9); not with libvpx (VP8),
    // where it may fail (openCodec() then says it)
    p.crfLossless = p.crf && (encoderOption(codec, "lossless") || (codecDesc->props & AV_CODEC_PROP_LOSSLESS));
    // the encoders that have a "preset" string option take the names of the x264 and x265 presets (libx264.c:1535,
    // libx265.c:1050), which the Encoding Speed sets; the other "preset" options are integers, with other names
    // (e.g. libsvtav1.c:793, nvenc_h264.c:29)
    const AVOption* preset = encoderOption(codec, "preset");
    p.x26xSpeed = preset && (preset->type == AV_OPT_TYPE_STRING);

    RateControl rateControl = RateControl::eBitrate | RateControl::eQRange;
    if (encoderOption(codec, "mpv_flags")) {
        // An mpegvideo encoder (its options include FF_MPV_COMMON_OPTS, FFmpeg n9.1 libavcodec/mpegvideoenc.h:339,
        // e.g. mpeg4, mpeg1video, mpeg2video, flv, h263p, msmpeg4, msmpeg4v2 and mjpeg): Global Quality
        // (AV_CODEC_FLAG_QSCALE, mpegvideo_enc.c:622) and qmin and qmax (mpegvideo_enc.c:219), rather than bit_rate,
        // which is meant for two-pass encoding, and gives irreproducible low-quality results
        // (https://trac.ffmpeg.org/wiki/Encode/MPEG-4)
        rateControl = RateControl::eQScale | RateControl::eQRange;
    } else {
        for (const EncoderRateControl& rc : kEncoderRateControl) {
            if (codecShortName == rc.encoder) {
                rateControl = rc.flags;
                break;
            }
        }
    }
    p.bitrate = hasRateControl(rateControl, RateControl::eBitrate);
    p.bitrateTol = hasRateControl(rateControl, RateControl::eBitrateTol);
    p.qscale = hasRateControl(rateControl, RateControl::eQScale);
    // qmin and qmax are confusing next to the Output Quality (CRF), although e.g. libx264 reads them
    p.qrange = !p.crf && hasRateControl(rateControl, RateControl::eQRange);

    return p;
} // WriteFFmpegPlugin::GetCodecSupportedParams

// The rate control params that apply to an encoder with the params p (configureVideoStream()), which updateVisibility()
// enables.
WriteFFmpegPlugin::ActiveRateControl
WriteFFmpegPlugin::activeRateControl(const CodecParams& p) const
{
    ActiveRateControl rc;
    if (p.crf) {
        rc.crfValue = crfOption();
    }
    rc.crf = rc.crfValue != eCRFNone;
    rc.qscale = p.qscale && !rc.crf;
    if (rc.qscale) {
        rc.qscaleValue = _qscale->getValue();
    }
    rc.bitrate = p.bitrate && !rc.crf && !(rc.qscale && (rc.qscaleValue >= 0.));

    return rc;
}

#if OFX_FFMPEG_AUDIO
////////////////////////////////////////////////////////////////////////////////
// configureAudioStream
// Set audio parameters of the audio stream.
//
// @param avCodec A pointer reference to an AVCodec to receive the AVCodec if
//                the codec can be located and is on the codec white list.
// @param avStream A reference to an AVStream of a audio stream.
//
void
WriteFFmpegPlugin::configureAudioStream(AVCodec* avCodec,
                                        AVStream* avStream)
{
    assert(avCodec && avStream);
    if (!avCodec || !avStream) {
        return;
    }
    AVCodecContext* avCodecContext = avStream->codec;
    assert(avCodecContext);
    if (!avCodecContext) {
        return;
    }
    avcodec_get_context_defaults3(avCodecContext, avCodec);
    avCodecContext->sample_fmt = audioReader_->getSampleFormat();
    // avCodecContext->bit_rate    = 64000; // Calculate...
    avCodecContext->sample_rate = audioReader_->getSampleRate();
    avCodecContext->channels = audioReader_->getNumberOfChannels();
}

#endif

////////////////////////////////////////////////////////////////////////////////
// configureVideoStream
// Set video parameters of the video stream.
//
// @param avCodec A pointer reference to an AVCodec to receive the AVCodec if
//                the codec can be located and is on the codec white list.
// @param avStream A reference to an AVStream of a audio stream.
// @param settingsOf If not null, only the settings that this encoder shows are applied (Software Fallback, #76: the
//        hardware encoder's, so that the software encoder gets the settings that the user saw, e.g. the Bitrate, and
//        not the hidden Output Quality and Encoding Speed).
//
void
WriteFFmpegPlugin::configureVideoStream(const AVCodec* avCodec,
                                        MyAVStream* myAVStream,
                                        const AVCodec* settingsOf)
{
    assert(avCodec && myAVStream && myAVStream->stream && _formatContext);
    if (!avCodec || !myAVStream || !myAVStream->stream || !_formatContext) {
        return;
    }

    AVCodecContext* avCodecContext = myAVStream->codecContext;
    AVStream* avStream = myAVStream->stream;
    assert(avCodecContext);
    if (!avCodecContext) {
        return;
    }
    // avCodecContext->strict_std_compliance = FF_COMPLIANCE_STRICT;

    // Only update the relevant context variables where the user is able to set them.
    // This deals with cases where values are left on an old value when knob disabled.
    CodecParams p = GetCodecSupportedParams(avCodec);
    if (settingsOf) {
        const CodecParams shown = GetCodecSupportedParams(settingsOf);
        p.crf = p.crf && shown.crf;
        p.x26xSpeed = p.x26xSpeed && shown.x26xSpeed;
        p.bitrate = p.bitrate && shown.bitrate;
        p.bitrateTol = p.bitrateTol && shown.bitrateTol;
        p.qscale = p.qscale && shown.qscale;
        p.qrange = p.qrange && shown.qrange;
        p.interGOP = p.interGOP && shown.interGOP;
        p.interB = p.interB && shown.interB;
    }

    assert(_crf && _x26xSpeed && _qscale && _bitrate && _bitrateTolerance && _quality);
    const ActiveRateControl rc = activeRateControl(p);
    if (rc.crf) {
        /* Mapping from easily-understandable descriptions to CRF values.
         * Assumes we output 8-bit video. Needs to be remapped if 10-bit
         * is output.
         * We use a slightly wider than "subjectively sane range" according
         * to https://trac.ffmpeg.org/wiki/Encode/H.264#a1.ChooseaCRFvalue
         */
        // default is CRF=23 (see
        // http://git.videolan.org/?p=x264.git;a=blob;f=common/common.c;h=14d4670e0e095f161e7a690b40b035eca8c01fc5;hb=HEAD#l105)

        // (the value that activeRateControl() read: the param may change meanwhile)
        int crf = 23; // eCRFMedium, the default of x264
        switch (rc.crfValue) {
        case eCRFNone: // not here (rc.crf)
            break;

        case eCRFLossless:
            crf = 0;
            break;

        case eCRFPercLossless:
            crf = 17;
            break;

        case eCRFHigh:
            crf = 20;
            break;

        case eCRFMedium:
            crf = 23;
            break;

        case eCRFLow:
            crf = 26;
            break;

        case eCRFVeryLow:
            crf = 29;
            break;

        case eCRFLowest:
            crf = 32;
            break;
        }
        const int error = av_opt_set_int(avCodecContext->priv_data, "crf", crf, 0);
        if (error < 0) {
            // e.g. out of the range of the option (libvpx and libaom use a 0-63 scale)
            av_log(avCodecContext, AV_LOG_WARNING, "Output Quality: cannot set crf=%d: %s\n", crf, avErrorString(error).c_str());
        }
        if ((crf == 0) && encoderOption(avCodec, "lossless")) {
            // CRF 0 is not lossless in the encoders that have a "lossless" option, e.g. libvpx-vp9 (FFmpeg n9.1
            // libavcodec/libvpxenc.c:2049, https://trac.ffmpeg.org/wiki/Encode/VP9)
            av_opt_set_int(avCodecContext->priv_data, "lossless", 1, 0);
        }
        if (p.x26xSpeed) {
            const X26xSpeedEnum e = ofxsChoiceToEnum(_x26xSpeed->getValue(), eX26xSpeedVeryslow).value_or(eX26xSpeedMedium);
            const char* preset = nullptr;
            switch (e) {
            case eX26xSpeedUltrafast:
                preset = "ultrafast";
                break;

            case eX26xSpeedVeryfast:
                preset = "veryfast";
                break;

            case eX26xSpeedFaster:
                preset = "faster";
                break;

            case eX26xSpeedFast:
                preset = "fast";
                break;

            case eX26xSpeedMedium:
                preset = "medium";
                break;

            case eX26xSpeedSlow:
                preset = "slow";
                break;

            case eX26xSpeedSlower:
                preset = "slower";
                break;

            case eX26xSpeedVeryslow:
                preset = "veryslow";
                break;
            }
            if (preset != nullptr) {
                av_opt_set(avCodecContext->priv_data, "preset", preset, 0);
            }
        }
    }
    if (rc.qscale) {
        const double qscale = rc.qscaleValue; // (the value that activeRateControl() read)
        if (qscale >= 0.) {
            avCodecContext->flags |= AV_CODEC_FLAG_QSCALE;
            avCodecContext->global_quality = qscale * FF_QP2LAMBDA;
        }
    }
    if (rc.bitrate) {
        double bitrate = _bitrate->getValue();
        // bit_rate and rc_max_rate are int64_t, and the bitrate is clamped to [0, INT_MAX kbit/s] (bitrateToInt64())
        const int64_t bitRate = bitrateToInt64(bitrate);
        if (bitrate >= 0) {
            avCodecContext->bit_rate = bitRate;
        }
        if (p.bitrateTol) {
            double bitrateTolerance = _bitrateTolerance->getValue();
            if (bitrateTolerance == 0.) {
                avCodecContext->rc_max_rate = bitRate;
                avCodecContext->rc_max_available_vbv_use = 2.0f;
                avCodecContext->bit_rate_tolerance = 0;
            } else {
                double fps = _fps->getValue();
                const double toleranceMin = bitrateToleranceMin(bitrate, fps, kParamBitrateToleranceMax);
                bitrateTolerance = (std::max)(toleranceMin, bitrateTolerance);
                // the host may give a value out of the declared range of the param (or NaN): tol * 1000000 must fit
                // in an int, and be at least 0
                if (OFX::IsNaN(bitrateTolerance) || (bitrateTolerance >= (double)kParamBitrateToleranceMax)) {
                    bitrateTolerance = kParamBitrateToleranceMax;
                } else if (bitrateTolerance <= 0.) {
                    bitrateTolerance = 0.;
                }

                avCodecContext->bit_rate_tolerance = (int)(bitrateTolerance * 1000000);
            }
        } else {
            // avoid warning from mpegvideo_enc.c
            // The time base of the codec context is not set yet here (it is set below, from the frame rate), so it is
            // still the default {0, 1}, and this is always 0. The guard only prevents an infinite tolerance (or
            // 0 * inf = NaN, converted to int) if the time base is ever set before, for a frame rate of 0 (1/0).
            const AVRational timeBase = avCodecContext->time_base;
            avCodecContext->bit_rate_tolerance = ((timeBase.num > 0) && (timeBase.den > 0)) ? avCodecContext->bit_rate * av_q2d(timeBase) : 0;
        }
    }
    if (p.qrange) {
        int qMin, qMax;
        _quality->getValue(qMin, qMax);

        if (qMin >= 0) {
            avCodecContext->qmin = qMin;
            av_opt_set_int(avCodecContext->priv_data, "qmin", qMin, 0);
        }
        if (qMax >= 0) {
            avCodecContext->qmax = qMax;
            av_opt_set_int(avCodecContext->priv_data, "qmax", qMax, 0);
        }
    }

    avCodecContext->width = (_rodPixel.x2 - _rodPixel.x1);
    avCodecContext->height = (_rodPixel.y2 - _rodPixel.y1);

    // the primaries and transfer function of the OCIO output colorspace (if it is one that getColorInfo() knows),
    // which setColorTags() completes once the pixel format is known
    getColorInfo(&avCodecContext->color_primaries, &avCodecContext->color_trc);

    av_dict_set(&_formatContext->metadata, kMetaKeyApplication, kPluginIdentifier, 0);

    av_dict_set(&_formatContext->metadata, kMetaKeyApplicationVersion, STR(kPluginVersionMajor) "." STR(kPluginVersionMinor), 0);

#ifdef OFX_IO_USING_OCIO
    // The OCIO output colorspace, which ReadFFmpeg uses as its File Colorspace if its OCIO config has it, or else
    // the config's pick for it if it is a usual name (GenericOCIO::colorspaceNameInConfig(),
    // FFmpegFile::getColorspaceMetadata()). The muxers that store any metadata key keep it (e.g. Matroska and
    // NUT); MOV and MP4 only store the keys they know (libavformat/movenc.c mov_write_udta_tag()), unless the
    // movflags option use_metadata_tags is set.
    {
        string outputColorspace;
        _ocio->getOutputColorspace(outputColorspace);
        if (_ocio->getConfig() && !outputColorspace.empty() && _ocio->hasColorspace(outputColorspace.c_str())) {
            av_dict_set(&_formatContext->metadata, kMetaKeyColorspace, outputColorspace.c_str(), 0);
        }
    }
#endif

    av_dict_set(&_formatContext->metadata, kMetaKeyWriter, kMetaValueWriter64, 0);

    avStream->sample_aspect_ratio.num = 1;
    avStream->sample_aspect_ratio.den = 1;

    // From the Apple QuickTime movie guidelines. Set the
    // appropriate pixel aspect ratio for the movie.
    // Scale by 100 and convert to int for a reliable comparison, e.g.
    // 0.9100000000 != 0.9100002344. This is done as the pixel aspect
    // ratio is provided as a double and the author cannot find a
    // rational representation (num/den) of par.
    // the PAR comes from the host: it is clamped before the conversion to int (a PAR out of [0, 100] is not one of
    // those below)
    const double hostPar = _inputClip->getPixelAspectRatio();
    int32_t par = (!OFX::IsNaN(hostPar) && (0. <= hostPar) && (hostPar <= 100.)) ? (int32_t)(hostPar * 100.0) : 0;
    if (200 == par) {
        avStream->sample_aspect_ratio.num = 2;
        avStream->sample_aspect_ratio.den = 1;
    } else if (150 == par) {
        avStream->sample_aspect_ratio.num = 3;
        avStream->sample_aspect_ratio.den = 2;
    } else if (146 == par) {
        // PAL 16:9
        avStream->sample_aspect_ratio.num = 118;
        avStream->sample_aspect_ratio.den = 81;
    } else if (133 == par) {
        avStream->sample_aspect_ratio.num = 4;
        avStream->sample_aspect_ratio.den = 3;
    } else if (121 == par) {
        // NTSC 16:9
        avStream->sample_aspect_ratio.num = 40;
        avStream->sample_aspect_ratio.den = 33;
    } else if (109 == par) {
        // PAL 4:3
        avStream->sample_aspect_ratio.num = 59;
        avStream->sample_aspect_ratio.den = 54;
    } else if (100 == par) {
        // Typically HD
        avStream->sample_aspect_ratio.num = 1;
        avStream->sample_aspect_ratio.den = 1;
    } else if (91 == par) {
        // NTSC 4:3
        avStream->sample_aspect_ratio.num = 10;
        avStream->sample_aspect_ratio.den = 11;
    }

    avCodecContext->sample_aspect_ratio = avStream->sample_aspect_ratio;

    double fps = _fps->getValue();
    // timebase: This is the fundamental unit of time (in seconds) in terms
    // of which frame timestamps are represented. For fixed-fps content,
    // timebase should be 1/framerate and timestamp increments should be
    // identical to 1.
    //
    // Bug 23953
    // ffmpeg does a horrible job of converting floats to AVRationals
    // It adds 0.5 randomly and does some other stuff
    // To work around that, we just multiply the fps by what I think is a reasonable number to make it an int
    // and use the reasonable number as the numerator for the timebase.
    // Timebase is not the frame rate; it's the inverse of the framerate
    // So instead of doing 1/fps, we just set the numerator and denominator of the timebase directly.
    // The upshot is that this allows ffmpeg to properly do framerates of 23.78 (or 23.796, which is what the user
    // really wants when they put that in).
    //
    // The code was this:
    //_streamVideo.codec->time_base = av_d2q(1.0 / fps_, 100);
    // const float CONVERSION_FACTOR = 1000.0f;
    // avCodecContext->time_base.num = (int)CONVERSION_FACTOR;
    // avCodecContext->time_base.den = (int)(fps * CONVERSION_FACTOR);

    int frameRate = clampToInt(fps, 0, INT_MAX); // fps is set from the input clip, and may be out of the range of int (#184)
    const AVRational frame_rate = frameRateFromFps(fps);
    AVRational time_base = av_inv_q(clipFrameRate(frame_rate, avCodec->id));
    // copy timebase while removing common factors
    const AVRational zero = { 0, 1 };
    avStream->time_base = av_add_q(time_base, zero);
    // The requested frame rate, even if the codec's time base is reduced (MPEG-4 part 2, see clipFrameRate()):
    // the mov muxer initializes the timecode from it (libavformat/movenc.c: mov_check_timecode_track() calls
    // av_timecode_init_from_string() with src_st->avg_frame_rate), and the tmcd track's frame duration is its
    // timescale divided by avg_frame_rate, rounded (mov_write_tmcd_tag()). With the reduced 40999/342, whose
    // denominator is neither 1 nor 1001, the releases that derive the timescale from the rate would write a 119.88 fps
    // timecode at 120 fps. How that timescale depends on the FFmpeg release, and the warning of beginEncode() where
    // the FFmpeg in use writes the track at a rounded rate: see the #255 block before probeTimecodeTrack().
    // set before avformat_write_header(), as the ffmpeg CLI does (n8.0 fftools/ffmpeg_mux.c:623)
    avStream->avg_frame_rate = frame_rate;

    // the encoder fails to open without it: "The encoder timebase is not set." (n8.0 libavcodec/encode.c:728-731)
    avCodecContext->time_base = avStream->time_base;

    int gopSize = -1;
    if (p.interGOP) {
        gopSize = _gopSize->getValue();
        if (gopSize >= 0) {
            avCodecContext->gop_size = gopSize; // set the group of picture (GOP) size
            av_opt_set_int(avCodecContext->priv_data, "g", gopSize, 0);
        }
    }

    int bFrames = _bFrames->getValue();
    // NOTE: in new ffmpeg, bframes don't seem to work correctly - ffmpeg crashes...
    if (p.interB) {
        if (bFrames == -1 && p.interGOP && gopSize == 1) {
            bFrames = 0;
        }
        if (bFrames != -1) {
            avCodecContext->max_b_frames = bFrames; // set maximum number of B-frames between non-B-frames
            av_opt_set_int(avCodecContext->priv_data, "bf", bFrames, 0);
            avCodecContext->b_quant_factor = 2.0f; // QP factor between P- and B-frames
            av_opt_set_double(avCodecContext->priv_data, "b_qfactor", 2., 0);

            if (bFrames == 0 && p.interGOP && gopSize < 0) {
                // also set keyframe interval to 1, see https://trac.ffmpeg.org/wiki/Encode/VFX#Frame-by-Framescrubbing
                avCodecContext->gop_size = 1; // set the group of picture (GOP) size
                av_opt_set_int(avCodecContext->priv_data, "g", 1, 0);
            }
        }
    }

    // The Field Order (#332). The 'fiel' atom of QuickTime and the field order of the other containers are written from
    // field_order: AV_FIELD_TB or AV_FIELD_BT, the interleaved fields of one picture. fftools gives MJPEG AV_FIELD_TT
    // or AV_FIELD_BB instead (FFmpeg n9.0.2 fftools/ffmpeg_enc.c:285-294), which movenc writes as QuickTime's separated
    // fields (the fiel_data array, libavformat/movenc.c:2229-2231), but FFmpeg's mjpeg encoder can not code fields
    // (setFieldCoding()): it codes the interleaved image as one picture. beginEncode() then sets the flags of field
    // coding, if the encoder takes them (setFieldCoding()), and writeVideo() marks the frames interlaced.
    const string fieldError = fieldOrderError();
    if (!fieldError.empty()) {
        persistentErrorAndThrow(*this, fieldError);
    }
    const FieldOrderEnum fieldOrder = fieldOrderOption();
    const bool interlaced = (fieldOrder != eFieldOrderProgressive);
    avCodecContext->field_order = !interlaced ? AV_FIELD_PROGRESSIVE : (fieldOrder == eFieldOrderTFF) ? AV_FIELD_TB : AV_FIELD_BT;

    // the following was moved here from openCodec()
    if (AV_CODEC_ID_DNXHD == avCodecContext->codec_id) {
        const DNxHDCodecProfileEnum dnxhdCodecProfile = dnxhdCodecProfileOption();
        const int srcWidth = avCodecContext->width;
        const int srcHeight = avCodecContext->height;
        const DNxHDCidEntry* cid = nullptr;
        if (isDNxHR(dnxhdCodecProfile)) {
            // DNxHR is resolution-independent: no conversion necessary. FFmpeg's encoder needs at least
            // kDNxHRMinWidth x kDNxHRMinHeight, and only reports it through av_log(), like v210's even width (see
            // beginEncode()): the user would just see "Could not open video codec: Invalid argument" (#248).
            if ((srcWidth < kDNxHRMinWidth) || (srcHeight < kDNxHRMinHeight)) {
                persistentErrorAndThrow(*this, "DNxHR needs at least " + std::to_string(kDNxHRMinWidth) + "x" + std::to_string(kDNxHRMinHeight)
                                        + " pixels (the limit of FFmpeg's encoder), and the image is " + std::to_string(srcWidth) + "x"
                                        + std::to_string(srcHeight) + ": pad or reformat the image, or choose another codec.");
            }
            // (interlacing: see fieldOrderError())
        } else {
            // A size that has a CID of the profile (see kDNxHDCids) is written as is. Any other one is resized to
            // 1920x1080 (the most flexible format for DNxHD), so that avcodec_open2() does not fail, except 1280x720,
            // which has CIDs: DNxHD 440x and 36 are only available in 1920x1080 (#305), and 720p is progressive. An
            // interlaced image is resized field by field (initConvertCtx()).
            cid = dnxhdCid(dnxhdCodecProfile, srcWidth, srcHeight, interlaced);
            if (!cid && !((srcWidth == 1280) && (srcHeight == 720))) {
                avCodecContext->width = 1920;
                avCodecContext->height = 1080;
                cid = dnxhdCid(dnxhdCodecProfile, avCodecContext->width, avCodecContext->height, interlaced);
            }
            if (!cid && interlaced) {
                persistentErrorAndThrow(*this, string("DNxHD has no interlaced 1280x720 variant (720p is progressive): set the ")
                                        + kParamFieldOrderLabel + " to Progressive, or reformat the image to 1920x1080.");
            }
            if (!cid) {
                const bool is36 = (dnxhdCodecProfile == eDNxHDCodecProfile36);
                persistentErrorAndThrow(*this, string(is36 ? AVID_DNXHD_422_36_NAME : AVID_DNXHD_422_440X_NAME) + " is only available in 1920x1080: use "
                                        + (is36 ? AVID_DNXHD_422_145_NAME : AVID_DNXHD_422_220X_NAME) + " in 1280x720");
            }
        }

        // (bits_per_coded_sample stays 0: DNxHD has no alpha, its pixel formats are yuv422p, yuv422p10, yuv444p10 and
        // gbrp10, n9.0.2 libavcodec/dnxhdenc.c:1355-1356, and the mov muxer writes the depth 24 of a sample
        // description without alpha, libavformat/movenc.c:2852-2856)
        int mbs = 0;
        switch (dnxhdCodecProfile) {
        case eDNxHDCodecProfileHR444:
        case eDNxHDCodecProfileHR444YUV: // (yuv444p10, see getPixelFormatsFromList())
            av_opt_set(avCodecContext->priv_data, "profile", "dnxhr_444", 0);
            break;
        case eDNxHDCodecProfileHRHQX:
            av_opt_set(avCodecContext->priv_data, "profile", "dnxhr_hqx", 0);
            break;
        case eDNxHDCodecProfileHRHQ:
            av_opt_set(avCodecContext->priv_data, "profile", "dnxhr_hq", 0);
            break;
        case eDNxHDCodecProfileHRSQ:
            av_opt_set(avCodecContext->priv_data, "profile", "dnxhr_sq", 0);
            break;
        case eDNxHDCodecProfileHRLB:
            av_opt_set(avCodecContext->priv_data, "profile", "dnxhr_lb", 0);
            break;
        case eDNxHDCodecProfile440x:
        case eDNxHDCodecProfile220x:
        case eDNxHDCodecProfile220:
        case eDNxHDCodecProfile145:
        case eDNxHDCodecProfile36:
            assert(cid); // (checked above)
            mbs = cid ? dnxhdBitrateMbps(*cid, frameRate) : 0;
            break;
        } // switch
        if (mbs > 0) {
            avCodecContext->bit_rate = mbs * 1000000;
        }
        // (qmax and the macroblock decision: see correctEncoderSettings(), #267, #269)
    }

    if (AV_CODEC_ID_HAP == avCodecContext->codec_id) {
        av_opt_set(avCodecContext->priv_data, "format", hapFormatOption(), 0);
    }

    // Currently not set - the main problem being that the mov32 reader will use it to set its defaults.
    // TODO: investigate using the writer key in mov32 to ignore this value when set to mov64.
    // av_dict_set(&_formatContext->metadata, kMetaKeyPixelFormat, "YCbCr  8-bit 422 (2vuy)", 0);

    const char* ycbcrmetavalue = isRec709Format(avCodecContext->codec_id, avCodecContext->height) ? "Rec 709" : "Rec 601";
    av_dict_set(&_formatContext->metadata, kMetaKeyYCbCrMatrix, ycbcrmetavalue, 0);

#if OFX_FFMPEG_MBDECISION
    int mbDecision = _mbDecision->getValue();
    avCodecContext->mb_decision = mbDecision;
#else
    avCodecContext->mb_decision = FF_MB_DECISION_SIMPLE;
#endif
} // WriteFFmpegPlugin::configureVideoStream

////////////////////////////////////////////////////////////////////////////////
// addStream
// Add a new stream to the AVFormatContext of the file, with a codec context
// for the encoder avCodec, and configure it.
//
// @param avFormatContext A reference to an AVFormatContext of the file.
// @param avCodec The encoder, e.g. the one selected in the Codec menu
//                (initCodec()). It is not replaced by the default encoder of its
//                codec ID (avcodec_find_encoder()), which may be another one
//                (e.g. libx264 for libx264rgb or libopenh264, mpeg4 for libxvid).
// @param myStreamOut Receives the stream and its codec context if successful;
//                    unchanged otherwise.
//
void
WriteFFmpegPlugin::addStream(AVFormatContext* avFormatContext,
                             const AVCodec* avCodec,
                             MyAVStream* myStreamOut)
{
    AVCodecContext* avCodecContext = nullptr;
    AVStream* avStream = nullptr;

    if (!avCodec) {
        setPersistentMessage(Message::eMessageError, "", "could not find codec");

        return;
    }

    avCodecContext = avcodec_alloc_context3(avCodec);
    if (!avCodecContext) {
        setPersistentMessage(Message::eMessageError, "", "could not allocate codec context");
        return;
    }

    avStream = avformat_new_stream(avFormatContext, avCodecContext->codec);
    if (!avStream) {
        avcodec_free_context(&avCodecContext);
        setPersistentMessage(Message::eMessageError, "", "could not allocate stream");

        return;
    }

    avStream->id = avFormatContext->nb_streams - 1;

    myStreamOut->stream = avStream;
    myStreamOut->codecContext = avCodecContext;

    switch (avCodec->type) {
    case AVMEDIA_TYPE_AUDIO:
#if OFX_FFMPEG_AUDIO
        configureAudioStream(avCodec, myStreamOut);
#endif
        break;

    case AVMEDIA_TYPE_VIDEO:
        configureVideoStream(avCodec, myStreamOut);
        break;

    default:
        break;
    }
}

// The explanation added to the error of avcodec_open2() when the image size is not a multiple of the chroma subsampling
// of the pixel format, or "". Some encoders refuse that size (e.g. libx264 and libx265 in 4:2:0 or 4:2:2: H.264
// §7.4.2.1.1 and H.265 §7.4.3.2.1 crop in chroma samples, so the stream can not have an odd width; v210, FFmpeg n9.0.2
// libavcodec/v210enc.c:56-59), but most accept it. Their reason only goes to av_log(), and reporting it would need
// av_log_set_callback(), which is process-wide (it would replace the host's callback, and get the messages of every
// thread).
static string
oddSizeHint(const AVCodecContext* avCodecContext,
            const AVCodec* avCodec)
{
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(avCodecContext->pix_fmt);
    if (!desc) {
        return string();
    }
    const int cw = 1 << desc->log2_chroma_w;
    const int ch = 1 << desc->log2_chroma_h;
    const bool badWidth = (avCodecContext->width % cw) != 0;
    const bool badHeight = (avCodecContext->height % ch) != 0;
    string need;
    if (badWidth && badHeight && (cw == ch)) {
        need = "a width and a height that are multiples of " + std::to_string(cw);
    } else if (badWidth && badHeight) {
        need = "a width that is a multiple of " + std::to_string(cw) + " and a height that is a multiple of " + std::to_string(ch);
    } else if (badWidth) {
        need = "a width that is a multiple of " + std::to_string(cw);
    } else if (badHeight) {
        need = "a height that is a multiple of " + std::to_string(ch);
    } else {
        return string();
    }

    return "\nThe image is " + std::to_string(avCodecContext->width) + "x" + std::to_string(avCodecContext->height) + ", and the "
           + avCodec->name + " encoder may need " + need + " with the " + desc->name
           + " pixel format (chroma subsampling): crop or pad the image, or choose a Pref. Pixel Coding without chroma subsampling"
             " (YUV444 or RGB) if the encoder has one, or choose another codec.";
}

////////////////////////////////////////////////////////////////////////////////
// openCodec
// Open a codec.
//
// @param avFormatContext A reference to an AVFormatContext of the file.
// @param avCodec A reference to an AVCodec of the video codec.
// @param avStream A reference to an AVStream of a video stream.
// @param options The user's Codec Options (video only): the recognized options are removed.
// @param warnings If not null, gets the warnings about the settings that were corrected (video only, see
//        correctEncoderSettings()).
// @param failureMessage If not null, gets the error if the video encoder does not open, which is then not set as the
//        persistent message (the caller sets it, unless Software Fallback replaces the encoder, #76).
//
// @return 0 if successful,
//         <0 otherwise.
//
int
WriteFFmpegPlugin::openCodec(AVFormatContext* avFormatContext,
                             const AVCodec* avCodec,
                             MyAVStream* myAVStream,
                             AVDictionary** options,
                             string* warnings,
                             string* failureMessage)
{
    assert(avFormatContext && avCodec && myAVStream && myAVStream->stream);
    if (!avFormatContext || !avCodec || !myAVStream || !myAVStream->stream) {
        return -1;
    }
    AVCodecContext* avCodecContext = myAVStream->codecContext;
    assert(avCodecContext);
    if (!avCodecContext) {
        return -1;
    }
    if (AVMEDIA_TYPE_AUDIO == avCodecContext->codec_type) {
        // Audio codecs.
        int error = avcodec_open2(avCodecContext, avCodec, nullptr);
        if (error < 0) {
            // Report the error.
            setPersistentMessage(Message::eMessageError, "", string("Could not open audio codec: ") + avErrorString(error));

            return -1;
        }
    } else if (AVMEDIA_TYPE_VIDEO == avCodecContext->codec_type) {
        // The user options (if any) are applied after all the options that were set on avCodecContext and its
        // priv_data, so they take precedence, except over the corrections of correctEncoderSettings(). Recognized
        // options are removed from *options.
        const bool hasOptions = options && av_dict_count(*options) > 0;
        int error = openEncoder(avCodecContext, avCodec, options, warnings);
        if (error < 0) {
            // Report the error.
            string msg = string("Could not open video codec ") + avCodec->name + ": " + avErrorString(error);
            const CodecParams p = GetCodecSupportedParams(avCodec);
            if (p.crf && !p.crfLossless && (crfOption() == eCRFLossless)) {
                // e.g. libvpx (VP8), whose CRF 0 is out of its quantizer range (FFmpeg n9.1
                // libavcodec/libvpxenc.c:1145)
                msg += string("\nThe ") + kParamCRFLabel + " Lossless (CRF 0) may not be available with the " + avCodec->name
                       + " encoder: it has no lossless mode. Choose another " + kParamCRFLabel + ".";
            }
            msg += oddSizeHint(avCodecContext, avCodec);
            if (isHardwareEncoder(avCodec)) {
                // #76: e.g. no device, no driver, or no free session (NVENC limits the number of concurrent sessions on
                // some GPUs): FFmpeg's reason is only in its log (see oddSizeHint())
                msg += string("\nThe ") + avCodec->name
                       + " encoder uses hardware: it may also fail to open if this computer has no device or driver that it"
                         " supports, or if the device has no free encoding session. Choose another codec, or render on a"
                         " computer that has the device.";
            }
            if (hasOptions) {
                msg += string("\nCheck the values in ") + kParamCodecOptionsLabel + ".";
            }
            if (failureMessage) {
                // (the caller reports it, or not: Software Fallback, #76)
                *failureMessage = msg;
            } else {
                setPersistentMessage(Message::eMessageError, "", msg);
            }

            return -4;
        }
    } else if (AVMEDIA_TYPE_DATA == avCodecContext->codec_type) {
        // Timecode codecs.
    }

    // as the ffmpeg CLI does (n8.0 fftools/ffmpeg_mux.c:626)
    int ret = avcodec_parameters_from_context(myAVStream->stream->codecpar, avCodecContext);
    if (ret < 0) {
        setPersistentMessage(Message::eMessageError, "", string("Error initializing the output stream codec context."));

        return -5;
    }

    return 0;
}

// avcodec_send_frame() and avcodec_receive_packet() replace avcodec_encode_video2(), see
// https://github.com/FFmpeg/FFmpeg/blob/9e30859cb60b915f237581e3ce91b0d31592edc0/libavcodec/encode.c#L360
// Doc for the new AVCodec API: https://blogs.gentoo.org/lu_zero/2016/03/29/new-avcodec-api/
// Only used by the (currently disabled) audio path; the video path drains the encoder
// directly in writeVideo().
#if OFX_FFMPEG_AUDIO
static int
mov64_av_encode(AVCodecContext* avctx,
                AVPacket* avpkt,
                const AVFrame* frame,
                int* got_packet_ptr)
{
    int ret;

    ret = avcodec_send_frame(avctx, frame);
    if (ret < 0) {
        *got_packet_ptr = 0;
        if (ret != AVERROR_EOF)
            return ret;
    }

    ret = avcodec_receive_packet(avctx, avpkt);
    if (avpkt->data && avpkt->size > 0) {
        *got_packet_ptr = 1;
    }
    if (ret < 0) {
        *got_packet_ptr = 0;
        if (ret != AVERROR(EAGAIN) && ret != AVERROR_EOF)
            return ret;
    }

    return 0;
}
#endif // OFX_FFMPEG_AUDIO

#if OFX_FFMPEG_AUDIO
////////////////////////////////////////////////////////////////////////////////
// writeAudio
//
// * Read audio from the source file (this will also convert to the desired
//   sample format for the file).
// * Encode
// * Write to file.
//
// NOTE: Writing compressed audio is not yet implemented. E.g. 'flushing' the
//       encoder when the writer has finished writing all the video frames.
//
// @param avFormatContext A reference to an AVFormatContext of the file.
// @param avStream A reference to an AVStream of an audio stream.
// @param flush A boolean value to flag that any remaining frames in the internal
//              queue of the encoder should be written to the file. No new
//              frames will be queued for encoding.
//
// @return 0 if successful,
//         <0 otherwise for any failure to read (and convert) the audio format,
//         encode the audio or write to the file.
//
int
WriteFFmpegPlugin::writeAudio(AVFormatContext* avFormatContext,
                              MyAVStream* myAVStream,
                              bool flush)
{
    int ret = 0;
    MyAVFrame avFrame;
    const int audioReaderResult = audioReader_->read(avFrame);
    if (audioReaderResult > 0) { // read successful
        MyAVPacket pkt;
        if (flush) {
            // A slight hack.
            // So that the durations of the video track and audio track will be
            // as close as possible, when flushing (finishing) calculate how many
            // remaining audio samples to write using the difference between the
            // the duration of the video track and the duration of the audio track.
            const double videoTime = (av_stream_get_end_pts(_streamVideo.stream) + av_rescale_q(1, _streamVideo.codecContext->time_base, _streamVideo.stream->time_base)) * av_q2d(_streamVideo.stream->time_base);
            const double audioPts = static_cast<int>(av_stream_get_end_pts(_streamAudio.stream));
            const int samplesToFinish = static_cast<int>((videoTime / av_q2d(_streamAudio.stream->time_base)) - audioPts);
            if (0 < samplesToFinish) {
                nbSamples = delta / av_q2d(_streamAudio->time_base);
                // Add one sample to the count to guarantee that the audio track
                // will be the same length or very slightly longer than the video
                // track. This will then end the final loop that writes audio up
                // to the duration of the video track.
                if (avFrame->nb_samples > samplesToFinish) {
                    avFrame->nb_samples = samplesToFinish;
                }
            }
        }

        AVCodecContext* avCodecContext = myAVStream->codecContext;
        int gotPacket;
        ret = mov64_av_encode(avCodecContext, pkt.pkt(), avFrame, &gotPacket);
        if (!ret && gotPacket) {
            pkt->stream_index = myAVStream->stream->index;
            ret = av_write_frame(avFormatContext, pkt.pkt());
        }

        if (ret < 0) {
            // Report the error.
            iop->error(avErrorString(ret).c_str());
        }
    } else if (audioReaderResult < 0) {
        // error in read from audio reader
        ret = audioReaderResult;
    }

    return ret;
}

#endif // if OFX_FFMPEG_AUDIO

// The flags of the conversion to Y'CbCr when the size does not change (#207): SWS_AREA gives each chroma sample of
// 4:2:0 and 4:2:2 the average of the pixels it covers, the 2x2 box (2x1 in 4:2:2). SWS_POINT point-sampled the chroma:
// one of the two lines in 4:2:0, and one of the two columns at odd widths (at even widths, swscale averages pairs of
// pixels anyway: the *ToUV_half input functions, libswscale/utils.c:1380-1401 and libswscale/input.c:1155-1170 in
// n9.0.2). Measured on FFmpeg 8.0 and 9.0.2 (BT.601), with alternating red and blue lines in 4:2:0: Cb 240 (the blue
// line) with SWS_POINT, 165 with SWS_AREA (the average, 165.1); with alternating columns at an odd width (49): Cb 90
// (red) with SWS_POINT, 164 with SWS_AREA, which resamples the 49 columns to 25 samples. Luma, and the rounding of RGB
// to Y'CbCr (at most 0.51 code value at 8 bits), do not change. SWS_BICUBIC and SWS_BILINEAR would blur flat 2x2
// blocks, and SWS_ACCURATE_RND changes nothing here.
constexpr int kWriterSwsFlagsSameSize = SWS_AREA;

// #316, writer side: the value of the 16-bit R', G' and B' (RGB48 or RGBA64) that the conversion to Y'CbCr takes for
// white. swscale's conversion from 16-bit RGB to Y'CbCr (FFmpeg 8.0 to 9.1) takes 255·256 = 65280, not 65535, as
// white (upstream: https://code.ffmpeg.org/FFmpeg/FFmpeg/issues/25681, the same scaling as for the reader).
// Measured on FFmpeg 8.0 and 9.0.2 (BT.709): in video range, R' = G' = B' = 65535 gives Y' = 943 at 10 bits (exact:
// 940), 3774 at 12 bits (3760) and 236 at 8 bits (235), and 32768 gives 504 at 10 bits (502.0); in full range, 32768
// gives 514 at 10 bits (511.5), and the values above 65280 are clipped. Alpha is not scaled (65535 gives 1023 at 10
// bits). The RGB48 input functions (rgb48ToY_c_template(), libswscale/input.c:134-148 in n9.0.2) use the table that
// fill_rgb2yuv_table() (libswscale/utils.c:625-700) computes for 8-bit input.
// The conversion of a small image whose R', G' and B' are 65280 measures it: if it gives the nominal white Y'
// (235·2^(n-8) in video range, 2^n - 1 in full range, ITU-T H.273 §8.3) within half an 8-bit step, white is 65280;
// else it is 65535 (a conversion that takes 65535 as white gives 0.85 8-bit step less, e.g. 937 at 10 bits): no
// scaling once swscale is fixed.
unsigned
MeasureRgb16White(AVPixelFormat srcPixelFormat,
                  AVPixelFormat dstPixelFormat,
                  int swsFlags,
                  int colorspace,
                  int dstRange)
{
    using FFmpeg::kWhite16;
    constexpr unsigned kLegacyWhite16 = 255u << 8;
    const AVPixFmtDescriptor* srcDesc = av_pix_fmt_desc_get(srcPixelFormat);
    const AVPixFmtDescriptor* dstDesc = av_pix_fmt_desc_get(dstPixelFormat);
    if (!srcDesc || !dstDesc || (srcDesc->comp[0].depth != 16) || !FFmpeg::pixelFormatIsYUV(dstPixelFormat)
        || (dstDesc->comp[0].depth < 8) || (dstDesc->comp[0].depth > 16)) {
        return kWhite16;
    }
    // 16x4: whole blocks of any chroma subsampling
    const int width = 16, height = 4;
    uint8_t* srcData[4] = {};
    int srcLinesize[4] = {};
    if (av_image_alloc(srcData, srcLinesize, width, height, srcPixelFormat, 64) < 0) {
        return kWhite16;
    }
    const FFmpeg::AvBuffer srcBuffer(srcData[0], &av_free);
    uint8_t* dstData[4] = {};
    int dstLinesize[4] = {};
    if (av_image_alloc(dstData, dstLinesize, width, height, dstPixelFormat, 64) < 0) {
        return kWhite16;
    }
    const FFmpeg::AvBuffer dstBuffer(dstData[0], &av_free);
    const int nbComponents = srcDesc->nb_components; // 3 (RGB48) or 4 (RGBA64), in this order
    for (int y = 0; y < height; ++y) {
        uint16_t* row = reinterpret_cast<uint16_t*>(srcData[0] + (ptrdiff_t)y * srcLinesize[0]);
        for (int i = 0; i < width * nbComponents; ++i) {
            row[i] = ((i % nbComponents) == 3) ? kWhite16 : kLegacyWhite16; // (native endianness: AV_PIX_FMT_RGB48)
        }
    }
    SwsContext* context = sws_getContext(width, height, srcPixelFormat, width, height, dstPixelFormat, swsFlags, nullptr, nullptr, nullptr);
    if (!context) {
        return kWhite16;
    }
    const int details = sws_setColorspaceDetails(context, sws_getCoefficients(SWS_CS_DEFAULT), 1, sws_getCoefficients(colorspace), dstRange, 0, 1 << 16, 1 << 16);
    const int lines = (details < 0) ? 0 : sws_scale(context, srcData, srcLinesize, 0, height, dstData, dstLinesize);
    sws_freeContext(context);
    if (lines != height) { // (no correction)
        return kWhite16;
    }
    uint32_t luma = 0; // Y' in the middle of the image
    av_read_image_line2(&luma, const_cast<const uint8_t**>(dstData), dstLinesize, dstDesc, width / 2, height / 2, 0, 1, 0, 4);
    const int depth = dstDesc->comp[0].depth;
    const int white = (int)FFmpeg::nominalWhite(depth, dstRange != 0);
    const int halfStep8 = (1 << (depth - 8)) / 2; // half an 8-bit step (0 at 8 bits: equal)

    return (std::abs((int)luma - white) <= halfStep8) ? kLegacyWhite16 : kWhite16;
} // MeasureRgb16White

// Maps 0.-1. to 0-white (see MeasureRgb16White()), rounded to the nearest and clamped to 0-65535: the values above 1
// keep the headroom that the conversion to Y'CbCr has above white. With white = 65535, this is floatToInt<65536>(); a
// NaN gives 0, as there.
inline unsigned short
floatToRgb16(float value,
             unsigned white)
{
    if (!(value > 0.f)) {
        return 0;
    }
    const float v = value * (float)white + 0.5f;

    return (v < 65535.f) ? (unsigned short)v : (unsigned short)65535;
}

int
WriteFFmpegPlugin::initConvertCtx(AVPixelFormat srcPixelFormat,
                                  AVPixelFormat dstPixelFormat,
                                  AVCodecContext* avCodecContext)
{
    assert(!_convertCtx);
    int ret = 0;
    const int width = (_rodPixel.x2 - _rodPixel.x1);
    const int height = (_rodPixel.y2 - _rodPixel.y1);
    const int swsFlags = (width == avCodecContext->width && height == avCodecContext->height) ? kWriterSwsFlagsSameSize : SWS_BICUBIC;
    // an interlaced image is converted field by field (see colourSpaceConvert()): each field has half of the lines
    const int fields = isInterlaced(avCodecContext) ? 2 : 1;
    _convertCtx = sws_getContext(width, height / fields, srcPixelFormat, // from
                                 avCodecContext->width, avCodecContext->height / fields, dstPixelFormat, // to
                                 swsFlags, nullptr, nullptr, nullptr);
    if (!_convertCtx) {
        return -1;
    }

    // Only apply colorspace conversions for YUV.
    if (FFmpeg::pixelFormatIsYUV(dstPixelFormat)) {
        // Set up the sws (SoftWareScaler) to convert colourspaces correctly, in the sws_scale function below
        // The Y'CbCr matrix the stream is tagged with (setColorTags())
        int colorspace = FFmpeg::swsColorspaceFromAVColorSpace(avCodecContext->colorspace);
        if (colorspace < 0) {
            colorspace = isRec709Format(avCodecContext->codec_id, height) ? SWS_CS_ITU709 : SWS_CS_ITU601;
        }
        // The range of the stream (e.g. the DNxHD Output Range, or full range for the encoders that only write it, such
        // as mjpeg: see beginEncode())
        const int dstRange = (avCodecContext->color_range == AVCOL_RANGE_JPEG) ? 1 : 0; // 0 = 16..235, 1 = 0..255

        ret = sws_setColorspaceDetails(_convertCtx,
                                       sws_getCoefficients(SWS_CS_DEFAULT), // inv_table
                                       1, // srcRange - 0 = 16..235, 1 = 0..255
                                       sws_getCoefficients(colorspace), // table
                                       dstRange, // dstRange - 0 = 16..235, 1 = 0..255
                                       0, // brightness fixed point, with 0 meaning no change,
                                       1 << 16, // contrast   fixed point, with 1<<16 meaning no change,
                                       1 << 16); // saturation fixed point, with 1<<16 meaning no change);
        _rgb16White = MeasureRgb16White(srcPixelFormat, dstPixelFormat, swsFlags, colorspace, dstRange);
    } else {
        _rgb16White = FFmpeg::kWhite16;
    }
    if (ret < 0) { // every frame fails
        sws_freeContext(_convertCtx);
        _convertCtx = nullptr;
    }

    return ret;
}

////////////////////////////////////////////////////////////////////////////////
// More of a utility function added since supported DNxHD.
// This codec requires colour space conversions, and more to the point, requires
// VIDEO levels for all formats. Specifically, 4:4:4 requires video levels on
// the input RGB component data!
//
int
WriteFFmpegPlugin::colourSpaceConvert(AVFrame* avFrameIn,
                                      AVFrame* avFrameOut,
                                      AVPixelFormat srcPixelFormat,
                                      AVPixelFormat dstPixelFormat,
                                      AVCodecContext* avCodecContext)
{
    if (!avFrameIn || !avFrameOut || !avCodecContext) {
        return -1;
    }
    assert(_convertCtx); // (writeVideo(): initConvertCtx())
    if (!_convertCtx) {
        return -1;
    }

    const int height = (_rodPixel.y2 - _rodPixel.y1);
    if (!isInterlaced(avCodecContext)) {
        sws_scale(_convertCtx,
                  avFrameIn->data, // src
                  avFrameIn->linesize, // src rowbytes
                  0,
                  height,
                  avFrameOut->data, // dst
                  avFrameOut->linesize); // dst rowbytes

        return 0;
    }
    // #332: an interlaced image is converted (and resized, e.g. to 1920x1080 for DNxHD) field by field, so that a line
    // of one field is never mixed with a line of the other, also in vertically subsampled chroma (4:2:0): each field is
    // an image of every other line (the plane pointers start at its first line, and the line sizes are doubled), as the
    // interl option of FFmpeg's scale filter did. sws_scale_frame() converts the fields of AV_FRAME_FLAG_INTERLACED
    // frames separately, but not with a context made by sws_getContext() (is_legacy_init, FFmpeg n9.0.2
    // libswscale/swscale.c:1387-1401), and its other contexts take the colour conversion from the frames' properties,
    // not from the coefficients of initConvertCtx(), which would change the conversion of every stream. The heights are
    // even, and multiples of 4 for 4:2:0 (checked by beginEncode()), so both fields have the same size. Each field is
    // resized as an image of its own: the half-line offset between the two fields is not compensated (as with interl).
    const int srcPlanes = av_pix_fmt_count_planes(srcPixelFormat);
    const int dstPlanes = av_pix_fmt_count_planes(dstPixelFormat);
    for (int field = 0; field < 2; ++field) {
        const uint8_t* src[4] = {};
        int srcStride[4] = {};
        uint8_t* dst[4] = {};
        int dstStride[4] = {};
        for (int p = 0; p < srcPlanes && p < 4; ++p) {
            src[p] = avFrameIn->data[p] + (ptrdiff_t)field * avFrameIn->linesize[p];
            srcStride[p] = 2 * avFrameIn->linesize[p];
        }
        for (int p = 0; p < dstPlanes && p < 4; ++p) {
            dst[p] = avFrameOut->data[p] + (ptrdiff_t)field * avFrameOut->linesize[p];
            dstStride[p] = 2 * avFrameOut->linesize[p];
        }
        sws_scale(_convertCtx, src, srcStride, 0, height / 2, dst, dstStride);
    }

    return 0;
}

bool
WriteFFmpegPlugin::alphaEnabled() const
{
    // is the writer configured to write alpha channel to file ? (as replaceMissingCodec() sets it, if the params still
    // select the replacement of a missing codec, #398)
    const std::optional<MissingCodecReplacement> replacement = selectedCodec().replacement;
    const bool enableAlpha = replacement ? replacement->alpha : _prefAlpha->getValue();

    return enableAlpha && _inputClip->getPixelComponents() == ePixelComponentRGBA;
}

int
WriteFFmpegPlugin::numberOfDestChannels() const
{
    // 4 channels (RGBA) if alpha is enabled, else 3 (RGB)
    return alphaEnabled() ? 4 : 3;
}

////////////////////////////////////////////////////////////////////////////////
// writeVideo
//
// * Convert Nuke float RGB values to the ffmpeg pixel format of the encoder.
// * Encode.
// * Write to file.
//
// @param avFormatContext A reference to an AVFormatContext of the file.
// @param avStream A reference to an AVStream of a video stream.
// @param flush A boolean value to flag that any remaining frames in the internal
//              queue of the encoder should be written to the file. No new
//              frames will be queued for encoding.
//
// @return 0 if successful,
//         <0 otherwise for any failure to convert the pixel format, encode the
//         video or write to the file.
//
int
WriteFFmpegPlugin::writeVideo(AVFormatContext* avFormatContext,
                              MyAVStream* myAVStream,
                              bool flush,
                              double /*time*/,
                              const float* pixelData,
                              const OfxRectI* bounds,
                              int pixelDataNComps,
                              int dstNComps,
                              int rowBytes)
{
    assert(dstNComps == 3 || dstNComps == 4 || dstNComps == 0);
    // FIXME enum needed for error codes.
    if (!_isOpen) {
        return -5; // writer is not open!
    }
    AVStream* avStream = myAVStream->stream;
    if (!avStream) {
        return -6;
    }
    assert(avFormatContext);
    if (!avFormatContext || (!flush && (!pixelData || !bounds))) {
        return -7;
    }
    int ret = 0;
    // First convert from Nuke floating point RGB to either 16-bit or 8-bit RGB.
    // Create a buffer to hold either  16-bit or 8-bit RGB.
    AVCodecContext* avCodecContext = myAVStream->codecContext;
    assert(avCodecContext);
    if (!avCodecContext) {
        return -8;
    }
    // Create another buffer to convert from either 16-bit or 8-bit RGB
    // to the input pixel format required by the encoder.
    AVPixelFormat pixelFormatCodec = avCodecContext->pix_fmt;
    int width = _rodPixel.x2 - _rodPixel.x1;
    int height = _rodPixel.y2 - _rodPixel.y1;

    if (!flush) {
        assert(pixelData && bounds);

        const bool hasAlpha = alphaEnabled();
        AVPixelFormat pixelFormatNuke;
        if (hasAlpha) {
            pixelFormatNuke = (avCodecContext->bits_per_raw_sample > 8) ? AV_PIX_FMT_RGBA64 : AV_PIX_FMT_RGBA;
        } else {
            pixelFormatNuke = (avCodecContext->bits_per_raw_sample > 8) ? AV_PIX_FMT_RGB48 : AV_PIX_FMT_RGB24;
        }

        // Reuse the input conversion buffer across frames; only (re)allocate when it
        // does not yet exist or its geometry/pixel format changed. This avoids an
        // av_image_alloc + av_freep on every frame during a sequence render (the
        // output buffer, outputFrame_, is already reused the same way below).
        if (!inputFrame_
            || inputFrame_->width != width
            || inputFrame_->height != height
            || inputFrame_->format != (int)pixelFormatNuke) {
            inputFrame_.reset(av_frame_alloc(), [](AVFrame* frame) { av_freep(&frame->data[0]); av_frame_free(&frame); });
            const int allocRet = inputFrame_ ? av_image_alloc(inputFrame_->data, inputFrame_->linesize, width, height, pixelFormatNuke, 32) : -1;
            if (allocRet < 0) {
                inputFrame_.reset();
            } else {
                inputFrame_->width = width;
                inputFrame_->height = height;
                inputFrame_->format = (int)pixelFormatNuke;
            }
        }
        ret = inputFrame_ ? 0 : -1;
        // the conversion to the pixel format of the encoder, and the 16-bit value it takes for white (_rgb16White,
        // used below): the frame fails without it
        if (inputFrame_ && !_convertCtx && (initConvertCtx(pixelFormatNuke, pixelFormatCodec, avCodecContext) < 0)) {
            ret = -1;
        }

        if (!ret) {
            // Convert floating point values to unsigned values.
            // The frames of the movie have the size it was opened with (_rodPixel, the output RoD at
            // beginSequenceRender), but the image may have other bounds: the output RoD may change during
            // the render (Natron sets the project format from the first Reader once the render has started).
            // Only read the part of the image that is in the frame, the rest of the frame is black and
            // transparent: reading the image as if it had the size of the movie reads out of its buffer.
            assert(rowBytes && rowBytes >= (int)sizeof(float) * (bounds->x2 - bounds->x1) * pixelDataNComps);
            const int numDestChannels = hasAlpha ? 4 : 3;
            // the columns of the frame that are in the image
            const int xBegin = (std::max)(bounds->x1, _rodPixel.x1) - _rodPixel.x1;
            const int xEnd = (std::min)(bounds->x2, _rodPixel.x2) - _rodPixel.x1;
            const bool highBitDepth = (avCodecContext->bits_per_raw_sample > 8);
            const int bytesPerComponent = highBitDepth ? 2 : 1;
            assert(inputFrame_->linesize[0] >= width * numDestChannels * bytesPerComponent);

            for (int y = 0; y < height; ++y) {
                // the frame is top-down, the image bottom-up
                const int imageY = _rodPixel.y1 + (height - 1 - y);
                unsigned char* dst_row = inputFrame_->data[0] + (ptrdiff_t)y * inputFrame_->linesize[0];
                if ((imageY < bounds->y1) || (imageY >= bounds->y2) || (xBegin >= xEnd)) {
                    std::memset(dst_row, 0, (size_t)width * numDestChannels * bytesPerComponent);
                    continue;
                }
                if ((xBegin > 0) || (xEnd < width)) {
                    std::memset(dst_row, 0, (size_t)width * numDestChannels * bytesPerComponent);
                }
                // the pixel of the image at column _rodPixel.x1 + x is src_pixels[(x - xBegin) * pixelDataNComps]
                const float* src_pixels = (const float*)((const char*)pixelData + (ptrdiff_t)(imageY - bounds->y1) * (ptrdiff_t)rowBytes) +
                                          (ptrdiff_t)(_rodPixel.x1 + xBegin - bounds->x1) * pixelDataNComps;

                if (highBitDepth) {
                    assert(pixelFormatNuke == AV_PIX_FMT_RGBA64 || pixelFormatNuke == AV_PIX_FMT_RGB48);

                    unsigned short* dst_pixels = reinterpret_cast<unsigned short*>(dst_row);
                    // the value that the conversion to the encoder's pixel format takes for white (#316)
                    const unsigned white = _rgb16White;

                    for (int x = xBegin; x < xEnd; ++x) {
                        int srcCol = (x - xBegin) * pixelDataNComps;
                        int dstCol = x * numDestChannels;
                        dst_pixels[dstCol + 0] = floatToRgb16(src_pixels[srcCol + 0], white);
                        dst_pixels[dstCol + 1] = floatToRgb16(src_pixels[srcCol + 1], white);
                        dst_pixels[dstCol + 2] = floatToRgb16(src_pixels[srcCol + 2], white);
                        if (hasAlpha) {
                            dst_pixels[dstCol + 3] = floatToInt<65536>((pixelDataNComps == 4) ? src_pixels[srcCol + 3] : 1.);
                        }
                    }
                } else {
                    assert(pixelFormatNuke == AV_PIX_FMT_RGBA || pixelFormatNuke == AV_PIX_FMT_RGB24);

                    unsigned char* dst_pixels = dst_row;

                    for (int x = xBegin; x < xEnd; ++x) {
                        int srcCol = (x - xBegin) * pixelDataNComps;
                        int dstCol = x * numDestChannels;
                        dst_pixels[dstCol + 0] = floatToInt<256>(src_pixels[srcCol + 0]);
                        dst_pixels[dstCol + 1] = floatToInt<256>(src_pixels[srcCol + 1]);
                        dst_pixels[dstCol + 2] = floatToInt<256>(src_pixels[srcCol + 2]);
                        if (hasAlpha) {
                            dst_pixels[dstCol + 3] = floatToInt<256>((pixelDataNComps == 4) ? src_pixels[srcCol + 3] : 1.);
                        }
                    }
                }
            }

            assert(inputFrame_);
            if (!inputFrame_) {
                ret = -1;
            } else {
                // For any codec an
                // intermediate buffer is allocated for the
                // colour space conversion.

                if (!outputFrame_) {
                    outputFrame_.reset(av_frame_alloc(), [](AVFrame* frame) { av_freep(&frame->data[0]); av_frame_free(&frame); });

                    outputFrame_->width = avCodecContext->width;
                    outputFrame_->height = avCodecContext->height;
                    outputFrame_->format = avCodecContext->pix_fmt;
                    // Encoders that write the color properties in each frame (e.g. ProRes, in its frame header) take
                    // them from the frame, not from the codec context. Only for the Y'CbCr pixel formats, which get a
                    // matrix (setColorTags()): the encoders of RGB formats that read them, e.g. png (sRGB, cICP, cHRM
                    // and gAMA chunks, FFmpeg n9.0 libavcodec/pngenc.c:433-481), keep writing what they wrote before.
                    if ((avCodecContext->colorspace != AVCOL_SPC_UNSPECIFIED) && (avCodecContext->colorspace != AVCOL_SPC_RGB)) {
                        outputFrame_->color_primaries = avCodecContext->color_primaries;
                        outputFrame_->color_trc = avCodecContext->color_trc;
                        outputFrame_->colorspace = avCodecContext->colorspace;
                        outputFrame_->color_range = avCodecContext->color_range;
                    }

                    int bufferSize = av_image_alloc(outputFrame_->data, outputFrame_->linesize, outputFrame_->width, outputFrame_->height, pixelFormatCodec, 32);

                    if (bufferSize < 0) {
                        outputFrame_.reset();
                    }
                }

                if (outputFrame_) {
                    colourSpaceConvert(inputFrame_.get(), outputFrame_.get(), pixelFormatNuke, pixelFormatCodec, avCodecContext);

                    // as fftools does (FFmpeg n9.1 fftools/ffmpeg_enc.c:887): the encoders that read Global Quality
                    // from the quality of each frame (e.g. mjpeg, svq1, jpeg2000, cinepak and libxvid) need it
                    outputFrame_->quality = avCodecContext->global_quality;
                    outputFrame_->pict_type = AV_PICTURE_TYPE_NONE;
                    outputFrame_->pts = _pts_counter;
                    // the Field Order (see configureVideoStream())
                    const AVFieldOrder fieldOrder = avCodecContext->field_order;
                    const bool interlaced = (fieldOrder != AV_FIELD_PROGRESSIVE) && (fieldOrder != AV_FIELD_UNKNOWN);
                    const bool topFieldFirst = (fieldOrder == AV_FIELD_TT) || (fieldOrder == AV_FIELD_TB);
                    outputFrame_->flags &= ~(AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST);
                    outputFrame_->flags |= (interlaced ? AV_FRAME_FLAG_INTERLACED : 0) | (topFieldFirst ? AV_FRAME_FLAG_TOP_FIELD_FIRST : 0);
                } else {
                    // av_image_alloc failed.
                    ret = -1;
                }
            }
        }
    } else {
        inputFrame_.reset();
        outputFrame_.reset();
    }

    if (!ret) {
        // Send the frame to the encoder (a NULL frame on flush enters draining mode),
        // then write out *every* packet the encoder produces. This matches FFmpeg's
        // canonical encode/mux loop: a single send may yield zero, one, or several
        // packets, and lookahead encoders (e.g. H.264/H.265) buffer many frames before
        // emitting output. Draining in a loop ensures frames are never dropped when the
        // encoder buffers input (reading one packet per send would drop a frame whenever
        // avcodec_send_frame returned EAGAIN).
        // NOTE: If |flush| is true, then outputFrame_ will be NULL at this point as
        //       alloc will not have been called.

        _pts_counter++;
        const int sendRet = avcodec_send_frame(avCodecContext, flush ? nullptr : outputFrame_.get());
        // AVERROR_EOF is expected when a flush (NULL) packet is re-sent after draining.
        // EAGAIN should not occur because we fully drain the encoder below after every send.
        if ((sendRet < 0) && (sendRet != AVERROR_EOF)) {
            setPersistentMessage(Message::eMessageError, "", string("Cannot encode frame: ") + avErrorString(sendRet));
            av_log(avCodecContext, AV_LOG_ERROR, "error writing frame to file\n");
            ret = -2;
        } else {
            bool wrotePacket = false;
            bool error = false;

            for (;;) {
                MyAVPacket pkt;
                const int recvRet = avcodec_receive_packet(avCodecContext, pkt.pkt());
                if ((recvRet == AVERROR(EAGAIN)) || (recvRet == AVERROR_EOF)) {
                    break;
                }
                if (recvRet < 0) {
                    // Report the error.
                    setPersistentMessage(Message::eMessageError, "", string("Cannot encode frame: ") + avErrorString(recvRet));
                    error = true;
                    break;
                }

                if (_checkFirstPacketAlpha) {
                    // #650, #668: the encoder, given a pixel format with alpha, may write none (see
                    // decodesWithoutAlpha()); shown again by endEncode(), as the other warnings of beginEncode()
                    _checkFirstPacketAlpha = false;
                    if (decodesWithoutAlpha(avStream->codecpar, pkt.pkt())) {
                        _encodeWarnings += (_encodeWarnings.empty() ? "" : "\n") + noAlphaWrittenMessage(avCodecContext->codec, avCodecContext->pix_fmt);
                        setPersistentMessage(Message::eMessageWarning, "", _encodeWarnings);
                    }
                }

                // libx265 leaves the dts of the first packets uninitialized if fewer frames were encoded than its
                // B-frame delay (bframes ? (b-pyramid ? 2 : 1) : 0, so 2 by default): x265's Encoder sets
                // m_bframeDelayTime only when frame number m_bframeDelay is received (x265 4.2 and 4.3,
                // source/encoder/encoder.cpp:1791-1792), but the dts of the first m_bframeDelay packets is
                // m_reorderedPts - m_bframeDelayTime (encoder.cpp:2444-2446), and m_bframeDelayTime is not
                // initialized (encoder.h:186). libavcodec/libx265.c copies it (pkt->dts = x265pic_out->dts). With
                // 1 or 2 frames, the dts is then garbage, which the mov muxer rejects ("pts/dts pair unsupported",
                // libavformat/movenc.c: ff_mov_write_packet()), or that would delay the start of the video.
                // A dts can not be after the pts, nor more frames before it than frames were sent to the encoder
                // (the input pts are 0, 1, 2... in the codec time base): use the pts (there are no B-frames with
                // fewer than 3 frames), or the next tick after the previous dts.
                // The file is then correct, and the user can do nothing about it: the value, which is garbage, is only
                // logged at the verbose level (#352), not as a warning of every such render.
                // x265 fixed it after 4.3 (commit fbd43389, x265 PR 936): remove this once the x265 that Natron ships
                // has it (#254).
                if ((pkt->pts != AV_NOPTS_VALUE) && (pkt->dts != AV_NOPTS_VALUE) && (pkt->pts >= 0) &&
                    ((pkt->dts > pkt->pts) || (pkt->dts < pkt->pts - (int64_t)_pts_counter))) {
                    const int64_t dts = (_lastDts == AV_NOPTS_VALUE) ? pkt->pts : (std::min)(pkt->pts, _lastDts + 1);
                    av_log(avCodecContext, AV_LOG_VERBOSE, "invalid dts %" PRId64 " for pts %" PRId64 " from the encoder, using %" PRId64 "\n", (int64_t)pkt->dts, (int64_t)pkt->pts, dts);
                    pkt->dts = dts;
                }
                if ((int64_t)(pkt->dts) != AV_NOPTS_VALUE) {
                    _lastDts = pkt->dts;
                }

                // Each of these packets should consist of a single frame therefore each one
                // must have a PTS in order to correctly set the frame-rate
                if ((int64_t)(pkt->dts) == AV_NOPTS_VALUE) {
                    pkt->dts = _pts_counter;
                }
                if ((int64_t)(pkt->pts) == AV_NOPTS_VALUE) {
                    pkt->pts = _pts_counter;
                }
                // The duration is in the codec time base too (#247: libaom-av1 sets 1 tick, one frame) and
                // is rescaled with the timestamps, as fftools does (fftools/ffmpeg_mux.c:158-159 in FFmpeg n9.0.2,
                // 163-164 in n8.0). av_packet_rescale_ts() only rescales a positive duration: else, one frame.
                if (pkt->duration <= 0) {
                    pkt->duration = 1;
                }
                av_packet_rescale_ts(pkt.pkt(), avCodecContext->time_base, avStream->time_base);
                pkt->time_base = avStream->time_base;

                pkt->stream_index = avStream->index;

                const int writeResult = av_interleaved_write_frame(avFormatContext, pkt.pkt());
                if (writeResult < 0) {
                    // Report the error.
                    setPersistentMessage(Message::eMessageError, "", string("Cannot write frame: ") + avErrorString(writeResult));
                    error = true;
                    break;
                }
                wrotePacket = true;
                ++_packetsWritten;
            }

            if (error) {
                av_log(avCodecContext, AV_LOG_ERROR, "error writing frame to file\n");
                ret = -2;
            } else if (flush && !wrotePacket) {
                // The encoder has been fully drained: signal completion to
                // endEncode()'s flush loop.
                ret = -10;
            }
        }
    }

    return ret;
} // WriteFFmpegPlugin::writeVideo

////////////////////////////////////////////////////////////////////////////////
// writeToFile
// Write video and if specified audio to the movie. Interleave the audio and
// video as specified in the QuickTime movie recommendation. This is to have
// ~0.5s of audio interleaved with the video.
//
// @param avFormatContext A reference to the AVFormatContext of the file to
//                        write.
// @param finalise A flag to indicate that the streams should be flushed as
//                 no further frames are to be encoded.
//
// @return 0 if successful.
//         <0 otherwise.
//
int
WriteFFmpegPlugin::writeToFile(AVFormatContext* avFormatContext,
                               bool finalise,
                               double time,
                               const float* pixelData,
                               const OfxRectI* bounds,
                               int pixelDataNComps,
                               int dstNComps,
                               int rowBytes)
{
#if OFX_FFMPEG_AUDIO
    // Write interleaved audio and video if an audio file has
    // been specified. Otherwise just write video.
    //
    // If an audio file has been specified, calculate the
    // target stream time of the audio stream. For a QuickTime
    // movie write the audio in ~0.5s chunks so that there is
    // an approximate 0.5s interleave of audio and video.
    if (_streamAudio.stream && _streamVideo.stream) {
        const double videoTime = av_stream_get_end_pts(_streamVideo.stream) * av_q2d(_streamVideo.stream->time_base);
        // Determine the current audio stream time.
        double audioTime = av_stream_get_end_pts(_streamAudio.stream) * av_q2d(_streamAudio.stream->time_base);
        // Determine the target audio stream time. This is
        // the current video time rounded to the nearest
        // 0.5s boundary.
        const double targetTime = ((int)(videoTime / 0.5)) * 0.5;
        if (audioTime < targetTime) {
            // If audio stream is more than 0.5s behind, write
            // another ~0.5s of audio.
            const double sourceDuration = audioReader_->getDuration();
            int writeResult = 0;
            while ((audioTime < targetTime) && (audioTime < sourceDuration) && (writeResult >= 0)) {
                writeResult = writeAudio(avFormatContext, &_streamAudio, finalise);
                audioTime = av_stream_get_end_pts(_streamAudio.stream) * av_q2d(_streamAudio.stream->time_base);
            }
        }
    }
#endif
    if (!_streamVideo.stream) {
        return -6;
    }
    assert(avFormatContext);
    if (!avFormatContext || (!finalise && (!pixelData || !bounds))) {
        return -7;
    }

    return writeVideo(avFormatContext, &_streamVideo, finalise, time, pixelData, bounds, pixelDataNComps, dstNComps, rowBytes);
}

// If url is a local file for libavformat, set *path to it and return true, else return false
// (e.g. "pipe:1" or "udp://..."). As url_find_protocol() in libavformat/avio.c: the protocol is the
// leading URL_SCHEME_CHARS before a ':', "file" if there is none (or, on Windows, for "C:..."), and
// the file protocol strips the "file:" prefix (file_open() in libavformat/file.c).
static bool
urlToLocalPath(const string& url,
               string* path)
{
    const size_t n = url.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+-.");
    if ((n == string::npos) || (url[n] != ':')
#ifdef _WIN32
        || (n == 1) // DOS path
#endif
    ) {
        *path = url;

        return true;
    }
    if (url.compare(0, n, "file") == 0) {
        *path = url.substr(n + 1);

        return true;
    }

    return false;
}

// The canonical path of url (as given to avio_open()) if it is a local file, else an empty path.
static std::filesystem::path
canonicalLocalPath(const string& url)
{
    string path;
    if (!urlToLocalPath(url, &path)) {
        return std::filesystem::path(); // other protocols
    }

    return canonicalPathUtf8(path);
}

// A path in UTF-8 (as OFX strings and avio_open() take them).
static string
pathToUtf8(const std::filesystem::path& p)
{
#ifdef _WIN32
    return OFX::utf16_to_utf8(p.wstring());
#else
    return p.string();
#endif
}

// The name of the temporary file of the movie path, with infix: the file name of path, with infix inserted before
// its extension (e.g. movie.writing-qkzbhwle.mov for movie.mov). It keeps the directory of path, so that endEncode()
// can rename it over path (on the same file system), and the extension, since the muxers read the extension of their
// url (FFmpeg n9.0.2 libavformat/movenc.c:2200 for the ipod format, mpegtsenc.c:1110 for m2ts), and faststart reads
// the url again (mux_utils.c:90).
static std::filesystem::path
temporaryOutputPath(const std::filesystem::path& path,
                    const string& infix)
{
    std::filesystem::path tmp = path.parent_path() / path.stem();
    tmp += infix;
    tmp += path.extension();

    return tmp;
}

// A new infix for temporaryOutputPath(path) whose file does not exist, or "" if none was found: ".writing-" and eight
// random letters, with no digit (a name with digits before the extension would look like a frame of an image sequence).
// The test is not atomic with avio_open() (which does not use O_EXCL), but two renders of the same movie that draw the
// same 8 letters (26^8 names) are negligible.
static string
newTemporaryInfix(const std::filesystem::path& path)
{
    std::random_device rd;
    std::uniform_int_distribution<int> letter(0, 25);
    for (int attempt = 0; attempt < 100; ++attempt) {
        string infix = ".writing-";
        for (int i = 0; i < 8; ++i) {
            infix += (char)('a' + letter(rd));
        }
        std::error_code ec;
        if (!std::filesystem::exists(temporaryOutputPath(path, infix), ec) && !ec) {
            return infix;
        }
    }

    return string();
}

// Renames the file from (UTF-8) to to, replacing to if it exists: std::rename() does on POSIX systems, but on Windows
// _wrename() fails if to exists, so MoveFileExW() with MOVEFILE_REPLACE_EXISTING is used. Returns "" on success, else
// the reason.
// It is tried again over about a second when another program may hold to briefly (a sharing violation or a denied
// access, e.g. an antivirus or an indexer on Windows), not after the errors that never clear (e.g. to is a directory).
static string
renameReplacingUtf8(const string& from,
                    const string& to)
{
    for (int attempt = 0;; ++attempt) {
        if (attempt > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
#ifdef _WIN32
        if (MoveFileExW(OFX::utf8_to_utf16(from).c_str(), OFX::utf8_to_utf16(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return string();
        }
        const DWORD error = GetLastError();
        const bool transient = (error == ERROR_SHARING_VIOLATION) || (error == ERROR_LOCK_VIOLATION) || (error == ERROR_ACCESS_DENIED);
        const std::error_code ec((int)error, std::system_category());
#else
        if (std::rename(from.c_str(), to.c_str()) == 0) {
            return string();
        }
        const int error = errno;
        // (EACCES and EPERM may also be transient, e.g. on an SMB share whose server still has the file open)
        const bool transient = (error == EBUSY) || (error == EACCES) || (error == EPERM);
        const std::error_code ec(error, std::generic_category());
#endif
        if (!transient || (attempt >= 9)) {
            return ec.message();
        }
    }
}

#ifdef _WIN32
// On Windows, why the existing file path (UTF-8) can not be replaced by a rename (renameReplacingUtf8()), or "" if
// it can (or does not exist). MoveFileExW() needs DELETE access to the file that it replaces, which it does not get if
// another program has it open without FILE_SHARE_DELETE, as FFmpeg's file protocol opens files (_wsopen() with
// _SH_DENYNO, FFmpeg n9.0.2 libavutil/file_open.c:54), e.g. a ReadFFmpeg (a Read node) that reads the previous movie;
// a read-only file or a directory is refused too.
static string
whyFileCanNotBeReplaced(const string& path)
{
    const std::wstring wpath = OFX::utf8_to_utf16(path);
    const DWORD attributes = GetFileAttributesW(wpath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return string(); // (it does not exist, or another error, which the rename reports)
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        return path + " is a directory: choose another file name.";
    }
    if (attributes & FILE_ATTRIBUTE_READONLY) {
        return path + " is read-only, so it cannot be replaced: make it writable, or render to another file.";
    }
    const HANDLE h = CreateFileW(wpath.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);

        return string();
    }
    const DWORD error = GetLastError();
    if (error == ERROR_SHARING_VIOLATION) {
        return path + " is open in another program (e.g. a Read node), so it cannot be replaced: close it, or render to another file.";
    }
    if (error == ERROR_ACCESS_DENIED) {
        return path + " cannot be replaced (access denied): check its permissions, or render to another file.";
    }

    return string(); // (another error, which the rename reports)
}
#endif

// Whether url (as given to avio_open()) is the output that beginEncode() opened, openUrl, whose canonical path was
// openPath when it was opened (canonicalLocalPath(), empty if it is not a local file): a file may be reached through
// different paths, e.g. /tmp/x.mov and /private/tmp/x.mov on macOS, where /tmp is a symbolic link. openPath is not
// computed again, so that a symbolic link in openUrl that is retargeted during the render does not make the file
// that is being written another one (#140).
static bool
isSameOutputUrl(const string& url,
                const string& openUrl,
                const std::filesystem::path& openPath,
                const std::filesystem::path& tempPath,
                const string& tempInfix)
{
    if (url == openUrl) {
        return true;
    }
    if (openPath.empty()) {
        return false; // other protocols: only the same url
    }
    const std::filesystem::path path = canonicalLocalPath(url);
    if (path.empty()) {
        return false;
    }
#ifdef _WIN32
    // Windows file systems are case-insensitive
    const std::wstring& wa = path.native();
    const std::wstring& wb = openPath.native();
    if (CompareStringOrdinal(wa.c_str(), (int)wa.size(), wb.c_str(), (int)wb.size(), TRUE) == CSTR_EQUAL) {
        return true;
    }
#else
    if (path.native() == openPath.native()) {
        return true;
    }
#endif
    // the same existing file, e.g. on a case-insensitive file system (macOS). Not through another drive letter (subst,
    // or a mapped network drive and its UNC path): libstdc++'s equivalent() on Windows first compares st_dev, the drive
    // (GCC 15 libstdc++-v3/src/c++17/fs_ops.cc:878-881), so these are still other files, which fails safe (an error).
    // A movie written to a temporary file (tempPath, see beginEncode()) does not exist under its name yet: url is the
    // same file if its temporary file name (with the same infix) is tempPath, e.g. in another case on a
    // case-insensitive file system. A hard link or a Windows 8.3 short name of the file names the previous movie (or
    // nothing), so it is another file (#140), which fails safe (an error).
    std::error_code ec;
    const bool same = tempPath.empty() ? std::filesystem::equivalent(path, openPath, ec)
                                       : std::filesystem::equivalent(temporaryOutputPath(path, tempInfix), tempPath, ec);

    return !ec && same;
}

// Whether a frame of the host (an OfxTime, rounded) can be encoded: frames are ints from INT_MIN + 1 to INT_MAX, since
// _nextFrameToEncode is INT_MIN when the encoding failed (#184). A NaN fails both comparisons (not a NaN test).
static bool
isEncodableFrame(double frame)
{
    return (frame >= (double)(INT_MIN + 1)) && (frame <= (double)INT_MAX);
}

// The frame that a render at time encodes, which _nextFrameToEncode is compared with: the nearest frame, halves
// rounded down, so that the render of a whole frame encodes that frame for both signs (a fielded render, at a frame
// step of 0.5, encodes the images of the whole frames: the half frames are taken as re-renders).
static double
frameAtTime(double time)
{
    return std::ceil(time - 0.5);
}

////////////////////////////////////////////////////////////////////////////////
// Opens the output file, creates its video stream, opens the encoder and writes the file header, at
// beginSequenceRender. On failure, the error is the persistent message, and what was allocated is freed.
void
WriteFFmpegPlugin::beginEncode(const string& filename,
                               const OfxRectI& rodPixel,
                               float pixelAspectRatio,
                               const BeginSequenceRenderArguments& args)
{
    // (not args.sequentialRenderStatus: kOfxImageEffectPropSequentialRenderStatus is OFX 1.2, a 1.0 or 1.1 host
    // doesn't set it, and a host may set it to 0 for a render that is sequential anyway, as WriteFFmpeg requires
    // with kOfxImageEffectInstancePropSequentialRender)
    // (GenericWriterPlugin::beginSequenceRender() already refuses an overlapping sequence render of a movie; this also
    // covers an image file that FFmpeg writes, isImageFile(), for which GenericWriter claims nothing)
    if (_formatContext || _streamVideo.stream) {
        persistentErrorAndThrow(*this, "Another render is currently active");
    }

    // the state of the previous render does not apply to this one: until beginEncode() succeeds, endEncode() has
    // nothing to finish (#289)
    _error = IGNORE_FINISH;

    // kOfxPropIsInteractive: "is this a single frame render due to user interaction in a GUI, or a proper full
    // sequence render" (ofxImageEffect.h, kOfxImageEffectActionBeginSequenceRender). Some hosts (Resolve, Fusion,
    // Flame) also set it for final renders: only a single-frame interactive render is refused (#460).
    if (args.isInteractive && (args.frameRange.min == args.frameRange.max)) {
        persistentErrorAndThrow(*this, "can only write files when in non-interactive mode.");
    }

    // The frames of a movie are ints (#184): fail, rather than encode other frames than the host renders.
    if (!isEncodableFrame(frameAtTime(args.frameRange.min)) || !isEncodableFrame(frameAtTime(args.frameRange.max))) {
        stringstream ss;
        ss.precision(17); // the frames as they are
        ss << "The frame range " << args.frameRange.min << " to " << args.frameRange.max << " is out of the range of frame numbers ("
           << (INT_MIN + 1) << " to " << INT_MAX << ")";
        setPersistentMessage(Message::eMessageError, "", ss.str());
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    assert(!_convertCtx);

    // First, check that the params select an available codec, without changing them (as checkCodec() does):
    // beginSequenceRender may be called on a render thread (ofxThreadSafety.rst: "The only actions that can be called
    // on a render thread are... kOfxImageEffectActionBeginSequenceRender"), and paramSetValue "should only be called
    // from within a ::kOfxActionInstanceChanged or interact action" (ofxParam.h). selectedCodec() gives the codec to
    // encode with (#398).
    const int codecIndex = selectedCodecIndex();
    if (codecIndex < 0) {
        persistentErrorAndThrow(*this, unavailableCodecError());
    }
    // (the prores_ks profile entry of Software Fallback for a hardware ProRes encoder replaces it, #637)
    string codecShortName = FFmpegSingleton::Instance().getCodecsShortNames()[codecIndex];

    // Parse the user codec and format options before allocating anything, so that a syntax error
    // is reported immediately. The holders free the dictionaries on every path.
    AVDictionaryHolder codecOptions;
    AVDictionaryHolder formatOptions;
    {
        string error;
        if (!parseOptionsParam(_codecOptions, kParamCodecOptionsLabel, codecOptions.ptr(), &error)
            || !parseOptionsParam(_formatOptions, kParamFormatOptionsLabel, formatOptions.ptr(), &error)) {
            persistentErrorAndThrow(*this, error);
        }
    }

    // Options that were not applied by the encoder or the muxer, reported once the file is open.
    string unrecognizedOptions;

    ////////////////////                        ////////////////////
    //////////////////// INITIALIZE FORMAT       ////////////////////

    _rodPixel = rodPixel;
    _pixelAspectRatio = pixelAspectRatio;

    const AVOutputFormat* avOutputFormat = initFormat(&filename);
    if (!avOutputFormat) {
        persistentErrorAndThrow(*this, "Invalid file extension");
    }

    // check the start timecode before touching the output file
    string startTimecode;
    {
        string error;
        if (!getStartTimecode(avOutputFormat, &startTimecode, &error)) {
            persistentErrorAndThrow(*this, error);
        }
    }
    // whether the muxer writes a timecode track (whose rate is checked once the muxer is initialized)
    const bool timecodeTrack = !startTimecode.empty() && writesTimecodeTrack(avOutputFormat);

    // From here on, any failure (also an exception, e.g. from configureVideoStream()) frees the format and codec
    // contexts and closes the AVIOContext (and removes a temporary file, see below), so that endEncode() has nothing to
    // finish and the next render can begin (#289).
    ScopeExit freeFormatOnFailure([this] { freeFormat(); });

    // A local movie is written to a temporary file next to it, which endEncode() renames to the file once the movie is
    // complete (freeFormat()), so that a render that fails or is aborted at any point (e.g. the muxer's init, which may
    // refuse the Format Options, or a frame) keeps an existing movie of the same name, and leaves no partial movie. The
    // temporary file is the url of the muxer (see temporaryOutputPath()). A muxer that opens its files itself
    // (AVFMT_NOFILE) and the other protocols write to the file param directly, as before.
    // The paths are canonical (canonicalLocalPath()), as _openPath: the movie is renamed into the directory where it
    // was written, even if a symbolic link in the file param is retargeted during the render (#140).
    assert(!_formatContext && _tempPath.empty());
    string writeUrl = filename;
    if (!(avOutputFormat->flags & AVFMT_NOFILE)) {
        _openPath = canonicalLocalPath(filename);
        if (!_openPath.empty()) {
            _tempInfix = newTemporaryInfix(_openPath);
            if (_tempInfix.empty()) {
                persistentErrorAndThrow(*this, "Unable to find a name for a temporary file next to " + pathToUtf8(_openPath));
            }
            _tempPath = temporaryOutputPath(_openPath, _tempInfix);
            writeUrl = pathToUtf8(_tempPath);
#ifdef _WIN32
            // fail now rather than at the end of the render (renameReplacingUtf8())
            const string whyNot = whyFileCanNotBeReplaced(pathToUtf8(_openPath));
            if (!whyNot.empty()) {
                persistentErrorAndThrow(*this, whyNot);
            }
#endif
        }
    }
    if (avformat_alloc_output_context2(&_formatContext, avOutputFormat, nullptr, writeUrl.c_str()) < 0) {
        persistentErrorAndThrow(*this, "Unable to allocate the output format context");
    }

    /////////////////////                            ////////////////////
    ////////////////////    INITIALISE STREAM     ////////////////////

#if OFX_FFMPEG_AUDIO
    // Create an audio stream if a file has been provided.
    if (_audioFile && (strlen(_audioFile) > 0)) {
        if (!_streamAudio.stream) {
            // Attempt to create an audio reader.
            audioReader_.reset(new AudioReader());

            // TODO: If the sample format is configurable via a knob, set
            //       the desired format here, e.g.:
            // audioReader_->setSampleFormat(_avSampleFormat);

            if (!audioReader_->open(_audioFile)) {
                const AVCodec* audioCodec = avcodec_find_encoder(audioReader_->getCodecID());
                addStream(_formatContext, audioCodec, &_streamAudio);
                if (!_streamAudio.stream) {
                    return false;
                }

                // Bug 45010 The following flags must be set BEFORE calling
                // openCodec (avcodec_open2). This will ensure that codec
                // specific data is created and initialized. (E.g. for MPEG4
                // the AVCodecContext::extradata will contain Elementary Stream
                // Descriptor which is required for QuickTime to decode the
                // stream.)
                AVCodecContext* avCodecContext = _streamAudio.codecContext;
                // Some formats want stream headers to be separate.
                if (_formatContext->oformat->flags & AVFMT_GLOBALHEADER) {
                    // see fftools/ffmpeg_mux_init.c:1593 (n9.1), :1521 (n8.0)
                    avCodecContext->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
                }
                // Activate multithreaded decoding. This must be done before opening the codec; see
                // http://lists.gnu.org/archive/html/bino-list/2011-08/msg00019.html
                avCodecContext->thread_count = (std::min)((int)MultiThread::getNumCPUs(), OFX_FFMPEG_MAX_THREADS);

                avcodec_parameters_from_context(_streamAudio.stream->codecpar, _streamAudio.codecContext);

                if (openCodec(_formatContext, audioCodec, &_streamAudio) < 0) {
                    return false;
                }

                // If audio has been specified, set the start position (in seconds).
                // The values are negated to convert them from a video time to an
                // audio time.
                // So for a knob value of -10s, this means that the audio starts at
                // a video time of -10s. So this is converted to +10s audio time. I.e.
                // The video starts +10s into the audio. Vice-versa for a knob value
                // of +10s. The video starts -10s into the audio. In this case the
                // audio reader will provide 10s of silence for the first 10s of
                // video.
                audioReader_->setStartPosition(-((_audioOffsetUnit == 0) ? _audioOffset : (_audioOffset / fps_)));
            } else {
                persistentErrorAndThrow(*this, "failed to open the audio file\nIt does not contain audio or is an invalid file");
            }
        }
    }
#endif // if OFX_FFMPEG_AUDIO

    // Create a video stream.
    const AVCodec* videoCodec = initCodec(avOutputFormat);
    if (!videoCodec) {
        persistentErrorAndThrow(*this, missingEncoderError());
    }

    // Test if the container recognises the codec type.
    if (!codecCompatible(avOutputFormat, videoCodec->id)) {
        persistentErrorAndThrow(*this, "The " + codecNotInContainerError(videoCodec, avOutputFormat));
    }

    const int width = rodPixel.x2 - rodPixel.x1;

    clearPersistentMessage();
    _encodeWarnings.clear();
    _checkFirstPacketAlpha = false;
    _writesAlpha = false;

    FFmpeg::PixelCodingEnum pixelCoding;
    int bitdepth;
    getPixelPreferences(&pixelCoding, &bitdepth);
    bool alpha = alphaEnabled();

    AVPixelFormat targetPixelFormat = AV_PIX_FMT_YUV422P;
    AVPixelFormat rgbBufferPixelFormat = AV_PIX_FMT_RGB24;
    AVPixelFormat droppedAlphaFormat = AV_PIX_FMT_NONE;
    getPixelFormats(avOutputFormat, videoCodec, pixelCoding, bitdepth, alpha, rgbBufferPixelFormat, targetPixelFormat, &droppedAlphaFormat);
    // rawvideo RGB24 in QuickTime with an odd width: ARGB (see rawvideoPixelFormatForWidth())
    targetPixelFormat = rawvideoPixelFormatForWidth(avOutputFormat, videoCodec, targetPixelFormat, width);
    assert(!_streamVideo.stream);
    // the encoder selected in the Codec menu, as "ffmpeg -c:v name" (FFmpeg n9.1 fftools/ffmpeg_mux_init.c:105,
    // fftools/ffmpeg_opt.c:791), not the default encoder of its codec ID (libavcodec/allcodecs.c:993)
    addStream(_formatContext, videoCodec, &_streamVideo);
    if (!_streamVideo.stream) {
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    // The muxers read the "timecode" metadata when the output is initialized (avformat_init_output):
    // mov and mp4 write a timecode (tmcd) track for each video stream that has one (or for all
    // video streams, if it is set on the format context, as "ffmpeg -timecode" does).
    if (!startTimecode.empty()) {
        av_dict_set(&_formatContext->metadata, "timecode", startTimecode.c_str(), 0);
        av_dict_set(&_streamVideo.stream->metadata, "timecode", startTimecode.c_str(), 0);
    }

    // The configuration of the video codec context of the encoder codec, and its opening with the options
    // (which avcodec_open2() removes from the dictionary when it recognizes them): 0, or <0 if avcodec_open2() fails
    // (the error is set as the persistent message, or in *failureMessage if not null, see openCodec()). Done again
    // with the software encoder of Software Fallback (#76).
    auto configureAndOpen = [&](const AVCodec* codec, AVDictionary** optionsLeft, string* corrected, string* failureMessage) -> int {
        AVCodecContext* avCodecContext = _streamVideo.codecContext;
        avCodecContext->pix_fmt = targetPixelFormat;
        // #332: an interlaced image is converted field by field (colourSpaceConvert()), so both fields must have the same
        // number of lines, and of chroma lines with a vertical chroma subsampling (4:2:0)
        if (isInterlaced(avCodecContext)) {
            const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(targetPixelFormat);
            const int multiple = 2 << (desc ? desc->log2_chroma_h : 0);
            const int srcHeight = rodPixel.y2 - rodPixel.y1;
            if ((srcHeight % 2 != 0) || (avCodecContext->height % multiple != 0)) {
                persistentErrorAndThrow(*this, "An interlaced image must have an even number of lines" + string(multiple > 2 ? ", a multiple of " + std::to_string(multiple) + " with the " + string(desc->name) + " pixel format," : string())
                                        + " and it has " + std::to_string((srcHeight % 2 != 0) ? srcHeight : avCodecContext->height)
                                        + ": crop or pad the image, or set the " + kParamFieldOrderLabel + " to Progressive.");
            }
        }
        // #449: FFmpeg's prores_ks takes the width of the 4:2:2 chroma planes as width >> 1, rounded down (n9.0.2
        // libavcodec/proresenc_kostya.c:363 and 593, still in n9.1 and master), so the last chroma sample of an odd width
        // is outside of the planes that it reads. At other odd widths its edge emulation repeats the previous sample
        // (proresenc_kostya.c:84-90), but when the width is 16n+1 that sample starts a new 8-sample macroblock, which it
        // codes as zeroes (:67-70): the last column of the movie is green. No option avoids it, and padding would change
        // the size of the movie. ProRes 4444 is 4:4:4, and not affected.
        if (isProresKs(codec)) {
            const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(targetPixelFormat);
            if (desc && (desc->log2_chroma_w == 1) && (avCodecContext->width % 16 == 1)) {
                persistentErrorAndThrow(*this, "FFmpeg's ProRes 422 encoder writes a wrong (green) last column when the width is a multiple of 16 plus 1, and the image is "
                                        + std::to_string(avCodecContext->width) + " pixels wide: crop or pad the image by one pixel, or choose ProRes 4444.");
            }
        }
        setColorTags(avCodecContext, _streamVideo.stream, targetPixelFormat);

        avCodecContext->bits_per_raw_sample = FFmpeg::pixelFormatBitDepth(targetPixelFormat);
        // #514: an image that configureVideoStream() resized (e.g. DNxHD, to 1920x1080) keeps its shape: the pixel aspect
        // ratio, times srcWidth*dstHeight/(dstWidth*srcHeight) (e.g. 1:1 for 1440x1080 at 4/3)
        const int srcWidth = rodPixel.x2 - rodPixel.x1;
        const int srcHeight = rodPixel.y2 - rodPixel.y1;
        double sar = pixelAspectRatio;
        if ((srcWidth > 0) && (srcHeight > 0) && (avCodecContext->width > 0) && (avCodecContext->height > 0)
            && ((srcWidth != avCodecContext->width) || (srcHeight != avCodecContext->height))) {
            sar *= ((double)srcWidth * avCodecContext->height) / ((double)avCodecContext->width * srcHeight);
        }
        avCodecContext->sample_aspect_ratio = av_d2q(sar, 255);
        // configureVideoStream() set the stream's sample aspect ratio to QuickTime's value for the usual pixel aspect
        // ratios, or else to 1:1. avformat_write_header() fails ("Aspect ratio mismatch between muxer and encoder
        // layer") if the stream's and the codec's differ (by more than 0.4%), e.g. for a PAR of 16/15 (PAL SD,
        // 768/720): the stream gets the codec's, so that they always match.
        _streamVideo.stream->sample_aspect_ratio = avCodecContext->sample_aspect_ratio;

        // Now that the stream has been created, and the pixel format
        // is known, for DNxHD, set the YUV range.
        if (AV_CODEC_ID_DNXHD == avCodecContext->codec_id) {
            int encodeVideoRange = _encodeVideoRange->getValue();
            // Set the metadata for the YUV range. The mov muxer writes it in the 'ACLR' atom of the
            // video sample description: 1 for legal range, 2 for full range (libavformat/movenc.c says that they
            // correspond to "709" and "RGB" in the official encoder), and colourSpaceConvert() converts to
            // this range. FFmpeg's dnxhd encoder only declares the legal range (color_ranges), but it encodes
            // the samples as they are.
            // RGB (DNxHR 444, gbrp10) is tagged full range, since swscale writes RGB in full range (it does not
            // scale RGB to video levels).
            if (!FFmpeg::pixelFormatIsYUV(targetPixelFormat)) {
                avCodecContext->color_range = AVColorRange::AVCOL_RANGE_JPEG;
            } else {
                avCodecContext->color_range = encodeVideoRange ? AVColorRange::AVCOL_RANGE_MPEG : AVColorRange::AVCOL_RANGE_JPEG;
            }
        }
        // The range of every other Y'CbCr stream is the one that colourSpaceConvert() converts to (#344), so that every
        // Y'CbCr stream is tagged (e.g. v210 and rawvideo for the Matroska and NUT readers, and H.264 in its VUI):
        // - full range for a deprecated YUVJ pixel format, which avcodec_open2() tags full range (FFmpeg n9.0.2
        //   libavcodec/encode.c:633-638), and for an encoder that only writes full range Y'CbCr, e.g. mjpeg at the default
        //   strictness (libavcodec/mjpegenc.c:666-680);
        // - else video range, which swscale writes when the range is not full (initConvertCtx()).
        if ((avCodecContext->color_range == AVCOL_RANGE_UNSPECIFIED) && FFmpeg::pixelFormatIsYUV(targetPixelFormat)) {
            const void* ranges = nullptr;
            int nRanges = 0;
            const bool fullRangeOnly = (avcodec_get_supported_config(avCodecContext, nullptr, AV_CODEC_CONFIG_COLOR_RANGE, 0, &ranges, &nRanges) >= 0)
                && (nRanges == 1) && (static_cast<const AVColorRange*>(ranges)[0] == AVCOL_RANGE_JPEG);
            const bool yuvj = (FFmpeg::nonJpegPixelFormat(targetPixelFormat) != targetPixelFormat);
            avCodecContext->color_range = (fullRangeOnly || yuvj) ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        }

        // Bug 45010 The following flags must be set BEFORE calling
        // openCodec (avcodec_open2). This will ensure that codec
        // specific data is created and initialized. (E.g. for MPEG4
        // the AVCodecContext::extradata will contain Elementary Stream
        // Descriptor which is required for QuickTime to decode the
        // stream.)
        // Some formats want stream headers to be separate.
        // see fftools/ffmpeg_mux_init.c:1593 (n9.1), :1521 (n8.0)
        if (_formatContext->oformat->flags & AVFMT_GLOBALHEADER) {
            avCodecContext->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        if (isProresKs(codec)) {
            av_opt_set(avCodecContext->priv_data, "profile", getProfileStringFromShortName(codecShortName), 0);
            // (no bits_per_mb: the profile's own rate table sets the bits per macroblock, n9.0.2
            // libavcodec/proresenc_kostya_common.c:245-252, as with the ffmpeg CLI; and the vendor ID of the frame
            // headers is Apple's, as in the files of Apple's encoder, instead of FFmpeg's "Lavc", n9.0.2
            // proresenc_kostya.c:776, 992-993, doc/encoders.texi:3693-3696)
            av_opt_set(avCodecContext->priv_data, "vendor", "apl0", 0);
        }
        // Activate multithreaded decoding. This must be done before opening the codec; see
        // http://lists.gnu.org/archive/html/bino-list/2011-08/msg00019.html
        avCodecContext->thread_count = (std::min)((int)MultiThread::getNumCPUs(), OFX_FFMPEG_MAX_THREADS);
        if (avCodecContext->codec->capabilities & AV_CODEC_CAP_SLICE_THREADS) {
            // multiple threads are used to decode a single frame. Reduces delay
            // also, mjpeg prefers this, see libavfocodec/frame_thread_encoder.c:ff_frame_thread_encoder_init()
            avCodecContext->thread_type = FF_THREAD_SLICE;
        }

#if OFX_FFMPEG_PRINT_CODECS
        std::cout << "Format: " << _formatContext->oformat->name << " Codec: " << codec->name << " rgbBufferPixelFormat: " << av_get_pix_fmt_name(rgbBufferPixelFormat) << " targetPixelFormat: " << av_get_pix_fmt_name(targetPixelFormat) << " infoBitDepth: " << _infoBitDepth->getValue() << " Profile: " << _streamVideo->codec->profile << std::endl;
#endif //  FFMPEG_PRINT_CODECS
        // the flags of field coding, if the encoder takes them (#332)
        setFieldCoding(avCodecContext, codec);

        return openCodec(_formatContext, codec, &_streamVideo, optionsLeft, corrected, failureMessage);
    };
    // avcodec_open2() removes the options that it recognizes from the dictionary.
    AVDictionaryHolder codecOptionsLeft;
    av_dict_copy(codecOptionsLeft.ptr(), codecOptions.get(), 0);
    string encoderCodecOptions; // the Codec Options that the encoder is opened with
    _codecOptions->getValue(encoderCodecOptions);
    string correctedSettings;
    string fallbackWarning;
    {
        // #76: Software Fallback, when the hardware encoder does not open because the device is not available: a
        // fresh probe (probeHardwareEncoder(), on this render thread), without the Codec Options, does not open it
        // either (no device or driver, or no free encoding session). Any other failure (e.g. a wrong Codec Option)
        // fails the render with its error, as for a software encoder. The error of the first open is only set once
        // it is known that there is no fallback.
        const bool mayFallBack = isHardwareEncoder(videoCodec) && _softwareFallback->getValue();
        string failure;
        if (configureAndOpen(videoCodec, codecOptionsLeft.ptr(), &correctedSettings, mayFallBack ? &failure : nullptr) < 0) {
            const HardwareEncoderProbe probe = mayFallBack ? probeHardwareEncoder(videoCodec, /*fresh=*/true) : HardwareEncoderProbe();
            // (for ProRes, the prores_ks entry of the hardware encoder's profile, #637)
            const string fallbackShortName = (mayFallBack && !probe.opens)
                ? softwareFallbackShortName(videoCodec, (videoCodec->id == AV_CODEC_ID_PRORES) ? proresKsProfileOfHardware(videoCodec, codecOptions.get(), targetPixelFormat) : -1)
                : string();
            const AVCodec* fallback = fallbackShortName.empty() ? nullptr : avcodec_find_encoder_by_name(getCodecFromShortName(fallbackShortName));
            if (!fallback) {
                if (!failure.empty()) {
                    persistentErrorAndThrow(*this, failure);
                }
                throwSuiteStatusException(kOfxStatFailed);

                return;
            }
            // the software encoder of the same codec, with its own pixel format for the chroma subsampling, bit depth
            // and alpha of the hardware encoder's format (its AVPixFmtDescriptor, through pixelFormatCoding(),
            // pixelFormatBitDepth() and pixelFormatAlpha()), so that the movie has the coding that the Info shows and
            // that a working render would have written (e.g. nv12 gives yuv420p, High rather than High 4:2:2, for the
            // default 4:2:2 Pref.; the conversion is set up at the first frame, initConvertCtx()), a new codec context
            // on the same stream (avformat_new_stream() does not use the codec: the stream's parameters are set from
            // the context once it is open, see openCodec()), the settings shown for the hardware encoder, and no
            // Codec Options
            // (the warnings below keep the Pref. settings, and the alpha that the hardware encoder dropped)
            const AVPixelFormat hardwareTarget = targetPixelFormat;
            AVPixelFormat fallbackDroppedAlpha = AV_PIX_FMT_NONE;
            codecShortName = fallbackShortName; // (configureAndOpen() sets prores_ks's profile from it)
            getPixelFormats(avOutputFormat, fallback, FFmpeg::pixelFormatCoding(hardwareTarget), FFmpeg::pixelFormatBitDepth(hardwareTarget),
                            FFmpeg::pixelFormatAlpha(hardwareTarget), rgbBufferPixelFormat, targetPixelFormat, &fallbackDroppedAlpha, &codecShortName);
            if (fallbackDroppedAlpha != AV_PIX_FMT_NONE) {
                droppedAlphaFormat = fallbackDroppedAlpha;
            }
            avcodec_free_context(&_streamVideo.codecContext);
            _streamVideo.codecContext = avcodec_alloc_context3(fallback);
            if (!_streamVideo.codecContext) {
                persistentErrorAndThrow(*this, "could not allocate codec context");
            }
            configureVideoStream(fallback, &_streamVideo, /*settingsOf=*/videoCodec);
            AVDictionaryHolder noOptions;
            correctedSettings.clear();
            if (configureAndOpen(fallback, noOptions.ptr(), &correctedSettings, nullptr) < 0) {
                throwSuiteStatusException(kOfxStatFailed);

                return;
            }
            const string profile = isProresKs(fallback) ? string(" ") + getProfileStringFromShortName(fallbackShortName) : string();
            fallbackWarning = string(videoCodec->name) + " does not open on this computer (" + probe.error + "): encoded with "
                + fallback->name + profile + " (" + kParamSoftwareFallbackLabel + "), with the settings shown for " + videoCodec->name
                + " but without the " + kParamCodecOptionsLabel + ".";
            videoCodec = fallback;
            encoderCodecOptions.clear();
            av_dict_free(codecOptionsLeft.ptr()); // (not reported as not applied: they were not given)
        } else if (isHardwareEncoder(videoCodec)) {
            if (av_dict_count(codecOptions.get()) == 0) {
                // it opens without the Codec Options, which is what the probe tells (not marked when it opened only
                // thanks to them, e.g. require_sw=1)
                setHardwareEncoderOpens(videoCodec);
            }
        }
    }
    if (av_dict_count(codecOptionsLeft.get()) > 0) {
        unrecognizedOptions += string(kParamCodecOptionsLabel) + " not applied by the " + videoCodec->name + " encoder: " + dictToString(codecOptionsLeft.get()) + "\n";
    }
    // An encoder that writes no alpha layer without an error is only known from its first packet
    // (_checkFirstPacketAlpha), after the first image was converted: its warning says that the alpha is dropped.
    const string alphaDropped = (alpha && FFmpeg::pixelFormatAlpha(targetPixelFormat))
        ? alphaDroppedBySettings(avOutputFormat, videoCodec, codecShortName, encoderCodecOptions)
        : string();
    _writesAlpha = alpha && FFmpeg::pixelFormatAlpha(targetPixelFormat) && alphaDropped.empty();
    // shown again by endEncode(), since GenericWriterPlugin::render() clears the persistent message
    _encodeWarnings = encodeWarnings(avOutputFormat, videoCodec, pixelCoding, bitdepth, alpha, targetPixelFormat, droppedAlphaFormat,
                                     alphaDropped, &_checkFirstPacketAlpha);
    if (!fallbackWarning.empty()) {
        _encodeWarnings = fallbackWarning + (_encodeWarnings.empty() ? "" : "\n") + _encodeWarnings;
    }
    if (!correctedSettings.empty()) {
        _encodeWarnings += (_encodeWarnings.empty() ? "" : "\n") + correctedSettings;
    }
    {
        const string fieldWarnings = fieldOrderWarnings(videoCodec, targetPixelFormat);
        if (!fieldWarnings.empty()) {
            _encodeWarnings += (_encodeWarnings.empty() ? "" : "\n") + fieldWarnings;
        }
    }
    if (!_encodeWarnings.empty()) {
        setPersistentMessage(Message::eMessageWarning, "", _encodeWarnings);
    }

    // If the file exists (which means "overwrite" was checked), it is replaced
    // (https://github.com/NatronGitHub/Natron/issues/666): when the movie is complete, if it is written to a temporary
    // file (endEncode()), else now, after every check that may refuse the render (e.g. the image size, the codec and
    // its options).
    if (_tempPath.empty() && OFX::exists_utf8(filename.c_str())) {
        OFX::remove_utf8(filename.c_str());
    }
    if (!(avOutputFormat->flags & AVFMT_NOFILE)) {
        int error = avio_open(&_formatContext->pb, writeUrl.c_str(), AVIO_FLAG_WRITE);
        if (error < 0) {
            // Report the error.
            persistentErrorAndThrow(*this, string("Unable to open file: ") + avErrorString(error));
        }
    }

    std::string movflags = "write_colr";
    if (_fastStart->getValue()) {
        movflags += "+faststart";
    }

    // Muxer options (movflags: write_colr / faststart) must be passed to the muxer
    // initialization so they are actually applied; they are consumed during init.
    AVDictionaryHolder header_params;
    av_dict_set(header_params.ptr(), "movflags", movflags.c_str(), 0);

    // The user format options override the plug-in options, except that a relative movflags
    // value ("+flag" or "-flag") is appended to the plug-in movflags.
    for (const AVDictionaryEntry* e = av_dict_iterate(formatOptions.get(), nullptr); e; e = av_dict_iterate(formatOptions.get(), e)) {
        if (!strcmp(e->key, "movflags") && (e->value[0] == '+' || e->value[0] == '-')) {
            av_dict_set(header_params.ptr(), e->key, (movflags + e->value).c_str(), 0);
        } else {
            av_dict_set(header_params.ptr(), e->key, e->value, 0);
        }
    }
    const bool hasFormatOptions = av_dict_count(formatOptions.get()) > 0;

    // The 'encoder' metadata of the video stream (all citations are FFmpeg n9.1). Every muxer gets what the ffmpeg CLI
    // sets when it creates the stream: "Lavc<version> <encoder>", or "Lavc <encoder>" when the encoder or the muxer is
    // bitexact (flags or fflags +bitexact) (set_encoder_id(), fftools/ffmpeg_mux_init.c:1209-1229, called at :1513,
    // with the bitexact tests at :1506-1510, :3699-3705 and check_opt_bitexact(), :54-68). For instance, the matroska
    // muxer writes it as the ENCODER tag of the track (every stream tag but a few, mkv_check_tag_name(),
    // libavformat/matroskaenc.c:2292-2303, called at :2318).
    // The one exception: the mov, mp4 and avif muxers write it as the compressor name of the sample description
    // (find_compressor(), libavformat/movenc.c:2827-2838, called at :2938, the first 31 bytes; the other modes of
    // movenc.c, such as 3gp, ignore it), and those get the QuickTime compressor name of ProRes, DNxHD/DNxHR, and the
    // other codecs below, where it has one. Without the 'encoder' metadata, find_compressor() writes an XDCAM name for
    // MPEG-2 at 1280x720, 1440x1080 and 1920x1080 (movenc.c:2830-2832, 2839-2854), which is the QuickTime name of
    // those formats, so MPEG-2 at these sizes gets none; any other codec gets the CLI's string as its compressor name,
    // as with the CLI. The muxer writes the 'moov' atom at the end, in avformat_write_header() for a movie with
    // movflags empty_moov (movenc.c:9115-9121), or at the first fragment flush for a fragmented movie without it
    // (mov_flush_fragment(), movenc.c:6895-6937), so the metadata is set before. The mov demuxer reads the compressor
    // name back as the 'encoder' metadata of the stream (mov_parse_stsd_video(), libavformat/mov.c:2973-2981).
    // FFmpeg has no flag or option that tells which muxer writes a sample description with this name, so the muxers
    // are told by their names (isMovencMuxerNamed(), as find_compressor() tests the modes), and the XDCAM sizes are
    // those of find_compressor(): exceptions to the format-agnostic rule.
    // FFmpeg has none of the QuickTime names. The ProRes and H.264 names are
    // those that Apple's encoder writes (the AVFoundation AVAssetWriter of macOS 27, with each AVVideoCodecType).
    // The DNxHR 444 and HQX names are those of the sample files below, and the others follow them. The other names
    // are those of the QuickTime 7 codecs; they were not checked against a file of Apple's encoder.
    // The ProRes profile is that of the Codec menu entry for prores_ks, and for another ProRes encoder
    // (prores_videotoolbox) that of its "profile" option in the Codec Options, or of its pixel format for auto
    // (proresKsProfileOfHardware()). See:
    // - https://trac.ffmpeg.org/ticket/6465
    // - https://lists.ffmpeg.org/pipermail/ffmpeg-user/2015-May/026742.html
    // - https://forum.blackmagicdesign.com/viewtopic.php?f=21&t=51457#p355458
    const char* encoder = nullptr;
    if (AV_CODEC_ID_PRORES == videoCodec->id) {
        const int proresProfile = isProresKs(videoCodec) ? getProfileFromShortName(codecShortName)
                                                         : proresKsProfileOfHardware(videoCodec, codecOptions.get(), targetPixelFormat);
        switch (proresProfile) {
        case kProresProfile4444XQ:
            encoder = "Apple ProRes 4444 XQ";
            break;
        case kProresProfile4444:
            encoder = "Apple ProRes 4444";
            break;
        case kProresProfileHQ:
            encoder = "Apple ProRes 422 HQ";
            break;
        case kProresProfileSQ:
            encoder = "Apple ProRes 422";
            break;
        case kProresProfileLT:
            encoder = "Apple ProRes 422 LT";
            break;
        case kProresProfileProxy:
            encoder = "Apple ProRes 422 Proxy";
            break;
        }
    }
    if (AV_CODEC_ID_DNXHD == videoCodec->id) {
        DNxHDCodecProfileEnum dnxhdCodecProfile = dnxhdCodecProfileOption();
        switch (dnxhdCodecProfile) {
        case eDNxHDCodecProfileHR444:
        case eDNxHDCodecProfileHR444YUV:
            // http://users.mur.at/ms/attachments/dnxhr-444.mov
            encoder = "DNxHR 444";
            break;
        case eDNxHDCodecProfileHRHQX:
            // http://users.mur.at/ms/attachments/dnxhr-hqx.mov
            encoder = "DNxHR HQX";
            break;
        case eDNxHDCodecProfileHRHQ:
            encoder = "DNxHR HQ";
            break;
        case eDNxHDCodecProfileHRSQ:
            encoder = "DNxHR SQ";
            break;
        case eDNxHDCodecProfileHRLB:
            encoder = "DNxHR LB";
            break;
        case eDNxHDCodecProfile440x:
        case eDNxHDCodecProfile220x:
        case eDNxHDCodecProfile220:
        case eDNxHDCodecProfile145:
        case eDNxHDCodecProfile36:
            encoder = "DNxHD";
            break;
        }
    }
    if (AV_CODEC_ID_CINEPAK == videoCodec->id) {
        encoder = "Cinepak";
    }
    if (AV_CODEC_ID_SVQ1 == videoCodec->id) {
        encoder = "Sorenson Video";
    }
    if (AV_CODEC_ID_MJPEG == videoCodec->id) {
        encoder = "Photo - JPEG";
    }
    if (AV_CODEC_ID_JPEG2000 == videoCodec->id) {
        encoder = "JPEG 2000";
    }
    if (AV_CODEC_ID_H264 == videoCodec->id) {
        encoder = "H.264";
    }
    if (AV_CODEC_ID_PNG == videoCodec->id) {
        encoder = "PNG";
    }
    if (AV_CODEC_ID_DPX == videoCodec->id) {
        encoder = "DPX";
    }
    if (AV_CODEC_ID_TARGA == videoCodec->id) {
        encoder = "TGA";
    }
    if (AV_CODEC_ID_TIFF == videoCodec->id) {
        encoder = "TIFF";
    }
    if (AV_CODEC_ID_QTRLE == videoCodec->id) {
        encoder = "Animation";
    }
    // what the ffmpeg CLI sets: the Format Options reach the muxer only in avformat_init_output(), so their fflags are
    // evaluated here, from 0, as check_opt_bitexact() does
    bool bitexact = (_streamVideo.codecContext->flags & AV_CODEC_FLAG_BITEXACT) != 0;
    const AVDictionaryEntry* fflags = av_dict_get(header_params.get(), "fflags", nullptr, 0);
    const AVOption* fflagsOption = fflags ? av_opt_find(_formatContext, "fflags", nullptr, 0, 0) : nullptr;
    int fflagsValue = 0;
    if (fflagsOption && (av_opt_eval_flags(_formatContext, fflagsOption, fflags->value, &fflagsValue) >= 0) && (fflagsValue & AVFMT_FLAG_BITEXACT)) {
        bitexact = true;
    }
    const string encoderId = string(bitexact ? "Lavc" : LIBAVCODEC_IDENT) + " " + videoCodec->name;
    const bool quickTimeNames = isMovencMuxerNamed(avOutputFormat, { "mov", "mp4", "avif" });
    const int codedWidth = _streamVideo.codecContext->width;
    const int codedHeight = _streamVideo.codecContext->height;
    const bool xdcamName = quickTimeNames && (AV_CODEC_ID_MPEG2VIDEO == videoCodec->id)
        && (((codedWidth == 1280) && (codedHeight == 720)) || ((codedWidth == 1440) && (codedHeight == 1080)) || ((codedWidth == 1920) && (codedHeight == 1080)));
    if (!xdcamName) {
        av_dict_set(&_streamVideo.stream->metadata, "encoder", (quickTimeNames && encoder) ? encoder : encoderId.c_str(), 0);
    }

    // #255: the tmcd track that this muxer writes (see probeTimecodeTrack()), before the muxer is initialized, which
    // decides whether it writes one. If its single sample would be longer than INT_MAX ticks, the muxer would abort the
    // process at the trailer (n9.1 movenc.c:1343): it is left out (write_tmcd=0, an option of every muxer that writes
    // one, writesTimecodeTrack()). Else, if it does not run at the rate of the timecode, nor at the encoder's (a copied
    // video track timescale), the muxer writes a timecode that drifts from the frames: a warning says so. If the probe
    // fails (an allocation failure, or a muxer that refuses the movie without packets), neither is checked: the movie
    // is written as the muxer writes it.
    if (timecodeTrack) {
        const AVRational rate = _streamVideo.stream->avg_frame_rate;
        const AVRational frameDuration = _streamVideo.codecContext->time_base; // the encoder's, see clipFrameRate()
        const MuxerVideoTrack video = muxerVideoTimescale(_formatContext->oformat, _streamVideo.stream->codecpar, _streamVideo.stream->time_base, header_params.get());
        const TimecodeTrack tmcd = timecodeTrackOf(_formatContext->oformat, _streamVideo.stream->codecpar, rate, video.timescale, startTimecode.c_str(), video.strict);
        // the number of frames that the render writes, as in the frame range set at the end of beginEncode()
        const int first = clampToInt(frameAtTime(args.frameRange.min), INT_MIN + 1, INT_MAX);
        const int last = clampToInt(frameAtTime(args.frameRange.max), INT_MIN + 1, INT_MAX);
        const int64_t frames = (last >= first) ? ((int64_t)last - first) / clampToInt(args.frameStep, 1, INT_MAX) + 1 : 1;
        // a rate as %g, or as num/den where %g would not tell it from the other one
        auto rateString = [](AVRational r, AVRational other) {
            char str[64], otherStr[64];
            std::snprintf(str, sizeof(str), "%g", av_q2d(r));
            std::snprintf(otherStr, sizeof(otherStr), "%g", av_q2d(other));
            if (!std::strcmp(str, otherStr)) {
                std::snprintf(str, sizeof(str), "%d/%d", r.num, r.den);
            }
            return string(str);
        };
        if ((tmcd.timescale > 0) && !timecodeTrackFits(frames, frameDuration, tmcd.timescale)) {
            // (timecodeTrack: the muxer has the write_tmcd option, writesTimecodeTrack())
            av_dict_set(header_params.ptr(), "write_tmcd", "0", 0);
            char hours[64];
            std::snprintf(hours, sizeof(hours), "%.2f", (double)INT_MAX / tmcd.timescale / 3600.);
            _encodeWarnings += (_encodeWarnings.empty() ? "" : "\n") + string("No timecode track is written: the movie is too long for this FFmpeg's MOV/MP4 timecode track, which "
                               "cannot last more than about ") + hours + " hours at " + rateString(rate, AVRational { 0, 1 }) + " fps, and its muxer would stop the "
                               "program on a longer movie (an FFmpeg bug): render fewer frames for a timecode track.";
            setPersistentMessage(Message::eMessageWarning, "", _encodeWarnings);
        } else if (tmcd.timescale > 0) {
            const AVRational tmcdRate = { tmcd.timescale, tmcd.frameDuration };
            if ((av_cmp_q(tmcdRate, rate) != 0) && (av_cmp_q(tmcdRate, av_inv_q(frameDuration)) != 0)) {
                _encodeWarnings += (_encodeWarnings.empty() ? "" : "\n") + string("This FFmpeg's MOV/MP4 muxer writes the timecode track at ")
                                   + rateString(tmcdRate, rate) + " fps instead of " + rateString(rate, tmcdRate) + " fps (an FFmpeg bug), so players that read it show a "
                                   "timecode that drifts from the frames: use another frame rate, or write_tmcd=0 in " + kParamFormatOptionsLabel
                                   + " to write no timecode track.";
                setPersistentMessage(Message::eMessageWarning, "", _encodeWarnings);
            }
        }
    }

    // avformat_init_output may set the "encoder" metadata (libavformat/mux.c:353, init_muxer(), n9.0.2)
    // It applies the options and removes the recognized ones from header_params
    // (avformat_write_header does not initialize the muxer again).
    int error = avformat_init_output(_formatContext, header_params.ptr());
    if (error < 0) {
        // Report the error.
        persistentErrorAndThrow(*this, string("Unable to initialize output: ") + avErrorString(error) + (hasFormatOptions ? string("\nCheck the values in ") + kParamFormatOptionsLabel + "." : string()));
    }
    // Only report the user options: non-QuickTime muxers ignore the plug-in movflags.
    if (hasFormatOptions) {
        string left = dictToString(header_params.get(), formatOptions.get());
        if (!left.empty()) {
            unrecognizedOptions += string(kParamFormatOptionsLabel) + " not applied by the " + _formatContext->oformat->name + " muxer: " + left + "\n";
        }
    }

    // The mov muxer writes the 'encoder' metadata (the libavformat version) as the \251swr atom of 'udta'
    // (mov_write_udta_tag(), n8.0 libavformat/movenc.c:4926, n9.0.2 movenc.c:5093). Replace it with the name of
    // the video codec. (An empty value would not be written: mov_write_string_tag(), n8.0 movenc.c:4479, n9.0.2
    // movenc.c:4606.) avformat_init_output() sets it (init_muxer(), n9.0.2 libavformat/mux.c:353), and a fragmented
    // movie writes the atom in avformat_write_header() (movenc.c:8895-8897), so it is replaced between the two.
    AVDictionaryEntry* tag = av_dict_get(_formatContext->metadata, "encoder", nullptr, AV_DICT_IGNORE_SUFFIX);
    if (tag) {
        av_dict_set(&_formatContext->metadata, "encoder", videoCodec->name, 0);
    }

    error = avformat_write_header(_formatContext, header_params.ptr());
    if (error < 0) {
        // Report the error.
        persistentErrorAndThrow(*this, string("Unable to write file header: ") + avErrorString(error));
    }

    if (!unrecognizedOptions.empty()) {
        // Not a persistent message: GenericWriterPlugin::render() clears it after each frame.
        // This is sent during beginSequenceRender, and may pop up a dialog in interactive hosts.
        sendMessage(Message::eMessageWarning, "", unrecognizedOptions + "These options were ignored.");
    }

    // Flag that we didn't encode any frame yet
    {
        std::lock_guard<std::mutex> guard(_nextFrameToEncodeMutex);
        // the host's frame range (checked above) and step, as ints (#184): a step below 1 (0.5 for fielded renders,
        // "generally set to 1 (for full frame renders) or 0.5 (for fielded renders)",
        // kOfxImageEffectActionBeginSequenceRender in ofxImageEffect.h) gives 1, since the frames are ints
        // (clampToInt(), and not (int): with -ffinite-math-only, the check above may let a NaN through)
        _nextFrameToEncode = clampToInt(frameAtTime(args.frameRange.min), INT_MIN + 1, INT_MAX);
        _firstFrameToEncode = clampToInt(frameAtTime(args.frameRange.min), INT_MIN + 1, INT_MAX);
        _lastFrameToEncode = clampToInt(frameAtTime(args.frameRange.max), INT_MIN + 1, INT_MAX);
        _frameStep = clampToInt(args.frameStep, 1, INT_MAX);
        _nextFrameToEncodeCond.notify_all();
    }

    _isOpen = true;
    // the file that is written (encode() compares the file of each frame with it, #140); if it is not written to a
    // temporary file, now that it exists
    if (_tempPath.empty()) {
        _openPath = canonicalLocalPath(filename);
    }
    _openUrl = filename;
    _lastDts = AV_NOPTS_VALUE;
    _packetsWritten = 0;
    _error = CLEANUP;
    freeFormatOnFailure.release();
} // WriteFFmpegPlugin::beginEncode

void
WriteFFmpegPlugin::encode(const string& filename,
                          const OfxTime time,
                          const string& /*viewName*/,
                          const float* pixelData,
                          const OfxRectI& bounds,
                          const OfxPointD& /*renderScale*/,
                          const float pixelAspectRatio,
                          const int pixelDataNComps,
                          const int dstNCompsStartIndex,
                          const int dstNComps,
                          const int rowBytes)
{
    assert(dstNCompsStartIndex == 0);
    forgetShownSettingsMessage(); // (GenericWriterPlugin::render() clears the persistent message)
    // the frame number, which _nextFrameToEncode is compared with: a render out of the frame range of
    // beginSequenceRender, which a host doesn't do, fails if its frame is not an int (#184)
    if (!isEncodableFrame(frameAtTime(time))) {
        stringstream ss;
        ss.precision(17);
        ss << "The frame at time " << time << " is out of the range of frame numbers (" << (INT_MIN + 1) << " to " << INT_MAX << ")";
        setPersistentMessage(Message::eMessageError, "", ss.str());
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    const int frame = clampToInt(frameAtTime(time), INT_MIN + 1, INT_MAX); // (not (int): see beginEncode())

    /// Check that we're really encoding in sequential order
    {
        std::unique_lock<std::mutex> guard(_nextFrameToEncodeMutex); // a unique_lock: _nextFrameToEncodeCond waits on it
        // However encode() ends, wake up the threads that wait for their turn below: they check _nextFrameToEncode
        // again, which is INT_MIN if this frame failed (#288).
        ScopeExit notifyWaitingThreads([this] { _nextFrameToEncodeCond.notify_all(); });

        // A frame before the next one was already encoded, or will never be: waiting for it would never end.
        // The frame that was just encoded is rendered again (only one view gets here, see encodesSequenceViewOnly()):
        // nothing to do; any other one is an error. A host doesn't do that: Natron calls beginSequenceRender
        // before, and endSequenceRender after, each render of a Write node, which renders its frames in order.
        // No other thread waits for such a frame, so the render goes on.
        if ((_nextFrameToEncode != INT_MIN) && (frame < _nextFrameToEncode)) {
            if (frame == _nextFrameToEncode - _frameStep) {
                return;
            }
            stringstream ss;
            ss << "Frame " << displayFrame(*_outputClip, frame) << " was rendered after frame "
               << displayFrame(*_outputClip, double(_nextFrameToEncode - _frameStep))
               << ": the frames of a movie must be rendered in increasing order";
            persistentErrorAndThrow(*this, ss.str());
        }

        try {
            if ((dstNComps != 4) && (dstNComps != 3)) {
                persistentErrorAndThrow(*this, "can only write RGBA or RGB components images");
            }

            if (!_isOpen || !_formatContext) {
                persistentErrorAndThrow(*this, "file is not open");
            }
            if (!pixelData || !_streamVideo.stream) {
                persistentErrorAndThrow(*this, "no image or no video stream to encode");
            }
            // beginEncode() opened the file param at beginSequenceRender, and the frames of a movie can only go
            // to that file: the param at this frame (if it is animated, or was changed during the render) must
            // name the same file, maybe through another path (#137).
            if (!isSameOutputUrl(filename, _openUrl, _openPath, _tempPath, _tempInfix)) {
                stringstream ss;
                ss << "Trying to render " << filename << " but another active render is rendering " << _openUrl;
                persistentErrorAndThrow(*this, ss.str());
            }

            if (pixelAspectRatio != _pixelAspectRatio) {
                persistentErrorAndThrow(*this, "all images in the sequence do not have the same pixel aspect ratio");
            }

            // The frame this thread waits for may never come to encode(): GenericWriterPlugin::render() returns before
            // it if the render is aborted. Check abort() while waiting, with a predicate (C++ Core Guidelines CP.42,
            // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#rconc-wait).
            const auto myTurnOrFailed = [this, frame] { return (_nextFrameToEncode == frame) || (_nextFrameToEncode == INT_MIN); };
            while (!_nextFrameToEncodeCond.wait_for(guard, std::chrono::milliseconds(100), myTurnOrFailed)) {
                if (abort()) {
                    _nextFrameToEncode = INT_MIN;
                }
            }

            if (_nextFrameToEncode == INT_MIN) {
                // Another thread aborted
                if (abort()) {
                    setPersistentMessage(Message::eMessageError, "", "Render aborted");
                }
                throwSuiteStatusException(kOfxStatFailed);

                return;
            }
            _error = IGNORE_FINISH;

            if (_isOpen) {
                _error = CLEANUP;

                if (!_streamVideo.stream) {
                    persistentErrorAndThrow(*this, "no video stream to encode");
                }
                assert(_formatContext);
                if (!writeToFile(_formatContext, false, time, pixelData, &bounds, pixelDataNComps, dstNComps, rowBytes)) {
                    _error = SUCCESS;
                    _nextFrameToEncode = (long long)frame + _frameStep;
                    if (abort()) {
                        _nextFrameToEncode = INT_MIN;
                    }
                } else {
                    throwSuiteStatusException(kOfxStatFailed);

                    return;
                }
            }
        } catch (...) {
            // this frame will never be encoded: the threads that wait for the next ones fail (#288)
            _nextFrameToEncode = INT_MIN;
            // the exception itself, not a copy (C++ Core Guidelines E.15,
            // https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#re-exception-ref)
            throw;
        }
    } // std::unique_lock<std::mutex> guard(_nextFrameToEncodeMutex);
} // WriteFFmpegPlugin::encode

////////////////////////////////////////////////////////////////////////////////
// finish
// Complete the encoding, finalise and close the file.
// Some video codecs may have data remaining in their encoding buffers. This
// must be 'flushed' to the file.
// This method flags the 'flush' to get the remaining encoded data out of the
// encoder(s) and into the file.
// Audio is written after video so it may require more writes from the audio
// stream in order to ensure that the duration of the audio and video tracks
// are the same.
//
void
WriteFFmpegPlugin::endEncode(const EndSequenceRenderArguments& /*args*/)
{
    if (!_formatContext) {
        return;
    }

    if (_error == IGNORE_FINISH) {
        freeFormat();

        return;
    }
    // Whether all the frames were encoded: if a frame failed (in GenericWriterPlugin::render(), or in encode()'s
    // checks, which do not change _error), its error is the persistent message, and must stay.
    bool allEncoded;
    bool noneEncoded;
    {
        std::lock_guard<std::mutex> guard(_nextFrameToEncodeMutex);
        allEncoded = (_nextFrameToEncode != INT_MIN) && (_nextFrameToEncode > _lastFrameToEncode);
        noneEncoded = (_nextFrameToEncode == _firstFrameToEncode);
    }

    // Continue to write the audio/video interleave while there are still
    // frames in the video and/or audio encoder queues, without queuing any
    // new data to encode. This is ffmpeg specific.
    // writeToFile() returns 0 while it writes packets, -10 once the encoder is drained, and another negative value
    // if encoding or writing a packet failed (writeVideo() then set the persistent message, e.g. "Cannot write
    // frame: ..."): the file is still finalized and closed, but the render fails.
    int flushResult = 0;
    while (flushResult == 0) {
        flushResult = writeToFile(_formatContext, true, -1);
    }
    const bool flushFailed = (flushResult != -10);
    if (flushFailed && (_error == SUCCESS)) {
        _error = CLEANUP;
    }
#if OFX_FFMPEG_AUDIO
    // The audio is written in ~0.5s chunks only when the video stream position
    // passes a multiple of 0.5s interval. Flushing the video encoder may result
    // in less than 0.5s of video being written to the file so at this point the
    // video duration may be longer than the audio duration. This final stage
    // writes enough audio samples to the file so that the duration of both
    // audio and video are equal.
    if (_streamAudio.stream && _streamVideo.stream) {
        // add frame duration to end pts so we dont discard last audio frame
        const double videoTime = (av_stream_get_end_pts(_streamVideo.stream) + av_rescale_q(1, _streamVideo.codecContext->time_base, _streamVideo.stream->time_base)) * av_q2d(_streamVideo.stream->time_base);
        // Determine the current audio stream time.
        double audioTime = _streamAudio->pts.val * av_q2d(_streamAudio->time_base);
        if (audioTime < videoTime) {
            int ret = 0;
            double sourceDuration = audioReader_->getDuration();
            while ((audioTime < videoTime) && (audioTime < sourceDuration) && !ret) {
                ret = writeAudio(_formatContext, &_streamAudio, true);
                audioTime = av_stream_get_end_pts(_streamAudio.stream) * av_q2d(_streamAudio.stream->time_base);
            }
        }
    }
#endif

    // Finalise the movie.
    int error = av_write_trailer(_formatContext);

    // The movie replaces the file only if it is complete: every frame was encoded and written, and the trailer too
    // (and the file is closed, freeFormat()). Otherwise an existing movie of the same name is kept.
    const bool complete = !flushFailed && (error >= 0) && (_error == SUCCESS) && allEncoded && (_packetsWritten > 0);
    const string finalPath = pathToUtf8(_openPath);
    string commitError;
    const int closeError = freeFormat(complete, &commitError);

    _pts_counter = 0;

    if (flushFailed) {
        // the error of the encoder or of the muxer is the persistent message
        throwSuiteStatusException(kOfxStatFailed);
    }
    if ((error >= 0) && (_error == SUCCESS) && (closeError < 0)) {
        // The file is closed after the trailer is written, and the last data may only be written now
        // (e.g. on a network share). Not reported if writing a frame failed (_error is CLEANUP), which
        // was reported already.
        persistentErrorAndThrow(*this, string("Unable to close the file: ") + avErrorString(closeError));
    }
    if (error < 0) {
        // e.g. the moov atom of a mov/mp4 file could not be written: the file is unreadable
        persistentErrorAndThrow(*this, string("Unable to finalize the file: ") + avErrorString(error));
    }
    if (!commitError.empty()) {
        persistentErrorAndThrow(*this, "Unable to replace " + finalPath + " with the new movie: " + commitError);
    }
    // issue #129: every frame was rendered, but nothing was written to the file; or the host rendered frames, but none
    // reached encode() (_error is still CLEANUP, as beginEncode() left it), and none failed or was aborted (e.g. the
    // host rendered only views other than the one of beginSequenceRender, see encodesSequenceViewOnly()): the file has
    // no video stream. Not if nothing was rendered (e.g. the render was cancelled before its first frame), as before.
    if (((_error == SUCCESS) && allEncoded && (_packetsWritten == 0)) || (noneEncoded && sequenceRenderRan() && !sequenceRenderFailed())) {
        persistentErrorAndThrow(*this, "No frame was written to the file");
    }
    if ((closeError >= 0) && (_error == SUCCESS) && allEncoded && !_encodeWarnings.empty()) {
        // the warnings of beginEncode(), which GenericWriterPlugin::render() cleared after each frame
        setPersistentMessage(Message::eMessageWarning, "", _encodeWarnings);
    }
}

void
WriteFFmpegPlugin::updateVisibility()
{
    // The advanced params are enabled/disabled based on the codec chosen and its capabilities.
    // We also investigated setting the defaults based on the codec defaults, however all current
    // codecs defaulted the same, and as a user experience it was pretty counter intuitive.
    int index = _codec->getValue();
    const vector<string>& codecsShortNames = FFmpegSingleton::Instance().getCodecsShortNames();
    string codecShortName;

    _codecShortName->getValue(codecShortName);
    //  codecShortName may be empty if this was configured in an old version
    if (!codecShortName.empty() && ((index < 0) || ((int)codecsShortNames.size() <= index) || (codecShortName != codecsShortNames[index]))) {
        _codecShortName->setIsSecret(false); // something may be wrong. Make it visible, at least
    } else {
        _codecShortName->setIsSecret(true);
        if (0 <= index && index < (int)codecsShortNames.size()) {
            codecShortName = codecsShortNames[index];
        }
    }

    const AVCodec* codec = avcodec_find_encoder_by_name(getCodecFromShortName(codecShortName));
    const CodecParams p = codec ? GetCodecSupportedParams(codec) : CodecParams();

    _crf->setIsSecretAndDisabled(!p.crf);
    _x26xSpeed->setIsSecretAndDisabled(!p.x26xSpeed);
    _qscale->setIsSecretAndDisabled(!p.qscale);
    _bitrate->setIsSecretAndDisabled(!p.bitrate);
    _bitrateTolerance->setIsSecretAndDisabled(!p.bitrateTol);
    _quality->setIsSecretAndDisabled(!p.qrange);

    const ActiveRateControl rc = activeRateControl(p);
    if (p.qscale && !rc.qscale) {
        _qscale->setEnabled(false);
    }

    if (p.bitrate && !rc.bitrate) {
        _bitrate->setEnabled(false);
        if (p.bitrateTol) {
            _bitrateTolerance->setEnabled(false);
        }
    }
    _gopSize->setIsSecretAndDisabled(!p.interGOP);
    _bFrames->setIsSecretAndDisabled(!p.interB);

    // We use the bitrate to set the min range for bitrate tolerance.
    updateBitrateToleranceRange();

    // The DNxHD Codec Profile and Output Range, and the HAP Format, are profile menus of these codecs (#335), which
    // configureVideoStream() and beginEncode() apply by codec ID.
    const bool isdnxhd = codec && (codec->id == AV_CODEC_ID_DNXHD);
    _dnxhdCodecProfile->setIsSecretAndDisabled(!isdnxhd);
    _encodeVideoRange->setIsSecretAndDisabled(!isdnxhd);

    const bool ishap = codec && (codec->id == AV_CODEC_ID_HAP);
    _hapFormat->setIsSecretAndDisabled(!ishap);

    _softwareFallback->setIsSecretAndDisabled(!isHardwareEncoder(codec)); // (#76)

    /// Do not allow custom channel shuffling for the user, it's either RGB or RGBA
    for (int i = 0; i < 4; ++i) {
        _processChannels[i]->setIsSecretAndDisabled(true);
    }
    _outputComponents->setIsSecretAndDisabled(true);
} // WriteFFmpegPlugin::updateVisibility

////////////////////////////////////////////////////////////////////////////////
// updateBitrateToleranceRange
// Utility to update tolerance knob's slider range.
// Employed in place of chained knob_changed calls.
// Only valid for use from knob_changed.
//
void
WriteFFmpegPlugin::updateBitrateToleranceRange()
{
    // Bitrate tolerance should in theory be allowed down to target bitrate/target framerate.
    // We're not force limiting the range since the upper range is not bounded.
    double bitrate = _bitrate->getValue();
    double fps = _fps->getValue();
    // the 4 comes from the ffserver.c code
    double minRange = bitrateToleranceMin(bitrate, fps, kParamBitrateToleranceMax);

    _bitrateTolerance->setRange(minRange, kParamBitrateToleranceMax);
    _bitrateTolerance->setDisplayRange(minRange, kParamBitrateToleranceMax);
}

// The codec of the project that replaceMissingCodec() replaced (_codecReplaced), or that it replaces (the params still
// select the replacement: checkCodec() has not set them yet, #398), or an empty string.
string
WriteFFmpegPlugin::codecReplaced() const
{
    const std::optional<MissingCodecReplacement> replacement = selectedCodec().replacement;
    if (replacement) {
        return replacement->codecShortName;
    }
    std::lock_guard<std::mutex> guard(_codecReplacedMutex);

    return _codecReplaced;
}

void
WriteFFmpegPlugin::setCodecReplaced(const string& codecShortName)
{
    std::lock_guard<std::mutex> guard(_codecReplacedMutex);
    _codecReplaced = codecShortName;
}

// The Codec menu entry that the params select, without changing them, so that a render action can use it (#398):
// the entry of the codecShortName param (the menu may differ between FFmpeg builds, so the index of a saved project
// may name another entry), or rawvideo for a missing encoder that replaceMissingCodec() replaces, or else the
// entry of the Codec param. checkCodec() sets the params to it on the main thread.
WriteFFmpegPlugin::CodecSelection
WriteFFmpegPlugin::selectedCodec() const
{
    CodecSelection selection;
    const int codec = _codec->getValue();
    const vector<string>& codecsShortNames = FFmpegSingleton::Instance().getCodecsShortNames();
    string codecShortName;
    _codecShortName->getValue(codecShortName);
    const bool inMenu = (codec >= 0) && (codec < (int)codecsShortNames.size());
    // codecShortName may be empty if this was configured in an old version
    if (codecShortName.empty() || (inMenu && (codecShortName == codecsShortNames[codec]))) {
        selection.index = inMenu ? codec : -1;

        return selection;
    }
    vector<string>::const_iterator it = find(codecsShortNames.begin(), codecsShortNames.end(), codecShortName);
    if (it != codecsShortNames.end()) {
        // another entry, whose label (or index) changed
        selection.index = (int)(it - codecsShortNames.begin());

        return selection;
    }
    std::optional<MissingCodecReplacement> replacement = missingCodecReplacement(codecShortName);
    if (replacement) {
        it = find(codecsShortNames.begin(), codecsShortNames.end(), string("rawvideo"));
        if (it != codecsShortNames.end()) {
            selection.index = (int)(it - codecsShortNames.begin());
            selection.replacement = std::move(replacement);
        }
    }

    return selection;
}

// The short name of the Codec menu entry that the params select. Precondition: they select one
// (selectedCodecIndex() >= 0, e.g. after initCodec() succeeded).
const string&
WriteFFmpegPlugin::selectedCodecShortName() const
{
    const int codec = selectedCodecIndex();
    const vector<string>& codecsShortNames = FFmpegSingleton::Instance().getCodecsShortNames();
    assert((codec >= 0) && (codec < (int)codecsShortNames.size()));

    return codecsShortNames[codec];
}

// A project saved with the v308, v408, v410 or ayuv encoder, which this FFmpeg does not have (FFmpeg 9 removed them:
// n8.0 libavcodec/allcodecs.c:354-359 lists v308, v408 and v410, n9.0 does not; n8.0 has no ayuv encoder
// either): select rawvideo, with the Pref. params that give the same pixel layout
// (rawvideoPixelFormats()): in QuickTime, the mov muxer writes it with the same v308, v408 or v410 tag
// (n8.0 libavformat/movenc.c:1963-1965), which the decoders of all versions read. In the other containers, rawvideo
// writes the closest pixel format that the container has (e.g. UYVY for v308 in Matroska, BGRA for v408 in AVI).
// These encoders only took one pixel format (yuv444p, yuva444p, yuv444p10), so the Pref. params of the project had no
// effect on them. The replacement is reported as a warning in the persistent message (codecReplacedMessage(), with the
// pixel format of the current container) until the user chooses a codec. missingCodecReplacement() gives the Pref.
// params, and selectedCodec() the replacement and the index of rawvideo in the Codec menu.
void
WriteFFmpegPlugin::replaceMissingCodec(const MissingCodecReplacement& replacement,
                                       int rawvideoIndex)
{
    setCodecReplaced(replacement.codecShortName);
    _codecShortName->setValue(FFmpegSingleton::Instance().getCodecsShortNames()[rawvideoIndex]);
    _prefPixelCoding->setValue((int)replacement.pixelCoding);
    _prefBitDepth->setValue((int)replacement.bitDepth);
    _prefAlpha->setValue(replacement.alpha);
    _codec->setValue(rawvideoIndex);
    updateVisibility();
}

// The error when the params select no codec of this FFmpeg (selectedCodec().index is -1).
string
WriteFFmpegPlugin::unavailableCodecError() const
{
    string codecShortName;
    _codecShortName->getValue(codecShortName);
    if (codecShortName.empty()) {
        return "writer was configured for unavailable codec.";
    }

    return string("writer was configured for unavailable codec \"") + codecShortName + "\".";
}

// Set the Codec param (and the others that replaceMissingCodec() sets) to the entry that the params select
// (selectedCodec()), which may differ because different versions of FFmpeg support different codecs, so the choice
// menu may be different in different instances. paramSetValue is only allowed in kOfxActionInstanceChanged (ofxParam.h:
// "paramSetValue should only be called from within a ::kOfxActionInstanceChanged or interact action"): this is only
// called by the main thread actions, never by beginEncode() (#398). This is also done in beginEdit() because
// setValue() cannot be called in the plugin constructor.
void
WriteFFmpegPlugin::checkCodec()
{
    const CodecSelection selection = selectedCodec();
    if (selection.index < 0) {
        _codecShortName->setIsSecret(false);
        forgetShownSettingsMessage();
        persistentErrorAndThrow(*this, unavailableCodecError());
    }
    if (selection.replacement) {
        // the codec was replaced, see _codecReplaced (also if the Codec param is already rawvideo: the codecShortName
        // and Pref. params must be set, or the Pref. params would have no effect)
        replaceMissingCodec(*selection.replacement, selection.index);
    } else if (selection.index != _codec->getValue()) {
        _codec->setValue(selection.index);
        updateVisibility();
    } else {
        return;
    }
    // hide the codec name
    _codecShortName->setIsSecret(true);
}

// http://stackoverflow.com/questions/3418231/replace-part-of-a-string-with-another-string
static void
replaceAll(string& str, const string& from, const string& to)
{
    if (from.empty()) {
        return;
    }
    size_t start_pos = 0;
    while ((start_pos = str.find(from, start_pos)) != string::npos) {
        str.replace(start_pos, from.length(), to);
        start_pos += to.length(); // In case 'to' contains 'from', like replacing 'x' with 'yx'
    }
}

// chop "le"/"be" at the end, because we don't care about endianness,
// and remove the "p" because we do't care about the format being planar or not
static string
pix_fmt_name_canonical(const char* name)
{
    if (name == nullptr) {
        return "unknown";
    }
    string ret = name;
    std::size_t len = ret.size();
    if (len > 2 && ret[len - 1] == 'e' && (ret[len - 2] == 'b' || ret[len - 2] == 'l')) {
        ret.resize(len - 2);
    }
    std::size_t found = ret.find('p');
    if (found != string::npos) {
        if (found == ret.size() - 1) {
            ret.erase(found, 1);
        } else if ('0' <= ret[found + 1] && ret[found + 1] <= '9') { // p10 p12 ...
            ret[found] = '/';
        }
    }
    for (string::iterator it = ret.begin(); it != ret.end(); ++it) {
        // avoid using toupper and the whole locale stuff
        if (*it >= 'a' && *it <= 'z') {
            *it = (*it - 'a') + 'A';
        }
    }
    // replace BGR by RGB
    replaceAll(ret, "BGR", "RGB");
    // replace GBR by RGB
    replaceAll(ret, "GBR", "RGB");
    // replace ARGB by RGBA
    replaceAll(ret, "ARGB", "RGBA");
    // replace AYUV by YUVA
    replaceAll(ret, "AYUV", "YUVA");

    return ret;
}

// Called from changedParam(), changedClip() or syncPrivateData(), maybe during a render: it owns nothing that outlives
// the call, and must not call freeFormat(), which would free the format and codec contexts of the render (#304).
void
WriteFFmpegPlugin::updatePixelFormat()
{
    // first, check that the codec setting is OK
    checkCodec();

    const auto clearInfo = [this] {
        _infoPixelFormat->setValue("none");
        _infoBitDepth->setValue(0);
        _infoBPP->setValue(0);
    };

    const AVOutputFormat* avOutputFormat = initFormat();
    if (!avOutputFormat) {
        clearInfo();

        return;
    }

    const AVCodec* videoCodec = initCodec(avOutputFormat);
    if (!videoCodec) {
        updatePersistentMessage(); // missingEncoderError(), and the other errors
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    // Test if the container recognises the codec type.
    if (!codecCompatible(avOutputFormat, videoCodec->id)) {
        clearInfo();
        updatePersistentMessage(); // "The codec X is not supported in container Y", and the other errors
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    updatePersistentMessage(); // e.g. an invalid Start Timecode

    FFmpeg::PixelCodingEnum pixelCoding;
    int bitdepth;
    getPixelPreferences(&pixelCoding, &bitdepth);
    bool alpha = alphaEnabled();

    AVPixelFormat targetPixelFormat = AV_PIX_FMT_YUV422P;
    AVPixelFormat rgbBufferPixelFormat = AV_PIX_FMT_RGB24;
    getPixelFormats(avOutputFormat, videoCodec, pixelCoding, bitdepth, alpha, rgbBufferPixelFormat, targetPixelFormat);

    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(targetPixelFormat);
    _infoPixelFormat->setValue(desc ? pix_fmt_name_canonical(desc->name) : "unknown");
    _infoBitDepth->setValue(FFmpeg::pixelFormatBitDepth(targetPixelFormat));
    _infoBPP->setValue(FFmpeg::pixelFormatBPP(targetPixelFormat));
}

// Called from changedParam(), changedClip() or syncPrivateData(), maybe during a render: it owns nothing that outlives
// the call, and must not call freeFormat(), which would free the format and codec contexts of the render (#304).
void
WriteFFmpegPlugin::availPixelFormats()
{
    // first, check that the codec setting is OK
    checkCodec();

    const AVOutputFormat* avOutputFormat = initFormat();
    if (!avOutputFormat) {
        sendMessage(Message::eMessageError, "", "Supported pixel codings:\nnone (cannot initialize container/format)", false);

        return;
    }

    const AVCodec* videoCodec = initCodec(avOutputFormat);
    if (!videoCodec) {
        sendMessage(Message::eMessageError, "", "Supported pixel codings:\nnone (cannot initialize codec)", false);

        return;
    }

    // Test if the container recognises the codec type.
    if (!codecCompatible(avOutputFormat, videoCodec->id)) {
        sendMessage(Message::eMessageError, "", "Supported pixel codings:\nnone (" + codecNotInContainerError(videoCodec, avOutputFormat) + ")", false);

        return;
    }

    string ret("Supported pixel codings for codec ");
    ret += videoCodec->name;
    ret += " in container ";
    ret += avOutputFormat->name;
    ret += ":\n";

    const AVPixelFormat* const pixFormats = encoderPixelFormats(videoCodec, avOutputFormat);
    if (pixFormats == nullptr || *pixFormats == -1) {
        ret += "none";
    } else {
        const AVPixelFormat* currPixFormat = pixFormats;
        bool comma = false;
        while (*currPixFormat != -1) {
            if (comma) {
                ret += ", ";
            } else {
                comma = true;
            }

            const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*currPixFormat);
            ret += (desc ? pix_fmt_name_canonical(desc->name) : "unknown");
            currPixFormat++;
        }
        ret += '.';
    }

    sendMessage(Message::eMessageMessage, "", ret, false);
}

// Check that the secret codecShortName corresponds to the selected codec.
// This is also done in beginEdit() because setValue() cannot be called in the plugin constructor.
void
WriteFFmpegPlugin::beginEdit()
{
    checkCodec();
}

// The index in the Format menu of the muxer for filename, or -1 if none is in the menu (keep the Format).
// av_guess_format() guesses it from the extension, as the ffmpeg CLI does for an output file without -f
// (avformat_alloc_output_context2() at fftools/ffmpeg_mux_init.c:3335, libavformat/mux.c:114 in n9.0.2), preferring
// the muxer named as the extension. GenericWriter rejects the extensions that load() does not declare (the extensions
// of the muxers, FFmpegFile::writerExtensions()) before onOutputFileChanged(). If the muxer is not in the menu (webm),
// this is the first menu entry that is a name of the demuxer of the same name ("matroska,webm").
static int
guessFormatIndex(const string& filename)
{
    const vector<string>& formatsShortNames = FFmpegSingleton::Instance().getFormatsShortNames();
    const string suffix = extension(filename);
    const AVOutputFormat* oformat = av_guess_format(suffix.empty() ? nullptr : suffix.c_str(), filename.c_str(), nullptr);
    if (!oformat) {
        return -1;
    }
    const auto it = std::find(formatsShortNames.begin() + 1, formatsShortNames.end(), oformat->name); // entry 0 is "default"
    if (it != formatsShortNames.end()) {
        return static_cast<int>(it - formatsShortNames.begin());
    }
    const AVInputFormat* iformat = av_find_input_format(oformat->name);
    for (size_t i = 1; iformat && i < formatsShortNames.size(); ++i) {
        if (av_match_name(formatsShortNames[i].c_str(), iformat->name)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void
WriteFFmpegPlugin::onOutputFileChanged(const string& filename,
                                       bool setColorSpace)
{
    if (setColorSpace) {
#ifdef OFX_IO_USING_OCIO
        // Unless otherwise specified, video files are assumed to be rec709.
        const string rec709 = _ocio->colorspaceNameInConfig("Rec709");
        if (_ocio->hasColorspace(rec709.c_str())) {
            _ocio->setOutputColorspace(rec709.c_str());
        }
#endif
    }
    // Switch the Format menu to the muxer of the new filename
    const int formatIndex = guessFormatIndex(filename);
    if (formatIndex >= 0) {
        _format->setValue(formatIndex);
        const AVOutputFormat* fmt = av_guess_format(FFmpegSingleton::Instance().getFormatsShortNames()[formatIndex].c_str(), nullptr, nullptr);
        const vector<AVCodecID>& codecs = FFmpegSingleton::Instance().getCodecsIds();
        // is the current codec compatible with this format ? (a value out of the menu is not)
        const int codec = _codec->getValue();
        if ( (codec < 0) || ( codec >= static_cast<int>( codecs.size() ) ) || !codecCompatible(fmt, codecs[codec]) ) {
            // set the default codec for this format, or the first compatible codec
            enum AVCodecID default_video_codec = fmt->video_codec;
            bool codecSet = false;
            int compatible_codec = -1;
            for (size_t c = 0; !codecSet && c < codecs.size(); ++c) {
                if (codecs[c] == default_video_codec) {
                    _codec->setValue(c);
                    // exit loop
                    codecSet = true;
                } else if ((compatible_codec == -1) && codecCompatible(fmt, codecs[c])) {
                    compatible_codec = c;
                }
            }
            // if the default codec was not available, use the first compatible codec
            if (!codecSet && (compatible_codec != -1)) {
                _codec->setValue(compatible_codec);
            }
        }
    }
    // also check that the codec setting is OK
    checkCodec();
    updateVisibility();
} // WriteFFmpegPlugin::onOutputFileChanged

// #868: if false, GenericWriter doesn't divide the colors by the alpha (called by the renders, after beginEncode())
bool
WriteFFmpegPlugin::supportsAlpha(const std::string&) const
{
    return _writesAlpha;
}

static string
ffmpeg_versions()
{
    std::ostringstream oss;
    oss << "FFmpeg ";
    oss << " versions (compiled with / running with):" << std::endl;
    oss << "libavformat ";
    oss << LIBAVFORMAT_VERSION_MAJOR << '.' << LIBAVFORMAT_VERSION_MINOR << '.' << LIBAVFORMAT_VERSION_MICRO << " / ";
    oss << (avformat_version() >> 16) << '.' << (avformat_version() >> 8 & 0xff) << '.' << (avformat_version() & 0xff) << std::endl;
    // oss << "libavdevice ";
    // oss << LIBAVDEVICE_VERSION_MAJOR << '.' << LIBAVDEVICE_VERSION_MINOR << '.' << LIBAVDEVICE_VERSION_MICRO
    //     << " / ";
    // oss << avdevice_version() >> 16 << '.' << avdevice_version() >> 8 & 0xff << '.' << avdevice_version() & 0xff
    //     << std::endl;
    oss << "libavcodec ";
    oss << LIBAVCODEC_VERSION_MAJOR << '.' << LIBAVCODEC_VERSION_MINOR << '.' << LIBAVCODEC_VERSION_MICRO << " / ";
    oss << (avcodec_version() >> 16) << '.' << (avcodec_version() >> 8 & 0xff) << '.' << (avcodec_version() & 0xff) << std::endl;
    oss << "libavutil ";
    oss << LIBAVUTIL_VERSION_MAJOR << '.' << LIBAVUTIL_VERSION_MINOR << '.' << LIBAVUTIL_VERSION_MICRO << " / ";
    oss << (avutil_version() >> 16) << '.' << (avutil_version() >> 8 & 0xff) << '.' << (avutil_version() & 0xff) << std::endl;
    oss << "libswscale ";
    oss << LIBSWSCALE_VERSION_MAJOR << '.' << LIBSWSCALE_VERSION_MINOR << '.' << LIBSWSCALE_VERSION_MICRO << " / ";
    oss << (swscale_version() >> 16) << '.' << (swscale_version() >> 8 & 0xff) << '.' << (swscale_version() & 0xff) << std::endl;

    return oss.str();
}

void
WriteFFmpegPlugin::changedParam(const InstanceChangedArgs& args,
                                const string& paramName)
{
    if (paramName == kParamLibraryInfo) {
        sendMessage(Message::eMessageMessage, "", ffmpeg_versions());
    } else if (paramName == kParamHardwareEncoders) {
        // (#76: a deliberate action, so the devices are opened here, on the main thread; the warning of the selected
        // encoder is updated below)
        sendMessage(Message::eMessageMessage, "", hardwareEncodersReport());
    } else if (paramName == kParamCodec) {
        // update the secret parameter
        int codec = _codec->getValue();
        const vector<string>& codecsShortNames = FFmpegSingleton::Instance().getCodecsShortNames();
        // (a value out of the menu keeps the codecShortName, which may select a codec, see selectedCodec())
        if ( (codec >= 0) && ( codec < static_cast<int>( codecsShortNames.size() ) ) ) {
            _codecShortName->setValue(codecsShortNames[codec]);
        }
        if (args.reason == eChangeUserEdit) {
            // the user chose a codec: the replacement of a missing codec (checkCodec()) is no longer reported
            setCodecReplaced(string());
        }
        updateVisibility();
        updatePixelFormat(); // also reports a codec that the container does not support
    } else if (paramName == kParamFormat) {
        updatePixelFormat(); // also reports a codec that the container does not support
    } else if ((paramName == kParamFPS) || (paramName == kParamBitrate)) {
        if ((paramName == kParamFPS) && (args.reason == eChangeUserEdit)) {
            _fpsSet->setValue(true); // (#548)
        }
        updateBitrateToleranceRange();
    } else if (paramName == kParamStartTimecode) {
        // checked below
    } else if ((paramName == kParamResetFPS) && (args.reason == eChangeUserEdit)) {
        double fps = _inputClip->getFrameRate();
        _fps->setValue(fps);
        _fpsSet->setValue(true); // (#548)
        updateBitrateToleranceRange();
    } else if ((paramName == kParamQuality) && (args.reason == eChangeUserEdit)) {
        int qMin, qMax;
        _quality->getValue(qMin, qMax);
        if (qMax >= 0 && qMin >= 0 && qMax < qMin) {
            // reorder
            _quality->setValue(qMax, qMin);
        }
    } else if (paramName == kParamDNxHDCodecProfile || paramName == kParamPrefPixelCoding || paramName == kParamPrefBitDepth || paramName == kParamPrefAlpha || paramName == kParamHapFormat) {
        updatePixelFormat();
    } else if (paramName == kParamPrefShow) {
        availPixelFormats();
    } else {
        forgetShownSettingsMessage(); // (it clears the persistent message, and may set it)
        GenericWriterPlugin::changedParam(args, paramName);
    }

    if (args.reason == eChangeUserEdit && (paramName == kParamCodecShortName || paramName == kParamCRF || paramName == kParamX26xSpeed || paramName == kParamQScale || paramName == kParamBitrate || paramName == kParamBitrateTolerance || paramName == kParamQuality || paramName == kParamGopSize || paramName == kParamBFrames || paramName == kParamWriteNCLC || paramName == kParamDNxHDCodecProfile || paramName == kParamHapFormat)) {
        // for example, bitrate must be enabled when CRF goes to None or QScale goes to -1 (the Codec branch above
        // already called it)
        updateVisibility();
    }
    // also check that the codec setting is OK
    checkCodec();

    // Report the errors in the settings (e.g. an invalid Start Timecode) right away, rather than only
    // when rendering. Any param may change them (e.g. the FPS, the Format, the Codec, or write_tmcd
    // in the Format Options), and the branches above may have cleared or replaced the message
    // (GenericWriterPlugin::changedParam() clears it).
    updatePersistentMessage();
}

// GenericWriterPlugin::changedClip() first (#548: it was skipped from d5bd9598, 2017): clearPersistentMessage(), which
// Nuke needs to render again after an error, the plane menus, Input Premult (unless the user set it, #457), the FPS
// (setOutputFrameRate()) and the refresh from Output Components. The base cleared the persistent message for any clip
// (Natron 3 also sends the Output clip's changes), so the settings message is shown again.
void
WriteFFmpegPlugin::changedClip(const InstanceChangedArgs& args,
                               const string& clipName)
{
    GenericWriterPlugin::changedClip(args, clipName);
    forgetShownSettingsMessage(); // (the base cleared the persistent message, see _shownSettingsMessage)
    if (clipName == kOfxImageEffectSimpleSourceClipName) {
        updatePixelFormat(); // alphaEnabled() checks the source clip; it updates the persistent message
    } else {
        updatePersistentMessage();
    }
}

// #548: GenericWriterPlugin::changedClip() calls it when the user connects or disconnects the input (eChangeUserEdit):
// a new instance follows the input's frame rate, also when it is reconnected to another input in the same session
// (_fpsFromInput), until the user sets the FPS (fpsSet); a disconnection, or a host's frame rate of 0, changes nothing.
// A loaded project keeps its saved FPS. Natron 2.6 restores the inputs of a loaded project with kOfxChangePluginEdited
// (OfxEffectInstance::onInputsRestoredAfterProjectLoad()), which doesn't get here; another host may connect them with
// a user edit (#457, #521). The FPS is then kept if the user set it (fpsSet, saved with the project), or if it is not
// the default: a project saved before fpsSet, or one whose FPS came from its input, saved it (a host saves the values
// that differ from the defaults). A project saved with the default FPS, from an input at another frame rate, can't be
// told from a new instance there: it follows the input.
void
WriteFFmpegPlugin::setOutputFrameRate(double fps)
{
    if (!(fps > 0.) || !_inputClip->isConnected() || _fpsSet->getValue() ||
        (!_fpsFromInput && (_fps->getValue() != kParamFPSDefault))) {
        return;
    }
    _fps->setValue(fps);
    _fpsFromInput = true;
}

// Returns the error of avio_close() (e.g. when the last data could not be written to a network
// share), or 0.
// A temporary file that the movie was written to (beginEncode()) is renamed to the file if commitOutput (the movie is
// complete) and it was closed without an error (if the rename fails, the movie is kept under its temporary name, and
// commitError gets the reason and that name); otherwise it is removed, e.g. after a failed or aborted render, or when
// the instance is destroyed during a render.
int
WriteFFmpegPlugin::freeFormat(bool commitOutput,
                              string* commitError)
{
    int closeError = 0;
    if (_streamVideo.stream) {
        avcodec_free_context(&_streamVideo.codecContext);
        _streamVideo.codecContext = nullptr;
        _streamVideo.stream = nullptr;
        // free(_streamVideo);
        // _streamVideo = nullptr;
    }
#if OFX_FFMPEG_AUDIO
    if (_streamAudio.stream) {
        avcodec_free_context(&_streamAudio.codecContext);
        _streamAudio.codecContext = nullptr;
        _streamAudio.stream = nullptr;
        // free(_streamAudio);
        // _streamAudio = nullptr;
    }
#endif
    if (_formatContext) {
        if (!(_formatContext->oformat->flags & AVFMT_NOFILE)) {
            closeError = avio_close(_formatContext->pb);
        }
        avformat_free_context(_formatContext); // also cleans up the allocation by avformat_new_stream()
        _formatContext = nullptr;
    }
    if (!_tempPath.empty()) {
        // a complete movie that can not be renamed is kept under its temporary name, which the error gives
        bool keep = false;
        if (commitOutput && (closeError >= 0)) {
            const string error = renameReplacingUtf8(pathToUtf8(_tempPath), pathToUtf8(_openPath));
            keep = true;
            if (!error.empty() && commitError) {
                *commitError = error + ". The new movie is " + pathToUtf8(_tempPath);
            }
        }
        if (!keep) {
            std::error_code ec;
            std::filesystem::remove(_tempPath, ec); // (no error if it does not exist)
        }
        _tempPath.clear();
        _tempInfix.clear();
    }
    _openPath.clear();
    _openUrl.clear();
    if (_convertCtx) {
        sws_freeContext(_convertCtx);
        _convertCtx = nullptr;
    }
    _rgb16White = FFmpeg::kWhite16;
    {
        std::lock_guard<std::mutex> guard(_nextFrameToEncodeMutex);
        _nextFrameToEncode = INT_MIN;
        _firstFrameToEncode = 1;
        _lastFrameToEncode = 1;
        _frameStep = 1;
        _nextFrameToEncodeCond.notify_all();
    }
    _isOpen = false;

    return closeError;
}

mDeclareWriterPluginFactory(WriteFFmpegPluginFactory, {}, true);

void
WriteFFmpegPluginFactory::load()
{
    requireSupportedFFmpegRuntime(kPluginIdentifier);
    _extensions = FFmpegFile::writerExtensions();
} // WriteFFmpegPluginFactory::load

/** @brief The basic describe function, passed a plugin descriptor */
void
WriteFFmpegPluginFactory::describe(ImageEffectDescriptor& desc)
{
    GenericWriterDescribe(desc, eRenderFullySafe, _extensions, kPluginEvaluation, false, false);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginDescription(kPluginDescription);

    /// This plug-in only supports sequential render
    desc.setSequentialRender(eSequentialRenderYes);
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
WriteFFmpegPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                            ContextEnum context)
{
    // make some pages and to things in
    PageParamDescriptor* page = GenericWriterDescribeInContextBegin(desc, context,
                                                                    kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha,
                                                                    "scene_linear", "rec709", false);

    /// If the host doesn't support sequential render, fail.
    int hostSequentialRender = getImageEffectHostDescription()->sequentialRender;

    if (hostSequentialRender == 0) {
        // throwSuiteStatusException(kOfxStatErrMissingHostFeature);
    }

    ///////////Output format
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamFormat);
        const vector<string>& formatsV = FFmpegSingleton::Instance().getFormatsLongNames();
        const vector<string>& formatsVs = FFmpegSingleton::Instance().getFormatsShortNames();
        const vector<vector<size_t>>& formatsCodecs = FFmpegSingleton::Instance().getFormatsCodecs();
        const vector<string>& codecsV = FFmpegSingleton::Instance().getCodecsShortNames();
        param->setLabel(kParamFormatLabel);
        param->setHint(kParamFormatHint);
        for (unsigned int i = 0; i < formatsV.size(); ++i) {
            if (formatsCodecs[i].empty()) {
                param->appendOption(formatsV[i], "", formatsVs[i]);
            } else {
                string hint = "Compatible with ";
                for (unsigned int j = 0; j < formatsCodecs[i].size(); ++j) {
                    if (j != 0) {
                        hint.append(", ");
                    }
                    hint.append(codecsV[formatsCodecs[i][j]]);
                }
                hint.append(".");
                param->appendOption(formatsV[i], hint, formatsVs[i]);
            }
        }
        param->setAnimates(false);
        param->setDefault(0);
        if (page) {
            page->addChild(*param);
        }
    }

    ///////////Codec
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamCodec);
        param->setLabel(kParamCodecName);
        param->setHint(kParamCodecHint);
        const vector<string>& codecsV = FFmpegSingleton::Instance().getCodecsKnobLabels(); // getCodecsLongNames();
        const vector<string>& codecsVs = FFmpegSingleton::Instance().getCodecsShortNames();
        const vector<vector<size_t>>& codecsFormats = FFmpegSingleton::Instance().getCodecsFormats();
        const vector<string>& formatsV = FFmpegSingleton::Instance().getFormatsShortNames();
        for (unsigned int i = 0; i < codecsV.size(); ++i) {
            // a project stores the option ID (codecsVs[i]: the encoder name, or a ProRes profile entry's name such as
            // prores_ksapch), never the hint (#660)
            const string hardwareHint = hardwareEncoderHint(avcodec_find_encoder_by_name(codecsVs[i].c_str()));
            if (codecsFormats[i].empty()) {
                param->appendOption(codecsV[i], hardwareHint, codecsVs[i]);
            } else {
                string hint = hardwareHint.empty() ? string("Compatible with ") : hardwareHint + " Compatible with ";
                for (unsigned int j = 0; j < codecsFormats[i].size(); ++j) {
                    if (j != 0) {
                        hint.append(", ");
                    }
                    hint.append(formatsV[codecsFormats[i][j]]);
                }
                hint.append(".");
                param->appendOption(codecsV[i], hint, codecsVs[i]);
            }
        }
        param->setAnimates(false);
        param->setDefault(0);
        if (page) {
            page->addChild(*param);
        }
    }

    // codecShortName: a secret parameter that holds the real codec name
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamCodecShortName);
        param->setLabel(kParamCodecShortNameLabel);
        param->setHint(kParamCodecShortNameHint);
        param->setAnimates(false);
        param->setEnabled(false); // non-editable
        if (page) {
            page->addChild(*param);
        }
    }

    ///////////FPS
    {
        DoubleParamDescriptor* param = desc.defineDoubleParam(kParamFPS);
        param->setLabel(kParamFPSLabel);
        param->setHint(kParamFPSHint);
        param->setRange(0., INT_MAX);
        param->setDisplayRange(0., 120.);
        param->setDefault(kParamFPSDefault); // set from the input FPS when it is connected (setOutputFrameRate())
        param->setAnimates(false);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamResetFPS);
        param->setLabel(kParamResetFPSLabel);
        param->setHint(kParamResetFPSHint);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ofxsPremultDescribeParamChanged(desc, kParamFPSSet, page);
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamFieldOrder);
        param->setLabel(kParamFieldOrderLabel);
        param->setHint(kParamFieldOrderHint);
        assert(param->getNOptions() == (int)eFieldOrderProgressive);
        param->appendOption(kParamFieldOrderOptionProgressive);
        assert(param->getNOptions() == (int)eFieldOrderTFF);
        param->appendOption(kParamFieldOrderOptionTFF);
        assert(param->getNOptions() == (int)eFieldOrderBFF);
        param->appendOption(kParamFieldOrderOptionBFF);
        param->setDefault((int)eFieldOrderProgressive); // what WriteFFmpeg 1.3 wrote
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamPrefPixelCoding);
        param->setLabelAndHint(kParamPrefPixelCodingLabel);
        assert(param->getNOptions() == (int)ePrefPixelCodingYUV420);
        param->appendOption(kParamPrefPixelCodingOptionYUV420);
        assert(param->getNOptions() == (int)ePrefPixelCodingYUV422);
        param->appendOption(kParamPrefPixelCodingOptionYUV422);
        assert(param->getNOptions() == (int)ePrefPixelCodingYUV444);
        param->appendOption(kParamPrefPixelCodingOptionYUV444);
        assert(param->getNOptions() == (int)ePrefPixelCodingRGB);
        param->appendOption(kParamPrefPixelCodingOptionRGB);
        assert(param->getNOptions() == (int)ePrefPixelCodingXYZ);
        param->appendOption(kParamPrefPixelCodingOptionXYZ);

        param->setAnimates(false);
        param->setDefault((int)ePrefPixelCodingYUV422);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamPrefBitDepth);
        param->setLabelAndHint(kParamPrefBitDepthLabel);
        assert(param->getNOptions() == (int)ePrefBitDepth8);
        param->appendOption("8", "", "8");
        assert(param->getNOptions() == (int)ePrefBitDepth10);
        param->appendOption("10", "", "10");
        assert(param->getNOptions() == (int)ePrefBitDepth12);
        param->appendOption("12", "", "12");
        assert(param->getNOptions() == (int)ePrefBitDepth16);
        param->appendOption("16", "", "16");
        param->setAnimates(false);
        param->setDefault((int)ePrefBitDepth8);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamPrefAlpha);
        param->setLabelAndHint(kParamPrefAlphaLabel);
        param->setAnimates(false);
        param->setDefault(false);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamPrefShow);
        param->setLabelAndHint(kParamPrefShowLabel);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamDNxHDCodecProfile);
        param->setLabel(kParamDNxHDCodecProfileLabel);
        param->setHint(kParamDNxHDCodecProfileHint);
        // DNxHR
        assert(param->getNOptions() == (int)eDNxHDCodecProfileHR444);
        param->appendOption(kParamDNxHDCodecProfileOptionHR444);
        assert(param->getNOptions() == (int)eDNxHDCodecProfileHRHQX);
        param->appendOption(kParamDNxHDCodecProfileOptionHRHQX);
        assert(param->getNOptions() == (int)eDNxHDCodecProfileHRHQ);
        param->appendOption(kParamDNxHDCodecProfileOptionHRHQ);
        assert(param->getNOptions() == (int)eDNxHDCodecProfileHRSQ);
        param->appendOption(kParamDNxHDCodecProfileOptionHRSQ);
        assert(param->getNOptions() == (int)eDNxHDCodecProfileHRLB);
        param->appendOption(kParamDNxHDCodecProfileOptionHRLB);
        // DNxHD
        assert(param->getNOptions() == (int)eDNxHDCodecProfile440x);
        param->appendOption(kParamDNxHDCodecProfileOption440x);
        assert(param->getNOptions() == (int)eDNxHDCodecProfile220x);
        param->appendOption(kParamDNxHDCodecProfileOption220x);
        assert(param->getNOptions() == (int)eDNxHDCodecProfile220);
        param->appendOption(kParamDNxHDCodecProfileOption220);
        assert(param->getNOptions() == (int)eDNxHDCodecProfile145);
        param->appendOption(kParamDNxHDCodecProfileOption145);
        assert(param->getNOptions() == (int)eDNxHDCodecProfile36);
        param->appendOption(kParamDNxHDCodecProfileOption36);
        assert(param->getNOptions() == (int)eDNxHDCodecProfileHR444YUV);
        param->appendOption(kParamDNxHDCodecProfileOptionHR444YUV);

        param->setAnimates(false);
        param->setDefault(0);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamHapFormat);
        param->setLabelAndHint(kParamHapFormatLabel);
        // Hap
        assert(param->getNOptions() == (int)eHapFormatHap);
        param->appendOption(kParamHapFormatOptionHap);
        assert(param->getNOptions() == (int)eHapFormatHapAlpha);
        param->appendOption(kParamHapFormatOptionHapAlpha);
        assert(param->getNOptions() == (int)eHapFormatHapQ);
        param->appendOption(kParamHapFormatOptionHapQ);

        param->setAnimates(false);
        param->setDefault(0);
        if (page) {
            page->addChild(*param);
        }
    }

    {
        StringParamDescriptor* param = desc.defineStringParam(kParamInfoPixelFormat);
        param->setLabelAndHint(kParamInfoPixelFormatLabel);
        param->setAnimates(false);
        param->setEnabled(false);
        param->setEvaluateOnChange(false);
        param->setIsPersistent(false);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamInfoBitDepth);
        param->setLabelAndHint(kParamInfoBitDepthLabel);
        param->setRange(0, INT_MAX); // Resolve requires range and display range or values are clamped to (0,0)
        param->setDisplayRange(0, INT_MAX); // an info field: no slider in Natron (as before)
        param->setAnimates(false);
        param->setEnabled(false);
        param->setEvaluateOnChange(false);
        param->setIsPersistent(false);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        IntParamDescriptor* param = desc.defineIntParam(kParamInfoBPP);
        param->setLabelAndHint(kParamInfoBPPLabel);
        param->setRange(0, INT_MAX); // Resolve requires range and display range or values are clamped to (0,0)
        param->setDisplayRange(0, INT_MAX); // an info field: no slider in Natron (as before)
        param->setAnimates(false);
        param->setEnabled(false);
        param->setEvaluateOnChange(false);
        param->setIsPersistent(false);
        // param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }

    ///////////Fast Start
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamFastStart);
        param->setLabel(kParamFastStartLabel);
        param->setHint(kParamFastStartHint);
        param->setDefault(false);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }

    ///////////Start Timecode
    // Defined after the existing parameters of the main page, so that they keep their order.
    {
        StringParamDescriptor* param = desc.defineStringParam(kParamStartTimecode);
        param->setLabel(kParamStartTimecodeLabel);
        param->setHint(kParamStartTimecodeHint);
        param->setDefault("");
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        // (#76: on by default, since no project of an older version uses a hardware encoder)
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamSoftwareFallback);
        param->setLabel(kParamSoftwareFallbackLabel);
        param->setHint(kParamSoftwareFallbackHint);
        param->setDefault(true);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }

    /////////// Advanced group
    {
        GroupParamDescriptor* group = desc.defineGroupParam(kParamAdvanced);
        group->setLabel(kParamAdvancedLabel);
        group->setOpen(false);
        if (page) {
            page->addChild(*group);
        }

        {
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamDNxHDEncodeVideoRange);
            param->setLabel(kParamDNxHDEncodeVideoRangeLabel);
            param->setHint(kParamDNxHDEncodeVideoRangeHint);
            param->appendOption(kParamDNxHDEncodeVideoRangeOptionFull);
            param->appendOption(kParamDNxHDEncodeVideoRangeOptionVideo);
            param->setAnimates(false);
            param->setDefault(1);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        {
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamCRF);
            param->setLabel(kParamCRFLabel);
            param->setHint(kParamCRFHint);
            assert(param->getNOptions() == eCRFNone);
            param->appendOption(kParamCRFOptionNone);
            assert(param->getNOptions() == eCRFLossless);
            param->appendOption(kParamCRFOptionLossless);
            assert(param->getNOptions() == eCRFPercLossless);
            param->appendOption(kParamCRFOptionPercLossless);
            assert(param->getNOptions() == eCRFHigh);
            param->appendOption(kParamCRFOptionHigh);
            assert(param->getNOptions() == eCRFMedium);
            param->appendOption(kParamCRFOptionMedium);
            assert(param->getNOptions() == eCRFLow);
            param->appendOption(kParamCRFOptionLow);
            assert(param->getNOptions() == eCRFVeryLow);
            param->appendOption(kParamCRFOptionVeryLow);

            param->setAnimates(false);
            param->setDefault((int)eCRFMedium);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        {
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamX26xSpeed);
            param->setLabel(kParamX26xSpeedLabel);
            param->setHint(kParamX26xSpeedHint);
            assert(param->getNOptions() == eX26xSpeedUltrafast);
            param->appendOption(kParamX26xSpeedOptionUltrafast);
            assert(param->getNOptions() == eX26xSpeedVeryfast);
            param->appendOption(kParamX26xSpeedOptionVeryfast);
            assert(param->getNOptions() == eX26xSpeedFaster);
            param->appendOption(kParamX26xSpeedOptionFaster);
            assert(param->getNOptions() == eX26xSpeedFast);
            param->appendOption(kParamX26xSpeedOptionFast);
            assert(param->getNOptions() == eX26xSpeedMedium);
            param->appendOption(kParamX26xSpeedOptionMedium);
            assert(param->getNOptions() == eX26xSpeedSlow);
            param->appendOption(kParamX26xSpeedOptionSlow);
            assert(param->getNOptions() == eX26xSpeedSlower);
            param->appendOption(kParamX26xSpeedOptionSlower);
            assert(param->getNOptions() == eX26xSpeedVeryslow);
            param->appendOption(kParamX26xSpeedOptionVerySlow);

            param->setAnimates(false);
            param->setDefault((int)eX26xSpeedMedium);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        // QScale
        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamQScale);
            param->setLabel(kParamQScaleLabel);
            param->setHint(kParamQScaleHint);
            param->setAnimates(false);
            param->setRange(-1, 100);
            param->setDefault(-1);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        ////////////Quality
        {
            Int2DParamDescriptor* param = desc.defineInt2DParam(kParamQuality);
            param->setLabel(kParamQualityLabel);
            param->setHint(kParamQualityHint);
            param->setRange(-1, -1, 100, 100);
            param->setDefault(-1, -1); // was (2,32), but (0,69) is the x264 default
            param->setDimensionLabels("min", "max");
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        ///////////bit-rate
        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamBitrate);
            param->setLabel(kParamBitrateLabel);
            param->setHint(kParamBitrateHint);
            param->setRange(0, DBL_MAX);
            param->setDisplayRange(0, kParamBitrateMax);
            param->setDefault(kParamBitrateDefault);
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        ///////////bit-rate tolerance
        {
            DoubleParamDescriptor* param = desc.defineDoubleParam(kParamBitrateTolerance);
            param->setLabel(kParamBitrateToleranceLabel);
            param->setHint(kParamBitrateToleranceHint);
            param->setRange(0, kParamBitrateToleranceMax);
            param->setDefault(0);
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        ///////////Gop size
        {
            IntParamDescriptor* param = desc.defineIntParam(kParamGopSize);
            param->setLabel(kParamGopSizeLabel);
            param->setHint(kParamGopSizeHint);
            param->setRange(-1, 30);
            param->setDisplayRange(-1, 30); // Resolve requires range and display range or values are clamped to (0,0)
            param->setDefault(-1);
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

        ////////////B Frames
        {
            // @deprecated there is no libavcodec-wide limit on the number of B-frames
            // left for backward compatibility.
            IntParamDescriptor* param = desc.defineIntParam(kParamBFrames);
            param->setLabel(kParamBFramesLabel);
            param->setHint(kParamBFramesHint);
            // #define FF_MAX_B_FRAMES 16
            // @deprecated there is no libavcodec-wide limit on the number of B-frames
            param->setRange(-1, 16);
            param->setDisplayRange(-1, 16); // Resolve requires range and display range or values are clamped to (0,0)
            param->setDefault(-1); // default is -1, see x264_defaults in libavcodec/libx264.c
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }
        ///////////Write NCLC
        {
            BooleanParamDescriptor* param = desc.defineBooleanParam(kParamWriteNCLC);
            param->setLabel(kParamWriteNCLCLabel);
            param->setHint(kParamWriteNCLCHint);
            param->setDefault(true);
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }

#if OFX_FFMPEG_MBDECISION
        ////////////Macro block decision
        {
            ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamMBDecision);
            param->setLabel("Macro block decision mode");
            assert(param->getNOptions() == FF_MB_DECISION_SIMPLE);
            param->appendOption("FF_MB_DECISION_SIMPLE", "", "simple");
            assert(param->getNOptions() == FF_MB_DECISION_BITS);
            param->appendOption("FF_MB_DECISION_BITS", "", "bits");
            assert(param->getNOptions() == FF_MB_DECISION_RD);
            param->appendOption("FF_MB_DECISION_RD", "", "rd");
            param->setDefault(0);
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }
#endif
        ///////////Codec Options
        {
            StringParamDescriptor* param = desc.defineStringParam(kParamCodecOptions);
            param->setLabel(kParamCodecOptionsLabel);
            param->setHint(kParamCodecOptionsHint);
            param->setStringType(eStringTypeSingleLine);
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }
        ///////////Format Options
        {
            StringParamDescriptor* param = desc.defineStringParam(kParamFormatOptions);
            param->setLabel(kParamFormatOptionsLabel);
            param->setHint(kParamFormatOptionsHint);
            param->setStringType(eStringTypeSingleLine);
            param->setAnimates(false);
            param->setParent(*group);
            if (page) {
                page->addChild(*param);
            }
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamLibraryInfo);
        param->setLabelAndHint(kParamLibraryInfoLabel);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamHardwareEncoders);
        param->setLabel(kParamHardwareEncodersLabel);
        param->setHint(kParamHardwareEncodersHint);
        if (page) {
            page->addChild(*param);
        }
    }

    GenericWriterDescribeInContextEnd(desc, context, page);
} // WriteFFmpegPluginFactory::describeInContext

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
WriteFFmpegPluginFactory::createInstance(OfxImageEffectHandle handle,
                                         ContextEnum /*context*/)
{
    WriteFFmpegPlugin* ret = new WriteFFmpegPlugin(handle, _extensions);

    ret->restoreStateFromParams();

    return ret;
}

static WriteFFmpegPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
