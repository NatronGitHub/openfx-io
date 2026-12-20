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
 * OFX ffmpegReader plugin.
 * Reads a video input file using the libav library.
 *
 * Synced with mov64Reader 11.1v3
 *
 * BUGS:
 * - The last frames from long-GOP mp4 don't read, see:
 *   - https://github.com/NatronGitHub/Natron/issues/241
 *   - https://github.com/NatronGitHub/Natron/issues/231
 * - MPEG1 files cannot be read, for example
 *   - https://github.com/NatronGitHub/Natron-Tests/raw/3332d1f43407558e1033a504244a9fe36e15cfd2/TestReadMPEG1/input.mpg
 *   - http://devernay.free.fr/vision/diffprop/herve3d.mpg
 *   This was already true before the 11.1v3 sync (e.g. at commit 4d0d3a5).
 */

#if (defined(_STDINT_H) || defined(_STDINT_H_) || defined(_MSC_STDINT_H_)) && !defined(UINT64_C)
#warning "__STDC_CONSTANT_MACROS has to be defined before including <stdint.h>, this file will probably not compile."
#endif
#ifndef __STDC_CONSTANT_MACROS
#define __STDC_CONSTANT_MACROS // ...or stdint.h wont' define UINT64_C, needed by libavutil
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <sstream>
#ifdef DEBUG
#include <cstdio>
#define DBG(x) x
#else
#define DBG(x) (void)0
#endif

#include "IOUtility.h"

#include "FFmpegFile.h"
#include "GenericOCIO.h"
#include "GenericReader.h"
#include "ofxsCopier.h"

using namespace OFX;
using namespace OFX::IO;

using std::string;
using std::stringstream;
using std::vector;

OFXS_NAMESPACE_ANONYMOUS_ENTER

#define kPluginName "ReadFFmpeg"
#define kPluginGrouping "Image/Readers"
#define kPluginDescription "Read video using FFmpeg.\n"                                                                                                 \
                           "All formats supported by FFmpeg should be supported, but there may be issues "                                              \
                           "with some non-conform files. In this case, it is recommended to transcode the "                                             \
                           "video to a digital intermediate format, which is more suitable for grading, "                                               \
                           "compositing and video editing.\n"                                                                                           \
                           "This can be done using the ffmpeg command-line tool, by following the "                                                     \
                           "instructions at (https://trac.ffmpeg.org/wiki/Encode/VFX).\n"                                                               \
                           "Note that some format/codec combinations (eg AVI containing H264, MPEG-1 Video or MPEG-2 Video) do not support timestamps " \
                           "and must be moved to another container (e.g., MOV)."

#define kPluginIdentifier "fr.inria.openfx.ReadFFmpeg"
#define kPluginVersionMajor 1 // Incrementing this number means that you have broken backwards compatibility of the plug-in.
#define kPluginVersionMinor 2 // Increment this when you have fixed a bug or made it faster.
#define kPluginEvaluation 0

// Deprecated parameter, for backward compatibility
#define kParamMaxRetries "maxRetries"

#define kParamFirstTrackOnly "firstTrackOnly"
#define kParamFirstTrackOnlyLabelAndHint "First Track Only", "Causes the reader to ignore all but the first video track it finds in the file. This should be selected in a multiview project if the file happens to contain multiple video tracks that don't correspond to different views."

#define kParamColorMatrix "ycbcrMatrix"
#define kParamColorMatrixLabel "YCbCr Matrix"
#define kParamColorMatrixHint                                                                                                  \
    "The Y'CbCr matrix used to convert the Y'CbCr video to RGB (RGB video is not converted).\n"                                  \
    "Auto uses the matrix the file is tagged with (e.g. the H.264/HEVC VUI, the ProRes frame header, or the QuickTime 'colr' " \
    "atom or Matroska Colour element), as ffprobe shows it in color_space: BT.709, BT.601 (bt470bg, smpte170m), BT.2020 "    \
    "(bt2020nc, bt2020c: converted as bt2020nc), FCC or SMPTE 240M. An untagged file uses Rec. 709 from 720 lines, else "    \
    "Rec. 601 (always Rec. 601 for MJPEG)."
#define kParamColorMatrixOptionAuto "Auto", "The matrix the file is tagged with, else the usual one for the picture size.", "auto"
#define kParamColorMatrixOptionRec601 "Rec. 601", "ITU-R BT.601 (SD video, JPEG).", "rec601"
#define kParamColorMatrixOptionRec709 "Rec. 709", "ITU-R BT.709 (HD video).", "rec709"
#define kParamColorMatrixOptionRec2020 "Rec. 2020", "ITU-R BT.2020 non-constant luminance (UHD and HDR video).", "rec2020"

#define kParamColorRange "ycbcrRange"
#define kParamColorRangeLabel "YCbCr Range"
#define kParamColorRangeHint                                                                                                \
    "The range of the Y'CbCr values of the video (RGB video is always full range).\n"                                         \
    "Auto uses the range the file is tagged with, as ffprobe shows it in color_range (tv: video range, pc: full range). An " \
    "untagged file is in video range, except for the full range (yuvj) pixel formats, e.g. of MJPEG."
#define kParamColorRangeOptionAuto "Auto", "The range the file is tagged with, else video range.", "auto"
#define kParamColorRangeOptionVideo "Video", "Video (legal, limited) range: 16-235 in 8 bits (64-940 in 10 bits) for Y'.", "video"
#define kParamColorRangeOptionFull "Full", "Full range: 0-255 in 8 bits (0-1023 in 10 bits).", "full"

#define kParamApplyFilmGrain "applyFilmGrain"
#define kParamApplyFilmGrainLabel "Apply Film Grain"
// (FFmpeg n9.1: H.274 synthesis only for model 0 on 8-bit 4:2:0, libavcodec/h274.h:39-42; the HEVC and VVC decoders
// skip a set that av_film_grain_params_select() does not match to the frame, its bit depth, range and colour
// description among others, libavutil/film_grain_params.c:53-80, libavcodec/hevc/hevcdec.c:3554-3558,
// vvc/dec.c:777-785; H.264 does not match its set, h264_slice.c:527-541)
#define kParamApplyFilmGrainHint                                                                                          \
    "Adds the film grain that the stream carries (AV1 film grain, or H.274 film grain characteristics in H.264, HEVC or " \
    "VVC), as the decoder synthesizes it (FFmpeg synthesizes H.274 film grain only for model 0 on 8-bit 4:2:0 video, "    \
    "and its HEVC and VVC decoders skip a film grain set whose colour description doesn't match the frame's). When "      \
    "unchecked, the frames are decoded without the grain, if the decoder can export it instead (one that can't, e.g. "    \
    "libaom-av1, still adds it), e.g. to add it back after compositing. File Info says whether the first frame has film " \
    "grain, and whether it is applied; Probe Film Grain scans the whole stream. With FFmpeg 8.0.1 to 8.0.3, 8.1 to "      \
    "8.1.3 and 9.0 to 9.0.2, whose H.264 decoder outputs wrong frames for film grain that it can't synthesize when it "   \
    "decodes on several threads, an H.264 stream is decoded on one thread (slower) from its first frame that has film "   \
    "grain, while Apply Film Grain is checked."

#define kParamProbeFilmGrain "probeFilmGrain"
#define kParamProbeFilmGrainLabel "Probe Film Grain"
#define kParamProbeFilmGrainHint                                                                                          \
    "Decodes every frame of the stream twice, without and with the grain (with decoders of their own: renders are not "   \
    "affected), and shows in File Info which frames carry film grain, its model (AV1 or H.274), and whether the decoder " \
    "synthesizes it. The film grain may start after the first frame, e.g. after a title. This may take twice as long as " \
    "decoding the whole file, and can only be cancelled from the host's progress window: a host without one can't "       \
    "cancel it. With FFmpeg 8.0.1 to 8.0.3, 8.1 to 8.1.3 and 9.0 to 9.0.2, it decodes H.264 on one thread (slower), "     \
    "since their H.264 decoder outputs wrong frames on several threads for film grain that it can't synthesize."

#define kParamTimecode "timecode"
#define kParamTimecodeLabel "Start Timecode"
#define kParamTimecodeHint                                                                                                  \
    "Set when the file name changes (read-only): the timecode of the first frame of the file, as the file has it (e.g. "   \
    "the tmcd track of a QuickTime file, or the timecode of a Matroska or MXF file), as ffprobe shows it in the timecode " \
    "tag of the video stream or of the file. Empty if the file has none, or if the file name has not changed since the "  \
    "project was saved by a version of the reader without this parameter."

#define kParamFileInfo "fileInfo"
#define kParamFileInfoLabel "File Info..."
#define kParamFileInfoHint                                                                                                \
    "Shows the properties of the file: its container and duration; the codec, profile, pixel format, colour tags, field " \
    "order and frame rate of each stream; the frame count and the Start Timecode; the film grain (of the first frame, "   \
    "or of every frame after Probe Film Grain); and the metadata of the file."

#define kParamFrameInfo "frameInfo"
#define kParamFrameInfoLabel "Frame Info..."
#define kParamFrameInfoHint                                                                                              \
    "Shows the properties of the frame at the current time, which it decodes: its timecode, computed from the Start "    \
    "Timecode and the frame rate (with drop-frame), and the timecodes the frame carries (SMPTE 12M or MPEG-2 GOP); its " \
    "picture type, keyframe and interlaced flags and field order; its PTS and DTS; and the decode flags (e.g. a frame "  \
    "whose damage the decoder concealed). It decodes the frame of the first view, as a render does."

#define kParamLibraryInfo "libraryInfo"
#define kParamLibraryInfoLabel "FFmpeg Info...", "Display information about the underlying library."

#define kSupportsRGBA true
#define kSupportsRGB true
#define kSupportsXY false
#define kSupportsAlpha false
#define kSupportsTiles false

class ReadFFmpegPlugin
    : public GenericReaderPlugin {
    FFmpegFileManager& _manager;
    BooleanParam* _firstTrackOnly;
    ChoiceParam* _colorMatrix;
    ChoiceParam* _colorRange;
    BooleanParam* _applyFilmGrain;
    // The last Probe Film Grain result (instanceChanged only), and its file
    string _filmGrainScanFile;
    FFmpegFile::FilmGrainScan _filmGrainScan;
    StringParam* _timecode;

public:
    ReadFFmpegPlugin(FFmpegFileManager& manager, OfxImageEffectHandle handle, const vector<string>& extensions);

    virtual ~ReadFFmpegPlugin();

    virtual void changedParam(const InstanceChangedArgs& args, const string& paramName) OVERRIDE FINAL;

    // value of kParamOnMissingFrame at the given time
    MissingEnum getMissingFrame(OfxTime time) const;

    // whether FFmpegFile::decode() should load the nearest frame if the frame is missing
    static bool loadNearestFrame(MissingEnum missingFrame);

    /**
     * @brief Restore any state from the parameters set
     * Called from createInstance() and changedParam() (via changedFilename()), must restore the
     * state of the Reader, such as Choice param options, data members and non-persistent param values.
     * We don't do this in the ctor of the plug-in since we can't call virtuals yet.
     * Any derived implementation must call GenericReaderPlugin::restoreStateFromParams() first
     **/
    virtual void restoreStateFromParams() OVERRIDE FINAL;
    virtual void checkChoiceParams(double time) OVERRIDE FINAL;
    // the Color Matrix and Color Range of file: their options, or Auto for a value out of range (checkChoiceParams())
    void setColorOverrides(FFmpegFile& file) const;

private:
    // Sets the Start Timecode param from the file (see ReadFFmpeg.cpp)
    void refreshTimecode();
    // The Probe Film Grain button (see ReadFFmpeg.cpp)
    void probeFilmGrain(double time);

    // The File Info and Frame Info texts of the file at the time (see ReadFFmpeg.cpp)
    string fileInfo(double time);
    string frameInfo(double time);
    // The open file at the time, or nullptr with *error set (what names the text, e.g. "file info")
    std::shared_ptr<FFmpegFile> fileAtTime(double time, const char* what, string* filename, string* error);

    // The open file of this instance with that name, opened with the Apply Film Grain setting (which does not animate)
    std::shared_ptr<FFmpegFile> openFile(const string& filename) const
    {
        return _manager.getOrCreate(this, filename, _applyFilmGrain->getValue());
    }

    // The stream of a view: the view, or the first stream if kParamFirstTrackOnly (which does not animate)
    int streamIndexForView(int view) const
    {
        return _firstTrackOnly->getValue() ? 0 : view;
    }

    virtual bool isVideoStream(const string& filename) OVERRIDE FINAL;

    /**
     * @brief Called when the input image/video file changed.
     *
     * returns true if file exists and parameters successfully guessed, false in case of error.
     *
     * This function is only called once: when the filename is first set.
     *
     * Besides returning colorspace, premult, components, and componentcount, if it returns true
     * this function may also set extra format-specific parameters using Param::setValue.
     * The parameters must not be animated, since their value must remain the same for a whole sequence.
     *
     * You shouldn't do any strong processing as this is called on the main thread and
     * the getRegionOfDefinition() and  decode() should open the file in a separate thread.
     *
     * The colorspace may be set if available, else a default colorspace is used.
     *
     * You must also return the premultiplication state and pixel components of the image.
     * When reading an image sequence, this is called only for the first image when the user actually selects the new sequence.
     **/
    virtual bool guessParamsFromFilename(const string& filename, string* colorspace, PreMultiplicationEnum* filePremult, PixelComponentEnum* components, int* componentCount) OVERRIDE FINAL;
    virtual void decode(const string& filename, OfxTime time, int view, const OfxRectI& renderWindow, const OfxPointD& renderScale, float* pixelData, const OfxRectI& bounds, PixelComponentEnum pixelComponents, int pixelComponentCount, int rowBytes) OVERRIDE FINAL;
    virtual bool getSequenceTimeDomain(const string& filename, OfxRangeI& range) OVERRIDE FINAL;
    virtual bool getFrameBounds(const string& filename, OfxTime time, int view, OfxRectI* bounds, OfxRectI* format, double* par, string* error, int* tile_width, int* tile_height) OVERRIDE FINAL;
    virtual bool getFrameRate(const string& filename, double* fps) const OVERRIDE FINAL;
    virtual string getPersistentWarning(const string& filename, double time) const OVERRIDE FINAL;
};

ReadFFmpegPlugin::ReadFFmpegPlugin(FFmpegFileManager& manager,
                                   OfxImageEffectHandle handle,
                                   const vector<string>& extensions)
    : GenericReaderPlugin(handle, extensions, kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha, kSupportsTiles, false)
    , _manager(manager)
    , _firstTrackOnly(NULL)
    , _colorMatrix(NULL)
    , _colorRange(NULL)
    , _applyFilmGrain(NULL)
    , _filmGrainScanFile()
    , _filmGrainScan()
    , _timecode(NULL)
{
    // also on the instance: Resolve and Nuke ignore it on the descriptor (see describe)
    setSequentialRender(eSequentialRenderIfPossible);
    _firstTrackOnly = fetchBooleanParam(kParamFirstTrackOnly);
    assert(_firstTrackOnly);
    _colorMatrix = fetchChoiceParam(kParamColorMatrix);
    _colorRange = fetchChoiceParam(kParamColorRange);
    assert(_colorMatrix && _colorRange);
    _applyFilmGrain = fetchBooleanParam(kParamApplyFilmGrain);
    assert(_applyFilmGrain);
    _timecode = fetchStringParam(kParamTimecode);
    assert(_timecode);
    int originalFrameRangeMin, originalFrameRangeMax;
    _originalFrameRange->getValue(originalFrameRangeMin, originalFrameRangeMax);
    if (originalFrameRangeMin == 0) {
        // probably a buggy instance from before Jan 19 2015, where 0 is the first frame
        _originalFrameRange->setValue(originalFrameRangeMin + 1, originalFrameRangeMax + 1);
        int timeOffset;
        _timeOffset->getValue(timeOffset);
        _timeOffset->setValue(timeOffset - 1);
    }
}

ReadFFmpegPlugin::~ReadFFmpegPlugin()
{
    // Close the files of this instance (their AVFormatContext, decoder and frames) now: the manager belongs to the
    // factory, which outlives every instance (kOfxActionUnload: "all instances of a plugin have been destroyed"), and
    // is keyed by this address, which a later instance may reuse (issue #290).
    _manager.clear(this);
}

void
ReadFFmpegPlugin::checkChoiceParams(double time)
{
    // (read as setColorOverrides() reads them)
    checkChoiceValue(*this, *_colorMatrix, _colorMatrix->getValue());
    checkChoiceValue(*this, *_colorRange, _colorRange->getValue());
    GenericReaderPlugin::checkChoiceParams(time);
}

void
ReadFFmpegPlugin::setColorOverrides(FFmpegFile& file) const
{
    const FFmpegFile::ColorMatrixEnum colorMatrix = ofxsChoiceToEnum(_colorMatrix->getValue(), FFmpegFile::eColorMatrixRec2020).value_or(FFmpegFile::eColorMatrixAuto);
    const FFmpegFile::ColorRangeEnum colorRange = ofxsChoiceToEnum(_colorRange->getValue(), FFmpegFile::eColorRangeFull).value_or(FFmpegFile::eColorRangeAuto);
    file.setColorOverrides(colorMatrix, colorRange);
}

/**
 * @brief Restore any state from the parameters set
 * Called from createInstance() and changedParam() (via changedFilename()), must restore the
 * state of the Reader, such as Choice param options, data members and non-persistent param values.
 * We don't do this in the ctor of the plug-in since we can't call virtuals yet.
 * Any derived implementation must call GenericReaderPlugin::restoreStateFromParams() first
 **/
void
ReadFFmpegPlugin::restoreStateFromParams()
{
    GenericReaderPlugin::restoreStateFromParams();
    //_manager.getOrCreate(this, filename);
}

GenericReaderPlugin::MissingEnum
ReadFFmpegPlugin::getMissingFrame(OfxTime time) const
{
    // kParamOnMissingFrame animates
    int v = _missingFrameParam->getValueAtTime(time);

    if ((v < eMissingPrevious) || (eMissingBlack < v)) {
        return eMissingError;
    }

    return (MissingEnum)v;
}

// FFmpegFile::decode() can only clamp a frame outside of the stream to its first
// or last frame ("load nearest"). GenericReader, for image sequences, searches
// for an existing file in one direction (previous or next) or both (nearest).
// For a video, the only missing frames are before the first frame or after the
// last one, so "Load nearest" is exact, but "Hold previous" before the first frame
// and "Load next" after the last frame also load the nearest (first or last)
// frame, where an image sequence would fail.
bool
ReadFFmpegPlugin::loadNearestFrame(MissingEnum missingFrame)
{
    switch (missingFrame) {
    case eMissingPrevious:
    case eMissingNext:
    case eMissingNearest:
        return true;
    case eMissingError:
    case eMissingBlack:
        break;
    }

    return false;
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
    // oss << LIBAVDEVICE_VERSION_MAJOR << '.' << LIBAVDEVICE_VERSION_MINOR << '.' << LIBAVDEVICE_VERSION_MICRO << " / ";
    // oss << avdevice_version() >> 16 << '.' << avdevice_version() >> 8 & 0xff << '.' << avdevice_version() & 0xff << std::endl;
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
ReadFFmpegPlugin::changedParam(const InstanceChangedArgs& args,
                               const string& paramName)
{
    if (paramName == kParamLibraryInfo) {
        sendMessage(Message::eMessageMessage, "", ffmpeg_versions());
    } else if (paramName == kParamFileInfo) {
        sendMessage(Message::eMessageMessage, "", fileInfo(args.time));
    } else if (paramName == kParamProbeFilmGrain) {
        probeFilmGrain(args.time);
    } else if (paramName == kParamFrameInfo) {
        sendMessage(Message::eMessageMessage, "", frameInfo(args.time));
    } else {
        GenericReaderPlugin::changedParam(args, paramName);
        if ((paramName == kOfxImageEffectFileParamName) && (args.reason != eChangeTime)) {
            refreshTimecode();
            // (the file may have been rewritten at the same path)
            _filmGrainScanFile.clear();
            _filmGrainScan = FFmpegFile::FilmGrainScan();
        }
    }
}

// The Start Timecode param shows the timecode of the file (FFmpegFile::getTimecode()), empty if it has none or cannot be
// opened. Set from instanceChanged only (paramSetValue "should only be called from within a kOfxActionInstanceChanged
// or interact action", openfx/include/ofxParam.h:1509), when the file name changes: the param is saved with the
// project.
void
ReadFFmpegPlugin::refreshTimecode()
{
    string filename;
    _fileParam->getValue(filename);
    string timecode;
    if (!filename.empty()) {
        auto file = openFile(filename);
        if (file && !file->isInvalid()) {
            timecode = file->getTimecode();
        }
    }
    string current;
    _timecode->getValue(current);
    if (timecode != current) {
        _timecode->setValue(timecode);
    }
}

// The Probe Film Grain button: scans the frames of the file at the time for film grain (FFmpegFile::scanFilmGrain()),
// with the host's progress window if it has one (ImageEffect::progressStart() does nothing without the progress suite,
// which an OFX 1.4 host may lack, and progressUpdate() then returns true), and shows File Info with the result, which
// File Info keeps for that file until the file name changes.
void
ReadFFmpegPlugin::probeFilmGrain(double time)
{
    string filename;
    string error;
    auto file = fileAtTime(time, "film grain", &filename, &error);
    if (!file) {
        sendMessage(Message::eMessageError, "", error);
        return;
    }
    FFmpegFile::FilmGrainScan scan;
    bool scanned = false;
    {
        progressStart("Probing the film grain of " + filename, kParamProbeFilmGrain);
        // (progressEnd() also if the scan throws)
        const ScopeExit endProgress([this] { progressEnd(); });
        scanned = file->scanFilmGrain(streamIndexForView(0), [this](double done) { return progressUpdate(done); }, &scan, &error);
    }
    if (!scanned) {
        sendMessage(Message::eMessageError, "", "Cannot probe the film grain of " + filename + ": " + error + '.');
        return;
    }
    // A cancelled or stopped probe does not replace the complete result of an earlier probe of the file
    const bool keep = (scan.cancelled || scan.failed) && (_filmGrainScanFile == filename) && !_filmGrainScan.cancelled && !_filmGrainScan.failed;
    if (keep) {
        sendMessage(Message::eMessageMessage, "", "The probe was " + string(scan.cancelled ? "cancelled" : "stopped by a read error") + ": File Info keeps the result of the previous complete probe.\n\n" + file->getFileInfo(&_filmGrainScan));
        return;
    }
    _filmGrainScanFile = filename;
    _filmGrainScan = scan;
    sendMessage(Message::eMessageMessage, "", file->getFileInfo(&_filmGrainScan));
}

// The File Info and Frame Info buttons (issue #520), as ReadOIIO's Image Info: the file at the time, and for Frame
// Info the frame that render() decodes at that time (the sequence time, see GenericReaderPlugin::getSequenceTime(), of
// the first stream, with the Missing Frame option), which it decodes (FFmpegFile::getFrameInfo()).
std::shared_ptr<FFmpegFile>
ReadFFmpegPlugin::fileAtTime(double time,
                             const char* what,
                             string* filename,
                             string* error)
{
    if ((getFilenameAtTime(time, filename) != kOfxStatOK) || filename->empty()) {
        stringstream ss;
        ss << "Cannot read the " << what << ": no file at frame " << displayFrame(*_outputClip, time) << '.';
        *error = ss.str();
        return nullptr;
    }
    auto file = openFile(*filename);
    if (!file) {
        *error = string("Cannot read the ") + what + ": cannot open " + *filename + '.';
        return nullptr;
    }
    if (file->isInvalid()) {
        *error = file->getFileInfo() + "Error: " + file->getError() + '\n';
        return nullptr;
    }

    return file;
}

string
ReadFFmpegPlugin::fileInfo(double time)
{
    string filename;
    string error;
    auto file = fileAtTime(time, "file info", &filename, &error);

    if (!file) {
        return error;
    }
    if (filename == _filmGrainScanFile) {
        return file->getFileInfo(&_filmGrainScan);
    }
    // the film grain of the first frame (read on a demuxer of its own, see FFmpegFile::scanFilmGrain())
    FFmpegFile::FilmGrainScan first;
    const bool scanned = file->scanFilmGrain(streamIndexForView(0), [](double) { return true; }, &first, &error, 1);

    return file->getFileInfo(scanned ? &first : nullptr);
}

string
ReadFFmpegPlugin::frameInfo(double time)
{
    string filename;
    string error;
    auto file = fileAtTime(time, "frame info", &filename, &error);
    if (!file) {
        return error;
    }
    stringstream at;
    at << " at frame " << displayFrame(*_outputClip, time);
    double sequenceTime;
    switch (getSequenceTime(time, &sequenceTime)) {
    case eGetSequenceTimeWithinSequence:
    case eGetSequenceTimeBeforeSequence:
    case eGetSequenceTimeAfterSequence:
        break;
    case eGetSequenceTimeBlack:
    case eGetSequenceTimeError:
        return "No frame of " + filename + at.str() + " (Before/After: black or error).";
    }
    // (as decode() does)
    setColorOverrides(*file);

    return "File: " + filename + '\n' + file->getFrameInfo(streamIndexForView(0), (int)sequenceTime, loadNearestFrame(getMissingFrame(time)));
}

/**
 * @brief Called when the input image/video file changed.
 *
 * returns true if file exists and parameters successfully guessed, false in case of error.
 *
 * This function is only called once: when the filename is first set.
 *
 * Besides returning colorspace, premult, components, and componentcount, if it returns true
 * this function may also set extra format-specific parameters using Param::setValue.
 * The parameters must not be animated, since their value must remain the same for a whole sequence.
 *
 * You shouldn't do any strong processing as this is called on the main thread and
 * the getRegionOfDefinition() and  decode() should open the file in a separate thread.
 *
 * The colorspace may be set if available, else a default colorspace is used.
 *
 * You must also return the premultiplication state and pixel components of the image.
 * When reading an image sequence, this is called only for the first image when the user actually selects the new sequence.
 **/
bool
ReadFFmpegPlugin::guessParamsFromFilename(const string& filename,
                                          string* colorspace,
                                          PreMultiplicationEnum* filePremult,
                                          PixelComponentEnum* components,
                                          int* componentCount)
{
    assert(colorspace && filePremult && components && componentCount);
    auto file = _manager.get(this, filename, _applyFilmGrain->getValue());
    if (!file) {
        // Clear all opened files by this plug-in since the user changed the selected file/sequence
        _manager.clear(this);
        file = openFile(filename);
    }

    if (!file || file->isInvalid()) {
        if (file) {
            // setPersistentMessage(Message::eMessageError, "", file->getError());
        } else {
            // setPersistentMessage(Message::eMessageError, "", "Cannot open file.");
        }

        return false;
    }

#ifdef OFX_IO_USING_OCIO
    // Unless otherwise specified, video files are assumed to be rec709.
    if (_ocio->hasColorspace("Rec709")) {
        // nuke-default
        *colorspace = "Rec709";
    } else if (_ocio->hasColorspace("nuke_rec709")) {
        // blender
        *colorspace = "nuke_rec709";
    } else if (_ocio->hasColorspace("Rec.709 - Full")) {
        // out_rec709full or "Rec.709 - Full" in aces 1.0.0
        *colorspace = "Rec.709 - Full";
    } else if (_ocio->hasColorspace("out_rec709full")) {
        // out_rec709full or "Rec.709 - Full" in aces 1.0.0
        *colorspace = "out_rec709full";
    } else if (_ocio->hasColorspace("rrt_rec709_full_100nits")) {
        // rrt_rec709_full_100nits in aces 0.7.1
        *colorspace = "rrt_rec709_full_100nits";
    } else if (_ocio->hasColorspace("rrt_rec709")) {
        // rrt_rec709 in aces 0.1.1
        *colorspace = "rrt_rec709";
    } else if (_ocio->hasColorspace("hd10")) {
        // hd10 in spi-anim and spi-vfx
        *colorspace = "hd10";
    }
    // The colorspace that WriteFFmpeg (or Nuke) wrote in the metadata of the file, if the OCIO config has it (the
    // muxers that store any metadata key keep it, e.g. Matroska and NUT, but not MOV and MP4, which only store the
    // known keys, unless the movflags option use_metadata_tags is set)
    const string fileColorspace = file->getColorspaceMetadata();
    if (!fileColorspace.empty() && _ocio->hasColorspace(fileColorspace.c_str())) {
        *colorspace = fileColorspace;
    }
#endif

    *componentCount = file->getNumberOfComponents();
    *components = (*componentCount > 3) ? ePixelComponentRGBA : ePixelComponentRGB;
    // FFmpeg's alpha is always straight (FFmpeg n9.0.2 libavutil/pixdesc.h:138-141).
    *filePremult = (*componentCount > 3) ? eImageUnPreMultiplied : eImageOpaque;

    return true;
} // ReadFFmpegPlugin::guessParamsFromFilename

bool
ReadFFmpegPlugin::isVideoStream(const string& filename)
{
    return !FFmpegFile::isImageFile(filename);
}

void
ReadFFmpegPlugin::decode(const string& filename,
                         OfxTime time,
                         int view,
                         const OfxRectI& renderWindow,
                         const OfxPointD& renderScale,
                         float* pixelData,
                         const OfxRectI& imgBounds,
                         PixelComponentEnum pixelComponents,
                         int pixelComponentCount,
                         int rowBytes)
{
    auto file = openFile(filename);

    if (file && file->isInvalid()) {
        setPersistentMessage(Message::eMessageError, "", file->getError());
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }
    // (the persistent message was set to getPersistentWarning(), or cleared, by GenericReaderPlugin::render())

    /// we only support RGB or RGBA output clip
    if ((pixelComponents != ePixelComponentRGB) && (pixelComponents != ePixelComponentRGBA) && (pixelComponents != ePixelComponentAlpha)) {
        // (kOfxStatFailed and a message, the code that the OFX spec lists for render, #494)
        persistentErrorAndThrow(*this, "ReadFFmpeg: can only read RGBA, RGB or Alpha images");
    }
    assert((pixelComponents == ePixelComponentRGB && pixelComponentCount == 3) || (pixelComponents == ePixelComponentRGBA && pixelComponentCount == 4) || (pixelComponents == ePixelComponentAlpha && pixelComponentCount == 1));

    /// blindly ignore the filename, we suppose that the file is the same than the file loaded in the changedParam
    if (!file) {
        setPersistentMessage(Message::eMessageError, "", filename + ": Missing frame");
        throwSuiteStatusException(kOfxStatFailed);

        return;
    }

    // the stream of the view, passed to each call: the file is shared by the renders of all the views (#291)
    const int streamIndex = streamIndexForView(view);
    // the params do not animate
    setColorOverrides(*file);

    int width, height, frames;
    double ap;
    file->getInfo(streamIndex, width, height, ap, frames);

    // wrong assert:
    // http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxImageEffectPropSupportsTiles
    //  "If a clip or plugin does not support tiled images, then the host should supply full RoD images to the effect whenever it fetches one."
    //  The renderWindow itself may or may not be the full image...
    // assert(kSupportsTiles || (renderWindow.x1 == 0 && renderWindow.x2 == width && renderWindow.y1 == 0 && renderWindow.y2 == height));

    // The decoded frame (top-down), and the part of the render window that it covers. The render window may be any
    // part of imgBounds (e.g. a few columns, or GenericReader's buffer for that window).
    const OfxRectI frameBounds = { 0, 0, width, height };
    // If the frame is smaller than the render window (the file changed since getFrameBounds()): black elsewhere.
    // The frame is decoded even if the render window is not in it, so that errors and missing frames are reported.
    OfxRectI frameWindow;
    const bool inFrame = clipToFile(renderWindow, frameBounds, pixelData, imgBounds, pixelComponentCount, eBitDepthFloat, rowBytes, &frameWindow);

    // not in FFmpeg Reader: initialize the output buffer
    // TODO: use avpicture_get_size? see WriteFFmpeg
    unsigned int numComponents = file->getNumberOfComponents();
    assert(numComponents == 3 || numComponents == 4);

    std::size_t sizeOfData = file->getSizeOfData();
    assert(sizeOfData == sizeof(unsigned char) || sizeOfData == sizeof(unsigned short));

    int srcRowBytes = width * numComponents * sizeOfData;
    const std::size_t bufferSize = file->getDecodeBufferSize(streamIndex);
    assert(bufferSize == (std::size_t)height * (std::size_t)srcRowBytes);

    RamBuffer bufferRaii(bufferSize);
    unsigned char* buffer = bufferRaii.getData();
    if (!buffer) {
        throwSuiteStatusException(kOfxStatErrMemory);

        return;
    }

    // Same semantics as GenericReaderPlugin::render() for an image sequence, where a frame is
    // missing if its file does not exist. Here, a frame is missing if it is outside of the movie:
    // - Error sets a persistent message and fails,
    // - Black throws MissingFrameBlackException: render() fills the output with transparent black,
    // - Previous/Next/Nearest load the nearest frame (see loadNearestFrame()).
    // A frame inside the movie is not missing, even in a timestamp gap of a variable frame rate
    // movie: it shows the previous frame, which is displayed at that time (as in players).
    // A frame inside the movie that fails to decode is an error, whatever the option, as an
    // existing file that cannot be read in an image sequence.
    // kParamOnMissingFrame animates: evaluate it at the render time, not at the sequence time.
    const MissingEnum missingFrame = getMissingFrame(getRenderTime());
    string error;
    bool decoded = false;
    try {
        // the error message of this frame (another render may decode another frame meanwhile)
        decoded = file->decode(this, streamIndex, (int)time, loadNearestFrame(missingFrame), buffer, &error);
        if (!decoded) {
            if (abort()) {
                // decode() probably exited because plugin was aborted
                return;
            }
        }
    } catch (const FFmpegFile::MissingFrameException& e) {
        // the frame is outside of the stream, and !loadNearestFrame(missingFrame)
        if (missingFrame == eMissingBlack) {
            throw MissingFrameBlackException();
        }
        error = e.what();
    } catch (const std::exception& e) {
        error = e.what();
    }
    if (decoded) {
        // outside of the try block, so that an OFX::Exception::Suite thrown by
        // convertDepthAndComponents() (e.g. kOfxStatErrMemory) reaches the host as is
        if (inFrame) {
            convertDepthAndComponents(buffer, frameWindow, renderScale, frameBounds, numComponents == 3 ? ePixelComponentRGB : ePixelComponentRGBA, sizeOfData == sizeof(unsigned char) ? eBitDepthUByte : eBitDepthUShort, srcRowBytes, pixelData, imgBounds, pixelComponents, rowBytes);
        }

        return;
    }
    if (error.empty()) {
        error = "Cannot decode frame";
    }
    setPersistentMessage(Message::eMessageError, "", filename + ": " + error);
    throwSuiteStatusException(kOfxStatFailed);
} // ReadFFmpegPlugin::decode

bool
ReadFFmpegPlugin::getSequenceTimeDomain(const string& filename,
                                        OfxRangeI& range)
{
    if (FFmpegFile::isImageFile(filename)) {
        range.min = range.max = 0.;

        return false;
    }

    int width, height, frames;
    double ap;
    auto file = openFile(filename);
    if (!file || file->isInvalid()) {
        range.min = range.max = 0.;

        return false;
    }
    // the time domain has no view: the first stream (the others match it, see CheckStreamPropertiesMatch())
    file->getInfo(/*streamIndex=*/0, width, height, ap, frames);

    range.min = 1;
    range.max = frames;

    return true;
}

bool
ReadFFmpegPlugin::getFrameRate(const string& filename,
                               double* fps) const
{
    assert(fps);

    auto file = openFile(filename);
    if (!file || file->isInvalid()) {
        return false;
    }

    bool gotFps = file->getFPS(*fps);

    return gotFps;
}

// The warning of the file (FFmpegFile::getWarning(), e.g. its alpha is read as opaque, #642)
string
ReadFFmpegPlugin::getPersistentWarning(const string& filename,
                                       double /*time*/) const
{
    auto file = openFile(filename);

    return (file && !file->isInvalid()) ? file->getWarning() : string();
}

bool
ReadFFmpegPlugin::getFrameBounds(const string& filename,
                                 OfxTime time,
                                 int view,
                                 OfxRectI* bounds,
                                 OfxRectI* format,
                                 double* par,
                                 string* error,
                                 int* tile_width,
                                 int* tile_height)
{
    assert(bounds && par);
    auto file = openFile(filename);
    if (!file || file->isInvalid()) {
        if (error && file) {
            *error = file->getError();
        }

        return false;
    }

    const int streamIndex = streamIndexForView(view);
    int width, height, frames;
    double ap;
    if (!file->getInfo(streamIndex, width, height, ap, frames)) {
        width = 0;
        height = 0;
        ap = 1.;
    }
    bounds->x1 = 0;
    bounds->x2 = width;
    bounds->y1 = 0;
    bounds->y2 = height;
    *format = *bounds;
    *par = ap;
    *tile_width = *tile_height = 0;

    return true;
}

class ReadFFmpegPluginFactory
    : public PluginFactoryHelper<ReadFFmpegPluginFactory> {
    std::unique_ptr<FFmpegFileManager> _manager;

public:
    ReadFFmpegPluginFactory(const string& id,
                            unsigned int verMaj,
                            unsigned int verMin)
        : PluginFactoryHelper<ReadFFmpegPluginFactory>(id, verMaj, verMin)
        , _manager()
    {
    }

    virtual void load() OVERRIDE FINAL;
    virtual void unload() OVERRIDE FINAL
    {
        _manager.reset(NULL);
        _extensions.clear();
    }

    virtual ImageEffect* createInstance(OfxImageEffectHandle handle, ContextEnum context) OVERRIDE FINAL;

    bool isVideoStreamPlugin() const { return true; }

    virtual void describe(ImageEffectDescriptor& desc) OVERRIDE FINAL;
    virtual void describeInContext(ImageEffectDescriptor& desc, ContextEnum context) OVERRIDE FINAL;

    vector<string> _extensions;
};

#if 0
static
vector<string> &
split(const string &s,
      char delim,
      vector<string> &elems)
{
    stringstream ss(s);
    string item;

    while ( std::getline(ss, item, delim) ) {
        elems.push_back(item);
    }

    return elems;
}

#endif

static std::list<string>&
split(const string& s,
      char delim,
      std::list<string>& elems)
{
    stringstream ss(s);
    string item;

    while (std::getline(ss, item, delim)) {
        elems.push_back(item);
    }

    return elems;
}

void
ReadFFmpegPluginFactory::load()
{
    requireSupportedFFmpegRuntime(kPluginIdentifier);
    // global data (kOfxActionLoad): the open files of the instances, destroyed at unload (the binary may stay in
    // memory, and be loaded again)
    av_log_set_level(AV_LOG_WARNING);
    _manager.reset(new FFmpegFileManager);
    _manager->init();

    _extensions.clear();
    std::list<string> extensionsl;
    const AVInputFormat* iFormat;
    void* i = 0;
    while ((iFormat = av_demuxer_iterate(&i))) {
        // DBG(std::printf("ReadFFmpeg: \"%s\", // %s (%s)\n", iFormat->extensions ? iFormat->extensions : iFormat->name, iFormat->name, iFormat->long_name));
        if (iFormat->extensions != NULL) {
            string extStr(iFormat->extensions);
            split(extStr, ',', extensionsl);
        }
        {
            // name's format defines (in general) extensions
            // require to fix extension in LibAV/FFMpeg to don't use it.
            string extStr(iFormat->name);
            split(extStr, ',', extensionsl);
        }
    }

    // Hack: Add basic video container extensions
    // as some versions of LibAV doesn't declare properly all extensions...
    // or there may be other well-known extensions (such as mts or m2ts)
    // extensionsl.push_back("pix"); // alias_pix (Alias/Wavefront PIX image)
    extensionsl.push_back("avi"); // AVI (Audio Video Interleaved)
    // extensionsl.push_back("bsa"); // bethsoftvid (Bethesda Softworks VID)
    // extensionsl.push_back("bik"); // bink (Bink)
    // extensionsl.push_back("cpk"); // film_cpk (Sega FILM / CPK)
    // extensionsl.push_back("cak"); // film_cpk (Sega FILM / CPK)
    // extensionsl.push_back("film"); // film_cpk (Sega FILM / CPK)
    // extensionsl.push_back("fli"); // flic (FLI/FLC/FLX animation)
    // extensionsl.push_back("flc"); // flic (FLI/FLC/FLX animation)
    // extensionsl.push_back("flx"); // flic (FLI/FLC/FLX animation)
    extensionsl.push_back("flv"); // flv (FLV (Flash Video))
    // extensionsl.push_back("ilbm"); // iff (IFF (Interchange File Format))
    // extensionsl.push_back("anim"); // iff (IFF (Interchange File Format))
    // extensionsl.push_back("mve"); // ipmovie (Interplay MVE)
    // extensionsl.push_back("lml"); // lmlm4 (raw lmlm4)
    extensionsl.push_back("mkv"); // matroska,webm (Matroska / WebM)
    extensionsl.push_back("mk3d"); // matroska,webm (Matroska / WebM)
    extensionsl.push_back("webm"); // matroska,webm (Matroska / WebM)
    extensionsl.push_back("mov"); // QuickTime / MOV
    extensionsl.push_back("mp4"); // MP4 (MPEG-4 Part 14)
    extensionsl.push_back("mpg"); // MPEG-1 Systems / MPEG program stream
    extensionsl.push_back("m2ts"); // mpegts (MPEG-TS (MPEG-2 Transport Stream))
    extensionsl.push_back("mts"); // mpegts (MPEG-TS (MPEG-2 Transport Stream))
    extensionsl.push_back("ts"); // mpegts (MPEG-TS (MPEG-2 Transport Stream))
    extensionsl.push_back("mxf"); // mxf (MXF (Material eXchange Format))
    extensionsl.push_back("ogv"); // ogv (Ogg Video)

    // remove audio and subtitle-only formats
    const char* extensions_denylist[] = {
        "aa", // aa (Audible AA format files)
        "aac", // aac (raw ADTS AAC (Advanced Audio Coding))
        "ac3", // ac3 (raw AC-3)
        "act", // act (ACT Voice file format)
        // "adf", // adf (Artworx Data Format)
        "adp", "dtk", // adp (ADP) Audio format used on the Nintendo Gamecube.
        "adx", // adx (CRI ADX) Audio-only format used in console video games.
        "aea", // aea (MD STUDIO audio)
        "afc", // afc (AFC) Audio format used on the Nintendo Gamecube.
        "aiff", // aiff (Audio IFF)
        "amr", // amr (3GPP AMR)
        // "anm", // anm (Deluxe Paint Animation)
        "apc", // apc (CRYO APC)
        "ape", "apl", "mac", // ape (Monkey's Audio)
        // "apng", // apng (Animated Portable Network Graphics)
        "aqt", "aqtitle", // aqtitle (AQTitle subtitles)
        // "asf", // asf (ASF (Advanced / Active Streaming Format))
        // "asf_o", // asf_o (ASF (Advanced / Active Streaming Format))
        "ass", // ass (SSA (SubStation Alpha) subtitle)
        "ast", // ast (AST (Audio Stream))
        "au", // au (Sun AU)
        // "avi", // avi (AVI (Audio Video Interleaved))
        "avr", // avr (AVR (Audio Visual Research)) Audio format used on Mac.
        // "avs", // avs (AVS)
        // "bethsoftvid", // bethsoftvid (Bethesda Softworks VID)
        // "bfi", // bfi (Brute Force & Ignorance)
        "bin", // bin (Binary text)
        // "bink", // bink (Bink)
        "bit", // bit (G.729 BIT file format)
        // "bmv", // bmv (Discworld II BMV)
        "bfstm", "bcstm", // bfstm (BFSTM (Binary Cafe Stream)) Audio format used on the Nintendo WiiU (based on BRSTM).
        "brstm", // brstm (BRSTM (Binary Revolution Stream)) Audio format used on the Nintendo Wii.
        "boa", // boa (Black Ops Audio)
        // "c93", // c93 (Interplay C93)
        "caf", // caf (Apple CAF (Core Audio Format))
        // "cavsvideo", // cavsvideo (raw Chinese AVS (Audio Video Standard))
        // "cdg", // cdg (CD Graphics)
        // "cdxl,xl", // cdxl (Commodore CDXL video)
        // "cine", // cine (Phantom Cine)
        // "concat", // concat (Virtual concatenation script)
        // "data", // data (raw data)
        "302", "daud", // daud (D-Cinema audio)
        // "dfa", // dfa (Chronomaster DFA)
        // "dirac", // dirac (raw Dirac)
        // "dnxhd", // dnxhd (raw DNxHD (SMPTE VC-3))
        "dsf", // dsf (DSD Stream File (DSF))
        // "dsicin", // dsicin (Delphine Software International CIN)
        "dss", // dss (Digital Speech Standard (DSS))
        "dts", // dts (raw DTS)
        "dtshd", // dtshd (raw DTS-HD)
        // "dv,dif", // dv (DV (Digital Video))
        "dvbsub", // dvbsub (raw dvbsub)
        // "dxa", // dxa (DXA)
        // "ea", // ea (Electronic Arts Multimedia)
        // "cdata", // ea_cdata (Electronic Arts cdata)
        "eac3", // eac3 (raw E-AC-3)
        "paf", "fap", "epaf", // epaf (Ensoniq Paris Audio File)
        "ffm", // ffm (FFM (FFserver live feed))
        "ffmetadata", // ffmetadata (FFmpeg metadata in text)
        // "flm", // filmstrip (Adobe Filmstrip)
        "flac", // flac (raw FLAC)
        // "flic", // flic (FLI/FLC/FLX animation)
        // "flv", // flv (FLV (Flash Video))
        // "flv", // live_flv (live RTMP FLV (Flash Video))
        // "4xm", // 4xm (4X Technologies)
        // "frm", // frm (Megalux Frame)
        "g722", "722", // g722 (raw G.722)
        "tco", "rco", "g723_1", // g723_1 (G.723.1)
        "g729", // g729 (G.729 raw format demuxer)
        // "gif", // gif (CompuServe Graphics Interchange Format (GIF))
        "gsm", // gsm (raw GSM)
        // "gxf", // gxf (GXF (General eXchange Format))
        // "h261", // h261 (raw H.261)
        // "h263", // h263 (raw H.263)
        // "h26l,h264,264,avc", // h264 (raw H.264 video)
        // "hevc,h265,265", // hevc (raw HEVC video)
        // "hls,applehttp", // hls,applehttp (Apple HTTP Live Streaming)
        // "hnm", // hnm (Cryo HNM v4)
        // "ico", // ico (Microsoft Windows ICO)
        // "idcin", // idcin (id Cinematic)
        // "idf", // idf (iCE Draw File)
        // "iff", // iff (IFF (Interchange File Format))
        "ilbc", // ilbc (iLBC storage)
        // "image2", // image2 (image2 sequence)
        "image2pipe", // image2pipe (piped image2 sequence)
        "alias_pix", // alias_pix (Alias/Wavefront PIX image)
        "brender_pix", // brender_pix (BRender PIX image)
        // "cgi", // ingenient (raw Ingenient MJPEG)
        "ipmovie", // ipmovie (Interplay MVE)
        "sf", "ircam", // ircam (Berkeley/IRCAM/CARL Sound Format)
        "iss", // iss (Funcom ISS)
        // "iv8", // iv8 (IndigoVision 8000 video)
        // "ivf", // ivf (On2 IVF)
        "jacosub", // jacosub (JACOsub subtitle format)
        "jv", // jv (Bitmap Brothers JV)
        "latm", // latm (raw LOAS/LATM)
        "lmlm4", // lmlm4 (raw lmlm4)
        "loas", // loas (LOAS AudioSyncStream)
        "lrc", // lrc (LRC lyrics)
        // "lvf", // lvf (LVF)
        // "lxf", // lxf (VR native stream (LXF))
        // "m4v", // m4v (raw MPEG-4 video)
        "mka", "mks", // "mkv,mk3d,mka,mks", // matroska,webm (Matroska / WebM)
        "mgsts", // mgsts (Metal Gear Solid: The Twin Snakes)
        "microdvd", // microdvd (MicroDVD subtitle format)
        // "mjpg,mjpeg,mpo", // mjpeg (raw MJPEG video)
        "mlp", // mlp (raw MLP)
        // "mlv", // mlv (Magic Lantern Video (MLV))
        "mm", // mm (American Laser Games MM)
        "mmf", // mmf (Yamaha SMAF)
        "m4a", // "mov,mp4,m4a,3gp,3g2,mj2", // mov,mp4,m4a,3gp,3g2,mj2 (QuickTime / MOV)
        "mp2", "mp3", "m2a", "mpa", // mp3 (MP2/3 (MPEG audio layer 2/3))
        "mpc", // mpc (Musepack)
        "mpc8", // mpc8 (Musepack SV8)
        // "mpeg", // mpeg (MPEG-PS (MPEG-2 Program Stream))
        "mpegts", // mpegts (MPEG-TS (MPEG-2 Transport Stream))
        "mpegtsraw", // mpegtsraw (raw MPEG-TS (MPEG-2 Transport Stream))
        "mpegvideo", // mpegvideo (raw MPEG video)
        // "mjpg", // mpjpeg (MIME multipart JPEG)
        "txt", "mpl2", // mpl2 (MPL2 subtitles)
        "sub", "mpsub", // mpsub (MPlayer subtitles)
        "msnwctcp", // msnwctcp (MSN TCP Webcam stream)
        // "mtv", // mtv (MTV)
        // "mv", // mv (Silicon Graphics Movie)
        // "mvi", // mvi (Motion Pixels MVI)
        // "mxf", // mxf (MXF (Material eXchange Format))
        // "mxg", // mxg (MxPEG clip)
        // "v", // nc (NC camera feed)
        "nist", "sph", "nistsphere", // nistsphere (NIST SPeech HEader REsources)
        // "nsv", // nsv (Nullsoft Streaming Video)
        // "nut", // nut (NUT)
        // "nuv", // nuv (NuppelVideo)
        // "ogg", // ogg (Ogg)
        "oma", "omg", "aa3", // oma (Sony OpenMG audio)
        // "paf", // paf (Amazing Studio Packed Animation File)
        "al", "alaw", // alaw (PCM A-law)
        "ul", "mulaw", // mulaw (PCM mu-law)
        "f64be", // f64be (PCM 64-bit floating-point big-endian)
        "f64le", // f64le (PCM 64-bit floating-point little-endian)
        "f32be", // f32be (PCM 32-bit floating-point big-endian)
        "f32le", // f32le (PCM 32-bit floating-point little-endian)
        "s32be", // s32be (PCM signed 32-bit big-endian)
        "s32le", // s32le (PCM signed 32-bit little-endian)
        "s24be", // s24be (PCM signed 24-bit big-endian)
        "s24le", // s24le (PCM signed 24-bit little-endian)
        "s16be", // s16be (PCM signed 16-bit big-endian)
        "sw", "s16le", // s16le (PCM signed 16-bit little-endian)
        "sb", "s8", // s8 (PCM signed 8-bit)
        "u32be", // u32be (PCM unsigned 32-bit big-endian)
        "u32le", // u32le (PCM unsigned 32-bit little-endian)
        "u24be", // u24be (PCM unsigned 24-bit big-endian)
        "u24le", // u24le (PCM unsigned 24-bit little-endian)
        "u16be", // u16be (PCM unsigned 16-bit big-endian)
        "uw", "u16le", // u16le (PCM unsigned 16-bit little-endian)
        "ub", "u8", // u8 (PCM unsigned 8-bit)
        "pjs", // pjs (PJS (Phoenix Japanimation Society) subtitles)
        "pmp", // pmp (Playstation Portable PMP)
        "pva", // pva (TechnoTrend PVA)
        "pvf", // pvf (PVF (Portable Voice Format))
        "qcp", // qcp (QCP)
        // "r3d", // r3d (REDCODE R3D)
        // "yuv,cif,qcif,rgb", // rawvideo (raw video)
        "rt", "realtext", // realtext (RealText subtitle format)
        "rsd", "redspark", // redspark (RedSpark)
        // "rl2", // rl2 (RL2)
        // "rm", // rm (RealMedia)
        // "roq", // roq (id RoQ)
        // "rpl", // rpl (RPL / ARMovie)
        "rsd", // rsd (GameCube RSD)
        "rso", // rso (Lego Mindstorms RSO)
        "rtp", // rtp (RTP input)
        "rtsp", // rtsp (RTSP input)
        "smi", "sami", // sami (SAMI subtitle format)
        "sap", // sap (SAP input)
        "sbg", // sbg (SBaGen binaural beats script)
        "sdp", // sdp (SDP)
        // "sdr2", // sdr2 (SDR2)
        "film_cpk", // film_cpk (Sega FILM / CPK)
        "shn", // shn (raw Shorten)
        // "vb,son", // siff (Beam Software SIFF)
        // "sln", // sln (Asterisk raw pcm)
        "smk", // smk (Smacker)
        // "mjpg", // smjpeg (Loki SDL MJPEG)
        "smush", // smush (LucasArts Smush)
        "sol", // sol (Sierra SOL)
        "sox", // sox (SoX native)
        "spdif", // spdif (IEC 61937 (compressed data in S/PDIF))
        "srt", // srt (SubRip subtitle)
        "psxstr", // psxstr (Sony Playstation STR)
        "stl", // stl (Spruce subtitle format)
        "sub", "subviewer1", // subviewer1 (SubViewer v1 subtitle format)
        "sub", "subviewer", // subviewer (SubViewer subtitle format)
        "sup", // sup (raw HDMV Presentation Graphic Stream subtitles)
        // "swf", // swf (SWF (ShockWave Flash))
        "tak", // tak (raw TAK)
        "tedcaptions", // tedcaptions (TED Talks captions)
        "thp", // thp (THP)
        "tiertexseq", // tiertexseq (Tiertex Limited SEQ)
        "tmv", // tmv (8088flex TMV)
        "thd", "truehd", // truehd (raw TrueHD)
        "tta", // tta (TTA (True Audio))
        // "txd", // txd (Renderware TeXture Dictionary)
        "ans", "art", "asc", "diz", "ice", "nfo", "txt", "vt", // tty (Tele-typewriter)
        // "vc1", // vc1 (raw VC-1)
        "vc1test", // vc1test (VC-1 test bitstream)
        // "viv", // vivo (Vivo)
        "vmd", // vmd (Sierra VMD)
        "idx", "vobsub", // vobsub (VobSub subtitle format)
        "voc", // voc (Creative Voice)
        "txt", "vplayer", // vplayer (VPlayer subtitles)
        "vqf", "vql", "vqe", // vqf (Nippon Telegraph and Telephone Corporation (NTT) TwinVQ)
        "w64", // w64 (Sony Wave64)
        "wav", // wav (WAV / WAVE (Waveform Audio))
        "wc3movie", // wc3movie (Wing Commander III movie)
        "webm_dash_manifest", // webm_dash_manifest (WebM DASH Manifest)
        "vtt", "webvtt", // webvtt (WebVTT subtitle)
        "wsaud", // wsaud (Westwood Studios audio)
        "wsvqa", // wsvqa (Westwood Studios VQA)
        "wtv", // wtv (Windows Television (WTV))
        "wv", // wv (WavPack)
        "xa", // xa (Maxis XA)
        "xbin", // xbin (eXtended BINary text (XBIN))
        "xmv", // xmv (Microsoft XMV)
        "xwma", // xwma (Microsoft xWMA)
        // "yop", // yop (Psygnosis YOP)
        // "y4m", // yuv4mpegpipe (YUV4MPEG pipe)
        "bmp_pipe", // bmp_pipe (piped bmp sequence)
        "dds_pipe", // dds_pipe (piped dds sequence)
        "dpx_pipe", // dpx_pipe (piped dpx sequence)
        "exr_pipe", // exr_pipe (piped exr sequence)
        "j2k_pipe", // j2k_pipe (piped j2k sequence)
        "jpeg_pipe", // jpeg_pipe (piped jpeg sequence)
        "jpegls_pipe", // jpegls_pipe (piped jpegls sequence)
        "pictor_pipe", // pictor_pipe (piped pictor sequence)
        "png_pipe", // png_pipe (piped png sequence)
        "qdraw_pipe", // qdraw_pipe (piped qdraw sequence)
        "sgi_pipe", // sgi_pipe (piped sgi sequence)
        "sunrast_pipe", // sunrast_pipe (piped sunrast sequence)
        "tiff_pipe", // tiff_pipe (piped tiff sequence)
        "webp_pipe", // webp_pipe (piped webp sequence)
    };
    for (const char* e : extensions_denylist) {
        extensionsl.remove(e);
    }
    for (const char* e : kOIIOAndPFMExtensions) {
        extensionsl.remove(e);
    }

    _extensions.assign(extensionsl.begin(), extensionsl.end());
    // sort / unique
    std::sort(_extensions.begin(), _extensions.end());
    _extensions.erase(std::unique(_extensions.begin(), _extensions.end()), _extensions.end());
} // ReadFFmpegPluginFactory::load

/** @brief The basic describe function, passed a plugin descriptor */
void
ReadFFmpegPluginFactory::describe(ImageEffectDescriptor& desc)
{
    GenericReaderDescribe(desc, _extensions, kPluginEvaluation, kSupportsTiles, false);
    // basic labels
    desc.setLabel(kPluginName);
    desc.setPluginDescription(kPluginDescription);
    // Fully safe: the FFmpeg libraries need no global lock, FFmpegFileManager guards the open files, and each
    // FFmpegFile guards its contexts (FFmpegFile::_lock)
    desc.setRenderThreadSafety(eRenderFullySafe);

    // Thus effect prefers sequential render, but will still give correct results otherwise
    desc.setSequentialRender(eSequentialRenderIfPossible);
}

/** @brief The describe in context function, passed a plugin descriptor and a context */
void
ReadFFmpegPluginFactory::describeInContext(ImageEffectDescriptor& desc,
                                           ContextEnum context)
{
    // make some pages and to things in
    PageParamDescriptor* page = GenericReaderDescribeInContextBegin(desc, context, isVideoStreamPlugin(),
                                                                    kSupportsRGBA, kSupportsRGB, kSupportsXY, kSupportsAlpha, kSupportsTiles, false);

    {
        // deprecated parameter, for backward compatibility only
        IntParamDescriptor* param = desc.defineIntParam(kParamMaxRetries);
        param->setDisplayRange(0, 10);
        param->setIsSecretAndDisabled(true);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamFirstTrackOnly);
        param->setLabelAndHint(kParamFirstTrackOnlyLabelAndHint);
        param->setAnimates(false);
        param->setDefault(false);
        param->setLayoutHint(eLayoutHintDivider);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamColorMatrix);
        param->setLabelAndHint(kParamColorMatrixLabel, kParamColorMatrixHint);
        assert(param->getNOptions() == (int)FFmpegFile::eColorMatrixAuto);
        param->appendOption(kParamColorMatrixOptionAuto);
        assert(param->getNOptions() == (int)FFmpegFile::eColorMatrixRec601);
        param->appendOption(kParamColorMatrixOptionRec601);
        assert(param->getNOptions() == (int)FFmpegFile::eColorMatrixRec709);
        param->appendOption(kParamColorMatrixOptionRec709);
        assert(param->getNOptions() == (int)FFmpegFile::eColorMatrixRec2020);
        param->appendOption(kParamColorMatrixOptionRec2020);
        param->setDefault((int)FFmpegFile::eColorMatrixAuto);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        ChoiceParamDescriptor* param = desc.defineChoiceParam(kParamColorRange);
        param->setLabelAndHint(kParamColorRangeLabel, kParamColorRangeHint);
        assert(param->getNOptions() == (int)FFmpegFile::eColorRangeAuto);
        param->appendOption(kParamColorRangeOptionAuto);
        assert(param->getNOptions() == (int)FFmpegFile::eColorRangeVideo);
        param->appendOption(kParamColorRangeOptionVideo);
        assert(param->getNOptions() == (int)FFmpegFile::eColorRangeFull);
        param->appendOption(kParamColorRangeOptionFull);
        param->setDefault((int)FFmpegFile::eColorRangeAuto);
        param->setAnimates(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        BooleanParamDescriptor* param = desc.defineBooleanParam(kParamApplyFilmGrain);
        param->setLabelAndHint(kParamApplyFilmGrainLabel, kParamApplyFilmGrainHint);
        param->setDefault(true);
        param->setAnimates(false);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamProbeFilmGrain);
        param->setLabelAndHint(kParamProbeFilmGrainLabel, kParamProbeFilmGrainHint);
        param->setLayoutHint(eLayoutHintDivider);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        // a label (not editable, kOfxParamStringIsLabel), set by refreshTimecode() when the file name changes, and saved
        // with the project
        StringParamDescriptor* param = desc.defineStringParam(kParamTimecode);
        param->setLabelAndHint(kParamTimecodeLabel, kParamTimecodeHint);
        param->setStringType(eStringTypeLabel);
        param->setAnimates(false);
        param->setEvaluateOnChange(false);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamFileInfo);
        param->setLabelAndHint(kParamFileInfoLabel, kParamFileInfoHint);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamFrameInfo);
        param->setLabelAndHint(kParamFrameInfoLabel, kParamFrameInfoHint);
        param->setLayoutHint(eLayoutHintNoNewLine, 1);
        if (page) {
            page->addChild(*param);
        }
    }
    {
        PushButtonParamDescriptor* param = desc.definePushButtonParam(kParamLibraryInfo);
        param->setLabelAndHint(kParamLibraryInfoLabel);
        if (page) {
            page->addChild(*param);
        }
    }

    GenericReaderDescribeInContextEnd(desc, context, page, "rec709", "scene_linear");
}

/** @brief The create instance function, the plugin must return an object derived from the \ref ImageEffect class */
ImageEffect*
ReadFFmpegPluginFactory::createInstance(OfxImageEffectHandle handle,
                                        ContextEnum /*context*/)
{
    ReadFFmpegPlugin* ret = new ReadFFmpegPlugin(*_manager, handle, _extensions);

    ret->restoreStateFromParams();

    return ret;
}

static ReadFFmpegPluginFactory p(kPluginIdentifier, kPluginVersionMajor, kPluginVersionMinor);
mRegisterPluginFactoryInstance(p)

    OFXS_NAMESPACE_ANONYMOUS_EXIT
