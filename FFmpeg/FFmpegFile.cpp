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
 * OFX ffmpeg Reader plugin.
 * Reads a video input file using the libav library.
 * Synced with mov64Reader 11.1v3
 */
//#define TRACE_DECODE_PROCESS 1

#if (defined(_STDINT_H) || defined(_STDINT_H_) || defined(_MSC_STDINT_H_)) && !defined(UINT64_C)
#warning "__STDC_CONSTANT_MACROS has to be defined before including <stdint.h>, this file will probably not compile."
#endif
#ifndef __STDC_CONSTANT_MACROS
#define __STDC_CONSTANT_MACROS // ...or stdint.h wont' define UINT64_C, needed by libavutil
#endif
#include "FFmpegFile.h"
#include "PixelFormat.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>

extern "C" {
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>
#include <libavutil/timecode.h>
}

#include <ofxsImageEffect.h>
#include <ofxsMacros.h>

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32) || defined(WIN64)
#define strncasecmp _strnicmp
#define strcasecmp _stricmp // strcasecmp is POSIX: not declared by MinGW without -U__STRICT_ANSI__ under a strict -std
#endif

using namespace OFX;

using std::string;

#define CHECK(x)                     \
    {                                \
        int error = x;               \
        if (error < 0) {             \
            setInternalError(error); \
            return;                  \
        }                            \
    }

//#define TRACE_FILE_OPEN 1

static_assert(ffmpegIsRelease80("8.0") && ffmpegIsRelease80("n8.0") && ffmpegIsRelease80("8.0-1ubuntu1")
                  && ffmpegIsRelease80("n8.0-12-g0123456") && !ffmpegIsRelease80("8.0.1") && !ffmpegIsRelease80("n8.0.1")
                  && !ffmpegIsRelease80("8.0.1-3ubuntu2") && !ffmpegIsRelease80("8.1") && !ffmpegIsRelease80("9.0.2")
                  && !ffmpegIsRelease80("80") && !ffmpegIsRelease80("N-121000-g0123456") && !ffmpegIsRelease80("")
                  && !ffmpegIsRelease80("n"),
              "ffmpegIsRelease80");

std::string
ffmpegRuntimeVersionError()
{
    const char* const version = av_version_info();
    if (!version || !ffmpegIsRelease80(version)) {
        return std::string();
    }

    return std::string("the FFmpeg libraries are FFmpeg ") + version
        + ", but this plug-in requires FFmpeg 8.0.1 or later (it was built with " FFMPEG_VERSION
          "): FFmpeg 8.0's libswscale truncates in its range conversions. The plug-in is not loaded.";
}

// A file with an extension of the image2 muxer (FFmpeg n9.1 libavformat/img2enc.c:398-400, n8.0 img2enc.c:294-296)
// holds one image, unless a demuxer declares that extension: it may then hold several frames (the mov demuxer for AVIF,
// which may be an image sequence, n9.1 libavformat/mov.c:13313; jpegxl_anim for animated JPEG XL,
// jpegxl_anim_dec.c:201). av_match_ext() compares the extension case-insensitively (n9.1 libavformat/format.c:41-52,
// libavutil/avstring.c:344-365). The result depends on the demuxers that FFmpeg was built with: e.g. with
// --enable-libopenmpt, the libopenmpt demuxer declares "ppm" (a module format, n9.1 libavformat/libopenmpt.c:295), and
// .ppm files are not images.
bool
FFmpegFile::isImageFile(const string& filename)
{
    static const AVOutputFormat* const image2 = av_guess_format("image2", nullptr, nullptr);
    if (!image2 || !av_match_ext(filename.c_str(), image2->extensions)) {
        return false;
    }
    void* opaque = nullptr;
    while (const AVInputFormat* iformat = av_demuxer_iterate(&opaque)) {
        if (iformat->extensions && av_match_ext(filename.c_str(), iformat->extensions)) {
            return false;
        }
    }

    return true;
}

namespace {
// Container formats the writer offers in its Container menu (FFmpegFile::isFormatAllowedForWriting()). For a full
// list of formats, define OFX_FFMPEG_PRINT_CODECS in WriteFFmpeg.cpp.
// Not offered for writing:
// - dv: DV (Digital Video), no HD support
// - gif: GIF Animation - write not supported as 8-bit only.
// - h264: raw H.264 video. prefer a proper container (mp4, mov, avi)
// - hevc: raw HEVC video. hevc codec cannot be read in official qt
// - m4v: raw MPEG-4 video. prefer a proper container (mp4, mov, avi)
// - mxf: not readable in Qt but may be used with other software, however MXF has too many constraints to be easyly
//   writable (for H264 it requires avctx.profile = AV_PROFILE_H264_BASELINE, AV_PROFILE_H264_HIGH_10 or
//   AV_PROFILE_H264_HIGH_422, libavcodec/defs.h). it is better to transcode with an external tool
// - ogg: Ogg, for theora codec (use ogv for writing)
const char* const kFormatAllowlist[] = {
    "3gp",
    "3g2",
    "avi",
    "flv", // FLV (Flash Video), only used with flv codec. cannot be read in official Qt
    "matroska", // not readable in Qt but may be used with other software
    "mov",
    "mp4",
    "mpeg",
    "mpegts",
    "ogv", // Ogg Video, for theora codec
};

// The video encoders that the Codec menu offers (FFmpegFile::isCodecAllowedForWriting()), by encoder name (the menu
// lists the video encoders, WriteFFmpeg.cpp FFmpegSingleton). For a full list of codecs, define OFX_FFMPEG_PRINT_CODECS
// in WriteFFmpeg.cpp. A range of encoders are omitted for licensing reasons, or because they support
// obsolete/unnecessary formats that confuse the interface. Not offered:
// - avui: Avid Meridien Uncompressed, an SD only codec (only 720x486 and 720x576 are supported), experimental
//   (AV_CODEC_CAP_EXPERIMENTAL, n9.0.2 libavcodec/avuienc.c:100).
// - dxv: Resolume DXV.
// - gif: GIF (Graphics Interchange Format), 8-bit only.
// - libxavs: Chinese AVS (Audio Video Standard), untested.
// - mpeg1video: MPEG-1 video, gives random 8x8 blocky errors.
// - prores, prores_aw: the Codec menu has the profiles of prores_ks instead (WriteFFmpeg.cpp, kProresProfile*).
// - r10k (AJA Kono 10-bit RGB) and r210 (Uncompressed RGB 10-bit): not read in QuickTime without colour shifts.
const char* const kCodecAllowlist[] = {
    "avrp", // Avid 1:1 10-bit RGB Packer, not read by QuickTime without a third-party codec
    "cfhd", // GoPro Cineform HD
    "cinepak", // Cinepak
    "dnxhd", // VC3/DNxHD
    "dpx", // DPX (Digital Picture Exchange) image
    "exr", // EXR image
    "ffv1", // FFmpeg video codec #1, not read by QuickTime
    "ffvhuff", // Huffyuv FFmpeg variant, not read by QuickTime
    "flv", // FLV / Sorenson Spark / Sorenson H.263 (Flash Video), not read by QuickTime
    "h263p", // H.263+ / H.263-1998 / H.263 version 2
    "hap", // Vidvox Hap
    "huffyuv", // HuffYUV, not read by QuickTime
    "jpeg2000", // JPEG 2000, not read by QuickTime
    "jpegls", // JPEG-LS, not read by QuickTime
    "libaom-av1", // Alliance for Open Media AV1 encoder
    "libopenh264", // Cisco libopenh264 H.264/MPEG-4 AVC encoder
    "libopenjpeg", // OpenJPEG JPEG 2000
    "librav1e", // rav1e AV1 encoder
    "libtheora", // libtheora Theora
    "libvpx", // On2 VP8
    "libvpx-vp9", // Google VP9
    "libx264", // H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 (encoder)
    "libx264rgb", // H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 RGB (encoder)
    "libx265", // H.265 / HEVC (High Efficiency Video Coding) (encoder) - resizes the image
    "libxvid", // MPEG-4 part 2
    "ljpeg", // Lossless JPEG, not read by QuickTime
    // MJPEG (Motion JPEG) - this looks to be MJPEG-A. MJPEG-B encoding is not supported by FFmpeg so is not included
    // here. To avoid confusion over the MJPEG-A and MJPEG-B variants, this codec is displayed as 'Photo JPEG'. This is
    // done to i) avoid the confusion of the naming, ii) be consistent with Apple QuickTime, iii) the term 'Photo JPEG'
    // is recommend for progressive frames which is appropriate to Nuke/NukeStudio as it does not have interlaced
    // support.
    "mjpeg",
    "mpeg2video", // MPEG-2 video
    "mpeg4", // MPEG-4 part 2
    "msmpeg4v2", // MPEG-4 part 2 Microsoft variant version 2, not read by QuickTime
    "msmpeg4", // MPEG-4 part 2 Microsoft variant version 3, not read by QuickTime
    "png", // PNG (Portable Network Graphics) image
    "qtrle", // QuickTime Animation (RLE) video
    // rawvideo: WriteFFmpeg only writes it in a pixel format that the container has a tag for (rawvideoPixelFormats()
    // in WriteFFmpeg.cpp), e.g. in QuickTime 2vuy and raw (RGB24, ARGB), and from FFmpeg 8 v308, v408 and v410.
    "rawvideo", // raw video
    "svq1", // Sorenson Vector Quantizer 1 / Sorenson Video 1 / SVQ1
    "targa", // Truevision Targa image.
    "tiff", // TIFF Image
    // v210: Uncompressed 4:2:2 10-bit. It was disabled because of QuickTime "colourshifts", which came from the missing
    // colour tags: WriteFFmpeg tags v210 with the Y'CbCr matrix, primaries and transfer function of the usual video
    // formats (setColorTags()) and with video range, and always sets the write_colr movflag, so that the mov muxer
    // writes the 'colr' atom (FFmpeg n9.0 libavformat/movenc.c:2948-2953, n8.0 movenc.c:2847-2852). The muxer also
    // writes the version 2 sample description, lossless spatial quality and 'clap' atom that Apple's TN2162 asks for
    // uncompressed Y'CbCr (n9.0 movenc.c:2804-2831, 3040-3041), and the encoder pads each row to 48 pixels (128 bytes),
    // as TN2162 requires (n9.0 libavcodec/v210enc.c:72-73).
    "v210",
    // v308, v408 and v410: FFmpeg 9 removed these encoders (FFmpeg n8.0 libavcodec/allcodecs.c:354-358 lists them, n9.0
    // does not), and from FFmpeg 8 the mov muxer writes rawvideo in the VYU444, UYVA and V30XLE pixel formats with the
    // same tags (n8.0 libavformat/movenc.c:1963-1965): WriteFFmpeg uses rawvideo when these encoders are missing.
    "v308", // Uncompressed packed 4:4:4 - 8-bit only.
    "v408", // Uncompressed packed QT 4:4:4:4 - 8-bit only.
    "v410", // Uncompressed 4:4:4 10-bit.
    "vc2", // SMPTE VC-2 (previously BBC Dirac Pro).
};

template <size_t N>
bool
isInList(const char* name, const char* const (&list)[N])
{
    return std::any_of(std::begin(list), std::end(list), [name](const char* e) { return std::strcmp(name, e) == 0; });
}

// The extensions that the FFmpeg plug-ins do not offer, although a demuxer, or a muxer that has a default video codec,
// declares them: the audio, music, subtitle and caption formats of FFmpeg n9.0.2 (FFmpeg's demuxers and muxers say
// nothing of the media types of their streams), the playlist and manifest formats (hls, dash), and the formats that
// they do not offer for other reasons (wtv, xmv). The comments give the FFmpeg format names (and long names).
const char* const kNonVideoExtensions[] = {
    "aa", // aa (Audible AA format files)
    "aax", // aax (CRI AAX)
    "aac", // aac (raw ADTS AAC (Advanced Audio Coding))
    "ac3", // ac3 (raw AC-3)
    "ac4", // ac4 (raw AC-4)
    "acm", // acm (Interplay ACM)
    "adp", "dtk", // adp (ADP) Audio format used on the Nintendo Gamecube.
    "ads", "ss2", // ads (Sony PS2 ADS)
    "adx", // adx (CRI ADX) Audio-only format used in console video games.
    "aea", // aea (MD STUDIO audio)
    "afc", // afc (AFC) Audio format used on the Nintendo Gamecube.
    "aif", "aiff", "aifc", // aiff (Audio IFF; its muxer, which declares a video codec, writes a cover picture only)
    "aix", // aix (CRI AIX)
    "amr", // amr (3GPP AMR)
    "apc", // apc (CRYO APC)
    "ape", "apl", "mac", // ape (Monkey's Audio)
    "aptx", // aptx (raw aptX)
    "aptxhd", // aptx_hd (raw aptX HD)
    "aqt", // aqtitle (AQTitle subtitles)
    "ass", // ass (SSA (SubStation Alpha) subtitle)
    "ast", // ast (AST (Audio Stream))
    "au", // au (Sun AU)
    "avr", // avr (AVR (Audio Visual Research)) Audio format used on Mac.
    "bit", // bit (G.729 BIT file format)
    "binka", // binka (Bink Audio)
    "bonk", // bonk (raw Bonk)
    "bfstm", "bcstm", // bfstm (BFSTM (Binary Cafe Stream)) Audio format used on the Nintendo WiiU (based on BRSTM).
    "brstm", // brstm (BRSTM (Binary Revolution Stream)) Audio format used on the Nintendo Wii.
    "caf", // caf (Apple CAF (Core Audio Format))
    "c2", // codec2 (codec2 .c2), codec2raw (raw codec2)
    "cdata", // ea_cdata (Electronic Arts cdata)
    "302", "daud", // daud (D-Cinema audio)
    "dss", // dss (Digital Speech Standard (DSS))
    "dfpwm", // dfpwm (raw DFPWM1a)
    "dts", // dts (raw DTS)
    "dtshd", // dtshd (raw DTS-HD)
    "eac3", "ec3", // eac3 (raw E-AC-3)
    "paf", "fap", // epaf (Ensoniq Paris Audio File)
    "flac", // flac (raw FLAC)
    "fsb", // fsb (FMOD Sample Bank)
    "fwse", // fwse (Capcom's MT Framework sound)
    "g722", "722", // g722 (raw G.722)
    "tco", "rco", "g723_1", // g723_1 (G.723.1)
    "g729", // g729 (G.729 raw format demuxer)
    "g728", // g728 (raw G.728)
    "genh", // genh (GENeric Header)
    "gsm", // gsm (raw GSM)
    "hca", // hca (CRI HCA)
    "iamf", // iamf (Raw Immersive Audio Model and Formats)
    "sf", "ircam", // ircam (Berkeley/IRCAM/CARL Sound Format)
    "laf", // laf (LAF (Limitless Audio Format))
    "latm", // latm (raw LOAS/LATM)
    "lc3", // lc3 (LC3 (Low Complexity Communication Codec))
    "loas", // loas (LOAS AudioSyncStream)
    "lrc", // lrc (LRC lyrics)
    // libmodplug (ModPlug music modules, libavformat/libmodplug.c:365), without mod: the .MOD files of SD camcorders
    // are MPEG-PS, see kVideoDemuxerExtensions
    "669", "abc", "amf", "ams", "dbm", "dmf", "dsm", "far", "it", "mdl", "med", "mid", "mt2", "mtm", "okt", "psm",
    "ptm", "s3m", "stm", "ult", "umx", "xm", "itgz", "itr", "itz", "mdgz", "mdr", "mdz", "s3gz", "s3r", "s3z", "xmgz",
    "xmr", "xmz",
    // libopenmpt (tracker modules, libavformat/libopenmpt.c:295), those that the lines above do not list (also not
    // mod; ice is above, ppm is an image extension of kOIIOAndPFMExtensions)
    "digi", "dtm", "gdm", "imf", "j2b", "m15", "mmcmp", "mms", "mo3", "mptm", "nst", "plm", "pt36", "sfx", "sfx2",
    "st26", "stk", "stp", "wow", "xpk",
    "m3u8", // hls (Apple HTTP Live Streaming: its muxer writes a playlist and segment files, not one movie)
    "mka", "mks", // matroska (Matroska audio and subtitles)
    "mlp", // mlp (raw MLP)
    "mca", // mca (MCA Audio Format)
    "mcc", // mcc (MacCaption)
    "mmf", // mmf (Yamaha SMAF)
    "m4a", "m4b", // mov (MPEG-4 audio, MPEG-4 audiobook)
    "mp2", "mp3", "m2a", "mpa", // mp3 (MP2/3 (MPEG audio layer 2/3))
    "mpc", // mpc (Musepack)
    "mpd", // dash (DASH Muxer: a manifest and segment files, not one movie)
    "msf", // msf (Sony PS3 MSF)
    "mtaf", // mtaf (Konami PS2 MTAF)
    "musx", // musx (Eurocom MUSX)
    "mpl2", // mpl2 (MPL2 subtitles)
    "sub", // mpsub (MPlayer subtitles), subviewer1 (SubViewer v1 subtitles), subviewer (SubViewer subtitles)
    "nist", "sph", // nistsphere (NIST SPeech HEader REsources)
    "nsp", // nsp (Computerized Speech Lab NSP)
    "oma", "omg", "aa3", // oma (Sony OpenMG audio)
    "osq", // osq (raw OSQ)
    "al", // alaw (PCM A-law)
    "ul", // mulaw (PCM mu-law)
    "sw", // s16le (PCM signed 16-bit little-endian)
    "sb", // s8 (PCM signed 8-bit)
    "uw", // u16le (PCM unsigned 16-bit little-endian)
    "ub", // u8 (PCM unsigned 8-bit)
    "pjs", // pjs (PJS (Phoenix Japanimation Society) subtitles)
    "pvf", // pvf (PVF (Portable Voice Format))
    "qoa", // qoa (QOA)
    "ra", // rm (RealAudio; the rm muxer declares "rm,ra")
    "rt", // realtext (RealText subtitle format)
    "rka", // rka (RKA (RK Audio))
    "rsd", // redspark (RedSpark), rsd (GameCube RSD)
    "rso", // rso (Lego Mindstorms RSO)
    "smi", "sami", // sami (SAMI subtitle format)
    "sbc", "msbc", // sbc (raw SBC (low-complexity subband codec))
    "scc", // scc (Scenarist Closed Captions)
    "sbg", // sbg (SBaGen binaural beats script)
    "sdns", // sdns (Xbox SDNS)
    "sds", // sds (MIDI Sample Dump Standard)
    "sdx", // sdx (Sample Dump eXchange)
    "shn", // shn (raw Shorten)
    "sln", // sln (raw PCM signed linear)
    "sox", // sox (SoX native)
    "spdif", // spdif (IEC 61937 (compressed data in S/PDIF))
    "srt", // srt (SubRip subtitle)
    "stl", // stl (Spruce subtitle format)
    "sup", // sup (raw HDMV Presentation Graphic Stream subtitles)
    "svag", // svag (Konami PS2 SVAG)
    "svs", // svs (Square SVS)
    "tak", // tak (raw TAK)
    "thd", // truehd (raw TrueHD)
    "tta", // tta (TTA (True Audio))
    "ans", "art", "asc", "diz", "ice", "nfo", "vt", // tty (Tele-typewriter)
    "txt", // mpl2 (MPL2 subtitles), tty (Tele-typewriter), vplayer (VPlayer subtitles)
    "idx", // vobsub (VobSub subtitle format)
    "vag", // vag (Sony PS2 VAG), kvag (Simon & Schuster Interactive VAG)
    "voc", // voc (Creative Voice)
    "vpk", // vpk (Sony PS2 VPK)
    "vqf", "vql", "vqe", // vqf (Nippon Telegraph and Telephone Corporation (NTT) TwinVQ)
    "w64", // w64 (Sony Wave64)
    "wa", // wavarc (Waveform Archiver)
    "wav", // wav (WAV / WAVE (Waveform Audio))
    "way", // wady (Marble WADY)
    "vtt", "webvtt", // webvtt (WebVTT subtitle)
    "wma", // asf (Windows Media Audio; the asf muxer declares "asf,wmv,wma")
    "wsd", // wsd (Wideband Single-bit Data (WSD))
    "wtv", // wtv (Windows Television (WTV))
    "wv", // wv (WavPack)
    "xmd", // xmd (Konami XMD)
    "xmv", // xmv (Microsoft XMV)
    "xvag", // xvag (Sony PS3 XVAG)
};

// The image file extensions that ReadFFmpeg and WriteFFmpeg do not list: the OIIO and PFM plug-ins handle them
const char* const kOIIOAndPFMExtensions[] = {
    "bmp", "cin", "dds", "dpx", "f3d", "fits", "hdr", "ico",
    "iff", "jpg", "jpe", "jpeg", "jif", "jfif", "jfi", "jp2", "j2k", "jxl", "exr", "png",
    "pbm", "pgm", "ppm",
    "pfm",
    "psd", "pdd", "psb", "ptex", "rla", "sgi", "rgb", "rgba", "bw", "int", "inta", "pic", "tga", "tpic", "tif", "tiff",
    "tx", "env", "sm", "vsm", "zfile",
};

// The usual extensions of the files of the video demuxers that declare no extension (AVInputFormat::extensions is
// NULL: the demuxer probes the contents of the file), with the demuxer and its file in FFmpeg n9.0.2 libavformat.
// Most are the name of their demuxer; the others are those of the muxer of the same format, which WriteFFmpeg writes,
// and two usual extensions that their demuxers, which probe the file contents, do not list (qt, rmvb).
const char* const kVideoDemuxerExtensions[] = {
    "4xm", // 4xm (4X Technologies), 4xm.c:404
    "anm", // anm (Deluxe Paint Animation), anm.c:219
    "apng", // apng (Animated Portable Network Graphics), apngdec.c:427
    "asf", "wmv", // asf (ASF), asfdec_f.c:1627; the asf muxer, asfenc.c:1125
    "bfi", // bfi (Brute Force & Ignorance), bfi.c:180
    "c93", // c93 (Interplay C93), c93.c:191
    "cine", // cine (Phantom Cine), cinedec.c:364
    "dfa", // dfa (Chronomaster DFA), dfa.c:125
    "dirac", "drc", "vc2", // dirac (raw Dirac), diracdec.c:43; the dirac muxer, rawenc.c:219
    "dnxhd", "dnxhr", // dnxhd (raw DNxHD), dnxhddec.c:46; the dnxhd muxer, rawenc.c:234
    "dxa", // dxa (DXA), dxa.c:236
    "frm", // frm (Megalux Frame), frmdec.c:107
    "gdv", // gdv (Gremlin Digital Video), gdv.c:199
    "gxf", // gxf (General eXchange Format), gxf.c:603
    "h263", // h263 (raw H.263), h263dec.c:78
    "hnm", // hnm (Cryo HNM v4), hnm.c:165
    "ivf", // ivf (On2 IVF), ivfdec.c:93
    "lxf", // lxf (VR native stream), lxfdec.c:339
    "mlv", // mlv (Magic Lantern Video), mlvdec.c:635
    "mpg", "mpeg", "vob", // mpeg (MPEG-PS), mpeg.c:705; the vob muxer, mpegenc.c:1357
    // mod: the MPEG-PS files of SD camcorders (JVC, Panasonic, Canon); mpegps_probe() scores them above the
    // extension score of libmodplug's probe (mpeg.c:109, libmodplug.c:367-375)
    "mod", // mpeg (MPEG-PS), mpeg.c:705
    "ts", "m2t", "m2ts", "mts", // mpegts (MPEG-TS), mpegts.c:3878; the mpegts muxer, mpegtsenc.c:2412
    "tod", // mpegts (the MPEG-TS files of JVC HD camcorders), mpegts.c:3878
    "m1v", "m2v", // mpegvideo (raw MPEG video), mpegvideodec.c:91; the mpeg1video, mpeg2video muxers, rawenc.c:542, 557
    "msp", // msp (Microsoft Paint), mspdec.c:111
    "mtv", // mtv (MTV), mtv.c:231
    "mv", // mv (Silicon Graphics Movie), mvdec.c:546
    "mxf", // mxf (Material eXchange Format), mxfdec.c:4366
    "nsv", // nsv (Nullsoft Streaming Video), nsvdec.c:753
    "nuv", // nuv (NuppelVideo), nuv.c:404
    "ogv", // ogg (Ogg video; oggdec.c:996 declares "ogg" only)
    "qt", // mov (QuickTime; mov.c:12214 does not list it, mov_probe() reads the atoms), mov.c:12211
    "r3d", // r3d (REDCODE R3D), r3d.c:406
    "rl2", // rl2 (RL2), rl2.c:307
    "rm", "rmvb", // rm (RealMedia, RealMedia variable bitrate), rmdec.c:1172 (rm_probe() reads the file header)
    "roq", // roq (id RoQ), idroqdec.c:241
    "rpl", // rpl (RPL / ARMovie), rpl.c:408
    "swf", // swf (ShockWave Flash), swfdec.c:567
    "txd", // txd (Renderware TeXture Dictionary), txd.c:100
};

// Adds the comma-separated extensions of a demuxer or a muxer (AVInputFormat::extensions, AVOutputFormat::extensions;
// some have spaces: "a64, A64", n9.0.2 libavformat/a64.c:66), in lower case.
void
addExtensions(const char* list, std::vector<string>& extensions)
{
    if (!list) {
        return;
    }
    std::istringstream ss(list);
    string e;
    while (std::getline(ss, e, ',')) {
        e.erase(std::remove(e.begin(), e.end(), ' '), e.end());
        std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!e.empty()) {
            extensions.push_back(e);
        }
    }
}

// Removes the extensions that the FFmpeg plug-ins do not offer, then sorts the list and removes its duplicates.
void
finishExtensions(std::vector<string>& extensions)
{
    auto unoffered = [](const string& e) { return isInList(e.c_str(), kNonVideoExtensions) || isInList(e.c_str(), kOIIOAndPFMExtensions); };
    extensions.erase(std::remove_if(extensions.begin(), extensions.end(), unoffered), extensions.end());
    std::sort(extensions.begin(), extensions.end());
    extensions.erase(std::unique(extensions.begin(), extensions.end()), extensions.end());
}
} // namespace {

// The extensions of the demuxers (a demuxer name is not an extension: "matroska", "mpegts", "image2"), and the usual
// extensions of the video demuxers that probe the file contents and declare none, kVideoDemuxerExtensions.
std::vector<string>
FFmpegFile::readerExtensions()
{
    std::vector<string> extensions;
    void* opaque = nullptr;
    while (const AVInputFormat* iformat = av_demuxer_iterate(&opaque)) {
        addExtensions(iformat->extensions, extensions);
    }
    extensions.insert(extensions.end(), std::begin(kVideoDemuxerExtensions), std::end(kVideoDemuxerExtensions));
    finishExtensions(extensions);

    return extensions;
}

// The extensions of the muxers that have a default video codec (the others, of audio, subtitles or data, can not write
// a video stream), also of those that are not in the Container menu (WriteFFmpeg.cpp FFmpegSingleton): with the Format
// "default", av_guess_format() picks the muxer from the extension of the file name.
std::vector<string>
FFmpegFile::writerExtensions()
{
    std::vector<string> extensions;
    void* opaque = nullptr;
    while (const AVOutputFormat* oformat = av_muxer_iterate(&opaque)) {
        if (oformat->video_codec != AV_CODEC_ID_NONE) {
            addExtensions(oformat->extensions, extensions);
        }
    }
    finishExtensions(extensions);

    return extensions;
}

bool
FFmpegFile::isFormatAllowedForWriting(const char* formatName)
{
    return isInList(formatName, kFormatAllowlist);
}

bool
FFmpegFile::isCodecAllowedForWriting(const char* codecName)
{
    return isInList(codecName, kCodecAllowlist);
}

// The Y'CbCr matrix of the conversion to RGB (the "YCbCr Matrix" param of ReadFFmpeg):
// - Rec. 601, Rec. 709 or Rec. 2020 if the user chose one,
// - Auto: the matrix of the frame (AVFrame.colorspace: the decoders give the one of the bitstream, e.g. the H.264/HEVC
//   VUI, the ProRes frame header or the DNxHD frame header, which is BT.709 when FFmpeg wrote it, FFmpeg n9.0.2
//   libavcodec/dnxhddec.c:237-242 and libavcodec/dnxhdenc.c:544, whatever the container says), or else the one of the
//   codec context, which avcodec_parameters_to_context() copied from the container, e.g. the MOV 'colr' atom or the
//   Matroska Colour element: fill_frame_props() in FFmpeg n9.0 libavcodec/decode.c:575-585, n8.0
//   libavcodec/decode.c:556-566), else the one of the stream (AVCodecParameters.color_space), else, if neither is a
//   matrix that swscale has (see FFmpeg::swsColorspaceFromAVColorSpace()), the usual one for the picture size (Rec. 709
//   from 720 lines, else Rec. 601, isRec709Format()), as before the tags were used.
int
FFmpegFile::Stream::getSwsColorspace(int frameColorSpace)
{
    switch (_colorMatrixOverride) {
    case FFmpegFile::eColorMatrixRec601:
        return SWS_CS_ITU601;
    case FFmpegFile::eColorMatrixRec709:
        return SWS_CS_ITU709;
    case FFmpegFile::eColorMatrixRec2020:
        return SWS_CS_BT2020;
    default:
        break;
    }
    int colorspace = FFmpeg::swsColorspaceFromAVColorSpace(frameColorSpace);
    if ((colorspace < 0) && _avstream && _avstream->codecpar) {
        colorspace = FFmpeg::swsColorspaceFromAVColorSpace(_avstream->codecpar->color_space);
    }
    if (colorspace < 0) {
        colorspace = isRec709Format() ? SWS_CS_ITU709 : SWS_CS_ITU601;
    }

    return colorspace;
}

// The source range of the conversion to RGB, as the srcRange argument of sws_setColorspaceDetails() (0 = video
// range, 16..235 for 8 bits, 1 = full range, 0..255, libswscale/swscale.h): the "YCbCr Range" param of ReadFFmpeg,
// or Auto: the range of the frame (AVFrame.color_range), or, if it is unspecified, full range for the deprecated
// YUVJ pixel formats (which are full range, libavutil/pixfmt.h), else video range for Y'CbCr and full range for RGB.
int
FFmpegFile::Stream::getSwsSrcRange(AVPixelFormat srcPixelFormat,
                                   int frameColorRange) const
{
    switch (_colorRangeOverride) {
    case FFmpegFile::eColorRangeVideo:
        return 0;
    case FFmpegFile::eColorRangeFull:
        return 1;
    default:
        break;
    }
    switch (frameColorRange) {
    case AVCOL_RANGE_MPEG:
        return 0;
    case AVCOL_RANGE_JPEG:
        return 1;
    default:
        break;
    }
    if (FFmpeg::nonJpegPixelFormat(srcPixelFormat) != srcPixelFormat) { // a YUVJ pixel format
        return 1;
    }

    // If the colour range wasn't specified, set the flag according to
    // whether the data is YUV or not.
    return isYUV() ? 0 : 1;
}

bool
FFmpegFile::Stream::isYUV() const
{
    return FFmpeg::pixelFormatIsYUV(_codecContext->pix_fmt);
}

namespace {
// The flags of the conversion to RGB (#207, #220). Measured on FFmpeg 8.0 and 9.0.2 (4:2:0, BT.601 video range, against
// the exact equations of ITU-T H.273 §8.3, in 1/255): to 8-bit RGB, the error is +0.003 on average and 0.514 at most,
// i.e. the result is rounded to the nearest; with SWS_BICUBIC alone, it was -0.22 / 1.46 (aarch64 NEON) or
// -0.94 / 2.88 (C), and adding SWS_ACCURATE_RND alone gave -0.94 / 2.88.
// - SWS_ACCURATE_RND turns off the unscaled yuv420p/yuv422p/yuva420p to RGB path (in FFmpeg n9.0.2,
//   libswscale/swscale_unscaled.c:2426-2430), which never writes the last column at an odd width and even height: its
//   loop writes blocks of 8, 4 and 2 pixels (libswscale/yuv2rgb.c:158, :198, :207-236) (#220).
// - SWS_FULL_CHR_H_INT computes each RGB pixel from interpolated chroma, without the 8-bit lookup tables of
//   ff_yuv2rgb_c_init_tables() (libswscale/yuv2rgb.c:756-787), which round with a bias.
// The 16-bit output is then scaled to white (see MeasureWhite16()).
// Converting a 1080p frame on one thread (arm64) takes 7.7 ms instead of 0.23 ms (4:2:0 8-bit, NEON; 1.2 ms without),
// 2.4 ms instead of 0.30 ms (4:2:2 8-bit), and, with the scaling to white, 10.8 ms instead of 4.8 ms (4:2:0 10-bit)
// and 5.3 ms instead of 2.6 ms (4:2:2 10-bit).
constexpr int kReaderSwsFlags = SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT;

using FFmpeg::AvBuffer;
using FFmpeg::kWhite16;

// Creates the reader's swscale context. yuv: set up the conversion from Y'CbCr with the given matrix (SWS_CS_*) and
// range (0 = video, 1 = full) to full-range RGB.
SwsContext*
CreateReaderSwsContext(AVPixelFormat srcPixelFormat,
                       int srcWidth,
                       int srcHeight,
                       AVPixelFormat dstPixelFormat,
                       int dstWidth,
                       int dstHeight,
                       bool yuv,
                       int srcRange,
                       int swsColorspace)
{
    SwsContext* context = sws_getContext(srcWidth, srcHeight, srcPixelFormat, // src format
                                         dstWidth, dstHeight, dstPixelFormat, // dest format
                                         kReaderSwsFlags, nullptr, nullptr, nullptr);

    // Set up the SoftWareScaler to convert colorspaces correctly.
    // Colorspace conversion makes no sense for RGB->RGB conversions
    if (!context || !yuv) {
        return context;
    }

    int result = sws_setColorspaceDetails(context,
                                          sws_getCoefficients(swsColorspace), // inv_table
                                          srcRange, // srcRange -flag indicating the white-black range of the input (1=jpeg / 0=mpeg) 0 = 16..235, 1 = 0..255
                                          sws_getCoefficients(SWS_CS_DEFAULT), // table
                                          1, // dstRange - 0 = 16..235, 1 = 0..255
                                          0, // brightness fixed point, with 0 meaning no change,
                                          1 << 16, // contrast   fixed point, with 1<<16 meaning no change,
                                          1 << 16); // saturation fixed point, with 1<<16 meaning no change);

    assert(result != -1);
    (void)result;

    return context;
}

// What swscale converts nominal white and opaque alpha to (16-bit values).
struct White16 {
    unsigned colour; // R', G' and B'
    unsigned alpha;
};

// #316: the 16-bit values that the reader's conversion gives for nominal white and for opaque alpha. swscale's
// conversion from Y'CbCr to 16-bit RGB (FFmpeg 8.0 to 9.1) does not map white to 65535, whatever the flags, nor does
// the ffmpeg CLI (upstream: https://code.ffmpeg.org/FFmpeg/FFmpeg/issues/25681). Measured on FFmpeg 8.0 and 9.0.2,
// for the Y'CbCr pixel formats (planar, semi-planar and packed, 4:2:0 to 4:4:4, with alpha), at odd and even widths:
// - video range: Y' = 16·2^(n-8), the nominal white Y' = 235·2^(n-8) and the mid-gray in between give 0, 65283 and
//   32641 (exact: 0, 65535 and 32767.5), whatever the bit depth n: 255/219 is scaled in 8-bit units
//   (libswscale/yuv2rgb.c:756-761 in n9.0.2), and the output of yuv2rgba64_full_X_c_template()
//   (libswscale/output.c:1374-1432) reaches about 255·256 = 65280;
// - full range: Y' = 2^n - 1 gives (2^n - 1)·2^(16-n), e.g. 65472 at 10 bits and 65520 at 12 bits, a shift without
//   bit replication (16 bits: 65535);
// - alpha: A = 2^n - 1 gives (2^n - 1)·2^(16-n) too (output.c:1400-1406, :1430).
// The nominal white must give 1: Y' = 219·2^(n-8)·E'Y + 16·2^(n-8) in video range, (2^n - 1)·E'Y in full range
// (ITU-T H.273 §8.3; the quantization levels of ITU-R BT.709-6 Part 2 and ITU-R BT.2100-3 Table 9: narrow range
// 64-940 and full range 0-1023 at 10 bits).
// Rather than hard-coding these values, the conversion of a small image of nominal white and opaque alpha in the
// source pixel format measures them, with the same context parameters: no scaling once swscale is fixed.
// A value below 254·256 is not a scaling error, and is not corrected (nor are pixel formats that
// av_image_fill_color() can not fill, e.g. hardware or bitstream formats).
White16
MeasureWhite16(AVPixelFormat srcPixelFormat,
               int srcWidth,
               AVPixelFormat dstPixelFormat,
               bool yuv,
               int srcRange,
               int swsColorspace)
{
    const White16 none = { kWhite16, kWhite16 };
    const AVPixFmtDescriptor* srcDesc = av_pix_fmt_desc_get(srcPixelFormat);
    const AVPixFmtDescriptor* dstDesc = av_pix_fmt_desc_get(dstPixelFormat);
    // only Y'CbCr to 16-bit RGB: from RGB, the conversion is exact (measured: gbrp10, gbrp12, gbrap12, x2rgb10)
    if (!yuv || !srcDesc || !dstDesc || (dstDesc->comp[0].depth != 16) || (srcDesc->comp[0].depth < 8) || (srcDesc->comp[0].depth > 16)) {
        return none;
    }
    // 4 lines: enough for any vertical chroma subsampling (4:1:0 included)
    const int width = srcWidth, height = 4;
    uint8_t* srcData[4] = {};
    int srcLinesize[4] = {};
    uint8_t* dstData[4] = {};
    int dstLinesize[4] = {};
    if (av_image_alloc(srcData, srcLinesize, width, height, srcPixelFormat, 64) < 0) {
        return none;
    }
    const AvBuffer srcBuffer(srcData[0], &av_free);
    if (av_image_alloc(dstData, dstLinesize, width, height, dstPixelFormat, 64) < 0) {
        return none;
    }
    const AvBuffer dstBuffer(dstData[0], &av_free);

    // the components in the order of srcDesc->comp[] (Y', Cb, Cr, A or Y', A): nominal white, no chroma, opaque
    uint32_t color[4] = {};
    const bool hasChroma = srcDesc->nb_components >= 3;
    for (int c = 0; c < srcDesc->nb_components; ++c) {
        const int depth = srcDesc->comp[c].depth;
        if (c == 0) {
            color[c] = FFmpeg::nominalWhite(depth, srcRange != 0);
        } else if (hasChroma && (c <= 2)) {
            color[c] = 1u << (depth - 1);
        } else {
            color[c] = (1u << depth) - 1; // alpha
        }
    }
    const ptrdiff_t fillLinesize[4] = { srcLinesize[0], srcLinesize[1], srcLinesize[2], srcLinesize[3] };
    if (av_image_fill_color(srcData, fillLinesize, srcPixelFormat, color, width, height, 0) < 0) {
        return none;
    }
    SwsContext* context = CreateReaderSwsContext(srcPixelFormat, width, height, dstPixelFormat, width, height, yuv, srcRange, swsColorspace);
    if (!context) {
        return none;
    }
    const int lines = sws_scale(context, srcData, srcLinesize, 0, height, dstData, dstLinesize);
    sws_freeContext(context);
    if (lines != height) {
        return none;
    }

    // a value is a scaling error to correct if it is at least 254·256 (and not 65535); the pixel in the middle
    constexpr unsigned kMinWhite16 = 254u << 8;
    const int nbComponents = dstDesc->nb_components; // 3 (RGB48LE) or 4 (RGBA64LE)
    const uint8_t* pixel = dstData[0] + (height / 2) * dstLinesize[0] + (width / 2) * nbComponents * 2;
    const unsigned colour = AV_RL16(pixel);
    const unsigned alpha = (nbComponents == 4) ? AV_RL16(pixel + 6) : kWhite16;

    return White16 { (colour >= kMinWhite16) ? colour : kWhite16, (alpha >= kMinWhite16) ? alpha : kWhite16 };
} // MeasureWhite16

// The scaling of a 16-bit value v so that den gives 65535: (v·65535 + den/2) / den, clamped to 65535 (values above
// white), for den in [254·256, 65535]. A multiplication is 1.5 times as fast as the division (1.9 ms instead of 2.9 ms
// for a 1080p RGB48 frame on arm64) and gives the same value for every v < 2^16: with M = ceil(65535·2^40 / den),
// v·M exceeds v·65535·2^40 / den by less than 2^16, so (v·M + 2^39) >> 40 differs from the rounded quotient only if
// the fraction of v·65535 / den + 1/2 were above 1 - 2^-24, but it is a multiple of 1 / (2·den), at most
// 1 - 1/131070 (checked for every v and den).
class ScaleTo16 {
public:
    explicit ScaleTo16(unsigned den)
        : _m(((uint64_t(kWhite16) << 40) + den - 1) / den)
    {
        assert((den >= (254u << 8)) && (den <= kWhite16));
    }

    unsigned operator()(unsigned v) const
    {
        const uint64_t scaled = (v * _m + (uint64_t(1) << 39)) >> 40;

        return (scaled < kWhite16) ? (unsigned)scaled : kWhite16;
    }

private:
    uint64_t _m;
};

// Scales the 16-bit RGB (RGB48LE) or RGBA (RGBA64LE) image so that white (R', G', B') and opaque (A) give 65535 (#316),
// rounded to the nearest.
void
ScaleToWhite16(const AVFrame* frame,
               unsigned white,
               unsigned opaque)
{
    const int nbComponents = av_pix_fmt_desc_get((AVPixelFormat)frame->format)->nb_components;
    const bool sameScale = (nbComponents == 3) || (white == opaque);
    const ScaleTo16 colour(white), alpha(opaque);
    for (int y = 0; y < frame->height; ++y) {
        uint8_t* row = frame->data[0] + (ptrdiff_t)y * frame->linesize[0];
        const int samples = frame->width * nbComponents;
        if (sameScale) { // (the loop of most frames: no alpha)
            for (int i = 0; i < samples; ++i) {
                uint8_t* sample = row + (ptrdiff_t)i * 2;
                AV_WL16(sample, colour(AV_RL16(sample)));
            }
        } else {
            for (int i = 0; i < samples; ++i) {
                uint8_t* sample = row + (ptrdiff_t)i * 2;
                AV_WL16(sample, ((i & 3) == 3) ? alpha(AV_RL16(sample)) : colour(AV_RL16(sample)));
            }
        }
    }
}
} // namespace

SwsContext*
FFmpegFile::Stream::getConvertCtx(AVPixelFormat srcPixelFormat,
                                  int srcWidth,
                                  int srcHeight,
                                  int srcColorRange,
                                  int srcColorSpace,
                                  AVPixelFormat dstPixelFormat,
                                  int dstWidth,
                                  int dstHeight)
{
    // The Y'CbCr matrix and range of the conversion, from the tags of the frame and the params: if they change, the
    // context is rebuilt
    const int swsColorspace = getSwsColorspace(srcColorSpace);
    const int srcRange = getSwsSrcRange(srcPixelFormat, srcColorRange);
    // The context is also rebuilt if any of the source/destination parameters it was created for have changed since.
    const bool paramsChanged = _convertCtx
        && (_convertCtxSrcPixelFormat != srcPixelFormat
            || _convertCtxSrcWidth != srcWidth
            || _convertCtxSrcHeight != srcHeight
            || _convertCtxSrcRange != srcRange
            || _convertCtxSwsColorspace != swsColorspace
            || _convertCtxDstPixelFormat != dstPixelFormat
            || _convertCtxDstWidth != dstWidth
            || _convertCtxDstHeight != dstHeight);
    if (paramsChanged) {
        sws_freeContext(_convertCtx);
        _convertCtx = nullptr;
    }

    if (!_convertCtx) {
        // Remember the (original) parameters this context is being built for, so a
        // later call with different parameters triggers a rebuild.
        _convertCtxSrcPixelFormat = srcPixelFormat;
        _convertCtxSrcWidth = srcWidth;
        _convertCtxSrcHeight = srcHeight;
        _convertCtxSrcRange = srcRange;
        _convertCtxSwsColorspace = swsColorspace;
        _convertCtxDstPixelFormat = dstPixelFormat;
        _convertCtxDstWidth = dstWidth;
        _convertCtxDstHeight = dstHeight;

        // Preventing deprecated pixel format used error messages, see:
        // https://libav.org/doxygen/master/pixfmt_8h.html#a9a8e335cf3be472042bc9f0cf80cd4c5
        // This manually sets them to the new versions of equivalent types (their full range is in srcRange).
        srcPixelFormat = FFmpeg::nonJpegPixelFormat(srcPixelFormat);

        const bool yuv = isYUV();
        _convertCtx = CreateReaderSwsContext(srcPixelFormat, srcWidth, srcHeight, dstPixelFormat, dstWidth, dstHeight, yuv, srcRange, swsColorspace);
        const White16 white = _convertCtx ? MeasureWhite16(srcPixelFormat, srcWidth, dstPixelFormat, yuv, srcRange, swsColorspace) : White16 { kWhite16, kWhite16 };
        _convertCtxWhite16 = white.colour;
        _convertCtxOpaque16 = white.alpha;
    }

    return _convertCtx;
} // FFmpegFile::Stream::getConvertCtx

/*static*/ double
FFmpegFile::Stream::GetStreamAspectRatio(Stream* stream)
{
    // a sample aspect ratio with a numerator or denominator of 0 or less is unknown or invalid (av_q2d() would give
    // 0, inf, NaN or a negative PAR)
    if ((stream->_avstream->sample_aspect_ratio.num > 0) && (stream->_avstream->sample_aspect_ratio.den > 0)) {
#if TRACE_FILE_OPEN
        std::cout << "      Aspect ratio (from stream)=" << av_q2d(stream->_avstream->sample_aspect_ratio) << std::endl;
#endif

        return av_q2d(stream->_avstream->sample_aspect_ratio);
    } else if ((stream->_codecContext->sample_aspect_ratio.num > 0) && (stream->_codecContext->sample_aspect_ratio.den > 0)) {
#if TRACE_FILE_OPEN
        std::cout << "      Aspect ratio (from codec)=" << av_q2d(stream->_codecContext->sample_aspect_ratio) << std::endl;
#endif

        return av_q2d(stream->_codecContext->sample_aspect_ratio);
    }
#if TRACE_FILE_OPEN
    else {
        std::cout << "      Aspect ratio unspecified, assuming " << stream->_aspect << std::endl;
    }
#endif

    return stream->_aspect;
}

// The most packets that a scan of the file at open reads (e.g. for a stream that has few packets)
static constexpr int kMaxOpenScanPackets = 1024;

// Whether the demuxer may give timestamp discontinuities (MPEG-TS and MPEG-PS). Their demuxers resync after a byte
// seek, and libavformat counts a duration estimated from their timestamps from the start time.
static bool
HasTsDiscontinuities(const AVFormatContext* context)
{
    return (context->iformat->flags & AVFMT_TS_DISCONT) != 0;
}

// Whether the demuxer is Matroska/WebM ("matroska,webm"): see getStreamFrames() and probeEnd() for the two cases where
// its duration and its end need it (listed in issue #335)
static bool
IsMatroska(const AVFormatContext* context)
{
    return std::strstr(context->iformat->name, "matroska") != nullptr;
}

// Flags added to AVFormatContext::flags for the lifetime of the object, then restored (R.1)
namespace {
class AddedFormatFlags
{
public:
    AddedFormatFlags(AVFormatContext* context,
                     int flags)
        : _context(context)
        , _flags(context->flags)
    {
        context->flags |= flags;
    }
    ~AddedFormatFlags() { _context->flags = _flags; }
    AddedFormatFlags(const AddedFormatFlags&) = delete;
    AddedFormatFlags& operator=(const AddedFormatFlags&) = delete;

private:
    AVFormatContext* _context;
    int _flags;
};
} // namespace

// Whether the input is seekable. In one that is not, a byte seek "succeeds" without moving (seek_frame_byte() ignores
// the result of avio_seek(), libavformat/seek.c:505-524 in FFmpeg n9.0.2 and n8.0.1): nothing that needs a seek back
// may read from it.
static bool
IsSeekableInput(const AVFormatContext* context)
{
    return context->pb && (context->pb->seekable & AVIO_SEEKABLE_NORMAL);
}

// The frame rate of a video stream: av_guess_frame_rate()'s, as in ffmpeg and ffplay (FFmpeg n9.0.2
// fftools/ffmpeg_demux.c:1085, fftools/ffplay.c:1910), except in a movie shorter than kShortMovieSeconds, where it is
// the average frame rate if the two are within kShortMovieRateTolerance (issue #518; a duration found from the
// timestamps or a stream, not estimated from the bit rate). There, the reader differs from the output rate of the
// ffmpeg CLI, whose filter graph keeps av_guess_frame_rate() (ffmpeg_demux.c:1085), but matches the rate its decoder
// gets, the average frame rate (ffmpeg_demux.c:1003-1007), and the container header. The rule is generic: it applies to
// every container, and was checked on short clips of FLV (where the two rates differ), and MP4, MOV, Matroska, MPEG-TS,
// MPEG-PS, NUT, AVI and WebM (where they are equal, so nothing changes). av_guess_frame_rate() gives
// AVStream::r_frame_rate (or the codec frame rate for a field rate, libavformat/avformat.c:807-828), which
// avformat_find_stream_info() estimates from the durations between the timestamps it reads, as the closest multiple of
// 1/12 fps below 30 fps (ff_rfps_calculate() and get_std_framerate(), libavformat/demux.c:2397-2443 and 2287-2303). In
// a short movie whose timestamps are rounded to a coarse time base (e.g. FLV, in milliseconds), the few durations give
// a nearby rate: 143/6 or 293/12 fps for 3 frames at 24 fps, 24000/1001 for 6 frames, 60000/1001 for 3 frames at 60
// fps. The average frame rate comes from the container header (e.g. the FLV onMetaData framerate,
// libavformat/flvdec.c:729-732) or from the frames read, which all the timestamps give, and is the same elsewhere (MP4,
// MOV, Matroska, MPEG-TS, MPEG-PS, NUT, AVI). A header rate stored as a decimal number (FLV: av_d2q(framerate, 1000),
// e.g. 989/33 for 30000/1001) is taken as the 1000/1001 rate that it rounds.
// 1 s: the measured cases are at most 10 frames at 24 fps (0.42 s); longer movies give av_guess_frame_rate() enough
// timestamps. 5 %: the largest measured difference is 293/12 against 24 fps (1.7 %), and a field rate (twice the frame
// rate) is far above it. 1e-4: av_d2q(framerate, 1000) is closer than that to the N * 1000/1001 rate it rounds.
static constexpr int64_t kShortMovieSeconds = 1;
static constexpr double kShortMovieRateTolerance = 0.05;
static constexpr double kNtscRateTolerance = 1e-4;
static AVRational
GuessFrameRate(AVFormatContext* context,
               AVStream* avstream)
{
    const AVRational guessed = av_guess_frame_rate(context, avstream, nullptr);
    const AVRational avg = avstream->avg_frame_rate;
    // (not a duration estimated from the bit rate, e.g. of an elementary stream, whose average frame rate is a default)
    const bool shortMovie = (context->duration != int64_t(AV_NOPTS_VALUE)) && (context->duration > 0) && (context->duration < kShortMovieSeconds * AV_TIME_BASE) &&
                            (context->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE);
    if (!shortMovie || (guessed.num <= 0) || (guessed.den <= 0) || (avg.num <= 0) || (avg.den <= 0) || (av_cmp_q(guessed, avg) == 0) ||
        (std::abs(av_q2d(av_div_q(guessed, avg)) - 1.) > kShortMovieRateTolerance)) {
        return guessed;
    }
    // (the nearest N * 1000/1001 rate, if avg is within 1/10000 of it)
    const int64_t n = std::llround(av_q2d(avg) * 1.001);
    if ((n > 0) && (n <= 1000) && (std::abs(av_q2d(avg) * 1.001 / double(n) - 1.) < kNtscRateTolerance)) {
        return AVRational { int(n * 1000), 1001 };
    }

    return avg;
}

// Raises the timestamp v to e (v may be AV_NOPTS_VALUE: none yet)
static void
raiseTs(int64_t& v,
        int64_t e)
{
    if ((v == int64_t(AV_NOPTS_VALUE)) || (e > v)) {
        v = e;
    }
}

// Whether a packet with the PTS pts is displayed more than half a frame (frameTicks / 2) before an earlier packet whose
// largest PTS is maxPts (false if either is AV_NOPTS_VALUE): a reordering (see packetsInPresentationOrder()), not a PTS
// that a muxer rounded differently from the one libavformat computed
static bool
DisplayedBefore(int64_t pts,
                int64_t maxPts,
                int64_t frameTicks)
{
    return (pts != int64_t(AV_NOPTS_VALUE)) && (maxPts != int64_t(AV_NOPTS_VALUE)) && ((maxPts - pts) * 2 > frameTicks);
}

// The number of index entries of the stream marked as discarded (AVINDEX_DISCARD_FRAME)
static int64_t
DiscardedIndexEntries(AVStream* avstream)
{
    int64_t discarded = 0;
    const int entries = avformat_index_get_entries_count(avstream);
    for (int i = 0; i < entries; ++i) {
        const AVIndexEntry* entry = avformat_index_get_entry(avstream, i);
        if (entry && (entry->flags & AVINDEX_DISCARD_FRAME)) {
            ++discarded;
        }
    }

    return discarded;
}

// Whether the frames with a negative timestamp at the start of the stream are an edit-list pre-roll, which is not
// displayed: the demuxer marks the index entries of the samples before the edit as AVINDEX_DISCARD_FRAME, and returns
// their packets with AV_PKT_FLAG_DISCARD (libavformat/mov.c:11680-11681 in FFmpeg n9.0.2), which libavcodec copies to
// their frames (libavcodec/decode.c:1584-1585) and then drops them (decode.c:463-466).
// In FFmpeg n8.0.1 and n9.0.2, only the MOV/MP4 demuxer does this (mov_fix_index(), libavformat/mov.c:4374 and 4567 in
// n9.0.2, gives the samples before the edit negative timestamps and that flag; also mov.c:6198 and 6262 for fragments);
// the flag is what tells, not the name of the demuxer (#341). Elsewhere, negative timestamps are frames to display. In
// particular, libavformat unwraps the timestamps of the streams with pts_wrap_bits < 63 (MPEG-TS and MPEG-PS: 33 bits,
// the default of avformat_new_stream(), libavformat/options.c:295, and mpegts.c:954; FLV: 32 bits, flvdec.c:208), and
// when the first timestamp is less than 60 s (or 1/8 of the range) before the wrap, it subtracts the wrap offset from
// the timestamps before the wrap, which become negative, as does AVStream::start_time (update_wrap_reference() and
// update_timestamps(), libavformat/demux.c:477-560 in FFmpeg 9.0 and 467-550 in 8.0; wrap_timestamp(), demux.c:53-66;
// with the correct_ts_overflow option, on by default, libavformat/options_table.h:83): these demuxers mark no index
// entry as discarded. The index entries and the timestamps read by the binary search of a seek are unwrapped in the
// same way (ff_wrap_timestamp(), libavformat/seek.c:126 and 286).
static bool
NegativeStartIsPreroll(AVStream* avstream)
{
    const int entries = avformat_index_get_entries_count(avstream);
    for (int i = 0; i < entries; ++i) {
        const AVIndexEntry* entry = avformat_index_get_entry(avstream, i);
        if (entry && (entry->flags & AVINDEX_DISCARD_FRAME)) {
            return true;
        }
    }

    return false;
}

// The palette side data (AV_PKT_DATA_PALETTE) of the first packet of each palette stream (AV_PIX_FMT_FLAG_PAL), by
// stream index (empty if none), for the streams found by avformat_find_stream_info(). Some demuxers attach the
// palette only to the first packet (see Stream::attachPalette()), which avformat_find_stream_info() read and
// buffered: a seek drops it, and it is not read again (ff_read_frame_flush(), FFmpeg n9.0.2
// libavformat/seek.c:716-744), so the first packets are read before anything seeks (only if the file has a palette
// stream; the next probes then seek, see probeStreamStart()). They come from that buffer, unless the palette stream
// starts late: then up to kMaxPackets packets are read from the file.
std::vector<std::vector<uint8_t>>
FFmpegFile::readFirstPalettes()
{
    std::vector<std::vector<uint8_t>> palettes(_context->nb_streams);
    std::vector<bool> pending(_context->nb_streams, false);
    int pendingStreams = 0;
    for (unsigned i = 0; i < _context->nb_streams; ++i) {
        const AVCodecParameters* par = _context->streams[i]->codecpar;
        const AVPixFmtDescriptor* desc = (par->codec_type == AVMEDIA_TYPE_VIDEO) ? av_pix_fmt_desc_get(AVPixelFormat(par->format)) : nullptr;
        if (desc && (desc->flags & AV_PIX_FMT_FLAG_PAL)) {
            pending[i] = true;
            ++pendingStreams;
        }
    }
    if (pendingStreams == 0) {
        return palettes;
    }
    _readAtOpen = true;
    MyAVPacket avPacket;
    for (int packets = 0; (pendingStreams > 0) && (packets < kMaxOpenScanPackets) && (av_read_frame(_context, avPacket.pkt()) >= 0); ++packets) {
        const int idx = avPacket->stream_index;
        // the streams found while reading (AVFMTCTX_NOHEADER, e.g. MPEG-TS) are not in palettes and pending
        if ((idx >= 0) && (size_t(idx) < pending.size()) && pending[idx]) {
            pending[idx] = false;
            --pendingStreams;
            Stream::keepPalette(*avPacket.pkt(), &palettes[idx]);
        }
        av_packet_unref(avPacket.pkt());
    }

    return palettes;
}

// get stream start time
// The frames are counted from it (AVStream::start_time: the first PTS of the stream). In a stream cut on an
// I-frame, the leading B-frames of an open GOP, which reference a frame before the cut, have a PTS before it:
// they are not counted (they cannot be decoded). In a stream cut in the middle of a GOP, the frames after it
// whose reference frames are cut are counted, and fail: they are on the time line of the stream (e.g. its
// audio), which a count from the first decodable frame would shift.
int64_t
FFmpegFile::getStreamStartTime(Stream& stream)
{
#if TRACE_FILE_OPEN
    std::cout << "      Determining stream start PTS:" << std::endl;
#endif

    MyAVPacket avPacket;

    // Read from stream. If the value read isn't valid, get it from the first frame in the stream that provides such a
    // value.
    int64_t startPTS = stream._avstream->start_time;
    int64_t startDuration = 0; // the duration of the packet of startPTS, if it was searched
#if TRACE_FILE_OPEN
    if (startPTS != int64_t(AV_NOPTS_VALUE)) {
        std::cout << "        Obtained from AVStream::start_time=";
    }
#endif

    // A negative start time is only an edit-list pre-roll, whose frames are not displayed, if the index marks discarded
    // samples (see NegativeStartIsPreroll()): otherwise it is the real start of the stream (e.g. an MPEG-TS whose
    // timestamps wrap, which libavformat unwraps to negative timestamps), and its frames are counted from it.
    const bool negativeStart = (startPTS != int64_t(AV_NOPTS_VALUE)) && (startPTS < 0) && !NegativeStartIsPreroll(stream._avstream);
    if ((startPTS < 0) && !negativeStart) {
#if TRACE_FILE_OPEN
        std::cout << "        Not specified by AVStream::start_time, searching frames..." << std::endl;
#endif

        // Seek 1st key-frame in video stream.
        stream.flushCodec();

        _readAtOpen = true;
        if (av_seek_frame(_context, stream._idx, startPTS, AVSEEK_FLAG_BACKWARD) >= 0) {

            // Read frames until we get one for the video stream that contains a valid PTS, among the first
            // kMaxOpenScanPackets packets of the file (issue #511: the whole file could be read). Each packet is
            // unreffed: av_read_frame() may overwrite the packet without unreffing it (ff_packet_list_get(),
            // libavformat/packet_list.c:95 in FFmpeg n9.0.2).
            for (int packets = 0; (packets < kMaxOpenScanPackets) && (readPacket(stream, avPacket.pkt()) >= 0); ++packets) {
                const bool inStream = (avPacket->stream_index == stream._idx);
                const int64_t pts = avPacket->pts;
                const int64_t duration = avPacket->duration;
                av_packet_unref(avPacket.pkt());
                if (!inStream) {
                    continue;
                }
                // Packet read for video stream. Get its PTS.
                startPTS = pts;
                startDuration = duration;

                // Loop will continue if the current packet doesn't end after 0
                if (startPTS + duration > 0) {
                    break;
                }
            }
        }
#if TRACE_FILE_OPEN
        else {
            std::cout << "          Seek error, aborted search" << std::endl;
        }
#endif

#if TRACE_FILE_OPEN
        if (startPTS != int64_t(AV_NOPTS_VALUE)) {
            std::cout << "        Found by searching frames=";
        }
#endif
    }

    // If we still don't have a valid initial PTS, assume 0. (This really shouldn't happen for any real media file, as
    // it would make meaningful playback presentation timing and seeking impossible.);
    // TP 162519 - We discard the samples with a negative timestamp to make mov64 match the Quick Time Player;
    // Video streams are usually inter-coded (most frames rely on other frames to be decoded). So, when such a stream
    // is trimmed those reference frames, even if not within the trimmed time range, have to be included in the output
    // in order for the video to be playable. These frames are assigned to a negative time-stamp;
    // Based on the experimental work we concluded that for the streams that have included frames which are assigned
    // to negative timestamps it doesn't make sense to pick a value grater than 0 for the first frame timestamp. The
    // first frame timestamp is going to match the packet which starts just before 0 and ends after 0 if that exists.
    // Otherwise it will be 0.
    // For more information please have a look at TP 162519
    // This only applies to edit-list pre-rolls (see NegativeStartIsPreroll()): another negative start time (e.g. of an
    // unwrapped MPEG-TS) is kept, and its frames are counted from it.
    const bool isStartPTSValid = negativeStart || (startPTS + startDuration > 0);
    if (!isStartPTSValid) {
#if TRACE_FILE_OPEN
        std::cout << "        Not found by searching frames, assuming ";
#endif
        startPTS = 0;
    }

#if TRACE_FILE_OPEN
    std::cout << startPTS << " ticks, " << double(startPTS) * double(stream._avstream->time_base.num) / double(stream._avstream->time_base.den) << " s" << std::endl;
#endif

    // The DTS of the first packet, for the FLV duration (see getStreamFrames()). With B-frames, read it
    // from the first packet. Some containers (AVI) have a DTS but no PTS: libavformat then gives the
    // packets of the frames that are not reordered (B-frames) a PTS equal to their DTS, and the
    // decoder gives the other frames the DTS of the packet after which they are output
    // (best_effort_timestamp, see demuxAndDecode()). With B-frames, the timestamps of the decoded
    // frames are thus delayed by the reordering delay, and the first decoded frame is not at the DTS
    // of the first packet: use its timestamp as the start.
    stream._startDTS = startPTS;
    if (stream._codecContext->has_b_frames > 0) {
        StreamStartProbe probe = probeStreamStart(stream);
        if (probe.ptsOnFirstPacketOnly) {
            // The PTS of the first packet was filled in by libavformat before it knew the decoding delay (see
            // probeStreamStart()). Only the packets that avformat_find_stream_info() read and buffered have it: a
            // seek drops them and closes the parser (ff_read_frame_flush(), FFmpeg n9.1 libavformat/seek.c:713-741),
            // and the packets read again are parsed with the delay known (demux.c:1060-1062, 1123-1155). Probe once
            // more (probeStreamStart() now seeks, since _readAtOpen is true); only if the second probe sees the same
            // timestamps is the stream refused (see FFmpegFile::FFmpegFile()).
            probe = probeStreamStart(stream);
            stream._ptsOnFirstPacketOnly = probe.ptsOnFirstPacketOnly;
        }
        const int64_t firstDTS = probe.firstDTS;
        const int64_t firstFramePTS = probe.firstFramePTS;
        if (firstDTS != int64_t(AV_NOPTS_VALUE) && (firstDTS <= startPTS)) {
            stream._startDTS = firstDTS;
        }
        // Only if the first decoded frame is within the reordering delay of the first packet: a later one is
        // after frames that cannot be decoded (e.g. an MPEG-PS cut in the middle of a GOP, whose first packets
        // have no PTS), and whether the decoder outputs it within the packets read depends on its threads.
        // Except in a stream without timestamps (see indexUntimedPackets()), whose packets are counted from the first
        // keyframe: the decoder may not output the pictures after it in decoding order that reference pictures before
        // it, e.g. the RASL pictures of an HEVC stream cut at an open-GOP CRA picture (H.265 8.1.3; hevc/hevcdec.c:
        // 3547-3553 in FFmpeg n9.0.2, 3552-3557 in n8.0.1), or the leading B-frames of an H.264 open GOP, which are
        // displayed before it. Each frame is placed at the DTS of the packet
        // after which the decoder outputs it, so that the first decoded frame comes later by the number of such
        // pictures, past the reordering delay (has_b_frames, also with frame threads): the stream starts at that frame,
        // and has that many frames less, as ffprobe -count_frames counts them (issue #492).
        const int64_t frameTicks = stream.frameTicks();
        const bool untimed = !stream._untimedPackets.empty();
        if ((firstFramePTS != int64_t(AV_NOPTS_VALUE)) && (firstDTS != int64_t(AV_NOPTS_VALUE)) &&
            (untimed || (firstFramePTS - firstDTS <= (stream._codecContext->has_b_frames + 1) * frameTicks))) {
#if TRACE_FILE_OPEN
            std::cout << "        Packets have no PTS, start from the first decoded frame=" << firstFramePTS << " ticks" << std::endl;
#endif
            if (untimed) {
                const int64_t notOutput = int64_t(stream.ptsToFrame(firstFramePTS)) - stream.ptsToFrame(firstDTS) - stream._codecContext->has_b_frames;
                if ((notOutput > 0) && (notOutput < stream._untimedFrames)) {
                    stream._untimedFrames -= notOutput;
                }
            }
            startPTS = firstFramePTS;
            stream._startFromDecodedFrame = true;
        }
    }

    return startPTS;
} // FFmpegFile::getStreamStartTime

// Whether pred holds for a packet of the stream among its next maxStreamPackets packets, read with readPacket(). At
// most kMaxOpenScanPackets packets of the file are read (e.g. for a still picture next to a long audio track).
template <class Pred>
bool
FFmpegFile::anyOfNextStreamPackets(const Stream& stream,
                                   int maxStreamPackets,
                                   Pred pred)
{
    MyAVPacket avPacket;
    for (int packets = 0; (maxStreamPackets > 0) && (packets < kMaxOpenScanPackets); ++packets) {
        if (readPacket(stream, avPacket.pkt()) < 0) {
            break;
        }
        const bool inStream = (avPacket->stream_index == stream._idx);
        const bool found = inStream && pred(*avPacket.pkt());
        av_packet_unref(avPacket.pkt());
        if (found) {
            return true;
        }
        if (inStream) {
            --maxStreamPackets;
        }
    }

    return false;
}

// Whether the timestamps of the frames of the stream may be those of other frames (Stream::_timestampsMayShift): in a
// format whose demuxer resumes reading anywhere after a seek (AVFMT_TS_DISCONT, e.g. MPEG-PS, MPEG-TS), if a demuxer
// packet holds several frames. The parser then splits it into frames, and only the frame in which it finds the start of
// the demuxer packet gets the timestamps of that packet (ff_fetch_timestamp(), libavcodec/parser.c:89-118 in FFmpeg
// n9.0.2, 84-113 in n8.0.1), which H.222.0 gives to the first frame that starts in it (section 2.4.3.7; a PTS is only
// needed every 0.7 s, section 2.7.4). libavformat counts the timestamps of the next frames from it, up to the next
// demuxer packet with a PTS (compute_pkt_fields(), libavformat/demux.c:1101-1145 in n9.0.2, 1085-1129 in n8.0.1). After
// a seek, the first packet read is often the end of a frame that started before the seek point: it gets the timestamps
// of the next frame, and the frames after it are one frame (or a part of a frame) off (e.g. a seek in an MPEG-PS gave
// the next or the previous frame, issue #436; the ffmpeg CLI with -ss lands on the same wrong frames). See
// Stream::armResync() and Stream::placeShiftedFrame().
// Decided at open, from the first kShiftScanPackets packets of the stream (see anyOfNextStreamPackets()), read with
// AVFMT_FLAG_NOFILLIN, so that libavformat leaves out the timestamps that it would compute for the other frames
// (compute_pkt_fields(), demux.c:997-998 in n9.0.2, 981-982 in n8.0.1; those of frames that are not reordered are
// interpolated, e.g. MPEG-4 Part 2 without B-frames): a frame without one is such a frame. Only the first packets
// decide: a damaged packet later in the file (e.g. a PES header without a PTS in an MPEG-TS whose PES packets each hold
// one frame) does not make the stream shift, and a file whose first pictures each fill a demuxer packet, but whose
// later pictures share them, is not taken as shifting (issue #481).
// (readPacket() reads as av_read_frame() here: Stream::_untimedPackets is empty, since libavformat computes the
// timestamps of the streams of these formats, e.g. the raw MPEG-4 Part 2 demuxer, which is AVFMT_TS_DISCONT and
// AVFMT_NOTIMESTAMPS (libavformat/m4vdec.c:77 and rawdec.h:58 in FFmpeg n9.0.2): their first packet has a timestamp,
// and indexUntimedPackets() does not index them)
static constexpr int kShiftScanPackets = 8;
bool
FFmpegFile::timestampsMayShift(const Stream& stream)
{
    if (!HasTsDiscontinuities(_context)) {
        return false;
    }
    if (!stream._untimedPackets.empty()) {
        return false; // (an input whose first packets have no timestamp: readPacket() would give them a DTS)
    }
    // A seek drops the packets that avformat_find_stream_info() kept, whose timestamps were filled in.
    if (seekToStreamStart(stream) < 0) {
        return false;
    }
    const AddedFormatFlags noFillIn(_context, AVFMT_FLAG_NOFILLIN);

    return anyOfNextStreamPackets(stream, kShiftScanPackets, [](const AVPacket& pkt) {
        return (pkt.pts == int64_t(AV_NOPTS_VALUE)) && (pkt.dts == int64_t(AV_NOPTS_VALUE));
    });
}

// The pairing of the field packets of a codec that codes the two fields of a frame separately (AV_CODEC_PROP_FIELDS,
// e.g. H.264 PAFF), whose decoder outputs a pair as one frame. The field packets are told by a parser of the codec
// (AVCodecParserContext::picture_structure), run on each packet (a complete frame or field): the parser of the demuxer
// (av_stream_get_parser()) may already have parsed the next packets, which it keeps in a queue (parse_packet(),
// demux.c:1173-1332 in n9.0.2). A codec without that property (e.g. HEVC, whose parser gives the picture structure of
// the SEI, hevc/parser.c:72 in n9.0.2) decodes each field as a frame: each of its packets is a frame here.
// As the decoder does (h264_field_start(), libavcodec/h264_slice.c:1573-1611 in n9.0.2, 1572-1610 in n8.0.1), a field
// is the second field of the pending one only if it has the other parity and the same frame number, which the parser
// tells by a field order (AVCodecParserContext::field_order, h264_parser.c:552-561 in n9.0.2, 547-556 in n8.0.1).
// Otherwise (a frame, or another field) the pending field is unmatched: the decoder does not output it.
namespace {
class FieldPairing
{
public:
    explicit FieldPairing(const AVCodecParameters* par)
        : _parser(nullptr, av_parser_close)
        , _parserContext(nullptr, [](AVCodecContext* c) { avcodec_free_context(&c); })
    {
        const AVCodecDescriptor* desc = avcodec_descriptor_get(par->codec_id);
        if (!desc || !(desc->props & AV_CODEC_PROP_FIELDS)) {
            return;
        }
        _parser.reset(av_parser_init(par->codec_id));
        _parserContext.reset(avcodec_alloc_context3(nullptr));
        if (!_parser || !_parserContext || (avcodec_parameters_to_context(_parserContext.get(), par) < 0)) {
            _parser.reset();
        } else {
            _parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
        }
    }

    // whether the packets can be fields (the codec codes fields, and has a parser)
    bool canHaveFields() const { return bool(_parser); }

    // The packet in decoding order after the previous ones given
    struct Picture
    {
        bool field; // a field, not a frame
        bool startsFrame; // a frame, or a first field
        bool endsFrame; // a frame, or a second field (a first field followed by a frame or another first field is
                        // unmatched)
    };
    Picture next(const AVPacket& pkt)
    {
        int structure = AV_PICTURE_STRUCTURE_FRAME;
        if (_parser) {
            uint8_t* out = nullptr;
            int outSize = 0;
            av_parser_parse2(_parser.get(), _parserContext.get(), &out, &outSize, pkt.data, pkt.size, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
            if ((_parser->picture_structure == AV_PICTURE_STRUCTURE_TOP_FIELD) || (_parser->picture_structure == AV_PICTURE_STRUCTURE_BOTTOM_FIELD)) {
                structure = _parser->picture_structure;
            }
        }
        const bool field = (structure != AV_PICTURE_STRUCTURE_FRAME);
        const bool pairedOrder = _parser && ((_parser->field_order == AV_FIELD_TT) || (_parser->field_order == AV_FIELD_BB));
        const bool secondField = pending() && field && (structure != _pendingField) && pairedOrder;
        const Picture picture { field, !secondField, !field || secondField };
        _pendingField = (field && !secondField) ? structure : AV_PICTURE_STRUCTURE_UNKNOWN;

        return picture;
    }

    // whether the last packet given is a first field, not yet paired
    bool pending() const { return _pendingField != AV_PICTURE_STRUCTURE_UNKNOWN; }

private:
    std::unique_ptr<AVCodecParserContext, void (*)(AVCodecParserContext*)> _parser;
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> _parserContext;
    // the parity of the pending first field (AV_PICTURE_STRUCTURE_TOP_FIELD or _BOTTOM_FIELD), or
    // AV_PICTURE_STRUCTURE_UNKNOWN if none
    int _pendingField = AV_PICTURE_STRUCTURE_UNKNOWN;
};
} // namespace

// What the first kFieldScanPackets packets of a stream with timestamps tell (see scanFieldPackets()).
// - fields: one of them is a field (see FieldPairing), so that the stream is field-coded (Stream::_fieldPackets).
// - atFrameTimes: every one of them is a field, and they pair (an unmatched field is allowed) with the second field of
//   each pair one frame time after the first one, within a quarter of a frame (fields at the field rate are half a
//   frame apart, a millisecond time base rounds by up to a tick). E.g. H.264 PAFF stream-copied to Matroska or MP4
//   from an elementary stream with -r (issue #336): the decoder outputs one frame for two field packets, i.e. at half
//   the rate of the timestamps, and ffprobe -count_frames counts these frames. The stream is then read at half the
//   frame rate, so that its frames are the decoded ones, each at the timestamp of its first field. Fields half a frame
//   apart (e.g. PAFF in MPEG-TS at the field rate) are not affected.
// Pairs in decoding order: with B-field pairs, the PTS of the two fields of a frame still follow each other.
// Not read for a stream that the parser found progressive at open (AV_FIELD_PROGRESSIVE), nor for one without a start
// time (an elementary stream: see indexUntimedPackets()). A stream whose first field comes after kFieldScanPackets
// packets is not found field-coded.
static constexpr int kFieldScanPackets = 16;
FFmpegFile::FieldScan
FFmpegFile::scanFieldPackets(const Stream& stream)
{
    FieldScan scan;
    FieldPairing fields(stream._avstream->codecpar);
    if (!fields.canHaveFields() || (stream._avstream->codecpar->field_order == AV_FIELD_PROGRESSIVE) ||
        (stream._avstream->start_time == int64_t(AV_NOPTS_VALUE)) || !IsSeekableInput(_context) || (seekToStreamStart(stream) < 0)) {
        return scan;
    }
    const int64_t frameTicks = stream.frameTicks();
    int64_t firstFieldTs = AV_NOPTS_VALUE; // the timestamp of the pending first field
    int pairs = 0;
    bool atFrameTimes = true;
    int streamPackets = 0;
    MyAVPacket avPacket;
    for (int packets = 0; (streamPackets < kFieldScanPackets) && (packets < kMaxOpenScanPackets); ++packets) {
        if (readPacket(stream, avPacket.pkt()) < 0) {
            break;
        }
        if (avPacket->stream_index == stream._idx) {
            ++streamPackets;
            const int64_t ts = PresentationTs(*avPacket.pkt());
            const FieldPairing::Picture picture = fields.next(*avPacket.pkt());
            scan.fields = scan.fields || picture.field;
            if (!picture.field || (ts == int64_t(AV_NOPTS_VALUE))) {
                atFrameTimes = false;
            } else if (picture.startsFrame) {
                firstFieldTs = ts;
            } else if (atFrameTimes) {
                // (integers: within a quarter of a frame of one frame time)
                atFrameTimes = 4 * std::abs((ts - firstFieldTs) - frameTicks) < frameTicks;
                ++pairs;
            }
        }
        av_packet_unref(avPacket.pkt());
    }
    scan.atFrameTimes = atFrameTimes && (pairs >= 2);

    return scan;
}

// Whether the demuxer read up to the end of the file (a packet read then may be the partial last packet of a truncated
// file, see demuxAndDecode())
static bool
DemuxerAtEnd(const AVFormatContext* context)
{
    AVIOContext* pb = context->pb;
    return pb && (avio_size(pb) > 0) && (avio_feof(pb) || (avio_tell(pb) >= avio_size(pb)));
}

// Whether the packets of a stream whose timestamps may shift (see timestampsMayShift()) are in presentation order: no
// packet among its first kOrderScanPackets has a PTS more than half a frame before that of an earlier packet (a PTS
// that a muxer rounded differently from the one libavformat computed is not a reordering). With B-frames, libavformat
// gives the packets of the B-frames, which are not delayed, PTS = DTS (compute_pkt_fields(),
// libavformat/demux.c:1131-1137 in FFmpeg n9.0.2, 1115-1121 in n8.0.1), before the PTS of the reference frame decoded
// before them. Without them (e.g. MPEG-1 without B-frames, or low-delay MPEG-2), the frames are displayed in decoding
// order. Read with anyOfNextStreamPackets(), from the start of the stream.
static constexpr int kOrderScanPackets = 64;
bool
FFmpegFile::packetsInPresentationOrder(const Stream& stream)
{
    if (seekToStreamStart(stream) < 0) {
        return false;
    }
    const int64_t ticks = stream.frameTicks();
    int64_t maxPts = AV_NOPTS_VALUE;
    const bool reordered = anyOfNextStreamPackets(stream, kOrderScanPackets, [&maxPts, ticks](const AVPacket& pkt) {
        if (pkt.pts == int64_t(AV_NOPTS_VALUE)) {
            return false;
        }
        if (DisplayedBefore(pkt.pts, maxPts, ticks)) {
            return true;
        }
        raiseTs(maxPts, pkt.pts);
        return false;
    });

    return !reordered;
}

// The next packet for demuxAndDecode(): readPacket()'s, except in a stream whose timestamps may shift and whose packets
// are in presentation order (Stream::_correctHighRuns), where a run of packets whose timestamps are one frame too high
// is corrected first (correctHighRun()). The packets of the stream read ahead for that are kept (Stream::_lookahead),
// and those of the other streams are dropped, as demuxAndDecode() drops them (after notePacketEnd()). *atEnd: the
// demuxer was at the end of the file when the packet was read (for the truncated last packet, see demuxAndDecode()).
int
FFmpegFile::readDecodePacket(Stream& stream,
                             AVPacket* pkt,
                             bool* atEnd)
{
    // pkt still holds the previous packet of demuxAndDecode() (avcodec_send_packet() took its own reference): neither
    // av_read_frame(), which needs a packet without data (libavformat/avformat.h:2390-2391 in FFmpeg n9.0.2) and
    // initializes it over its data (ff_read_packet(), demux.c:634-639; ff_packet_list_get(), packet_list.c:95), nor
    // av_packet_move_ref() unrefs it
    av_packet_unref(pkt);
    if (!stream._correctHighRuns) {
        assert(stream._lookahead.empty());
        const int res = readPacket(stream, pkt);
        *atEnd = DemuxerAtEnd(_context);
        return res;
    }
    if (stream._lookahead.empty()) {
        const int res = readPacket(stream, pkt);
        *atEnd = DemuxerAtEnd(_context);
        if ((res < 0) || (pkt->stream_index != stream._idx)) {
            return res;
        }
        if (!stream.pushLookahead(pkt, *atEnd)) {
            return 0; // out of memory: pkt is given as it is
        }
    }
    if (!stream._lookahead.front().checked) {
        correctHighRun(stream);
    }
    Stream::LookaheadPacket& front = stream._lookahead.front();
    av_packet_move_ref(pkt, front.pkt.get());
    *atEnd = front.atEnd;
    stream._lookahead.pop_front();
    const int64_t ts = DecodingTs(*pkt);
    if (ts != int64_t(AV_NOPTS_VALUE)) {
        stream._lastDeliveredTs = ts;
    }

    return 0;
}

// The first packet of Stream::_lookahead, before demuxAndDecode() gets it, in a stream whose timestamps may shift (see
// timestampsMayShift()) and whose packets are in presentation order (Stream::_correctHighRuns).
// Cause (issue #481): a frame whose end the parser finds in the next demuxer packet gets the timestamps of that packet,
// which belong to the first frame that starts in it (H.222.0 section 2.4.3.7), the next frame in decoding order
// (ff_fetch_timestamp(), libavcodec/parser.c:89-118 in FFmpeg n9.0.2); libavformat counts the timestamps of the next
// frames from them, up to the next demuxer packet with timestamps (compute_pkt_fields(), libavformat/demux.c:1101-1145
// in n9.0.2, 1085-1129 in n8.0.1). The DTS then skip a frame, stay one frame too high, and the next PTS repeats the DTS
// before it (e.g. 56, 58, 59, ..., 66, 66, 67).
// Detection: the packet is one frame duration after the last packet given (Stream::_lastDeliveredTs) plus one, and a
// later packet, within kResyncSeconds (a PTS comes every 0.7 s at most, H.222.0 section 2.7.4) and after packets one
// frame duration apart, repeats the timestamp of the one before it; the distances are compared in ticks, within half
// a frame. The run then gets one frame less (DTS and PTS).
// Not in a part of the stream that is not in presentation order (issue #517): if a packet of the run, or the packet
// that repeats its timestamp, is displayed before an earlier packet of the run (DisplayedBefore(): a B-frame, to which
// libavformat gives PTS = DTS, compute_pkt_fields(), libavformat/demux.c:1131-1140 in n9.0.2), the run is kept as it
// is. (The PTS of the frames of MPEG-1 without B-frames are one frame after their DTS: the decoder delay of MPEG-1,
// whose sequence header has no low_delay flag, so a PTS that differs from its DTS does not tell a B-frame.) The first
// packets of the stream are in presentation order (packetsInPresentationOrder()), but B-frames may come later (e.g.
// two parts joined). The decision only depends on the packets of the run, so that a run is corrected or not whatever
// was read before.
// Limit: only the packets with a PTS are compared. Inside a run, these are the first packet, whose PTS is that of the
// next picture in decoding order (borrowed from the demuxer packet, see above), and the packet that repeats a
// timestamp, which starts a demuxer packet; the reference frames between them get no PTS (presentation delayed,
// demux.c:1103-1127). So in a part with B-frames, a reordering is seen only if the first packet borrowed the PTS of a
// reference frame, and a run whose other packets carry no PTS is lowered as without B-frames. The joined clip of the
// tests (240 frames without B-frames, then 120 with) has 3 runs lowered, all in the part without B-frames; in the part
// with B-frames, its one candidate run was kept (DisplayedBefore()), so a run lowered in a part with B-frames is not
// tested.
// A run that lasts up to the end of the file is lowered too (see below). Limits: anything else (a real gap, another
// skip) is kept as it is. The ffmpeg CLI decodes in order and numbers the frames as they come (-vf setpts=N, as the
// references of the tests). With B-frames, Stream::placeShiftedFrame() corrects the timestamps that are too low
// instead.
void
FFmpegFile::correctHighRun(Stream& stream)
{
    std::deque<Stream::LookaheadPacket>& q = stream._lookahead;
    q.front().checked = true;
    // A run that a seek lands in is not corrected (_lastDeliveredTs is unknown after a seek): decode() seeks
    // kSeekBackSeconds before the requested frame (Stream::seekTs()), more than a run lasts (at most kResyncSeconds).
    static_assert(Stream::kSeekBackSeconds > Stream::kResyncSeconds, "a seek must land before the run of the requested frame");
    // The number of frame durations (0, 1 or 2) that the distance d in ticks is within half a frame of, -1 if none
    const int64_t ticks = stream.frameTicks();
    auto frameSteps = [ticks](int64_t d) -> int {
        for (int k = 0; k <= 2; ++k) {
            if (std::abs(d - k * ticks) * 2 < ticks) {
                return k;
            }
        }
        return -1;
    };
    const int64_t skipTs = DecodingTs(*q.front().pkt);
    if ((skipTs == int64_t(AV_NOPTS_VALUE)) || (stream._lastDeliveredTs == int64_t(AV_NOPTS_VALUE)) ||
        (frameSteps(skipTs - stream._lastDeliveredTs) != 2)) {
        return;
    }
    // (the largest PTS of the packets of the run so far, see DisplayedBefore())
    int64_t maxPts = q.front().pkt->pts;
    const int64_t window = stream.secondsToTicks(Stream::kResyncSeconds);
    int64_t prevTs = skipTs;
    // Lowers the run q[0], ..., q[n - 1] by one frame (DTS and PTS)
    auto lowerRun = [&q, ticks](size_t n) {
        for (size_t j = 0; j < n; ++j) {
            AVPacket* p = q[j].pkt.get();
            if (p->dts != int64_t(AV_NOPTS_VALUE)) {
                p->dts -= ticks;
            }
            if (p->pts != int64_t(AV_NOPTS_VALUE)) {
                p->pts -= ticks;
            }
        }
    };
    MyAVPacket avPacket;
    for (size_t i = 1;; ++i) {
        while (i == q.size()) {
            const int res = readPacket(stream, avPacket.pkt());
            if (res == AVERROR_EOF) {
                // A run that lasts up to the end of the file (at least two packets one frame apart, within the window
                // and in presentation order, as checked below): no later PTS repeats a timestamp, but the last frames
                // are one frame late all the same, as the timestamps of the demuxer packets show at open (a 128x128
                // VOB without B-frames, issue #336: frames 30-40 showed the previous picture, and the count was 41,
                // see shiftedStreamLastDts()). A real one-frame gap in the last second of such a file is lowered too:
                // the frames then follow each other, as the ffmpeg CLI decodes them in order.
                if (i >= 2) {
                    lowerRun(i);
                }
                return;
            }
            if (res < 0) {
                // A read error, which demuxAndDecode() gets with the next read if it persists: a transient one is
                // lost, which gives no wrong frame.
                return;
            }
            const bool atEnd = DemuxerAtEnd(_context);
            if (avPacket->stream_index != stream._idx) {
                notePacketEnd(stream, *avPacket.pkt());
                av_packet_unref(avPacket.pkt());
                continue;
            }
            if (!stream.pushLookahead(avPacket.pkt(), atEnd)) {
                av_packet_unref(avPacket.pkt());
                return;
            }
        }
        const int64_t ts = DecodingTs(*q[i].pkt);
        if ((ts == int64_t(AV_NOPTS_VALUE)) || DisplayedBefore(q[i].pkt->pts, maxPts, ticks)) {
            return;
        }
        if (q[i].pkt->pts != int64_t(AV_NOPTS_VALUE)) {
            raiseTs(maxPts, q[i].pkt->pts);
        }
        const int step = frameSteps(ts - prevTs);
        if (step == 0) {
            // q[i] repeats the timestamp of q[i - 1]: the run q[0], ..., q[i - 1] is one frame too high
            lowerRun(i);
            q[i].checked = true;
            return;
        }
        if (step != 1) {
            return; // (q[i] is checked when it comes first)
        }
        q[i].checked = true; // (one frame after the packet before it: not the start of a run)
        if (ts - skipTs >= window) {
            return;
        }
        prevTs = ts;
    }
}

// Whether pkt, read from the start of the file, continues the packets of the stream streamIdx found so far to be the
// bytes of the file, back to back (Stream::_bytePackets, see getStreamFrames()): it is a keyframe of that stream, it
// starts where the previous one ends (the first one must have a position), at its own position if it has one, and its
// DTS is larger. The packets of another stream break it.
// This depends on the positions that the demuxer gives. The image pipe demuxer reads 4096-byte chunks (it sets the
// position of each chunk, libavformat/img2dec.c:452-458 in FFmpeg n9.0.2) and lets the parser split them
// (AVSTREAM_PARSE_FULL, img2dec.c:200), so a packet gets the position of the chunk that started since the previous
// packet, or none (demux.c:1290; ff_fetch_timestamp(), libavcodec/parser.c:89-118): read without a seek, the packets
// get the positions of chunks (0, 8192, ... for 9 KB images), which are not their starts, and this test fails; read
// after a seek (getStreamFrames() reads after one: its seek to the last keyframe, or seekToStreamStart()), the first
// packet gets the position of the seek, and the next ones none, and it holds. Checked with FFmpeg n9.0.2 (n8.0.1: by
// CI). If the positions changed, the table would not be built, and the seeks would decode from the start of the file
// again, as the PNG pipe checks of the tests would show (--order-no-start-seek). Every seek to a position of the table
// also checks the packet it reads (seekToBytePacket()).
bool
FFmpegFile::ContinuesBytePackets(const std::vector<Stream::BytePacket>& packets,
                                 const AVPacket& pkt,
                                 int streamIdx)
{
    const int64_t pos = packets.empty() ? pkt.pos : (packets.back().pos + packets.back().size);

    return (pkt.stream_index == streamIdx) && (pkt.flags & AV_PKT_FLAG_KEY) && (pos >= 0) &&
           ((pkt.pos < 0) || (pkt.pos == pos)) && (pkt.dts != int64_t(AV_NOPTS_VALUE)) &&
           (packets.empty() || (pkt.dts > packets.back().dts));
}

// Seeks to read the first packets of the stream again, never with AVSEEK_FLAG_FRAME, which makes some demuxers (FLV)
// read the file from its start. In a format whose demuxer resumes reading anywhere (AVFMT_TS_DISCONT, e.g. MPEG-TS,
// MPEG-PS) and that allows byte seeks (not AVFMT_NO_BYTE_SEEK), to byte 0, which needs no binary search on the
// timestamps (ff_seek_frame_binary(), libavformat/seek.c:290-358 in FFmpeg n9.0.2 and n8.0.1); otherwise to the start
// time, or to byte 0 if it is unknown (e.g. in elementary streams). Sets _readAtOpen. Returns av_seek_frame()'s result.
int
FFmpegFile::seekToStreamStart(const Stream& stream)
{
    _readAtOpen = true;
    const bool byBytes = (stream._avstream->start_time == int64_t(AV_NOPTS_VALUE)) ||
                         (HasTsDiscontinuities(_context) && !(_context->iformat->flags & AVFMT_NO_BYTE_SEEK));
    return byBytes ? av_seek_frame(_context, -1, 0, AVSEEK_FLAG_BYTE) : av_seek_frame(_context, stream._idx, stream._avstream->start_time, AVSEEK_FLAG_BACKWARD);
}

// A stream whose packets have no timestamps at all, in a format without timestamps (AVFMT_NOTIMESTAMPS): e.g. raw
// H.264 and HEVC elementary streams, whose missing timestamps libavformat does not compute, unlike those of the other
// raw streams (compute_pkt_fields(), libavformat/demux.c:993-995 and 1101-1102 in FFmpeg n9.0.2, 977-979 and 1085-1086
// in n8.0.1). Neither the duration nor the timestamps then give the number of frames (it was 1), and libavformat cannot
// seek in it: its generic index (demux.c:1670-1673 in n9.0.2, 1640-1643 in n8.0.1) refuses entries without a timestamp
// (ff_add_index_entry(), libavformat/seek.c:76-77 in n9.0.2 and n8.0.1). The ffmpeg CLI gives each packet without a
// DTS the DTS of the previous one plus its duration (ist_dts_update(), fftools/ffmpeg_demux.c:316-372 in n9.0.2,
// 305-361 in n8.0.1), and ffprobe -count_frames counts the decoded frames.
// Every packet of the stream is read once, at open, from the first keyframe (the packets before it cannot be decoded,
// and are skipped, as a stream copy by the ffmpeg CLI does without -copyinkf): its byte position and the rank of its
// frame are recorded (Stream::_untimedPackets), and each keyframe is added to the index at the timestamp of its rank,
// which libavformat's generic seek then uses (seek_frame_generic(), libavformat/seek.c:526-595 in n9.0.2 and n8.0.1).
// readPacket() gives every packet read the DTS of its rank, found from its position: the frames are then placed as
// those of packets with a DTS and no PTS (e.g. AVI, see getStreamStartTime()). A raw parser gives a packet the position
// of the start of its frame (demux.c:1290-1294 in n9.0.2, 1264-1268 in n8.0.1), which is the same after a seek.
// A packet is a frame, or a field (see FieldPairing): the two fields of a frame have the same rank.
// Not applied if the stream has a start time, a packet has no position, or the first packet has a timestamp (e.g.
// MPEG-1/2, MPEG-4 Part 2 or MJPEG elementary streams, whose timestamps libavformat computes).
void
FFmpegFile::indexUntimedPackets(Stream& stream)
{
    // (a stream with timestamps has a start time: nothing is read for it, so that probeStreamStart() still reads the
    // packets that avformat_find_stream_info() kept)
    // (nothing is read from an input that is not seekable, see IsSeekableInput())
    if (!(_context->iformat->flags & AVFMT_NOTIMESTAMPS) || (stream._avstream->start_time != int64_t(AV_NOPTS_VALUE)) ||
        !IsSeekableInput(_context)) {
        return;
    }
    if (seekToStreamStart(stream) < 0) {
        return;
    }
    FieldPairing fields(stream._avstream->codecpar);
    std::vector<Stream::UntimedPacket> packets; // (strictly increasing positions: readPacket() searches them)
    std::vector<size_t> keyframes; // the packets (indexes in packets) that start the frame of a keyframe
    int64_t frames = 0; // the frames complete so far: the rank of the next one
    // An unmatched field (see FieldPairing) is not displayed: it is not counted, and has the rank of the next picture.
    // Not followed: the decoder displays unmatched fields if several follow each other (h264_slice.c:1687 in n9.0.2,
    // 1682 in n8.0.1).
    bool fieldPackets = false; // (Stream::_fieldPackets)
    MyAVPacket avPacket;
    bool untimed = true;
    while (untimed && (av_read_frame(_context, avPacket.pkt()) >= 0)) {
        if (avPacket->stream_index == stream._idx) {
            untimed = (avPacket->pts == int64_t(AV_NOPTS_VALUE)) && (avPacket->dts == int64_t(AV_NOPTS_VALUE)) && (avPacket->pos >= 0) &&
                      (packets.empty() || (avPacket->pos > packets.back().pos));
            if (untimed && (!packets.empty() || (avPacket->flags & AV_PKT_FLAG_KEY))) {
                const FieldPairing::Picture picture = fields.next(*avPacket.pkt());
                fieldPackets = fieldPackets || picture.field;
                // (one index entry per rank: an unmatched field has the rank of the next picture)
                if (picture.startsFrame && (avPacket->flags & AV_PKT_FLAG_KEY) && (keyframes.empty() || (packets[keyframes.back()].rank < frames))) {
                    keyframes.push_back(packets.size());
                }
                packets.push_back({ avPacket->pos, frames });
                if (picture.endsFrame) {
                    ++frames;
                }
            }
        }
        av_packet_unref(avPacket.pkt());
    }
    if (!untimed || (frames == 0)) {
        return;
    }
    for (size_t i : keyframes) {
        if (packets[i].rank < frames) { // (not a last field that is unmatched)
            av_add_index_entry(stream._avstream, packets[i].pos, stream.untimedPacketDts(packets[i].rank), 0, 0, AVINDEX_KEYFRAME);
        }
    }
    stream._fieldPackets = fieldPackets;
    stream._untimedPackets = std::move(packets);
    stream._untimedFrames = frames;
    stream._seekFallsBackToStart = true;
}

// The pixel format that the decoder of the stream outputs, which may have an alpha channel that the stream parameters
// do not have: the parameters of an HEVC stream with an alpha layer (an auxiliary layer) are those of its base layer
// (e.g. yuv420p, from the SPS of the extradata, FFmpeg n9.1 libavcodec/hevc/hevcdec.c:4070-4098), and
// avformat_find_stream_info() decodes nothing once they are known (libavformat/demux.c:2222-2225), but the decoder
// selects the alpha format (e.g. yuva420p) from the first slice (get_format() offers it first, hevcdec.c:592-596 and
// 737-739, and the decoders' callback, FFmpeg::firstSoftwarePixelFormat(), takes it, #642), and the decoded frames
// have alpha, as ffmpeg and ffplay show. As avformat_find_stream_info() does (demux.c:2193-2219), the first packet of
// the stream is sent to a single-threaded decoder, but without skip_frame = AVDISCARD_ALL: with it, FFmpeg 9.1's
// decoder sets its parameters from the slice header without decoding the picture (FF_CODEC_CAP_SKIP_FRAME_FILL_PARAM,
// export_stream_params_from_slice(), hevcdec.c:3900-3933), but FFmpeg 8 and 9.0 skip every NAL unit (n8.0.1
// hevcdec.c:3769-3770, n9.0 :3766-3767) and select no format (#642). So the first picture is decoded, once per
// open of a stream with layers. This does not depend on the codec: the pixel format is the decoder's. The demuxer is
// read (_readAtOpen), so this is done after the other probes of the stream, which read the packets that
// avformat_find_stream_info() kept (see probeStreamStart()). The seek to the start may read much of a file without an
// index (e.g. a Matroska file without cues), so this is only done for a stream that has more layers than one: the
// alpha layer is a layer. The decoder exports them, from the extradata or the parameters read by
// avformat_find_stream_info() (FFmpeg::decoderLayers(): informational after the open, which is enough to decide
// whether to probe); a decoder that exports none has one layer. A VPS that is only in-band (no extradata in the
// container, e.g. MPEG-TS) is in the extradata that avformat_find_stream_info() extracts from the first packets
// (extract_extradata, libavformat/demux.c:1472-1480), which the decoder is opened with. Returns the opened decoder's
// format otherwise, or if this fails.
AVPixelFormat
FFmpegFile::decoderPixelFormat(const Stream& stream)
{
    const AVPixelFormat opened = stream._codecContext->pix_fmt;
    if (FFmpeg::decoderLayers(stream._codecContext).value_or(0) < 2) {
        return opened;
    }
    const AVPixelFormat probed = probeDecoderPixelFormat(stream, stream._videoCodec);

    return (probed != AV_PIX_FMT_NONE) ? probed : opened;
}

// The pixel format that codec, a decoder of the stream's codec, outputs for the first packet of the stream (see
// decoderPixelFormat()), or AV_PIX_FMT_NONE if this fails.
AVPixelFormat
FFmpegFile::probeDecoderPixelFormat(const Stream& stream,
                                    const AVCodec* codec)
{
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx) {
        return AV_PIX_FMT_NONE;
    }
    AVPixelFormat pixFmt = AV_PIX_FMT_NONE;
    ctx->thread_count = 1;
    ctx->get_format = FFmpeg::firstSoftwarePixelFormat;
    ctx->pkt_timebase = stream._avstream->time_base; // (as OpenVideoDecoder())
    if ((avcodec_parameters_to_context(ctx, stream._avstream->codecpar) >= 0) && (avcodec_open2(ctx, codec, nullptr) >= 0) &&
        (seekToStreamStart(stream) >= 0)) {
        MyAVPacket avPacket;
        AVFrame* avFrame = av_frame_alloc();
        for (int packets = 0; avFrame && (packets < kMaxOpenScanPackets) && (readPacket(stream, avPacket.pkt()) >= 0); ++packets) {
            const bool inStream = (avPacket->stream_index == stream._idx);
            const int sent = inStream ? avcodec_send_packet(ctx, avPacket.pkt()) : AVERROR(EAGAIN);
            av_packet_unref(avPacket.pkt());
            if (!inStream) {
                continue;
            }
            if ((sent >= 0) && (avcodec_receive_frame(ctx, avFrame) >= 0)) {
                pixFmt = AVPixelFormat(avFrame->format);
            } else if (ctx->pix_fmt != AV_PIX_FMT_NONE) {
                pixFmt = ctx->pix_fmt;
            }
            break;
        }
        av_frame_free(&avFrame);
    }
    avcodec_free_context(&ctx);

    return pixFmt;
}

int
FFmpegFile::readPacket(const Stream& stream,
                       AVPacket* pkt)
{
    for (;;) {
        const int res = av_read_frame(_context, pkt);
        if ((res >= 0) && (pkt->stream_index == stream._idx) && (stream._byteSeekShift != 0)) {
            // (after a seek to a byte position of Stream::_bytePackets, see seek())
            if (pkt->dts != int64_t(AV_NOPTS_VALUE)) {
                pkt->dts += stream._byteSeekShift;
            }
            if (pkt->pts != int64_t(AV_NOPTS_VALUE)) {
                pkt->pts += stream._byteSeekShift;
            }
        }
        if ((res < 0) || (pkt->stream_index != stream._idx) || stream._untimedPackets.empty() ||
            (pkt->pts != int64_t(AV_NOPTS_VALUE)) || (pkt->dts != int64_t(AV_NOPTS_VALUE))) {
            return res;
        }
        const std::vector<Stream::UntimedPacket>& packets = stream._untimedPackets;
        const auto it = std::lower_bound(packets.begin(), packets.end(), pkt->pos,
                                         [](const Stream::UntimedPacket& p, int64_t pos) { return p.pos < pos; });
        if ((it != packets.end()) && (it->pos == pkt->pos)) {
            pkt->dts = stream.untimedPacketDts(it->rank);
            return res;
        }
        if (pkt->pos >= packets.front().pos) {
            return res; // (not a packet read at open: left without a timestamp)
        }
        av_packet_unref(pkt); // before the first keyframe
    }
}

// Read the first packets of the stream (from the start time, seeking if anything was read since
// avformat_find_stream_info()), for a stream whose decoder delays frames (has_b_frames > 0):
// - firstDTS: the DTS of the first packet;
// - firstFramePTS: if the first packet has a DTS but no PTS (e.g. AVI), the timestamp of the first decoded
//   frame (best_effort_timestamp), else AV_NOPTS_VALUE;
// - ptsOnFirstPacketOnly: the first packet has PTS == DTS, and a next one a DTS but no PTS. The decoding delay
//   is then learned from the decoder, not the parser, in a container without PTS (e.g. MPEG-1 in AVI, whose
//   sequence header has no low_delay flag: the parser only reads it in the MPEG-2 sequence extension, FFmpeg
//   n9.1 libavcodec/mpegvideo_parser.c:164, and the decoder sets has_b_frames, n9.1 libavcodec/mpeg12dec.c:949;
//   or VC-1/WMV3 in AVI). libavformat filled in PTS = DTS on the first packet, as for a frame that is not delayed,
//   before it knew the delay, and gives the next delayed frames none (n9.1 libavformat/demux.c:1123-1170): the
//   first frame would be one frame before the next ones, which are at the DTS of the packet after which they are
//   output, and a frame time would have no frame.
FFmpegFile::StreamStartProbe
FFmpegFile::probeStreamStart(Stream& stream)
{
    StreamStartProbe probe;

    stream.flushCodec();
    // If nothing was read or sought since avformat_find_stream_info(), the first packets are those it kept,
    // from the start of the file: no seek is needed. Otherwise, seek to the start (seekToStreamStart()).
    if (_readAtOpen && (seekToStreamStart(stream) < 0)) {
        return probe;
    }
    _readAtOpen = true;
    MyAVPacket avPacket;
    AVFrame* avFrame = av_frame_alloc();
    bool firstPacket = true;
    bool eof = false;
    // Enough packets for the decoder to output a frame (its delay, with frame threads), but bounded. At most
    // kMaxOpenScanPackets packets of the file are read (e.g. a still picture whose decoder waits for the next one, next
    // to a long audio track, issue #511): reaching that bound is taken as the end of the stream, and the decoder is
    // drained, which gives the frames that it holds, so that the first decoded frame is still known (the start of the
    // stream, see getStreamStartTime()).
    int packetsLeft = stream.getCodecDelay() + 16;
    int filePackets = 0;
    while (avFrame && !eof && (packetsLeft > 0)) {
        int res = AVERROR_EOF;
        if (filePackets < kMaxOpenScanPackets) {
            ++filePackets;
            res = readPacket(stream, avPacket.pkt());
        }
        if (res < 0) {
            eof = true;
        } else if (avPacket->stream_index != stream._idx) {
            av_packet_unref(avPacket.pkt());
            continue;
        } else if (firstPacket) {
            firstPacket = false;
            probe.firstDTS = avPacket->dts;
            if ((avPacket->pts != int64_t(AV_NOPTS_VALUE)) || (avPacket->dts == int64_t(AV_NOPTS_VALUE))) {
                // the packets have a PTS (or no timestamp at all): nothing to decode, unless only the first one has
                // a PTS (see above)
                const bool ptsIsDts = (avPacket->pts != int64_t(AV_NOPTS_VALUE)) && (avPacket->pts == avPacket->dts);
                av_packet_unref(avPacket.pkt());
                // (a next packet with a DTS and no PTS)
                const auto lacksPts = [](const AVPacket& pkt) {
                    return (pkt.pts == int64_t(AV_NOPTS_VALUE)) && (pkt.dts != int64_t(AV_NOPTS_VALUE));
                };
                probe.ptsOnFirstPacketOnly = ptsIsDts && anyOfNextStreamPackets(stream, packetsLeft, lacksPts);
                break;
            }
        }
        if (firstPacket) {
            break; // no packet in the stream
        }
        --packetsLeft;
        if (!eof) {
            stream.attachPalette(avPacket.pkt());
        }
        res = avcodec_send_packet(stream._codecContext, eof ? nullptr : avPacket.pkt());
        av_packet_unref(avPacket.pkt());
        if ((res < 0) && (res != AVERROR(EAGAIN)) && (res != AVERROR_INVALIDDATA)) {
            break;
        }
        if (avcodec_receive_frame(stream._codecContext, avFrame) >= 0) {
            probe.firstFramePTS = avFrame->best_effort_timestamp;
            break;
        }
    }
    av_frame_free(&avFrame);
    stream.flushCodec();

    return probe;
} // FFmpegFile::probeStreamStart

// The number of frames of the stream that are not displayed (marked as discarded in the index, e.g. by an
// MOV/MP4 edit list).
int64_t
FFmpegFile::getDiscardedFrames(Stream& stream)
{
    return DiscardedIndexEntries(stream._avstream);
}


// Whether the data of an FLV video tag (dataSize >= 1 bytes) is a video frame, not a sequence header, an end of
// sequence or a command (legacy and enhanced FLV).
static bool
isFlvVideoFrame(const unsigned char* d,
                int64_t dataSize)
{
    if (((d[0] >> 4) & 7) == 5) {
        return false; // video info/command frame
    }
    if (d[0] & 0x80) {
        // enhanced FLV: the packet type is in the low 4 bits (1: coded frames, 3: coded frames without composition
        // time)
        return ((d[0] & 0x0f) == 1) || ((d[0] & 0x0f) == 3);
    }
    const int codecId = d[0] & 0x0f;
    if ((codecId == 7) || (codecId == 12)) { // AVC, HEVC: the AVC packet type (1: NAL units)
        return (dataSize >= 2) && (d[1] == 1);
    }

    return true;
}

// Whether h is the header of an FLV tag of tagSize bytes (the previous tag size that follows the tag): an audio (8),
// video (9) or script data (18) tag, whose data size is tagSize - 11
static bool
isFlvTagHeader(const unsigned char* h,
               int64_t tagSize)
{
    const int type = h[0] & 0x1f;

    return ((type == 8) || (type == 9) || (type == 18)) && (int64_t(AV_RB24(h + 1)) + 11 == tagSize);
}

// The start of the last tags of an FLV file (at most kMaxTags tags, and at least kMinVideoTags video tags if
// possible), found by walking back from the end with the size of the previous tag, which follows each tag, so
// that the demuxer does not have to resync. The last bytes of the file are read at once (256 kB), and more if
// needed (only the extra bytes), up to maxBytes in all. Each tag header is checked (type, data size): -1 if the
// last tag is not valid (e.g. a truncated file).
static int64_t
FlvLastTagsStart(AVIOContext* pb,
                 int64_t size,
                 int64_t maxBytes)
{
    const int kMaxTags = 64;
    const int kMinVideoTags = 8;
    const int kMinFrameTags = 2;
    const int64_t firstTag = 13; // after the 9-byte header and the first previous tag size
    std::vector<unsigned char> data; // the bytes [begin, size) of the file
    int64_t begin = size;
    int64_t start = -1;
    for (int64_t window = int64_t(1) << 18; begin > firstTag; window *= 4) {
        const int64_t newBegin = (std::max)(firstTag, size - (std::min)(window, maxBytes));
        if (newBegin >= begin) {
            break; // maxBytes reached
        }
        std::vector<unsigned char> more(size_t(begin - newBegin));
        if ((avio_seek(pb, newBegin, SEEK_SET) < 0) || (avio_read(pb, more.data(), (int)more.size()) != (int)more.size())) {
            return -1;
        }
        data.insert(data.begin(), more.begin(), more.end());
        begin = newBegin;
        auto at = [&data, begin](int64_t pos) -> const unsigned char* { return &data[size_t(pos - begin)]; };
        int64_t tag = size;
        int videoTags = 0;
        int tags = 0;
        start = -1;
        // At most kMaxTags tags, unless fewer than kMinFrameTags video frames were found (e.g. a low frame
        // rate with audio: the last tags are audio, and the AVC end of sequence).
        for (; ((tags < kMaxTags) || (videoTags < kMinFrameTags)) && (tag - 4 >= begin); ++tags) {
            const unsigned char* p = at(tag - 4);
            const int64_t previousTagSize = AV_RB32(p);
            const int64_t tagStart = tag - 4 - previousTagSize;
            if ((previousTagSize < 11) || (tagStart < firstTag)) {
                if (tag == size) {
                    return -1; // the last tag is not valid
                }
                break;
            }
            if (tagStart < begin) {
                if (tag == size) {
                    // A last tag larger than the bytes read: check its header before reading more (the previous
                    // tag size of a truncated file may be anything).
                    unsigned char header[4];
                    if ((avio_seek(pb, tagStart, SEEK_SET) < 0) || (avio_read(pb, header, 4) != 4) || !isFlvTagHeader(header, previousTagSize)) {
                        return -1;
                    }
                }
                break;
            }
            const unsigned char* t = at(tagStart);
            if (!isFlvTagHeader(t, previousTagSize)) {
                if (tag == size) {
                    return -1; // the last tag is not valid
                }
                break;
            }
            const int64_t dataSize = previousTagSize - 11;
            if (((t[0] & 0x1f) == 9) && (dataSize >= 1) && isFlvVideoFrame(t + 11, dataSize)) {
                ++videoTags;
            }
            start = tagStart;
            tag = tagStart;
        }
        if ((start < 0) && (tag == size) && (tag - 4 >= begin)) {
            // the last tag starts before the bytes read: read more
            continue;
        }
        if ((videoTags >= kMinVideoTags) || (tag - 4 < firstTag) || (start < 0) || ((tags >= kMaxTags) && (videoTags >= kMinFrameTags))) {
            break;
        }
    }

    return start;
}

// An EBML variable-size integer at the start of the avail bytes of p (an ID keeps its length marker): its value and its
// length in bytes, or nothing if it is invalid or longer than avail (ids: at most 4 bytes, others: at most 8)
namespace {
struct EbmlNumber
{
    uint64_t value;
    int length;
};
} // namespace
static std::optional<EbmlNumber>
ReadEbmlNumber(const unsigned char* p,
               int64_t avail,
               bool isId)
{
    if (avail < 1) {
        return std::nullopt;
    }
    int n = 1;
    while ((n <= 8) && !(p[0] & (0x80 >> (n - 1)))) {
        ++n;
    }
    if ((n > (isId ? 4 : 8)) || (n > avail)) {
        return std::nullopt;
    }
    uint64_t v = isId ? p[0] : (p[0] & (0xFF >> n));
    for (int i = 1; i < n; ++i) {
        v = (v << 8) | p[i];
    }
    return EbmlNumber { v, n };
}

// The EBML element at pos in the bytes [0, end) of data: its ID, and the start and end of its data (its end is -1 for
// an unknown size, or nothing is returned for one if !allowUnknown), or nothing if its header goes past end. The end of
// its data is not checked against end. (data.data() + pos, not &data[pos]: pos may be the size of data.)
namespace {
struct EbmlElement
{
    uint32_t id;
    int64_t dataStart;
    int64_t dataEnd;
};
} // namespace
static std::optional<EbmlElement>
ReadEbmlElement(const std::vector<unsigned char>& data,
                int64_t pos,
                int64_t end,
                bool allowUnknown)
{
    if ((pos < 0) || (pos >= end) || (end > int64_t(data.size()))) {
        return std::nullopt;
    }
    const unsigned char* p = data.data() + pos;
    const std::optional<EbmlNumber> id = ReadEbmlNumber(p, end - pos, true);
    if (!id) {
        return std::nullopt;
    }
    const std::optional<EbmlNumber> sz = ReadEbmlNumber(p + id->length, end - pos - id->length, false);
    if (!sz) {
        return std::nullopt;
    }
    const int64_t dataStart = pos + id->length + sz->length;
    if (sz->value == (uint64_t(1) << (7 * sz->length)) - 1) {
        return allowUnknown ? std::optional<EbmlElement>(EbmlElement { uint32_t(id->value), dataStart, -1 }) : std::nullopt;
    }
    return EbmlElement { uint32_t(id->value), dataStart, dataStart + int64_t((std::min)(sz->value, uint64_t(INT64_MAX / 2))) };
}

// The Matroska element IDs that MatroskaLastBlocks() reads (MATROSKA_ID_* and EBML_ID_VOID, libavformat/matroska.h in
// FFmpeg n9.0.2)
namespace MatroskaId {
constexpr uint32_t kCluster = 0x1F43B675;
constexpr uint32_t kCues = 0x1C53BB6B;
constexpr uint32_t kTags = 0x1254C367;
constexpr uint32_t kChapters = 0x1043A770;
constexpr uint32_t kAttachments = 0x1941A469;
constexpr uint32_t kSeekHead = 0x114D9B74;
constexpr uint32_t kInfo = 0x1549A966;
constexpr uint32_t kTracks = 0x1654AE6B;
constexpr uint32_t kVoid = 0xEC;
constexpr uint32_t kClusterTimestamp = 0xE7;
constexpr uint32_t kSimpleBlock = 0xA3;
constexpr uint32_t kBlockGroup = 0xA0;
constexpr uint32_t kBlock = 0xA1;
constexpr uint32_t kBlockDuration = 0x9B;
// the level-1 elements that may follow the last clusters
constexpr uint32_t kLevel1[] = { kCluster, kCues, kTags, kChapters, kAttachments, kSeekHead, kInfo, kTracks, kVoid };
} // namespace MatroskaId

// The largest cluster timestamp, block timestamp or duration that the walk of MatroskaLastBlocks() takes (larger ones
// fail the walk): their sums then fit in an int64_t (ES.103).
static constexpr int64_t kMaxMatroskaTimestamp = (std::numeric_limits<int64_t>::max)() / 4;

// The blocks of the last clusters of a Matroska file without an index near its end, read by hand (issue #570), for
// probeEnd(). Such a file (e.g. written by FFmpeg to a pipe, which writes no cues: libavformat/matroskaenc.c:3180-3184
// and 3319-3320 in FFmpeg n9.0.2) cannot be read near its end through the demuxer: it seeks without cues by parsing the
// clusters from the last index entry on (matroska_read_seek(), libavformat/matroskadec.c:4518-4527 in n9.0.2), i.e.
// most of the file, and after a byte seek it goes back to the last position it knows instead of resyncing forward
// (matroska_resync(), matroskadec.c:867-880 in n9.0.2, 866-879 in n8.0.1). The cluster from which the walk reads is the
// first one, in the last bytes of the file (256 kB, then up to maxBytes), from which the level-1 elements (EBML ID and
// size) follow each other up to the end of the file exactly: the cluster ID cannot be found by chance in the data of a
// block then. A walk from a start only depends on the bytes after it: the starts that a failed walk went through are
// remembered, so that each start is walked from at most once (otherwise a crafted file, e.g. made of empty clusters,
// would take a time quadratic in its last maxBytes bytes).
// tracks: the stream index of each track number (from the packets of the demuxer, see walkMatroskaEnd()). For each
// block of a track, onBlock(stream index, timestamp, duration or -1) is called, in file order: the timestamp is that of
// its cluster plus its own. Taken as they are: the demuxer also divides the cluster timestamp by the
// TrackTimestampScale (deprecated, 1 in the usual files) and subtracts the CodecDelay of the track (audio only, e.g.
// 6.5 ms for Opus, matroskadec.c:4322-4325), and in VfW-compatible tracks (V_MS/VFW/FOURCC) the block timestamps are
// DTS (matroskadec.c:4251-4254); the caller checks the result against the duration, and rounds to whole frames.
// *cuesAfter: Cues follow the first cluster walked (an index near the end of the file, which the demuxer reads at its
// first seek). With firstId MatroskaId::kCues, only looks for Cues from which the elements follow each other up to the
// end of the file (no block is read). Returns false if the walk fails (e.g. a cluster larger than maxBytes, or a
// truncated file), or if no such Cues are found.
template <class OnBlock>
static bool
MatroskaLastBlocks(AVIOContext* pb,
                   int64_t size,
                   int64_t maxBytes,
                   const std::map<uint64_t, int>& tracks,
                   OnBlock onBlock,
                   bool* cuesAfter,
                   uint32_t firstId = MatroskaId::kCluster)
{
    *cuesAfter = false;
    std::vector<unsigned char> data; // the bytes [begin, size) of the file
    int64_t begin = size;
    // An element at pos (in the file), of known size, ending at or before end
    using Element = EbmlElement;
    auto element = [&](int64_t pos, int64_t end) -> std::optional<Element> {
        std::optional<EbmlElement> e = ReadEbmlElement(data, pos - begin, end - begin, false);
        if (!e || (e->dataEnd > end - begin)) {
            return std::nullopt; // (an unknown size, or past the end)
        }
        e->dataStart += begin;
        e->dataEnd += begin;
        return e;
    };
    // An unsigned integer element (at most 8 bytes), at most kMaxMatroskaTimestamp
    auto uintValue = [&](const Element& e) -> std::optional<int64_t> {
        if (e.dataEnd - e.dataStart > 8) {
            return std::nullopt;
        }
        uint64_t v = 0;
        for (int64_t b = e.dataStart; b < e.dataEnd; ++b) {
            v = (v << 8) | data[size_t(b - begin)];
        }
        return (v <= uint64_t(kMaxMatroskaTimestamp)) ? std::optional<int64_t>(int64_t(v)) : std::nullopt;
    };
    // the starts (by their distance to the end of the file) that a walk went through and that do not reach the end
    std::vector<bool> failed(size_t((std::min)(size, maxBytes)) + 1, false);
    std::vector<int64_t> visited;
    // Whether the level-1 elements from pos follow each other up to the end of the file
    auto chainsToEnd = [&](int64_t pos) -> bool {
        visited.clear();
        while (pos < size) {
            if (failed[size_t(size - pos)]) {
                break;
            }
            visited.push_back(pos);
            const std::optional<Element> e = element(pos, size);
            if (!e || (std::find(std::begin(MatroskaId::kLevel1), std::end(MatroskaId::kLevel1), e->id) == std::end(MatroskaId::kLevel1))) {
                break;
            }
            pos = e->dataEnd;
        }
        if (pos == size) {
            return true;
        }
        for (const int64_t v : visited) {
            failed[size_t(size - v)] = true;
        }
        return false;
    };
    int64_t first = -1;
    for (int64_t window = int64_t(1) << 18; (first < 0) && (begin > 0); window *= 4) {
        const int64_t newBegin = (std::max)(int64_t(0), size - (std::min)(window, maxBytes));
        if (newBegin >= begin) {
            break; // maxBytes reached
        }
        std::vector<unsigned char> more(size_t(begin - newBegin));
        if ((avio_seek(pb, newBegin, SEEK_SET) < 0) || (avio_read(pb, more.data(), (int)more.size()) != (int)more.size())) {
            return false;
        }
        data.insert(data.begin(), more.begin(), more.end());
        const int64_t scanEnd = begin; // (the starts after it were scanned with the smaller window)
        begin = newBegin;
        for (int64_t p = begin; (first < 0) && (p < scanEnd) && (p + 4 <= size); ++p) {
            if ((AV_RB32(&data[size_t(p - begin)]) == firstId) && chainsToEnd(p)) {
                first = p;
            }
        }
    }
    if (first < 0) {
        return false;
    }
    if (firstId == MatroskaId::kCues) {
        *cuesAfter = true; // (only looking for them)
        return true;
    }
    for (int64_t pos = first; pos < size;) {
        const std::optional<Element> cluster = element(pos, size);
        if (!cluster) {
            return false;
        }
        pos = cluster->dataEnd;
        if (cluster->id == MatroskaId::kCues) {
            *cuesAfter = true;
        }
        if (cluster->id != MatroskaId::kCluster) {
            continue;
        }
        std::optional<int64_t> clusterTs;
        for (int64_t c = cluster->dataStart; c < cluster->dataEnd;) {
            const std::optional<Element> child = element(c, cluster->dataEnd);
            if (!child) {
                return false;
            }
            c = child->dataEnd;
            if (child->id == MatroskaId::kClusterTimestamp) { // (before the blocks)
                clusterTs = uintValue(*child);
                if (!clusterTs) {
                    return false;
                }
                continue;
            }
            int64_t blockStart = -1;
            int64_t duration = -1;
            if (child->id == MatroskaId::kSimpleBlock) {
                blockStart = child->dataStart;
            } else if (child->id == MatroskaId::kBlockGroup) {
                for (int64_t g = child->dataStart; g < child->dataEnd;) {
                    const std::optional<Element> inGroup = element(g, child->dataEnd);
                    if (!inGroup) {
                        return false;
                    }
                    g = inGroup->dataEnd;
                    if (inGroup->id == MatroskaId::kBlock) {
                        blockStart = inGroup->dataStart;
                    } else if (inGroup->id == MatroskaId::kBlockDuration) {
                        const std::optional<int64_t> d = uintValue(*inGroup);
                        if (!d) {
                            return false;
                        }
                        duration = *d;
                    }
                }
            }
            if (blockStart < 0) {
                continue;
            }
            // the block header: its track number, then its timestamp relative to the cluster (16 bits, signed)
            const std::optional<EbmlNumber> track = (blockStart < child->dataEnd) ? ReadEbmlNumber(data.data() + (blockStart - begin), child->dataEnd - blockStart, false) : std::nullopt;
            if (!clusterTs || !track || (blockStart + track->length + 2 > child->dataEnd)) {
                return false;
            }
            const auto it = tracks.find(track->value);
            if (it != tracks.end()) {
                const int16_t relative = int16_t(AV_RB16(&data[size_t(blockStart + track->length - begin)]));
                onBlock(it->second, *clusterTs + relative, duration);
            }
        }
    }

    return true;
}

// Whether the SeekHead of a Matroska file, at the start of its Segment, lists Cues (an index, which the demuxer reads
// at its first seek): true or false, or nothing if that is not known (no SeekHead before the first Cluster in the first
// kMatroskaHeadBytes bytes, or a SeekHead that refers to another one). FFmpeg's muxer writes it with the Cues in a
// seekable output, and without them when it writes to a pipe (libavformat/matroskaenc.c:3319-3320 in FFmpeg n9.0.2: no
// Cues then); mkvmerge writes it too. Read from the input, which is then left where the read ends (see
// walkMatroskaEnd()).
static constexpr int kMatroskaHeadBytes = 4096;
static std::optional<bool>
MatroskaSeekHeadListsCues(AVIOContext* pb)
{
    std::vector<unsigned char> data(kMatroskaHeadBytes);
    if (avio_seek(pb, 0, SEEK_SET) < 0) {
        return std::nullopt;
    }
    const int n = avio_read(pb, data.data(), (int)data.size());
    if (n <= 0) {
        return std::nullopt;
    }
    const int64_t end = n;
    // the element at pos: its ID, the start of its data, and its end (-1: an unknown size)
    using Element = EbmlElement;
    auto element = [&](int64_t pos) { return ReadEbmlElement(data, pos, end, true); };
    constexpr uint32_t kEbmlHeader = 0x1A45DFA3;
    constexpr uint32_t kSegment = 0x18538067;
    constexpr uint32_t kSeek = 0x4DBB;
    constexpr uint32_t kSeekId = 0x53AB;
    const std::optional<Element> header = element(0);
    if (!header || (header->id != kEbmlHeader) || (header->dataEnd < 0)) {
        return std::nullopt;
    }
    const std::optional<Element> segment = element(header->dataEnd);
    if (!segment || (segment->id != kSegment)) {
        return std::nullopt;
    }
    for (int64_t pos = segment->dataStart; pos < end;) {
        const std::optional<Element> e = element(pos);
        if (!e || (e->dataEnd < 0) || (e->id == MatroskaId::kCluster)) {
            return std::nullopt;
        }
        if (e->id != MatroskaId::kSeekHead) {
            pos = e->dataEnd;
            continue;
        }
        bool listsCues = false;
        for (int64_t s = e->dataStart; (s < e->dataEnd) && (s < end);) {
            const std::optional<Element> seek = element(s);
            if (!seek || (seek->dataEnd < 0)) {
                return std::nullopt;
            }
            s = seek->dataEnd;
            if (seek->id != kSeek) {
                continue; // (e.g. a CRC-32)
            }
            for (int64_t c = seek->dataStart; (c < seek->dataEnd) && (c < end);) {
                const std::optional<Element> child = element(c);
                if (!child || (child->dataEnd < 0) || (child->dataEnd > end)) {
                    return std::nullopt;
                }
                c = child->dataEnd;
                if ((child->id == kSeekId) && (child->dataEnd - child->dataStart <= 4)) {
                    uint32_t listed = 0;
                    for (int64_t b = child->dataStart; b < child->dataEnd; ++b) {
                        listed = (listed << 8) | data[size_t(b)];
                    }
                    if (listed == MatroskaId::kSeekHead) {
                        return std::nullopt; // (another SeekHead, e.g. at the end of the file)
                    }
                    listsCues = listsCues || (listed == MatroskaId::kCues);
                }
            }
        }
        if (e->dataEnd > end) {
            return std::nullopt; // (a SeekHead longer than the bytes read)
        }
        return listsCues;
    }
    return std::nullopt;
}

// The DTS of the last frame in decoding order of a stream whose timestamps may shift (Stream::_timestampsMayShift, e.g.
// MPEG-PS), read from the last window bytes of the file (size bytes), or AV_NOPTS_VALUE (issue #336). The parser of
// libavformat gives a frame whose end is in the next demuxer packet the timestamps of that packet (see
// timestampsMayShift()), and libavformat counts the timestamps of the next frames from them: the last frames of the
// file may then be one frame late (a 40-frame VOB without B-frames counted 41 frames) or early (a 240-frame VOB with
// B-frames counted 238), with no later PTS to correct them, as correctHighRun() and Stream::placeShiftedFrame() do when
// decoding. So the demuxer packets are read here as they are (AVFMT_FLAG_NOPARSE, after a byte seek, which closes the
// parser of the stream, ff_read_frame_flush(), libavformat/seek.c:716-744 in FFmpeg n9.0.2; the next seek makes a new
// one, read_frame_internal(), libavformat/demux.c:1482-1483), and split into frames by a parser of the codec, whose
// output frames give their offsets in the bytes of the packets (AVCodecParserContext::frame_offset, set by
// av_parser_parse2(), libavcodec/parser.c:186-190). As H.222.0 says (section 2.4.3.7), the timestamps of a demuxer
// packet are those of the first frame that starts in it; each later frame in decoding order is one frame duration later
// (a constant frame rate).
// Assumptions: the DTS are conforming, and a frame starts with the first header of its access unit (a sequence header
// before the picture, which the parsers put in the frame, as H.222.0 does in the access unit; a muxer that starts a
// demuxer packet between that header and the picture start code would make the frame start in the packet before). The
// MPEG-PS demuxer gives a packet with only a PTS that PTS as its DTS (libavformat/mpeg.c:399-404 in FFmpeg n9.0.2):
// right for a frame displayed as it is decoded, but not for a reordered reference frame, whose DTS is earlier (a
// non-conforming file): such an anchor (a frame that the parser does not find to be a B-frame, once it has found one)
// ends the count. probeEnd() moves the last frame by at most two frames.
static constexpr int kMaxParserCallsPerPacket = 1024; // (a demuxer packet holds a few frames; a parser that gives none stops it)
int64_t
FFmpegFile::shiftedStreamLastDts(const Stream& stream,
                                 int64_t size,
                                 int64_t window)
{
    const AVCodecParameters* par = stream._avstream->codecpar;
    std::unique_ptr<AVCodecParserContext, void (*)(AVCodecParserContext*)> parser(av_parser_init(par->codec_id), av_parser_close);
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> parserContext(avcodec_alloc_context3(nullptr), [](AVCodecContext* c) { avcodec_free_context(&c); });
    const int64_t ticks = stream.frameTicks();
    if (!parser || !parserContext || (avcodec_parameters_to_context(parserContext.get(), par) < 0) || (ticks <= 0)) {
        return AV_NOPTS_VALUE;
    }
    const AddedFormatFlags noParse(_context, AVFMT_FLAG_NOPARSE | AVFMT_FLAG_NOFILLIN);
    if (av_seek_frame(_context, -1, (std::max)(int64_t(0), size - window), AVSEEK_FLAG_BYTE) < 0) {
        return AV_NOPTS_VALUE;
    }
    struct DemuxerPacket
    {
        int64_t start; // its offset in the bytes of the packets
        int64_t end;
        int64_t dts; // its DTS (its PTS if it has none)
        bool dtsFromPts; // it has a PTS and no DTS of its own (PTS == DTS)
        bool frameStarted; // a frame starts in it
    };
    bool reordered = false; // the parser has found a B-frame (has_b_frames does not tell: it is 1 for any MPEG-1 stream)
    std::deque<DemuxerPacket> packets; // the demuxer packets with a timestamp that a frame may still start in
    int64_t offset = 0; // the bytes of the packets given to the parser
    int64_t anchorDts = AV_NOPTS_VALUE; // the DTS of the last frame that started a packet with a timestamp
    int64_t framesSinceAnchor = 0;
    bool anchorDoubtful = false; // the last anchor's DTS may be its PTS (see above)
    // A frame output by the parser, at the offset frame_offset
    auto frameOut = [&]() {
        const int64_t start = parser->frame_offset;
        reordered = reordered || (parser->pict_type == AV_PICTURE_TYPE_B);
        while (!packets.empty() && (packets.front().end <= start)) {
            packets.pop_front();
        }
        if (!packets.empty() && (packets.front().start <= start) && !packets.front().frameStarted) {
            packets.front().frameStarted = true;
            const bool doubtful = reordered && packets.front().dtsFromPts && (parser->pict_type != AV_PICTURE_TYPE_B);
            anchorDts = doubtful ? int64_t(AV_NOPTS_VALUE) : packets.front().dts;
            anchorDoubtful = doubtful;
            framesSinceAnchor = 0;
        } else {
            ++framesSinceAnchor;
        }
    };
    MyAVPacket avPacket;
    const int64_t bytesRead0 = _context->pb->bytes_read;
    bool eof = false;
    while (_context->pb->bytes_read - bytesRead0 <= window + (int64_t(1) << 20)) {
        const int res = av_read_frame(_context, avPacket.pkt());
        if (res == AVERROR_EOF) {
            eof = true;
            break;
        }
        if (res < 0) {
            break;
        }
        if ((avPacket->stream_index == stream._idx) && (avPacket->size > 0)) {
            const int64_t ts = DecodingTs(*avPacket.pkt());
            if (ts != int64_t(AV_NOPTS_VALUE)) {
                packets.push_back({ offset, offset + avPacket->size, ts, avPacket->pts == avPacket->dts, false });
            }
            const uint8_t* data = avPacket->data;
            int left = avPacket->size;
            // (the offsets of the parser are those of the bytes given, from the first one: av_parser_parse2() counts
            // them from the pos of its first call, parser.c:142-146)
            for (int calls = 0; (left > 0) && (calls < kMaxParserCallsPerPacket); ++calls) {
                uint8_t* out = nullptr;
                int outSize = 0;
                const int used = av_parser_parse2(parser.get(), parserContext.get(), &out, &outSize, data, left, AV_NOPTS_VALUE, AV_NOPTS_VALUE, offset);
                if (outSize > 0) {
                    frameOut();
                } else if (used <= 0) {
                    break;
                }
                data += used;
                left -= used;
                offset += used;
            }
        }
        av_packet_unref(avPacket.pkt());
    }
    if (!eof) {
        return AV_NOPTS_VALUE;
    }
    // the last frame, which the parser outputs once it has no more data
    uint8_t* out = nullptr;
    int outSize = 0;
    av_parser_parse2(parser.get(), parserContext.get(), &out, &outSize, nullptr, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, offset);
    if (outSize > 0) {
        frameOut();
    }

    return ((anchorDts == int64_t(AV_NOPTS_VALUE)) || anchorDoubtful) ? int64_t(AV_NOPTS_VALUE) : (anchorDts + framesSinceAnchor * ticks);
}

// The end of the movie (end: the largest end of the blocks of the video and audio streams, videoEnd: of the video
// stream, in AV_TIME_BASE units) and the largest PTS of the video stream, for probeEnd(), from the last blocks of a
// Matroska file (MatroskaLastBlocks()). The track number of each stream is read from the file at the position of one of
// its packets, which the demuxer gives as the start of the block data, i.e. of its track number (ebml_read_binary() and
// matroska_parse_frame(), libavformat/matroskadec.c:1099 and 4255 in FFmpeg n9.0.2), as the libavformat streams do not
// keep it. Those packets are the next ones that the demuxer gives (at most kMaxOpenScanPackets): probeEnd() calls this
// before any seek, after the reads by hand of MatroskaSeekHeadListsCues() and MatroskaLastBlocks(), which move the
// input but not the demuxer, so they are the packets that avformat_find_stream_info() kept, or those that follow. When
// none come (e.g. for a later view, the demuxer at the end of the file), the walk fails, and probeEnd() walks again
// after its seek to the start of the stream. A video block without a
// BlockDuration lasts one frame; an audio block lasts up to the next block of its track (the last one as long as the
// one before it). The result is checked against the duration (TrackTimestampScale, see MatroskaLastBlocks()).
static constexpr int64_t kWalkedEndToleranceDivisor = 10; // (a tenth of the duration, as the end probes of getStreamFrames())
static constexpr int64_t kMatroskaCuesWindow = int64_t(1) << 16;
bool
FFmpegFile::walkMatroskaEnd(const Stream& stream,
                            int64_t size,
                            int64_t maxBytes,
                            int64_t& end,
                            int64_t& videoEnd,
                            int64_t& lastVideoPts,
                            bool& cuesAfter,
                            bool& blocksRead)
{
    end = videoEnd = lastVideoPts = AV_NOPTS_VALUE;
    cuesAfter = false;
    blocksRead = false;
    std::map<int, int64_t> positions; // a packet position of each video or audio stream
    MyAVPacket avPacket;
    for (int packets = 0; (packets < kMaxOpenScanPackets) && (positions.size() < _context->nb_streams); ++packets) {
        if (readPacket(stream, avPacket.pkt()) < 0) {
            break;
        }
        const int type = _context->streams[avPacket->stream_index]->codecpar->codec_type;
        if ((avPacket->pos >= 0) && ((type == AVMEDIA_TYPE_VIDEO) || (type == AVMEDIA_TYPE_AUDIO))) {
            positions.emplace(avPacket->stream_index, avPacket->pos);
        }
        av_packet_unref(avPacket.pkt());
        if (positions.count(stream._idx) && (positions.size() == 2)) {
            break; // (the video stream and one audio stream are enough in the usual files)
        }
    }
    // The reads below move the input behind the demuxer, which is left there: every later read seeks first (the first
    // decode, since no frame is held, Stream::isSequential(); the seek of probeEnd() if this walk fails), as after the
    // FLV walk.
    std::map<uint64_t, int> tracks; // the stream index of each track number
    for (const auto& p : positions) {
        unsigned char b[8];
        const int n = (avio_seek(_context->pb, p.second, SEEK_SET) < 0) ? -1 : avio_read(_context->pb, b, (int)sizeof(b));
        const std::optional<EbmlNumber> track = ReadEbmlNumber(b, n, false);
        if (!track) {
            return false;
        }
        tracks.emplace(track->value, p.first);
    }
    if (!positions.count(stream._idx)) {
        return false;
    }
    const int64_t frameTicks = stream.frameTicks();
    struct Last
    {
        int64_t ts = AV_NOPTS_VALUE; // the timestamp of its last block
        int64_t gap = -1; // the distance between its last two blocks
    };
    std::map<int, Last> last;
    auto endOf = [&](int index, int64_t ts, int64_t duration) {
        const int64_t e = av_rescale_q(ts + (std::max)(int64_t(0), duration), _context->streams[index]->time_base, AV_TIME_BASE_Q);
        raiseTs(end, e);
        if (index == stream._idx) {
            raiseTs(videoEnd, e);
        }
    };
    blocksRead = true;
    const bool ok = MatroskaLastBlocks(_context->pb, size, maxBytes, tracks, [&](int index, int64_t ts, int64_t duration) {
        if (index == stream._idx) {
            raiseTs(lastVideoPts, ts);
            endOf(index, ts, (duration > 0) ? duration : frameTicks);
            return;
        }
        Last& l = last[index];
        if (duration > 0) {
            endOf(index, ts, duration);
        } else if (l.ts != int64_t(AV_NOPTS_VALUE)) {
            l.gap = ts - l.ts;
            endOf(index, l.ts, l.gap);
        }
        l.ts = ts;
    }, &cuesAfter);
    if (!ok) {
        end = videoEnd = lastVideoPts = AV_NOPTS_VALUE;
        return false;
    }
    for (const auto& l : last) {
        if ((l.second.ts != int64_t(AV_NOPTS_VALUE)) && (l.second.gap > 0)) {
            endOf(l.first, l.second.ts, l.second.gap);
        }
    }
    // A stored duration (not estimated from the bit rate, which may be far off) is the end of the timeline or a length
    // from the start time: an end far from both (by more than a kWalkedEndToleranceDivisor-th of the duration, and 2 s)
    // is not trusted (e.g. a TrackTimestampScale that is not 1, see MatroskaLastBlocks()), and the duration is used
    // instead.
    if ((end != int64_t(AV_NOPTS_VALUE)) && (_context->duration > 0) && (_context->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE)) {
        const int64_t tolerance = (std::max)(_context->duration / kWalkedEndToleranceDivisor, int64_t(2) * AV_TIME_BASE);
        const int64_t start = (_context->start_time != int64_t(AV_NOPTS_VALUE)) ? _context->start_time : 0;
        // (not "near", a macro of the Windows headers, windef.h)
        auto closeTo = [tolerance](int64_t a, int64_t b) { return std::abs(double(a - b)) <= double(tolerance); };
        if (!closeTo(end, _context->duration) && !closeTo(end, start + _context->duration)) {
            end = videoEnd = lastVideoPts = AV_NOPTS_VALUE;
            return false;
        }
    }
    return (videoEnd != int64_t(AV_NOPTS_VALUE));
}

// The end of the movie given by a duration that libavformat estimated from the timestamps (AVFMT_DURATION_FROM_PTS),
// in AV_TIME_BASE units. videoStart is the start of the video stream, used when the start time is unknown, and
// frameDuration the duration of a video frame.
// With timestamp discontinuities (MPEG-TS and MPEG-PS), the duration is counted from the start time, up to the end
// of the last packet. Otherwise (NUT), it is the largest PTS, counted from 0: the start of the last packet, which
// lasts one frame. The largest PTS may also be that of an audio packet, and the result may then be one frame long.
// Without an index, the NUT duration is the PTS of the last syncpoint. When the probe fails (a GOP longer than the
// probe), the result may then be short with B-frames: e.g. 58 of 60 frames for a 640x480 noise clip encoded with
// "libx264 -preset veryfast -qp 8 -bf 3 -g 1000 -x264-params scenecut=0" (one keyframe) and -write_index 0.
// A duration that does not reach the start cannot be counted from 0, and is then counted from the start.
static int64_t
TimestampDurationEnd(const AVFormatContext* context,
                     int64_t videoStart,
                     int64_t frameDuration)
{
    const int64_t start = (context->start_time == int64_t(AV_NOPTS_VALUE)) ? videoStart : context->start_time;
    if (HasTsDiscontinuities(context) || (context->duration <= start)) {
        return start + context->duration;
    }

    return context->duration + frameDuration;
}

// Whether the index of the stream has an entry for every sample (e.g. MOV/MP4, AVI, read in full at open), which tells
// it from an index of keyframes only (e.g. the Matroska cues) or of the packets read so far: as many entries as the
// stream has frames (AVStream::nb_frames, which counts the samples that an edit list does not display, as the index
// does). The flags do not tell: in a MOV without a sync-sample table, every entry is a keyframe (libavformat/mov.c:4947
// in FFmpeg n9.0.2).
static bool
IndexHoldsEverySample(AVStream* st)
{
    return (st->nb_frames > 0) && (avformat_index_get_entries_count(st) >= st->nb_frames);
}

// The index entry of the stream from which probeEnd() reads the last packets, if it is in the last maxBytes of a file
// of size bytes (nullptr otherwise). In an index of every sample (IndexHoldsEverySample()), the entry has_b_frames + 4
// entries before the last, to read the packets of the frames displayed last; it may be any sample, and the demuxer is
// then seeked to it with AVSEEK_FLAG_ANY, which reads only the last samples, whatever the GOP. Otherwise, the last
// keyframe entry (e.g. the last Matroska cue).
static const AVIndexEntry*
EndProbeIndexEntry(AVStream* st,
                   int reorderDelay,
                   int64_t size,
                   int64_t maxBytes)
{
    const int entries = avformat_index_get_entries_count(st);
    if (entries < 1) {
        return nullptr;
    }
    int entry = entries - 1;
    if (IndexHoldsEverySample(st)) {
        entry = (std::max)(0, entry - ((std::max)(0, reorderDelay) + 4));
    } else {
        while (entry > 0) {
            const AVIndexEntry* e = avformat_index_get_entry(st, entry);
            if (e && (e->flags & AVINDEX_KEYFRAME)) {
                break;
            }
            --entry;
        }
    }
    const AVIndexEntry* indexEntry = avformat_index_get_entry(st, entry);
    if (!indexEntry || (indexEntry->pos < size - maxBytes) || (indexEntry->timestamp == int64_t(AV_NOPTS_VALUE))) {
        return nullptr;
    }

    return indexEntry;
}

// Read the last packets of the file, to get the end of the movie (the largest PTS + duration of the packets of all
// streams, in AV_TIME_BASE units) and the largest PTS of the video stream (in its time base). This reads at most
// kMaxEndProbeBytes. The demuxer is positioned in one of these ways:
// - through its index, if it reaches the last kMaxEndProbeBytes (EndProbeIndexEntry(), e.g. the MOV/MP4 samples, the
//   Matroska cues), whatever the container (issue #342);
// - in FLV, at one of the last tags (see below);
// - when the duration was estimated from the timestamps, near the end that this duration gives (see below).
// Returns false if they cannot be read (e.g. the input is not seekable, the index does not reach the end, or the
// last FLV tag is not valid, as in a truncated file), and the caller then uses the duration.
// A video packet without a duration lasts one frame. Another stream that ends after the last frame of the video
// stream (e.g. the last audio packet) only adds the whole frames it covers (the last frame is held until the end
// of the movie, see demuxAndDecode()): audio that ends a few milliseconds after the video does not add a frame.
bool
FFmpegFile::probeEnd(Stream& stream,
                     int64_t& movieEnd,
                     int64_t& lastVideoPts)
{
    movieEnd = AV_NOPTS_VALUE;
    lastVideoPts = AV_NOPTS_VALUE;
    AVIOContext* pb = _context->pb;
    if (!IsSeekableInput(_context)) {
        return false;
    }
    const int64_t size = avio_size(pb);
    if (size <= 0) {
        return false;
    }
    // The FLV tag walk and the reading of the packets each read at most kMaxEndProbeBytes (the seeks through the
    // index only read the index: e.g. the Matroska cues, read at the first seek, or nothing). This is per video
    // stream: with several matching video streams (views), each one is probed.
    const int64_t kMaxEndProbeBytes = int64_t(4) << 20;
    const char* formatName = _context->iformat->name;
    const bool isFlv = (std::strcmp(formatName, "flv") == 0) || (std::strcmp(formatName, "live_flv") == 0);
    const bool isMatroska = IsMatroska(_context);
    _readAtOpen = true;
    // A byte seek goes to the last 1 MB. If that has too few video packets (e.g. at a high bit rate), the probe
    // seeks again, to the last 4 MB.
    int64_t byteSeekWindow = int64_t(1) << 20;
    auto seekToLastBytes = [&]() -> bool {
        return av_seek_frame(_context, -1, (std::max)(int64_t(0), size - byteSeekWindow), AVSEEK_FLAG_BYTE) >= 0;
    };
    // When the duration was estimated from the timestamps, the formats with timestamp discontinuities (MPEG-TS and
    // MPEG-PS) resync after a byte seek, so the probe reads their last bytes. Their index, if any, does not reach
    // the end: it only has the entries that the demuxer added while reading.
    // The other formats (NUT) may not resync forward after a byte seek. The NUT demuxer goes back to the last
    // syncpoint that it knows instead. So the probe seeks by timestamp, to the end that the duration gives: the
    // demuxer finds the syncpoint before it through its index, or by a search without one.
    const int64_t frameDuration = stream.frameDuration();
    const bool durationFromPts = _context->duration_estimation_method == AVFMT_DURATION_FROM_PTS;
    const bool seekByBytes = durationFromPts && HasTsDiscontinuities(_context);
    int64_t end = AV_NOPTS_VALUE;
    int64_t videoEnd = AV_NOPTS_VALUE;
    bool eof = false;
    bool walked = false; // the last blocks were read by hand (walkMatroskaEnd()), not through the demuxer
    bool walkedOk = false; // (Matroska: the result of walkMatroskaEnd(), below)
    int64_t walkedEnd = AV_NOPTS_VALUE;
    int64_t walkedVideoEnd = AV_NOPTS_VALUE;
    int64_t walkedLastPts = AV_NOPTS_VALUE;
    bool cuesAfter = false;
    bool walkRead = false; // (walkMatroskaEnd() read the last blocks)
    if (isFlv) {
        // FLV is walked by hand (#335, row 6; and Matroska, see below): it has no index of its last tags (only of the
        // keyframes read so far, or of those in its metadata), and its demuxer cannot resume after a byte seek. It
        // reads the bytes there as a tag header, and skips an unknown tag by the size that they give
        // (libavformat/flvdec.c:1544-1556 in FFmpeg n9.0.2, 1521-1534 in n8.0.1), resyncing only on a size mismatch
        // after a whole tag (flvdec.c:1944-1958 in n9.0.2, 1900-1914 in n8.0.1). Its AVFMT_TS_DISCONT (live_flv,
        // flvdec.c:2009) is no sign that it resyncs after a byte seek, as it is for MPEG-TS and MPEG-PS (see
        // seekByBytes below, which never applies to FLV, whose duration is not estimated from the timestamps). Measured
        // on a 60 s 5 MB H.264 FLV: a byte seek to its last 256 kB gives no packet ("Unable to seek to the next
        // packet"), and one to its last 1 MB reads 2 MB. The previous tag size that follows each tag gives the start of
        // the last ones exactly (FlvLastTagsStart()).
        // Enough video tags for the reordered frames (with B-frames, the last tag is not the last frame).
        const int64_t pos = FlvLastTagsStart(pb, size, kMaxEndProbeBytes);
        if ((pos < 0) || (av_seek_frame(_context, -1, pos, AVSEEK_FLAG_BYTE) < 0)) {
            return false;
        }
    } else if (seekByBytes) {
        if (!seekToLastBytes()) {
            return false;
        }
    } else if (durationFromPts) {
        const int64_t videoStart = av_rescale_q(stream._startPTS, stream._avstream->time_base, AV_TIME_BASE_Q);
        const int64_t target = av_rescale_q(TimestampDurationEnd(_context, videoStart, frameDuration), AV_TIME_BASE_Q, stream._avstream->time_base);
        if (av_seek_frame(_context, stream._idx, target, AVSEEK_FLAG_BACKWARD) < 0) {
            return false;
        }
    } else {
        // Matroska: its last clusters are read by hand first (walkMatroskaEnd(), issue #570), and that end is used if
        // no Cues follow them. Otherwise the seek to the start below would load the cues, which are then near the end;
        // without cues, that seek parses the clusters up to the second keyframe (matroska_read_seek(),
        // libavformat/matroskadec.c:4518-4527 in FFmpeg n9.0.2), e.g. half of a 9 MB file written to a pipe.
        // (Whether the file has cues is read first from its SeekHead (MatroskaSeekHeadListsCues()), or else looked for
        // in its last kMatroskaCuesWindow bytes: with cues, the walk, which would read up to kMaxEndProbeBytes when the
        // last clusters are large, is not needed. Cues not found that way are found by the walk, whose result is then
        // not used.)
        bool hasCues = false;
        if (isMatroska) {
            const std::optional<bool> listed = MatroskaSeekHeadListsCues(pb);
            const auto noBlock = [](int, int64_t, int64_t) {};
            hasCues = listed ? *listed
                               : MatroskaLastBlocks(pb, size, kMatroskaCuesWindow, std::map<uint64_t, int>(), noBlock, &cuesAfter, MatroskaId::kCues);
        }
        walkedOk = isMatroska && !hasCues && walkMatroskaEnd(stream, size, kMaxEndProbeBytes, walkedEnd, walkedVideoEnd, walkedLastPts, cuesAfter, walkRead);
        if (walkedOk && !cuesAfter) {
            end = walkedEnd;
            videoEnd = walkedVideoEnd;
            lastVideoPts = walkedLastPts;
            walked = true;
            eof = true;
        }
    }
    if (walked) {
        // (read by hand above)
    } else if (isFlv || seekByBytes || durationFromPts) {
        // (positioned above)
    } else {
        // A demuxer may read its index at the first seek (Matroska: matroska_read_seek(), libavformat/matroskadec.c:
        // 4508-4512 in FFmpeg n9.0.2, 4328-4332 in n8.0.1), so the probe seeks once to the start of the stream before
        // it looks at the index, as it did for Matroska only. (The other demuxers that come here have an index of every
        // sample, read at open, see getStreamFrames(): the seek only reads their index.) The entry must be in the last
        // kMaxEndProbeBytes of the file: otherwise (e.g. a long GOP in Matroska, or no cues near the end, e.g. written
        // to a pipe, or truncated), the demuxer would read too much from it.
        av_seek_frame(_context, stream._idx, stream._startPTS, AVSEEK_FLAG_BACKWARD);
        const AVIndexEntry* indexEntry = EndProbeIndexEntry(stream._avstream, stream._codecContext->has_b_frames, size, kMaxEndProbeBytes);
        if (indexEntry) {
            const int anySample = (indexEntry->flags & AVINDEX_KEYFRAME) ? 0 : AVSEEK_FLAG_ANY;
            if (av_seek_frame(_context, stream._idx, indexEntry->timestamp, AVSEEK_FLAG_BACKWARD | anySample) < 0) {
                return false;
            }
        } else if (isMatroska && (walkedOk || (!walkRead && walkMatroskaEnd(stream, size, kMaxEndProbeBytes, walkedEnd, walkedVideoEnd, walkedLastPts, cuesAfter, walkRead)))) {
            // (walked again only if the first walk could not read the blocks, e.g. without the positions of the packets
            // before the seek; a walk that read them and was rejected would read them again for nothing)
            // Matroska without an index near its end (e.g. cues far from it): its last blocks are read by hand, the
            // second container walked by hand after FLV. Its demuxer can neither seek there without reading most of the
            // file, nor resync forward after a byte seek (see MatroskaLastBlocks()).
            end = walkedEnd;
            videoEnd = walkedVideoEnd;
            lastVideoPts = walkedLastPts;
            walked = true;
            eof = true;
        } else {
            return false;
        }
    }
    int64_t otherEnd = AV_NOPTS_VALUE; // the end of the packets of the other streams
    int64_t lastPacketDts = AV_NOPTS_VALUE; // the DTS (or PTS) of the last video packet read
    int videoPackets = 0;
    int64_t bytesRead0 = pb->bytes_read;
    bool refPending = false; // a video packet without a PTS was read (MPEG-PS reference frame)
    int unplacedRefs = 0; // the video packets without a PTS since the last one with a PTS
    const int64_t frameTicks = stream.frameTicks();
    // The streams of the program of the video stream (all of them if there are no programs)
    const AVProgram* program = av_find_program_from_stream(_context, nullptr, stream._idx);
    auto sameProgram = [program](int index) -> bool {
        if (!program) {
            return true;
        }
        for (unsigned i = 0; i < program->nb_stream_indexes; ++i) {
            if ((int)program->stream_index[i] == index) {
                return true;
            }
        }
        return false;
    };
    // The FLV demuxer adds an index entry for each keyframe it reads from a seekable input: an entry near
    // the end would make later seeks in a file without a keyframe index decode from near its start.
    const int seekable = pb->seekable;
    if (isFlv) {
        pb->seekable &= ~AVIO_SEEKABLE_NORMAL;
    }
    MyAVPacket avPacket;
    while (!walked && (pb->bytes_read - bytesRead0 <= kMaxEndProbeBytes)) {
        const int res = readPacket(stream, avPacket.pkt());
        if ((res == AVERROR_EOF) && seekByBytes && (videoPackets < 8) && (byteSeekWindow < kMaxEndProbeBytes) && (byteSeekWindow < size)) {
            // too few video packets in the last bytes: read more
            byteSeekWindow = kMaxEndProbeBytes;
            end = videoEnd = lastVideoPts = otherEnd = lastPacketDts = AV_NOPTS_VALUE;
            videoPackets = 0;
            refPending = false;
            unplacedRefs = 0;
            bytesRead0 = pb->bytes_read;
            if (!seekToLastBytes()) {
                break;
            }
            continue;
        }
        if (res == AVERROR_EOF) {
            eof = true;
            break;
        }
        if (res < 0) {
            break; // an error: use the duration
        }
        const AVStream* st = _context->streams[avPacket->stream_index];
        const bool isVideoStream = avPacket->stream_index == stream._idx;
        if (!isVideoStream && (!sameProgram(avPacket->stream_index) || ((st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) && (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO)))) {
            // another program (e.g. a DVB multiplex), or subtitles or data (e.g. SCTE-35, teletext, KLV)
            av_packet_unref(avPacket.pkt());
            continue;
        }
        if (isVideoStream && (avPacket->pts == int64_t(AV_NOPTS_VALUE)) && (avPacket->dts != int64_t(AV_NOPTS_VALUE))) {
            // A reference frame without a PTS (MPEG-PS): displayed after the B-frames that follow it in decoding
            // order (see the last-resort count in getStreamFrames()).
            refPending = true;
            ++unplacedRefs;
        } else if (isVideoStream && refPending && (avPacket->pts != int64_t(AV_NOPTS_VALUE)) && (avPacket->dts != int64_t(AV_NOPTS_VALUE)) &&
                   (avPacket->pts > avPacket->dts)) {
            // a reference frame with a PTS (displayed after its DTS, unlike a B-frame): the pending one is
            // displayed before it
            refPending = false;
        } else if (isVideoStream && refPending && (avPacket->pts != int64_t(AV_NOPTS_VALUE)) && (frameTicks > 0)) {
            const int64_t refPts = avPacket->pts + frameTicks;
            const int64_t e = av_rescale_q(refPts + frameTicks, st->time_base, AV_TIME_BASE_Q);
            raiseTs(end, e);
            raiseTs(videoEnd, e);
            raiseTs(lastVideoPts, refPts);
        }
        if (isVideoStream && (avPacket->pts != int64_t(AV_NOPTS_VALUE))) {
            unplacedRefs = 0;
        }
        const int64_t ts = PresentationTs(*avPacket.pkt());
        if ((ts != int64_t(AV_NOPTS_VALUE)) && !(avPacket->flags & AV_PKT_FLAG_DISCARD)) {
            int64_t duration = avPacket->duration;
            // A video packet without a duration lasts one frame of its stream. The frame rate is
            // GuessFrameRate()'s, as in FFmpegFile(), not r_frame_rate, which may be a field rate.
            if ((duration <= 0) && (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)) {
                if (isVideoStream) {
                    duration = av_rescale_q(frameDuration, AV_TIME_BASE_Q, st->time_base);
                } else {
                    const AVRational rate = GuessFrameRate(_context, _context->streams[avPacket->stream_index]);
                    if ((rate.num > 0) && (rate.den > 0)) {
                        duration = av_rescale_q(1, av_inv_q(rate), st->time_base);
                    }
                }
            }
            const int64_t e = av_rescale_q(ts + (std::max)(int64_t(0), duration), st->time_base, AV_TIME_BASE_Q);
            raiseTs(end, e);
            if (!isVideoStream) {
                raiseTs(otherEnd, e);
            }
            if (isVideoStream) {
                ++videoPackets;
                lastPacketDts = DecodingTs(*avPacket.pkt());
                raiseTs(videoEnd, e);
                if (avPacket->pts != int64_t(AV_NOPTS_VALUE)) {
                    raiseTs(lastVideoPts, avPacket->pts);
                }
            }
        }
        av_packet_unref(avPacket.pkt());
    }
    pb->seekable = seekable;
    if (eof && (unplacedRefs > 0) && (lastVideoPts != int64_t(AV_NOPTS_VALUE)) && (frameTicks > 0)) {
        // The last reference frames have no PTS, and no B-frame follows them: each is displayed after the
        // previous frame (e.g. the last frame of a VOB).
        lastVideoPts += unplacedRefs * frameTicks;
        const int64_t e = av_rescale_q(lastVideoPts + frameTicks, stream._avstream->time_base, AV_TIME_BASE_Q);
        raiseTs(end, e);
        raiseTs(videoEnd, e);
    }
    if (seekByBytes && (videoPackets <= stream._codecContext->has_b_frames)) {
        eof = false; // too few video packets to know the last frame (with B-frames): use the duration
    }
    if (eof && seekByBytes && stream._timestampsMayShift && (lastVideoPts != int64_t(AV_NOPTS_VALUE)) && (frameTicks > 0)) {
        // The timestamps of the last packets may be those of other frames (issue #336): the DTS of the last packet
        // is the one that the timestamps of the demuxer packets give (shiftedStreamLastDts()), and the last frame is
        // moved by as much, if that is at most two frames (each frame lasts one frame duration: the frames after the
        // last correct timestamp are shifted together).
        const int64_t lastDts = shiftedStreamLastDts(stream, size, byteSeekWindow);
        if ((lastDts != int64_t(AV_NOPTS_VALUE)) && (lastPacketDts != int64_t(AV_NOPTS_VALUE)) && (lastDts != lastPacketDts)) {
            const int64_t pts = lastVideoPts + (lastDts - lastPacketDts);
            if (std::abs(lastDts - lastPacketDts) <= 2 * frameTicks) {
                lastVideoPts = pts;
                videoEnd = av_rescale_q(pts + frameTicks, stream._avstream->time_base, AV_TIME_BASE_Q);
                end = videoEnd;
                raiseTs(end, otherEnd);
            }
        }
    }
    if (!eof || (end == int64_t(AV_NOPTS_VALUE)) || (videoEnd == int64_t(AV_NOPTS_VALUE))) {
        // gave up before the end of the file, or no video packet near the end
        lastVideoPts = AV_NOPTS_VALUE;
        return false;
    }
    if ((end > videoEnd) && (frameDuration > 0)) {
        // whole frames only (within 1 ms, for the rounding of the timestamps)
        end = videoEnd + ((end - videoEnd + 1000) / frameDuration) * frameDuration;
    }
    movieEnd = end;

    return true;
}

int
FFmpegFile::getLastIndexedFrame() const
{
    // (for tests: reads the index without _lock, so no decode() must run meanwhile)
    const Stream* stream = getStream(0);
    if (!stream) {
        return -1;
    }
    AVStream* st = stream->_avstream;
    int64_t last = AV_NOPTS_VALUE;
    const int entries = avformat_index_get_entries_count(st);
    for (int i = 0; i < entries; ++i) {
        const AVIndexEntry* e = avformat_index_get_entry(st, i);
        if (e && (e->timestamp != int64_t(AV_NOPTS_VALUE))) {
            raiseTs(last, e->timestamp);
        }
    }

    return (last == int64_t(AV_NOPTS_VALUE)) ? -1 : stream->ptsToFrame(last);
}

// Get the video stream duration in frames...
int64_t
FFmpegFile::getStreamFrames(Stream& stream)
{
#if TRACE_FILE_OPEN
    std::cout << "      Determining stream frame count:" << std::endl;
#endif

    int64_t frames = 0;

    // Obtain from movie duration if specified. This is preferred since mov/mp4 formats allow the media in
    // tracks (=streams) to be remapped in time to the final movie presentation without needing to recode the
    // underlying tracks content; the movie duration thus correctly describes the final presentation.
    // A format without timestamps (AVFMT_NOTIMESTAMPS, e.g. a raw elementary stream) whose duration libavformat
    // estimated from the bit rate (FFmpeg n9.0.2 libavformat/demux.c:2054-2057, also the stream duration,
    // demux.c:1845-1858) may be far off (e.g. 1 ms for 40 frames, with the VBR bit rate value of MPEG-1): neither
    // duration is used, and its frames are counted from the timestamps of the packets (below), which the parser
    // gives them.
    const bool durationFromBitRateOnly = (_context->iformat->flags & AVFMT_NOTIMESTAMPS) && (_context->duration_estimation_method == AVFMT_DURATION_FROM_BITRATE);
    if (frames <= 0 && _context->duration > 0 && !durationFromBitRateOnly) {
        // Annoyingly, FFmpeg exposes the movie duration converted (with round-to-nearest semantics) to units of
        // AV_TIME_BASE (microseconds in practice) and does not expose the original rational number duration
        // from a mov/mp4 file's "mvhd" atom/box. Accuracy may be lost in this conversion; a duration that was
        // an exact number of frames as a rational may end up as a duration slightly over or under that number
        // of frames in units of AV_TIME_BASE.
        // Conversion to whole frames rounds up the resulting number of frames because a partial frame is still
        // a frame. However, in an attempt to compensate for AVFormatContext's inaccurate representation of
        // duration, with unknown rounding direction, the conversion to frames subtracts 1 unit (microsecond)
        // from that duration. The rationale for this is thus:
        // * If the stored duration exactly represents an exact number of frames, then that duration minus 1
        //   will result in that same number of frames once rounded up.
        // * If the stored duration is for an exact number of frames that was rounded down, then that duration
        //   minus 1 will result in that number of frames once rounded up.
        // * If the stored duration is for an exact number of frames that was rounded up, then that duration
        //   minus 1 will result in that number of frames once rounded up, while that duration unchanged would
        //   result in 1 more frame being counted after rounding up.
        // * If the original duration in the file was not for an exact number of frames, then the movie timebase
        //   would have to be >= 10^6 for there to be any chance of this calculation resulting in the wrong
        //   number of frames. This isn't a case that I've seen. Even if that were to be the case, the original
        //   duration would have to be <= 1 microsecond greater than an exact number of frames in order to
        //   result in the wrong number of frames, which is highly improbable.
        // The same applies to the stream's time base: the duration is a number of ticks of the time base, and
        // with a coarse time base it may have been rounded up by up to a tick. Matroska/WebM use 1 ms ticks,
        // so a 40-frame 24 fps movie lasts 1667 ms, i.e. 40.008 frames, and would give 41 frames. Subtract one
        // tick of the time base (at least 1 microsecond, at most half a frame) instead of 1 microsecond.
        int64_t tick = av_rescale_q_rnd(1, stream._avstream->time_base, AV_TIME_BASE_Q, AV_ROUND_UP);
        const int64_t halfFrame = (int64_t(AV_TIME_BASE) * stream._fpsDen) / (2 * int64_t(stream._fpsNum));
        if (tick > halfFrame) {
            tick = halfFrame;
        }
        if (tick < 1) {
            tick = 1;
        }
        // The movie lasts from the start of the video stream (the first frame) to the end of the movie, which may
        // be later than the end of the video stream (another stream may be longer: the last frame is then held,
        // see demuxAndDecode()).
        // AVFormatContext::duration is counted from AVFormatContext::start_time, the start of the earliest stream,
        // which may be before the video stream (e.g. audio in MPEG-TS or M2TS: an AVCHD M2TS counted an extra
        // frame). But FFmpeg reports the duration stored by some containers as is, and it is not counted from the
        // start of the movie: Matroska/WebM store the duration of their timeline, which begins at timestamp 0 (e.g.
        // with a start time of 10 s, a 40-frame 24 fps movie has a duration of 11.667 s), and FLV see below.
        // These container cases stay: libavformat does not say where a stored duration is counted from (it only says
        // how it was estimated, AVFormatContext::duration_estimation_method), and they are what the duration means
        // when the last packets cannot be read (issue #335, row 7).
        const char* formatName = _context->iformat->name;
        const bool isMatroska = IsMatroska(_context);
        const bool isMov = std::strstr(formatName, "mov") != nullptr;
        const bool isFlv = (std::strcmp(formatName, "flv") == 0) || (std::strcmp(formatName, "live_flv") == 0);
        const int64_t videoStart = av_rescale_q(stream._startPTS, stream._avstream->time_base, AV_TIME_BASE_Q);
        // the number of frames from the start of the video stream until a movie end (in AV_TIME_BASE units)
        auto framesUntil = [&](int64_t end) -> int64_t {
            const int64_t duration = end - videoStart;
            const int64_t divisor = int64_t(AV_TIME_BASE) * stream._fpsDen;
            return (duration > tick) ? ((duration - tick) * stream._fpsNum + divisor - 1) / divisor : 0;
        };
        // The number of samples of the stream that are displayed (in MOV/MP4, the frames before the start of the edit
        // list, e.g. to decode the first displayed frame, are counted in AVStream::nb_frames, but the demuxer marks
        // them as discarded in the index), or 0 if unknown
        const int64_t streamFrames = (stream._avstream->nb_frames > 0) ? (stream._avstream->nb_frames - getDiscardedFrames(stream)) : 0;
        // A probed end is not trusted far from the duration (e.g. a damaged last FLV tag, or a timestamp
        // discontinuity): it must be within 10 % of the duration, and at least 2 s.
        const int64_t probeTolerance = (std::max)(_context->duration / 10, int64_t(2) * AV_TIME_BASE);
        // The last packets are read at most once (see probeEnd()).
        bool probed = false;
        bool probeOk = false;
        int64_t probedEnd = AV_NOPTS_VALUE;
        int64_t lastVideoPts = AV_NOPTS_VALUE;
        auto probe = [&]() -> bool {
            if (!probed) {
                probed = true;
                probeOk = probeEnd(stream, probedEnd, lastVideoPts);
            }
            return probeOk;
        };
        int64_t movieEnd = AV_NOPTS_VALUE;
        if (isFlv) {
            // FLV timestamps are DTS (with a composition time offset for the PTS). FFmpeg's FLV muxer stores the
            // duration from the first DTS of any stream (before the first frame with B-frames, or the start of an
            // audio track that starts first), and without that metadata (e.g. written to a pipe) the demuxer gives
            // the DTS of the last tag, counted from 0: read the end of the movie from the last packets instead.
            // The duration, if the last packets cannot be read (e.g. a truncated file): it may be counted from the
            // first DTS (FFmpeg's FLV muxer), or be the DTS of the last tag, counted from 0 (without the duration
            // metadata), which does not tell; count it from the start of the video stream, as before, which
            // includes the B-frame delay: never fewer frames than the duration.
            const int64_t durationEnd = _context->duration + videoStart;
            movieEnd = (!probe() || (probedEnd > durationEnd + probeTolerance)) ? durationEnd : probedEnd;
        } else if (_context->duration_estimation_method == AVFMT_DURATION_FROM_PTS) {
            // The duration was estimated from the timestamps (#215, #331). For MPEG-TS and MPEG-PS, libavformat
            // reads it from the last packets, and may miss the last video frames (e.g. at a high bit rate). For
            // NUT, it is the largest PTS: the start of the last packet, not its end. Without an index, it is the
            // PTS of the last syncpoint. So the end (PTS + duration) is read from the last packets.
            // With timestamp discontinuities, the probed end is only trusted near the estimate.
            movieEnd = TimestampDurationEnd(_context, videoStart, stream.frameDuration());
            if (probe()) {
                const bool nearEstimate = std::abs(double(probedEnd - movieEnd)) <= double(probeTolerance);
                if (!HasTsDiscontinuities(_context) || nearEstimate) {
                    movieEnd = probedEnd;
                }
            }
        } else if (_context->start_time == int64_t(AV_NOPTS_VALUE)) {
            // the start is unknown: count the duration from the start of the video stream
            movieEnd = _context->duration + videoStart;
        } else if (isMatroska) {
            // Matroska: the duration is the end of the movie (from timestamp 0). But a muxer may write a length
            // while the timestamps do not start at 0 (e.g. mkvmerge with split parts or --sync): with a start
            // time, read the end of the movie from the last packets, as for FLV.
            // Without a duration in the file (e.g. written to a pipe), FFmpeg estimates it from the bit rate, as a
            // length from the start.
            // FFmpeg's muxer also writes a length when it writes to a pipe with a recording time (-t) or a DURATION
            // metadata entry ("early duration", libavformat/matroskaenc.c:2642-2652 in FFmpeg n9.0.2), which it
            // rewrites as the end in the trailer only in a seekable output (matroskaenc.c:3319-3320 and 3406-3410), and
            // such a file has no cues: probeEnd() then reads its last blocks by hand (issue #570, walkMatroskaEnd()).
            if ((_context->start_time > 0) && probe()) {
                movieEnd = probedEnd;
            } else {
                movieEnd = _context->duration;
                if ((_context->duration_estimation_method == AVFMT_DURATION_FROM_BITRATE) && (_context->start_time > 0)) {
                    movieEnd += _context->start_time;
                }
            }
        } else if (isMov) {
            // MOV/MP4: the duration is counted from the start. Count it from 0 only if that gives the number of
            // samples of the stream (minus the ones that are not displayed) and counting it from the start does not
            // (with B-frames and no edit list, e.g. in fragmented MP4, the start time is the B-frame delay, and both
            // may). This test uses no MOV-specific data (nb_frames, the discarded index entries), but it stays limited
            // to the mov demuxer: it was made and measured for its files, and other demuxers that give nb_frames and a
            // duration that is not from the timestamps (e.g. AVI, MXF) have not been measured on files where the two
            // ends differ (#335).
            const int64_t fromStart = _context->start_time + _context->duration;
            const int64_t fromZero = _context->duration;
            const bool startMatches = (streamFrames > 0) && (std::abs(framesUntil(fromStart) - streamFrames) <= 1);
            const bool zeroMatches = (streamFrames > 0) && (std::abs(framesUntil(fromZero) - streamFrames) <= 1);
            movieEnd = fromStart;
            if (zeroMatches && !startMatches) {
                movieEnd = fromZero;
            }
        } else {
            movieEnd = _context->start_time + _context->duration;
            if (stream._startFromDecodedFrame) {
                // The packets have no PTS (AVI): the duration is counted from the first DTS, and the decoded
                // frames, counted from the first one, are delayed by the decoder (see getStreamStartTime()), by more
                // than one frame with H.264 B-frames (has_b_frames is 2 with B-pyramids).
                movieEnd += av_rescale_q(stream._startPTS - stream._startDTS, stream._avstream->time_base, AV_TIME_BASE_Q);
            }
        }
        // In a field-coded stream (Stream::_fieldPackets), the movie may end up to half a frame after its last frame:
        // its last packet, a second field, starts half a frame after that frame, and may last a frame (e.g. FATE's
        // CVFI1_Sony_D.jsv copied to Matroska at the field rate ends 17.5 frames after its start, and counted 18
        // frames for 17). The end is counted half a frame earlier.
        if (stream._fieldPackets && (movieEnd != int64_t(AV_NOPTS_VALUE))) {
            movieEnd -= halfFrame;
        }
        frames = framesUntil(movieEnd);

        // The above calculation is not reliable, because it seems in some situations (such as rendering out a mov
        // with 5 frames at 24 fps from Nuke) the duration has been rounded up to the nearest millisecond, which
        // leads to an extra frame being reported.  To attempt to work around this, compare against the number of
        // frames in the stream (streamFrames, without the frames that are not displayed), and if they differ by one,
        // use that value instead.
        // But a stream may have fewer samples than frame times (a gap in the timestamps, e.g. after a stream copy
        // from a non-keyframe, or VFR): when snapping down, the count must still reach the last sample (its PTS,
        // from the last packets), which may also be after the end given by the duration.
        if ((streamFrames > 0) && (std::abs(frames - streamFrames) <= 1)) {
            frames = streamFrames;
        }
        // Not only in MOV/MP4 (issue #342): in any stream whose index has every sample (e.g. also AVI), where the last
        // packets are found without reading the file (see probeEnd()). Not in the other streams whose demuxer gives a
        // number of frames (e.g. IVF, GIF), whose last packets libavformat's generic seek would read forward from the
        // last index entry, up to the next keyframe (seek_frame_generic(), libavformat/seek.c:542-575 in FFmpeg n9.0.2
        // and n8.0.1): 0.75 MB at the open of a 60 s VP9 IVF, instead of 32 kB.
        if ((streamFrames > 0) && IndexHoldsEverySample(stream._avstream)) {
            if (probe() && (lastVideoPts != int64_t(AV_NOPTS_VALUE))) {
                // In a field-coded stream (Stream::_fieldPackets), the last packet may be a second field, half a frame
                // after its frame (e.g. 39.5 frames after the first one, which counted 41 frames for 40 in an MP4 copy,
                // issue #336): its frame is that of its PTS a quarter of a frame earlier, rounded to the nearest (a
                // first field rounded by its time base is still its own frame).
                const int64_t lastPts = stream._fieldPackets ? (lastVideoPts - stream.frameTicks() / 4) : lastVideoPts;
                frames = (std::max)(frames, int64_t(stream.ptsToFrame(lastPts)) + 1);
            }
        }
#if TRACE_FILE_OPEN
        std::cout << "        Obtained from AVFormatContext::duration & framerate=";
#endif
    }

    // A stream without timestamps (see indexUntimedPackets())
    if (frames <= 0) {
        frames = stream._untimedFrames;
    }

    // If number of frames still unknown, obtain from stream's number of frames if specified. Will be 0 if
    // unknown.
    if (frames <= 0 && stream._avstream->nb_frames > 0) {
#if TRACE_FILE_OPEN
        std::cout << "        Not specified by AVFormatContext::duration, obtaining from AVStream::nb_frames..." << std::endl;
#endif
        frames = stream._avstream->nb_frames;
#if TRACE_FILE_OPEN
        if (frames) {
            std::cout << "        Obtained from AVStream::nb_frames=";
        }
#endif
    }

    // If number of frames still unknown, attempt to calculate from stream's duration, fps and timebase.
    if (frames <= 0 && stream._avstream->duration > 0 && !durationFromBitRateOnly) {
#if TRACE_FILE_OPEN
        std::cout << "        Not specified by AVStream::nb_frames, calculating from duration & framerate..." << std::endl;
#endif
        // round to the nearest frame, as Stream::ptsToFrame()
        frames = av_rescale_rnd(stream._avstream->duration, int64_t(stream._avstream->time_base.num) * stream._fpsNum, int64_t(stream._avstream->time_base.den) * stream._fpsDen, AV_ROUND_NEAR_INF);
#if TRACE_FILE_OPEN
        if (frames > 0) {
            std::cout << "        Calculated from duration & framerate=";
        }
#endif
    }

    // If the number of frames is still unknown, attempt to measure it from the last frame PTS for the stream in the
    // file relative to first (which we know from earlier).
    if (frames <= 0) {
#if TRACE_FILE_OPEN
        std::cout << "        Not specified by duration & framerate, searching frames for last PTS..." << std::endl;
#endif

        int64_t maxPts = stream._startPTS;

        // Seek last key-frame. If that fails, read from the start, and decode from the start when a seek fails later
        // (Stream::_seekFallsBackToStart). This path is for the streams without a duration or a number of frames:
        // elementary streams whose timestamps libavformat computes (e.g. MPEG-1/2, MPEG-4 Part 2, MJPEG, whose duration
        // estimated from the bit rate is not used, see above) and image pipes. libavformat's generic seek
        // (seek_frame_generic(), FFmpeg n9.0.2 and n8.0.1 libavformat/seek.c:526-595), which their demuxers use, reads
        // the file up to its end to index it, and fails if the index entry it would seek to has no position, which
        // left the demuxer at the end of the file: a PNG image pipe was counted as 1 frame. The image pipe demuxer
        // reads 4096-byte chunks, which the parser assembles into frames (libavformat/img2dec.c:200 and 452-458 in
        // n9.0.2): a frame gets a position only when a new chunk started since the previous frame (the position of that
        // chunk), and small frames, several per chunk, get none (ff_fetch_timestamp(), libavcodec/parser.c:99-111 in
        // n9.0.2, 94-106 in n8.0.1).
        // Counted from the start, a stream whose last reference frame has no PTS (with B-frames) may count one frame
        // more (see below), which is better than one frame.
        _readAtOpen = true;
        stream.flushCodec();
        bool positioned = av_seek_frame(_context, stream._idx, stream.frameToPts(1 << 29), AVSEEK_FLAG_BACKWARD) >= 0;
        if (!positioned) {
            stream._seekFallsBackToStart = true;
            positioned = seekToStreamStart(stream) >= 0;
        }
        // Read from the start of the file, in an intra-only stream in a seekable input that allows byte seeks: are the
        // packets the bytes of the file, back to back, each a keyframe (Stream::_bytePackets, e.g. the PNG files of an
        // image pipe, whose packets the PNG parser splits at the end of each file)? See ContinuesBytePackets().
        bool bytePackets = positioned && stream._seekFallsBackToStart && stream._intraOnlyCodec && IsSeekableInput(_context) &&
                           !(_context->iformat->flags & AVFMT_NO_BYTE_SEEK);
        std::vector<Stream::BytePacket> bytePacketList;

        // Read up to last frame, extending max PTS for every valid PTS value found for the video stream.
        MyAVPacket avPacket;

        // A packet without a PTS (a reference frame in an MPEG-2 elementary stream with B-frames, or in AVI) is
        // displayed at least at its DTS, delayed as the timestamps of the decoded frames (see
        // getStreamStartTime()), and after the frames that follow it in decoding order until the next reference
        // frame (B-frames): e.g. the last reference frame is the last frame displayed.
        const int64_t frameTicks = stream.frameTicks();
        bool refPending = false; // a packet without a PTS was read
        while (positioned && (readPacket(stream, avPacket.pkt()) >= 0)) {
            if (bytePackets) {
                bytePackets = ContinuesBytePackets(bytePacketList, *avPacket.pkt(), stream._idx);
                if (bytePackets) {
                    const int64_t pos = bytePacketList.empty() ? avPacket->pos : (bytePacketList.back().pos + bytePacketList.back().size);
                    bytePacketList.push_back({ pos, avPacket->size, avPacket->dts });
                }
            }
            if (avPacket->stream_index == stream._idx) {
                int64_t pts = avPacket->pts;
                if ((pts == int64_t(AV_NOPTS_VALUE)) && (avPacket->dts != int64_t(AV_NOPTS_VALUE))) {
                    pts = (std::max)(avPacket->dts + (stream._startPTS - stream._startDTS), maxPts + frameTicks);
                    refPending = true;
                } else if ((pts != int64_t(AV_NOPTS_VALUE)) && refPending && (pts + frameTicks > maxPts)) {
                    // the pending reference frame is displayed after this one
                    maxPts = pts + frameTicks;
                }
                if ((pts != int64_t(AV_NOPTS_VALUE)) && (pts > maxPts)) {
                    maxPts = pts;
                }
            }
            av_packet_unref(avPacket.pkt());
        }
#if TRACE_FILE_OPEN
        std::cout << "          Start PTS=" << stream._startPTS << ", Max PTS found=" << maxPts << std::endl;
#endif

        if (bytePackets && !bytePacketList.empty()) {
            stream._bytePackets = std::move(bytePacketList);
        }

        // Compute frame range from min to max PTS. Need to add 1 as both min and max are at starts of frames, so stream
        // extends for 1 frame beyond this.
        frames = 1 + stream.ptsToFrame(maxPts);
#if TRACE_FILE_OPEN
        std::cout << "        Calculated from frame PTS range=";
#endif
    }

#if TRACE_FILE_OPEN
    std::cout << frames << std::endl;
#endif

    return frames;
} // FFmpegFile::getStreamFrames

// Returns true if the properties of the two streams are considered to match in terms of
// codec, resolution, frame rate, time base, etc. The motivation for this is that streams
// that match in this way are more likely to contain multiple views rather then unrelated
// content. This is somewhat arbitrary but seems like a reasonable starting point until
// users tell us otherwise.
static bool
CheckStreamPropertiesMatch(const AVStream* streamA,
                           const AVStream* streamB)
{
    const AVCodecParameters* codecA = streamA->codecpar;
    const AVCodecParameters* codecB = streamB->codecpar;

    // Sanity check //
    if (codecA == nullptr || codecB == nullptr) {
        return false;
    }

    AVPixelFormat codecAfmt = (AVPixelFormat)codecA->format;
    AVPixelFormat codecBfmt = (AVPixelFormat)codecB->format;

    // Not matching even if both reads failed
    if (codecAfmt == AV_PIX_FMT_NONE || codecBfmt == AV_PIX_FMT_NONE) {
        return false;
    }

    const AVPixFmtDescriptor* pixFmtDescA = av_pix_fmt_desc_get(codecAfmt);
    const AVPixFmtDescriptor* pixFmtDescB = av_pix_fmt_desc_get(codecBfmt);

    return (codecA->codec_id == codecB->codec_id) && (codecA->bits_per_raw_sample == codecB->bits_per_raw_sample) && (codecA->width == codecB->width) && (codecA->height == codecB->height) && (codecA->sample_aspect_ratio.num == codecB->sample_aspect_ratio.num) && (codecA->sample_aspect_ratio.den == codecB->sample_aspect_ratio.den) && (pixFmtDescA->nb_components == pixFmtDescB->nb_components) && (streamA->sample_aspect_ratio.num == streamB->sample_aspect_ratio.num) && (streamA->sample_aspect_ratio.den == streamB->sample_aspect_ratio.den) && (streamA->time_base.num == streamB->time_base.num) && (streamA->time_base.den == streamB->time_base.den) && (streamA->start_time == streamB->start_time) && (streamA->duration == streamB->duration) && (streamA->nb_frames == streamB->nb_frames) && (streamA->r_frame_rate.num == streamB->r_frame_rate.num) && (streamA->r_frame_rate.den == streamB->r_frame_rate.den);
}

// Whether the codec only has keyframes (see below)
static bool IsIntraOnly(const AVCodecContext* ctx);

// The buffers of the decoded frames of an intra-only codec (IsIntraOnly()) are filled with black before the decoder
// writes them (issue #435). A damaged packet that a decoder accepts without an error and without flagging the frame
// (decode_error_flags, AV_FRAME_FLAG_CORRUPT; e.g. JPEG 2000 after "unsupported marker", which libavcodec/jpeg2000dec.c
// never flags in FFmpeg n9.0.2) leaves its undecoded area as it is in the buffer, and a recycled buffer holds an
// earlier frame: the image then depended on the read order and on the threads. A newly allocated buffer is already
// zeroed (libavcodec/get_buffer.c:122-125 in n9.0.2), a recycled one is not; filling it makes the image the same in
// every order. Not for long-GOP codecs, whose frames are written whole from their references (the cost, a fill of each
// frame, would buy nothing there). The callback runs in the decoder threads: avcodec_default_get_buffer2() and
// av_image_fill_black() are thread-safe.
static int
BlackFilledBuffer(AVCodecContext* ctx,
                  AVFrame* frame,
                  int flags)
{
    const int ret = avcodec_default_get_buffer2(ctx, frame, flags);
    if (ret >= 0) {
        ptrdiff_t linesizes[4];
        for (int i = 0; i < 4; ++i) {
            linesizes[i] = frame->linesize[i];
        }
        // (the range of the frame, which ff_get_buffer() sets from the decoder before it calls this,
        // libavcodec/decode.c:1811 and 1824 in FFmpeg n9.0.2; video range if unknown)
        const AVColorRange range = (frame->color_range == AVCOL_RANGE_JPEG) ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        av_image_fill_black(frame->data, linesizes, AVPixelFormat(frame->format), range, frame->width, frame->height);
    }
    return ret;
}

// The pixel format that the decoded frames are converted to: 8 or 16 bits per component, RGBA if alpha, else RGB.
// TODO: This will sometimes be sub-optimal for the timeline, which can deal directly with 3 x 10 bit pixel formats.
static AVPixelFormat
OutputPixelFormat(int bitDepth,
                  bool alpha)
{
    if (bitDepth > 8) {
        return alpha ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_RGB48LE; // 16-bit
    }

    return alpha ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24; // 8-bit
}

// Before avcodec_open2(): the callbacks of the decoder, its pixel format (FFmpeg::firstSoftwarePixelFormat()) and its
// buffers (see BlackFilledBuffer())
static void
SetDecoderCallbacks(AVCodecContext* ctx)
{
    ctx->get_format = FFmpeg::firstSoftwarePixelFormat;
    if (IsIntraOnly(ctx)) {
        ctx->get_buffer2 = BlackFilledBuffer;
    }
}

// The number of threads of a newly opened video decoder (see OpenVideoDecoder())
static int
DecoderThreadCount()
{
    return (std::min)((int)MultiThread::getNumCPUs(), OFX_FFMPEG_MAX_THREADS);
}

// Whether the libavcodec loaded at run time (avcodec_version(), not the version of the headers) is a release whose
// H.264 decoder, with frame threads, outputs a picture that it never filled when it applies film grain that it cannot
// synthesize: FFmpeg 8.0.1 to 8.0.3, 8.1 to 8.1.3 and 9.0 to 9.0.2. ff_h274_apply_film_grain() refuses a set of a
// model other than 0, and any frame that is not yuv420p (FFmpeg n8.0.1 libavcodec/h274.c:228-233): also model 0 in
// full-range (yuvj420p, h264_slice.c:903-906), 10-bit, 4:2:2 or 4:4:4 H.264. The decoder allocates a grain buffer for
// every picture with a film grain characteristics SEI (h264_slice.c:524-528 and 207-213); when the synthesis fails,
// it clears needs_fg only in the picture of the decoding thread (h264_picture.c:218-222), while the copies that the
// other frame threads made earlier keep it (h264_picture.c:105), and output_frame() then returns the unfilled grain
// buffer (h264dec.c:864), with no error and no side data that would tell it apart. Fixed by FFmpeg commit 3a78197c4c
// (n8.0.4, n8.1.4, n9.0.3 and n9.1 h264_picture.c:223-225). The library versions of these releases (their
// libavcodec/version.h): 62.11.100 to 62.11.103 (8.0.1 has the version of 8.0, which the plug-ins refuse, see
// FFmpegFile.h), 62.28.100 to 62.28.103 and 63.1.100 to 63.1.102. Development snapshots of FFmpeg's master between
// these releases are not detected, and a distribution's package with the fix backported is still taken as affected.
bool
ffmpegH264FilmGrainBreaksFrameThreads()
{
    const unsigned version = avcodec_version();
    const unsigned major = AV_VERSION_MAJOR(version);
    const unsigned minor = AV_VERSION_MINOR(version);
    const unsigned micro = AV_VERSION_MICRO(version);

    return ((major == 62) && (minor == 11) && (micro < 104)) // 8.0.1 to 8.0.3
        || ((major == 62) && (minor == 28) && (micro < 104)) // 8.1 to 8.1.3
        || ((major == 63) && (minor == 1) && (micro < 103)); // 9.0 to 9.0.2
}

// Whether codec, a decoder, applies film grain right only with one thread: FFmpeg's H.264 decoder with frame threads
// (AV_CODEC_CAP_FRAME_THREADS, which the wrappers of other H.264 decoders don't have) on the versions of
// ffmpegH264FilmGrainBreaksFrameThreads(). A test of the codec, because the defect is in FFmpeg's H.264 decoder alone
// (the HEVC decoder decides whether it synthesizes the grain when the picture starts, n8.0.1
// libavcodec/hevc/hevcdec.c:3357-3366), and no flag, side data or option of FFmpeg says which decoders are affected or
// which frames are wrong.
static bool
FilmGrainNeedsOneThread(const AVCodec* codec)
{
    return (codec->id == AV_CODEC_ID_H264) && (codec->capabilities & AV_CODEC_CAP_FRAME_THREADS) && ffmpegH264FilmGrainBreaksFrameThreads();
}

// The number of threads of a decoder of codec: threadCount, but 1 for a decoder that applies the film grain of its
// stream (exportSideData without AV_CODEC_EXPORT_DATA_FILM_GRAIN) where it does so right only with one thread
// (FilmGrainNeedsOneThread()), as `ffmpeg -threads 1` decodes it right. decode() avoids that for the streams without
// film grain (see Stream::_watchFilmGrain).
static int
FilmGrainThreadCount(const AVCodec* codec,
                     int exportSideData,
                     int threadCount)
{
    if ((threadCount != 1) && !(exportSideData & AV_CODEC_EXPORT_DATA_FILM_GRAIN) && FilmGrainNeedsOneThread(codec)) {
        return 1;
    }

    return threadCount;
}

// Opens codec, a video decoder, in ctx (which has the stream parameters), as every stream's decoder is opened: with
// the time base of the packets, pktTimebase (the stream's AVStream::time_base, as ffplay and the ffmpeg CLI set it,
// FFmpeg n9.1 fftools/ffplay.c:2990, fftools/ffmpeg_dec.c:1593 from fftools/ffmpeg_demux.c:1602; some decoders need
// it, e.g. libjxl for the timestamps of the frames of an animation, libavcodec/libjxldec.c:571-572, and ffv1 for the
// time of a damaged slice in its error message, ffv1dec.c:819-823), with threadCount threads (by default
// multithreaded decoding, DecoderThreadCount(); 1 where frame threads would apply film grain wrongly,
// FilmGrainThreadCount()), the callbacks of SetDecoderCallbacks(), and exportSideData
// (AV_CODEC_EXPORT_DATA_* flags) in AVCodecContext::export_side_data: with
// AV_CODEC_EXPORT_DATA_FILM_GRAIN (the Apply Film Grain switch off, see FFmpegFile::FFmpegFile()), the decoders don't
// synthesize the film grain that the stream carries, and attach its parameters to the frames
// (AV_FRAME_DATA_FILM_GRAIN_PARAMS) instead (FFmpeg n8.1.4 libavcodec/h264_slice.c:526-530, hevc/hevcdec.c:3363-3366,
// vvc/dec.c:771-774, libdav1d.c:228-231 and 569-571). Returns avcodec_open2()'s result.
static int
OpenVideoDecoder(AVCodecContext* ctx,
                 const AVCodec* codec,
                 AVRational pktTimebase,
                 int exportSideData,
                 int threadCount = DecoderThreadCount())
{
    ctx->pkt_timebase = pktTimebase;
    // source: http://git.savannah.gnu.org/cgit/bino.git/tree/src/media_object.cpp

    // Some codecs support multi-threaded decoding (eg mpeg). Its fast but causes problems when opening many
    // readers simultaneously since each opens as many threads as you have cores. This leads to resource
    // starvation and failed reads. Hopefully, getNumCPUs() will give us the right number of usable cores

    // Activate multithreaded decoding. This must be done before opening the codec; see
    // http://lists.gnu.org/archive/html/bino-list/2011-08/msg00019.html
    ctx->thread_count = FilmGrainThreadCount(codec, exportSideData, threadCount);
    // The thread type is FFmpeg's default (frame and slice threads, as the codec supports them).
    // Slice threads only were asked here for codecs that support them, but the test was always
    // false (codecCtx->codec is set by avcodec_open2()), and frame threads have been used.
    SetDecoderCallbacks(ctx);
    ctx->export_side_data = exportSideData;

    return avcodec_open2(ctx, codec, nullptr);
}

// A new decoder of a stream, opened as by OpenVideoDecoder() from the stream parameters par, with the packet time base
// of the decoder that it replaces, old, and exportSideData (see FFmpegFile::openAlphaDecoder() and
// FFmpegFile::flushDecoder()), or nullptr if it does not open. The caller frees it (avcodec_free_context()).
static AVCodecContext*
NewVideoDecoder(const AVCodecParameters* par,
                const AVCodecContext* old,
                const AVCodec* codec,
                int exportSideData,
                int threadCount = DecoderThreadCount())
{
    AVCodecContext* ctx = avcodec_alloc_context3(nullptr);
    if (ctx && (avcodec_parameters_to_context(ctx, par) >= 0)) {
        if (OpenVideoDecoder(ctx, codec, old->pkt_timebase, exportSideData, threadCount) >= 0) {
            return ctx;
        }
    }
    avcodec_free_context(&ctx);

    return nullptr;
}

// The film grain models of the AV_FRAME_DATA_FILM_GRAIN_PARAMS side data of a frame: a bit (1 << AVFilmGrainParamsType)
// per model, 0 for no film grain (a frame may carry several sets, e.g. HEVC with H.274 and AV1 film grain, FFmpeg
// n8.1.4 libavcodec/h2645_sei.c:857-866 and 923-924). The decoders attach them only when they export the film grain
// (AV_CODEC_EXPORT_DATA_FILM_GRAIN, see OpenVideoDecoder()): otherwise they apply it and remove the side data from the
// frames that they output (n8.1.4 libavcodec/h264dec.c:895, hevc/hevcdec.c:3908, vvc/refs.c:317; libdav1d.c:569-570).
static unsigned
FrameFilmGrainModels(const AVFrame* frame)
{
    unsigned models = 0;
    for (int i = 0; i < frame->nb_side_data; ++i) {
        const AVFrameSideData* sd = frame->side_data[i];
        if ((sd->type != AV_FRAME_DATA_FILM_GRAIN_PARAMS) || (sd->size < sizeof(AVFilmGrainParams))) {
            continue;
        }
        const AVFilmGrainParams* params = reinterpret_cast<const AVFilmGrainParams*>(sd->data);
        const unsigned type = unsigned(params->type);
        if ((params->type == AV_FILM_GRAIN_PARAMS_NONE) || (type >= 32)) { // (an AV1 set with apply_grain off, n8.1.4 aom_film_grain.c:161)
            continue;
        }
        models |= 1u << type;
    }

    return models;
}

// Whether two decoded frames (of a software pixel format) differ: their size, their format, or the bytes of the
// pixels of a plane (av_image_fill_linesizes() and av_image_fill_plane_sizes() give the bytes of each row and the rows
// of each plane, without the padding of AVFrame::linesize)
static bool
FramePixelsDiffer(const AVFrame* a,
                  const AVFrame* b)
{
    if ((a->format != b->format) || (a->width != b->width) || (a->height != b->height)) {
        return true;
    }
    const AVPixelFormat format = AVPixelFormat(a->format);
    int rowBytes[4] = { 0 };
    if (av_image_fill_linesizes(rowBytes, format, a->width) < 0) {
        return true;
    }
    const ptrdiff_t linesizes[4] = { rowBytes[0], rowBytes[1], rowBytes[2], rowBytes[3] };
    size_t planeBytes[4] = { 0 };
    if (av_image_fill_plane_sizes(planeBytes, format, a->height, linesizes) < 0) {
        return true;
    }
    for (int p = 0; p < 4; ++p) {
        if ((rowBytes[p] <= 0) || !a->data[p] || !b->data[p]) {
            continue;
        }
        const size_t rows = planeBytes[p] / size_t(rowBytes[p]);
        for (size_t y = 0; y < rows; ++y) {
            if (std::memcmp(a->data[p] + ptrdiff_t(y) * a->linesize[p], b->data[p] + ptrdiff_t(y) * b->linesize[p], size_t(rowBytes[p])) != 0) {
                return true;
            }
        }
    }

    return false;
}

// Opens the demuxer of filename in *context (null on failure) and returns avformat_open_input()'s result. The
// constructor and scanFilmGrain() both open the file with it, so that the scan finds the constructor's streams.
static int
OpenDemuxer(const string& filename,
            AVFormatContext** context)
{
    // Bug 51016: the most data, in bytes, that avformat_find_stream_info() reads to determine the frame information.
    // It must be large enough to read both video tracks of a stereo QuickTime file, otherwise the streams could be
    // reported with different properties when they are the same. FFmpeg's default is 5 MB; 100 MB is enough for large
    // stereo QuickTime files.
    constexpr int64_t kProbeSize = 100000000;

    AVDictionary* demuxerOptions = nullptr;
    // QuickTime reference files: read the external tracks (an option of mov/mp4/3gp only,
    // https://ffmpeg.org/ffmpeg-formats.html#Options-1)
    av_dict_set(&demuxerOptions, "enable_drefs", "1", 0);
    // Scan every program map table, as ffmpeg, ffprobe and ffplay do (FFmpeg n9.0.2 fftools/ffmpeg_demux.c:2163-2166,
    // fftools/ffprobe.c:2574-2577, fftools/ffplay.c:2916-2919; an option of MPEG-TS only). Otherwise
    // avformat_find_stream_info() may leave the average frame rate unknown (e.g. MPEG-1 video in MPEG-TS), and
    // av_guess_frame_rate() cannot tell a field rate from a frame rate.
    av_dict_set(&demuxerOptions, "scan_all_pmts", "1", 0);
    // (the demuxers that do not have an option ignore it)
    const int openError = avformat_open_input(context, filename.c_str(), nullptr, &demuxerOptions);
    // On success, demuxerOptions is replaced with a dict of the options that were not found; on failure,
    // avformat_open_input() leaves it as is (libavformat/demux.c, avformat_open_input(), "fail:" frees only its copy).
    // Free it in both cases.
    av_dict_free(&demuxerOptions);
    if (openError >= 0) {
        (*context)->probesize = kProbeSize;
    }

    return openError;
}

// Owners of a demuxer, a decoder and a frame (R.1)
struct FormatContextClose {
    void operator()(AVFormatContext* fmt) const { avformat_close_input(&fmt); }
};
struct CodecContextFree {
    void operator()(AVCodecContext* ctx) const { avcodec_free_context(&ctx); }
};
struct FrameFree {
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameFree>;

// The most frames that a decoder of scanFilmGrain() may output ahead of the other one: past it, a frame of the first
// decoder is scanned without its pair, and a frame of the second one is dropped
constexpr size_t kMaxGrainFrameLag = 16;

// A frame of the first decoder of scanFilmGrain(), and its pair from the second one (nullptr if it has none)
struct GrainFramePair {
    FramePtr exported;
    FramePtr applied;
};

// The frames of the two decoders of scanFilmGrain(), the one that exports the film grain and the one that applies it,
// paired by their best_effort_timestamp, which both decoders compute from the same packets: a frame that only one
// decoder outputs (e.g. after an error in the synthesis of the grain) is left unpaired, and the frames after it are
// still paired with their own. Frames without a timestamp are paired in their output order.
class GrainFramePairs {
public:
    // Adds the frames that the decoders output (applying: nullptr once the second decoder is stopped)
    void receive(AVCodecContext* exporting,
                 AVCodecContext* applying)
    {
        drain(exporting, &_exported);
        if (applying) {
            drain(applying, &_applied);
        }
    }

    // The frames of the second decoder are not used any more
    void clearApplied() { _applied.clear(); }

    // Takes the next frame of the first decoder and its pair. None if there is no frame, or if its pair may still come:
    // the second decoder outputs more frames (!last) and the first one is less than kMaxGrainFrameLag frames ahead.
    std::optional<GrainFramePair> next(bool last)
    {
        if (_exported.empty()) {
            // (frames that the first decoder does not output, or not yet: dropped only once no frame of the first
            // decoder can be their pair, since a decoder with frame threads outputs more frames at once at the end of
            // the stream, up to its thread count and the frames that it delays, n9.1 libavcodec/pthread_frame.c:560-630)
            while (_applied.size() > kMaxGrainFrameLag) {
                _applied.pop_front();
            }

            return std::nullopt;
        }
        const int64_t ts = _exported.front()->best_effort_timestamp;
        const auto hasTimestamp = [](const FramePtr& f) { return f->best_effort_timestamp != int64_t(AV_NOPTS_VALUE); };
        if (hasTimestamp(_exported.front())) {
            // (frames of the second decoder that the first one did not output)
            while (!_applied.empty() && hasTimestamp(_applied.front()) && (_applied.front()->best_effort_timestamp < ts)) {
                _applied.pop_front();
            }
        }
        if (_applied.empty() && !last && (_exported.size() <= kMaxGrainFrameLag)) {
            return std::nullopt;
        }
        const bool paired = !_applied.empty() && (!hasTimestamp(_exported.front()) || !hasTimestamp(_applied.front()) || (_applied.front()->best_effort_timestamp == ts));
        GrainFramePair pair;
        pair.exported = std::move(_exported.front());
        _exported.pop_front();
        if (paired) {
            pair.applied = std::move(_applied.front());
            _applied.pop_front();
        }

        return pair;
    }

private:
    // Moves the frames that the decoder c has output to the end of frames
    static void drain(AVCodecContext* c,
                      std::deque<FramePtr>* frames)
    {
        while (true) {
            FramePtr f(av_frame_alloc());
            if (!f || (avcodec_receive_frame(c, f.get()) < 0)) {
                return;
            }
            frames->push_back(std::move(f));
        }
    }

    std::deque<FramePtr> _exported; // the frames of the first decoder, not scanned yet
    std::deque<FramePtr> _applied; // the frames of the second decoder, not paired yet
};
// (see FFmpegFile.h) On a demuxer of its own (OpenDemuxer(), as the constructor's), so that the demuxer and the
// decoders of decode() are not used, and _lock is held only to read the stream parameters: renders go on during the
// scan. Seeking decode()'s demuxer back to the start may read much of a file (e.g. a Matroska file without cues), which
// the open of the file must not do. A demuxer that creates its streams while it reads (AVFMTCTX_NOHEADER, e.g. MPEG-PS
// and FLV, n8.1.4 libavformat/mpeg.c:141 and flvdec.c:934) has its streams found as the constructor does
// (avformat_find_stream_info(), with its probesize). The stream is the one of the same index, with the same codec (else
// it is not found). Every frame is decoded, since the film grain may change on any frame (an AV1 frame header
// signals apply_grain and update_grain, n8.1.4 libavcodec/cbs_av1_syntax_template.c:1222-1234; an H.274 SEI may be on
// any picture), and no generic property of a codec says that it does not: by a decoder opened as decode()'s
// (OpenVideoDecoder(), with its threads, or one for maxFrames 1: the first frame then comes without the delay of frame
// threads; one also where FilmGrainThreadCount() gives the second decoder one, so that both output their frames with
// the same delay), with AV_CODEC_EXPORT_DATA_FILM_GRAIN, so that the grain is not synthesized. A decoder that ignores
// the flag (e.g. libaom-av1, n8.1.4 libavcodec/libaomdec.c) exports nothing: its film grain is not seen. The deprecated
// FF_CODEC_PROPERTY_FILM_GRAIN of AVCodecContext::properties is not used (FF_API_CODEC_PROPS, n8.1.4
// libavcodec/version_major.h:43; removed in FFmpeg 9). Whether FFmpeg synthesizes the grain of a frame is seen on the
// frame itself: a second decoder, opened as the first one but without the flag, decodes the same packets, and the grain
// is synthesized where its frame differs from the first decoder's (FramePixelsDiffer()). FFmpeg has no API that says
// whether a decoder applies the grain, and its decoders don't decide alike: the HEVC and VVC decoders apply the set
// that av_film_grain_params_select() matches to the frame (n9.1 libavcodec/hevc/hevcdec.c:3554-3558 and 3689), and
// the H.264 decoder its single H.274 set even when the set has a colour description of its own that differs from the
// stream's (n9.1 libavcodec/h264_slice.c:527-541, h264_picture.c:213-219); both synthesize H.274 only for model 0 on
// 8-bit 4:2:0 (ff_h274_film_grain_params_supported(), n9.1 libavcodec/h274.h:39-42). The frames of the two decoders are
// paired by their timestamps (GrainFramePairs). A frame of the first decoder that has no pair (none came within
// kMaxGrainFrameLag frames, which bounds the frames held, or the second decoder did not output it) counts as not
// synthesized; that frame alone, since the frames after it are paired by their own timestamps. Once some frames are
// synthesized and some are not, the rest of the stream cannot change what File Info says (getFileInfo()): the second
// decoder is then stopped, and the first one alone scans the frames that remain. The scan also runs with the Apply Film
// Grain switch off, since its result is kept for the file when the switch changes (ReadFFmpeg). The frames are numbered
// as decode() numbers them (Stream::ptsToFrame() of their best_effort_timestamp; by their count without one). The scan
// of the first frame (maxFrames 1) reads at most kMaxOpenScanPackets packets, as the probes of the constructor.
bool
FFmpegFile::scanFilmGrain(int streamIndex,
                          const std::function<bool(double)>& progress,
                          FilmGrainScan* scan,
                          string* error,
                          int maxFrames) const
{
    *scan = FilmGrainScan();
    scan->firstFrameOnly = (maxFrames == 1);
    const Stream* stream = getStream(streamIndex);
    if (!stream || !_context) {
        *error = "no video stream";
        return false;
    }
    scan->streamFrames = int(stream->_frames);
    AVFormatContext* opened = nullptr;
    const int openError = OpenDemuxer(_filename, &opened);
    char err[AV_ERROR_MAX_STRING_SIZE] = { 0 };
    if (openError < 0) {
        *error = string("cannot open the file again (") + av_make_error_string(err, sizeof(err), openError) + ")";
        return false;
    }
    const std::unique_ptr<AVFormatContext, FormatContextClose> fmt(opened);
    if ((fmt->ctx_flags & AVFMTCTX_NOHEADER) && (avformat_find_stream_info(fmt.get(), nullptr) < 0)) {
        *error = "cannot find the streams of the file again";
        return false;
    }
    const int idx = stream->_idx;
    // the decoder that exports the film grain, and the one that applies it
    const std::unique_ptr<AVCodecContext, CodecContextFree> ctx(avcodec_alloc_context3(stream->_videoCodec));
    std::unique_ptr<AVCodecContext, CodecContextFree> applying(avcodec_alloc_context3(stream->_videoCodec));
    if (!ctx || !applying) {
        *error = "out of memory";
        return false;
    }
    {
#ifdef OFX_IO_MT_FFMPEG
        AutoMutex guard(_lock); // (the parameters of the stream, which decode() reads)
#endif
        if ((unsigned(idx) >= fmt->nb_streams) || (fmt->streams[idx]->codecpar->codec_id != stream->_avstream->codecpar->codec_id)) {
            *error = "the stream is not found again";
            return false;
        }
        if ((avcodec_parameters_to_context(ctx.get(), stream->_avstream->codecpar) < 0) ||
            (avcodec_parameters_to_context(applying.get(), stream->_avstream->codecpar) < 0)) {
            *error = "cannot read the stream parameters";
            return false;
        }
    }
    // (both with the threads of the decoder that applies the grain, FilmGrainThreadCount(): 1 for H.264 on the FFmpeg
    // versions of ffmpegH264FilmGrainBreaksFrameThreads(), whether or not the stream has film grain, since the frames
    // of the two decoders are paired from the first one on, see above)
    const int threads = (maxFrames == 1) ? 1 : FilmGrainThreadCount(stream->_videoCodec, 0, DecoderThreadCount());
    int res = OpenVideoDecoder(ctx.get(), stream->_videoCodec, fmt->streams[idx]->time_base, AV_CODEC_EXPORT_DATA_FILM_GRAIN, threads);
    if (res >= 0) {
        res = OpenVideoDecoder(applying.get(), stream->_videoCodec, fmt->streams[idx]->time_base, 0, threads);
    }
    if (res < 0) {
        *error = string("cannot open the decoder (") + av_make_error_string(err, sizeof(err), res) + ")";
        return false;
    }
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        fmt->streams[i]->discard = (int(i) == idx) ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    const auto enough = [&]() { return (maxFrames > 0) && (scan->frames >= maxFrames); };
    // scans the next frame of the first decoder, with its frame from the second one (nullptr if it has none)
    const auto scanFrame = [&](const AVFrame* f, const AVFrame* withGrain) {
        ++scan->frames;
        const int64_t ts = f->best_effort_timestamp;
        const int frame = (ts != int64_t(AV_NOPTS_VALUE)) ? stream->ptsToFrame(ts) + 1 : scan->frames;
        scan->lastFrame = frame;
        if (const unsigned models = FrameFilmGrainModels(f)) {
            ++scan->withGrain;
            scan->first = (scan->withGrain == 1) ? frame : (std::min)(scan->first, frame);
            scan->last = (scan->withGrain == 1) ? frame : (std::max)(scan->last, frame);
            scan->models |= models;
            ((withGrain && FramePixelsDiffer(f, withGrain)) ? scan->synthesized : scan->notSynthesized) = true;
        }
    };
    GrainFramePairs pairs;
    // flush: after the end of the stream, the frames of the first decoder that remain unpaired are scanned alone
    const auto receive = [&](bool flush) {
        pairs.receive(ctx.get(), applying.get());
        while (!enough()) {
            const std::optional<GrainFramePair> pair = pairs.next(flush || !applying);
            if (!pair) {
                break;
            }
            scanFrame(pair->exported.get(), pair->applied.get());
            if (applying && scan->synthesized && scan->notSynthesized) {
                applying.reset(); // (the result can't change any more, see above)
                pairs.clearApplied();
            }
        }
    };
    // the fraction of the file read, from the position of the packets (avio_size() of a seekable input)
    const int64_t size = fmt->pb ? avio_size(fmt->pb) : -1;
    double done = 0.;
    MyAVPacket avPacket;
    for (int packets = 0; !enough(); ++packets) {
        if ((maxFrames == 1) && (packets >= kMaxOpenScanPackets)) {
            break;
        }
        const int read = av_read_frame(fmt.get(), avPacket.pkt());
        if (read < 0) {
            scan->failed = (read != AVERROR_EOF);
            break;
        }
        if ((size > 0) && (avPacket->pos >= 0)) {
            done = (std::min)(1., double(avPacket->pos) / double(size));
        }
        if (avPacket->stream_index == idx) {
            (void)avcodec_send_packet(ctx.get(), avPacket.pkt()); // (a damaged frame is not counted)
            if (applying) {
                (void)avcodec_send_packet(applying.get(), avPacket.pkt());
            }
            receive(false);
        }
        av_packet_unref(avPacket.pkt());
        if (((packets % 16) == 0) && !progress(done)) {
            scan->cancelled = true;
            break;
        }
    }
    if (!scan->cancelled && !enough()) {
        (void)avcodec_send_packet(ctx.get(), nullptr);
        if (applying) {
            (void)avcodec_send_packet(applying.get(), nullptr);
        }
        receive(true);
    }
    if (!scan->cancelled) {
        (void)progress(1.);
    }

    return true;
} // FFmpegFile::scanFilmGrain

// The stream signals an alpha channel that its parameters may not show (#642): the alpha_mode tag of the stream, set
// by the Matroska and WebM demuxer from the AlphaMode of the track (FFmpeg n9.1 libavformat/matroskadec.c:3079-3081;
// its muxer writes it for a stream with an alpha pixel format or that tag, libavformat/matroskaenc.c:1811-1822). The
// alpha of such a VP8 or VP9 stream is not in the bitstream but in the BlockAdditional of each block, which the
// demuxer gives as AV_PKT_DATA_MATROSKA_BLOCKADDITIONAL side data (matroskadec.c:4155-4161), and the stream parameters
// say yuv420p: only a decoder that reads the side data outputs the alpha (yuva420p in libavcodec/libvpxdec.c:248-266
// and 136-138; the native vp8 and vp9 decoders ignore it).
static bool
StreamSignalsAlpha(const AVStream* avstream)
{
    const AVDictionaryEntry* tag = av_dict_get(avstream->metadata, "alpha_mode", nullptr, 0);

    return tag && (std::strtol(tag->value, nullptr, 0) != 0);
}

// For a stream that signals an alpha channel (StreamSignalsAlpha()) that its decoder, avcodec_find_decoder()'s, does
// not output: opens another decoder of the same codec ID that outputs it instead, and returns true. A decoder lists no
// pixel formats (avcodec_get_supported_config() gives none for most, e.g. libavcodec/libvpxdec.c:362-376 and 386-400:
// the format depends on the stream), so each one is asked for the format of the first packet
// (probeDecoderPixelFormat()), in the order of av_codec_iterate(), which avcodec_find_decoder() also follows
// (libavcodec/allcodecs.c:972-1001). Only the decoders that FFmpeg itself probes with: not those with
// AV_CODEC_CAP_AVOID_PROBING or AV_CODEC_CAP_EXPERIMENTAL (the mask of ff_find_probe_decoder(), FFmpeg n9.1
// libavformat/demux.c:88-96, e.g. the hybrid QSV decoders), nor the hardware ones (AV_CODEC_CAP_HARDWARE), which need a
// device. As decoderPixelFormat(), this is done after the other probes of the stream (whose packets read at open it
// would make them read again), and only on a seekable input: the probe reads the first packet again. The decoder is
// opened as the first one was (OpenVideoDecoder()). The ffmpeg CLI decodes the alpha only when it is given the
// decoder (-c:v libvpx-vp9 before -i).
bool
FFmpegFile::openAlphaDecoder(Stream& stream)
{
    if (!IsSeekableInput(_context)) {
        return false;
    }
    const AVCodec* const first = stream._videoCodec;
    void* it = nullptr;
    for (const AVCodec* codec = av_codec_iterate(&it); codec; codec = av_codec_iterate(&it)) {
        if (!av_codec_is_decoder(codec) || (codec->id != first->id) || (codec == first) ||
            (codec->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_AVOID_PROBING | AV_CODEC_CAP_EXPERIMENTAL)) ||
            !FFmpeg::pixelFormatAlpha(probeDecoderPixelFormat(stream, codec))) {
            continue;
        }
        if (AVCodecContext* ctx = NewVideoDecoder(stream._avstream->codecpar, stream._codecContext, codec, stream._codecContext->export_side_data)) {
#if TRACE_FILE_OPEN
            std::cout << "      Decoder \"" << codec->name << "\" outputs the alpha channel that the stream signals, instead of \"" << first->name << "\"" << std::endl;
#endif
            avcodec_free_context(&stream._codecContext);
            stream._codecContext = ctx;
            stream._videoCodec = codec;

            return true;
        }
    }

    return false;
}

// constructor
FFmpegFile::FFmpegFile(const string& filename,
                       bool applyFilmGrain)
    : _filename(filename)
    , _applyFilmGrain(applyFilmGrain)
    , _context(nullptr)
    , _streams()
    , _demuxedStream(nullptr)
    , _errorMsg()
    , _warning()
    , _decodedGrain(0)
    , _invalidState(false)
    , _seekCount(0)
    , _startSeekCount(0)
    , _bytesReadAtOpen(0)
    , _readAtOpen(false)
    , _damagedPacketWarned(false)
    , _packetsEnd(AV_NOPTS_VALUE)
#ifdef OFX_IO_MT_FFMPEG
    , _lock()
    , _invalidStateLock()
#endif
{
#ifdef OFX_IO_MT_FFMPEG
    // MultiThread::AutoMutex guard(_lock); // not needed in a constructor: we are the only owner
#endif

#if TRACE_FILE_OPEN
    std::cout << "FFmpeg Reader=" << this << "::c'tor(): filename=" << filename << std::endl;
#endif

    assert(!_filename.empty());
    CHECK(OpenDemuxer(_filename, &_context));
    assert(_context);

    CHECK(avformat_find_stream_info(_context, nullptr));
    const std::vector<std::vector<uint8_t>> firstPalettes = readFirstPalettes();

#if TRACE_FILE_OPEN
    std::cout << "  " << _context->nb_streams << " streams:" << std::endl;
#endif

    // fill the array with all available video streams
    // #209: why the first refused video stream was refused, shown in the error if no stream is left (empty: none was)
    string unsupportedReason;
    auto refuse = [&unsupportedReason](const string& reason) {
        if (unsupportedReason.empty()) {
            unsupportedReason = reason;
        }
    };

    // the output pixel format of the first stream from its opened decoder's format, before decoderPixelFormat() (the
    // early check of the views, below)
    AVPixelFormat firstOpenedOutputPixelFormat = AV_PIX_FMT_NONE;
    // find all streams that the library is able to decode
    for (unsigned i = 0; i < _context->nb_streams; ++i) {
#if TRACE_FILE_OPEN
        std::cout << "    FFmpeg stream index " << i << ": ";
#endif
        AVStream* avstream = _context->streams[i];

        // be sure to have a valid stream
        if (!avstream) {
#if TRACE_FILE_OPEN
            std::cout << "No valid stream, skipping..." << std::endl;
#endif
            continue;
        }

        AVCodecContext* codecCtx = avcodec_alloc_context3(nullptr);
        if (!codecCtx) {
#if TRACE_FILE_OPEN
            std::cout << "No valid codec context, skipping..." << std::endl;
#endif
            continue;
        }

        int ret = avcodec_parameters_to_context(codecCtx, avstream->codecpar);
        if (ret < 0) {
#if TRACE_FILE_OPEN
            std::cout << "Could not convert to context, skipping..." << std::endl;
#endif
            avcodec_free_context(&codecCtx);
            continue;
        }

        // considering only video streams, skipping audio
        if (codecCtx->codec_type != AVMEDIA_TYPE_VIDEO) {
#if TRACE_FILE_OPEN
            std::cout << "Not a video stream, skipping..." << std::endl;
#endif
            avcodec_free_context(&codecCtx);
            continue;
        }
        // find the codec, before the pixel format: without a decoder, avformat_find_stream_info() can not tell the
        // pixel format of most streams (e.g. ProRes in QuickTime), which would hide the reason (#209)
        const AVCodec* videoCodec = avcodec_find_decoder(codecCtx->codec_id);
        if (videoCodec == nullptr) {
#if TRACE_FILE_OPEN
            std::cout << "Decoder not found, skipping..." << std::endl;
#endif
            // (a codec that FFmpeg does not know, e.g. AV_CODEC_ID_NONE for an unknown tag, has no descriptor)
            refuse(avcodec_descriptor_get(codecCtx->codec_id) ? string("this FFmpeg build has no ") + avcodec_get_name(codecCtx->codec_id) + " decoder"
                                                              : string("the codec of this stream is unknown to FFmpeg"));
            avcodec_free_context(&codecCtx);
            continue;
        }
        if (codecCtx->pix_fmt == AV_PIX_FMT_NONE) {
#if TRACE_FILE_OPEN
            std::cout << "Unknown pixel format, skipping..." << std::endl;
#endif
            avcodec_free_context(&codecCtx);
            continue;
        }

        // skip if the codec can't be open
        // (with Apply Film Grain on, a decoder that applies it right only with one thread, on the FFmpeg versions of
        // ffmpegH264FilmGrainBreaksFrameThreads(), exports it instead while the stream has none, see
        // Stream::_watchFilmGrain; not on an input that can't seek, where the restart could not go back to the
        // keyframe, see IsSeekableInput(): on those versions, FilmGrainThreadCount() then gives it 1 thread from the
        // start)
        const bool canRestart = (DecoderThreadCount() > 1) && IsSeekableInput(_context);
        const bool watchFilmGrain = _applyFilmGrain && FilmGrainNeedsOneThread(videoCodec) && canRestart;
        if ((ret = OpenVideoDecoder(codecCtx, videoCodec, avstream->time_base, (_applyFilmGrain && !watchFilmGrain) ? 0 : AV_CODEC_EXPORT_DATA_FILM_GRAIN)) < 0) {
#if TRACE_FILE_OPEN
            std::cout << "Decoder \"" << videoCodec->name << "\" failed to open, skipping..." << std::endl;
#endif
            char err[AV_ERROR_MAX_STRING_SIZE] = { 0 };
            refuse(string("the ") + videoCodec->name + " decoder can not decode this stream (" + av_make_error_string(err, sizeof(err), ret) + ")");
            avcodec_free_context(&codecCtx);
            continue;
        }

#if TRACE_FILE_OPEN
        std::cout << "Video decoder \"" << videoCodec->name << "\" opened ok, getting stream properties:" << std::endl;
#endif

        if (!_streams.empty()) {
            // Assume that if this stream's properties don't match those of the zeroth stream then it doesn't
            // correspond to an alternative view.
            // This may turn out to be either too stringent or pointlessly lax, we'll have to see what users
            // make of it. The way to handle this properly is to provide a knob allowing the user to map views
            // to streams.
            if (!CheckStreamPropertiesMatch(_streams[0]->_avstream, avstream)) {
#if TRACE_FILE_OPEN
                std::cout << "Stream properties do not match those of first video stream, ignoring this stream." << std::endl;
#endif
                avcodec_free_context(&codecCtx);
                continue;
            }
        }
        std::unique_ptr<Stream> stream = std::make_unique<Stream>(); // (owns the codec context from here)
        stream->_idx = i;
        if (i < firstPalettes.size()) { // not a stream found after readFirstPalettes()
            stream->_palette = firstPalettes[i];
        }
        stream->_avstream = avstream;
        stream->_codecContext = codecCtx;
        stream->_videoCodec = videoCodec;
        stream->_watchFilmGrain = watchFilmGrain;
        stream->_intraOnlyCodec = IsIntraOnly(codecCtx);
        stream->_avFrame = av_frame_alloc(); // avcodec_alloc_frame();
        stream->_avIntermediateFrame = av_frame_alloc();
        stream->_avHeldFrame = av_frame_alloc();
        stream->_avNextFrame = av_frame_alloc();
        stream->_pendingPacket = av_packet_alloc();

        {
            const int bitDepth = FFmpeg::pixelFormatMaxComponentDepth(stream->_codecContext->pix_fmt);
            if (bitDepth == 0) {
                // no descriptor, or no component (an opened decoder has a known pixel format)
                const char* pixFmtName = av_get_pix_fmt_name(stream->_codecContext->pix_fmt);
                refuse(string("the ") + (pixFmtName ? pixFmtName : "unknown") + " pixel format of the " + videoCodec->name + " decoder has no components");
                continue;
            }
            stream->_bitDepth = bitDepth;
            // The output is RGBA if the pixel format has an alpha channel (AV_PIX_FMT_FLAG_ALPHA), else RGB (an alpha
            // layer that the opened decoder's format does not show yet is found after the probes, see below). This is
            // the flag, not the component count: the palette of PAL8 has an alpha channel, but its descriptor has 1
            // component (the index), and gray + alpha (ya8, ya16) has 2 (FFmpeg n9.0.2 libavutil/pixdesc.h:138-147,
            // libavutil/pixdesc.c:427-436 and 1836-1863). Every descriptor with 4 components has the flag.
            stream->_numberOfComponents = FFmpeg::pixelFormatAlpha(stream->_codecContext->pix_fmt) ? 4 : 3;
        }
        stream->_outputPixelFormat = OutputPixelFormat(stream->_bitDepth, stream->_numberOfComponents == 4);
        // ReadFFmpeg sizes the decode buffer of every view from the first stream (its bit depth and component count,
        // which give the output pixel format): a stream that decodes to another output pixel format (e.g. a 10-bit
        // stream after an 8-bit one) is not a view. Checked early on the opened decoders' formats, so that a stream
        // that is not a view is not probed: against the first stream's before its probe (two streams with an alpha
        // layer both open without alpha), and again after the probes (below).
        if (!_streams.empty() && (stream->_outputPixelFormat != firstOpenedOutputPixelFormat)) {
#if TRACE_FILE_OPEN
            std::cout << "Output pixel format differs from that of the first video stream, ignoring this stream." << std::endl;
#endif
            continue;
        }
#if TRACE_FILE_OPEN
        std::cout << "      Timebase=" << avstream->time_base.num << "/" << avstream->time_base.den << " s/tick" << std::endl;
        std::cout << "      Duration=" << avstream->duration << " ticks, " << double(avstream->duration) * double(avstream->time_base.num) / double(avstream->time_base.den) << " s" << std::endl;
        std::cout << "      BitDepth=" << stream->_bitDepth << std::endl;
        std::cout << "      NumberOfComponents=" << stream->_numberOfComponents << std::endl;
#endif

        // Indexes of formats with timestamp discontinuities cannot be trusted (see Stream::decodeForwardIsCheaper()).
        stream->_indexReliable = !HasTsDiscontinuities(_context);
        // (see Stream::knownIntraRestartTs())
        stream->_indexHasEverySample = stream->_indexReliable && IndexHoldsEverySample(avstream);

        // The frame rate is GuessFrameRate()'s, av_guess_frame_rate()'s but in short movies (1 fps, the default
        // value, if it is unknown), as in ffmpeg and ffplay: AVStream::r_frame_rate
        // may be the field rate of a codec that can code fields (AV_CODEC_PROP_FIELDS), e.g. twice the frame rate
        // of progressive MPEG-1 or H.264 (libavformat/demux.c:3061-3068), and av_guess_frame_rate() then gives
        // the codec frame rate (libavformat/avformat.c:807-829). ffprobe shows r_frame_rate as is.
        const AVRational frameRate = GuessFrameRate(_context, avstream);
        if ((frameRate.num > 0) && (frameRate.den > 0)) {
            stream->_fpsNum = frameRate.num;
            stream->_fpsDen = frameRate.den;
            const FieldScan scan = scanFieldPackets(*stream);
            stream->_fieldPackets = scan.fields;
            if (scan.atFrameTimes) {
                // One decoded frame for two timestamps: half of av_guess_frame_rate(), the rate of the field
                // timestamps, not of GuessFrameRate()'s short-movie average (#518), which counts the last packet as
                // lasting a frame when it lasts a field (a 20-frame field-rate MP4 copy had an average of 2000/41, read
                // at 24.39 fps instead of 25).
                const AVRational guessed = av_guess_frame_rate(_context, avstream, nullptr);
                const AVRational fieldRate = ((guessed.num > 0) && (guessed.den > 0)) ? guessed : frameRate;
                const AVRational half = av_div_q(fieldRate, AVRational { 2, 1 });
                stream->_fpsNum = half.num;
                stream->_fpsDen = half.den;
            }
#if TRACE_FILE_OPEN
            std::cout << "      Framerate=" << stream->_fpsNum << "/" << stream->_fpsDen << ", " << double(stream->_fpsNum) / double(stream->_fpsDen) << " fps" << std::endl;
#endif
        }
#if TRACE_FILE_OPEN
        else {
            std::cout << "      Framerate unspecified, assuming 1 fps" << std::endl;
        }
#endif

        stream->_width = codecCtx->width;
        stream->_height = codecCtx->height;
#if TRACE_FILE_OPEN
        std::cout << "      Image size=" << stream->_width << "x" << stream->_height << std::endl;
#endif

        // set aspect ratio
        stream->_aspect = Stream::GetStreamAspectRatio(stream.get());

        // set stream start time and numbers of frames
        indexUntimedPackets(*stream);
        stream->_startPTS = getStreamStartTime(*stream);
        if (stream->_ptsOnFirstPacketOnly) {
#if TRACE_FILE_OPEN
            std::cout << "Decoder \"" << videoCodec->name << "\" in format \"" << _context->iformat->name << "\" disallowed because only the first packet has a PTS, skipping..." << std::endl;
#endif
            // the frames of this stream can not be placed in time (see probeStreamStart())
            refuse(string("only the first packet of the ") + avcodec_get_name(codecCtx->codec_id) + " stream has a timestamp in the "
                   + _context->iformat->name + " container, so its frames can not be located; remuxing it into a container that stores "
                   "timestamps may help (e.g. ffmpeg -fflags +genpts -i input -c copy output.mkv)");
            continue;
        }
        // (before getStreamFrames(), whose end probe corrects the shifted timestamps of the last frames, see
        // probeEnd())
        stream->_timestampsMayShift = timestampsMayShift(*stream);
        stream->_correctHighRuns = stream->_timestampsMayShift && packetsInPresentationOrder(*stream);
        stream->_frames = getStreamFrames(*stream);

        // The decoder's format may have an alpha channel that the opened decoder's does not have yet (see
        // decoderPixelFormat(), after the probes of the stream, and only for a stream of several layers), or a stream
        // that signals an alpha channel that its decoder drops is decoded by one that outputs it, if this FFmpeg build
        // has one (see openAlphaDecoder(); otherwise its alpha is dropped, with a warning, below): the output is then
        // RGBA. Every stream is checked again against the first one, which may have become RGBA.
        const AVPixelFormat openedOutputPixelFormat = stream->_outputPixelFormat;
        if ((stream->_numberOfComponents == 3) &&
            (FFmpeg::pixelFormatAlpha(decoderPixelFormat(*stream)) || (StreamSignalsAlpha(avstream) && openAlphaDecoder(*stream)))) {
            codecCtx = stream->_codecContext; // (openAlphaDecoder() freed the first one)
            stream->_numberOfComponents = 4;
            stream->_outputPixelFormat = OutputPixelFormat(stream->_bitDepth, true);
#if TRACE_FILE_OPEN
            std::cout << "      NumberOfComponents=4 (the decoder's format has alpha)" << std::endl;
#endif
        }
        if (!_streams.empty() && (stream->_outputPixelFormat != _streams[0]->_outputPixelFormat)) {
#if TRACE_FILE_OPEN
            std::cout << "Output pixel format differs from that of the first video stream, ignoring this stream." << std::endl;
#endif
            continue;
        }
        if (_streams.empty()) {
            firstOpenedOutputPixelFormat = openedOutputPixelFormat;
        }
        if ((stream->_numberOfComponents == 3) && StreamSignalsAlpha(avstream) && _warning.empty()) {
            // (no decoder of the codec outputs the alpha of this stream, or the input is not seekable, see
            // openAlphaDecoder())
            _warning = string("The ") + avcodec_get_name(codecCtx->codec_id) + " video signals an alpha channel" +
                       (IsSeekableInput(_context) ? " that no decoder of this FFmpeg build outputs for it"
                                                  : ", but this input can't be read twice to find a decoder that outputs it") +
                       ": it is read as opaque.";
        }

        // save the stream
        _streams.push_back(std::move(stream));
    }
    // A truncated file whose index (e.g. MOV/MP4 with the index at the start) has samples beyond the end of the
    // file: the frames from the first of them on fail, whatever the render order (otherwise, it is only known
    // when the partial last packet is read, see demuxAndDecode()).
    if (_context && _context->pb) {
        const int64_t size = avio_size(_context->pb);
        for (size_t s = 0; (size > 0) && (s < _streams.size()); ++s) {
            Stream* st = _streams[s].get();
            const int entries = avformat_index_get_entries_count(st->_avstream);
            int64_t truncatedTs = AV_NOPTS_VALUE;
            for (int i = 0; i < entries; ++i) {
                const AVIndexEntry* e = avformat_index_get_entry(st->_avstream, i);
                if (e && (e->pos >= 0) && (e->size > 0) && (e->pos + e->size > size) && (e->timestamp != int64_t(AV_NOPTS_VALUE)) &&
                    ((truncatedTs == int64_t(AV_NOPTS_VALUE)) || (e->timestamp < truncatedTs))) {
                    truncatedTs = e->timestamp;
                }
            }
            if (truncatedTs != int64_t(AV_NOPTS_VALUE)) {
                st->_truncatedFrame = (std::max)(0, st->ptsToFrame(truncatedTs)); // a DTS: at or before the frame
            }
        }
    }
    _bytesReadAtOpen = (_context && _context->pb) ? _context->pb->bytes_read : 0;
    if (_streams.empty()) {
        const string error = unsupportedReason.empty() ? string("unable to find video stream")
                                                       : "unsupported codec or format/codec combination: " + unsupportedReason;
        setError(error.c_str());
    }
}

// destructor
FFmpegFile::~FFmpegFile()
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_lock);
#endif

    _streams.clear();

    if (_context) {
        avformat_close_input(&_context);
        av_free(_context);
    }
    _filename.clear();
    _errorMsg.clear();
}

const FFmpegFile::Stream*
FFmpegFile::getStream(int streamIndex) const
{
    assert(streamIndex >= 0);
    if (_streams.empty()) {
        return nullptr;
    }
    // _streams is only set by the constructor: no lock needed
    return ((streamIndex >= 0) && (static_cast<size_t>(streamIndex) < _streams.size())) ? _streams[streamIndex].get() : _streams[0].get();
}

FFmpegFile::Stream*
FFmpegFile::getStream(int streamIndex)
{
    return const_cast<Stream*>(static_cast<const FFmpegFile*>(this)->getStream(streamIndex));
}

std::string
FFmpegFile::getColorspaceMetadata() const
{
#ifdef OFX_IO_MT_FFMPEG
    // av_read_frame() (in decode()) may update _context->metadata (AVFMT_EVENT_FLAG_METADATA_UPDATED, FFmpeg n9.0.2
    // libavformat/avformat.h:1689-1695)
    AutoMutex guard(_lock);
#endif

    // the metadata of the format (WriteFFmpeg writes it there): its keys are not case sensitive (av_dict_get()
    // without AV_DICT_MATCH_CASE), e.g. Matroska tags are upper case
    const AVDictionaryEntry* t = (_context && _context->metadata) ? av_dict_get(_context->metadata, kMetaKeyColorspace, nullptr, 0) : nullptr;

    return (t && t->value) ? std::string(t->value) : std::string();
}

// The timecode of the first frame of the file (#206): the "timecode" metadata of the first video stream (the one the
// other streams match, see CheckStreamPropertiesMatch()), else of the format. The MOV demuxer gives the timecode of a
// tmcd track to the video streams that reference it (mov_parse_tmcd_streams(), FFmpeg n9.0.2 libavformat/mov.c:
// 11040-11092), and to the format only for a tmcd track that no stream references (export_orphan_timecode(),
// mov.c:10433-10446); MXF and DV give it to the format (mxfdec.c:2733 and 2750, dv.c:567), MXF also to the stream
// (mxfdec.c:2481), and Matroska keeps it as a TIMECODE tag of the format (the keys of av_dict_get() are not case
// sensitive without AV_DICT_MATCH_CASE). The string is given as the file has it (e.g. "01:00:00:00", or "00:59:59;28"
// in drop-frame), as ffprobe shows it. The timecode of each frame is computed from it by getFrameInfo().
std::string
FFmpegFile::getTimecode() const
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_lock); // (see getColorspaceMetadata())
#endif
    return timecodeLocked();
}

std::string
FFmpegFile::timecodeLocked() const
{
    const Stream* stream = getStream(0);
    const AVDictionaryEntry* t = (stream && stream->_avstream->metadata) ? av_dict_get(stream->_avstream->metadata, "timecode", nullptr, 0) : nullptr;
    if (!t && _context && _context->metadata) {
        t = av_dict_get(_context->metadata, "timecode", nullptr, 0);
    }

    return (t && t->value) ? std::string(t->value) : std::string();
}

// File Info and Frame Info (issue #520): the properties that ffprobe shows (FFmpeg n9.0.2 fftools/ffprobe.c:
// show_format(), 2461-2490; show_stream(), 1867-2090; show_frame(), 1509-1594, and its side data, 1453-1468), with the
// names that libavutil and libavcodec give them, so that they read the same; no name of a format or codec is tested.

// A time in AV_TIME_BASE units, as hh:mm:ss.mmm (as ffprobe's -sexagesimal), or "unknown"
static string
FormatTime(int64_t t)
{
    if (t == int64_t(AV_NOPTS_VALUE)) {
        return "unknown";
    }
    const char* sign = (t < 0) ? "-" : "";
    const int64_t ms = av_rescale(std::abs(t), 1000, AV_TIME_BASE);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s%02lld:%02lld:%02lld.%03lld", sign, (long long)(ms / 3600000), (long long)(ms / 60000 % 60),
                  (long long)(ms / 1000 % 60), (long long)(ms % 1000));

    return buf;
}

// A rational as "num/den (x.xxx)", or "unknown" if it is not positive
static string
FormatRate(AVRational r)
{
    if ((r.num <= 0) || (r.den <= 0)) {
        return "unknown";
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%d/%d (%.3f)", r.num, r.den, av_q2d(r));

    return buf;
}

// A name from libavutil, or "unknown" (e.g. av_color_space_name() of an invalid value)
static const char*
NameOrUnknown(const char* name)
{
    return name ? name : "unknown";
}

// The field order, with ffprobe's names (fftools/ffprobe.c:1976-1987): there is no libavutil function for it
static const char*
FieldOrderName(AVFieldOrder order)
{
    switch (order) {
    case AV_FIELD_PROGRESSIVE:
        return "progressive";
    case AV_FIELD_TT:
        return "tt (top field first, top coded first)";
    case AV_FIELD_BB:
        return "bb (bottom field first, bottom coded first)";
    case AV_FIELD_TB:
        return "tb (top field first, bottom coded first)";
    case AV_FIELD_BT:
        return "bt (bottom field first, top coded first)";
    case AV_FIELD_UNKNOWN:
        break;
    }

    return "unknown";
}

// The names of film grain models (a bit per model, see FrameFilmGrainModels()), e.g. "AV1", "AV1 and H.274"
// (AVFilmGrainParamsType, libavutil/film_grain_params.h: there is no libavutil function for their names)
static string
FilmGrainNames(unsigned models)
{
    string names;
    for (const auto& m : { std::make_pair(AV_FILM_GRAIN_PARAMS_AV1, "AV1"), std::make_pair(AV_FILM_GRAIN_PARAMS_H274, "H.274") }) {
        if (models & (1u << unsigned(m.first))) {
            names += (names.empty() ? "" : " and ") + string(m.second);
        }
    }

    return names.empty() ? string("unknown") : names;
}

// The entries of a metadata dictionary, one per line, after the indentation (nothing if none)
static void
AppendMetadata(std::ostringstream& os,
               const AVDictionary* metadata,
               const char* indent)
{
    const AVDictionaryEntry* t = nullptr;
    while ((t = av_dict_iterate(metadata, t))) {
        os << indent << t->key << ": " << (t->value ? t->value : "") << '\n';
    }
}

std::string
FFmpegFile::getFileInfo(const FilmGrainScan* scan) const
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_lock); // (see getColorspaceMetadata())
#endif
    std::ostringstream os;
    os << "File: " << _filename << '\n';
    if (!_context) {
        os << "Not opened: " << _errorMsg << '\n';
        return os.str();
    }
    const AVInputFormat* iformat = _context->iformat;
    os << "Container: " << NameOrUnknown(iformat->long_name) << " (" << iformat->name << ")\n";
    // (how libavformat found the duration: AVFormatContext::duration_estimation_method, libavformat/avformat.h)
    const char* durationFrom = "";
    switch (_context->duration_estimation_method) {
    case AVFMT_DURATION_FROM_PTS:
        durationFrom = " (from the timestamps)";
        break;
    case AVFMT_DURATION_FROM_STREAM:
        durationFrom = " (from a stream)";
        break;
    case AVFMT_DURATION_FROM_BITRATE:
        durationFrom = " (estimated from the bit rate)";
        break;
    }
    os << "Duration: " << FormatTime(_context->duration) << durationFrom << ", start: " << FormatTime(_context->start_time);
    if (_context->bit_rate > 0) {
        os << ", bit rate: " << (_context->bit_rate / 1000) << " kb/s";
    }
    os << '\n';
    for (unsigned i = 0; i < _context->nb_streams; ++i) {
        const AVStream* st = _context->streams[i];
        const AVCodecParameters* par = st->codecpar;
        const AVCodecDescriptor* desc = avcodec_descriptor_get(par->codec_id);
        os << "Stream #" << i << ": " << NameOrUnknown(av_get_media_type_string(par->codec_type)) << ", "
           << NameOrUnknown(desc ? desc->long_name : nullptr) << " (" << avcodec_get_name(par->codec_id) << ')';
        const char* profile = avcodec_profile_name(par->codec_id, par->profile);
        if (profile) {
            os << ", profile " << profile;
        }
        for (size_t v = 0; v < _streams.size(); ++v) {
            if (_streams[v]->_idx == int(i)) {
                os << ", read as view " << (v + 1);
            }
        }
        os << '\n';
        if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
            os << "    " << par->width << 'x' << par->height << ", pixel format "
               << NameOrUnknown(av_get_pix_fmt_name(AVPixelFormat(par->format)));
            if ((par->sample_aspect_ratio.num > 0) && (par->sample_aspect_ratio.den > 0)) {
                os << ", SAR " << par->sample_aspect_ratio.num << ':' << par->sample_aspect_ratio.den;
            }
            os << '\n';
            os << "    colour: range " << NameOrUnknown(av_color_range_name(par->color_range)) << ", matrix "
               << NameOrUnknown(av_color_space_name(par->color_space)) << ", primaries "
               << NameOrUnknown(av_color_primaries_name(par->color_primaries)) << ", transfer "
               << NameOrUnknown(av_color_transfer_name(par->color_trc)) << ", chroma location "
               << NameOrUnknown(av_chroma_location_name(par->chroma_location)) << '\n';
            os << "    field order: " << FieldOrderName(par->field_order) << '\n';
            os << "    frame rate: " << FormatRate(st->r_frame_rate) << " (r_frame_rate), average " << FormatRate(st->avg_frame_rate) << '\n';
        }
        os << "    time base: " << st->time_base.num << '/' << st->time_base.den << ", start: "
           << FormatTime((st->start_time == int64_t(AV_NOPTS_VALUE)) ? st->start_time : av_rescale_q(st->start_time, st->time_base, AV_TIME_BASE_Q))
           << ", duration: "
           << FormatTime((st->duration == int64_t(AV_NOPTS_VALUE)) ? st->duration : av_rescale_q(st->duration, st->time_base, AV_TIME_BASE_Q))
           << '\n';
        if (st->metadata) {
            os << "    metadata:\n";
            AppendMetadata(os, st->metadata, "        ");
        }
    }
    if (const Stream* stream = getStream(0)) {
        os << "Frames: " << stream->_frames << ", at " << FormatRate(AVRational { stream->_fpsNum, stream->_fpsDen }) << " fps\n";
    }
    const string timecode = timecodeLocked();
    os << "Start Timecode: " << (timecode.empty() ? string("none") : timecode) << '\n';
    // From the scan of the frames (ReadFFmpeg's Probe Film Grain button), or of the first frame, and from the frames
    // decoded without applying the film grain (frames as decode() numbers them, see scanFilmGrain())
    os << "Film grain" << ((_streams.size() > 1) ? " (first view)" : "") << ": ";
    bool grain = false;
    if (!scan || scan->firstFrameOnly) {
        os << "first frame: ";
        if (!scan || (scan->frames == 0)) {
            os << "unknown";
        } else if (scan->withGrain) {
            os << FilmGrainNames(scan->models) << " grain";
            grain = true;
        } else {
            os << "none";
        }
        if (_decodedGrain) {
            os << ", decoded frames: " << FilmGrainNames(_decodedGrain) << " grain";
            grain = true;
        }
        if (!grain) {
            os << " (press Probe Film Grain to scan the stream)";
        }
    } else {
        const bool partial = scan->cancelled || scan->failed;
        grain = (scan->withGrain > 0);
        if (!grain) {
            os << "none";
            if (!partial) {
                os << " in " << scan->streamFrames << " frames";
            }
        } else {
            os << FilmGrainNames(scan->models) << " on ";
            if (scan->first == scan->last) {
                os << "frame " << scan->first;
            } else if (scan->withGrain == scan->last - scan->first + 1) {
                os << "frames " << scan->first << '-' << scan->last;
            } else { // (also when frames of a variable frame rate fall on the same frame number)
                os << scan->withGrain << " decoded frames from " << scan->first << " to " << scan->last;
            }
            if (!partial) {
                os << " of " << scan->streamFrames;
            }
        }
        if (partial) {
            os << (scan->cancelled ? " (probe cancelled " : " (probe stopped by a read error ");
            if (scan->frames == 0) {
                os << "before the first frame";
            } else {
                os << "at frame " << scan->lastFrame << " of " << scan->streamFrames;
            }
            os << ')';
        }
    }
    if (grain) {
        // (with the switch on, the grain comes from scan: _decodedGrain is set only with the switch off)
        if (!_applyFilmGrain || !scan) {
            os << " (not applied)";
        } else if (scan->synthesized && !scan->notSynthesized) {
            os << " (applied)";
        } else if (scan->synthesized) {
            os << " (applied where FFmpeg synthesizes it)";
        } else {
            os << " (not applied: the decoder leaves these frames unchanged)";
        }
    }
    os << '\n';
    if (_context->metadata) {
        os << "Metadata:\n";
        AppendMetadata(os, _context->metadata, "    ");
    }

    return os.str();
}

std::string
FFmpegFile::getFrameInfo(int streamIndex,
                         int frame,
                         bool loadNearest)
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_lock);
#endif
    std::ostringstream os;
    const Stream* stream = getStream(streamIndex);
    if (!stream) {
        os << "No video stream" << (_errorMsg.empty() ? string() : ": " + _errorMsg) << '\n';
        return os.str();
    }
    os << "Frame " << frame << " (stream #" << stream->_idx << ")\n";
    // Decoded as decode() does (the frame displayed at that time is the held frame, see demuxAndDecode())
    std::vector<unsigned char> buffer(getDecodeBufferSize(streamIndex));
    string error;
    bool decoded = false;
    try {
        decoded = !buffer.empty() && decodeLocked(streamIndex, frame, loadNearest, buffer.data(), &error);
    } catch (const MissingFrameException& e) {
        error = e.what();
    }
    if (!decoded || !Stream::hasFrame(stream->_avHeldFrame)) {
        os << "Cannot decode it: " << (error.empty() ? string("unknown error") : error) << '\n';
        return os.str();
    }
    const AVFrame* f = stream->_avHeldFrame;
    const int fileFrame = stream->ptsToFrame(f->pts); // 0-based, from the first frame of the stream
    os << "Displayed frame: " << (fileFrame + 1) << " of the file";
    if (fileFrame + 1 != frame) {
        os << " (no frame at frame " << frame << ": a timestamp gap, or the nearest frame)";
    }
    os << '\n';

    // The timecode of the frame from the Start Timecode, at the frame rate of the stream
    // (av_timecode_init_from_string() takes drop-frame from the ';' or '.' separator, and refuses it at a rate that is
    // not a multiple of 30000/1001, libavutil/timecode.c:172-187 and 241-254 in FFmpeg n9.0.2; the rate of a tmcd track
    // may differ from the video's).
    const string start = timecodeLocked();
    os << "Timecode: ";
    if (start.empty()) {
        os << "none (no Start Timecode)\n";
    } else {
        AVTimecode tc;
        char buf[AV_TIMECODE_STR_SIZE];
        if (av_timecode_init_from_string(&tc, AVRational { stream->_fpsNum, stream->_fpsDen }, start.c_str(), nullptr) < 0) {
            os << "cannot be computed from the Start Timecode " << start << " at " << FormatRate(AVRational { stream->_fpsNum, stream->_fpsDen }) << " fps\n";
        } else {
            os << av_timecode_make_string(&tc, buf, fileFrame) << ((tc.flags & AV_TIMECODE_FLAG_DROPFRAME) ? " (drop-frame)" : "")
               << ", from the Start Timecode " << start << '\n';
        }
    }
    // Per-frame timecodes, as ffprobe shows them (fftools/ffprobe.c:1453-1468)
    if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_S12M_TIMECODE)) {
        if (sd->size == 16) {
            uint32_t tc[4];
            std::memcpy(tc, sd->data, sizeof(tc));
            const uint32_t m = (std::min)(tc[0], uint32_t(3));
            os << "SMPTE 12M timecode (side data):";
            for (uint32_t j = 1; j <= m; ++j) {
                char buf[AV_TIMECODE_STR_SIZE];
                os << ' ' << av_timecode_make_smpte_tc_string2(buf, stream->_avstream->avg_frame_rate, tc[j], 0, 0);
            }
            os << '\n';
        }
    }
    if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_GOP_TIMECODE)) {
        if (sd->size >= 8) {
            int64_t gop;
            std::memcpy(&gop, sd->data, sizeof(gop));
            char buf[AV_TIMECODE_STR_SIZE];
            os << "GOP timecode (side data): " << av_timecode_make_mpeg_tc_string(buf, uint32_t(gop)) << '\n';
        }
    }
    const char pictType = av_get_picture_type_char(f->pict_type);
    os << "Picture type: " << ((pictType == '?') ? string("unknown") : string(1, pictType)) << ", keyframe: "
       << ((f->flags & AV_FRAME_FLAG_KEY) ? "yes" : "no") << ", interlaced: " << ((f->flags & AV_FRAME_FLAG_INTERLACED) ? "yes" : "no");
    if (f->flags & AV_FRAME_FLAG_INTERLACED) {
        os << ", " << ((f->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) ? "top" : "bottom") << " field first";
    }
    if (f->repeat_pict) {
        os << ", repeat_pict " << f->repeat_pict;
    }
    os << '\n';
    auto ts = [](int64_t t) -> string { return (t == int64_t(AV_NOPTS_VALUE)) ? string("none") : std::to_string(t); };
    os << "PTS: " << ts(f->pts) << " (as placed by the reader), DTS of its packet: " << ts(f->pkt_dts) << ", time base "
       << stream->_avstream->time_base.num << '/' << stream->_avstream->time_base.den << '\n';
    // FF_DECODE_ERROR_* (libavutil/frame.h:748-757) and the frame flags
    os << "Decode flags:";
    const int e = f->decode_error_flags;
    if (!e && !(f->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD))) {
        os << " none";
    }
    if (e & FF_DECODE_ERROR_INVALID_BITSTREAM) {
        os << " invalid-bitstream";
    }
    if (e & FF_DECODE_ERROR_MISSING_REFERENCE) {
        os << " missing-reference";
    }
    if (e & FF_DECODE_ERROR_CONCEALMENT_ACTIVE) {
        os << " concealment-active";
    }
    if (e & FF_DECODE_ERROR_DECODE_SLICES) {
        os << " decode-slices";
    }
    if (f->flags & AV_FRAME_FLAG_CORRUPT) {
        os << " corrupt";
    }
    if (f->flags & AV_FRAME_FLAG_DISCARD) {
        os << " discard";
    }
    os << '\n';

    return os.str();
}

const char*
FFmpegFile::getColorspace() const
{
#ifdef OFX_IO_MT_FFMPEG
    // decode() may open the decoder again (flushDecoder()), which replaces the codec context
    AutoMutex guard(_lock);
#endif

    // The preferred colorspace is figured out from a number of sources - initially we look for a number of different
    // metadata sources that may be present in the file. If these fail we then fall back to the transfer characteristic
    // the stream is tagged with (e.g. from the MOV colr atom or the ProRes frame header), then to using the codec's
    // underlying storage mechanism - if RGB we default to gamma 1.8, if YCbCr we default to gamma 2.2 (note prores
    // special case). (Only tests/ffmpeg_read_test reports it: ReadFFmpeg guesses the colorspace from the OCIO config
    // and getColorspaceMetadata().)

    // First look for the meta keys that (recent) Nukes would've written, or special cases in Arri meta.
    // Doubles up searching for lower case keys as the ffmpeg searches are case sensitive, and the keys
    // have been seen to be lower cased (particularly in old Arri movs).
    if (_context && _context->metadata) {
        AVDictionaryEntry* t;

        t = av_dict_get(_context->metadata, "uk.co.thefoundry.Colorspace", nullptr, AV_DICT_IGNORE_SUFFIX);
        if (!t) {
            t = av_dict_get(_context->metadata, "uk.co.thefoundry.colorspace", nullptr, AV_DICT_IGNORE_SUFFIX);
        }
        if (t) {
            return t->value;
        }

        t = av_dict_get(_context->metadata, "com.arri.camera.ColorGammaSxS", nullptr, AV_DICT_IGNORE_SUFFIX);
        if (!t) {
            t = av_dict_get(_context->metadata, "com.arri.camera.colorgammasxs", nullptr, AV_DICT_IGNORE_SUFFIX);
        }
        if (t && !strncasecmp(t->value, "LOG-C", 5)) {
            return "AlexaV3LogC";
        }
        if (t && !strncasecmp(t->value, "REC-709", 7)) {
            return "rec709";
        }
    }

    // the streams match (see CheckStreamPropertiesMatch()): the first one tells
    const Stream* stream = getStream(0);
    // The transfer characteristic the stream is tagged with: the one of the stream (AVCodecParameters, from the
    // container or the frames that avformat_find_stream_info() decoded), not of the codec context, which a decoder may
    // update from each frame (e.g. the ProRes frame header, libavcodec/proresdec.c:282-284 in FFmpeg n9.0.2), so that
    // the answer does not depend on the frames decoded so far. When the MOV colour atom and the ProRes frame header
    // disagree, FFmpeg n8.0.1 reports the header and n9.0.2 the container (libavformat/demux.c:3060-3061 in n8.0.1,
    // 2584-2597 in n9.0.2).
    if (stream && stream->_avstream->codecpar) {
        const AVColorTransferCharacteristic trc = stream->_avstream->codecpar->color_trc;
        if ((trc == AVCOL_TRC_BT709) || (trc == AVCOL_TRC_SMPTE240M)) {
            return "rec709";
        } else if (trc == AVCOL_TRC_GAMMA22) {
            return "Gamma2.2";
        } else if (trc == AVCOL_TRC_SMPTE170M) {
            return "rec601";
        } else if (trc == AVCOL_TRC_SMPTE2084) {
            return "st2084";
        } else if (trc == AVCOL_TRC_IEC61966_2_1) {
            return "sRGB";
        } else if (trc == AVCOL_TRC_LINEAR) {
            return "linear";
        }
    }
    // Untagged ProRes (#341: only a fallback, a tagged file follows its tag, above): for compatibility with QuickTime,
    // Gamma 2.2 for 4:2:2 material and Gamma 1.8 for 4444. The codec and its 4444 tags are named because this is a
    // convention of QuickTime, which no property of the stream gives.
    if (stream && stream->_codecContext && (stream->_codecContext->codec_id == AV_CODEC_ID_PRORES)) {
        const unsigned tag = stream->_codecContext->codec_tag;
        return ((tag == MKTAG('a', 'p', '4', 'h')) || (tag == MKTAG('a', 'p', '4', 'x'))) ? "Gamma1.8" : "Gamma2.2";
    }
    // (Stream::isYUV(): the lock is taken above)
    return (stream && stream->isYUV()) ? "Gamma2.2" : "Gamma1.8";
} // FFmpegFile::getColorspace

void
FFmpegFile::setError(const char* msg,
                     const char* prefix)
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_invalidStateLock);
#endif
    if (prefix) {
        _errorMsg = prefix;
        _errorMsg += msg;
#if TRACE_DECODE_PROCESS
        std::cout << "!!ERROR: " << prefix << msg << std::endl;
#endif
    } else {
        _errorMsg = msg;
#if TRACE_DECODE_PROCESS
        std::cout << "!!ERROR: " << msg << std::endl;
#endif
    }
    _invalidState = true;
}

// Clear the decode error (the error message of the last frame), unless the file is invalid
void
FFmpegFile::clearDecodeError()
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_invalidStateLock);
#endif
    if (!_invalidState) {
        _errorMsg.clear();
    }
}

// A decode error: the error message of a frame, which does not make the file invalid (other frames may decode)
void
FFmpegFile::setDecodeError(const char* msg,
                           const char* prefix)
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_invalidStateLock);
#endif
    if (_invalidState) {
        return; // keep the error that made the file invalid
    }
    _errorMsg = prefix ? (string(prefix) + msg) : string(msg);
#if TRACE_DECODE_PROCESS
    std::cout << "!!DECODE ERROR: " << _errorMsg << std::endl;
#endif
}

void
FFmpegFile::setDecodeError(const int error,
                           const char* prefix)
{
    char errorBuf[1024];

    av_strerror(error, errorBuf, sizeof(errorBuf));
    setDecodeError(errorBuf, prefix);
}

string
FFmpegFile::getError() const
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_lock);
#endif

    return _errorMsg;
}

string
FFmpegFile::getWarning() const
{
    return _warning;
}

// return true if the reader can't decode the frame
bool
FFmpegFile::isInvalid() const
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_invalidStateLock);
#endif

    return _invalidState;
}

// Whether the codec only has keyframes: its descriptor has AV_CODEC_PROP_INTRA_ONLY ("Codec uses only intra
// compression", libavcodec/codec_desc.h:68-72 in FFmpeg 8.0 and 9.0), e.g. ProRes, DNxHD, MJPEG, DPX, TIFF, Targa,
// rawvideo, v210, r210, r10k, HuffYUV, FFVHuff, JPEG-LS, JPEG 2000, Hap, EXR (libavcodec/codec_desc.c), or it is PNG.
// PNG is the one codec named here, because no generic property tells: its descriptor has no AV_CODEC_PROP_INTRA_ONLY
// (only AV_CODEC_PROP_LOSSLESS, codec_desc.c:470-475 in FFmpeg n9.0.2; animated PNG is AV_CODEC_ID_APNG),
// but each PNG packet is a complete image. The other codecs that this list named (ProRes, DNxHD, MJPEG, MJPEG-B, DPX,
// Targa, TIFF) have the property (codec_desc.c:90, 99, 707, 729, 752, 957 and 1090 in n9.0.2) (#341).
// AVCodecContext::gop_size does not tell: it is "unused" for decoding (libavcodec/avcodec.h:1016-1021 in FFmpeg 9.0,
// 1000-1005 in 8.0), and avcodec_alloc_context3() sets it to 12, its default (the "g" option,
// libavcodec/options_table.h:96 in 9.0, 95 in 8.0, set for video decoders too by init_context_defaults(),
// libavcodec/options.c:90-110 in 8.0 and 9.0), so the former gop_size == 0 test was never true when decoding.
// Not CineForm (AV_CODEC_ID_CFHD), whose descriptor has no AV_CODEC_PROP_INTRA_ONLY (codec_desc.c:1530 in 9.0): it may
// have inter frames.
static bool
IsIntraOnly(const AVCodecContext* ctx)
{
    if (ctx->codec_id == AV_CODEC_ID_PNG) {
        return true;
    }
    const AVCodecDescriptor* desc = avcodec_descriptor_get(ctx->codec_id);

    return desc && (desc->props & AV_CODEC_PROP_INTRA_ONLY);
}

// A forward request more than one frame after the held frame (e.g. every other frame, a retime, or a render
// that skips frames) is decoded from the current position of the decoder, without a seek, when that is cheaper:
// demuxAndDecode() skips the frames before the requested one without converting them, whereas a seek restarts
// at a keyframe at or before the requested frame (with an index), or wherever the binary search of the demuxer
// lands (MPEG-TS, MPEG-PS, ASF without an index, seek.c:290 in FFmpeg 9.0.2), and decodes from there. FFmpeg has
// no model for this: ffplay seeks on every user seek, and the ffmpeg CLI never seeks after -ss.
// The forward distance is always bounded by Stream::forwardWindow(): the largest keyframe interval seen (in
// packets, so that a timestamp jump does not make it longer; with field-coded video, a packet per field doubles
// it), at least 1 s and at most 10 s. This bounds the cost of decoding forward when a keyframe comes between
// unseen (e.g. in an index with holes: ASF and RealMedia add the packets found by their binary search,
// asf_read_pts(), asfdec_f.c:1486 in FFmpeg 9.0.2, and rmdec.c:1148). Then:
// - With an index that covers the requested frame (its last entry is at or after it, and the format has no
//   timestamp discontinuities, Stream::_indexReliable; e.g. MOV/MP4, AVI, Matroska with cues), the keyframe that
//   a seek would restart at is the last entry at or before the requested frame (av_index_search_timestamp() with
//   AVSEEK_FLAG_BACKWARD, libavformat/seek.c:245 in FFmpeg 9.0.2 and 8.0). Decode forward if it was already read
//   (its timestamp is at most the largest PTS read, Stream::_maxReadTs). The index is on the DTS (MOV/MP4:
//   pkt->dts = sample->timestamp, mov.c:11679 in FFmpeg 9.0.2, and mov_seek_stream() searches it with the PTS
//   minus the decoding delay, mov.c:12008-12010; the generic index, demux.c:1504 and 1672) or on the PTS
//   (Matroska: the cues and the block timestamps, matroskadec.c:2023 and 4331, pkt->pts = timecode,
//   matroskadec.c:3986). Searching with the PTS of the requested frame finds the keyframe of the seek or a later
//   one, as the DTS is at most the PTS.
//   - With an index on the DTS, the keyframe found may be displayed after the requested frame: a frame decoded
//     before it (or, with open GOPs, e.g. an HEVC CRA, a leading picture, decoded after it but displayed before
//     it). Decode forward if the PTS of the keyframe is after the requested frame. With an index on the DTS, its
//     PTS is at least its DTS plus the decoding delay of the stream: with a constant frame rate, the frames
//     decoded before a keyframe are displayed before it. The delay is _startPTS - _startDTS, at most
//     has_b_frames frame durations (an edit-list pre-roll may make _startPTS - _startDTS larger: this would
//     only cost time, never a wrong frame). With an index on the PTS (Matroska), the keyframe's PTS is its
//     timestamp, and the delay only makes this decode forward a little more often, within the window.
//     The bound does not see the leading pictures: a leading picture whose CRA is not read yet seeks (mov.c then
//     only goes back to the previous keyframe for HEVC with an sgpd sync sample group, mov.c:4718-4742 and
//     can_seek_to_key_sample(), mov.c:11973, which FFmpeg's mov muxer does not write; H.264 open GOPs are never
//     handled there: decode() then decodes from the keyframe before, see earlierRestartTs()).
//   At worst (e.g. a keyframe whose DTS is just below the largest PTS read, not read yet), decoding forward reads a
//   few packets that a seek would not; the decoded frame is the same either way.
// - Without such an index (MPEG-TS and MPEG-PS, which have AVFMT_TS_DISCONT, mpegts.c:3880 and mpeg.c:707 in
//   FFmpeg 9.0.2, and whose index holds any packet with a DTS, mpegts.c:3805 and mpeg.c:472; Matroska without
//   cues, raw streams, whose index only grows as packets are read), where seeks are the expensive part (they
//   search the file), decode forward within the window.
// Not for intra-only codecs (each frame is decoded from its own packet, and a seek is cheap), nor after damage
// (Stream::_tainted: a seek restarts the decoder cleanly).
bool
FFmpegFile::Stream::decodeForwardIsCheaper(int frame,
                                           int held) const
{
    assert(frame > held + 1);
    if (_tainted || decodesAsIntraOnly()) {
        return false;
    }
    if (_maxReadTs == int64_t(AV_NOPTS_VALUE)) {
        return false; // the position of the demuxer is unknown
    }
    const int window = forwardWindow();
    if (frame - held > window) {
        return false;
    }
    const int64_t targetTs = frameToPts(frame);
    const int entries = avformat_index_get_entries_count(_avstream);
    if (!_indexReliable || (entries <= 0) || (avformat_index_get_entry(_avstream, entries - 1)->timestamp < targetTs)) {
        return true; // no index to trust: within the window
    }
    const AVIndexEntry* keyframe = indexKeyframeAtOrBefore(targetTs);
    if (!keyframe) {
        return true; // no keyframe before the requested frame: a seek would start from the first one
    }
    if (keyframe->timestamp <= _maxReadTs) {
        return true; // already read
    }
    const int64_t maxDelay = int64_t((std::max)({ 0, _codecContext->has_b_frames, _avstream->codecpar->video_delay })) * frameTicks();
    const int64_t decodingDelay = (std::min)((std::max)(int64_t(0), _startPTS - _startDTS), maxDelay);

    return keyframe->timestamp + decodingDelay > targetTs; // an open-GOP keyframe displayed after the requested frame
}

// The keyframe of the index at or before the timestamp, as a backward seek searches it (av_index_search_timestamp(),
// libavformat/seek.c:132-172 in FFmpeg 9.0.2; mov_seek_stream() calls it on the DTS, mov.c:12000-12016), or nullptr.
const AVIndexEntry*
FFmpegFile::Stream::indexKeyframeAtOrBefore(int64_t ts) const
{
    const int i = av_index_search_timestamp(_avstream, ts, AVSEEK_FLAG_BACKWARD);
    return (i >= 0) ? avformat_index_get_entry(_avstream, i) : nullptr;
}

// The timestamp from which decode() decodes again, at its retry-th retry, when a backward seek to the 0-based frame
// landed after it, or not on a restart point (Stream::_seekLanding, see checkSeekFrame()), or AV_NOPTS_VALUE if
// there is none (decode() then decodes from the start of the file).
// With an index to trust (Stream::_indexReliable), the keyframe of the index before the one that the seek finds.
// mov_seek_stream() does the same for an open-GOP HEVC key sample marked in an sgpd box (mov.c:12017-12035), but
// FFmpeg's mov muxer only writes sgpd boxes for audio roll groups (movenc.c:3305-3330), and H.264 has none.
// A seek to the timestamp of this keyframe lands on it: mov_seek_stream() first subtracts min_corrected_pts +
// dts_shift (mov.c:12009, 0 in the usual files). A positive offset makes the seek land earlier, which only decodes
// more frames; a negative one may make it land on the same keyframe again, and decode() then decodes from the start of
// the file.
// One keyframe back is enough for HEVC: the reference picture set of a CRA picture cannot hold a picture that precedes
// the previous IRAP picture in decoding or output order (H.265 section 8.3.2), so its leading pictures only reference
// pictures decoded from the previous IRAP picture on. For H.264, this depends on the encoder: the standard allows
// leading B-frames to reference pictures two GOPs back, for which FFmpeg would substitute its default reference without
// flagging the frame (libavcodec/h264_refs.c:392-407); x264 does not do this.
// Only at the first retry (retry 1): a later retry would decode from the start of the file (AV_NOPTS_VALUE).
// Without an index to trust (e.g. in MPEG-TS and MPEG-PS, whose index entries are the points of the timestamp
// searches, flagged as keyframes, mpegts.c:3805 and mpeg.c:472 in FFmpeg 9.0.2, and whose seeks search the file, so
// that a seek to one of them does not land one GOP earlier), the timestamp 2^retry forward windows before the frame
// (Stream::forwardWindow(): the largest keyframe interval seen, at least 1 s and at most 10 s), or AV_NOPTS_VALUE if
// that is at or before the first frame. A backward seek there (a binary search on the timestamps,
// ff_seek_frame_binary(), libavformat/seek.c:290-358) lands at or before it, and the decoder starts at the next
// keyframe, which is then at or before the requested frame, also if the requested frame is a leading picture of the
// keyframe after it: decoding from there gives it, instead of decoding from the start of the file (issue #334). The
// second window covers the decoding delay (the keyframe interval is counted in decoding order) and a seek that lands
// a little after the timestamp. The window doubles at each retry (4, 8, ... windows), for a keyframe interval that
// the stream does not tell: e.g. in a MOV without a sync-sample table, every packet has the keyframe flag
// (libavformat/mov.c:4947 in FFmpeg 9.0.2), so that the interval seen is one packet, and each seek lands on any
// sample (see demuxAndDecode()); a GOP longer than 2 windows then takes more than one retry, rather than decoding from
// the start of the file for each backward request (issue #440).
int64_t
FFmpegFile::Stream::earlierRestartTs(int frame, int retry, bool twoKeyframesBack) const
{
    if (!_indexReliable) {
        const int64_t from = int64_t(frame) - (int64_t(forwardWindow()) << (std::min)(retry, 30));
        return (from > firstFrame()) ? frameToPts(int(from)) : int64_t(AV_NOPTS_VALUE);
    }
    if (retry > 1) {
        return AV_NOPTS_VALUE;
    }
    const AVIndexEntry* keyframe = indexKeyframeAtOrBefore(frameToPts(frame));
    if (!keyframe || (keyframe->timestamp == int64_t(AV_NOPTS_VALUE))) {
        return AV_NOPTS_VALUE;
    }
    const AVIndexEntry* before = indexKeyframeAtOrBefore(keyframe->timestamp - 1);
    // Two keyframes back after a seek whose keyframe frame the decoder held back (see checkSeekFrame()), or the
    // first one. This assumes that a gradual refresh ends before the next keyframe (an H.264 recovery_frame_cnt less
    // than the keyframe interval, as libx264 writes): decoding from the keyframe before the one that the seek found
    // then decodes the whole refresh of that keyframe with its real references.
    if (before && twoKeyframesBack) {
        const AVIndexEntry* earlier = indexKeyframeAtOrBefore(before->timestamp - 1);
        if (earlier) {
            before = earlier;
        }
    }
    return before ? before->timestamp : int64_t(AV_NOPTS_VALUE);
}

// In a MOV without a sync-sample table, every sample is a keyframe (libavformat/mov.c:4947 in FFmpeg 9.0.2), and so is
// every entry of the index: seeks land on any sample. In a stream that is not decoded as intra-only, that index tells
// nothing about the restart points (decode() then does not trust it, Stream::_indexReliable). The frames are
// compared, not the timestamps (e.g. 29.97 fps in a time base of 1/600: the samples are 20 or 21 ticks apart).
bool
FFmpegFile::Stream::indexKeyframesEveryFrame(int64_t ts) const
{
    const AVIndexEntry* keyframe = indexKeyframeAtOrBefore(ts);
    if (!keyframe || (keyframe->timestamp == int64_t(AV_NOPTS_VALUE))) {
        return false;
    }
    const AVIndexEntry* before = indexKeyframeAtOrBefore(keyframe->timestamp - 1);
    return before && (ptsToFrame(keyframe->timestamp) - ptsToFrame(before->timestamp) <= 1);
}

// decode a single frame into the buffer thread safe
bool
FFmpegFile::decode(const ImageEffect* /*plugin*/,
                   int streamIndex,
                   int frame,
                   bool loadNearest,
                   unsigned char* buffer,
                   string* errorMsg)
{
#ifdef OFX_IO_MT_FFMPEG
    AutoMutex guard(_lock);
#endif

    return decodeLocked(streamIndex, frame, loadNearest, buffer, errorMsg);
}

bool
FFmpegFile::decodeLocked(int streamIndex,
                         int frame,
                         bool loadNearest,
                         unsigned char* buffer,
                         string* errorMsg)
{
    // chosen under _lock, and passed to the functions that decode it (#291)
    Stream* stream = getStream(streamIndex);
    if (!stream) {
        if (errorMsg) {
            *errorMsg = _errorMsg.empty() ? string("FFmpeg Reader: no video stream") : _errorMsg;
        }
        return false;
    }

    // The error message of the previous frame, if any (unless the file is invalid)
    clearDecodeError();
    // Fail with _errorMsg (set by the caller)
    auto failWithError = [this, errorMsg]() -> bool {
        if (errorMsg) {
            *errorMsg = _errorMsg;
        }
        return false;
    };

    // Translate from the 1-based frames expected to 0-based frame offsets for use in the rest of this code.
    frame = frame - 1;

    // Check if the requested frame index is in range (AVStream::start_time is unknown in elementary streams)
    const int firstFrame = stream->firstFrame();
    if (frame < firstFrame) {
        if (loadNearest) {
            frame = firstFrame;
        } else {
            throw MissingFrameException();
        }
    } else if (frame >= stream->_frames) {
        if (loadNearest) {
            frame = (int)stream->_frames - 1;
        } else {
            throw MissingFrameException();
        }
    }

#if TRACE_DECODE_PROCESS
    std::cout << "FFmpeg Reader=" << this << "::decode(): frame=" << frame << /*", _viewIndex = " << _viewIndex <<*/ ", stream->_idx=" << stream->_idx << std::endl;
#endif

    bool hasPicture = false;
    AVFrame* avFrameOut = stream->_avFrame;

    // Each frame is decoded from its own packet: an intra-only codec, or a stream of keyframes after damage (see
    // Stream::decodesAsIntraOnly()).
    const bool decodeAsIntraOnly = stream->decodesAsIntraOnly();

    // The decoder outputs frames in presentation order (libavcodec decoders reorder frames
    // internally, e.g. B-frames in H.264, HEVC and MPEG-4), each with its timestamp: the frame
    // displayed at the requested time is decided from the decoded frames (see demuxAndDecode()).
    // The next frame out of the decoder is not always the next frame index: there may be a
    // timestamp gap in a variable frame rate movie.

    // Only seek and reset for non-sequential frames as this can be very costly: the frame may be
    // the one held since the previous request (e.g. in a timestamp gap of a variable frame rate
    // movie), or the next one out of the decoder.
    // The demuxer is shared by the streams (the views), and drops the packets of the other streams: after a decode of
    // another stream, this one must seek (#291).
    // From a known intra frame, if any (see Stream::knownIntraRestartTs()): the first attempt is then from earlier.
    // Or from a recovery point two before the last one at or before the frame (see Stream::recoveryRestartTs()), if
    // that is later than the known intra frame.
    int64_t intraRestartTs = AV_NOPTS_VALUE;
    int acceptFrom = -1;
    if (!stream->isSequential(frame) || stream->_restartSingleThread || (stream != _demuxedStream)) {
        intraRestartTs = stream->knownIntraRestartTs(frame);
        const int64_t recoveryTs = stream->recoveryRestartTs(frame, &acceptFrom);
        const bool fromRecovery = (recoveryTs != int64_t(AV_NOPTS_VALUE)) && ((intraRestartTs == int64_t(AV_NOPTS_VALUE)) || (recoveryTs > intraRestartTs));
        if (fromRecovery) {
            intraRestartTs = recoveryTs;
        } else {
            acceptFrom = -1;
        }
        seekToTimestamp(stream, (intraRestartTs != int64_t(AV_NOPTS_VALUE)) ? intraRestartTs : stream->seekTs(frame));
        stream->_acceptFromFrame = acceptFrom; // (after the seek, which resets the seek state)
    }
    _demuxedStream = stream;

    // Setup the output frame struct with the buffer passed in
    avFrameOut->width = stream->_width;
    avFrameOut->height = stream->_height;
    avFrameOut->format = stream->_outputPixelFormat;

    int res = 0;

    if ((res = av_image_fill_linesizes(avFrameOut->linesize, stream->_outputPixelFormat, stream->_width)) < 0) {
        setDecodeError(res, "FFmpeg Reader Failed to fill image linesizes: ");
        return failWithError();
    }

    res = av_image_fill_pointers(
        avFrameOut->data,
        stream->_outputPixelFormat,
        stream->_height,
        buffer,
        avFrameOut->linesize);

    if (res < 0) {
        setDecodeError(res, "FFmpeg Reader Failed to fill image pointers: ");
        return failWithError();
    }

    // Frames known to fail, without reading the file again: from the truncated packet of a truncated file
    // on, and the frames of a persistently damaged range, found by a previous request.
    if ((stream->_truncatedFrame >= 0) && (frame >= stream->_truncatedFrame)) {
        setDecodeError("the file is truncated", "FFmpeg Reader: ");
        return failWithError();
    }
    if (stream->inDamagedRange(frame)) {
        setDecodeError(stream->_damagedRangeError, "FFmpeg Reader Failed to decode packet (damaged range): ");
        return failWithError();
    }

    // The attempts of this request (see Attempt), in that order
    Attempt attempt = (intraRestartTs != int64_t(AV_NOPTS_VALUE)) ? Attempt::eEarlier : Attempt::eAtFrame;
    int64_t retryTs = intraRestartTs; // eEarlier: the timestamp of the retry (earlierRestartTs(), below)
    int earlierRetries = 0; // the retries from an earlier point so far
    // Seek for the current attempt (again, e.g. to decode it again with 1 thread)
    auto seekForAttempt = [&]() -> bool {
        switch (attempt) {
        case Attempt::eAtFrame:
            return seekToTimestamp(stream, stream->seekTs(frame));
        case Attempt::eEarlier:
            return seekToTimestamp(stream, retryTs);
        case Attempt::eFromStart:
            return seekToStart(stream);
        }
        return false;
    };
    bool twoKeyframesBack = false; // the first attempt's seek landed on a keyframe whose frame was held back
    bool fromStartFailed = false; // the attempt from the start of the file gave no frame up to the requested one
    int requestDamageError = 0; // a damaged packet was dropped by an attempt of this request
    stream->_invalidDataSkipped = 0;
    stream->_stoppedOnDamagedPacket = false;
    stream->_tooManyDroppedPackets = false;
    stream->_lastDamagedFrame = -1;
    stream->_requestDroppedPackets = 0;
    stream->_lastDamageConcealed = false;
    stream->_noTimestamps = false;
    stream->_sawFrameWithoutTimestamp = false;

    for (;;) {
        // A frame decoded after a seek may be corrupt (e.g. a reference frame is missing): it is
        // only used for a timestamp gap when decoding from the start (Stream::_decodingFromStart), or for a
        // stream decoded as intra-only that is not of an intra-only codec (all keyframes after damage), see
        // demuxAndDecode(). For an intra-only codec, a frame that conceals damage is a gap.
        hasPicture = demuxAndDecode(stream, avFrameOut, frame, decodeAsIntraOnly, attempt);
        if (stream->_invalidDataSkipped) {
            requestDamageError = stream->_invalidDataSkipped;
        }
        if (!hasPicture && stream->_restartSingleThread) {
            // damage found with frame threads: decode again with 1 thread (see noteDamage in demuxAndDecode()),
            // in the same way (e.g. from the start of the file, after a seek that landed after the requested frame)
            clearDecodeError();
            if (seekForAttempt()) {
                continue; // (this attempt again)
            }
            break;
        }
        if (hasPicture || (attempt == Attempt::eFromStart)) {
            if (!hasPicture && stream->_decodingFromStart && !stream->_tooManyDroppedPackets &&
                ((stream->_firstOutputFrame < 0) || (stream->_firstOutputFrame > frame)) &&
                (stream->_reachedEnd || (stream->_firstFrameAfter > frame))) {
                fromStartFailed = true;
            }
            break;
        }

        // The seek landed after the requested frame: no frame is held, and the first decoded frame is after it (or no
        // frame was decoded up to the end of the file, e.g. after the last keyframe of an MPEG-TS), without damage.
        // Not with a held frame: demuxAndDecode() then refused it as corrupt for a gap after it
        // (canHoldFrame()), and decoding from an earlier keyframe would give the same corrupt frame and refuse it
        // again; only decoding from the start can accept it (Stream::_decodingFromStart). E.g. a
        // leading picture of an open-GOP keyframe (an HEVC CRA, an H.264 I-frame with a recovery point) in MP4/MOV,
        // whose index is on the DTS: the keyframe found has a DTS at or before the requested frame, but a PTS after
        // it, and the decoder drops its leading pictures after a seek. Decode from the keyframe before that one
        // first, which decodes the leading pictures (once), rather than from the start of the file. Without an index
        // to trust (e.g. MPEG-TS, MPEG-PS), decode from an earlier timestamp (see earlierRestartTs()).
        // The same if the seek did not land on a restart point (Stream::_seekLanding, see checkSeekFrame()): the frame
        // of its first packet was a predicted frame, or the decoder did not output it (e.g. an H.264 recovery point
        // with a recovery frame count, issue #442: decode from two keyframes before).
        // An index whose keyframes are one frame apart (every sample, e.g. in a MOV without a sync-sample table, see
        // Stream::indexKeyframesEveryFrame()) is not trusted from then on, as after a seek that lands on a predicted
        // frame (issue #440): whether the decoder outputs that predicted frame (MPEG-4 Part 2) or nothing until the
        // next intra frame (H.264, MPEG-2).
        // Without an index to trust, the retries go back further and further (earlierRestartTs()), until the start of
        // the file.
        if (!decodeAsIntraOnly && !Stream::hasFrame(stream->_avHeldFrame) &&
            ((stream->_seekLanding != Stream::SeekLanding::eRestartPoint) || (stream->_firstOutputFrame > frame) ||
             ((stream->_firstOutputFrame < 0) && stream->_reachedEnd)) &&
            !stream->_invalidDataSkipped && !stream->_tooManyDroppedPackets && !stream->_noTimestamps && _errorMsg.empty()) {
            if (intraRestartTs != int64_t(AV_NOPTS_VALUE)) {
                // the attempt from a known intra frame or recovery point gave no frame: as without it
                intraRestartTs = AV_NOPTS_VALUE;
                attempt = Attempt::eAtFrame;
                if (seekForAttempt()) {
                    continue;
                }
            }
            if (stream->_indexReliable && stream->indexKeyframesEveryFrame(stream->frameToPts(frame))) {
                stream->_indexReliable = false;
            }
            if (attempt == Attempt::eAtFrame) {
                twoKeyframesBack = (stream->_seekLanding == Stream::SeekLanding::eHeldBack);
            }
            retryTs = stream->earlierRestartTs(frame, ++earlierRetries, twoKeyframesBack);
            if (retryTs != int64_t(AV_NOPTS_VALUE)) {
                attempt = Attempt::eEarlier;
                if (seekForAttempt()) {
                    continue;
                }
            }
            clearDecodeError(); // (a failed seek: from the start of the file, below)
        }

        // A last ditch effot to get a frame out for non-intra codecs.
        // This will perform a seek to the start of the file. which is
        // the only reliable way to get frame accurate seeking in a
        // stream with B-frames.
        if (decodeAsIntraOnly || stream->_tooManyDroppedPackets || stream->_noTimestamps) {
            break;
        }
        attempt = Attempt::eFromStart;
        (void)seekForAttempt(); // (if it fails, this attempt decodes from where the demuxer is)
    }

    // Intra-only codecs: if decoding started after the requested frame and no frame is held, the
    // packet of the requested frame is damaged (it was dropped), or missing (a truncated file, where
    // the seek reads no packet before the end): decode from earlier frames, each a keyframe, 1, 2, 4,
    // ... frames before, to hold the last good one, as when decoding sequentially (whatever the
    // render order). Not if the damage is persistent (see demuxAndDecode).
    // An attempt that stopped on a damaged packet (several consecutive damaged frames) goes on further back;
    // an attempt that failed with another error stops.
    const bool firstAttemptFailedHard = !hasPicture && !stream->_stoppedOnDamagedPacket && !stream->_invalidDataSkipped && !_errorMsg.empty();
    int lastDamageError = stream->_invalidDataSkipped;
    // For intra-only codecs, an attempt that stopped on a damaged packet without decoding any frame shows that
    // every frame from its start to the requested one is damaged (with frame threads, the stop waits for the
    // decoder delay, see noteDamage in demuxAndDecode()): the lowest such start.
    int damagedFrom = (decodeAsIntraOnly && !hasPicture && stream->_stoppedOnDamagedPacket) ? frame : -1;
    // Not into a known damaged range before the requested frame (it cannot give a frame to hold), and with a
    // bound on the packets dropped by all the attempts of this request.
    const int backLimit = stream->damagedRangeEndBefore(frame) + 1;
    for (int back = 1; !hasPicture && decodeAsIntraOnly && !firstAttemptFailedHard && !stream->_tooManyDroppedPackets && (frame > backLimit) && (stream->_requestDroppedPackets <= 2 * kMaxDroppedPacketsPerDecode) && (back < (1 << 30)); back *= 2) {
        const int from = (std::max)(backLimit, frame - back);
        clearDecodeError();
        stream->_stoppedOnDamagedPacket = false;
        stream->_invalidDataSkipped = 0;
        if (!seekToTimestamp(stream, stream->frameToPts(from))) {
            break;
        }
        hasPicture = demuxAndDecode(stream, avFrameOut, frame, decodeAsIntraOnly, Attempt::eEarlier, damagedFrom);
        if (stream->_invalidDataSkipped) {
            lastDamageError = stream->_invalidDataSkipped;
        }
        if (!hasPicture && stream->_stoppedOnDamagedPacket) {
            damagedFrom = from;
        }
        if ((from == backLimit) || (!hasPicture && !_errorMsg.empty() && !stream->_stoppedOnDamagedPacket && !stream->_invalidDataSkipped)) {
            break; // e.g. the truncated packet, which fails (see demuxAndDecode)
        }
    }
    if (!hasPicture && !stream->_invalidDataSkipped) {
        stream->_invalidDataSkipped = lastDamageError;
    }

    // A damaged range: the following requests in it fail without reading it again (until the file is opened
    // again, also if the error was transient, e.g. a lack of memory), in any order. For intra-only codecs, from
    // the lowest start of an attempt that found only damaged packets; otherwise (a persistent damage, after too
    // many damaged packets), from the requested frame; up to the last damaged packet. The ranges are merged
    // when they overlap or touch (e.g. a file damaged from some point on, read sequentially or backward).
    // Errors returned by avcodec_receive_frame() do not extend a range (their packet is unknown): conservative.
    if (!hasPicture) {
        int lo = -1;
        int hi = -1;
        if (damagedFrom >= 0) {
            lo = damagedFrom;
            hi = (std::max)((int)frame, stream->_lastDamagedFrame);
        } else if ((stream->_tooManyDroppedPackets || (stream->_requestDroppedPackets > 2 * kMaxDroppedPacketsPerDecode)) && (stream->_lastDamagedFrame >= frame)) {
            lo = frame;
            hi = stream->_lastDamagedFrame;
            if ((stream->_firstFrameAfter > frame) && (stream->_firstFrameAfter - 1 < hi)) {
                hi = stream->_firstFrameAfter - 1; // a later frame was decoded (e.g. when draining the decoder)
            }
        } else if (fromStartFailed && requestDamageError) {
            // Decoding from the start of the file, with damaged packets, gave no frame before a later one (e.g. a
            // damaged first GOP), or up to the end of the file (e.g. a damaged first keyframe in a long GOP): the
            // frames before it fail in any order.
            lo = 0;
            hi = (stream->_firstFrameAfter > frame) ? (stream->_firstFrameAfter - 1) : (std::numeric_limits<int>::max() - 1);
            stream->_invalidDataSkipped = requestDamageError;
        }
        // After too many damaged packets that followed a held frame (and once the decoder was drained, see
        // demuxAndDecode): every frame after it, up to the last damaged packet (and before a later frame that
        // was decoded), is in a damaged run longer than kMaxDroppedPacketsPerDecode packets, which fails in any
        // order (also for long-GOP codecs: a keyframe in the run was damaged too).
        if (stream->_tooManyDroppedPackets && Stream::hasFrame(stream->_avHeldFrame) && (stream->_lastDamagedFrame >= frame)) {
            const int heldFrame = stream->ptsToFrame(stream->_avHeldFrame->pts);
            if ((heldFrame < frame) && ((lo < 0) || (heldFrame + 1 < lo))) {
                lo = heldFrame + 1;
                hi = (std::max)(hi, stream->_lastDamagedFrame);
                if ((stream->_firstFrameAfter > frame) && (stream->_firstFrameAfter - 1 < hi)) {
                    hi = stream->_firstFrameAfter - 1;
                }
            }
        }
        if (!decodeAsIntraOnly && stream->_endTainted && Stream::hasFrame(stream->_avHeldFrame)) {
            // the stream ends in damage after the held frame (see demuxAndDecode())
            const int heldFrame = stream->ptsToFrame(stream->_avHeldFrame->pts);
            if (heldFrame < frame) {
                lo = (lo < 0) ? (heldFrame + 1) : (std::min)(lo, heldFrame + 1);
                hi = std::numeric_limits<int>::max() - 1;
            }
        }
        if (lo >= 0) {
            stream->addDamagedRange(lo, hi);
            stream->_damagedRangeError = stream->_invalidDataSkipped ? stream->_invalidDataSkipped : AVERROR_INVALIDDATA;
        }
    }

    if (!hasPicture) {
        // The decoder position is unknown: seek before the next decode.
        stream->resetSeekState();
        if (_errorMsg.empty()) {
            if (stream->_sawFrameWithoutTimestamp) {
                setDecodeError("Video frames have no timestamp", "FFmpeg Reader: ");
            } else if (stream->_invalidDataSkipped && stream->_lastDamageConcealed) {
                // No frame could be decoded for the requested frame: the decoder output frames that conceal damage.
                setDecodeError("the decoded frames conceal damage (damaged packets)", "FFmpeg Reader: ");
            } else if (stream->_invalidDataSkipped) {
                // No frame could be decoded for the requested frame, and damaged packets were dropped.
                setDecodeError(stream->_invalidDataSkipped, "FFmpeg Reader Failed to decode packet: ");
            } else {
                setDecodeError("no frame could be decoded at or before this frame", "FFmpeg Reader: ");
            }
        }
        return failWithError();
    }

    return true;
} // FFmpegFile::decodeLocked

// A frame that the decoder says conceals damage: AV_FRAME_FLAG_CORRUPT (in H.264 and HEVC, only set with
// AV_CODEC_FLAG_OUTPUT_CORRUPT or AV_CODEC_FLAG2_SHOW_ALL, libavcodec/h264_slice.c:1379-1384 and
// libavcodec/hevc/refs.c:509-519 in FFmpeg 9.0.2) or decode_error_flags (which the H.264 decoder sets on a frame whose
// slices had errors or were concealed, libavcodec/h264dec.c:752-764). Only a few decoders set them (e.g. through
// libavcodec/error_resilience.c, and H.264, ProRes): a frame without them is not known to be good.
static bool
ConcealsDamage(const AVFrame* f)
{
    return (f->flags & AV_FRAME_FLAG_CORRUPT) || f->decode_error_flags;
}

// The timestamp of a decoded frame: libavcodec's best-effort guess, else its PTS (AV_NOPTS_VALUE if neither)
static int64_t
BestEffortTs(const AVFrame* f)
{
    return (f->best_effort_timestamp != int64_t(AV_NOPTS_VALUE)) ? f->best_effort_timestamp : f->pts;
}

// A frame decoded as a keyframe, without an error: e.g. an H.264 IDR frame (AV_FRAME_FLAG_KEY, libavcodec/h264_slice.c:
// 1664 in FFmpeg 9.0.2), that does not conceal damage (ConcealsDamage())
static bool
IsCleanKeyframe(const AVFrame* f)
{
    return (f->flags & AV_FRAME_FLAG_KEY) && !ConcealsDamage(f);
}

// In a stream whose index has every sample (IndexHoldsEverySample(), e.g. MOV/MP4), but whose index keyframes cannot be
// trusted (every sample is a keyframe, in a MOV without a sync-sample table, see indexKeyframesEveryFrame()), a
// backward request seeks at the requested frame, lands on a predicted frame, and the H.264 or MPEG-2 decoder outputs
// nothing up to the next intra frame, before decode() retries from earlier (earlierRestartTs()): reverse playback of a
// 480-frame H.264 MOV with a 120-frame GOP read the file 238 times (issue #468). The intra frames decoded so far are
// kept (Stream::_decodedIntraFrames: a clean keyframe whose picture type is I, e.g. an H.264 IDR picture or an MPEG-4
// Part 2 I-VOP, at the DTS of its packet), with the last frame decoded after each one without a seek, up to another
// restart point (see noteDecodedFrame()): a request for a frame up to that one is decoded from that intra frame, the
// last restart point before it, by a seek to the DTS of its sample (the index of every
// sample is on the DTS, and mov_seek_stream() lands on the sample of that DTS,
// libavformat/mov.c:12000-12025 in FFmpeg n9.0.2). Seeking to a timestamp before it (minus a decoding delay) instead
// landed on samples decoded from a gray frame (MPEG-4 Part 2 with B-frames), and seeking by a learned interval alone
// still decoded up to the next IDR picture first (the two earlier tries in #468). If that attempt gives no frame,
// decode() goes on as without it. Returns the DTS, or AV_NOPTS_VALUE.
int64_t
FFmpegFile::Stream::knownIntraRestartTs(int frame) const
{
    if (!_indexHasEverySample || _indexReliable) {
        return AV_NOPTS_VALUE;
    }
    auto it = _decodedIntraFrames.upper_bound(frame);
    if (it == _decodedIntraFrames.begin()) {
        return AV_NOPTS_VALUE;
    }
    --it;
    // No restart point that decode() would use is in between: the run of decoded frames ends at any other one (see
    // noteDecodedFrame()), and in such an index the frames that a decoder outputs after a recovery point are not used
    // (see checkSeekFrame()). E.g. with x264's intra refresh, whose only intra frame is the first one, every request
    // is decoded from the start of the file, which the retries of decode() would also end at, after failed attempts.
    return (it->second.coveredUntil >= frame) ? it->second.dts : int64_t(AV_NOPTS_VALUE);
}

// A packet sent to the decoder while the index of every sample is not trusted (Stream::recordsIntraFrames()): a packet
// that a parser of the codec flags as a keyframe (an IDR picture, or a recovery point: h264_parser.c:354-369 in FFmpeg
// n9.0.2) is recorded in Stream::_recoveryPoints (see recoveryRestartTs()). The parser is opened at the first such
// packet, with the parameters of the stream (its extradata, e.g. the avcC of a MOV), and gets complete packets.
void
FFmpegFile::Stream::noteSentPacket(const AVPacket& pkt)
{
    if (!_keyParserTried) {
        _keyParserTried = true;
        _keyParser.reset(av_parser_init(_avstream->codecpar->codec_id));
        _keyParserContext.reset(avcodec_alloc_context3(nullptr));
        if (!_keyParser || !_keyParserContext || (avcodec_parameters_to_context(_keyParserContext.get(), _avstream->codecpar) < 0)) {
            _keyParser.reset();
        } else {
            _keyParser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
        }
    }
    if (!_keyParser || (pkt.size <= 0)) {
        return;
    }
    uint8_t* out = nullptr;
    int outSize = 0;
    av_parser_parse2(_keyParser.get(), _keyParserContext.get(), &out, &outSize, pkt.data, pkt.size, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if ((outSize > 0) && (_keyParser->key_frame == 1)) {
        _recoveryPoints[ptsToFrame(pkt.pts)] = pkt.dts;
    }
}

// The DTS of the recovery point two before the last one at or before the 0-based frame (see Stream::_recoveryPoints),
// or AV_NOPTS_VALUE; *acceptFrom: that last one, from which the frames decoded from there are used (issue #468).
// After a seek, the H.264 decoder outputs the frames from a recovery point as recovered, also when its references are
// missing: e.g. a recovery point whose frame_num is 0 (FFmpeg n9.0.2, issue #475; with x264's intra refresh, keyint 48
// and a 4-bit frame_num, every recovery point), whose frames are wrong up to the recovery of the next one. Decoding
// from the one before the one before gives the right frames from the last one on, whatever the frame_num, as #475's
// workaround does for an index of keyframes (earlierRestartTs(), twoKeyframesBack), so that a request needs no decode
// from the start of the file (a stream whose only restart points are recovery points would otherwise decode from its
// first frame for every request, see checkSeekFrame()). Only the recovery points recorded while decoding are known: the
// first requests decode as without them.
int64_t
FFmpegFile::Stream::recoveryRestartTs(int frame,
                                      int* acceptFrom) const
{
    if (!recordsIntraFrames()) {
        return AV_NOPTS_VALUE;
    }
    auto it = _recoveryPoints.upper_bound(frame);
    for (int back = 0; back < 3; ++back) {
        if (it == _recoveryPoints.begin()) {
            return AV_NOPTS_VALUE;
        }
        --it;
        if (back == 0) {
            *acceptFrom = it->first;
        }
    }
    return it->second;
}

// A frame f was decoded (at the 0-based frame, from the packet whose PTS is packetPts), and is used: see
// knownIntraRestartTs(). A frame decoded while the stream is tainted (damage), or that conceals damage, ends the run.
void
FFmpegFile::Stream::noteDecodedFrame(const AVFrame* f,
                                     int64_t packetPts,
                                     int frame)
{
    if (!recordsIntraFrames()) {
        return;
    }
    if (_tainted || ConcealsDamage(f)) {
        _runIntraFrame = -1;
        return;
    }
    if ((f->flags & AV_FRAME_FLAG_KEY) || (f->pict_type == AV_PICTURE_TYPE_I)) {
        const auto sent = std::find_if(_sentPtsDts.rbegin(), _sentPtsDts.rend(), [packetPts](const std::pair<int64_t, int64_t>& p) { return p.first == packetPts; });
        if ((f->flags & AV_FRAME_FLAG_KEY) && (f->pict_type == AV_PICTURE_TYPE_I) && (packetPts != int64_t(AV_NOPTS_VALUE)) && (sent != _sentPtsDts.rend())) {
            DecodedIntraFrame& intra = _decodedIntraFrames.emplace(frame, DecodedIntraFrame { sent->second, frame }).first->second;
            intra.dts = sent->second;
            _runIntraFrame = frame;
            return;
        }
        // Another restart point: an H.264 P-frame with a recovery point whose recovery_frame_cnt is 0, which the
        // decoder flags as a keyframe (libavcodec/h264dec.c:881-882 in FFmpeg n9.0.2), or an I frame that it does not
        // flag (it may still be one where the decoder restarts): the frames after it are decoded by the retries of
        // decode() from earlier, which may restart at it, not from the intra frame before it.
        _runIntraFrame = -1;
        return;
    }
    if (_runIntraFrame >= 0) {
        const auto it = _decodedIntraFrames.find(_runIntraFrame);
        if ((it != _decodedIntraFrames.end()) && (frame > it->second.coveredUntil)) {
            it->second.coveredUntil = frame;
        }
    }
}

// A predicted frame: its picture type is P, B, S or SP, and the decoder does not flag it as a keyframe. (The H.264
// decoder flags a P-frame with a recovery point as a keyframe, libavcodec/h264dec.c:881-882 in FFmpeg 9.0.2: it is
// not a predicted frame here.) Unlike Stream::isCleanRestartFrame(), which needs evidence that a frame is clean to end
// the damage, this needs evidence that it is wrong: a frame without a picture type is not predicted.
static bool
IsPredictedFrame(const AVFrame* f)
{
    if (f->flags & AV_FRAME_FLAG_KEY) {
        return false;
    }
    switch (f->pict_type) {
    case AV_PICTURE_TYPE_P:
    case AV_PICTURE_TYPE_B:
    case AV_PICTURE_TYPE_S:
    case AV_PICTURE_TYPE_SP:
        return true;
    default:
        return false;
    }
}

// The frame of the packet where the decoder restarted after damage (a packet with AV_PKT_FLAG_KEY, sent to a decoder
// opened again, see demuxAndDecode()) is a valid restart point if it is a clean keyframe (IsCleanKeyframe()).
// Or, if no clean keyframe was decoded yet since the file was opened (the decoder may never flag keyframes), if it
// is an intra frame or has no picture type, and does not conceal damage: the frame flag then says nothing, and what
// is left is the keyframe flag of the container, the picture type, and the decoder errors (a packet that needs the
// previous ones may fail, or give no frame, in a decoder opened at it). E.g. the CineForm decoder sets neither
// AV_FRAME_FLAG_KEY nor pict_type (libavcodec/cfhd.c in FFmpeg 9.0.2), and its descriptor has no
// AV_CODEC_PROP_INTRA_ONLY (libavcodec/codec_desc.c:1530-1535), with which libavcodec would set the flag and
// AV_PICTURE_TYPE_I (libavcodec/decode.c:455-456 and 2034-2039): requiring the flag kept such a stream tainted from
// the first damaged packet to the end of the file (issue #312). The second frame of a CineForm 3D-transform group fails
// in a decoder opened at it ("Invalid dimensions", cfhd.c:928-932). But the picture type is needed: e.g. in a MOV
// without a sync-sample table, every packet has the keyframe flag (libavformat/mov.c:4947), and the MPEG-4 Part 2
// decoder decodes a P-frame without its reference, from a gray frame, without an error
// (ff_mpv_alloc_dummy_frames(), libavcodec/mpegvideo_dec.c:310-333).
bool
FFmpegFile::Stream::isCleanRestartFrame(const AVFrame* f) const
{
    if (IsCleanKeyframe(f)) {
        return true;
    }
    const bool intraOrUnknown = (f->pict_type == AV_PICTURE_TYPE_I) || (f->pict_type == AV_PICTURE_TYPE_NONE);
    return (_keyFrames == 0) && intraOrUnknown && !ConcealsDamage(f);
}

// The restart keyframe (Stream::_restartPts, after damage) is verified by its own frame (isCleanRestartFrame()). Until
// then, the packets flagged as keyframes do not restart the decoder again (see demuxAndDecode()), and two other frames
// settle it:
// - a clean keyframe (IsCleanKeyframe()) displayed after it is a restart point by itself, whatever packet the decoder
//   restarted at: e.g. in a MOV without a sync-sample table, every packet has the keyframe flag (libavformat/mov.c:4947
//   in FFmpeg 9.0.2), the decoder restarted at a predicted frame, and the HEVC decoder outputs nothing until the next
//   IRAP picture (issue #441);
// - another frame displayed after it, that comes before it, shows that the decoder dropped it, or did not output it
//   (e.g. an H.264 recovery point with a recovery frame count, whose frames are only output from the recovery point
//   on, libavcodec/h264_slice.c:1372-1384 and 1649-1681 in FFmpeg 9.0.2, 1373-1385 and 1644-1676 in 8.0.1): no clean
//   restart.
// In that last case, if that frame does not conceal damage, fewer than kRestartKeyframes other packets with the
// keyframe flag were sent since the restart keyframe (_restartKeyPackets), and more packets without the flag than with
// it (_restartPackets; with one keyframe packet, at least two without), so that this is not a stream whose packets all
// have the flag, the decoder held the frames back until it recovered (gradual decoding
// refresh: H.264 marks a frame "recovered" at the frame_num that the recovery point SEI gives, h264_slice.c:1649-1676,
// and outputs only recovered frames, h264_slice.c:1372-1384, h264dec.c:927-929 in 9.0.2; the ffmpeg CLI decodes once
// and uses every frame that the decoder outputs, fftools/ffmpeg_dec.c:719-772, and ffplay flushes it only on a seek,
// ffplay.c:632-637). Restarting it again at the next keyframe would flush it before it recovers from that one too,
// and the stream would stay tainted to its end (issue #516). The decoder is then not restarted at the next
// packets with the keyframe flag up to the kRestartKeyframes-th one after the restart keyframe
// (skipRestartAfterHeldBack(), counting those already sent), and that one is the restart point:
// its frame is clean if the decoder outputs it without concealing damage (_restartAfterRecovery), with no keyframe
// flag or picture type needed (a recovery point with a recovery frame count is a P-frame, which the decoder does not
// flag as a keyframe, h264dec.c:880-881). Not the first one: after a restart at a recovery point whose frame_num is 0,
// the H.264 decoder sees no frame_num gap and lacks references, and its frames differ from the sequential ones
// without any flag up to the end of the refresh of the next recovery point (issue #442, the same rule as the two
// keyframes back of earlierRestartTs()). The frames from the restart keyframe to the restart point stay tainted, and
// damage in between taints them again as usual (taint()).
// This assumes that no frame from the restart point on references a picture before the restart keyframe (e.g. refreshes
// of about the same length, shorter than two keyframe intervals, as libx264 writes them). The refresh of the restart
// keyframe may span the next keyframe: e.g. libx264 intra refresh with B-frames, whose recovery frame count is in
// reference frames (frame_num), 20 for keyframes about 26 frames apart, so that the decoder outputs its first frame
// after the next keyframe packet (issue #543); the restart point is still the second keyframe after the restart, whose
// refresh then decodes with its real references. A refresh that spans kRestartKeyframes keyframes keeps the old
// behaviour: the decoder restarts at each keyframe, and the frames fail. So does a stream in which as many packets have
// the keyframe flag as not (e.g. every packet, in a MOV without a sync-sample table, libavformat/mov.c:4947): the flag
// then says nothing about the restart points, and the frame that shows the hold-back comes after the next packet, which
// has the flag, so that a predicted frame that the MPEG-4 Part 2 decoder decodes from a gray frame after it skipped a
// B-frame (libavcodec/h263dec.c:545-547) is not used.
void
FFmpegFile::Stream::settleRestart(const AVFrame* f)
{
    if ((f->pts == AV_NOPTS_VALUE) || (_restartPts == int64_t(AV_NOPTS_VALUE))) {
        return;
    }
    if (f->pts == _restartPts) {
        const bool recovered = _restartAfterRecovery && !ConcealsDamage(f);
        if (recovered) {
            _suspectKeyPts.erase(_heldBackRestartPts); // a real recovery point (see seek())
        }
        verifyRestart(recovered || isCleanRestartFrame(f));
    } else if (f->pts > _restartPts) {
        if (IsCleanKeyframe(f)) {
            _restartPts = f->pts;
            verifyRestart(true);
        } else {
            const bool sparseKeys = (_restartKeyPackets == 0) || (_restartPackets - _restartKeyPackets > _restartKeyPackets);
            const bool heldBack = !_restartAfterRecovery && (_restartKeyPackets < kRestartKeyframes) && sparseKeys && !ConcealsDamage(f);
            const int keysLeft = kRestartKeyframes - _restartKeyPackets;
            const int64_t restartPts = _restartPts;
            verifyRestart(false);
            if (heldBack) {
                _recoveryKeysLeft = keysLeft;
                _heldBackRestartPts = restartPts;
                // (a request before the restart point then retries from two keyframes before, see decode())
                _seekLanding = SeekLanding::eHeldBack;
            }
        }
    }
}

// The check of the frame of the first packet sent after a seek (Stream::packetSent(), whatever its keyframe flag),
// for the 0-based requested frame. That packet is normally one that the demuxer flags as a keyframe.
// - If its frame is a predicted frame, the flag was wrong, and the decoder decoded it without its reference frames,
//   often without an error: e.g. in a MOV without a sync-sample table, every packet has the keyframe flag
//   (libavformat/mov.c:4947 in FFmpeg 9.0.2), and the MPEG-4 Part 2 decoder decodes a P-frame from a gray frame
//   (ff_mpv_frame_start() calls ff_mpv_alloc_dummy_frames(), libavcodec/mpegvideo_dec.c:310-346 and 393). The frames
//   up to the next one that is not predicted are not used (eSkip), and decoding stops at the first one after the
//   requested frame (eStop, SeekLanding::ePredicted: decode() then decodes from an earlier point), rather than at the
//   next intra frame or the end of the file; the index of the keyframes is not trusted any more (_indexReliable).
//   Not checked: the frames output before that frame (leading B-frames: the MPEG-4 Part 2 decoder skips a B-frame
//   whose timing is out of order after a seek, libavcodec/mpeg4videodec.c:3138-3142 in FFmpeg 9.0.2, 3280-3284 in
//   8.0.1).
// - If a frame displayed after it comes first, the decoder did not output it, e.g. P-frames that the H.264 or MPEG-2
//   decoder does not output until it recovers (libavcodec/h264_slice.c:1372-1384 in FFmpeg 9.0.2, 1373-1385 in 8.0.1;
//   mpeg12dec.c:2455-2463 in 9.0.2, 2458-2466 in 8.0.1), or an H.264 recovery point
//   with a recovery frame count (gradual decoding refresh, as libx264 writes with -intra-refresh 1, which the MP4
//   muxer flags as a sync sample), whose frames are only output from the recovery point on (h264_slice.c:1649-1681 in
//   9.0.2, 1644-1676 in 8.0.1). That keyframe is not a restart point by itself (eStop, SeekLanding::eHeldBack). The
//   frames from the recovery point on may still differ from those decoded from an earlier keyframe, whatever the
//   reader does (the ffmpeg CLI with -ss gives the same frames): at a recovery point whose frame_num is 0, the H.264
//   decoder sees no frame_num gap (h264_slice.c:1507-1508 in 9.0.2, 1506-1507 in 8.0.1; prev_frame_num is 0 in a new
//   decoder, -1 after a flush, h264dec.c:459 in 9.0.2, 460 in 8.0.1), logs "Missing reference picture"
//   (h264_refs.c:400 in 9.0.2, 395 in 8.0.1) instead of filling the gap, and the frames differ up to the end of the
//   refresh of the next recovery point, also when decoding on from there (issue #442). decode() then decodes from two
//   keyframes before (earlierRestartTs()). Only with an index to trust (otherwise a seek lands anywhere, and the
//   decoder may well skip frames), on a packet flagged as a keyframe, before damage was found (the frame of a damaged
//   packet does not come either: the restart keyframe is then checked instead, settleRestart()), not for streams
//   decoded as intra-only, and only for the attempt at the requested frame (not from an earlier point or from the
//   start, where that is the best restart point). In a MOV without a sync-sample table, a seek may also land on a
//   B-frame, which the MPEG-4 Part 2 decoder skips without a reference frame (libavcodec/h263dec.c:545-547 in 9.0.2,
//   532-534 in 8.0.1); that index is not trusted once decode() finds that its keyframes are one frame apart
//   (indexKeyframesEveryFrame()), so this check does not flag it then.
// - A packet that the demuxer flags with AV_PKT_FLAG_DISCARD (the edit-list pre-roll of a MOV/MP4, mov.c:11680-11681
//   in FFmpeg 9.0.2) is decoded, but libavcodec drops its frame (libavcodec/decode.c:463-466): such a seek is not
//   checked (see packetSent()), as before this check existed.
// In a field-coded stream (_fieldPackets), the picture type of a frame is that of its first field, and the second
// field of an I frame may be a P field that references the fields before it. Such an I frame is a restart point only if
// it is a keyframe (AV_FRAME_FLAG_KEY: in H.264 an IDR picture, h264_slice.c:1664, or a recovery point whose
// recovery_frame_cnt is 0, h264dec.c:880-881 in n9.0.2); another I frame counts as predicted. MPEG-1/2 and VC-1 flag
// every I picture (mpegvideo_dec.c:376-379 in n9.0.2), so the rule leaves them unchanged. E.g. FATE's CVFI1_Sony_D.jsv
// copied to MPEG-TS (an I frame every 15 frames, 5 reference frames, a single IDR picture): a request for frame 16 in a
// newly opened file landed on the I frame 15 (0-based), which the H.264 decoder outputs as an "unmarked random access
// point" (FRAME_RECOVERED_HEURISTIC, libavcodec/h264_refs.c:815-826 in n9.0.2), and its second field was decoded
// without its references (#336).
// The cost: where the index can't be trusted (MPEG-TS, MPEG-PS), a request that lands after the last keyframe before it
// decodes from that keyframe, in a stream with a single IDR picture from the start of the file. Starting at such an I
// frame and using the frames from a later one is not exact: an error in its second field propagates through the
// references, and the decoder only logs it ("Missing reference picture", h264_refs.c:400-406). Landing on it does not
// make the index untrusted, only a predicted frame does: an index may hold an I frame with a recovery point whose
// recovery_frame_cnt is not 0, which the parser flags as a keyframe (h264_parser.c:366-369) but the decoder does not.
FFmpegFile::Stream::SeekFrameVerdict
FFmpegFile::Stream::checkSeekFrame(const AVFrame* f, int frame, bool decodeAsIntraOnly, Attempt attempt)
{
    const auto predicted = [this](const AVFrame* p) {
        return IsPredictedFrame(p) || (_fieldPackets && !(p->flags & AV_FRAME_FLAG_KEY));
    };
    if (_acceptFromFrame >= 0) {
        // after a seek to a recovery point two before the last one at or before the requested frame (see
        // recoveryRestartTs()): the frames from that last one on are right, whatever their type
        const int64_t ts = BestEffortTs(f);
        if ((ts == int64_t(AV_NOPTS_VALUE)) || (ptsToFrame(ts) < _acceptFromFrame)) {
            return SeekFrameVerdict::eSkip;
        }
        _acceptFromFrame = -1;
        _seekFrameCheck = SeekFrameCheck::eNone;
        return SeekFrameVerdict::eUse;
    }
    if ((_seekFrameCheck == SeekFrameCheck::eAwaitFrame) && (f->pts != AV_NOPTS_VALUE) && (f->pts > _seekFramePts)) {
        _seekFrameCheck = SeekFrameCheck::eNone;
        if (_seekFrameKey && _indexReliable && !decodeAsIntraOnly && !_damageSeen && !_decodingFromStart && (attempt == Attempt::eAtFrame)) {
            _seekLanding = SeekLanding::eHeldBack;
            return SeekFrameVerdict::eStop;
        }
        // (field-coded: the decoder did not output the frames of the packets before this I frame, e.g. predicted
        // frames before it outputs an unmarked random access point, which is not a restart point either)
        // The same in an index of every sample that is not trusted (a MOV without a sync-sample table, see
        // indexKeyframesEveryFrame()): a predicted frame that the decoder outputs first, after the frames of the first
        // packets, is the end of a recovery that it counted from a recovery point, which may be wrong (issue #468:
        // after a seek to a recovery point whose frame_num is 0, the H.264 decoder outputs wrong frames as recovered,
        // up to the recovery of the next one, FFmpeg n9.0.2, issue #475; with x264's intra refresh, keyint 48 and a
        // 4-bit frame_num, every recovery point has frame_num 0, and the first request of a newly opened file at one
        // gave another picture). The frames are used from an intra frame on, as after a seek that lands on a predicted
        // frame: decode() retries from earlier, or from a recovery point two before the requested frame
        // (recoveryRestartTs()).
        if ((_fieldPackets || (_indexHasEverySample && !_indexReliable)) && !_decodingFromStart && predicted(f)) {
            _seekFrameCheck = SeekFrameCheck::eAwaitIntraFrame;
        }
    }
    if ((_seekFrameCheck == SeekFrameCheck::eAwaitFrame) && (f->pts == _seekFramePts)) {
        _seekFrameCheck = SeekFrameCheck::eNone;
        if (!_decodingFromStart && predicted(f)) {
            _seekFrameCheck = SeekFrameCheck::eAwaitIntraFrame;
            if (IsPredictedFrame(f)) {
                _indexReliable = false;
            }
        }
    }
    if (_seekFrameCheck == SeekFrameCheck::eAwaitIntraFrame) {
        if (predicted(f)) {
            const int64_t ts = f->best_effort_timestamp;
            if ((ts != int64_t(AV_NOPTS_VALUE)) && (ptsToFrame(ts) > frame)) {
                _seekLanding = SeekLanding::ePredicted;
                return SeekFrameVerdict::eStop;
            }
            return SeekFrameVerdict::eSkip;
        }
        _seekFrameCheck = SeekFrameCheck::eNone;
    }
    return SeekFrameVerdict::eUse;
}

// After damage, the decoder is opened again instead of flushed: avcodec_flush_buffers() keeps the parameter sets
// that the decoder parsed (in FFmpeg 9.0.2, h264_decode_flush(), libavcodec/h264dec.c:476-497, only resets the
// pictures and the DPB; the H.264 SPS and PPS are only freed when the decoder is closed, h264dec.c:372, and parsed
// from the extradata when it is opened, h264dec.c:402). A damaged packet parsed as a parameter set with the id of a
// real one (e.g. "sps_id out of range", "non-existing PPS referenced" in the log) then makes the good packets fail,
// also after a seek: e.g. every packet after the first keyframe of a damaged Matroska file, whose parameter sets
// are only in the extradata. Opening the decoder again takes them from the extradata again. The ffmpeg CLI never
// needs this: it decodes the file once, sequentially, logs a decoding error and goes on
// (fftools/ffmpeg_dec.c:719-736 and 755-772, packet_decode()), and it only flushes the decoder at the end of a
// stream (ffmpeg_dec.c:976); ffplay flushes it after a seek, when the packet serial changes (fftools/ffplay.c:632-637).
// After damage in a long-GOP stream decoded with frame threads, it is opened again with 1 thread (see
// demuxAndDecode()).
// A field-coded stream (Stream::_fieldPackets) decoded with frame threads is also opened again at every flush (issue
// #498). The H.264 decoder with frame threads decodes a field-coded stream with an unmatched field differently after
// avcodec_flush_buffers() than when it is newly opened (FFmpeg 9.0.2): it raises its reordering delay ("Increasing
// reorder buffer to 1"), logs "illegal short term buffer state detected", and outputs the frames one packet later, so
// that they were one to several frames off after every seek (75 wrong frames in a 40-frame PAFF elementary stream
// without its 6th packet, none with 1 thread or in a sequential read; the same in Matroska). h264_decode_flush()
// (libavcodec/h264dec.c:476-499 in n9.0.2) does not reset AVCodecContext::has_b_frames, which only grows
// (h264_slice.c:1307 and 1329-1332) and is copied between the thread contexts (update_context_from_thread(),
// pthread_frame.c:359), and the caller cannot reset it in them (update_context_from_user(), pthread_frame.c:461-489,
// does not copy it), while a newly opened decoder takes it from AVCodecParameters::video_delay: so opening the
// decoder again is the remedy without patching FFmpeg (upstream report drafted in openfx-io #579). An unmatched field
// may be anywhere in the stream, so every field-coded stream: opening an 8-thread decoder took about 0.5 to 1 ms per
// seek (160x128, FFmpeg 9.0.2), against decoding from a keyframe. The ffmpeg CLI, which never flushes the decoder
// before the end, decodes the stream as a newly opened decoder. Not with slice threads only (e.g. MPEG-2, whose decoder
// has no frame threads), nor once the decoder has 1 thread (_singleThreaded).
void
FFmpegFile::flushDecoder(Stream* stream)
{
    const bool fieldsWithFrameThreads = stream->_fieldPackets && (stream->_codecContext->active_thread_type & FF_THREAD_FRAME) &&
                                        !stream->_singleThreaded;
    if ((stream->_damagedSinceOpen || stream->_restartSingleThread || fieldsWithFrameThreads) && stream->_videoCodec) {
        stream->_restartSingleThread = false;
        // (a decoder with 1 thread applies the film grain right: a stream that damage made single-threaded stops
        // watching it, see Stream::_watchFilmGrain)
        if (stream->_singleThreaded) {
            stream->_watchFilmGrain = false;
        }
        // (without the export of the film grain once a watched stream has film grain, see Stream::_watchFilmGrain)
        const int exportSideData = (_applyFilmGrain && !stream->_watchFilmGrain) ? 0 : AV_CODEC_EXPORT_DATA_FILM_GRAIN;
        if (AVCodecContext* ctx = NewVideoDecoder(stream->_avstream->codecpar, stream->_codecContext, stream->_videoCodec, exportSideData,
                                                  stream->_singleThreaded ? 1 : stream->_codecContext->thread_count)) {
            avcodec_free_context(&stream->_codecContext);
            stream->_codecContext = ctx;
            stream->_damagedSinceOpen = false;
            stream->_paletteNeeded = true;
            return;
        }
        // (the decoder that it replaces is kept: if it exports the film grain of a stream no longer watched, its
        // frames with film grain fail, see processDecodedFrame in demuxAndDecode())
    }
    stream->flushCodec();
}

bool
FFmpegFile::seekToTimestamp(Stream* stream, int64_t ts)
{
    return seek(stream, ts, AVSEEK_FLAG_BACKWARD);
}

// The start of the file: frame 0 with AVSEEK_FLAG_FRAME | AVSEEK_FLAG_BACKWARD. Timestamp 0 is at or before the first
// packet, unless the stream starts at a negative timestamp that is not an edit-list pre-roll (see
// NegativeStartIsPreroll()), e.g. an MPEG-TS whose timestamps wrap: timestamp 0 is then after the wrap, and the MPEG-TS
// and MPEG-PS demuxers, which have no read_seek but a read_timestamp (mpegts.c:3878, mpeg.c:712 in FFmpeg 9.0), seek to
// it by a binary search on the DTS (seek_frame_internal(), libavformat/seek.c:597-639, ff_seek_frame_binary(), with the
// timestamps unwrapped as the packets, seek.c:281-288). Seek to the first DTS of the stream instead
// (Stream::_startDTS, or its first PTS without B-frames), which is at or before its first packet.
// The same if only the first DTS is negative (B-frames whose first frame is at 0): the index of a demuxer without
// read_seek (AVFMT_GENERIC_INDEX, e.g. a raw MPEG-4 elementary stream) is keyed by the DTS of the keyframes (FFmpeg
// n9.0.2 libavformat/demux.c:1670-1673), and seeking to 0 lands on the second keyframe, whose DTS is 0
// (seek_frame_generic(), libavformat/seek.c:526-595): the first frames would never decode.
// On success, the decoder decodes every frame from the start of the stream until the next seek
// (Stream::_decodingFromStart), including for the next sequential requests: otherwise each of them would refuse the
// same corrupt frame and decode from the start again.
bool
FFmpegFile::seekToStart(Stream* stream)
{
    int64_t ts = 0;
    int seekFlags = AVSEEK_FLAG_FRAME | AVSEEK_FLAG_BACKWARD;
    const int64_t firstTimestamp = (std::min)(stream->_startPTS, stream->_startDTS);
    if ((firstTimestamp < 0) && !NegativeStartIsPreroll(stream->_avstream)) {
        ts = firstTimestamp;
        seekFlags = AVSEEK_FLAG_BACKWARD;
    }
    const bool ok = seek(stream, ts, seekFlags);
    if (!stream->_decodingFromStart) { // (otherwise seek() fell back to the start, and counted it)
        ++_startSeekCount;
    }
    if (ok) {
        stream->_decodingFromStart = true;
    }
    return ok;
}

// A seek to the byte position of the packet of Stream::_bytePackets at or before the timestamp ts (the first one if ts
// is before it), as seek() needs it, instead of decoding from the start of the file (issue #491): libavformat cannot
// seek in these streams by timestamp (see getStreamFrames()), but it can seek to a byte position
// (AVSEEK_FLAG_BYTE, seek_frame_byte(), libavformat/seek.c:505-524 in FFmpeg n9.0.2 and n8.0.1), from which the parser
// splits the packets as from the start of the file: e.g. the PNG parser, which starts a packet at the signature of a
// PNG file and ends it after its IEND chunk (libavcodec/png_parser.c:55 and 85 in n9.0.2). The first packet read there
// must be that packet (its position and size), or false is returned; libavformat counts its timestamp from the start of
// the stream again (ff_read_frame_flush(), seek.c:716-744), which Stream::_byteSeekShift corrects (readPacket()). Then
// it seeks there again, for demuxAndDecode().
bool
FFmpegFile::seekToBytePacket(Stream* stream,
                             int64_t ts)
{
    const std::vector<Stream::BytePacket>& packets = stream->_bytePackets;
    auto it = std::upper_bound(packets.begin(), packets.end(), ts, [](int64_t t, const Stream::BytePacket& p) { return t < p.dts; });
    if (it != packets.begin()) {
        --it;
    }
    if (av_seek_frame(_context, -1, it->pos, AVSEEK_FLAG_BYTE) < 0) {
        return false;
    }
    MyAVPacket avPacket;
    if ((av_read_frame(_context, avPacket.pkt()) < 0) || (avPacket->stream_index != stream->_idx) || (avPacket->pos != it->pos) ||
        (avPacket->size != it->size) || (avPacket->dts == int64_t(AV_NOPTS_VALUE))) {
        return false;
    }
    const int64_t shift = it->dts - avPacket->dts;
    av_packet_unref(avPacket.pkt());
    if (av_seek_frame(_context, -1, it->pos, AVSEEK_FLAG_BYTE) < 0) {
        return false;
    }
    stream->_byteSeekShift = shift;

    return true;
}

bool
FFmpegFile::seek(Stream* stream, int64_t ts, int seekFlags)
{
    stream->resetSeekState(); // also resets _decodingFromStart
    // (seekToStart(), or the fallback to the start below, then sets _decodingFromStart: see Stream::armResync())
    stream->_seekTargetTs = ts;
    stream->_byteSeekShift = 0;
    flushDecoder(stream);
    stream->clearTaint();
    ++_seekCount;
    int res = 0;

    if (!stream->_bytePackets.empty() && (seekFlags == AVSEEK_FLAG_BACKWARD) && seekToBytePacket(stream, ts)) {
        return true;
    }

    // Once damage was found in the file (long-GOP codecs), a seek may land on a spurious keyframe: the Matroska
    // demuxer adds an index entry for each block whose header has the keyframe flag (libavformat/matroskadec.c:
    // 4319-4320 and 4329-4331 in FFmpeg 9.0.2), also in a damaged block. Skip the index entries of the keyframes
    // that did not decode cleanly (Stream::_suspectKeyPts), and decode as after a restart at a keyframe: the
    // frames are only used once the first packet read decodes as a clean keyframe (Stream::verifyRestart()).
    if (stream->_damageSeen && !stream->decodesAsIntraOnly()) {
        if (seekFlags == AVSEEK_FLAG_BACKWARD) {
            int i = av_index_search_timestamp(stream->_avstream, ts, AVSEEK_FLAG_BACKWARD);
            while (i > 0) {
                const AVIndexEntry* e = avformat_index_get_entry(stream->_avstream, i);
                if (!e || !stream->_suspectKeyPts.contains(e->timestamp)) {
                    break;
                }
                --i;
            }
            const AVIndexEntry* e = (i >= 0) ? avformat_index_get_entry(stream->_avstream, i) : nullptr;
            if (e && (e->timestamp < ts)) {
                ts = e->timestamp;
            }
        }
        stream->_tainted = true;
        if (stream->positionTaint()) {
            stream->_awaitRestartFrame = true;
        } else {
            stream->_verifyNextPacket = true;
        }
    }
    if ((res = av_seek_frame(_context, stream->_idx, ts, seekFlags)) < 0) {
        // A stream whose index cannot be used (Stream::_seekFallsBackToStart, e.g. an image pipe, in which libavformat
        // cannot seek, see getStreamFrames()) decodes from the start of the file. Only in a seekable input (see
        // IsSeekableInput()).
        if (!stream->_seekFallsBackToStart || !IsSeekableInput(_context) || (seekToStreamStart(*stream) < 0)) {
            setDecodeError(res, "FFmpeg Reader Failed to seek frame: ");
            return false;
        }
        ++_startSeekCount;
        stream->_decodingFromStart = true;
    }

    return true;
}

// The end of a packet read by demuxAndDecode() for stream: its PTS (or its DTS, plus the decoder delay of stream, if
// it has none, e.g. AVI with B-frames), plus its duration, or one frame of stream without one, so that the frame of
// the last packet is never taken as missing. _packetsEnd is the largest end, over all the streams (_lock held).
void
FFmpegFile::notePacketEnd(const Stream& stream, const AVPacket& pkt)
{
    if ((pkt.stream_index < 0) || (unsigned(pkt.stream_index) >= _context->nb_streams)) {
        return;
    }
    int64_t ts = pkt.pts;
    if (ts == int64_t(AV_NOPTS_VALUE)) {
        ts = pkt.dts;
        if (ts == int64_t(AV_NOPTS_VALUE)) {
            return;
        }
        if (pkt.stream_index == stream._idx) {
            ts += stream._startPTS - stream._startDTS;
        }
    }
    const AVRational timeBase = _context->streams[pkt.stream_index]->time_base;
    const int64_t start = av_rescale_q(ts, timeBase, AV_TIME_BASE_Q);
    const int64_t duration = (pkt.duration > 0) ? av_rescale_q(pkt.duration, timeBase, AV_TIME_BASE_Q) : stream.frameDuration();
    // Saturated: a damaged timestamp must not wrap around (ES.103)
    const int64_t end = ((duration > 0) && (start > std::numeric_limits<int64_t>::max() - duration))
        ? std::numeric_limits<int64_t>::max()
        : (start + duration);
    raiseTs(_packetsEnd, end);
}

// avcodec_send_packet() and avcodec_receive_frame() replace avcodec_decode_video2(), see
// https://github.com/FFmpeg/FFmpeg/blob/9e30859cb60b915f237581e3ce91b0d31592edc0/libavcodec/decode.c#L748
// Doc for the new AVCodec API: https://blogs.gentoo.org/lu_zero/2016/03/29/new-avcodec-api/

bool
FFmpegFile::demuxAndDecode(Stream* stream, AVFrame* avFrameOut, int64_t frame, bool decodeAsIntraOnly, Attempt attempt, int damagedFrom)
{
    MyAVPacket avPacket;

    av_frame_unref(stream->_avIntermediateFrame);

    int res = 0;
    bool hasPicture = false;
    AVFrame* avFrameDecodeDst = stream->_avIntermediateFrame;

    AVFrame* held = stream->_avHeldFrame;
    AVFrame* next = stream->_avNextFrame;

    // The frame displayed at the requested frame time is the last decoded frame whose PTS is at
    // or before it. In a constant frame rate movie, that is the frame with that PTS. In a variable
    // frame rate movie, the requested frame may fall into a timestamp gap between two frames: the
    // previous frame is then displayed until the next one, which is only known once the next frame
    // is decoded. The decoder outputs frames in presentation order, even with B-frames, so this is
    // decided from the decoded frames: the packets are in decoding order, and their durations may be
    // the nominal frame duration (Matroska) or the DTS difference (MP4/MOV), which do not give the gaps.

    // Use the frames kept from the previous requests (since the last seek) if possible.
    if (Stream::hasFrame(next) && (stream->ptsToFrame(next->pts) <= frame)) {
        av_frame_unref(held);
        av_frame_move_ref(held, next);
    }
    // A held frame that is displayed for a later frame (in a timestamp gap) must not be corrupt,
    // unless it cannot be better (when decoding from the start, or decoding as intra-only, e.g. all-intra
    // H.264): a frame decoded after a seek may lack a reference frame, so decode() will then retry from the
    // start. For an intra-only codec (IsIntraOnly()), a frame that conceals damage is never held (see
    // processDecodedFrame).
    const bool intraOnlyCodec = stream->_intraOnlyCodec;
    auto canHoldFrame = [decodeAsIntraOnly, stream](const AVFrame* f) -> bool {
        return decodeAsIntraOnly || stream->_decodingFromStart || !ConcealsDamage(f);
    };

    if (Stream::hasFrame(held)) {
        int64_t heldFrameIdx = stream->ptsToFrame(held->pts);
        // decode() seeks if the requested frame is before the held frame (Stream::isSequential()).
        assert(heldFrameIdx <= frame);
        if (heldFrameIdx > frame) {
            // Should not happen, but the held frames would give a wrong frame: seek, which resets them.
            seekToTimestamp(stream, stream->seekTs((int)frame));
        } else if (heldFrameIdx == frame) {
            return imageConvert(stream, held, avFrameOut);
        } else if (Stream::hasFrame(next) || stream->_heldFrameIsLast) {
            // The requested frame is in a gap after the held frame.
            if (!canHoldFrame(held)) {
                return false;
            }
            return imageConvert(stream, held, avFrameOut);
        }
    }

    // Process a frame output by the decoder. Returns true if it gives the requested frame (which is
    // then converted into avFrameOut), or if decoding should stop without a picture (hasPicture is
    // then false, and decode() retries from the start).
    int droppedPackets = 0; // consecutive dropped packets, without a decoded frame
    stream->_firstOutputFrame = -1;
    stream->_firstFrameAfter = -1;
    stream->_reachedEnd = false;
    stream->_seekLanding = Stream::SeekLanding::eRestartPoint;
    stream->_endTainted = false;
    bool decodedAny = false; // a frame was decoded since the start of this call
    // Intra-only codecs: this call dropped damaged packets, and neither decoded nor held any frame up to the
    // requested one (a later frame came, or the end of the file, or too many damaged packets): every frame from
    // where it started to the requested one is damaged (decode() then knows the damaged range).
    auto markOnlyDamaged = [&]() {
        if (decodeAsIntraOnly && stream->_invalidDataSkipped && !Stream::hasFrame(held)) {
            stream->_stoppedOnDamagedPacket = true;
            stream->_lastDamagedFrame = (std::max)(stream->_lastDamagedFrame, (int)frame);
        }
    };
    int framesWithoutTimestamp = 0;
    // Intra-only codecs: the frame from which the damaged packets stop decoding (see noteDamage, below).
    const int stopFrame = (damagedFrom >= 0) ? damagedFrom : (int)frame + 1;
    // A damaged packet that the decoder rejected (error r), or a frame of an intra-only codec that conceals damage (see
    // concealedIntraFrame, below): the bookkeeping of both, at the PTS of the packet or of the frame (AV_NOPTS_VALUE if
    // unknown).
    enum class DamageSource {
        ePacket, // a packet that the decoder rejected: its PTS is the one of the damaged frame
        ePacketFrameThreads, // the same with frame threads: the error is that of a packet up to the decoder delay before
        eConcealedFrame, // a frame that conceals damage: its PTS is exact
    };
    enum class DamageAction {
        eSkip, // drop it and go on decoding
        eStop, // intra-only: stop, as every frame from the start of this call to the requested one is damaged
        eTooMany, // stop with this error: too many consecutive damaged packets
    };
    auto noteDamage = [&](int r, int64_t pts, DamageSource source) -> DamageAction {
        const bool exact = source != DamageSource::ePacketFrameThreads;
        const bool concealed = source == DamageSource::eConcealedFrame;
        auto warnOnce = [&]() {
            if (!_damagedPacketWarned) {
                _damagedPacketWarned = true;
                char errorBuf[256];
                av_strerror(r, errorBuf, sizeof(errorBuf));
                av_log(nullptr, AV_LOG_WARNING, "FFmpeg Reader: %s: skipping damaged %s (%s)\n", _filename.c_str(), concealed ? "frames" : "packets", errorBuf);
            }
        };
        ++stream->_requestDroppedPackets;
        stream->_damageSeen = true;
        stream->_damagedSinceOpen = true;
        stream->_lastDamageConcealed = concealed;
        if (!decodeAsIntraOnly) {
            stream->taint();
            // Long-GOP codecs with frame threads: the error of a damaged packet comes with up to thread_count
            // packets sent after it (frame threads decode several frames at once, libavcodec/pthread_frame.c, and
            // a decoding error is returned when the frame of that thread is collected, which is the oldest one in
            // flight), so the packet is unknown, and a keyframe sent after it may already be decoded by a decoder
            // that saw the damage. Decode the rest of this file with 1 thread, from the keyframe before the
            // requested frame (decode()): the packet of each error is then known, and the result does not
            // depend on the threads.
            if (((stream->_codecContext->active_thread_type & FF_THREAD_FRAME) || (stream->_codecContext->thread_count != 1)) && !stream->_singleThreaded) {
                stream->_singleThreaded = true;
                stream->_restartSingleThread = true;
            }
        }
        if (++droppedPackets > kMaxDroppedPacketsPerDecode) {
            stream->_tooManyDroppedPackets = true;
            if (!decodedAny) {
                stream->_invalidDataSkipped = r;
                markOnlyDamaged();
            }
            return DamageAction::eTooMany;
        }
        stream->_invalidDataSkipped = r;
        if (pts == int64_t(AV_NOPTS_VALUE)) {
            warnOnce();
            return DamageAction::eSkip;
        }
        const int damagedFrame = stream->ptsToFrame(pts) - (exact ? 0 : stream->getCodecDelay());
        if (decodeAsIntraOnly && (damagedFrame >= stopFrame) && !Stream::hasFrame(held)) {
            stream->_stoppedOnDamagedPacket = true;
            // With frame threads, the frames after the requested one are not known to be damaged (the
            // damaged packet is one of the last ones sent).
            stream->_lastDamagedFrame = (std::max)(stream->_lastDamagedFrame, exact ? (std::max)((int)frame, damagedFrame) : (int)frame);
            return DamageAction::eStop; // (decode() then decodes from earlier frames)
        }
        stream->_lastDamagedFrame = (std::max)(stream->_lastDamagedFrame, damagedFrame);
        if (exact) {
            stream->_damagedPts.add(pts);
        }
        warnOnce();
        return DamageAction::eSkip;
    };
    // Intra-only codecs (IsIntraOnly()): a frame that conceals damage is not used (e.g. a ProRes frame with damaged
    // slices, libavcodec/proresdec.c:754 in FFmpeg 9.0.2, 745 in 8.0, whose undecoded slices keep the contents of the
    // decoder buffer, which depends on the read order and the threads): its frame time is a gap, and it counts as a
    // damaged packet that the decoder rejected (noteDamage()), so that a long run of such frames is not decoded again
    // for each request in a random order, and becomes a damaged range (issue #434). Its frame is known exactly, also
    // with frame threads. The ffmpeg CLI keeps such a frame, with a "corrupt decoded frame" warning
    // (fftools/ffmpeg_dec.c:767-772 in FFmpeg 9.0.2). This depends on the codec only, not on decodeAsIntraOnly, which
    // also becomes true once damage was seen in a stream of keyframes (e.g. all-intra H.264, whose concealed frames are
    // used, as before): the result then does not depend on the read order.
    // Returns true if decoding stops (without a picture).
    auto concealedIntraFrame = [&](const AVFrame* f) -> bool {
        const int64_t ts = BestEffortTs(f);
        return noteDamage(AVERROR_INVALIDDATA, ts, DamageSource::eConcealedFrame) != DamageAction::eSkip;
    };
    auto processDecodedFrame = [&](AVFrame* decodedFrame) -> bool {
        // (a decoder that exports the film grain, though Apply Film Grain is on and the stream is not watched)
        const bool grainExportedNotWatched = _applyFilmGrain && !stream->_watchFilmGrain && (stream->_codecContext->export_side_data & AV_CODEC_EXPORT_DATA_FILM_GRAIN);
        if (grainExportedNotWatched && FrameFilmGrainModels(decodedFrame)) {
            // A frame with film grain from such a decoder: a watched stream (Stream::_watchFilmGrain) whose decoder that
            // applies the grain could not be opened (flushDecoder() then keeps the old one). Its frames without grain
            // are right; this one would come without its grain. Not retried: the next reopen is after damage.
            setDecodeError("cannot reopen the decoder to apply the film grain", "FFmpeg Reader: ");
            return true; // stop without a picture
        }
        if (stream->_watchFilmGrain && FrameFilmGrainModels(decodedFrame)) {
            // The first frame with film grain of a watched stream (Stream::_watchFilmGrain), decoded without it: not
            // used. decode() decodes again with 1 thread, from the keyframe before the requested frame, by a decoder
            // that applies the grain (flushDecoder()); the frames before this one have no grain, which the export
            // shows on every frame that has some (as the decoder applies it, n8.0.1 libavcodec/h264_slice.c:524-528).
            stream->_watchFilmGrain = false;
            stream->_singleThreaded = true;
            stream->_restartSingleThread = true;
            return true; // stop without a picture
        }
        if (!_applyFilmGrain) {
            // (the decoders export the film grain instead of applying it: File Info shows it, see getFileInfo())
            _decodedGrain |= FrameFilmGrainModels(decodedFrame);
        }
        // Fallback to using the DTS from the AVPacket that triggered returning this frame if no PTS is found
        // Original code, which doesn't work (AVI/m1v):
        // if (decodedFrame->pts == AV_NOPTS_VALUE) {
        //     decodedFrame->pts = decodedFrame->pkt_dts;
        // }
        if (intraOnlyCodec && ConcealsDamage(decodedFrame)) {
            return concealedIntraFrame(decodedFrame);
        }
        droppedPackets = 0;
        decodedAny = true;
        // The damaged packets are known by their PTS: a frame whose timestamp is from its DTS is not compared.
        // A frame of a packet sent after damage, before the decoder restarted at a keyframe that decoded cleanly
        // (long-GOP codecs), is not used either: it may reference a damaged frame (Stream::taint()).
        // Without PTS (e.g. AVI, where the demuxer only sets the DTS, libavformat/avidec.c:1554 in FFmpeg 9.0.2,
        // and the PTS of the frames that are not reordered, libavformat/demux.c:1131-1137), the frames cannot be
        // matched to their packets: while tainted, every frame is rejected, until the first frame after a
        // restart of the decoder (which only has the packets from the restart keyframe on) is a clean restart
        // (Stream::isCleanRestartFrame()).
        const bool positionTainted = !decodeAsIntraOnly && stream->_tainted && stream->positionTaint();
        if (positionTainted && stream->_awaitRestartFrame) {
            stream->_awaitRestartFrame = false;
            if (stream->isCleanRestartFrame(decodedFrame)) {
                stream->_tainted = false;
            }
        }
        stream->settleRestart(decodedFrame);
        // While tainted, a frame that conceals errors (decode_error_flags, AV_FRAME_FLAG_CORRUPT) is not used either,
        // whatever its packet: e.g. a damaged IDR frame that the H.264 decoder decodes without an error, but with
        // FF_DECODE_ERROR_DECODE_SLICES (libavcodec/h264dec.c:752-764 in FFmpeg 9.0.2), output after the
        // errors of the following packets.
        // The frame is placed at its best_effort_timestamp (see below), which libavcodec takes from the PTS, or
        // from the DTS of the packet that returned the frame once the PTS look less reliable than the DTS
        // (guess_correct_pts(), libavcodec/decode.c:296-320 and 694-696 in FFmpeg 9.0.2): the taint is checked at
        // both, and while tainted, a frame whose two timestamps differ is not used (e.g. a frame decoded before
        // the damage, but placed after it at the DTS of a damaged packet).
        // The frame of the first packet sent after a seek (see Stream::checkSeekFrame())
        switch (stream->checkSeekFrame(decodedFrame, (int)frame, decodeAsIntraOnly, attempt)) {
        case Stream::SeekFrameVerdict::eUse:
            break;
        case Stream::SeekFrameVerdict::eSkip:
            return false;
        case Stream::SeekFrameVerdict::eStop:
            return true; // stop without a picture
        }
        const int64_t packetPts = decodedFrame->pts; // (before it is replaced by the placed timestamp, below)
        const bool concealsDamage = ConcealsDamage(decodedFrame);
        if (!concealsDamage) {
            // (see decode(): the frames decoded without an error, keyframes or not)
            if (IsCleanKeyframe(decodedFrame)) {
                ++stream->_keyFrames;
            } else {
                ++stream->_nonKeyFrames;
            }
        }
        auto taintedAt = [stream](int64_t t) -> bool {
            return (t != AV_NOPTS_VALUE) && (stream->_damagedPts.contains(t) || stream->_taintedPts.contains(t) || stream->isCandidatePts(t));
        };
        // (Intra-only codecs: a frame that conceals damage was handled above, see concealedIntraFrame.)
        const bool atDamagedTime = taintedAt(decodedFrame->pts) || taintedAt(decodedFrame->best_effort_timestamp);
        const bool taintedLongGop = !decodeAsIntraOnly && stream->_tainted &&
                                    (concealsDamage || stream->positionTaint() || (decodedFrame->best_effort_timestamp != decodedFrame->pts));
        const bool damaged = atDamagedTime || taintedLongGop;
        decodedFrame->pts = decodedFrame->best_effort_timestamp;
        if (decodedFrame->pts == AV_NOPTS_VALUE) {
            // A frame without a PTS, output after a packet without a DTS, e.g. a frame output when
            // the decoder is drained, in a container that has no PTS (AVI with B-frames): it is
            // the frame after the previous decoded frame.
            decodedFrame->pts = stream->_nextDecodedPts;
        }
        if (decodedFrame->pts == AV_NOPTS_VALUE) {
            // A frame without a timestamp, e.g. from a packet that readPacket() did not find in
            // Stream::_untimedPackets, or of a stream that libavformat gives no timestamps and that
            // indexUntimedPackets() could not index (the input is not seekable, or a packet has no position).
            // Only an error if decode() gets no picture (Stream::_sawFrameWithoutTimestamp, see the end of
            // decode()): the retry from the start may still give the frame, and the file is never made invalid.
            stream->_sawFrameWithoutTimestamp = true;
            // A few such frames are skipped (e.g. the first one after a seek, in a container without PTS, before
            // the next one has a DTS), but a stream without timestamps stops (decoding further, or from the
            // start, would read the rest of the file for each request), without making the file invalid.
            if (++framesWithoutTimestamp > 32) {
                stream->_noTimestamps = true;
                return true; // stop without a picture
            }
            return false;
        }

        // A stream whose timestamps may shift, e.g. an MPEG-PS from FFmpeg's vob muxer (see
        // FFmpegFile::timestampsMayShift())
        if (stream->_timestampsMayShift) {
            const std::optional<int64_t> placed = stream->placeShiftedFrame(decodedFrame->pts);
            if (!placed) {
                return false;
            }
            decodedFrame->pts = *placed;
        }

        if (damaged) {
            // A frame at the time of a damaged packet, which was dropped (see noteDamage): not
            // a valid frame, the frame time is a gap.
            return false;
        }

        int64_t decodedFrameIdx = stream->ptsToFrame(decodedFrame->pts);
        stream->noteDecodedFrame(decodedFrame, packetPts, (int)decodedFrameIdx);
        stream->_nextDecodedPts = stream->frameToPts((int)decodedFrameIdx + 1);
        if (stream->_firstOutputFrame < 0) {
            stream->_firstOutputFrame = (int)decodedFrameIdx;
        }

        if (decodedFrameIdx == frame) {
            // The requested frame: return it, whatever the frames decoded before it (with broken
            // timestamps, e.g. if best_effort_timestamp switches between the PTS and the DTS, they
            // may not be in presentation order).
            av_frame_unref(held);
            av_frame_move_ref(held, decodedFrame);
            hasPicture = imageConvert(stream, held, avFrameOut);
            return true;
        }

        if (decodedFrameIdx < frame) {
            // This frame, or a later one, is displayed at the requested frame: hold it, unless it is
            // before the held frame, i.e. not in presentation order (broken timestamps).
            if (!Stream::hasFrame(held) || (decodedFrameIdx >= stream->ptsToFrame(held->pts))) {
                av_frame_unref(held);
                av_frame_move_ref(held, decodedFrame);
            }
            return false;
        }

        // This frame is after the requested frame.
        if (stream->_firstFrameAfter < 0) {
            stream->_firstFrameAfter = (int)decodedFrameIdx;
        }
        if (Stream::hasFrame(held)) {
            // The requested frame is in a gap: the held frame is displayed until this one, which is
            // kept for the next requests.
            av_frame_unref(next);
            av_frame_move_ref(next, decodedFrame);
            if (!canHoldFrame(held)) {
                return true; // stop without a picture
            }
            hasPicture = imageConvert(stream, held, avFrameOut);
            return true;
        }

        // Decoding started after the requested frame (the seek went too far, or the requested
        // frame is before the first frame): decoding further cannot give it, since frames come in
        // presentation order. Stop without a picture: decode() retries from the start.
        // Intra-only codecs: if damaged packets were dropped, every frame from the start of this
        // attempt to the requested one is damaged (each good packet gives a frame, in presentation
        // order), as when stopping on a damaged packet (see noteDamage).
        markOnlyDamaged();
        return true;
    };

    // A damaged packet (AVERROR_INVALIDDATA) is dropped, and decoding goes on, as in players: the
    // frame time it covered becomes a gap, which shows the previous frame (see processDecodedFrame),
    // and the following frames decode normally once the next keyframe or reference frame arrives
    // (or with errors, concealed by the decoder). With frame threads, the error may be returned by
    // avcodec_receive_frame() instead of avcodec_send_packet(). If no frame can be produced at all
    // (e.g. a damaged first GOP), decode() fails with that error.
    // Other decoder errors on a damaged packet are skipped too: e.g. AVERROR(ENOSYS) from the DNxHD
    // decoder for an unsupported header, or AVERROR(ENOMEM) from libdav1d (AV1) with threads. But a
    // persistent error (e.g. a lack of memory, or a file damaged from some point on) must not make each
    // frame read the rest of the file: after kMaxDroppedPacketsPerDecode packets dropped without any decoded
    // frame, decoding stops with that error (after draining the decoder, which may still hold good frames),
    // and the frames up to the last damaged packet fail without reading again (Stream::_damagedRanges). The bound is
    // per decode(): in a long-GOP stream, the frames after a damaged run of more than kMaxDroppedPacketsPerDecode
    // packets fail until the next keyframe. The PTS of a damaged packet is remembered (without frame threads): the
    // decoder may later output a frame with that PTS anyway (e.g. a damaged first MPEG-2 I-frame, when decoding from
    // the start, gives a picture from a recycled buffer, without any error flag), which must not be used (see
    // processDecodedFrame).
    // A packet that the demuxer flagged as corrupt is decoded (and skipped if the decoder rejects it),
    // unless it is the partial last packet of a truncated file (see below). E.g. the MPEG-TS demuxer flags
    // the packets with continuity counter or transport errors, which are common in broadcast recordings.
    // A frame that the decoder outputs is used, even if it conceals damage (AV_FRAME_FLAG_CORRUPT or
    // decode_error_flags, which concealed H.264 frames have too), except while tainted (long-GOP codecs) and for
    // intra-only codecs (IsIntraOnly(), see processDecodedFrame): e.g. an HEVC frame after a damaged IDR frame and
    // the next packet, or a concealed frame of all-intra H.264.
    // A frame without these flags is used too, e.g. a partially damaged MJPEG or JPEG 2000 frame (neither decoder
    // sets them), whose undecoded area keeps the contents of a recycled buffer: such frames may then differ between
    // read orders.
    // For intra-only codecs, decoding stops at the first damaged packet after the requested frame, without a
    // held frame: the following ones cannot give it (decode() then decodes from earlier frames). Or at the
    // first one in the frames up to the requested one already known to be damaged (damagedFrom), so that the
    // attempts of decode() from earlier frames do not read these again (stopFrame, above).
    auto skipInvalidData = [&](int r, const AVPacket* pkt) -> bool {
        if ((r >= 0) || (r == AVERROR(EAGAIN)) || (r == AVERROR_EOF)) {
            return false;
        }
        // With frame threads (or the decoder's own threads, e.g. libdav1d), the error of a packet is
        // returned later, with another packet: it is unknown.
        const bool frameThreads = stream->frameThreadsActive();
        const int64_t pts = pkt ? pkt->pts : int64_t(AV_NOPTS_VALUE);
        if (noteDamage(r, pts, frameThreads ? DamageSource::ePacketFrameThreads : DamageSource::ePacket) != DamageAction::eSkip) {
            return false; // fail with this error (intra-only: decode() then decodes from earlier frames)
        }
#if TRACE_DECODE_PROCESS
        std::cout << "FFmpeg Reader: skipping a damaged packet" << std::endl;
#endif
        return true;
    };

    // Drain all frames currently available from the decoder, checking each against the
    // target frame. Returns:
    //   1  if the target frame was found (and converted into avFrameOut),
    //   0  if the decoder needs more input (EAGAIN) or has been fully drained (EOF),
    //  <0  an AVERROR on a real decode error.
    // avcodec_receive_frame() unrefs the destination frame before writing, so there is
    // no need to unref between iterations.
    auto drainDecoder = [&]() -> int {
        for (;;) {
            int r = avcodec_receive_frame(stream->_codecContext, avFrameDecodeDst);
            if ((r == AVERROR(EAGAIN)) || (r == AVERROR_EOF)) {
                return 0;
            }
            if (skipInvalidData(r, nullptr)) {
                if (stream->_restartSingleThread) {
                    return 0; // see decode()
                }
                continue;
            }
            if (r < 0) {
                return r;
            }
            if (processDecodedFrame(avFrameDecodeDst)) {
                return 1;
            }
        }
    };

    const bool frameThreadsActive = stream->frameThreadsActive();

    // Fail with an error. After too many damaged packets, the decoder may still hold good frames (e.g. the
    // frames waiting for their B-frames, or with frame threads the frames being decoded): drain it first, which
    // may give the requested frame, or the frames around it (a gap). With frame threads, the frames of the last
    // packets sent are not used: decoding with 1 thread would have stopped before them, and the result must not
    // depend on the threads. The decoder is then drained: the next requests that need more frames seek
    // (Stream::_drainedEarly).
    // (The window is thread_count packets. A decoder with its own threads, AV_CODEC_CAP_OTHER_THREADS, e.g.
    // libdav1d, may have a longer delay, e.g. its max_frame_delay: then a few frames sent after the last damaged
    // packet may still be used, and the result may depend on the threads.)
    // Drains the decoder (the end of the stream is sent): its frames, at most 4 * kMaxDroppedPacketsPerDecode, go to
    // processDecodedFrame(), except the damaged ones and, with skipRecent, those that frame threads decoded from the
    // last packets sent (see fail()). Returns true if processDecodedFrame() stopped decoding (it gave the requested
    // frame, or decoding should stop).
    auto drainAll = [&](bool skipRecent) -> bool {
        (void)avcodec_send_packet(stream->_codecContext, nullptr);
        for (int i = 0; i < 4 * kMaxDroppedPacketsPerDecode; ++i) {
            const int rr = avcodec_receive_frame(stream->_codecContext, avFrameDecodeDst);
            if ((rr == AVERROR(EAGAIN)) || (rr == AVERROR_EOF)) {
                break;
            }
            if (rr < 0) {
                continue; // a damaged frame
            }
            if (skipRecent && (avFrameDecodeDst->pts != int64_t(AV_NOPTS_VALUE)) && frameThreadsActive && (std::find(stream->_recentPts.begin(), stream->_recentPts.end(), avFrameDecodeDst->pts) != stream->_recentPts.end())) {
                // With frame threads, the error of the last damaged packet came with up to thread_count packets
                // sent after it, which decoding with 1 thread would not have read: their frames are not used.
                continue;
            }
            if (processDecodedFrame(avFrameDecodeDst)) {
                return true;
            }
        }

        return false;
    };
    auto fail = [&](int r, const char* prefix) -> bool {
        if (stream->_tooManyDroppedPackets && !stream->_drainedEarly) {
            stream->_drainedEarly = true;
            if (drainAll(/*skipRecent=*/true) && hasPicture) {
                return true;
            }
        }
        setDecodeError(r, prefix);
        return false;
    };

    // Begin reading from the newly seeked position, or from the packet that the decoder refused at the previous
    // request (Stream::_pendingPacket, see below): it is sent first, as the next packet of the stream (its checks
    // below were made when it was read, and it was counted by Stream::packetSent()).
    bool resendPending = Stream::hasPacket(stream->_pendingPacket);
    if (resendPending) {
        av_packet_move_ref(avPacket.pkt(), stream->_pendingPacket);
    }
    bool readAtEnd = false; // the demuxer was at the end of the file when the packet was read (readDecodePacket())
    while (resendPending || ((res = readDecodePacket(*stream, avPacket.pkt(), &readAtEnd)) >= 0)) {
        const bool resending = resendPending;
        resendPending = false;
        if (stream->_restartSingleThread) {
            return hasPicture; // decode() decodes again with 1 thread
        }
        if (!resending) {
            notePacketEnd(*stream, *avPacket.pkt());
        }

        if (avPacket->stream_index != stream->_idx) {
            continue;
        }

        // Send the packet, then fully drain any frames it produced. If the decoder's input
        // buffer is full it returns EAGAIN, which per the API contract means we must drain
        // output first and then resend the *same* packet (rather than dropping it).
        // The partial last packet of a truncated file (flagged as corrupt by the demuxer, which read it up to
        // the end of the file) is missing data: it is not decoded (an intra-only frame would decode from a
        // part of its data, and give different images in different orders), and the frames from there on
        // fail, sequentially and after a seek, as before (issue #134).
        // (A packet with a transport error that happens to be the last one of the file, e.g. a TS continuity
        // counter error in the last packet, is also taken as truncated: rare.)
        if (!resending && (avPacket->flags & AV_PKT_FLAG_CORRUPT) && readAtEnd) {
            const int64_t ts = PresentationTs(*avPacket.pkt());
            if (ts != int64_t(AV_NOPTS_VALUE)) {
                const int truncatedFrame = stream->ptsToFrame(ts);
                if ((stream->_truncatedFrame < 0) || (truncatedFrame < stream->_truncatedFrame)) {
                    stream->_truncatedFrame = truncatedFrame;
                }
            }
            continue;
        }
        // A keyframe after damage (long-GOP codecs): the damaged packets may have changed the state of the decoder
        // (e.g. a damaged packet parsed as a parameter set, or broken reordering), so that the frames after the
        // keyframe would not be output, or would differ from the frames decoded after a seek to it. Drain the
        // decoder (its frames before the keyframe are still used), and restart it at the keyframe, as after a
        // seek. A packet with a keyframe flag in damaged data (e.g. from a broken Matroska block header,
        // matroskadec.c:4319-4320) is not a real keyframe: the frames are only used again once the keyframe
        // decodes as a keyframe, without an error (Stream::verifyRestart()); otherwise the decoder restarts at the
        // next packet with the keyframe flag. If draining gives
        // the requested frame, or stops decoding, the keyframe is not sent (nor the other frames of the drain
        // used): the next requests that need more frames seek (Stream::_drainedEarly).
        // Not while the restart keyframe is not verified yet (Stream::_restartPts, see processDecodedFrame): with
        // B-frames, its frame is output after the next packets, which may also have the keyframe flag (e.g. in a MOV
        // without a sync-sample table, libavformat/mov.c:4947 in FFmpeg 9.0.2, or a Matroska block whose header is
        // damaged): the drain would give its frame, and then lose the decoder state that the next frames need, so
        // that the decoder restarted at a leading picture after the real keyframe (issue #441).
        // After a restart whose frame the decoder held back, the decoder is not restarted at the next keyframes (see
        // Stream::settleRestart()).
        const bool restartKey = !resending && !decodeAsIntraOnly && stream->_tainted && (avPacket->flags & AV_PKT_FLAG_KEY) &&
                                !stream->_verifyNextPacket && (stream->_restartPts == int64_t(AV_NOPTS_VALUE));
        if (restartKey && !stream->skipRestartAfterHeldBack()) {
            const bool stop = drainAll(/*skipRecent=*/false);
            if (stream->_restartSingleThread) {
                return hasPicture; // (a frame with film grain of a watched stream: decode() decodes again with 1 thread)
            }
            flushDecoder(stream);
            // The frames of the packets from here on are used once this keyframe decodes cleanly (see
            // Stream::verifyRestart(); the tainted PTS are kept until the next seek), unless the drain verified
            // the previous restart.
            if (stream->positionTaint()) {
                stream->_awaitRestartFrame = stream->_tainted;
            } else {
                stream->_verifyNextPacket = stream->_tainted;
            }
            stream->_recentPts.clear();
            if (stop) {
                stream->_drainedEarly = true;
                return hasPicture;
            }
        }
        if (!resending) {
            stream->packetSent(*avPacket.pkt(), frameThreadsActive ? (std::max)(1, stream->_codecContext->thread_count) : 1);
            stream->attachPalette(avPacket.pkt());
        }
        res = avcodec_send_packet(stream->_codecContext, avPacket.pkt());
        if ((res >= 0) && !decodeAsIntraOnly) {
            // Long-GOP codecs (decoded with 1 thread after damage, see noteDamage): an accepted packet ends a
            // run of damaged packets, also if its frame is not output (e.g. the H.264 decoder only outputs the
            // frames after a restart once recovered, libavcodec/h264_slice.c:1374-1384), so that the bound
            // (kMaxDroppedPacketsPerDecode) does not depend on what the decoder outputs, which depends on the read
            // order.
            droppedPackets = 0;
        }
        if (skipInvalidData(res, avPacket.pkt())) {
            res = 0; // the packet is dropped: drain the frames of the previous packets
        } else if ((res < 0) && (res != AVERROR(EAGAIN))) {
            return fail(res, "FFmpeg Reader Failed to decode packet: ");
        }

        int drained = drainDecoder();
        if (drained < 0) {
            return fail(drained, "FFmpeg Reader Failed to decode packet: ");
        }
        if (drained == 1) {
            if (res == AVERROR(EAGAIN)) {
                // The drain gave the requested frame, but the packet was not accepted: keep it for the next request,
                // which sends it before reading the next one (a seek drops it, Stream::resetSeekState()). It was
                // lost before, and the frames that reference it decoded wrong until the next keyframe (issue #159).
                // E.g. VP9 with frame threads: the decoder splits a superframe (a hidden alt-ref frame and a shown
                // frame) into two packets with its vp9_superframe_split bitstream filter (FFCodec.bsfs,
                // libavcodec/vp9.c:1934 in FFmpeg 9.0.2, 1927 in 8.0). Its frame threads take one packet per thread
                // and return a frame once every thread has one (ff_thread_receive_frame(), libavcodec/
                // pthread_frame.c:565-603), so the bitstream filter may still hold the shown frame when the next
                // packet is sent: the decoder takes that one first and keeps the sent packet in its input buffer
                // (ff_decode_get_packet(), libavcodec/decode.c:268-283), until a later avcodec_receive_frame().
                // A packet sent before that is refused with AVERROR(EAGAIN) (avcodec_send_packet(), decode.c:
                // 745-747), and the frame of the drain may then be the requested one.
                av_packet_move_ref(stream->_pendingPacket, avPacket.pkt());
            }
            return hasPicture;
        }

        if (res == AVERROR(EAGAIN)) {
            // The packet was not accepted before; resend it now that output has been drained.
            res = avcodec_send_packet(stream->_codecContext, avPacket.pkt());
            if (skipInvalidData(res, avPacket.pkt())) {
                res = 0;
            } else if (res < 0) {
                return fail(res, "FFmpeg Reader Failed to decode packet: ");
            }
            drained = drainDecoder();
            if (drained < 0) {
                return fail(drained, "FFmpeg Reader Failed to decode packet: ");
            }
            if (drained == 1) {
                return hasPicture;
            }
        }
    }

    // Check for any read failures
    if (res < 0 && res != AVERROR_EOF) {
        setDecodeError(res, "FFmpeg Reader Failed to read frame: ");
        return false;
    }

    // Flush the decoder of remaining frames by sending a NULL packet (enter draining mode).
    if (res == AVERROR_EOF) {
        // (With frame threads, the error of a damaged packet may come here: the decoder is then draining.)
        res = avcodec_send_packet(stream->_codecContext, nullptr);
        if ((res < 0) && (res != AVERROR_EOF) && !skipInvalidData(res, nullptr)) {
            return fail(res, "FFmpeg Reader Failed to flush the decoder of remaining frames: ");
        }

        int drained = drainDecoder();
        if (drained < 0) {
            return fail(drained, "FFmpeg Reader Failed to flush the decoder of remaining frames: ");
        }
        if (drained == 1) {
            return hasPicture;
        }

        // The decoder is drained: the last decoded frame is displayed until the end of the
        // stream (which may be later than that frame, e.g. if the stream duration is longer).
        // But not at or after the truncated packet of a truncated file: the frames from there on fail.
        // A demuxer may also drop the partial last packet of a truncated file without an error, e.g. Matroska (n8.0
        // libavformat/matroskadec.c:1099-1104, 1534-1551, 901-902): if the packets of all the streams end more than one
        // frame (a duration may be rounded up) before the end of the movie, the frames after them fail too. Not with an
        // end estimated from the bit rate, or timestamp discontinuities (MPEG-TS flags the partial packet instead).
        const int64_t lastFrame = stream->_frames - 1;
        if ((_packetsEnd != int64_t(AV_NOPTS_VALUE)) && !HasTsDiscontinuities(_context) &&
            (_context->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE) && (lastFrame > 0) &&
            (lastFrame <= std::numeric_limits<int>::max())) {
            // Compared in int64, in the time base of stream, before narrowing to a frame (ES.46)
            const int64_t endPts = av_rescale_q_rnd(_packetsEnd, AV_TIME_BASE_Q, stream->_avstream->time_base,
                                                    AVRounding(AV_ROUND_NEAR_INF | AV_ROUND_PASS_MINMAX));
            if ((endPts >= stream->_startPTS) && (endPts < stream->frameToPts(int(lastFrame)))) {
                const int missingFrom = stream->ptsToFrame(endPts); // in [0, lastFrame]
                if ((missingFrom < lastFrame) && ((stream->_truncatedFrame < 0) || (missingFrom < stream->_truncatedFrame))) {
                    stream->_truncatedFrame = missingFrom;
                }
            }
        }
        if ((stream->_truncatedFrame >= 0) && (frame >= stream->_truncatedFrame)) {
            setDecodeError("the file is truncated", "FFmpeg Reader: ");
            return false;
        }
        if (!decodeAsIntraOnly && stream->_tainted) {
            // Long-GOP codecs: the stream ends in damage (no clean keyframe after it): the frames after the last
            // clean one fail, as the reader did before (it failed at the first damaged packet), whatever the read
            // order (holding the last clean frame would depend on whether it was decoded before the damage).
            stream->_endTainted = true;
            stream->_reachedEnd = !Stream::hasFrame(held); // (e.g. a damaged first keyframe, see decode())
            setDecodeError(stream->_invalidDataSkipped ? stream->_invalidDataSkipped : AVERROR_INVALIDDATA, "FFmpeg Reader Failed to decode packet: ");
            return false;
        }
        if (Stream::hasFrame(held)) {
            stream->_heldFrameIsLast = true;
            if (!canHoldFrame(held)) {
                return false;
            }
            return imageConvert(stream, held, avFrameOut);
        }
        stream->_reachedEnd = true;
        markOnlyDamaged(); // e.g. a file damaged up to its end
    }

    return hasPicture;
}

bool
FFmpegFile::imageConvert(Stream* stream, AVFrame* avFrameIn, AVFrame* avFrameOut)
{
    if (!avFrameIn || !avFrameOut) {
        setDecodeError("mov64Reader no input or output frame provided for conversion");
        return false;
    }

    AVPixelFormat dstPixFmt = (AVPixelFormat)avFrameOut->format;
    AVPixelFormat srcPixFmt = (AVPixelFormat)avFrameIn->format;

    avFrameOut->pts = avFrameIn->pts;
    avFrameOut->pkt_dts = avFrameIn->pkt_dts;
    avFrameOut->duration = avFrameIn->duration;

    if (!avFrameOut->data[0]) {
        int res = av_image_alloc(avFrameOut->data, avFrameOut->linesize, avFrameOut->width, avFrameOut->height, dstPixFmt, 32);
        if (res <= 0) {
            setDecodeError(res, "FFmpeg Reader Output frame allocation failed during format conversion");
            return false;
        }
    }

    SwsContext* context = stream->getConvertCtx(
        srcPixFmt,
        avFrameIn->width,
        avFrameIn->height,
        avFrameIn->color_range,
        avFrameIn->colorspace,
        dstPixFmt,
        avFrameOut->width,
        avFrameOut->height);

    // Scale if any of the decoding path has provided a convert
    // context. Otherwise, no scaling/conversion is required after
    // decoding the frame.
    if (context) {
        sws_scale(
            context,
            avFrameIn->data,
            avFrameIn->linesize,
            0,
            avFrameIn->height,
            avFrameOut->data,
            avFrameOut->linesize);
        if ((stream->_convertCtxWhite16 != kWhite16) || (stream->_convertCtxOpaque16 != kWhite16)) {
            ScaleToWhite16(avFrameOut, stream->_convertCtxWhite16, stream->_convertCtxOpaque16);
        }
    } else {
        return false;
    }

    return true;
}

bool
FFmpegFile::getFPS(double& fps,
                   unsigned streamIdx)
{
    if (streamIdx >= _streams.size()) {
        return false;
    }

    // get the stream
    Stream* stream = _streams[streamIdx].get();
    // guard against division by zero
    assert(stream->_fpsDen);
    fps = stream->_fpsDen ? ((double)stream->_fpsNum / stream->_fpsDen) : stream->_fpsNum;

    return true;
}

std::size_t
FFmpegFile::getDecodeBufferSize(int streamIndex) const
{
    const Stream* stream = getStream(streamIndex);
    const int size = stream ? av_image_get_buffer_size(stream->_outputPixelFormat, stream->_width, stream->_height, 1) : 0;

    return (size > 0) ? std::size_t(size) : 0;
}

// get stream information
bool
FFmpegFile::getInfo(int streamIndex,
                    int& width,
                    int& height,
                    double& aspect,
                    int& frames) const
{
    // set by the constructor only: no lock needed
    const Stream* stream = getStream(streamIndex);
    if (!stream) {
        return false;
    }
    width = stream->_width;
    height = stream->_height;
    aspect = stream->_aspect;
    frames = (int)stream->_frames;

    return true;
}

FFmpegFileManager::FFmpegFileManager()
    : _files()
    , _lock()
{
}

FFmpegFileManager::~FFmpegFileManager()
{
    // shared_ptr entries free their FFmpegFile when the map is cleared.
    _files.clear();
}

void
FFmpegFileManager::init()
{
    _lock = std::make_unique<FFmpegFile::Mutex>();
}

void
FFmpegFileManager::clear(void const* plugin)
{
    // The files are destroyed (avformat_close_input(), decoder threads joined) after the lock is released, so that
    // other instances don't wait for it (CP.43). Any FFmpegFile still referenced by a concurrent caller stays alive
    // until that caller releases its shared_ptr.
    std::list<std::shared_ptr<FFmpegFile>> files;
    {
        assert(_lock);
        FFmpegFile::AutoMutex guard(*_lock);
        FilesMap::iterator found = _files.find(plugin);
        if (found != _files.end()) {
            files.swap(found->second);
            _files.erase(found);
        }
    }
}

std::shared_ptr<FFmpegFile>
FFmpegFileManager::find(void const* plugin,
                        const string& filename,
                        bool applyFilmGrain,
                        std::shared_ptr<FFmpegFile>& evicted) const
{
    FilesMap::iterator found = _files.find(plugin);
    if (found != _files.end()) {
        for (std::list<std::shared_ptr<FFmpegFile>>::iterator it = found->second.begin(); it != found->second.end(); ++it) {
            if ((*it)->getFilename() == filename) {
                // (a file opened with the other Apply Film Grain setting is closed: its decoders synthesize the grain
                // or not, see OpenVideoDecoder())
                if ((*it)->isInvalid() || ((*it)->getApplyFilmGrain() != applyFilmGrain)) {
                    evicted = std::move(*it);
                    found->second.erase(it);
                    break;
                } else {
                    return *it;
                }
            }
        }
    }

    return nullptr;
}

std::shared_ptr<FFmpegFile>
FFmpegFileManager::get(void const* plugin,
                       const string& filename,
                       bool applyFilmGrain) const
{
    if (filename.empty() || !plugin) {
        return nullptr;
    }
    std::shared_ptr<FFmpegFile> evicted; // destroyed after the lock is released (declared before guard)
    assert(_lock);
    FFmpegFile::AutoMutex guard(*_lock);

    return find(plugin, filename, applyFilmGrain, evicted);
}

std::shared_ptr<FFmpegFile>
FFmpegFileManager::getOrCreate(void const* plugin,
                               const string& filename,
                               bool applyFilmGrain) const
{
    if (filename.empty() || !plugin) {
        return nullptr;
    }
    std::shared_ptr<FFmpegFile> evicted; // destroyed after the lock is released (declared before guard)
    assert(_lock);
    FFmpegFile::AutoMutex guard(*_lock);
    if (std::shared_ptr<FFmpegFile> file = find(plugin, filename, applyFilmGrain, evicted)) {
        return file;
    }

    std::shared_ptr<FFmpegFile> file = std::make_shared<FFmpegFile>(filename, applyFilmGrain);
    _files[plugin].push_back(file);

    return file;
}
