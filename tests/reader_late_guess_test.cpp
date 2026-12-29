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
 * reader_late_guess_test — GenericReader's late guess: a Read whose file is missing when the user sets it (footage not
 * there yet, e.g. a tutorial project that downloads it later) can't guess the params that describe the file (File
 * Colorspace, Output Components, File and Output Premult), and keeps the reader's defaults (the scene_linear role for
 * an 8-bit JPEG file). The guessParamsPending param records that, and when a project that has it loads with the file
 * there (the host sets the saved values before kOfxActionCreateInstance), the params are guessed, as a user edit of the
 * file name would have, but the File Colorspace that the user set and the params that the user changed are kept; a
 * project saved without guessParamsPending (Natron 2.5) keeps its params, and a file still missing changes nothing.
 * The frame range of an image sequence or a video (1..1 while the files were missing) is found then too, as a user
 * edit of the file name would find it now, with the Starting Time at the first frame (unless the user set it; in Time
 * Offset mode, the offset is kept), but a First or Last Frame that the user set is kept; a numbered still (a plain file
 * name, next to other numbered files) gets the range that an edit of its name gives, in a Natron-like host
 * (originalFrameRange, which Natron sets from the file name when a project loads: one file) and in another host; and a
 * video also gets its frame rate and (ReadFFmpeg) its Start Timecode.
 *
 * Each case sets the missing file on a new instance (kOfxActionInstanceChanged, kOfxChangeUserEdited), "saves" the
 * persistent params that are not at their default, makes the file, and creates an instance with those values: ReadOIIO
 * with a JPEG file, a JPEG sequence and numbered JPEG stills, ReadEXR with an RGB OpenEXR file (all written by
 * OpenImageIO), and ReadFFmpeg with a MOV file (written by the ffmpeg CLI).
 *
 * Usage: reader_late_guess_test <scratch dir>   (needs $OCIO, tests/test.ocio, see tests/CMakeLists.txt)
 * Exit status: 0 = all checks passed.
 */
#include "ofx_test_host.h"

#include <OpenImageIO/imageio.h>

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

const int kW = 8;
const int kH = 8;

// writes an 8x8 image to path with OpenImageIO: channels 3 (RGB) or 4 (RGBA), of type type, with the oiio:ColorSpace
// colorspace (if not empty); false if it can't be written
bool
writeImage(const std::string& path, int channels, OIIO::TypeDesc type, const char* colorspace)
{
    OIIO::ImageSpec spec(kW, kH, channels, type);
    if (colorspace && *colorspace) {
        spec.attribute("oiio:ColorSpace", colorspace);
    }
    std::vector<float> px((size_t)kW * kH * channels, 0.5f);
    auto out = OIIO::ImageOutput::create(path);
    const bool written = out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, px.data());
    if (!out || !out->close() || !written) {
        std::printf("  cannot write %s: %s\n", path.c_str(), out ? out->geterror().c_str() : OIIO::geterror().c_str());

        return false;
    }

    return true;
}

// the index of the option named option of the choice param name of ctx, or -1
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

// the value of the integer, boolean or choice param name of ctx (-1 if there is no such param)
int
intValue(Effect& ctx, const char* name)
{
    return ctx.params.count(name) ? paramInt(&ctx.params.at(name), 0) : -1;
}

std::string
stringValue(Effect& ctx, const char* name)
{
    return ctx.params.count(name) ? paramString(&ctx.params.at(name)) : std::string();
}

// the values of the persistent params of ctx that are not at their default: what a project saves
using Saved = std::map<std::string, Value>;
Saved
savedValues(Effect& ctx)
{
    Saved saved;
    for (const auto& kv : ctx.params) {
        const ParamRec& r = kv.second;
        const auto persistent = r.props->props.find(kOfxParamPropPersistant);
        if (r.hasOv && ((persistent == r.props->props.end()) || persistent->second.i.empty() || persistent->second.i[0])) {
            saved[kv.first] = r.ov;
        }
    }

    return saved;
}

// a reader: its plug-in, and the size and frame count of its instances
struct Reader {
    OfxPlugin* p;
    int w;
    int h;
    int frames;
};

bool
describeInContext(const Reader& r, Effect& ctx)
{
    PropSet inArgs;
    pSetString(PH(&inArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextReader);
    if (!ok(r.p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&inArgs), nullptr))) {
        check(false, "describeInContext");

        return false;
    }

    return true;
}

// creates inst, an instance of the context ctx, with the values that the host set in ctx (as a project that loads
// sets them before kOfxActionCreateInstance); false on failure
bool
createInstance(const Reader& r, Effect& ctx, Effect& inst)
{
    inst.delegate = &ctx;
    setInstanceProps(inst, r.w, r.h, r.frames, kOfxImageEffectContextReader);
    if (!ok(r.p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr))) {
        check(false, "createInstance");

        return false;
    }

    return true;
}

// a new instance whose file name the user sets to file (the value of the param; fileAt: the file at each file time,
// for a sequence), while it is missing: returns what the project saves
Saved
setMissingFile(const Reader& r, const std::string& file, const std::function<std::string(double)>& fileAt = nullptr)
{
    Effect ctx, inst;
    if (!describeInContext(r, ctx) || !createInstance(r, ctx, inst)) {
        return Saved();
    }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    ctx.params[kOfxImageEffectFileParamName].stringAtTime = fileAt;
    check(ok(instanceChanged(r.p, inst, kOfxImageEffectFileParamName)), "set the missing file");
    const Saved saved = savedValues(ctx);
    const int pending = intValue(ctx, "guessParamsPending");
    check(pending == 1, "guessParamsPending of the missing file: %d (expected 1)", pending);
    const int guessed = intValue(ctx, "ParamExistingInstance");
    check(guessed == 0, "ParamExistingInstance of the missing file: %d (expected 0)", guessed);
    r.p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return saved;
}

// the values that a project load gives: an instance created with the saved values, changed by ints and strings (a
// name and its value; an int -1 erases the value: not saved, as by a version without that param), and the file
// at each file time fileAt (a sequence); then hostSetup (e.g. the values that the host sets at load, such as Natron's
// originalFrameRange) and check (the checks of the instance's values in ctx)
void
load(const Reader& r, const char* what, const Saved& saved, const std::vector<std::pair<const char*, int>>& ints,
     const std::vector<std::pair<const char*, std::string>>& strings, const std::function<std::string(double)>& fileAt,
     const std::function<void(Effect& ctx)>& hostSetup, const std::function<void(Effect& ctx)>& checks)
{
    std::printf("== the project loads: %s ==\n", what);
    Effect ctx, inst;
    if (!describeInContext(r, ctx)) {
        return;
    }
    for (const auto& v : saved) {
        auto it = ctx.params.find(v.first);
        if (it != ctx.params.end()) {
            it->second.hasOv = true;
            it->second.ov = v.second;
        }
    }
    for (const auto& c : ints) {
        if (c.second < 0) {
            auto it = ctx.params.find(c.first);
            if (it != ctx.params.end()) {
                it->second.hasOv = false;
            }
        } else {
            setOverrideInt(&ctx, c.first, c.second);
        }
    }
    for (const auto& c : strings) {
        setOverrideString(&ctx, c.first, c.second);
    }
    ctx.params[kOfxImageEffectFileParamName].stringAtTime = fileAt;
    if (hostSetup) {
        hostSetup(ctx);
    }
    msgClear(nullptr);
    if (!createInstance(r, ctx, inst)) {
        return;
    }
    checks(ctx);
    r.p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
}

// checks that the int params of ctx have the values want (a name and its value)
void
checkInts(Effect& ctx, const std::vector<std::pair<const char*, int>>& want)
{
    for (const auto& w : want) {
        const int v = intValue(ctx, w.first);
        check(v == w.second, "%s: %d (expected %d)", w.first, v, w.second);
    }
}

void
checkString(Effect& ctx, const char* name, const std::string& want)
{
    const std::string v = stringValue(ctx, name);
    check(v == want, "%s: '%s' (expected '%s')", name, v.c_str(), want.c_str());
}

// ReadOIIO, a JPEG file (8-bit RGB): sRGB (tests/test.ocio), RGB, Opaque
void
testJPEG(const Reader& r, const std::string& dir)
{
    std::printf("==== ReadOIIO: a JPEG file that is missing when the user sets it ====\n");
    const std::string path = dir + "/late_guess.jpg";
    const ScopedRemove remove({ path });
    std::remove(path.c_str());
    const Saved saved = setMissingFile(r, path);
    Effect desc;
    if (!describeInContext(r, desc)) {
        return;
    }
    const int rgba = optionIndex(desc, "outputComponents", "RGBA");
    const int rgb = optionIndex(desc, "outputComponents", "RGB");
    const int alpha = optionIndex(desc, "outputComponents", "Alpha");
    const int opaque = optionIndex(desc, "outputPremult", "Opaque");
    const int premult = optionIndex(desc, "outputPremult", "PreMultiplied");
    const int unpremult = optionIndex(desc, "outputPremult", "UnPreMultiplied");
    const int filePremult = optionIndex(desc, "filePremult", "UnPreMultiplied"); // (not the default, nor the guess)
    check((rgba >= 0) && (rgb >= 0) && (alpha >= 0) && (opaque >= 0) && (premult >= 0) && (unpremult >= 0) && (filePremult >= 0),
          "the options of outputComponents, outputPremult and filePremult");
    const auto missing = [&](Effect& ctx) {
        // nothing changes: the defaults, and the guess stays pending
        checkString(ctx, "ocioInputSpace", "scene_linear");
        checkInts(ctx, { { "outputComponents", rgba }, { "outputPremult", premult }, { "ParamExistingInstance", 0 }, { "guessParamsPending", 1 } });
        check(persistentError().empty(), "no persistent error: '%s'", persistentError().c_str());
    };
    load(r, "the file is still missing", saved, {}, {}, nullptr, nullptr, missing);
    if (!writeImage(path, 3, OIIO::TypeDesc::UINT8, "srgb_rec709_scene")) {
        check(false, "write the file");

        return;
    }
    load(r, "guessed", saved, {}, {}, nullptr, nullptr, [&](Effect& ctx) {
        checkString(ctx, "ocioInputSpace", "sRGB");
        checkInts(ctx, { { "outputComponents", rgb }, { "outputPremult", opaque }, { "filePremult", optionIndex(ctx, "filePremult", "Opaque") }, { "ParamExistingInstance", 1 }, { "guessParamsPending", 0 } });
    });
    load(r, "a project saved without guessParamsPending keeps its params", saved, { { "guessParamsPending", -1 } }, {}, nullptr, nullptr,
         [&](Effect& ctx) {
             checkString(ctx, "ocioInputSpace", "scene_linear");
             checkInts(ctx, { { "outputComponents", rgba }, { "outputPremult", premult }, { "ParamExistingInstance", 0 } });
         });
    load(r, "the File Colorspace set by the user is kept", saved, { { "ocioInputSpaceSet", 1 } }, { { "ocioInputSpace", "rec709" } },
         nullptr, nullptr, [&](Effect& ctx) {
             checkString(ctx, "ocioInputSpace", "rec709");
             checkInts(ctx, { { "outputComponents", rgb }, { "ParamExistingInstance", 1 }, { "guessParamsPending", 0 } });
         });
    load(r, "the Output Premult changed by the user is kept", saved, { { "outputPremult", unpremult } }, {}, nullptr, nullptr,
         [&](Effect& ctx) {
             checkString(ctx, "ocioInputSpace", "sRGB");
             checkInts(ctx, { { "outputComponents", rgb }, { "outputPremult", unpremult }, { "guessParamsPending", 0 } });
         });
    load(r, "the Output Components changed by the user are kept", saved, { { "outputComponents", alpha } }, {}, nullptr, nullptr,
         [&](Effect& ctx) {
             checkString(ctx, "ocioInputSpace", "sRGB");
             checkInts(ctx, { { "outputComponents", alpha }, { "guessParamsPending", 0 } });
         });
    load(r, "the File Premult changed by the user is kept", saved, { { "filePremult", filePremult } }, {}, nullptr, nullptr,
         [&](Effect& ctx) {
             checkString(ctx, "ocioInputSpace", "sRGB");
             checkInts(ctx, { { "filePremult", filePremult }, { "outputComponents", rgb }, { "guessParamsPending", 0 } });
         });
}

#ifdef IO_TESTS_WITH_EXR
// ReadEXR, an RGB OpenEXR file (half float): File and Output Premult Opaque (the default Output Premult is PreMultiplied)
void
testEXR(const Reader& r, const std::string& dir)
{
    std::printf("==== ReadEXR: an RGB OpenEXR file that is missing when the user sets it ====\n");
    const std::string path = dir + "/late_guess.exr";
    const ScopedRemove remove({ path });
    std::remove(path.c_str());
    const Saved saved = setMissingFile(r, path);
    load(r, "the file is still missing", saved, {}, {}, nullptr, nullptr, [&](Effect& ctx) {
        checkInts(ctx, { { "outputPremult", optionIndex(ctx, "outputPremult", "PreMultiplied") }, { "guessParamsPending", 1 } });
    });
    if (!writeImage(path, 3, OIIO::TypeDesc::HALF, nullptr)) {
        check(false, "write the file");

        return;
    }
    load(r, "guessed", saved, {}, {}, nullptr, nullptr, [&](Effect& ctx) {
        // (ReadEXR outputs RGBA: no RGB option)
        checkInts(ctx, { { "filePremult", optionIndex(ctx, "filePremult", "Opaque") }, { "outputPremult", optionIndex(ctx, "outputPremult", "Opaque") }, { "ParamExistingInstance", 1 }, { "guessParamsPending", 0 } });
    });
}
#endif

// the frame range and placement of ctx: First Frame, Last Frame, Starting Time and Time Offset (which follows: Starting
// Time - First Frame)
void
checkRange(Effect& ctx, int wantFirst, int wantLast, int wantStart)
{
    checkInts(ctx, { { "firstFrame", wantFirst }, { "lastFrame", wantLast }, { "startingTime", wantStart }, { "timeOffset", wantStart - wantFirst } });
}

// ReadOIIO, a JPEG sequence, frames 1001 to 1003 (the file param's value is the file of time 1, and getValueAtTime()
// gives the file of each file time, as Natron gives it)
void
testSequence(const Reader& r, const std::string& dir)
{
    std::printf("==== ReadOIIO: a JPEG sequence that is missing when the user sets it ====\n");
    const std::string prefix = dir + "/late_seq.";
    const auto fileAt = [prefix](double t) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%04d", (int)std::floor(t + 0.5));

        return prefix + buf + ".jpg";
    };
    const std::vector<std::string> files = { fileAt(1001), fileAt(1002), fileAt(1003) };
    const ScopedRemove remove(files);
    for (const std::string& f : files) {
        std::remove(f.c_str());
    }
    const Saved saved = setMissingFile(r, fileAt(1), fileAt);
    for (const std::string& f : files) {
        if (!writeImage(f, 3, OIIO::TypeDesc::UINT8, "srgb_rec709_scene")) {
            check(false, "write %s", f.c_str());

            return;
        }
    }
    Effect desc;
    if (!describeInContext(r, desc)) {
        return;
    }
    const int timeOffsetMode = optionIndex(desc, "frameMode", "Time Offset");
    check(timeOffsetMode >= 0, "the Time Offset option of frameMode");
    load(r, "guessed", saved, {}, {}, fileAt, nullptr, [&](Effect& ctx) {
        checkRange(ctx, 1001, 1003, 1001);
        checkString(ctx, "ocioInputSpace", "sRGB");
        checkInts(ctx, { { "guessParamsPending", 0 } });
    });
    // (Natron sets originalFrameRange from the file name when the project loads, before kOfxActionCreateInstance)
    load(r, "guessed, in a Natron-like host", saved, {}, {}, fileAt, [](Effect& ctx) {
             ctx.params["originalFrameRange"].hasOv = true;
             ctx.params["originalFrameRange"].ov.i = { 1001, 1003 }; }, [&](Effect& ctx) {
             checkRange(ctx, 1001, 1003, 1001);
             checkString(ctx, "ocioInputSpace", "sRGB"); });
    load(r, "a project saved without guessParamsPending keeps its range", saved, { { "guessParamsPending", -1 } }, {}, fileAt, nullptr,
         [&](Effect& ctx) { checkRange(ctx, 1, 1, 1); });
    // the user set the range (to frames that are not there: nothing can be guessed from them either)
    load(r, "the frame range set by the user is kept", saved, { { "lastFrame", 50 }, { "timeDomainUserEdited", 1 } }, {}, fileAt, nullptr,
         [&](Effect& ctx) {
             checkRange(ctx, 1, 50, 1);
             checkString(ctx, "ocioInputSpace", "scene_linear");
             checkInts(ctx, { { "ParamExistingInstance", 0 }, { "guessParamsPending", 1 } });
         });
    // the user moved the sequence in time: the range is found, the placement is kept, and the params are guessed
    load(r, "the Starting Time set by the user is kept", saved, { { "startingTime", 100 }, { "timeOffset", 99 }, { "timeDomainUserEdited", 1 } }, {},
         fileAt, nullptr, [&](Effect& ctx) {
             checkRange(ctx, 1001, 1003, 100);
             checkString(ctx, "ocioInputSpace", "sRGB");
             checkInts(ctx, { { "guessParamsPending", 0 } });
         });
    load(r, "Time Offset mode: the time offset is kept", saved,
         { { "frameMode", timeOffsetMode }, { "startingTime", 11 }, { "timeOffset", 10 }, { "timeDomainUserEdited", 1 } }, {}, fileAt, nullptr,
         [&](Effect& ctx) {
             checkRange(ctx, 1001, 1003, 1011);
             checkString(ctx, "ocioInputSpace", "sRGB");
         });
}

// the First and Last Frame that a user edit of the file name of a new instance gives, with the host's originalFrameRange
// hostRange (Natron's, from the file name; none: {})
std::pair<int, int>
editRange(const Reader& r, const std::string& file, const std::vector<int>& hostRange)
{
    Effect ctx, inst;
    if (!describeInContext(r, ctx) || !createInstance(r, ctx, inst)) {
        return { -1, -1 };
    }
    setOverrideString(&ctx, kOfxImageEffectFileParamName, file);
    if (!hostRange.empty()) {
        ctx.params["originalFrameRange"].hasOv = true;
        ctx.params["originalFrameRange"].ov.i = hostRange;
    }
    check(ok(instanceChanged(r.p, inst, kOfxImageEffectFileParamName)), "set the file");
    const std::pair<int, int> range(intValue(ctx, "firstFrame"), intValue(ctx, "lastFrame"));
    r.p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);

    return range;
}

// ReadOIIO, a numbered still (comp_v002.jpg, missing when it is set, next to comp_v001.jpg): the late range is that of
// an edit of the file name with both files there: one file in a Natron-like host, whose originalFrameRange is 1..1 (a
// plain file name), and the files that match the name with its last number as the frame number in another host
void
testNumberedStill(const Reader& r, const std::string& dir)
{
    std::printf("==== ReadOIIO: a numbered still that is missing when the user sets it, next to another one ====\n");
    const std::string v1 = dir + "/comp_v001.jpg";
    const std::string v2 = dir + "/comp_v002.jpg";
    const ScopedRemove remove({ v1, v2 });
    std::remove(v2.c_str());
    if (!writeImage(v1, 3, OIIO::TypeDesc::UINT8, "srgb_rec709_scene")) {
        check(false, "write %s", v1.c_str());

        return;
    }
    const Saved saved = setMissingFile(r, v2);
    if (!writeImage(v2, 3, OIIO::TypeDesc::UINT8, "srgb_rec709_scene")) {
        check(false, "write %s", v2.c_str());

        return;
    }
    for (const bool natron : { true, false }) {
        const std::vector<int> hostRange = natron ? std::vector<int> { 1, 1 } : std::vector<int>();
        const std::pair<int, int> edit = editRange(r, v2, hostRange);
        std::printf("  an edit of the file name gives %d..%d%s\n", edit.first, edit.second, natron ? " (a Natron-like host)" : "");
        if (natron) {
            check((edit.first == 1) && (edit.second == 1), "the edit's range in a Natron-like host: %d..%d (expected 1..1)", edit.first, edit.second);
        }
        load(r, natron ? "the range of an edit of the file name, in a Natron-like host" : "the range of an edit of the file name", saved, {}, {}, nullptr, [&](Effect& ctx) {
                 if (natron) {
                     ctx.params["originalFrameRange"].hasOv = true;
                     ctx.params["originalFrameRange"].ov.i = hostRange;
                 } }, [&](Effect& ctx) {
                 checkRange(ctx, edit.first, edit.second, edit.first);
                 checkString(ctx, "ocioInputSpace", "sRGB"); });
    }
}

// ReadFFmpeg, a MOV file of 5 frames at 25 fps with the timecode 01:02:03:04: its frame range, frame rate and Start
// Timecode (the ffmpeg CLI writes it)
void
testVideo(const Reader& r, const std::string& dir)
{
    std::printf("==== ReadFFmpeg: a video that is missing when the user sets it ====\n");
    const std::string path = dir + "/late_video.mov";
    const ScopedRemove remove({ path });
    std::remove(path.c_str());
    const Saved saved = setMissingFile(r, path);
    const auto savedFps = saved.find("frameRate");
    const auto savedTimecode = saved.find("timecode");
    std::printf("  saved: frame rate %s, Start Timecode '%s'\n",
                (savedFps != saved.end() && !savedFps->second.d.empty()) ? std::to_string(savedFps->second.d[0]).c_str() : "(default)",
                (savedTimecode != saved.end() && !savedTimecode->second.s.empty()) ? savedTimecode->second.s[0].c_str() : "");
    // (double quotes: also for cmd.exe, which std::system() uses on MS Windows)
    const std::string cmd = "ffmpeg -y -loglevel error -f lavfi -i \"testsrc2=s=64x48:r=25\" -frames:v 5 -c:v mpeg4 -q:v 2 -timecode 01:02:03:04 \"" + path + "\"";
    if (std::system(cmd.c_str()) != 0) {
        check(false, "%s", cmd.c_str());

        return;
    }
    const auto checks = [&](Effect& ctx) {
        checkRange(ctx, 1, 5, 1);
        const double fps = ctx.params.count("frameRate") ? paramDouble(&ctx.params.at("frameRate"), 0) : -1.;
        check(fps == 25., "frame rate %g (expected 25)", fps);
        checkString(ctx, "timecode", "01:02:03:04");
        checkInts(ctx, { { "ParamExistingInstance", 1 }, { "guessParamsPending", 0 } });
    };
    load(r, "guessed", saved, {}, {}, nullptr, nullptr, checks);
    // (Natron sets a video's originalFrameRange to INT_MIN..INT_MAX: only the reader knows its frames)
    load(r, "guessed, in a Natron-like host", saved, {}, {}, nullptr, [](Effect& ctx) {
             ctx.params["originalFrameRange"].hasOv = true;
             ctx.params["originalFrameRange"].ov.i = { INT_MIN, INT_MAX }; }, checks);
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
    initHost();
    const auto reader = [](const char* id, int w, int h, int frames, Reader* r) {
        r->p = findPlugin(id);
        r->w = w;
        r->h = h;
        r->frames = frames;
        Effect desc, ctx;
        if (!r->p || (loadAndDescribe(r->p, desc, ctx, kOfxImageEffectContextReader) != 0)) {
            check(false, "load and describe %s", id);

            return false;
        }

        return true;
    };
    Reader oiio;
    if (reader("fr.inria.openfx.ReadOIIO", kW, kH, 1, &oiio)) {
        testJPEG(oiio, dir);
        testSequence(oiio, dir);
        testNumberedStill(oiio, dir);
    }
    Reader ffmpeg;
    if (reader("fr.inria.openfx.ReadFFmpeg", 64, 48, 5, &ffmpeg)) {
        testVideo(ffmpeg, dir);
    }
#ifdef IO_TESTS_WITH_EXR
    Reader exr;
    if (reader("fr.inria.openfx.ReadEXR", kW, kH, 1, &exr)) {
        testEXR(exr, dir);
    }
#endif
    std::printf(gFailures ? "FAIL: %d failed checks\n" : "PASS\n", gFailures);

    return gFailures ? 1 : 0;
}
