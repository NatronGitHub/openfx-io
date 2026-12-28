#!/usr/bin/env bash
#
# Generates known synthetic clips and runs the FFmpeg reader-core harness against
# them. Each clip is a 40-frame "gray ramp": frame N (0-based) has luma 16 + 4*N, so
# the frame number is in the pixels. The harness decodes sequentially, then
# re-decodes out of order (backward and long jumps, which seek, and short forward jumps,
# which may decode forward without a seek, #311), and checks that every decoded frame,
# sequential or out of order, holds the content of the requested frame (--ramp 16,4), that
# the reader reports 40 frames, and that out-of-order frames match the sequential ones. This validates
# frame-accurate decoding and seeking, and catches wrong frames as well as missing ones.
#
# Containers and codecs:
#   * MP4  (H.264 with B-frames, start_time == 0, edit list for the B-frame delay)
#   * MP4  (H.264, non-zero start time: -output_ts_offset)
#   * MOV  (H.264, 24 fps)
#   * MPEG-TS (H.264, start_time ~1.48s) -- non-zero stream start PTS, which is the
#     case that stresses the frame<->PTS seek arithmetic (Stream::frameToPts).
#   * M2TS (AVCHD-like: interlaced H.264 at 29.97 fps, with an AC3 audio track that starts
#     before the video): the frames are counted from the start of the video stream.
#   * Matroska (H.264) at 23.976, 24, 25, 30 and 60 fps, and ProRes at 24 fps: Matroska
#     stores timestamps in milliseconds, which are not a whole number of frames, and
#     Stream::ptsToFrame() must round them to the nearest frame.
#   * Matroska and FLV (H.264 with B-frames) with a non-zero start time: their duration is
#     not counted from the start of the movie, but from timestamp 0 (FLV: from the first DTS,
#     which may be that of the audio). FLV without the duration metadata (as written to a
#     pipe), and Matroska whose duration is a length (as mkvmerge writes split parts).
#   * MP4 and MOV with B-frames and no edit list (fragmented MP4 with H.264 and HEVC,
#     -use_editlist 0), whose start time is the B-frame delay, and FLV without the duration
#     metadata whose audio ends less than a frame after the video.
#   * The bytes read at open: a 60 s Matroska with a start time, and FLV, also truncated.
#   * MOV/MP4 stream copies from a non-keyframe, and VFR MP4 with a one-frame gap, which have
#     fewer samples than frame times.
#   * MPEG-TS with two programs, MPEG-PS and VOB with B-frames, and an MPEG-PS cut in the
#     middle of a GOP (1 and 8 decoder threads): the end read from their last packets.
#   * NUT, whose duration is the start of the last packet (MPEG-4 with B-frames has no start time): FFV1,
#     also with a non-zero start time and with audio, MPEG-4, ProRes, and MPEG-4 and H.264 with B-frames.
#     NUT written without an index: FFV1, also with a non-zero start time, MPEG-4 and H.264 with B-frames.
#     NUT files larger than the 4 MB that the end probe reads (FFV1), with and without an index, also with a
#     non-zero start time and with a longer audio track, and a single GOP larger than that (H.264).
#   * An MPEG-TS whose end probe fails (its last 4 MB are audio).
#   * An MPEG-2 elementary stream with B-frames, which has no timestamps. H.264 (with and without B-frames) and HEVC
#     elementary streams, whose packets get no timestamps at all, and PNG image pipes, in which libavformat cannot
#     seek (#336, #162, #450): every frame, also in 240-frame clips in every order (also PNG frames of 30 KB, with
#     byte positions, and an H.264 stream cut in its first GOP), and the bytes read at open of a 15 MB H.264 stream.
#   * MPEG-1 video (B-frames) in MPEG-TS, MPEG-PS and an elementary stream: its r_frame_rate is
#     twice the frame rate (#353); a larger MPEG-1 elementary stream (frame count and rate only). MPEG-PS and VOB whose
#     packets hold several pictures and lack a PTS (#436, #336, #189): every frame, sequentially and after seeks, also in
#     240-frame clips (MPEG-1 PS, MPEG-2 and MPEG-4 Part 2 VOB) compared with the frames that the ffmpeg CLI decodes in
#     order, with at most one seek per request; an MPEG-TS with one PES header without a PTS. MPEG-4 with B-frames, whose
#     first DTS is negative, in an elementary stream and Matroska, and MPEG-2 with B-frames in MXF.
#   * MP4 with an edit list that does not display the first 1 or 3 frames, and MOV with one that does
#     not display the first 2 (negative timestamps): they are counted in the stream's number of frames,
#     but not displayed.
#   * MPEG-TS and M2TS whose 33-bit timestamps wrap during the clip (#189): libavformat gives the frames
#     before the wrap negative timestamps, and they must be counted and displayed (only MOV/MP4 edit lists
#     have a pre-roll that is not displayed).
#   * AVI (MPEG-4 with B-frames), which has no PTS, and AVI with H.264 (with and without B-frames), MPEG-2 with
#     B-frames, MPEG-1 and UtVideo, and DV (#339).
#   * APNG with partial frames blended over the previous ones (#162): every frame after seeks.
#   * WebM (VP9 and VP8, 24 fps): also millisecond timestamps.
#   * VFR Matroska (H.264, 30 fps with timestamps jittered by up to +-6 ms, as in
#     screen recordings).
#   * VFR Matroska, MP4 and MOV (H.264 with B-frames, 24 fps) with timestamp gaps,
#     as in screen recordings or phone videos with dropped frames: a frame in a gap
#     must give the frame displayed at that time, i.e. the last frame at or before
#     it (--positions). The gaps are after a B-frame (24 frames, 2 frames apart
#     after frame 12), after the first GOP (frames 8-12 missing), and at the end
#     (a longer audio track, or in a video-only Matroska or MP4 a long last frame, makes the movie last longer than
#     the last frame).
#   * VFR Matroska with a corrupted frame before a gap (8 bytes of its slice data
#     overwritten, so that it decodes with errors, concealed by the decoder): the
#     frames in the gap must be identical to the corrupted frame, as decoded at its own
#     frame (the frame displayed at that time), not an error or another frame. With a
#     long gap, and with a gap at the end, the number of seeks is bounded: the reader
#     must not decode from the start again for each frame in the gap.
#   * Damaged packets, which the decoder rejects (AVERROR_INVALIDDATA): H.264 in Matroska
#     (a damaged P-frame, IDR frame or B-frame; two damaged B-frames in a VFR clip), ProRes
#     in MOV and MJPEG in AVI (intra-only), with 1 and 8 decoder threads: the reader must
#     drop them, and their frame times show the previous frame. With a damaged first GOP,
#     its frames must fail with an error, and the other frames must decode. AV1 (libdav1d,
#     which reports damage as AVERROR(ENOMEM) with threads) with two scrambled frames.
#     CineForm in MOV (its decoder flags no frame as a keyframe, issue #312) with two damaged
#     frames: the frames after each one must decode. MPEG-4 Part 2 in MOV without a sync-sample
#     table (every packet has the keyframe flag) with a damaged first keyframe: the P-frames up
#     to the next keyframe must fail (not decode from a gray frame), the later frames must decode,
#     in every order; and without damage, every frame must decode in every order, also with B-frames
#     and in MPEG-2 (issue #366: a seek landed on a P-frame, decoded from a gray frame). Longer ones (MPEG-4, H.264,
#     MPEG-2), in reverse order, must not decode from the start of the file for each request, also with a GOP longer than
#     the first retry (H.264, 5 s) (issue #440). HEVC in such a MOV with a damaged first
#     IDR picture: the frames from the next IDR picture on must be those of the clean file (issue #441).
#     FFV1 with slice CRCs and two damaged frames: the decoder reports the time of the damage in seconds, from the
#     packet time base that the reader gives it (issue #684).
#   * A ProRes run of 100 frames with damaged slices, which the decoder conceals: they fail as a run of damaged
#     packets, and a random order must not decode the run again for each request (issue #434).
#   * H.264 with intra refresh in MP4 (recovery points instead of IDR frames): every frame after seeks, and a bound on
#     the bytes read in reverse order (issue #442); with damage, without and with B-frames (issues #516, #543), the
#     frames from the second keyframe after the restart. Edit-list pre-rolls (MP4, and a MOV stream copy): seeks into the
#     first GOP do not decode from the start of the file.
#   * Truncated ProRes, MJPEG and v210 in MOV (faststart), and MJPEG and H.264 with B-frames (also with AAC) in
#     Matroska (#189): the missing frames fail with an error, sequentially and after a seek.
#   * Intra-only codecs found from their codec descriptor (v210, rawvideo, HuffYUV, JPEG-LS, JPEG 2000,
#     Hap) with damaged packets: the other frames must give the images of the clean file in every order.
#   * MPEG-TS with a continuity counter error (a packet flagged as corrupt, but not at the end
#     of the file): every frame must decode.
#   * Clean VP9 (WebM, 8 and 10 bits, with and without alt-ref frames) and AV1, with 1, 4 and 8
#     decoder threads: every frame must be that of a lossless copy, in every order (issue #159).
#   * Forward requests (#311): H.264 in MP4, Matroska and MPEG-TS with a GOP of 50 frames, decoded in an order with
#     forward jumps in a GOP (decoded forward, without a seek), across a keyframe and backward (which seek); H.264
#     MPEG-TS with a 20 s timestamp jump, and MPEG-4 ASF without an index, where requests far ahead seek; HEVC MP4
#     with open GOPs, where requests close ahead decode forward, also leading pictures.
#   * Open-GOP HEVC and H.264 in MP4 (#328): a seek for a leading picture decodes from the keyframe before, not from
#     the start of the file (--order-no-start-seek), with at most 2 seeks per request; and open-GOP H.264 in MPEG-TS,
#     whose index is not used for that: at most 2 seeks per request too (--order-max-seeks).
#     HEVC MP4 with a CRA every 2 frames (#162): the same, every frame must be the sequential one.
#   * MOV with broken timestamps (the PTS of a P-frame and a B-frame are swapped, so
#     that one frame time has two frames and another one none): every frame must
#     decode, and give the same image sequentially and after a seek, except at these
#     two frame times (see check_swapped).
#   * The Y'CbCr matrix and range of the conversion to RGB (see check_color): a constant Y'CbCr color in
#     lossless H.264 (tags in the VUI) and 10-bit FFV1 in Matroska (tags in the container), tagged bt709,
#     bt470bg, smpte170m, bt2020nc, fcc and smpte240m, in video and full range, and untagged (SD and 720p),
#     and the --matrix and --range overrides: the decoded RGB must be the one computed from the matrix and the range.
#   * The bit depth (see check_bitdepth, issue #213): a horizontal gray ramp with one code value per column in
#     10-bit VP9 (4:2:0 and 4:2:2), AV1, HEVC Main 10 and H.264 High 10, 12-bit VP9, 16-bit Bayer FFV1, and an 8-bit
#     VP9 control: the reader must report the bit depth of the decoded pixel format, and decode the ramp without
#     8-bit steps.
#   * 10-bit DNxHR 444 with full-scale white (see check_dnxhr_white, issue #266): no sample may decode to black; an
#     expected failure (XFAIL) when the linked libavcodec itself does (its C 10-bit IDCT, unpatched).
#   * Alpha and palettes (see check_alpha, issues #321 and #375): half-transparent PNG pal8 (MOV, NUT), PNG ya8 and
#     ya16be (MOV) and FFV1 ya8 (NUT) must give RGBA with the alpha of the clip; GIF and PNG rgba are controls, and opaque
#     PNG gray and rgb24 give RGB. Opaque pal8 (PNG in MOV, raw in MOV and AVI) must give its colors with an
#     alpha of 255, also after seeks (AVI and MOV give the palette only with the first packet). VP8 and VP9 with
#     alpha in WebM (#642) give RGBA with their alpha where the libvpx decoders are, else RGB and a warning.
#   * HEVC with an alpha layer (part hevc-alpha, #642): a half-transparent clip, made by the first HEVC encoder of the
#     ffmpeg CLI that writes an alpha layer, must give RGBA with its alpha; without such an encoder, it is skipped.
# Clips whose encoder is not available in the ffmpeg CLI are skipped (a "SKIPPED: " line; the last line gives their
# number).
#
# Usage: run_ffmpeg_read_test.sh [PART]. The sections are grouped into parts (the "if part NAME; then" blocks below),
# which ctest runs as the tests test-ffmpeg-read-NAME (tests/CMakeLists.txt reads the names of the parts here), in
# parallel under ctest -j: each part makes its own clips, in its own temporary directory. Without PART, every part runs.
#
# Environment:
#   FFMPEG_READ_TEST_STRICT=1  (CI) a skipped section fails the run (a "FAIL: unexpected skip" line), unless its
#                              reason matches FFMPEG_READ_TEST_EXPECTED_SKIPS (#198). Default: skips only count.
#   FFMPEG_READ_TEST_EXPECTED_SKIPS=ERE
#                              with FFMPEG_READ_TEST_STRICT=1, the skips that don't fail: a bash extended regular
#                              expression, matched against the reason of the SKIPPED line (e.g. 'no hap encoder';
#                              the harness's: 'no decoder in the linked libavcodec: CLIP'). An invalid one is an
#                              error (exit status 2); a pattern that never matches is allowed, and not reported.
#   FFMPEG_READ_TEST_EXPECTED_XFAILS="NAME..."
#                              the expected failures (XFAIL) that must happen: if one passes (XPASS), the run fails, so
#                              that it is removed from the list. With FFMPEG_READ_TEST_STRICT=1, an expected failure
#                              that is not listed fails the run. Names: dnxhr-10bit-white (check_dnxhr_white).
#   FFMPEG_READ_TEST_KEEP=dir  generate the clips in dir (with a PART, in dir/PART) and keep them
#   FFMPEG_READ_TEST_ARGS=...  extra harness arguments (e.g. --verbose)
#   FFMPEG_READ_TEST_COMMAND_TIMEOUT=seconds
#                              the time each run of ffmpeg, ffprobe or the harness may take (a whole number, default
#                              300; 0: no limit); one that takes longer is killed, named in a "TIMEOUT: " line, and
#                              fails the run
#   FFMPEG_READ_TEST_BIN=path  the harness (required): ctest -R '^test-ffmpeg-read-' sets it to the CMake build's
#                              ffmpeg_read_test; by hand, e.g. FFMPEG_READ_TEST_BIN=build/tests/ffmpeg_read_test
#
# Exit status: 0 = all passed, 2 = usage error, 77 = the only check of a part run alone (hevc-alpha) was skipped (a
# ctest skip), other = a failure was detected.
set -euo pipefail

only_part="${1:-}"
# (a part name is [a-z0-9-]+, as tests/CMakeLists.txt and ffmpeg_read_strict_test.sh read them)
if [ $# -gt 1 ] || { [ -n "$only_part" ] && { ! [[ "$only_part" =~ ^[a-z0-9-]+$ ]] ||
    ! grep -qxF "if part $only_part; then" "${BASH_SOURCE[0]}"; }; }; then
    echo "usage: $0 [PART], PART one of: $(sed -n 's/^if part \([a-z0-9-][a-z0-9-]*\); then$/\1/p' "${BASH_SOURCE[0]}" | tr '\n' ' ')" >&2
    exit 2
fi
# part NAME: whether the sections of the part NAME run
part() { [ -z "$only_part" ] || [ "$only_part" = "$1" ]; }

bin="${FFMPEG_READ_TEST_BIN:-}"
if [ -z "$bin" ] || [ ! -x "$bin" ]; then
    echo "error: FFMPEG_READ_TEST_BIN='$bin' is not the ffmpeg_read_test program. Run ctest --test-dir build -R '^test-ffmpeg-read-'," >&2
    echo "  or build it (cmake --build build --target ffmpeg_read_test) and set FFMPEG_READ_TEST_BIN=build/tests/ffmpeg_read_test." >&2
    exit 2
fi
if ! command -v ffmpeg >/dev/null 2>&1; then
    echo "error: ffmpeg CLI not found (needed to generate test clips)." >&2
    exit 2
fi

# [[ =~ ]] returns 2 on an invalid regular expression: say so once, rather than failing every skip as unexpected
if [ -n "${FFMPEG_READ_TEST_EXPECTED_SKIPS:-}" ]; then
    status=0
    [[ "" =~ $FFMPEG_READ_TEST_EXPECTED_SKIPS ]] || status=$?
    if [ "$status" -eq 2 ]; then
        echo "error: FFMPEG_READ_TEST_EXPECTED_SKIPS is not a valid extended regular expression: $FFMPEG_READ_TEST_EXPECTED_SKIPS" >&2
        exit 2
    fi
fi

if [ -n "${FFMPEG_READ_TEST_KEEP:-}" ]; then
    tmp="$FFMPEG_READ_TEST_KEEP${only_part:+/$only_part}"
    mkdir -p "$tmp"
else
    tmp="$(mktemp -d)"
    removeTmp=1
fi
# (watchdogPid: the watchdog of the time limits, below)
watchdogPid=""
trap '[ -z "$watchdogPid" ] || kill "$watchdogPid" 2>/dev/null || true; [ -z "${removeTmp:-}" ] || rm -rf "$tmp"' EXIT

# Each run of the ffmpeg and ffprobe CLIs and of the harness ends within FFMPEG_READ_TEST_COMMAND_TIMEOUT seconds
# (default 300; 0: no limit): a command takes a few seconds, a part at most a few minutes, and ctest stops a part at
# 1800 s without saying where it was. ffmpeg and ffprobe are shell functions, and $bin (the harness, also run by the
# CR LF wrapper of the timecode part, a /bin/sh script) is a wrapper script; both run the program under timeout(1)
# (GNU coreutils, also MSYS2's, or the BSD one of macOS). A command that times out is killed, and its line "TIMEOUT: ..."
# (the command and its arguments, with the file it read) is printed at once, on the script's own stderr (fd 9: the
# sections send the commands' output to files), and again at the end, where it fails the run. Without a timeout(1)
# that takes these options, the commands run unbounded.
# On MS Windows, a hang once reached ctest's limit with no TIMEOUT line (CI run 52279833104: test-ffmpeg-read-formats,
# in the check_alpha section "Palette: raw pal8 (DIB) in AVI", all of whose commands are bounded): timeout(1) did not
# end the command, or the shell itself hung (between two commands, or in the wait for one that had exited). So bounded
# records each command, with the pid of its timeout(1), in $progressFile when it starts and when it ends, and a
# watchdog (a background loop of this script) checks that file every 10 s. When it hasn't changed for 60 s more than
# the limit (timeout(1) sends TERM at the limit and KILL 30 s later), the watchdog prints a "TIMEOUT: " line that names
# the command and records it. If the command's timeout(1) is still there, the watchdog kills it with its processes
# (taskkill /T on MS Windows, where they are native processes; elsewhere through pgrep -P), and the script goes on; if
# nothing changes in the next 60 s, it kills the script and its processes. If the command had exited, or none was
# running (the line then names the last one that ended), it kills the script and its processes at once (the script
# then prints nothing more): each child of the script but the watchdog with its processes, then the script.
commandTimeout="${FFMPEG_READ_TEST_COMMAND_TIMEOUT:-300}"
if ! [[ "$commandTimeout" =~ ^[0-9]+$ ]]; then
    echo "error: FFMPEG_READ_TEST_COMMAND_TIMEOUT='$commandTimeout' is not a number of seconds (0: no limit)." >&2
    exit 2
fi
exec 9>&2
timeoutsFile="$tmp/timeouts.txt"
: > "$timeoutsFile"
# bounded NAME PROGRAM ARGS...: runs PROGRAM ARGS under the timeout; on a timeout, prints and records NAME ARGS
# (in the background, so that its pid is known: its standard input is then /dev/null, so a command that must read
# its standard input can't use bounded; and bash ignores SIGINT and SIGQUIT there, so they are reset for a ^C of a run
# by hand to stop it)
bounded() {
    local name="$1" program="$2" start=$SECONDS status=0 arg line pid
    shift 2
    line="$name"
    for arg in "$@"; do
        if [ -n "$arg" ] && [[ "$arg" != *[!A-Za-z0-9_./:=,+@%-]* ]]; then
            line="$line $arg"
        else
            line="$line '${arg//\'/\'\\\'\'}'"
        fi
    done
    (
        trap - INT QUIT
        exec "$timeoutBin" --foreground -k 30 -s TERM "$commandTimeout" "$program" "$@"
    ) &
    pid=$!
    echo "$pid $SECONDS running: $line" > "$progressFile"
    wait "$pid" || status=$?
    echo "$pid $SECONDS ended: $line" > "$progressFile"
    # (124: timed out; 137: killed by timeout's -k with GNU timeout, or by anything else, hence the elapsed time)
    if [ "$status" -eq 124 ] || [ "$status" -eq 137 ]; then
        if [ "$status" -eq 124 ] || [ $((SECONDS - start)) -ge "$commandTimeout" ]; then
            line="TIMEOUT: $name did not finish in $commandTimeout s and was killed: $line"
            echo "$line" >> "$timeoutsFile"
        else
            line="KILLED: $name was killed (status 137) after $((SECONDS - start)) s: $line"
        fi
        { echo "$line" >&9; } 2>/dev/null || echo "$line" >&2
    fi
    return "$status"
}
progressFile="$tmp/progress.txt"
: > "$progressFile"
# children PID: the pids of the processes that PID started (on MS Windows, through MSYS2's /proc, which has no pgrep)
children() {
    local proc ppid
    if [ -r "/proc/$1/winpid" ]; then
        for proc in /proc/[0-9]*; do
            { IFS= read -r ppid < "$proc/ppid"; } 2>/dev/null || continue
            [ "$ppid" != "$1" ] || echo "${proc#/proc/}"
        done
    else
        pgrep -P "$1" || true
    fi
}
# kill_tree PID [EXCEPT]: kills the process PID and the processes it started, except the process EXCEPT and those it
# started (not stopped first: a stopped process makes the kernel send SIGHUP to its process group when it is orphaned).
# On MS Windows, the native processes are not MSYS2's children of their MSYS2 parent's pid, so a tree without EXCEPT
# is killed with taskkill /T.
kill_tree() {
    local winpid child
    if [ -z "${2:-}" ] && [ -r "/proc/$1/winpid" ] && command -v taskkill >/dev/null 2>&1; then
        IFS= read -r winpid < "/proc/$1/winpid" || true
        taskkill //F //T //PID "$winpid" >/dev/null 2>&1 || true
    else
        # (the children first: once PID is gone, they are no longer its children)
        for child in $(children "$1"); do
            [ "$child" = "${2:-}" ] || kill_tree "$child"
        done
        kill -KILL "$1" 2>/dev/null || true
    fi
}
# watchdog: the background loop that ends the hangs that timeout(1) does not end (see above); its output is on fd 9
watchdog() {
    local seen="" changed=$SECONDS killedAt="" state cmd pid limit=$((commandTimeout + 60)) line self
    # (this loop's pid: bash 3.2, macOS's /bin/bash, has no BASHPID; the sh that the substitution execs is its child)
    self="${BASHPID:-$(exec sh -c 'echo "$PPID"')}"
    while sleep 10 9>&-; do
        kill -0 "$scriptPid" 2>/dev/null || return 0
        state=""
        IFS= read -r state < "$progressFile" || true
        if [ "$state" != "$seen" ]; then
            seen="$state"
            changed=$SECONDS
            killedAt=""
            continue
        fi
        # ($seen: "PID SECONDS running: COMMAND" or "PID SECONDS ended: COMMAND", or empty before the first command)
        pid="${seen%% *}"
        state="${seen#* * }"
        cmd="${state#*: }"
        if [ -n "$killedAt" ]; then
            [ $((SECONDS - killedAt)) -ge 60 ] || continue
            line="TIMEOUT: nothing changed in 60 s after ${cmd%% *} was killed: the script was killed with its"
            line="$line processes"
        elif [ $((SECONDS - changed)) -lt "$limit" ]; then
            continue
        else
            case "$state" in
            "running: "*)
                if kill -0 "$pid" 2>/dev/null; then
                    line="TIMEOUT: ${cmd%% *} was still running $limit s after it started (timeout(1) did not end it in"
                    line="$line $commandTimeout s) and was killed with its processes: $cmd"
                    echo "$line" >> "$timeoutsFile"
                    { echo "$line" >&9; } 2>/dev/null || true
                    kill_tree "$pid"
                    killedAt=$SECONDS
                    continue
                fi
                line="TIMEOUT: the script did not go on in $limit s after the start of ${cmd%% *}, which has"
                line="$line exited, and was killed with its processes: $cmd"
                ;;
            "ended: "*)
                line="TIMEOUT: the script did nothing for $limit s after ${cmd%% *} ended, and was killed with its"
                line="$line processes: $cmd"
                ;;
            *)
                line="TIMEOUT: the script did nothing for $limit s before its first command, and was killed with"
                line="$line its processes"
                ;;
            esac
        fi
        echo "$line" >> "$timeoutsFile"
        { echo "$line" >&9; } 2>/dev/null || true
        # (except this loop, which then ends)
        kill_tree "$scriptPid" "$self"
        return 0
    done
}
timeoutBin=""
if [ "$commandTimeout" -gt 0 ]; then
    if timeoutBin="$(command -v timeout)" && "$timeoutBin" --foreground -k 1 -s TERM 10 true >/dev/null 2>&1; then
        ffmpegBin="$(command -v ffmpeg)"
        ffmpeg() { bounded ffmpeg "$ffmpegBin" "$@"; }
        if ffprobeBin="$(command -v ffprobe)"; then
            ffprobe() { bounded ffprobe "$ffprobeBin" "$@"; }
        fi
        boundedHarness="$tmp/bounded_harness.sh"
        {
            echo '#!/usr/bin/env bash'
            declare -p commandTimeout timeoutsFile timeoutBin progressFile
            declare -f bounded
            printf 'bounded ffmpeg_read_test %q "$@"\n' "$bin"
        } > "$boundedHarness"
        chmod +x "$boundedHarness"
        bin="$boundedHarness"
        scriptPid=$$
        watchdog </dev/null >/dev/null 2>&1 &
        watchdogPid=$!
    else
        echo "NOTE: no timeout(1) that takes --foreground, -k and -s: the commands run without a time limit"
        timeoutBin=""
    fi
fi

# skip REASON: the current section is not run; the last line gives their number. ctest hides the output of a passing
# test: in CI, tests/ctest_skips.sh lists these lines (#309), and FFMPEG_READ_TEST_STRICT=1 fails on the unexpected
# ones (count_skip).
nskipped=0
# set by a part whose only check is skipped: a run of that part alone then exits with status 77 (see the end)
partSkipped=0
skip() {
    echo "SKIPPED: $*"
    count_skip "$*"
}
# count_skip REASON: counts a skipped section whose "SKIPPED: " line is already printed (by skip, or by the harness
# when it exits with status 77); with FFMPEG_READ_TEST_STRICT=1, fails the run (rc=1) unless REASON matches
# FFMPEG_READ_TEST_EXPECTED_SKIPS.
count_skip() {
    nskipped=$((nskipped + 1))
    if [ "${FFMPEG_READ_TEST_STRICT:-0}" = 1 ]; then
        local expected="${FFMPEG_READ_TEST_EXPECTED_SKIPS:-}"
        # (an invalid pattern stopped the script at its start)
        if [ -z "$expected" ] || ! [[ "$1" =~ $expected ]]; then
            echo "FAIL: unexpected skip (FFMPEG_READ_TEST_STRICT=1): $1"
            rc=1
        fi
    fi
}

NFRAMES=40
ramp() {
    # ramp RATE: the lavfi source of a gray ramp at RATE fps, generated directly in the pixel format RAMP_PIX_FMT
    # (default yuv420p). A clip in a full-range format (e.g. yuvj420p for MJPEG) sets RAMP_PIX_FMT to it: otherwise
    # the ffmpeg CLI converts the full-range gray to yuv420p and back, and that round trip through the video range
    # loses a luma level on every FFmpeg version (32 becomes 31, hidden by the --ramp tolerance of 0.4 * 4 = 1.6),
    # to which FFmpeg n8.0 adds a chroma bias (issue #345).
    # RAMP_SIZE: the size (default 128x128).
    echo "color=c=gray:s=${RAMP_SIZE:-128x128}:r=$1,format=gray,geq=lum='16+4*N':cb=128:cr=128,format=${RAMP_PIX_FMT:-yuv420p}"
}
have_encoder() {
    # Not `ffmpeg ... | grep -q`: grep -q exits at the first match, ffmpeg then gets SIGPIPE if it still
    # writes, and with pipefail the pipeline fails, which skipped the clips of that encoder at random.
    local help
    help="$(ffmpeg -hide_banner -h "encoder=$1" 2>/dev/null)" || return 1
    [[ "$help" == "Encoder $1 "* || "$help" == *$'\n'"Encoder $1 "* ]]
}
have_decoder() {
    # (as have_encoder)
    local help
    help="$(ffmpeg -hide_banner -h "decoder=$1" 2>/dev/null)" || return 1
    [[ "$help" == "Decoder $1 "* || "$help" == *$'\n'"Decoder $1 "* ]]
}
X264="-c:v libx264 -g 8 -bf 2 -pix_fmt yuv420p"

rc=0
# Several clips are edited with perl (e.g. a MOV without a sync-sample table), and their checks are skipped without
# it. CI (where GitHub sets CI) hides the SKIPPED lines: there, a missing perl fails instead.
if [ -n "${CI:-}" ] && ! command -v perl >/dev/null 2>&1; then
    echo "FAIL: no perl (CI is set): the checks of the clips edited with perl would be skipped"
    rc=1
fi
# generate NAME DESCRIPTION ENCODER LAVFI_SOURCE FFMPEG_OUTPUT_ARGS... [-- FFMPEG_INPUT_ARGS...]
# Prints the header of a check and makes $tmp/NAME from $NFRAMES frames of LAVFI_SOURCE. Fails (SKIPPED) without
# the ENCODER, or (FAIL, rc=1) if ffmpeg fails. FFMPEG_INPUT_ARGS, after "--", are extra ffmpeg inputs, before
# LAVFI_SOURCE (e.g. an audio track: LAVFI_SOURCE is then input 1).
generate() {
    local name="$1" desc="$2" encoder="$3" source="$4"
    shift 4
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return 1
    fi
    local outargs=() inargs=()
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do
        outargs+=("$1")
        shift
    done
    if [ $# -gt 0 ]; then
        shift
        inargs=("$@")
    fi
    if ! ffmpeg -y -loglevel error ${inargs[@]+"${inargs[@]}"} -f lavfi -i "$source" -frames:v "$NFRAMES" ${outargs[@]+"${outargs[@]}"} "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return 1
    fi
}

# check_frames NAME DESCRIPTION ENCODER RATE EXPECTED_FRAMES FIRST_FRAME FFMPEG_OUTPUT_ARGS... [-- FFMPEG_INPUT_ARGS...]
# A gray ramp of $NFRAMES frames, of which the reader must report EXPECTED_FRAMES, the first one
# being ramp frame FIRST_FRAME (0-based), e.g. if an edit list does not display the first frames.
# FFMPEG_INPUT_ARGS: see generate(). CHECK_HARNESS_ARGS are extra harness arguments (e.g. --order ...: the harness
# decodes that order in a newly opened file, after the sequential decode).
check_frames() {
    local name="$1" desc="$2" encoder="$3" rate="$4" expected="$5" first="$6"
    shift 6
    generate "$name" "$desc" "$encoder" "$(ramp "$rate")" "$@" || return 0
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --monotonic --tol 3 --ramp "$((16 + 4 * first)),4" --frames "$expected" ${CHECK_HARNESS_ARGS:-} ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check NAME DESCRIPTION ENCODER RATE FFMPEG_OUTPUT_ARGS... [-- FFMPEG_INPUT_ARGS...]
check() {
    local name="$1" desc="$2" encoder="$3" rate="$4"
    shift 4
    check_frames "$name" "$desc" "$encoder" "$rate" "$NFRAMES" 0 "$@"
}

# check_count NAME DESCRIPTION ENCODER LAVFI_SOURCE FFMPEG_OUTPUT_ARGS...
# Only the number of frames ($NFRAMES) and the frame rate (24 fps) of a 24 fps clip of LAVFI_SOURCE, without
# decoding it. The open is not bounded (unlike check_open): it may read the whole file to count the frames.
check_count() {
    local name="$1" desc="$2" encoder="$3" source="$4"
    shift 4
    generate "$name" "$desc" "$encoder" "$source" "$@" || return 0
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --frames "$NFRAMES" --fps 24 --open-only ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check_vfr NAME DESCRIPTION FRAMES AFTER JUMP SPACING AUDIO_SECONDS EXPECTED_FRAMES FFMPEG_OUTPUT_ARGS...
# A 24 fps gray ramp of FRAMES frames with timestamp gaps: frame N (0-based) is at frame N
# up to AFTER, then at AFTER + JUMP + SPACING * (N - AFTER - 1). If AUDIO_SECONDS is not 0,
# a silent audio track of that duration is added, to make the movie longer. If
# EXPECTED_FRAMES is not 0, it is the number of frames the reader must report. A frame in a
# timestamp gap holds the previous frame (#146).
check_vfr() {
    local name="$1" desc="$2" n="$3" after="$4" jump="$5" spacing="$6" audio="$7" expected="$8"
    shift 8
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    local positions="" i pos
    for ((i = 0; i < n; i++)); do
        if [ "$i" -le "$after" ]; then
            pos=$i
        else
            pos=$((after + jump + spacing * (i - after - 1)))
        fi
        positions="${positions:+$positions,}$pos"
    done
    local audioin=()
    if [ "$audio" != 0 ]; then
        audioin=(-f lavfi -t "$audio" -i anullsrc=r=48000:cl=mono)
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" ${audioin[@]+"${audioin[@]}"} \
        -vf "trim=end_frame=$n,setpts=if(lte(N\,$after)\,N\,$after+$jump+$spacing*(N-$after-1))/(24*TB)" \
        -fps_mode passthrough $X264 "$@" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    local framesarg=()
    if [ "$expected" != 0 ]; then
        framesarg=(--frames "$expected")
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --tol 3 --ramp 16,4 --positions "$positions" ${framesarg[@]+"${framesarg[@]}"} ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check_audio NAME DESCRIPTION ENCODER AUDIO_SECONDS EXPECTED_FRAMES FFMPEG_OUTPUT_ARGS...
# A gray ramp of $NFRAMES frames at 24 fps with a silent audio track of AUDIO_SECONDS, of which the reader must
# report EXPECTED_FRAMES: with a longer audio track, the frames after the last one hold it (--positions).
check_audio() {
    local name="$1" desc="$2" encoder="$3" audio="$4" expected="$5"
    shift 5
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    local positions="" i
    for ((i = 0; i < NFRAMES; i++)); do
        positions="${positions:+$positions,}$i"
    done
    # (a trim, not -frames:v, which would also end the audio)
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -f lavfi -t "$audio" -i anullsrc=r=48000:cl=mono \
        -vf "trim=end_frame=$NFRAMES" "$@" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --tol 3 --ramp 16,4 --positions "$positions" --frames "$expected" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check_large_nut NAME DESCRIPTION AUDIO_SECONDS EXPECTED_FRAMES FFMPEG_OUTPUT_ARGS... [-- HARNESS_ARGS...]
# A 60-frame 24 fps 640x480 gray ramp with noise, in NUT (about 10 MB in FFV1 or lossless H.264: the last packets
# are more than 4 MB after the start, so the end must be found by a seek), with a silent audio track of
# AUDIO_SECONDS if it is not 0. The reader must report EXPECTED_FRAMES: with a longer audio track, the frames after
# the last one hold it (--positions). FFMPEG_OUTPUT_ARGS select the encoder (the first one is -c:v ENCODER), and
# HARNESS_ARGS are passed to the harness.
check_large_nut() {
    local name="$1" desc="$2" audio="$3" expected="$4" encoder="$6"
    shift 4
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    local outargs=() harnessargs=()
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do
        outargs+=("$1")
        shift
    done
    if [ $# -gt 0 ]; then
        shift
        harnessargs=("$@")
    fi
    local n=60 positions="" i
    for ((i = 0; i < n; i++)); do
        positions="${positions:+$positions,}$i"
    done
    local audioin=()
    if [ "$audio" != 0 ]; then
        audioin=(-f lavfi -t "$audio" -i anullsrc=r=48000:cl=mono -c:a pcm_s16le)
    fi
    # (a trim, not -frames:v, which would also end the audio)
    if ! ffmpeg -y -loglevel error -f lavfi -i "color=c=gray:s=640x480:r=24,format=gray,geq=lum='16+3*N+16*(random(1)-0.5)':cb=128:cr=128,format=yuv420p" \
        ${audioin[@]+"${audioin[@]}"} -vf "trim=end_frame=$n" "${outargs[@]}" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --tol 3 --ramp 16,3 --positions "$positions" --frames "$expected" ${harnessargs[@]+"${harnessargs[@]}"} \
        ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# The source for the clips with a corrupted frame: a textured ramp, so that the frames
# are large enough to be corrupted without losing the frame.
texramp() {
    echo "color=c=gray:s=128x128:r=24,format=gray,geq=lum='16+4*N+12*sin(X*0.7+N)*sin(Y*0.5)':cb=128:cr=128,format=yuv420p"
}

# check_corrupt NAME DESCRIPTION FRAMES JUMP SPACING AUDIO_SECONDS MAX_SEEKS
# A VFR textured ramp of FRAMES frames in Matroska with fixed B-frames, where frame N
# (0-based) is at frame N up to 12, then at 12 + JUMP + SPACING * (N - 13), and where the
# frame at frame 12, just before the first gap, is corrupted. If AUDIO_SECONDS is not 0,
# a silent audio track of that duration is added, to make the movie longer. If MAX_SEEKS
# is not 0, decoding every frame sequentially must not seek more than that.
check_corrupt() {
    local name="$1" desc="$2" n="$3" jump="$4" spacing="$5" audio="$6" maxseeks="$7"
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    local audioin=() audioout=()
    if [ "$audio" != 0 ]; then
        audioin=(-f lavfi -t "$audio" -i anullsrc=r=48000:cl=mono)
        audioout=(-c:a pcm_s16le)
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(texramp)" ${audioin[@]+"${audioin[@]}"} \
        -vf "trim=end_frame=$n,setpts=if(lte(N\,12)\,N\,12+$jump+$spacing*(N-13))/(24*TB)" -fps_mode passthrough \
        -c:v libx264 -g 8 -bf 2 -x264-params b-adapt=0 -pix_fmt yuv420p ${audioout[@]+"${audioout[@]}"} "$tmp/clean_$name"; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    # Overwrite 8 bytes at 2/3 of the packet of frame 12 (Matroska timestamps are in
    # milliseconds: it is at 500 ms), in the slice data: the frame still decodes, with errors
    # (the bitstream filter noise may instead make the packet undecodable).
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    local pos size
    read -r pos size < <(ffprobe -v error -select_streams v:0 -show_entries packet=pts,pos,size -of compact "$tmp/clean_$name" |
        awk -F'|' '{ delete v; for (i = 2; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] } if (v["pts"] == 500) print v["pos"], v["size"] }')
    if [ -z "${pos:-}" ] || [ -z "${size:-}" ]; then
        echo "FAIL: no packet at 500 ms in clean_$name"
        rc=1
        return
    fi
    cp "$tmp/clean_$name" "$tmp/$name"
    printf '\377\377\377\377\377\377\377\377' | dd of="$tmp/$name" bs=1 seek=$((pos + size * 2 / 3)) conv=notrunc 2>/dev/null
    local positions="" i
    for ((i = 0; i < n; i++)); do
        positions="${positions:+$positions,}$((i <= 12 ? i : 12 + jump + spacing * (i - 13)))"
    done
    local seeksarg=()
    if [ "$maxseeks" != 0 ]; then
        seeksarg=(--max-seeks "$maxseeks")
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --tol 3 --positions "$positions" ${seeksarg[@]+"${seeksarg[@]}"} ${FFMPEG_READ_TEST_ARGS:-} 2>/dev/null || rc=1
}

# check_mkv_length NAME DESCRIPTION FFMPEG_OUTPUT_ARGS...
# A 40-frame ramp in Matroska with a start time of 0.5 s (and a cluster every 100 ms), whose duration
# is then rewritten as a length (without the start time), as mkvmerge writes split parts: the
# duration is not the end of the movie, which must not be cut (with a long GOP, the cues, which only
# index keyframes, do not show it).
check_mkv_length() {
    local name="$1" desc="$2"
    shift 2
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v perl >/dev/null 2>&1; then
        skip "no perl"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" -c:v libx264 -bf 2 -pix_fmt yuv420p "$@" -output_ts_offset 0.5 -cluster_time_limit 100 "$tmp/clean_$name"; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    # The segment duration is an 8-byte float (EBML ID 0x4489), in milliseconds: subtract the start time.
    if ! perl -e '
        local $/; open(my $f, "<:raw", $ARGV[0]) or die; my $d = <$f>; close($f);
        my $i = index($d, "\x44\x89\x88"); die "no 8-byte duration\n" if $i < 0;
        substr($d, $i + 3, 8) = pack("d>", unpack("d>", substr($d, $i + 3, 8)) - 500);
        open(my $o, ">:raw", $ARGV[1]) or die; print $o $d; close($o);' "$tmp/clean_$name" "$tmp/$name"; then
        echo "FAIL: could not rewrite the duration of clean_$name"
        rc=1
        return
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --monotonic --tol 3 --ramp 16,4 --frames "$NFRAMES" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check_flv_overhang NAME DESCRIPTION
# A 40-frame ramp in FLV without the duration metadata, with an AAC audio track that ends less than a
# frame after the last video frame: it must not add a frame.
check_flv_overhang() {
    local name="$1" desc="$2"
    echo "== $desc =="
    if ! have_encoder libx264 || ! have_encoder aac; then
        skip "no libx264 or aac encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" $X264 "$tmp/video_$name.mkv" ||
        ! ffmpeg -y -loglevel error -f lavfi -t 1.70 -i anullsrc=r=48000:cl=mono -c:a aac "$tmp/audio_$name.m4a" ||
        ! ffmpeg -y -loglevel error -i "$tmp/video_$name.mkv" -i "$tmp/audio_$name.m4a" -map 0:v -map 1:a -c copy \
            -flvflags no_duration_filesize "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --monotonic --tol 3 --ramp 16,4 --frames "$NFRAMES" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check_open NAME DESCRIPTION EXPECTED_FRAMES MAX_OPEN_BYTES [HARNESS_ARGS...]
# Opens the existing clip $tmp/NAME: the reader must report EXPECTED_FRAMES frames, and the open must read
# at most MAX_OPEN_BYTES bytes (e.g. finding the end of the movie must not read the whole file).
check_open() {
    local name="$1" desc="$2" expected="$3" maxbytes="$4"
    shift 4
    echo "== $desc =="
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --frames "$expected" --max-open-bytes "$maxbytes" --open-only "$@" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check_ss_copy NAME DESCRIPTION EXPECTED_FRAMES SEEK FFMPEG_OUTPUT_ARGS...
# A stream copy from SEEK seconds (not a keyframe) of a 100-frame 25 fps H.264 clip with B-frames and
# audio, for 1.6 s: the copy has a gap in its timestamps (fewer samples than frame times), and the last
# sample must be counted. CHECK_HARNESS_ARGS: as in check_frames.
check_ss_copy() {
    local name="$1" desc="$2" expected="$3" seek="$4"
    shift 4
    echo "== $desc =="
    if ! have_encoder libx264 || ! have_encoder aac; then
        skip "no libx264 or aac encoder in the ffmpeg CLI"
        return
    fi
    if [ ! -f "$tmp/ss_source.mp4" ] && ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=size=160x120:rate=25 -f lavfi -i sine=sample_rate=48000 \
        -frames:v 100 -t 4 -c:v libx264 -preset veryfast -g 12 -bf 2 -c:a aac "$tmp/ss_source.mp4"; then
        echo "FAIL: could not generate ss_source.mp4"
        rc=1
        return
    fi
    if ! ffmpeg -y -loglevel error -ss "$seek" -i "$tmp/ss_source.mp4" -t 1.6 -c copy "$@" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --tol 3 --frames "$expected" ${CHECK_HARNESS_ARGS:-} ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}

# check_damaged NAME DESCRIPTION ENCODER SETPTS PACKETS GAPS CONCEALED FAIL FFMPEG_OUTPUT_ARGS...
# A 40-frame gray ramp at 24 fps, with the timestamps SETPTS (a setpts expression in frames, or N
# for CFR), where the packets PACKETS (0-based, in decoding order, e.g. "13 27") are damaged: the
# noise bitstream filter modifies each of their bytes, so that the decoder rejects them
# (AVERROR_INVALIDDATA). The reader must drop them and go on decoding (#158), with 1 and with 8 decoder
# threads (frame threads):
#   * CFR: the frames GAPS (1-based, e.g. "14,28") of the damaged packets are gaps, which show
#     the previous frame, with its ramp content (--gaps). The frames CONCEALED (e.g. the GOP of a
#     damaged reference frame, and the frames before it, which the decoder may output late or not
#     at all) must decode, but their content may be anything that the decoder gives (--concealed).
#   * VFR (SETPTS is not N): the frames of the other packets are given by their timestamps
#     (--positions), and a frame in a gap must be identical to the frame displayed at that time.
#   * If FAIL (1-based, e.g. "1,2") is not empty, these frames cannot be decoded at all (e.g. the
#     first GOP is damaged), and must fail with an error (--fail).
# CHECK_DAMAGED_ARGS are extra harness arguments (e.g. --fresh F1,F2,...). CHECK_DAMAGED_NOISE (default 1: every byte)
# is the noise amount of the damaged packets: e.g. 60 modifies about one byte in 60, which damages slices of a ProRes
# frame that the decoder still outputs, with decode_error_flags. With CHECK_DAMAGED_NOISE, the ffmpeg CLI must decode
# every frame, and warn "corrupt decoded frame" once per damaged packet, with 1 thread: otherwise the damage did not
# give the frames that the check is about (e.g. another FFmpeg version encodes other bytes), and the check fails.
check_damaged() {
    local name="$1" desc="$2" encoder="$3" setpts="$4" packets="$5" gaps="$6" concealed="$7" fail="$8"
    shift 8
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    local vf=()
    if [ "$setpts" != N ]; then
        vf=(-vf "trim=end_frame=$NFRAMES,setpts=($setpts)/(24*TB)" -fps_mode passthrough)
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" ${vf[@]+"${vf[@]}"} "$@" "$tmp/clean_$name"; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    local expr="0" n
    for n in $packets; do
        expr="$expr+eq(n\,$n)"
    done
    if ! ffmpeg -y -loglevel error -i "$tmp/clean_$name" -c copy -bsf:v "noise=amount=if($expr\,${CHECK_DAMAGED_NOISE:-1}\,0)" "$tmp/$name"; then
        echo "FAIL: could not damage clean_$name"
        rc=1
        return
    fi
    if [ -n "${CHECK_DAMAGED_NOISE:-}" ]; then
        local decoded corrupt want
        want=$(echo "$packets" | wc -w | tr -d ' ')
        decoded=$(ffmpeg -v warning -threads 1 -i "$tmp/$name" -f framecrc - 2>"$tmp/$name.cli" | grep -c '^0,') || true
        corrupt=$(grep -c 'corrupt decoded frame' "$tmp/$name.cli") || true
        if [ "$decoded" != "$NFRAMES" ] || [ "$corrupt" != "$want" ]; then
            echo "FAIL: the ffmpeg CLI decoded $decoded frames of $name, with $corrupt corrupt decoded frames (expected $NFRAMES frames, $want corrupt): pick other packets or another CHECK_DAMAGED_NOISE"
            rc=1
            return
        fi
    fi
    local args=()
    if [ -n "$fail" ]; then
        args+=(--fail "$fail")
    fi
    if [ "$setpts" = N ]; then
        args+=(--ramp 16,4)
        if [ -n "$gaps" ]; then
            args+=(--gaps "$gaps")
        fi
    else
        # The frames (Matroska timestamps are in milliseconds) of the packets that are not damaged.
        args+=(--positions "$(ffprobe -v error -select_streams v:0 -show_entries packet=pts -of csv=p=0 "$tmp/clean_$name" |
            awk -v damaged=" $packets " 'index(damaged, " " (NR - 1) " ") == 0 { printf "%d\n", ($1 * 24 + 500) / 1000 }' | sort -n | paste -s -d, -)")
    fi
    if [ -n "$concealed" ]; then
        args+=(--concealed "$concealed")
    fi
    local threads
    for threads in 1 8; do
        # (the decoder errors are not shown, but the harness failures are)
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --tol 3 "${args[@]}" ${CHECK_DAMAGED_ARGS:-} ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_damaged_av1 NAME DESCRIPTION ENCODER FFMPEG_OUTPUT_ARGS...
# A 40-frame ramp in AV1 (Matroska) where the second half of the data of packets 13 and 27 is scrambled
# (the muxers reject an AV1 packet damaged by the noise bitstream filter, whose OBU headers are broken):
# libdav1d reports the damage as AVERROR_INVALIDDATA, or with threads as AVERROR(ENOMEM). Every frame
# must decode, with 1 and 8 decoder threads (the content of the frames that reference a damaged one is
# not checked).
check_damaged_av1() {
    local name="$1" desc="$2" encoder="$3"
    shift 3
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    local decoders
    decoders="$(ffmpeg -hide_banner -decoders 2>/dev/null || true)"
    # A pattern match, not `echo | grep -q`: with pipefail, echo gets SIGPIPE when grep -q exits first (see
    # have_encoder), which skipped this clip at random under ctest -j.
    if [[ "$decoders" != *" libdav1d "* ]]; then
        skip "no libdav1d decoder"
        return
    fi
    if ! command -v ffprobe >/dev/null 2>&1 || ! command -v perl >/dev/null 2>&1; then
        skip "no ffprobe CLI or no perl"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" "$@" "$tmp/clean_$name" 2>/dev/null; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    # ffprobe gives the position of the Matroska block, whose data starts 4 bytes later
    local ranges
    ranges=$(ffprobe -v error -select_streams v:0 -show_entries packet=pos,size -of csv=p=0 "$tmp/clean_$name" |
        awk -F, 'NR == 14 || NR == 28 { h = int($1 / 2); print $2 + 4 + h "," $1 - h }' | tr '\n' ' ')
    # shellcheck disable=SC2086
    if ! perl -e '
        local $/; open(my $f, "<:raw", shift) or die; my $d = <$f>; close($f); my $out = shift;
        for my $r (@ARGV) { my ($pos, $size) = split(/,/, $r);
            for (my $i = $pos; $i < $pos + $size; ++$i) { substr($d, $i, 1) = chr(((ord(substr($d, $i, 1)) ^ 0x5a) + 0x33 + $i) & 0xff); } }
        open(my $o, ">:raw", $out) or die; print $o $d; close($o);' "$tmp/clean_$name" "$tmp/$name" $ranges; then
        echo "FAIL: could not damage clean_$name"
        rc=1
        return
    fi
    local all="" i threads
    for ((i = 1; i <= NFRAMES; i++)); do
        all="${all:+$all,}$i"
    done
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --tol 3 --frames "$NFRAMES" --concealed "$all" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_truncated_intra NAME DESCRIPTION FIRST_FAIL ENCODER AUDIO_SECONDS FFMPEG_OUTPUT_ARGS...
# A 48-frame ramp (with a silent audio track of AUDIO_SECONDS if it is not 0, interleaved with the video, whose codec
# is in FFMPEG_OUTPUT_ARGS) truncated in the middle of its 16th video packet: in MOV with the index at the start (faststart,
# in FFMPEG_OUTPUT_ARGS), whose demuxer flags that packet as corrupt, or in Matroska (#189), whose demuxer drops
# it, and whose frame count comes from the duration in the header. The frames from FIRST_FAIL on have no data,
# and must fail with an error, as for issue #134, without making the file invalid, sequentially and after a
# seek (in any render order: the seek reads no packet, and the reader decodes from earlier frames), and the
# frames before must decode, with 1 and 8 decoder threads. For an intra-only codec, FIRST_FAIL is 16. For a
# long-GOP codec in MOV, it is the frame of the DTS of the truncated packet, found in the index at open, so that
# the result does not depend on the render order; in Matroska, the frame after the end of the last packet.
check_truncated_intra() {
    local name="$1" desc="$2" first="$3" encoder="$4" audio="$5"
    shift 5
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    local audioin=()
    if [ "$audio" != 0 ]; then
        audioin=(-f lavfi -t "$audio" -i anullsrc=r=48000:cl=mono)
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" ${audioin[@]+"${audioin[@]}"} -frames:v 48 "$@" "$tmp/clean_$name"; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    local pos size
    read -r size pos < <(ffprobe -v error -select_streams v:0 -show_entries packet=pos,size -of csv=p=0 "$tmp/clean_$name" | sed -n 16p | tr ',' ' ')
    head -c $((pos + size / 2)) "$tmp/clean_$name" > "$tmp/$name"
    local fail="" i threads
    for ((i = first; i <= 48; i++)); do
        fail="${fail:+$fail,}$i"
    done
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --tol 3 --ramp 16,4 --frames 48 --fail "$fail" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_ts_cc NAME DESCRIPTION
# A 72-frame H.264 MPEG-TS with an MP2 audio track that ends 0.6 s after the video (so that the last frame
# is held until the end of the movie, 87 frames), and a continuity counter error in the packet of frame
# 18 (in decoding order), which the demuxer flags as corrupt: it is not a truncated file, and every frame
# must decode.
check_ts_cc() {
    local name="$1" desc="$2"
    echo "== $desc =="
    if ! have_encoder libx264 || ! have_encoder mp2; then
        skip "no libx264 or mp2 encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v perl >/dev/null 2>&1; then
        skip "no perl"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=25 -frames:v 72 -c:v libx264 -g 12 -bf 2 -pix_fmt yuv420p "$tmp/video_$name.mkv" ||
        ! ffmpeg -y -loglevel error -f lavfi -t 3.5 -i sine=r=48000 -c:a mp2 "$tmp/audio_$name.mp2" ||
        ! ffmpeg -y -loglevel error -i "$tmp/video_$name.mkv" -i "$tmp/audio_$name.mp2" -map 0:v -map 1:a -c copy -f mpegts "$tmp/clean_$name"; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    # Change the continuity counter of the second TS packet of the 18th video PES.
    if ! perl -e '
        local $/; open(my $f, "<:raw", $ARGV[0]) or die; my $d = <$f>; close($f);
        my ($vpid, $pes, $done) = (-1, -1, 0);
        for (my $p = 0; $p + 188 <= length($d) && !$done; $p += 188) {
            next if ord(substr($d, $p, 1)) != 0x47;
            my $b1 = ord(substr($d, $p + 1, 1)); my $b3 = ord(substr($d, $p + 3, 1));
            my $pid = (($b1 & 0x1f) << 8) | ord(substr($d, $p + 2, 1)); my $afc = ($b3 >> 4) & 3;
            next unless $afc & 1;
            my $off = $p + 4; $off += 1 + ord(substr($d, $off, 1)) if $afc & 2;
            if (($b1 & 0x40) && substr($d, $off, 3) eq "\x00\x00\x01") {
                my $sid = ord(substr($d, $off + 3, 1));
                $vpid = $pid if $vpid < 0 && $sid >= 0xe0 && $sid <= 0xef;
                ++$pes if $pid == $vpid;
            } elsif ($pid == $vpid && $pes == 17) {
                substr($d, $p + 3, 1) = chr(($b3 & 0xf0) | ((($b3 & 0x0f) + 5) & 0x0f)); $done = 1;
            }
        }
        die "no TS packet changed\n" unless $done;
        open(my $o, ">:raw", $ARGV[1]) or die; print $o $d; close($o);' "$tmp/clean_$name" "$tmp/$name"; then
        echo "FAIL: could not damage clean_$name"
        rc=1
        return
    fi
    local threads
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --tol 3 --frames 87 ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_damaged_long NAME DESCRIPTION NOISE_AMOUNT FAIL_FROM FAIL_TO FRESH MAX_SEQ_BYTES_FACTOR [ORDER]
# A 300-frame 320x240 ProRes MOV, damaged by the noise bitstream filter with the amount expression
# NOISE_AMOUNT (e.g. "between(n,100,199)", a run of 100 damaged packets, or "gte(n,6)", damaged from the 7th
# packet on): the frames FAIL_FROM to FAIL_TO (1-based) must fail, without making the file invalid, sequentially,
# after a seek, and when decoded first in a newly opened file (FRESH, e.g. the good frames just after the
# damage, which a damaged range must not include), with 1 and 8 decoder threads; the other frames must decode.
# Decoding every frame sequentially, and in reverse order, must read at most MAX_SEQ_BYTES_FACTOR times the
# size of the file (the known damaged ranges are extended, instead of reading the damaged packets again for
# each frame). If ORDER is given (e.g. "101,184,181"), these frames are also decoded in that order in a newly
# opened file.
check_damaged_long() {
    local name="$1" desc="$2" amount="$3" from="$4" to="$5" fresh="$6" factor="$7" order="${8:-}"
    echo "== $desc =="
    if ! have_encoder prores_ks; then
        skip "no prores_ks encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=25:d=12 -c:v prores_ks -profile:v 2 "$tmp/clean_$name" ||
        ! ffmpeg -y -loglevel error -i "$tmp/clean_$name" -c copy -bsf:v "noise=amount='$amount'" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    local fail="" i threads size
    for ((i = from; i <= to; i++)); do
        fail="${fail:+$fail,}$i"
    done
    size=$(wc -c < "$tmp/$name")
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --tol 3 --frames 300 --fail "$fail" ${fresh:+--fresh "$fresh"} \
            ${order:+--order "$order"} --max-seq-bytes $((size * factor)) --max-reverse-bytes $((size * factor)) ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_concealed_run NAME DESCRIPTION FIRST LAST MAX_BYTES_FACTOR
# The 300-frame ProRes MOV of check_damaged_long, whose packets FIRST to LAST (0-based) have damaged slices: 3 times 128
# random bytes (perl, seeded) at 30, 50 and 70 % of each packet, which the decoder conceals (decode_error_flags; the
# ffmpeg CLI must decode every frame, and warn "corrupt decoded frame" once per damaged packet, with 1 thread). Such a
# frame counts as a damaged packet that the decoder rejected (issue #434): with more than 64 of them, the frames
# FIRST+1 to LAST+1 (1-based) must fail, as for check_damaged_long, sequentially, after a seek and in a newly opened
# file, with 1 and 8 decoder threads, and the other frames must decode. Decoding every frame sequentially, in reverse
# order, and in a random order (--max-random-bytes) must read at most MAX_BYTES_FACTOR times the file: a request in the
# run must not decode the run again.
check_concealed_run() {
    local name="$1" desc="$2" first="$3" last="$4" factor="$5"
    echo "== $desc =="
    if ! have_encoder prores_ks; then
        skip "no prores_ks encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v perl >/dev/null 2>&1 || ! command -v ffprobe >/dev/null 2>&1; then
        skip "no perl or ffprobe"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=25:d=12 -c:v prores_ks -profile:v 2 "$tmp/clean_$name" ||
        ! ffprobe -v error -select_streams v:0 -show_entries packet=pos,size -of csv=p=0 "$tmp/clean_$name" >"$tmp/$name.packets" ||
        ! perl -e '
            my ($in, $out, $packets, $first, $last) = @ARGV;
            srand(7);
            local $/; open(my $f, "<:raw", $in) or die; my $d = <$f>; close($f);
            open(my $p, "<", $packets) or die; my @lines = split(/\n/, <$p>); close($p);
            for my $n ($first .. $last) {
                my ($size, $pos) = split(/,/, $lines[$n]);  # (ffprobe prints size before pos)
                for my $at (0.3, 0.5, 0.7) {
                    substr($d, $pos + int($size * $at), 128) = join("", map { chr(int(rand(256))) } 1 .. 128);
                }
            }
            open(my $o, ">:raw", $out) or die; print $o $d; close($o);' "$tmp/clean_$name" "$tmp/$name" "$tmp/$name.packets" "$first" "$last"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    local decoded corrupt
    decoded=$(ffmpeg -v warning -threads 1 -i "$tmp/$name" -f framecrc - 2>"$tmp/$name.cli" | grep -c '^0,') || true
    corrupt=$(grep -c 'corrupt decoded frame' "$tmp/$name.cli") || true
    if [ "$decoded" != 300 ] || [ "$corrupt" != $((last - first + 1)) ]; then
        echo "FAIL: the ffmpeg CLI decoded $decoded frames of $name, with $corrupt corrupt decoded frames (expected 300 frames, $((last - first + 1)) corrupt)"
        rc=1
        return
    fi
    local fail size threads
    fail=$(seq -s, $((first + 1)) $((last + 1)))
    size=$(wc -c < "$tmp/$name")
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --tol 3 --frames 300 --fail "$fail" --fresh "$((first + 1)),$((last + 1)),$((first + 50)),$((last + 2))" \
            --max-seq-bytes $((size * factor)) --max-reverse-bytes $((size * factor)) --max-random-bytes $((size * factor)) \
            ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_damaged_gop NAME DESCRIPTION FRAMES NOISE_AMOUNT FAIL_FROM FAIL_TO MAX_SEQ_BYTES_FACTOR FFMPEG_OUTPUT_ARGS...
# A long-GOP H.264 clip (testsrc2, 25 fps, FRAMES frames) whose packets are damaged by the noise bitstream
# filter (NOISE_AMOUNT, an expression of the packet number n): the frames FAIL_FROM to FAIL_TO (1-based)
# must fail, and every other frame must decode, sequentially and after a seek, with 1 and 8 decoder
# threads; if MAX_SEQ_BYTES_FACTOR is not empty, decoding every frame sequentially, and in reverse order,
# must read at most MAX_SEQ_BYTES_FACTOR times the file (the frames that cannot be decoded from the start of
# the file are not decoded again).
check_damaged_gop() {
    local name="$1" desc="$2" frames="$3" amount="$4" from="$5" to="$6" factor="$7"
    shift 7
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=160x120:r=25 -frames:v "$frames" -c:v libx264 -pix_fmt yuv420p "$@" "$tmp/clean_$name" ||
        ! ffmpeg -y -loglevel error -i "$tmp/clean_$name" -c copy -bsf:v "noise=amount='$amount'" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    local fail="" i threads bytes=()
    for ((i = from; i <= to; i++)); do
        fail="${fail:+$fail,}$i"
    done
    if [ -n "$factor" ]; then
        bytes=(--max-seq-bytes $(($(wc -c < "$tmp/$name") * factor)) --max-reverse-bytes $(($(wc -c < "$tmp/$name") * factor)))
    fi
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --tol 3 --frames "$frames" ${fail:+--fail "$fail"} \
            ${bytes[@]+"${bytes[@]}"} ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_damaged_mkv_run NAME DESCRIPTION FROM TO REFERENCE_FRAMES [CONTAINER [DAMAGE]]
# A 12 s H.264 Matroska clip (testsrc2, 320x240, 25 fps, GOP 100 with B-frames: keyframes at packets 0, 100 and
# 200) where 200 bytes at offset 8 of the video packets FROM to TO (0-based, in decoding order) are overwritten
# with random bytes (perl, seeded): the damage also hits the Matroska block headers (e.g. keyframe flags on
# damaged packets, which the demuxer adds to the index), and damaged packets are parsed as H.264 parameter sets.
# The 1-based REFERENCE_FRAMES (e.g. "1-48,101-300"), which do not depend on the damaged
# packets, must give exactly the images of the clean file, sequentially, in reverse order, in a random order,
# with frame 120 then frame 1 in a newly opened file, and each frame in its own newly opened file, with 1 and 8
# decoder threads (--reference): these are the frames that the reader decoded before #158 (it failed at the
# first damaged packet), which must not fail or change. CONTAINER is mkv (default), pipe (a stream copy written to
# a pipe: Matroska without cues, whose index is only built from the blocks read, including the damaged ones), or
# mp4 (a stream copy). DAMAGE is data (default: 200 bytes at offset 8 of each packet, seed 4) or flags (only the
# flags byte of the Matroska SimpleBlock header of each packet, seed 2: some values turn on lacing, and the demuxer
# then splits or merges the blocks).
check_damaged_mkv_run() {
    local name="$1" desc="$2" from="$3" to="$4" frames="$5" container="${6:-mkv}" damage="${7:-data}" clean
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v perl >/dev/null 2>&1 || ! command -v ffprobe >/dev/null 2>&1; then
        skip "no perl or ffprobe"
        return
    fi
    if [ ! -f "$tmp/clean_g100.mkv" ] &&
        ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=25,format=yuv420p -t 12 -threads 4 -c:v libx264 -g 100 -keyint_min 100 \
            -sc_threshold 0 -bf 2 -b:v 600k "$tmp/clean_g100.mkv"; then
        echo "FAIL: could not generate clean_g100.mkv"
        rc=1
        return
    fi
    clean="$tmp/clean_g100.mkv"
    if [ "$container" = pipe ]; then
        clean="$tmp/clean_g100_pipe.mkv"
        [ -f "$clean" ] || ffmpeg -y -loglevel error -i "$tmp/clean_g100.mkv" -c copy -f matroska pipe:1 > "$clean" || rc=1
    elif [ "$container" = mp4 ]; then
        clean="$tmp/clean_g100.mp4"
        [ -f "$clean" ] || ffmpeg -y -loglevel error -i "$tmp/clean_g100.mkv" -c copy "$clean" || rc=1
    fi
    cp "$clean" "$tmp/$name"
    ffprobe -v error -select_streams v:0 -show_entries packet=pos,size -of compact=p=0 "$clean" > "$tmp/$name.packets"
    if ! perl -e '
        my ($file, $list, $from, $to, $damage) = @ARGV;
        srand($damage eq "flags" ? 2 : 4);
        open(my $l, "<", $list) or die;
        my @p;
        while (<$l>) { my ($size) = /size=(\d+)/; my ($pos) = /pos=(\d+)/; push @p, [$pos, $size]; }
        open(my $f, "+<:raw", $file) or die;
        for my $i ($from .. $to) {
            my ($pos, $size) = @{$p[$i]};
            if ($damage eq "flags") {
                # the block data starts with the track number (1 byte), the timecode (2 bytes) and the flags
                seek($f, $pos + 3, 0) or die;
                print $f pack("C", int(rand(256)));
                next;
            }
            my $n = $size - 8 < 200 ? $size - 8 : 200;
            next if $n <= 0;
            seek($f, $pos + 8, 0) or die;
            print $f pack("C*", map { int(rand(256)) } 1 .. $n);
        }
        close($f) or die;' "$tmp/$name" "$tmp/$name.packets" "$from" "$to" "$damage"; then
        echo "FAIL: could not damage $name"
        rc=1
        return
    fi
    local list="" range a b i threads
    for range in ${frames//,/ }; do
        a=${range%-*}
        b=${range#*-}
        for ((i = a; i <= b; i++)); do
            list="${list:+$list,}$i"
        done
    done
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --reference "$clean" --reference-frames "$list" \
            --order 120,1 ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_damaged_ref NAME DESCRIPTION ENCODER FRAMES NOISE_AMOUNT REFERENCE_FRAMES FFMPEG_OUTPUT_ARGS...
# A FRAMES-frame clip (testsrc2, 320x240, 24 fps, ENCODER) damaged by the noise bitstream filter (NOISE_AMOUNT):
# the 1-based REFERENCE_FRAMES (e.g. "1-18") must give exactly the images of the clean file in every order, with 1 and
# 8 decoder threads (--reference).
check_damaged_ref() {
    local name="$1" desc="$2" encoder="$3" frames="$4" amount="$5" refs="$6" list="" range a b i threads
    shift 6
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v "$frames" -c:v "$encoder" -pix_fmt yuv420p "$@" "$tmp/clean_$name" ||
        ! ffmpeg -y -loglevel error -i "$tmp/clean_$name" -c copy -bsf:v "noise=amount='$amount'" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    for range in ${refs//,/ }; do
        a=${range%-*}
        b=${range#*-}
        for ((i = a; i <= b; i++)); do
            list="${list:+$list,}$i"
        done
    done
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --reference "$tmp/clean_$name" --reference-frames "$list" \
            ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_frame_threads NAME DESCRIPTION ENCODER PIX_FMT FFMPEG_OUTPUT_ARGS...
# A clean 48-frame clip (testsrc with a moving luma offset, 256x160, 24 fps, GOP 12, ENCODER in 2 passes, so that
# libvpx makes alt-ref frames, which it only makes in 2 passes) must give exactly the images of its lossless copy
# (decoded by the ffmpeg CLI with 1 thread), in every order, with 1, 4 and 8 decoder threads (--reference). Issue #159:
# with frame threads, the VP9 decoder refuses a packet with AVERROR(EAGAIN) after a superframe (a hidden alt-ref frame
# and a shown frame), and the reader lost that packet when the drain gave the requested frame: sequentially, the
# frames after it decoded wrong until the next keyframe.
check_frame_threads() {
    local name="$1" desc="$2" encoder="$3" pixfmt="$4" all threads hidden ref
    shift 4
    # The lossless copy: FFV1, or for more than 8 bits lossless VP9 without alt-ref frames, which the reader decodes
    # through the same VP9 decoder and pixel format.
    local refargs=(-c:v ffv1)
    ref="$tmp/ref_$name.mkv"
    if [[ "$pixfmt" == *10* ]]; then
        refargs=(-c:v libvpx-vp9 -lossless 1 -auto-alt-ref 0)
        ref="$tmp/ref_$name.webm"
    fi
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    # 48 frames from the source duration (d=2), not -frames:v 48, so that the test does not depend on how the ffmpeg
    # CLI flushes the encoder at an output frame limit: a second flush writes the pass-1 stats twice, and libvpx then
    # rejects pass 2 ("rc_twopass_stats_in missing EOS stats packet").
    local src="testsrc=s=256x160:r=24:d=2,format=yuv420p,geq=lum='lum(X,Y)+2*N':cb='cb(X,Y)':cr='cr(X,Y)',format=$pixfmt"
    if ! ffmpeg -y -loglevel error -f lavfi -i "$src" -c:v "$encoder" -g 12 "$@" -pass 1 -passlogfile "$tmp/$name.pass" -f null - ||
        ! ffmpeg -y -loglevel error -f lavfi -i "$src" -c:v "$encoder" -g 12 "$@" -pass 2 -passlogfile "$tmp/$name.pass" "$tmp/$name"; then
        skip "the ffmpeg CLI could not encode $name with $encoder in 2 passes"
        return
    fi
    if ! ffmpeg -y -loglevel error -threads 1 -i "$tmp/$name" "${refargs[@]}" "$ref"; then
        skip "the ffmpeg CLI could not make the lossless copy of $name (${refargs[*]})"
        return
    fi
    if [ "$encoder" = libvpx-vp9 ]; then
        # the hidden frames: the packets after splitting the superframes, minus the 48 packets
        hidden=$(ffmpeg -loglevel error -i "$tmp/$name" -c:v copy -bsf:v vp9_superframe_split -f framecrc - | grep -vc '^#') || true
        echo "  $((hidden - 48)) hidden (alt-ref) frames"
    fi
    all="$(seq -s, 1 48)"
    for threads in 1 4 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --reference "$ref" --reference-frames "$all" \
            ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/$name.out" 2>&1; then
            grep -E '^  REFERENCE|^FAIL' "$tmp/$name.out" | head -5 || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        else
            echo "  $threads decoder threads: PASS"
        fi
    done
}

# check_ts_wrap NAME DESCRIPTION RATE OFFSET FFMPEG_OUTPUT_ARGS...
# A 150-frame clip (testsrc2, 320x240, at RATE fps, H.264 with B-frames, and a sine audio track in AC3) in MPEG-TS
# (FFMPEG_OUTPUT_ARGS, e.g. -mpegts_m2ts_mode 1 for M2TS), stream-copied with -output_ts_offset OFFSET (in seconds),
# so that its 33-bit timestamps wrap (at 2^33 / 90000 = 95443.7 s) during the clip: libavformat then makes the
# timestamps before the wrap negative, and the start time too (update_wrap_reference(), libavformat/demux.c). Every
# frame must be counted (#189: they were counted from the first frame after the wrap, and the frames before it were
# lost), and give exactly the image of the clean file (before the stream copy), in every order, with 1 and 8 decoder
# threads (--reference).
check_ts_wrap() {
    local name="$1" desc="$2" rate="$3" offset="$4" list start threads
    shift 4
    echo "== $desc =="
    if ! have_encoder libx264 || ! have_encoder ac3; then
        skip "no libx264 or ac3 encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=320x240:r=$rate" -f lavfi -i sine=r=48000 -frames:v 150 \
        -c:v libx264 -g 25 -bf 2 -pix_fmt yuv420p -c:a ac3 -shortest -f mpegts "$@" "$tmp/clean_$name" ||
        ! ffmpeg -y -loglevel error -i "$tmp/clean_$name" -map 0 -c copy -output_ts_offset "$offset" -f mpegts "$@" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    # the start time must be negative, i.e. the timestamps wrap in the clip
    start="$(ffprobe -v error -select_streams v:0 -show_entries stream=start_time -of csv=p=0 "$tmp/$name")"
    if [[ "$start" != -* ]]; then
        echo "FAIL: $name: the video start time is $start, the timestamps do not wrap"
        rc=1
        return
    fi
    list="$(seq -s, 1 150)"
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --frames 150 --reference "$tmp/clean_$name" --reference-frames "$list" \
            ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
}

# check_swapped NAME DESCRIPTION
# A 24-frame CFR ramp in MOV (time scale 24) where the PTS of frames 10 and 11 are swapped:
# the decoder then outputs the timestamps 9, 11, 11, 12 (best_effort_timestamp).
# At frames 10 and 11 (0-based), the image after a seek may differ from the sequential one:
# libavcodec chooses best_effort_timestamp between the PTS and the DTS from the number of
# faulty timestamps seen so far, and in FFmpeg 8, avcodec_flush_buffers() does not reset
# these counts. After decoding the swapped PTS once, a seek back to frame 8 then gives the
# timestamps 9, 10, 11, 12 (from the DTS), while sequential decoding gives 9, 11, 11, 12
# (FFmpeg 9 gives 9, 11, 11, 12 in both cases). Only reopening the decoder at each seek
# would make this independent of what was decoded before, which is too costly. Both frames
# must still decode.
check_swapped() {
    local name="$1" desc="$2"
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v 24 $X264 -video_track_timescale 24 "$tmp/clean_$name"; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    if ! ffmpeg -y -loglevel error -i "$tmp/clean_$name" -c copy -video_track_timescale 24 \
        -bsf:v "setts=pts=if(eq(PTS\,10)\,11\,if(eq(PTS\,11)\,10\,PTS))" "$tmp/$name" 2>/dev/null; then
        skip "no setts bitstream filter"
        return
    fi
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --tol 3 --frames 24 --no-seek-check 11,12 ${FFMPEG_READ_TEST_ARGS:-} 2>/dev/null || rc=1
}

# Forward requests (#311): a forward request within Stream::forwardWindow() (the largest keyframe interval seen, 1 s
# to 10 s) decodes forward, without a seek, unless a keyframe comes between (from the index, if it can be trusted);
# the others seek. Each check decodes ORDER (1-based frames) in a newly opened file, and checks that the requests
# of the frames SEEK seek, that those of NO_SEEK (may be empty) do not, and that every frame is the sequential one
# (with 1 and 8 decoder threads).
# run_forward NAME ORDER SEEK NO_SEEK HARNESS_ARGS...
run_forward() {
    local name="$1" order="$2" seek="$3" noseek="$4" threads
    shift 4
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --order "$order" --order-seek "$seek" ${noseek:+--order-no-seek "$noseek"} \
            "$@" ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/$name.out" 2>/dev/null; then
            grep -E '^  (ORDER|MISMATCH|CONTENT|OUT-OF-ORDER)' "$tmp/$name.out" | head -5 || true
            echo "FAIL (with $threads decoder threads)"
            rc=1
            return
        fi
    done
    echo "PASS"
}

# check_forward NAME DESCRIPTION FFMPEG_OUTPUT_ARGS...
# A 100-frame lossless gray ramp (luma 16 + 2 * N) in H.264 with B-frames and a GOP of 50 frames (keyframes at
# the 1-based frames 1 and 51), at 25 fps, decoded in the order 10, 12, 15, 60, 55: 12 and 15 are in the GOP of
# the decoder position and decode forward, 60 is after the keyframe 51 (MP4 and Matroska: from the index;
# MPEG-TS, which has no index to trust: 45 frames is more than the window, 1 s here) and 55 is backward: they seek.
# Then 30, 40, 45: 40 and 45 are in the GOP of the decoder position, and decode forward (before the keyframe
# interval is known).
check_forward() {
    local name="$1" desc="$2"
    shift 2
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "color=c=gray:s=128x128:r=25,format=gray,geq=lum='16+2*N':cb=128:cr=128,format=yuv420p" \
        -frames:v 100 -c:v libx264 -qp 0 -g 50 -keyint_min 50 -bf 2 -x264-params scenecut=0 -pix_fmt yuv420p "$@" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    run_forward "$name" 10,12,15,60,55 60,55 12,15 --tol 1 --monotonic --frames 100
    run_forward "$name" 30,40,45 30 40,45 --tol 1 --monotonic --frames 100
}

# check_forward_ts_jump NAME DESCRIPTION
# H.264 in MPEG-TS (25 fps, GOP 50, 400 frames) whose timestamps jump by 20 s after the 101st frame (the 1-based
# frames 102 to 601 are a gap): the keyframe interval is counted in packets, not made 550 frames long by the jump,
# so the requests after 101 (650, 800 and 880, more than the window ahead) seek.
check_forward_ts_jump() {
    local name="$1" desc="$2"
    echo "== $desc =="
    if ! have_encoder libx264; then
        skip "no libx264 encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=128x96:r=25 -frames:v 400 -vf "setpts=if(lte(N\,100)\,N\,N+500)/(25*TB)" \
        -fps_mode passthrough -c:v libx264 -g 50 -bf 2 -pix_fmt yuv420p -f mpegts "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    run_forward "$name" 99,100,101,650,800,880 99,650,800,880 "" --tol 3 --frames 900
}

# check_forward_asf_noindex NAME DESCRIPTION
# MPEG-4 Part 2 in ASF (25 fps, GOP 25, 600 frames) whose simple index object, at the end of the file, is removed:
# the seeks are binary searches, which add the packets they find to the index (asf_read_pts(), asfdec_f.c:1486 in
# FFmpeg 9.0.2), so that it has holes. After 550 and 1, 2 decodes forward, and 250 (far ahead) seeks.
check_forward_asf_noindex() {
    local name="$1" desc="$2"
    echo "== $desc =="
    if ! have_encoder mpeg4; then
        skip "no mpeg4 encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v perl >/dev/null 2>&1; then
        skip "no perl"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=128x96:r=25 -frames:v 600 -c:v mpeg4 -g 25 -q:v 5 "$tmp/clean_$name"; then
        echo "FAIL: could not generate clean_$name"
        rc=1
        return
    fi
    # The simple index object (ff_asf_simple_index_header, libavformat/asf_tags.c:90-92) and what follows it.
    if ! perl -e '
        local $/; open(my $f, "<:raw", $ARGV[0]) or die; my $d = <$f>; close($f);
        my $i = rindex($d, pack("C*", 0x90, 0x08, 0x00, 0x33, 0xB1, 0xE5, 0xCF, 0x11, 0x89, 0xF4, 0x00, 0xA0, 0xC9, 0x03, 0x49, 0xCB));
        die "no simple index object\n" if $i < 0;
        open(my $o, ">:raw", $ARGV[1]) or die; print $o substr($d, 0, $i); close($o);' "$tmp/clean_$name" "$tmp/$name"; then
        echo "FAIL: could not remove the index of clean_$name"
        rc=1
        return
    fi
    run_forward "$name" 550,1,2,250 550,1,250 2 --tol 3 --frames 600
}

# check_forward_open_gop NAME DESCRIPTION
# HEVC in MP4 with open GOPs (x265 open-gop, 24 fps, GOP 24, 3 B-frames: the CRA at the 1-based frame 25 is
# decoded before the leading pictures 22 to 24, which are displayed before it), and an index on the DTS: the
# requests close after the held frame decode forward, also the leading pictures (22, 23, 24) and the frame before
# them (21, whose PTS is after the DTS of the CRA), and every frame is the sequential one.
check_forward_open_gop() {
    local name="$1" desc="$2"
    echo "== $desc =="
    if ! have_encoder libx265; then
        skip "no libx265 encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=128x96:r=24 -frames:v 96 -c:v libx265 \
        -x265-params "keyint=24:min-keyint=24:scenecut=0:open-gop=1:bframes=3:log-level=error" -pix_fmt yuv420p "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    run_forward "$name" 14,21,23,18,22,24 14,18 21,23,22,24 --tol 1 --frames 96
}

# check_open_gop_seek NAME DESCRIPTION ENCODER CHECKS FFMPEG_OUTPUT_ARGS...
# Open GOPs (24 fps, GOP 24, 3 B-frames, 96 frames: the open-GOP keyframes at the 1-based frames 25, 49 and 73 are
# decoded before their leading pictures, e.g. 22 to 24, which are displayed before them; the clip must have them: a
# keyframe packet followed by one with a lower PTS), decoded after a far frame (23 after 10, 47 after 26, 70 after
# 50), backward, in reverse order and in a random order, with 1 and 8 decoder threads: every frame must be the
# sequential one, with the harness checks CHECKS (#328). In MP4, whose index is on the DTS, a seek for a leading
# picture finds the keyframe after it, and the decoder drops the leading pictures after a seek: the request must
# decode from the keyframe before, not from the start of the file (--order-no-start-seek), with at most 2 seeks. In
# MPEG-TS, whose index cannot be trusted, the requests must not seek more than 2 times either. CHECK_OPEN_GOP_ORDERS:
# other orders (space-separated).
check_open_gop_seek() {
    local name="$1" desc="$2" encoder="$3" checks="$4" order threads
    local orders=${CHECK_OPEN_GOP_ORDERS:-"10,23,26,47,50,70 70,47,23,95,72,46,22 $(seq 96 -1 1 | paste -sd, -) 94,78,1,21,32,92,46,14,89,39,70,74,55,50,12,30,93,19,20,87,80,36,88,61,29,96,64,68,18,4,3,49"}
    shift 4
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=128x96:r=24 -frames:v 96 "$@" -pix_fmt yuv420p "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    if ! ffprobe -v error -select_streams v:0 -show_entries packet=pts,flags -of csv=p=0 "$tmp/$name" |
        awk -F, 'key && ($1 < keyPts) { found = 1 } { key = ($2 ~ /K/); keyPts = $1 } END { exit !found }'; then
        echo "FAIL: $name has no leading pictures (no keyframe packet followed by a lower PTS)"
        rc=1
        return
    fi
    for order in $orders; do
        for threads in 1 8; do
            # shellcheck disable=SC2086
            if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --order "$order" $checks --tol 1 --frames 96 \
                ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/$name.out" 2>/dev/null; then
                grep -E '^  (ORDER|MISMATCH|CONTENT|OUT-OF-ORDER)' "$tmp/$name.out" | head -5 || true
                echo "FAIL (order ${order:0:40}, with $threads decoder threads)"
                rc=1
                return
            fi
        done
    done
    echo "PASS"
}

echo "Generating test clips in $tmp and checking them..."

if part containers; then
# The files that FFmpegFile::isImageFile() takes for single images (#339): the extensions of FFmpeg's image2 muxer, in
# any case, but not those that a demuxer declares, which may hold several frames (AVIF in mov, animated JPEG XL), nor
# extensions that the image2 muxer does not list (rgb is raw video for the rawvideo demuxer, webp is the animated WebP
# muxer, ptx has no encoder, and cin: FFmpeg has no Cineon tag in image2, and no demuxer declares the extension).
echo "== FFmpegFile::isImageFile() =="
"$bin" --image-files a.png=1 a.PNG=1 a.tif=1 a.TIFF=1 a.jpg=1 a.dpx=1 a.exr=1 a.pix=1 a.sgi=1 a.pcx=1 b.0001.tga=1 \
    a.avif=0 a.jxl=0 a.j2k=0 a.rgb=0 a.rgba=0 a.cin=0 a.webp=0 a.ptx=0 a.mov=0 a.avi=0 a.gif=0 png=0 a.png.mov=0 || rc=1

check ramp.mp4 "MP4 (H.264, start_time 0)" libx264 25 $X264
check ramp_offset.mp4 "MP4 (H.264, 24 fps, non-zero start time)" libx264 24 $X264 -output_ts_offset 10
check ramp.mov "MOV (H.264, 24 fps)" libx264 24 $X264
check ramp.ts "MPEG-TS (H.264, non-zero start_time)" libx264 25 $X264 -f mpegts
# The audio track starts before the video: the frames are counted from the start of the video.
check ramp_avchd.m2ts "M2TS (AVCHD-like: H.264 interlaced, 29.97 fps, AC3 audio starting before the video)" libx264 30000/1001 \
    -map 1:v -map 0:a $X264 -flags +ildct+ilme -x264-params tff=1 -c:a ac3 -shortest -f mpegts -mpegts_m2ts_mode 1 \
    -- -f lavfi -i anullsrc=r=48000:cl=stereo
# Matroska's millisecond timestamps, which Stream::ptsToFrame() rounds to the nearest frame, at each usual rate
# (RATE:NAME).
for rate in 24000/1001:23.976 24:24 25:25 30:30 60:60; do
    # shellcheck disable=SC2086
    check "ramp_${rate#*:}.mkv" "Matroska (H.264, ${rate#*:} fps)" libx264 "${rate%%:*}" $X264
done
# The Matroska and FLV durations are not counted from the start of the movie (#157).
check ramp_offset.mkv "Matroska (H.264, 24 fps, non-zero start time)" libx264 24 $X264 -output_ts_offset 10.01
# FLV with and without the duration metadata (without it, as when written to a pipe, the demuxer gives the DTS of the
# last tag), each starting at 0 and at 10 s (#157).
check ramp.flv "FLV (H.264 with B-frames, 24 fps)" libx264 24 $X264
check ramp_offset.flv "FLV (H.264 with B-frames, 24 fps, non-zero start time)" libx264 24 $X264 -output_ts_offset 10
check ramp_nodur.flv "FLV (H.264 with B-frames, 24 fps, no duration metadata)" libx264 24 $X264 -flvflags no_duration_filesize
check ramp_nodur_offset.flv "FLV (H.264 with B-frames, 24 fps, no duration metadata, non-zero start time)" libx264 24 \
    $X264 -flvflags no_duration_filesize -output_ts_offset 10
# The audio starts first: the FLV duration is counted from its first DTS.
check ramp_audio_first.flv "FLV (H.264 with B-frames, 24 fps, starting 0.5 s after the AAC audio)" libx264 24 \
    -map 1:v -map 0:a $X264 -c:a aac -shortest -- -f lavfi -t 3 -i anullsrc=r=48000:cl=mono -itsoffset 0.5
# A low frame rate with audio: the last 64 tags are audio tags and the AVC end of sequence (not a frame).
check ramp_low_rate.flv "FLV (H.264, 0.5 fps, AAC audio)" libx264 0.5 \
    -map 1:v -map 0:a -c:v libx264 -bf 0 -pix_fmt yuv420p -c:a aac -shortest -- -f lavfi -t 80 -i sine=r=48000
check_mkv_length ramp_length.mkv "Matroska (H.264, 24 fps, GOP 8, start time 0.5 s, duration written as a length, as mkvmerge does)" -g 8
check_mkv_length ramp_length_gop.mkv "Matroska (H.264, 24 fps, default GOP, start time 0.5 s, duration written as a length)"
check_flv_overhang ramp_overhang.flv "FLV (H.264 with B-frames, 24 fps, no duration metadata, AAC audio ending 40 ms after the video)"
# Short FLVs (issue #518): libavformat estimates r_frame_rate from the few millisecond timestamps it reads, e.g. 143/6
# (H.264) or 293/12 (FLV1) fps for 3 frames at 24 fps, 24000/1001 for 6 or 10 H.264 frames, 60000/1001 for 3 frames at
# 60 fps, and 30 for 3 frames at 30000/1001: the reader must report the rate of the clip, and every frame.
echo "== Short FLVs (H.264 and FLV1, 3 to 10 frames): frame rate and frame count =="
for spec in libx264:24:3 libx264:24:4 libx264:24:6 libx264:24:10 flv:24:3 flv:24:4 libx264:60:3 libx264:30000/1001:3; do
    IFS=: read -r encoder rate n <<<"$spec"
    name="short_${encoder}_${rate%/*}_$n.flv"
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        continue
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp "$rate")" -frames:v "$n" -c:v "$encoder" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        continue
    fi
    fps=$(awk -v r="$rate" 'BEGIN { split(r, a, "/"); printf "%.4f", (a[2] ? a[1] / a[2] : a[1]) }')
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --monotonic --tol 3 --ramp 16,4 --frames "$n" --fps "$fps" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
done
# MPEG-TS and M2TS whose 33-bit timestamps wrap during the clip (#189): the frames before the wrap have negative
# timestamps, and must be counted and displayed.
check_ts_wrap ts_pcrwrap.ts "MPEG-TS (H.264 with B-frames, 25 fps, the timestamps wrap during the clip)" 25 95440
check_ts_wrap m2ts_wrap.m2ts "M2TS (H.264 with B-frames, 29.97 fps, the timestamps wrap during the clip)" 30000/1001 95441 -mpegts_m2ts_mode 1
# MP4/MOV with B-frames and no edit list: the start time is the B-frame delay.
check ramp_frag.mp4 "Fragmented MP4 (H.264 with B-frames, no edit list)" libx264 24 $X264 -movflags frag_keyframe+empty_moov
check ramp_noeditlist.mov "MOV (H.264 with B-frames, no edit list)" libx264 24 $X264 -use_editlist 0
check ramp_hevc_frag.mp4 "Fragmented MP4 (HEVC with B-frames, no edit list)" libx265 24 \
    -c:v libx265 -x265-params log-level=error:bframes=3:keyint=8 -tag:v hvc1 -pix_fmt yuv420p -movflags frag_keyframe+empty_moov
# NUT stores the largest PTS of any stream as its duration, the start of the last packet, not its end (#215).
# With MPEG-4 B-frames the start time is unknown; with H.264 B-frames it is the B-frame delay (2 frames).
# Each clip with and without an index (#331): without one, the NUT duration is the PTS of the last syncpoint, several
# frames before the end.
for idx in "" "-write_index 0"; do
    # shellcheck disable=SC2086
    {
        check "ramp_mpeg4_bf${idx:+_noidx}.nut" "NUT${idx:+ without an index} (MPEG-4 with B-frames)" mpeg4 24 -c:v mpeg4 -bf 2 -g 8 -q:v 2 $idx
        check "ramp_ffv1${idx:+_noidx}.nut" "NUT${idx:+ without an index} (FFV1)" ffv1 24 -c:v ffv1 $idx
        check "ramp_ffv1_offset${idx:+_noidx}.nut" "NUT${idx:+ without an index} (FFV1, non-zero start time)" ffv1 24 -c:v ffv1 -output_ts_offset 10 $idx
        check "ramp_h264_bf${idx:+_noidx}.nut" "NUT${idx:+ without an index} (H.264 with B-frames)" libx264 24 $X264 $idx
    }
done
check ramp_mpeg4.nut "NUT (MPEG-4, no B-frames)" mpeg4 24 -c:v mpeg4 -bf 0 -g 8 -q:v 2
check ramp_prores.nut "NUT (ProRes)" prores_ks 24 -c:v prores_ks
# The largest PTS may be that of the audio: an audio track of the same length adds no frame, a longer one adds
# the frames it covers (the last frame is held, as in Matroska).
check_audio ramp_ffv1_pcm.nut "NUT (FFV1, PCM audio of the same length)" ffv1 1.6667 40 -c:v ffv1 -c:a pcm_s16le
check_audio ramp_ffv1_long_pcm.nut "NUT (FFV1, 2 s PCM audio)" ffv1 2 48 -c:v ffv1 -c:a pcm_s16le
# Files larger than the 4 MB that the end probe reads: the end is found by a seek, through the index or without one.
for idx in "" "-write_index 0"; do
    # shellcheck disable=SC2086
    {
        check_large_nut "large_ffv1${idx:+_noidx}.nut" "Large NUT${idx:+ without an index} (FFV1, over 4 MB)" 0 60 -c:v ffv1 $idx
        check_large_nut "large_ffv1_offset${idx:+_noidx}.nut" "Large NUT${idx:+ without an index} (FFV1, over 4 MB, non-zero start time)" 0 60 -c:v ffv1 -output_ts_offset 10 $idx
        check_large_nut "large_ffv1_pcm${idx:+_noidx}.nut" "Large NUT${idx:+ without an index} (FFV1, over 4 MB, 3 s PCM audio)" 3 72 -c:v ffv1 $idx
    }
done
# A single GOP longer than the probe: the probe gives up, and the end is the duration plus one frame. Only the
# frame count is checked (--open-only): every seek in a single GOP decodes from its start, which takes 20 to 40 s.
check_large_nut large_h264_gop.nut "Large NUT (lossless H.264, one GOP over 4 MB)" 0 60 \
    -c:v libx264 -qp 0 -g 1000 -x264-params scenecut=0 -pix_fmt yuv420p -- --open-only
check_large_nut large_h264_gop_noidx.nut "Large NUT without an index (lossless H.264, one GOP over 4 MB)" 0 60 \
    -c:v libx264 -qp 0 -g 1000 -x264-params scenecut=0 -pix_fmt yuv420p -write_index 0 -- --open-only
# An elementary stream has no timestamps: the last frame is a reference frame without a PTS.
check ramp_bframes.m2v "MPEG-2 elementary stream (B-frames)" mpeg2video 24 -c:v mpeg2video -bf 2 -g 8 -q:v 2
# MPEG-1 video can code fields (AV_CODEC_PROP_FIELDS): r_frame_rate is twice its frame rate, 48 fps (#353). Its
# elementary stream has no timestamps either, and the duration estimated from its bit rate (the VBR value) is 1 ms.
check ramp_mpeg1.ts "MPEG-TS (MPEG-1 video, B-frames)" mpeg1video 24 -c:v mpeg1video -bf 2 -g 8 -q:v 2
check ramp_mpeg1.m1v "MPEG-1 elementary stream (B-frames)" mpeg1video 24 -c:v mpeg1video -bf 2 -g 8 -q:v 2 -f mpeg1video
# MPEG-PS and VOB whose packets of the demuxer hold several pictures, and lack a PTS (a PTS is only needed every 0.7 s):
# after a seek, the first packet read is the end of a picture, and some frames were read one frame late or early, also
# by ffmpeg -ss (#436, #353); in the VOB with B-frames, sequential frames 13, 28 and 29 showed the next frame (#336), whose
# PTS the parser gave a frame that ends in the next packet of the demuxer (#189). Every frame must be right, in every order.
check ramp_mpeg1.mpg "MPEG-PS (MPEG-1 video, B-frames)" mpeg1video 24 -c:v mpeg1video -bf 2 -g 8 -q:v 2 -f mpeg
# Without B-frames, at 128x128: the end read from the timestamps of the demuxer packets (#336) applies to MPEG-1 too,
# whose decoder always has a reordering delay (has_b_frames is 1, so it does not tell a stream with B-frames).
check ramp_mpeg1_128.mpg "MPEG-PS (MPEG-1 video, 128x128, no B-frames, #336)" mpeg1video 24 -c:v mpeg1video -bf 0 -f mpeg
check ramp_mpeg2.mpg "MPEG-PS (MPEG-2 video, B-frames)" mpeg2video 24 -c:v mpeg2video -bf 2 -g 8 -q:v 2 -f mpeg
check ramp_mpeg2.vob "VOB (MPEG-2 video, B-frames)" mpeg2video 24 -c:v mpeg2video -bf 2 -g 8 -q:v 2 -f vob
# At 128x128 without B-frames, the timestamps of the last 11 pictures of this VOB are one frame late, with no later PTS
# to correct them: it counted 41 frames (#336), and the end is now read from the timestamps of its demuxer packets
# (FFmpegFile::shiftedStreamLastDts()).
check ramp_mpeg2_128.vob "VOB (MPEG-2 video, 128x128, no B-frames, #336)" mpeg2video 24 -c:v mpeg2video -f vob
# The same VOB without ramp frame 35 (a real one-frame gap, 5 frames before the end): the run of late timestamps that
# reaches the end of the file is lowered (FFmpegFile::correctHighRun()), as without the gap, so it counts 41 frame times
# (42 before, #336). (The frames before the gap stay one frame late: a late run that ends at a real gap, rather than at a
# repeated timestamp, is kept as it is, see correctHighRun(); not checked here.)
echo "== VOB (MPEG-2 video, 128x128, no B-frames, without ramp frame 35, #336) =="
if ! have_encoder mpeg2video; then
    skip "no mpeg2video encoder in the ffmpeg CLI"
elif ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" -vf "select=not(eq(n\,35))" -fps_mode passthrough \
    -c:v mpeg2video -f vob "$tmp/ramp_gap.vob"; then
    echo "FAIL: could not generate ramp_gap.vob"
    rc=1
else
    # shellcheck disable=SC2086
    "$bin" "$tmp/ramp_gap.vob" --frames 41 --open-only ${FFMPEG_READ_TEST_ARGS:-} || rc=1
fi
# check_seek_reference NAME DESCRIPTION ENCODER FFMPEG_OUTPUT_ARGS...
# 240 frames (10 s at 24 fps) of a slowly changing gray, a few hundred bytes per picture, and the reference: the frames
# that the ffmpeg CLI decodes in order, renumbered (setpts), in lossless FFV1. Long enough for seeks that do not decode
# from the start of the file, and land more than the 1 s window after the first packet read before the requested frame
# (see Stream::armResync()): every frame must be that of the reference in every order (with 1 and 8 decoder threads,
# which MPEG-1/2 decoders only use as slice threads), and each request of an order with backward jumps, the first one
# in a newly opened file, and one in the first second of the file, must seek at most once (SEEK_REFERENCE_MAX_SEEKS
# times, if set). SEEK_REFERENCE_FILTER: filters appended to the source (starting with a comma). SEEK_REFERENCE_RATE: its
# frame rate (default 24). SEEK_REFERENCE_CUT=N:
# the file starts at its (N+1)th video packet (cut with ffprobe's positions, as a capture that starts in a GOP), and the
# reader must count the SEEK_REFERENCE_FRAMES frames (default 240) that the ffmpeg CLI decodes from it.
check_seek_reference() {
    local name="$1" desc="$2" encoder="$3" threads all frames="${SEEK_REFERENCE_FRAMES:-240}" cut="${SEEK_REFERENCE_CUT:-0}" cutpos=""
    shift 3
    echo "== $desc =="
    if ! have_encoder "$encoder" || ! have_encoder ffv1; then
        skip "no $encoder or ffv1 encoder in the ffmpeg CLI"
        return
    fi
    if [ "$cut" -gt 0 ] && ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "color=c=gray:s=128x96:r=${SEEK_REFERENCE_RATE:-24},format=gray,geq=lum='16+mod(N*3\,200)':cb=128:cr=128,format=yuv420p${SEEK_REFERENCE_FILTER:-}" \
        -frames:v 240 "$@" "$tmp/$name" ||
        { [ "$cut" -gt 0 ] && { ! mv "$tmp/$name" "$tmp/whole_$name" ||
            ! cutpos=$(ffprobe -v error -select_streams v:0 -show_entries packet=pos -of csv=p=0 "$tmp/whole_$name" | sed -n "$((cut + 1))p") ||
            [ -z "$cutpos" ] || ! tail -c +$((cutpos + 1)) "$tmp/whole_$name" > "$tmp/$name"; }; } ||
        ! ffmpeg -y -loglevel error -i "$tmp/$name" -vf setpts=N/FRAME_RATE/TB -c:v ffv1 -f matroska "$tmp/ref_$name.mkv"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    all="$(seq -s, 1 "$frames")"
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --frames "$frames" --reference "$tmp/ref_$name.mkv" --reference-frames "$all" \
            ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$name.err"; then
            grep '^FAIL' "$tmp/$name.err" || echo "FAIL"
            echo "(with $threads decoder threads)"
            rc=1
        fi
    done
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --frames "$frames" --order 200,120,60,180,90,10 --order-max-seeks "${SEEK_REFERENCE_MAX_SEEKS:-1}" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
}
check_seek_reference seek_mpeg1.mpg "MPEG-PS (MPEG-1 video, B-frames, 240 frames): every frame after seeks" mpeg1video \
    -c:v mpeg1video -bf 2 -g 8 -q:v 2 -f mpeg
# MPEG-1 PS and low-delay MPEG-2 PS without B-frames (issue #481): a picture whose end is in the next packet of the
# demuxer got the timestamps of the next picture, and the pictures after it were one frame late up to the next PTS (in
# order too: frames 58-66 of the MPEG-1 clip, and 24-32 of the MPEG-2 one, showed the previous picture).
check_seek_reference seek_mpeg1_nob.mpg "MPEG-PS (MPEG-1 video, no B-frames, 240 frames): every frame after seeks" mpeg1video \
    -c:v mpeg1video -bf 0 -q:v 2 -f mpeg
check_seek_reference seek_mpeg2_lowdelay.mpg "MPEG-PS (low-delay MPEG-2 video, no B-frames, 240 frames): every frame after seeks" \
    mpeg2video -c:v mpeg2video -bf 0 -flags +low_delay -q:v 2 -f mpeg
# The same at 29.97 fps, whose frame duration (3003 ticks of 1/90000 s) the timestamps are compared to within half a
# frame, not rounded to frames
SEEK_REFERENCE_RATE=30000/1001 check_seek_reference seek_mpeg1_nob_2997.mpg \
    "MPEG-PS (MPEG-1 video, 29.97 fps, no B-frames, 240 frames): every frame after seeks" mpeg1video -c:v mpeg1video -bf 0 -q:v 2 -f mpeg
# An MPEG-1 PS without B-frames for 240 frames (whose runs of timestamps one frame too high are corrected, #481),
# followed by 120 frames with B-frames (issue #517): two PS files joined, the second one with timestamps that follow
# those of the first one. A decoded B-frame turned the correction off for the rest of the file: in reverse order (the
# B-frames first), the runs of the first part were not corrected, and frames 174-183 were the previous picture; also
# when read again after a seek, once the B-frames were read in order. Every frame must be the one the ffmpeg CLI
# decodes, in every order.
echo "== MPEG-PS (MPEG-1 video, 240 frames without B-frames, then 120 frames with B-frames): every frame after seeks =="
if ! have_encoder mpeg1video || ! have_encoder ffv1; then
    skip "no mpeg1video or ffv1 encoder in the ffmpeg CLI"
elif ! command -v ffprobe >/dev/null 2>&1; then
    skip "no ffprobe CLI"
else
    joined_src="color=c=gray:s=128x96:r=24,format=gray,geq=lum='16+mod(N*3\,200)':cb=128:cr=128,format=yuv420p"
    # joined_b OFFSET: the second part, with -output_ts_offset OFFSET; first_dts: the DTS of its first packet (90 kHz)
    joined_b() {
        ffmpeg -y -loglevel error -f lavfi -i "$joined_src" -vf "trim=start_frame=240:end_frame=360,setpts=PTS-STARTPTS" \
            -c:v mpeg1video -bf 2 -g 8 -q:v 2 -output_ts_offset "$1" -f mpeg "$tmp/joined_b.mpg" &&
            first_dts=$(ffprobe -v error -select_streams v:0 -show_entries packet=dts -of csv=p=0 "$tmp/joined_b.mpg" | grep -v N/A | sed -n 1p) &&
            [ -n "$first_dts" ]
    }
    # The muxer does not add the offset to its own start: the offset is corrected once from the first DTS it gives, so
    # that the DTS of the second part follow those of the first part (the last one, plus one frame of 3750 ticks).
    if ! ffmpeg -y -loglevel error -f lavfi -i "$joined_src" -frames:v 240 -c:v mpeg1video -bf 0 -q:v 2 -f mpeg "$tmp/joined_a.mpg" ||
        ! last_dts=$(ffprobe -v error -select_streams v:0 -show_entries packet=dts -of csv=p=0 "$tmp/joined_a.mpg" | grep -v N/A | tail -n 1) ||
        [ -z "$last_dts" ] || ! joined_b 10 ||
        ! joined_b "$(awk -v a="$last_dts" -v b="$first_dts" 'BEGIN { printf "%.6f", 10 + (a + 3750 - b) / 90000 }')" ||
        [ "$first_dts" != $((last_dts + 3750)) ] ||
        ! cat "$tmp/joined_a.mpg" "$tmp/joined_b.mpg" > "$tmp/joined_ab.mpg" ||
        ! ffmpeg -y -loglevel error -i "$tmp/joined_ab.mpg" -vf setpts=N/FRAME_RATE/TB -c:v ffv1 -f matroska "$tmp/ref_joined_ab.mkv"; then
        echo "FAIL: could not generate joined_ab.mpg"
        rc=1
    else
        for threads in 1 8; do
            # shellcheck disable=SC2086
            if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/joined_ab.mpg" --frames 360 --reference "$tmp/ref_joined_ab.mkv" \
                --reference-frames "$(seq 1 360 | paste -sd, -)" --order "$(seq 1 300 | paste -sd, -),$(seq 1 240 | paste -sd, -)" \
                ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/joined_ab.err"; then
                grep '^FAIL' "$tmp/joined_ab.err" || echo "FAIL"
                echo "(with $threads decoder threads)"
                rc=1
            fi
        done
    fi
fi
check_seek_reference seek_mpeg2.vob "VOB (MPEG-2 video, no B-frames, 240 frames): every frame after seeks" mpeg2video \
    -c:v mpeg2video -q:v 2 -f vob
# With B-frames, the timestamps of the last pictures are two frames early: it counted 238 frames (#336).
check_seek_reference seek_mpeg2_b.vob "VOB (MPEG-2 video, B-frames, 240 frames, #336): every frame after seeks" mpeg2video \
    -c:v mpeg2video -bf 2 -q:v 2 -f vob
# MPEG-4 Part 2 without B-frames: libavformat interpolates the PTS of every packet (no reordering delay), and the
# timestamps after a seek were counted from the end of a cut picture all the same.
check_seek_reference seek_mpeg4.vob "VOB (MPEG-4 Part 2, no B-frames, 240 frames): every frame after seeks" mpeg4 \
    -c:v mpeg4 -bf 0 -q:v 2 -f vob
# An MPEG-TS whose PES packets each hold one frame, but whose 100th video PES header has no PTS (its PTS_DTS_flags
# cleared, as after damage): every frame must be that of the clean file, in every order, with at most 2 seeks per
# request, as in the clean file (the timestamps of the stream are not taken as shifting, see timestampsMayShift()).
echo "== MPEG-TS (H.264 with B-frames, one PES header without a PTS) =="
if ! have_encoder libx264; then
    skip "no libx264 encoder in the ffmpeg CLI"
elif ! command -v perl >/dev/null 2>&1; then
    skip "no perl"
elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v 240 -c:v libx264 -g 24 -bf 2 -pix_fmt yuv420p "$tmp/clean_one_nopts.ts" ||
    ! perl -e 'local $/; open(my $in, "<:raw", $ARGV[0]) or die; my $d = <$in>; my ($n, $p) = (0, 0);
        while (($p = index($d, "\x00\x00\x01\xe0", $p)) >= 0) { if (++$n == 100) { substr($d, $p + 7, 1) = "\x00"; last } $p += 4 }
        die "too few PES packets\n" if $n < 100; open(my $out, ">:raw", $ARGV[1]) or die; print $out $d' \
        "$tmp/clean_one_nopts.ts" "$tmp/one_nopts.ts"; then
    echo "FAIL: could not generate one_nopts.ts"
    rc=1
else
    # shellcheck disable=SC2086
    "$bin" "$tmp/one_nopts.ts" --frames 240 --reference "$tmp/clean_one_nopts.ts" --reference-frames "$(seq -s, 1 240)" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
    # shellcheck disable=SC2086
    "$bin" "$tmp/one_nopts.ts" --frames 240 --order 200,120,60,180,90,10 --order-max-seeks 2 ${FFMPEG_READ_TEST_ARGS:-} || rc=1
fi
# A larger MPEG-1 elementary stream, whose duration estimated from the bit rate is a few frames (not 40): the
# stream duration has the same estimate.
check_count testsrc_mpeg1.m1v "MPEG-1 elementary stream (1920x1080): frame count" mpeg1video testsrc2=size=1920x1080:rate=24 \
    -c:v mpeg1video -f mpeg1video
# B-frames whose first DTS is negative, and whose first frame is at 0 (#353): an MPEG-4 elementary stream (a generic
# index, keyed by the DTS), Matroska and MXF.
check ramp_bframes_mpeg4.m4v "MPEG-4 elementary stream (B-frames)" mpeg4 24 -c:v mpeg4 -bf 2 -f m4v
check ramp_mpeg4_bf.mkv "Matroska (MPEG-4, B-frames)" mpeg4 24 -c:v mpeg4 -bf 2
check ramp_mpeg2_bf.mxf "MXF (MPEG-2, B-frames)" mpeg2video 24 -c:v mpeg2video -bf 2 -g 8 -q:v 2
# Elementary streams and image pipes without timestamps (#336, #162, #450): raw H.264 and HEVC, whose packets
# libavformat gives no timestamps at all, and PNG image pipes, in which libavformat cannot seek: small frames (several
# per 4096-byte read) have no byte position, and larger frames get the position of a read before them, but the seek
# fails all the same (also with ffmpeg -ss). Each was counted as 1 frame. Every frame must be counted and decoded, in
# every order, also in 240-frame clips, compared with the frames that the ffmpeg CLI decodes in order. The packets of
# raw H.264 and HEVC are numbered in decoding order, and the frames are placed as in AVI (DTS without PTS): with
# B-frames, a request for one of the frames just before a keyframe sought twice (issue #490). A PNG pipe decodes from the
# start of the file for each request that seeks (issue #491). (Field-coded H.264, whose two fields are two packets of
# one frame, is not tested: no encoder of the ffmpeg CLI writes it.)
check ramp_bframes.h264 "H.264 elementary stream (B-frames)" libx264 24 $X264 -f h264
check ramp_nob.h264 "H.264 elementary stream (no B-frames)" libx264 24 -c:v libx264 -g 8 -bf 0 -pix_fmt yuv420p -f h264
check ramp_bframes.hevc "HEVC elementary stream (B-frames, open GOPs)" libx265 24 \
    -c:v libx265 -x265-params log-level=error:keyint=8 -pix_fmt yuv420p -f hevc
check ramp_png.pipe "PNG image pipe" png 24 -c:v png -f image2pipe
check_seek_reference seek_h264.h264 "H.264 elementary stream (B-frames, 240 frames): every frame after seeks" \
    libx264 -c:v libx264 -g 24 -bf 2 -pix_fmt yuv420p -f h264
check_seek_reference seek_hevc.hevc "HEVC elementary stream (open GOPs, 240 frames): every frame after seeks" \
    libx265 -c:v libx265 -x265-params log-level=error:keyint=24 -pix_fmt yuv420p -f hevc
check_seek_reference seek_png.pipe "PNG image pipe (240 frames): every frame after seeks" png -c:v png -f image2pipe
SEEK_REFERENCE_FILTER=",noise=alls=30:allf=t" check_seek_reference seek_png_large.pipe \
    "PNG image pipe (240 frames of about 30 KB, with byte positions): every frame after seeks" png -c:v png -f image2pipe
# The seeks of a PNG pipe do not decode from the start of the file (issue #491): the reader seeks to the byte position
# of the PNG file, found at open (each request decoded every frame from the start).
for name in seek_png.pipe seek_png_large.pipe; do
    if [ -f "$tmp/$name" ]; then
        echo "== $name: the seeks do not decode from the start of the file =="
        # shellcheck disable=SC2086
        "$bin" "$tmp/$name" --frames 240 --order 200,120,60,180,90,10,239,1 --order-no-start-seek --order-max-seeks 1 \
            ${FFMPEG_READ_TEST_ARGS:-} || rc=1
    else
        echo "== $name: the seeks do not decode from the start of the file =="
        skip "no $name: its check above did not generate it"
    fi
done
# A PNG pipe whose frames 14 and 28 (1-based) are damaged (16 bytes of their image data overwritten, at their middle, so
# that the PNG files keep their size and the decoder rejects them): their frame times show the previous frame, in every
# order, and the intra-only back-off of the damaged frames (from 1, 2, 4... frames before) seeks to byte positions too,
# without decoding from the start of the file (issue #491).
echo "== PNG image pipe (frames 14 and 28 damaged): gaps, without decoding from the start of the file =="
if ! have_encoder png; then
    skip "no png encoder in the ffmpeg CLI"
elif ! command -v ffprobe >/dev/null 2>&1 || ! command -v perl >/dev/null 2>&1; then
    skip "no ffprobe CLI or perl"
elif ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" -c:v png -f image2pipe "$tmp/clean_damaged_png.pipe" ||
    ! sizes=$(ffprobe -v error -select_streams v:0 -show_entries packet=size -of csv=p=0 "$tmp/clean_damaged_png.pipe" | paste -sd, -) ||
    ! perl -e 'local $/; open(my $in, "<:raw", $ARGV[0]) or die; my $d = <$in>; my @s = split(/,/, $ARGV[1]); my $p = 0;
        for my $i (0 .. $#s) { substr($d, $p + int($s[$i] / 2), 16) = "\xff" x 16 if ($i == 13 || $i == 27); $p += $s[$i] }
        die "sizes do not add up\n" if $p != length($d); open(my $out, ">:raw", $ARGV[2]) or die; print $out $d' \
        "$tmp/clean_damaged_png.pipe" "$sizes" "$tmp/damaged_png.pipe"; then
    echo "FAIL: could not generate damaged_png.pipe"
    rc=1
else
    # shellcheck disable=SC2086
    "$bin" "$tmp/damaged_png.pipe" --tol 3 --ramp 16,4 --frames "$NFRAMES" --gaps 14,28 --order 30,14,10,28,40,2,27 \
        --order-no-start-seek ${FFMPEG_READ_TEST_ARGS:-} || rc=1
fi
# A raw H.264 stream cut at its 6th packet (a capture that starts in a GOP; the keyframes repeat the parameter sets): the
# packets before its first keyframe cannot be decoded, and are not counted (216 frames, as ffprobe -count_frames).
SEEK_REFERENCE_CUT=5 SEEK_REFERENCE_FRAMES=216 check_seek_reference cut.h264 \
    "H.264 elementary stream cut in its first GOP (240 frames, 216 from the first keyframe): every frame after seeks" \
    libx264 -c:v libx264 -g 24 -bf 2 -x264-params repeat-headers=1 -pix_fmt yuv420p -f h264
# A raw HEVC stream cut in its first GOP, so that it starts at an open-GOP CRA picture (fixed GOPs of 24 frames with 3
# B-frames): the decoder does not output the RASL pictures that follow the CRA picture in decoding order (they are
# displayed before it, and reference pictures before the cut), and the stream has the 216 frames from the CRA picture
# on, as ffprobe -count_frames; it counted 219, and frame 1 failed (issue #492).
SEEK_REFERENCE_CUT=5 SEEK_REFERENCE_FRAMES=216 check_seek_reference cut_cra.hevc \
    "HEVC elementary stream cut in its first GOP, starting at an open-GOP CRA picture (216 frames from it): every frame after seeks" \
    libx265 -c:v libx265 -x265-params log-level=error:keyint=24:min-keyint=24:scenecut=0:bframes=3:b-adapt=0:open-gop=1 \
    -pix_fmt yuv420p -f hevc
# The same for H.264 with open GOPs (x264 open-gop=1, fixed GOPs of 24 frames with 2 B-frames): the decoder does not
# output the leading B-frames of the first I-frame, and the stream has the 216 frames from it on; it counted 218.
SEEK_REFERENCE_CUT=5 SEEK_REFERENCE_FRAMES=216 check_seek_reference cut_opengop.h264 \
    "H.264 elementary stream cut in its first GOP, starting at an open-GOP I-frame (216 frames from it): every frame after seeks" \
    libx264 -c:v libx264 -g 24 -bf 2 -x264-params repeat-headers=1:open-gop=1:b-adapt=0:scenecut=0 -pix_fmt yuv420p -f h264
# The cost of the open: the packets of a raw H.264 stream are read once (the file was read twice), plus what
# avformat_find_stream_info() reads first (6.6 MB here).
if have_encoder libx264; then
    if ffmpeg -y -loglevel error -f lavfi -i testsrc2=size=1920x1080:rate=24 -frames:v 120 -c:v libx264 -preset veryfast -b:v 60M \
        -g 24 -bf 2 -pix_fmt yuv420p -f h264 "$tmp/big.h264"; then
        check_open big.h264 "H.264 elementary stream (1920x1080, 120 frames, 15 MB): frame count, and the file read once at open" \
            120 $(($(wc -c <"$tmp/big.h264") * 7 / 4)) --fps 24
        rm -f "$tmp/big.h264"
    else
        echo "FAIL: could not generate big.h264"
        rc=1
    fi
else
    echo "== H.264 elementary stream (1920x1080, 120 frames, 15 MB): frame count, and the file read once at open =="
    skip "no libx264 encoder in the ffmpeg CLI"
fi
# An edit list that starts after the first frames (negative timestamps): they are not displayed.
check_frames ramp_preroll1.mp4 "MP4 (H.264, edit list, first frame not displayed: negative timestamp)" libx264 24 39 1 \
    $X264 -output_ts_offset -0.041666666666666667
# (and seeks into the first GOP, in the pre-roll of the edit list: no request decodes from the start of the file)
CHECK_HARNESS_ARGS="--order 36,2,30,1,20,4 --order-no-start-seek" \
    check_frames ramp_preroll3.mp4 "MP4 (H.264, edit list, first 3 frames not displayed: negative timestamps)" libx264 24 37 3 \
    $X264 -output_ts_offset -0.125
check_frames ramp_preroll2.mov "MOV (H.264, edit list, first 2 frames not displayed: negative timestamps)" libx264 24 38 2 \
    $X264 -output_ts_offset -0.083333333333333333
# AVI has no PTS: the decoder gives the frames the DTS of the packet after which they are output.
check ramp_bframes.avi "AVI (MPEG-4 with B-frames, no PTS)" mpeg4 24 -c:v mpeg4 -bf 2 -g 8 -q:v 2
# Any decoder is used, and H.264 and MPEG-2 in AVI are read (#339): with H.264 B-pyramids, the frames are delayed by
# 2 frames, which the frame count must not lose.
check ramp_h264.avi "AVI (H.264 without B-frames, no PTS)" libx264 24 -c:v libx264 -g 8 -bf 0 -pix_fmt yuv420p
check ramp_h264_bframes.avi "AVI (H.264 with B-frames, no PTS)" libx264 24 $X264
# 240 frames of H.264 with B-frames in AVI, whose index is on the DTS: a request for a frame just before a keyframe
# sought twice, the first seek landing on that keyframe (issue #490); every frame must be that of the ffmpeg CLI, with
# at most one seek per request.
check_seek_reference seek_h264.avi "AVI (H.264 with B-frames, 240 frames): every frame after seeks" libx264 \
    -c:v libx264 -g 24 -bf 2 -pix_fmt yuv420p
check ramp_mpeg2_bframes.avi "AVI (MPEG-2 with B-frames, no PTS)" mpeg2video 24 -c:v mpeg2video -bf 2 -g 8 -q:v 2
check ramp_utvideo.avi "AVI (UtVideo)" utvideo 24 -c:v utvideo -pix_fmt yuv420p
check ramp_dv.dv "DV (PAL)" dvvideo 25 -vf scale=720:576 -c:v dvvideo -pix_fmt yuv420p
# MPEG-1 in AVI: in the packets that avformat_find_stream_info() buffered, libavformat gave the first one a PTS (before
# the decoder set the delay, which the MPEG-1 sequence header does not give), and the next ones none; the reader
# probes again after a seek (see FFmpegFile::getStreamStartTime()). With and without B-frames.
check ramp_mpeg1_bframes.avi "AVI (MPEG-1 with B-frames, no PTS)" mpeg1video 24 -c:v mpeg1video -g 8 -bf 2 -q:v 2
check ramp_mpeg1.avi "AVI (MPEG-1 without B-frames, no PTS)" mpeg1video 24 -c:v mpeg1video -g 8 -bf 0 -q:v 2
# The probes at open read at most 1024 packets of the file: one MPEG-1 picture in AVI with 120 s of PCM audio (11.5 MB)
# was read to its end at open by the probe of the packets after the first one (openfx-io#510), and one MPEG-4 Part 2
# picture encoded with B-frames by the decode of the first packets, whose decoder waits for a second picture (issue
# #511). The 4 MB limit: 1024 packets of about 2 KB of PCM, plus what avformat_find_stream_info() reads.
check_still_audio() {
    # check_still_audio NAME ENCODER ES_MUXER DESCRIPTION [ENCODER_ARGS...]: the picture is written as an ES_MUXER
    # elementary stream, then copied to AVI
    local name="$1" encoder="$2" format="$3" desc="$4"
    shift 4
    if ! have_encoder "$encoder"; then
        echo "== $desc =="
        skip "no $encoder encoder in the ffmpeg CLI"
    elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=160x120:r=24 -frames:v 1 -c:v "$encoder" "$@" -f "$format" "$tmp/$name.es" ||
        ! ffmpeg -y -loglevel error -i "$tmp/$name.es" -f lavfi -t 120 -i sine=sample_rate=48000 \
            -map 0:v -map 1:a -c:v copy -c:a pcm_s16le "$tmp/$name"; then
        echo "== $desc =="
        echo "FAIL: could not generate $name"
        rc=1
    else
        check_open "$name" "$desc" 1 4000000
    fi
}
check_still_audio still_audio.avi mpeg1video mpeg1video "AVI (one MPEG-1 picture, 120 s of PCM audio): bytes read at open"
check_still_audio still_mpeg4_audio.avi mpeg4 m4v "AVI (one MPEG-4 Part 2 picture with -bf 2, 120 s of PCM audio): bytes read at open" \
    -bf 2
# APNG (#162): in RGBA (opaque testsrc2), the encoder writes partial frames, blended over the previous one (blend op OVER) or over
# the one before it (dispose op PREVIOUS), so that a frame depends on the earlier ones: after seeks, in reverse
# and in a random order, every frame must be the sequential one, with 1 and 8 decoder threads.
echo "== APNG (testsrc2 in RGBA, opaque: partial frames blended over the previous ones) =="
if ! have_encoder apng; then
    skip "no apng encoder in the ffmpeg CLI"
elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=128x96:r=24 -frames:v 48 -pix_fmt rgba -c:v apng -f apng "$tmp/blend.apng"; then
    echo "FAIL: could not generate blend.apng"
    rc=1
else
    for threads in 1 8; do
        # shellcheck disable=SC2086
        FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/blend.apng" --tol 1 --frames 48 --order 40,10,30,5,47,46 \
            ${FFMPEG_READ_TEST_ARGS:-} || { echo "(with $threads decoder threads)"; rc=1; }
    done
fi
check ramp_prores_24.mkv "Matroska (ProRes, 24 fps)" prores_ks 24 -c:v prores_ks
check ramp_vp9_24.webm "WebM (VP9, 24 fps)" libvpx-vp9 24 -c:v libvpx-vp9 -g 8 -crf 10 -b:v 0
check ramp_vp8_24.webm "WebM (VP8, 24 fps)" libvpx 24 -c:v libvpx -g 8 -crf 4 -b:v 10M
check ramp_vfr_30.mkv "VFR Matroska (H.264, 30 fps, jittered timestamps)" libx264 30 \
    -vf "settb=1/1000,setpts=(N/30+0.006*sin(N*1.7))/TB" -fps_mode passthrough -enc_time_base 1/1000 $X264
for ext in mkv mp4 mov; do
    EXT="$(echo "$ext" | tr '[:lower:]' '[:upper:]')"
    check_vfr "ramp_gaps.$ext" "VFR $EXT (H.264, 24 fps, gaps after a B-frame)" 24 12 2 2 0 0
    check_vfr "ramp_gop_gap.$ext" "VFR $EXT (H.264, 24 fps, gap after the first GOP)" 24 7 6 1 0 0
done
check_vfr ramp_end_gap.mkv "VFR MKV (H.264, 24 fps, gaps and a gap at the end)" 20 12 2 2 1.3333 32 -c:a pcm_s16le
check_vfr ramp_end_gap.mov "VFR MOV (H.264, 24 fps, gaps and a gap at the end)" 20 12 2 2 1.3333 32 -c:a pcm_s16le
# Video only, with a last frame of 6 frames (BlockDuration in Matroska, stts in MP4): not a truncated file, the last
# frame holds until the end of the movie (#189).
for ext in mkv mp4; do
    EXT="$(echo "$ext" | tr '[:lower:]' '[:upper:]')"
    check_vfr "ramp_long_last.$ext" "VFR $EXT (H.264, 24 fps, gaps and a long last frame, no audio)" 20 12 2 2 0 32 \
        -bf 0 -bsf:v "setts=duration=if(eq(N\,19)\,6*DURATION\,DURATION)"
done
check_corrupt ramp_corrupt_gap.mkv "VFR MKV (H.264, 24 fps, corrupted B-frame before a gap)" 24 2 2 0 0
# Sequentially, a seek for frame 1, and one to decode from the start when the corrupted frame
# is first held: the following frames in the gap must not seek.
check_corrupt ramp_corrupt_long_gap.mkv "VFR MKV (H.264, 24 fps, corrupted B-frame before a 20-frame gap)" 24 21 1 0 2
check_corrupt ramp_corrupt_end_gap.mkv "VFR MKV (H.264, 24 fps, corrupted last frame before a 35-frame gap at the end)" 13 0 0 2 2
check_swapped ramp_swapped.mov "MOV (H.264, 24 fps, broken timestamps: two PTS swapped)"
check_forward ramp_forward.mp4 "MP4 (H.264, GOP 50): forward requests in a GOP decode forward, without a seek"
check_forward ramp_forward.mkv "Matroska (H.264, GOP 50): forward requests in a GOP decode forward, without a seek"
check_forward ramp_forward.ts "MPEG-TS (H.264, GOP 50): forward requests within 1 s decode forward, without a seek" -f mpegts
check_forward_ts_jump forward_jump.ts "MPEG-TS (H.264, GOP 50, a 20 s timestamp jump): requests far ahead seek"
check_forward_asf_noindex forward_noindex.asf "ASF (MPEG-4, GOP 25, no index): requests far ahead seek"
check_forward_open_gop forward_open_gop.mp4 "MP4 (HEVC, open GOPs): requests close ahead decode forward, also leading pictures"
X265_OPEN_GOP="keyint=24:min-keyint=24:scenecut=0:open-gop=1:bframes=3:log-level=error"
check_open_gop_seek open_gop_seek_hevc.mp4 "MP4 (HEVC, open GOPs): seeks for leading pictures do not decode from the start" libx265 \
    "--order-no-start-seek --order-max-seeks 2" -c:v libx265 -x265-params "$X265_OPEN_GOP"
check_open_gop_seek open_gop_seek_h264.mp4 "MP4 (H.264, open GOPs): seeks for leading pictures do not decode from the start" libx264 \
    "--order-no-start-seek --order-max-seeks 2" -c:v libx264 -g 24 -keyint_min 24 -bf 3 -x264-params open-gop=1:scenecut=0
check_open_gop_seek open_gop_seek_h264.ts "MPEG-TS (H.264, open GOPs): at most 2 seeks per request (no index to trust)" libx264 \
    "--order-max-seeks 2" -c:v libx264 -g 24 -keyint_min 24 -bf 3 -x264-params open-gop=1:scenecut=0 -f mpegts
# Backward requests in an open-GOP MPEG-TS (GOP 24, 7 B-frames), further from the start than twice the largest keyframe
# interval (frames 70-96), decode from an earlier timestamp, not from the start of the file, with at most 2 seeks
# (issue #334: every backward request decoded from the start).
OPEN_GOP_BACK_ORDERS="$(seq 96 -1 70 | paste -sd, -) 90,75,95,72,80"
CHECK_OPEN_GOP_ORDERS="$OPEN_GOP_BACK_ORDERS" check_open_gop_seek open_gop_back_h264.ts \
    "MPEG-TS (H.264, open GOPs): backward requests do not decode from the start" libx264 "--order-no-start-seek --order-max-seeks 2" \
    -c:v libx264 -g 24 -keyint_min 24 -bf 7 -x264-params open-gop=1:scenecut=0 -f mpegts
CHECK_OPEN_GOP_ORDERS="$OPEN_GOP_BACK_ORDERS" check_open_gop_seek open_gop_back_hevc.ts \
    "MPEG-TS (HEVC, open GOPs): backward requests do not decode from the start" libx265 "--order-no-start-seek --order-max-seeks 2" \
    -c:v libx265 -x265-params "keyint=24:min-keyint=24:scenecut=0:open-gop=1:bframes=7:log-level=error" -f mpegts
# The same in MPEG-PS (-f vob, as on DVDs), with FFmpeg's own MPEG-2 encoder, whose GOPs are open without -flags +cgop.
CHECK_OPEN_GOP_ORDERS="$OPEN_GOP_BACK_ORDERS" check_open_gop_seek open_gop_back_mpeg2.mpg \
    "MPEG-PS (MPEG-2, open GOPs): backward requests do not decode from the start" mpeg2video "--order-no-start-seek --order-max-seeks 2" \
    -c:v mpeg2video -g 24 -bf 7 -f vob
# HEVC with a CRA every 2 frames (#162): each CRA has a leading (RASL) picture, which the decoder drops after a
# seek to that CRA: a request for one, after a far frame or in a random order, decodes from the CRA before.
check_open_gop_seek open_gop_seek_hevc_g2.mp4 "MP4 (HEVC, open GOPs of 2 frames): every frame after seeks" libx265 \
    "--order-no-start-seek --order-max-seeks 2" \
    -c:v libx265 -x265-params "keyint=2:min-keyint=2:scenecut=0:open-gop=1:log-level=error"
# The same in MPEG-TS (#437), whose index is not used: at 1 thread, requests for leading pictures failed with "no frame
# could be decoded at or before this frame", until the retries from earlier timestamps of #432. Those retries reach the
# start of this 4 s file for the frames of its first 2 s (Stream::earlierRestartTs()), so only the number of seeks is
# bounded.
check_open_gop_seek open_gop_seek_hevc_g2.ts "MPEG-TS (HEVC, open GOPs of 2 frames): every frame after seeks" libx265 \
    "--order-max-seeks 2" \
    -c:v libx265 -x265-params "keyint=2:min-keyint=2:scenecut=0:open-gop=1:log-level=error" -f mpegts
fi

if part intra-refresh; then
# H.264 with intra refresh in MP4 (libx264 -intra-refresh 1, 240 frames, 320x240, GOP 24, no B-frames): only the first
# keyframe is an IDR frame, the others are recovery points with a recovery frame count, which the MP4 muxer flags as sync
# samples, and whose frames the decoder only outputs from the recovery point on. After a seek to the ones whose
# frame_num is 0 (frames 97 and 193), the decoder lacks references, and the next 24 frames differed from the sequential
# ones (issue #442). The script first checks that the ffmpeg CLI shows this (-ss at each keyframe, compared with the
# sequential decode, by pts with -f framemd5), and otherwise reports a SKIPPED line (FFmpeg may have fixed its decoder,
# or another libx264 numbers the frames differently), but still runs the checks below, which hold either way. A
# request after such a seek decodes from two keyframes before: every frame must be the sequential one, in every order,
# with 1 and 8 decoder threads, and decoding every frame in reverse order must read at most 120 times the file (about
# 85 measured, with a margin for other encoders and platforms; 54 before, when these frames were wrong).
echo "== MP4 (H.264, intra refresh, GOP 24): every frame after seeks =="
if ! have_encoder libx264; then
    skip "no libx264 encoder in the ffmpeg CLI"
elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v 240 -c:v libx264 -intra-refresh 1 -g 24 -bf 0 \
    -pix_fmt yuv420p "$tmp/intra_refresh.mp4" ||
    ! ffmpeg -v error -i "$tmp/intra_refresh.mp4" -f framemd5 - >"$tmp/intra_refresh.md5"; then
    echo "FAIL: could not generate intra_refresh.mp4"
    rc=1
else
    differing=0
    for ss in 1 2 3 4 5 6 7 8 9; do
        n=$(ffmpeg -v error -ss "$ss" -i "$tmp/intra_refresh.mp4" -copyts -f framemd5 - 2>/dev/null |
            awk -F, 'NR == FNR { if ($0 !~ /^#/) { gsub(/ /, ""); a[$3] = $6 }; next } $0 !~ /^#/ { gsub(/ /, ""); if (($3 in a) && (a[$3] != $6)) ++n } END { print n + 0 }' \
                "$tmp/intra_refresh.md5" -)
        differing=$((differing + n))
    done
    if [ "$differing" -eq 0 ]; then
        # (a NOTE, not a skip: the checks below still run; tests/ctest_skips.sh lists it)
        echo "NOTE: this FFmpeg/libx264 no longer reproduces issue #442: the ffmpeg CLI decodes every frame of intra_refresh.mp4 after a seek as sequentially (the checks below still run)"
    fi
    size=$(wc -c < "$tmp/intra_refresh.mp4")
    # shellcheck disable=SC2086
    if ! FFMPEG_READ_TEST_THREADS=1 "$bin" "$tmp/intra_refresh.mp4" --frames 240 --max-reverse-bytes $((120 * size)) \
        ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/intra_refresh.out" 2>&1; then
        grep -E '^ *(FAIL|REVERSE-BYTES|MISMATCH)' "$tmp/intra_refresh.out" || echo "FAIL"
        echo "(intra_refresh.mp4: decoding in reverse order must not read more than 120 times the file)"
        rc=1
    fi
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/intra_refresh.mp4" --reference "$tmp/intra_refresh.mp4" \
            --reference-frames "$(seq -s, 1 240)" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/intra_refresh.err"; then
            grep '^FAIL' "$tmp/intra_refresh.err" || echo "FAIL"
            echo "(intra_refresh.mp4, with $threads decoder threads)"
            rc=1
        fi
    done
    # The same with damage (issue #516): the decoder restarted at each keyframe after the damage, before it recovered
    # from the previous one (it outputs nothing until the recovery frame count), and every frame after the damage
    # failed. The decoder now goes on from the first recovery point after the damage, and the frames are used from the
    # second keyframe after it (#442: after a restart at a recovery point whose frame_num is 0, the decoder outputs
    # wrong frames up to the end of the next refresh). In every order, with 1 and 8 decoder threads, also in Matroska:
    # - first (and only) IDR picture damaged: the restart is at frame 25; frames 1-72 must fail, and frames 73-240 must
    #   be those of the clean file;
    # - packet 80 damaged (frame 81): the restart is at frame 97, a recovery point whose frame_num is 0; every frame
    #   must be that of a reference made from the clean file with frames 81-144 frozen on frame 80 (FFV1): the damaged
    #   frame and the frames up to the restart point show frame 80 (a gap); from frame 121, the first keyframe after
    #   the restart, they would be wrong.
    # With B-frames (intra_refresh_bf, issue #543): libx264's recovery frame count is in reference frames (20), and the
    # keyframes are about 26 frames apart (frames 25, 51, 77, 102, 128, ...), so that the decoder outputs its first
    # frame after a restart only after the next keyframe packet. The reader restarted the decoder at each keyframe, and
    # every frame after the damage failed. The frames are now used from the second keyframe after the restart:
    # - first IDR picture damaged: the restart is at frame 25; frames 1-76 must fail, and frames 77-240 must be those of
    #   the clean file (the ffmpeg CLI outputs frames 54-240, all of them those of the clean file);
    # - packet 60 damaged: the restart is at frame 77, the restart point at frame 128; every frame must be that of a
    #   reference made from the clean file with frames 60-61 frozen on frame 59 and frames 63-127 on frame 62 (FFV1).
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v 240 -c:v libx264 -intra-refresh 1 -g 24 -bf 2 \
        -pix_fmt yuv420p "$tmp/intra_refresh_bf.mp4" ||
        ! ffmpeg -y -loglevel error -i "$tmp/intra_refresh.mp4" -c copy "$tmp/intra_refresh.mkv" ||
        ! ffmpeg -y -loglevel error -i "$tmp/intra_refresh_bf.mp4" -c copy "$tmp/intra_refresh_bf.mkv" ||
        ! ffmpeg -y -loglevel error -i "$tmp/intra_refresh.mp4" -vf "split[a][b];[a][b]freezeframes=first=80:last=143:replace=79" -c:v ffv1 \
            "$tmp/intra_refresh_frozen80.mkv" ||
        ! ffmpeg -y -loglevel error -i "$tmp/intra_refresh_bf.mp4" \
            -vf "split=3[a][b][c];[a][b]freezeframes=first=59:last=60:replace=58[d];[d][c]freezeframes=first=62:last=126:replace=61" \
            -c:v ffv1 "$tmp/intra_refresh_bf_frozen60.mkv"; then
        echo "FAIL: could not generate the intra refresh clips with damage and their references"
        rc=1
    else
        for damage in "intra_refresh 0 $(seq -s, 73 240) $(seq -s, 1 72) -" \
            "intra_refresh 80 $(seq -s, 1 240) - intra_refresh_frozen80.mkv" \
            "intra_refresh_bf 0 $(seq -s, 77 240) $(seq -s, 1 76) -" \
            "intra_refresh_bf 60 $(seq -s, 1 240) - intra_refresh_bf_frozen60.mkv"; do
            read -r source packet refs fails ref <<<"$damage"
            failArgs=()
            [ "$fails" = "-" ] || failArgs=(--fail "$fails")
            for ext in mp4 mkv; do
                damaged="${source}_damaged$packet.$ext"
                reference="$ref"
                [ "$reference" = "-" ] && reference="$source.$ext"
                if ! ffmpeg -y -loglevel error -i "$tmp/$source.$ext" -c copy -bsf:v "noise=amount='if(eq(n,$packet),1,0)'" \
                    "$tmp/$damaged"; then
                    echo "FAIL: could not generate $damaged"
                    rc=1
                    continue
                fi
                for threads in 1 8; do
                    # shellcheck disable=SC2086
                    if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$damaged" --frames 240 --reference "$tmp/$reference" \
                        --reference-frames "$refs" ${failArgs[@]+"${failArgs[@]}"} ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/$damaged.err"; then
                        grep '^FAIL' "$tmp/$damaged.err" || echo "FAIL"
                        echo "($damaged, with $threads decoder threads)"
                        rc=1
                    fi
                done
            done
        done
    fi
fi
fi

if part damaged; then
# Damaged packets (GOP 8: I0 P3 B1 B2 P6 B4 B5 P7 in decoding order, without scene cuts): the damaged
# frame is a gap, and the frames of its GOP (and the last ones of the previous GOP, which the decoder
# outputs after the next reference frame) show what the decoder conceals.
X264_GOP="-c:v libx264 -g 8 -bf 2 -x264-params b-adapt=0:scenecut=0 -pix_fmt yuv420p"
check_damaged ramp_damaged_p.mkv "MKV (H.264, 24 fps, damaged P-frame)" libx264 N 12 15 7,8,9,10,11,12,13,14,15,16 "" $X264_GOP
check_damaged ramp_damaged_idr.mkv "MKV (H.264, 24 fps, damaged IDR frame)" libx264 N 8 9 7,8,9,10,11,12,13,14,15,16 "" $X264_GOP
check_damaged ramp_damaged_b.mkv "MKV (H.264, 24 fps, damaged B-frame)" libx264 N 18 18 15,16,17,18,19,20,21,22,23,24 "" $X264_GOP
check_damaged ramp_damaged_vfr.mkv "VFR MKV (H.264, 24 fps, gaps, two damaged B-frames)" libx264 \
    "if(lte(N\,12)\,N\,12+2+2*(N-13))" "13 27" "" "" "" $X264_GOP
check_damaged ramp_damaged_gop.mkv "MKV (H.264, 24 fps, damaged first GOP: its frames fail)" libx264 N "0 1 2 3 4 5 6 7" "" "" \
    1,2,3,4,5,6,7,8 $X264_GOP
# Intra-only codecs: after a seek to a damaged frame, the previous frame must be held too, for two isolated damaged
# frames and a run of 4, the run decoded first in a newly opened file (--fresh), in reverse and in another order.
CHECK_DAMAGED_ARGS="--fresh 22,24,21,23,24,23,22,21" check_damaged ramp_damaged_prores.mov \
    "MOV (ProRes, 24 fps, two damaged frames and a run of 4)" prores_ks N "13 20 21 22 23 27" 14,21,22,23,24,28 "" "" -c:v prores_ks
RAMP_PIX_FMT=yuvj420p CHECK_DAMAGED_ARGS="--fresh 22,24,21,23,24,23,22,21" check_damaged ramp_damaged_mjpeg.avi \
    "AVI (MJPEG, 24 fps, two damaged frames and a run of 4)" mjpeg N "13 20 21 22 23 27" 14,21,22,23,24,28 "" "" \
    -c:v mjpeg -q:v 2 -pix_fmt yuvj420p
# Intra-only codecs: a frame that the decoder outputs with damaged slices (decode_error_flags, which the ffmpeg CLI
# reports as "corrupt decoded frame"), whose undecoded slices keep the contents of the decoder buffer, i.e. depend on
# the read order and the threads, is a gap too (issue #219), also decoded first in a newly opened file (--fresh), where
# the buffer is new and zero-filled. Packets 2 and 18 at amount 60 give such frames with FFmpeg 8.0 and 9.0, whose
# mean is far from that of the previous frame.
CHECK_DAMAGED_NOISE=60 CHECK_DAMAGED_ARGS="--fresh 3,19,4" check_damaged ramp_damaged_slices_prores.mov \
    "MOV (ProRes, 24 fps, two frames with damaged slices)" prores_ks N "2 18" 3,19 "" "" -c:v prores_ks
# The first frame with damaged slices has no previous frame to show: it fails with an error, as a first packet that
# the decoder rejects (packet 0 at amount 65 gives such a frame with FFmpeg 8.0 and 9.0).
CHECK_DAMAGED_NOISE=65 CHECK_DAMAGED_ARGS="--fresh 1,2" check_damaged ramp_damaged_slices_first_prores.mov \
    "MOV (ProRes, 24 fps, first frame with damaged slices)" prores_ks N "0" "" "" 1 -c:v prores_ks
# CineForm (CFHD, MOV, every packet a keyframe packet): the decoder flags no frame as a keyframe, and the descriptor
# does not make it intra-only, so the reader restarts the decoder at the next packet after each damaged one (issue
# #312: every frame after the first damaged packet failed). Also decoded first in a newly opened file (--fresh).
CHECK_DAMAGED_ARGS="--fresh 14,15,28,29" check_damaged ramp_damaged_cfhd.mov "MOV (CineForm, 24 fps, two damaged frames)" \
    cfhd N "13 27" 14,28 "" "" -c:v cfhd -pix_fmt yuv422p10le
# MPEG-4 Part 2 (GOP 12, no B-frames, 1 encoder thread for the same bitstream everywhere) in MOV without a
# sync-sample table ("stss" renamed to "free", in the moov of a faststart file; the clean file keeps it): the demuxer
# flags every packet as a keyframe. With the first keyframe damaged, the decoder restarted at the next packet decodes
# a P-frame from a gray frame, without an error: frames 1-12 must fail, and the frames from the next keyframe on must
# be those of the clean file, in every order. A seek in such a file lands on a P-frame, also without damage: every
# frame of the undamaged file must be that of the clean file, in every order (issue #366), here with 2 B-frames; the
# MOVs below (#440, 160x120 and 480 frames instead of 320x240 and 48) check it with the same codec options without
# B-frames, and in MPEG-2 with 2 B-frames (its decoder skips the P-frames until it has a reference). The reader stops
# decoding at the first predicted frame after the requested one, rather than at the next intra frame: in a 48-frame
# GOP, decoding every frame in reverse order reads about 29 times the file with that stop, and 49 times without it
# (1 decoder thread; with frame threads, each request also reads ahead by the decoder delay).
echo "== MOV (MPEG-4 Part 2, no sync-sample table: with a damaged first keyframe, and undamaged with B-frames) =="
if ! have_encoder mpeg4 || ! command -v perl >/dev/null 2>&1; then
    skip "no mpeg4 encoder in the ffmpeg CLI, or no perl"
elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v 48 -c:v mpeg4 -threads 1 -g 12 -bf 0 -q:v 3 \
    -movflags faststart "$tmp/clean_mpeg4.mov" ||
    ! perl -0777 -pe 's/stss/free/' "$tmp/clean_mpeg4.mov" > "$tmp/mpeg4_nostss.mov" ||
    ! ffmpeg -y -loglevel error -i "$tmp/mpeg4_nostss.mov" -c copy -bsf:v "noise=amount='if(eq(n,0),1,0)'" \
        "$tmp/damaged_mpeg4_nostss.mov" ||
    ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v 48 -c:v mpeg4 -threads 1 -g 12 -bf 2 -q:v 3 \
        -movflags faststart "$tmp/clean_mpeg4_bf.mov" ||
    ! perl -0777 -pe 's/stss/free/' "$tmp/clean_mpeg4_bf.mov" > "$tmp/mpeg4_bf_nostss.mov" ||
    ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v 48 -c:v mpeg4 -threads 1 -g 48 -bf 0 -q:v 3 \
        -movflags faststart "$tmp/clean_mpeg4_g48.mov" ||
    ! perl -0777 -pe 's/stss/free/' "$tmp/clean_mpeg4_g48.mov" > "$tmp/mpeg4_g48_nostss.mov"; then
    echo "FAIL: could not generate damaged_mpeg4_nostss.mov, mpeg4_bf_nostss.mov or mpeg4_g48_nostss.mov"
    rc=1
else
    size=$(wc -c < "$tmp/mpeg4_g48_nostss.mov")
    # shellcheck disable=SC2086
    if ! FFMPEG_READ_TEST_THREADS=1 "$bin" "$tmp/mpeg4_g48_nostss.mov" --max-reverse-bytes $((38 * size)) \
        ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/mpeg4_g48_nostss.out" 2>&1; then
        grep -E '^ *(FAIL|REVERSE-BYTES)' "$tmp/mpeg4_g48_nostss.out" || echo "FAIL"
        echo "(mpeg4_g48_nostss.mov: decoding in reverse order must stop at the first predicted frame after each request)"
        rc=1
    fi
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/damaged_mpeg4_nostss.mov" --reference "$tmp/clean_mpeg4.mov" \
            --reference-frames "$(seq -s, 13 48)" --fail "$(seq -s, 1 12)" ${FFMPEG_READ_TEST_ARGS:-} \
            2>"$tmp/damaged_mpeg4_nostss.err"; then
            grep '^FAIL' "$tmp/damaged_mpeg4_nostss.err" || echo "FAIL"
            echo "(damaged_mpeg4_nostss.mov, with $threads decoder threads)"
            rc=1
        fi
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/mpeg4_bf_nostss.mov" --reference "$tmp/clean_mpeg4_bf.mov" \
            --reference-frames "$(seq -s, 1 48)" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/mpeg4_bf_nostss.err"; then
            grep '^FAIL' "$tmp/mpeg4_bf_nostss.err" || echo "FAIL"
            echo "(mpeg4_bf_nostss.mov, with $threads decoder threads)"
            rc=1
        fi
    done
fi
# FFV1 (level 3, slice CRCs, every frame a keyframe) with two damaged frames, whose damaged slices the decoder conceals:
# it reports each damaged slice with its time in seconds when it has the time base of the packets
# (AVCodecContext::pkt_timebase, FFmpeg n9.1 libavcodec/ffv1dec.c:819-823), which the reader gives its decoders as
# ffplay and the ffmpeg CLI do (issue #684); without it, the message gives the timestamp in ticks ("at 542"). Frame 14
# is at 542 ms in Matroska.
echo "== MKV (FFV1 with slice CRCs, two damaged frames: the time of the damage in seconds) =="
if ! have_encoder ffv1; then
    skip "no ffv1 encoder in the ffmpeg CLI"
elif ! ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" -c:v ffv1 -level 3 -slicecrc 1 -slices 4 -g 1 \
    "$tmp/clean_ffv1.mkv" ||
    ! ffmpeg -y -loglevel error -i "$tmp/clean_ffv1.mkv" -c copy -bsf:v "noise=amount=if(eq(n\,13)+eq(n\,27)\,20\,0)" \
        "$tmp/damaged_ffv1.mkv"; then
    echo "FAIL: could not generate damaged_ffv1.mkv"
    rc=1
else
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/damaged_ffv1.mkv" --tol 3 --ramp 16,4 --concealed 14,28 \
            --log "at 0.542000 seconds" ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/damaged_ffv1.out" 2>&1; then
            grep -E '^(FAIL|  LOG)' "$tmp/damaged_ffv1.out" || echo "FAIL"
            echo "(damaged_ffv1.mkv, with $threads decoder threads)"
            rc=1
        fi
    done
fi
# Longer MOVs without a sync-sample table (480 frames, 160x120, GOP 12): MPEG-4 Part 2 (no B-frames), H.264 and MPEG-2
# (2 B-frames). Every sample is in the index as a keyframe: a backward request, whose seek lands on a P-frame, decodes
# from 2 s before, and further back if needed, not from the start of the file (issue #440). The MPEG-4 Part 2 decoder
# outputs that P-frame (decoded from a gray frame); the H.264 and MPEG-2 decoders output nothing until the next intra
# frame. Decoding every frame in reverse order must read at most 25 times the file (about 6 for MPEG-4, 4 for H.264 and
# 13 for MPEG-2, decoded from the intra frame before each request once it is known, issue #468; 49, 62 and 62 before,
# and 209, 226 and 266 before #440), and every frame must be that of the clean file, in every order, with 1 and 8
# decoder threads.
for long in "mpeg4 -c:v mpeg4 -threads 1 -g 12 -bf 0 -q:v 3" "libx264 -c:v libx264 -g 12 -bf 2 -x264-params scenecut=0 -pix_fmt yuv420p" \
    "mpeg2video -c:v mpeg2video -threads 1 -g 12 -bf 2 -q:v 3"; do
    read -r encoder args <<<"$long"
    echo "== MOV ($encoder, 480 frames, GOP 12, no sync-sample table): backward requests do not decode from the start =="
    if ! have_encoder "$encoder" || ! command -v perl >/dev/null 2>&1; then
        skip "no $encoder encoder in the ffmpeg CLI, or no perl"
        continue
    fi
    # shellcheck disable=SC2086
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=160x120:r=24 -frames:v 480 $args -movflags faststart "$tmp/clean_${encoder}_long.mov" ||
        ! perl -0777 -pe 's/stss/free/' "$tmp/clean_${encoder}_long.mov" > "$tmp/${encoder}_long_nostss.mov"; then
        echo "FAIL: could not generate ${encoder}_long_nostss.mov"
        rc=1
        continue
    fi
    size=$(wc -c < "$tmp/${encoder}_long_nostss.mov")
    # shellcheck disable=SC2086
    if ! FFMPEG_READ_TEST_THREADS=1 "$bin" "$tmp/${encoder}_long_nostss.mov" --frames 480 --max-reverse-bytes $((25 * size)) \
        ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/${encoder}_long_nostss.out" 2>&1; then
        grep -E '^ *(FAIL|REVERSE-BYTES|MISMATCH)' "$tmp/${encoder}_long_nostss.out" || echo "FAIL"
        echo "(${encoder}_long_nostss.mov: decoding in reverse order must not decode from the start of the file for each request)"
        rc=1
    fi
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/${encoder}_long_nostss.mov" --reference "$tmp/clean_${encoder}_long.mov" \
            --reference-frames "$(seq -s, 1 480)" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/${encoder}_long_nostss.err"; then
            grep '^FAIL' "$tmp/${encoder}_long_nostss.err" || echo "FAIL"
            echo "(${encoder}_long_nostss.mov, with $threads decoder threads)"
            rc=1
        fi
    done
done
# H.264 with a 5 s GOP (-g 120, 2 B-frames, 480 frames) in a MOV without a sync-sample table: the keyframe interval seen
# is one packet (every packet has the keyframe flag), so a backward request goes back 2, then 4, then 8 s
# (earlierRestartTs()) before it reaches a keyframe: none of the requests 470, 400, 399, 300, 250, 239 (in a newly opened
# file) may decode from the start of the file (--order-no-start-seek, issue #440), and every frame must be that of the
# clean file, in every order, with 1 and 8 decoder threads.
echo "== MOV (H.264, 480 frames, GOP 120, no sync-sample table): backward requests go back further, not to the start =="
if ! have_encoder libx264 || ! command -v perl >/dev/null 2>&1; then
    skip "no libx264 encoder in the ffmpeg CLI, or no perl"
elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=160x120:r=24 -frames:v 480 -c:v libx264 -g 120 -bf 2 \
    -x264-params scenecut=0 -pix_fmt yuv420p -movflags faststart "$tmp/clean_h264_g120.mov" ||
    ! perl -0777 -pe 's/stss/free/' "$tmp/clean_h264_g120.mov" > "$tmp/h264_g120_nostss.mov"; then
    echo "FAIL: could not generate h264_g120_nostss.mov"
    rc=1
else
    # Reverse order (issue #468): a request up to the last frame decoded after an intra frame decodes from that intra
    # frame (Stream::knownIntraRestartTs()), instead of a seek at the requested frame, which decodes up to the next IDR
    # picture before it retries: at most 150 times the file (about 74 with FFmpeg 9.0.2; 238 before).
    size=$(wc -c < "$tmp/h264_g120_nostss.mov")
    # shellcheck disable=SC2086
    if ! FFMPEG_READ_TEST_THREADS=1 "$bin" "$tmp/h264_g120_nostss.mov" --frames 480 --max-reverse-bytes $((150 * size)) \
        ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/h264_g120_reverse.out" 2>&1; then
        grep -E '^ *(FAIL|REVERSE-BYTES|MISMATCH)' "$tmp/h264_g120_reverse.out" || echo "FAIL"
        echo "(h264_g120_nostss.mov: reverse order must decode from the intra frame before each request)"
        rc=1
    fi
    # shellcheck disable=SC2086
    if ! FFMPEG_READ_TEST_THREADS=1 "$bin" "$tmp/h264_g120_nostss.mov" --frames 480 --order 470,400,399,300,250,239 \
        --order-no-start-seek ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/h264_g120_nostss.out" 2>&1; then
        grep -E '^ *(FAIL|ORDER|MISMATCH)' "$tmp/h264_g120_nostss.out" || echo "FAIL"
        echo "(h264_g120_nostss.mov: backward requests must not decode from the start of the file)"
        rc=1
    fi
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/h264_g120_nostss.mov" --reference "$tmp/clean_h264_g120.mov" \
            --reference-frames "$(seq -s, 1 480)" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/h264_g120_nostss.err"; then
            grep '^FAIL' "$tmp/h264_g120_nostss.err" || echo "FAIL"
            echo "(h264_g120_nostss.mov, with $threads decoder threads)"
            rc=1
        fi
    done
fi
# H.264 with x264's intra refresh (480 frames, a recovery point every 48 frames, a single IDR picture) in a MOV without a
# sync-sample table (issue #468): with a 4-bit frame_num, every recovery point has frame_num 0, and after a seek to one
# the H.264 decoder outputs wrong frames as recovered, up to the recovery of the next one (issue #475): the first request
# of a newly opened file at a recovery point gave another picture (8 reference errors). Such frames are not used
# (Stream::checkSeekFrame()), and a request is decoded from a recovery point two before it (Stream::recoveryRestartTs(),
# once the recovery points were read): every frame must be that of the clean file, in every order, with 1 and 8 decoder
# threads, and reverse order must read at most 200 times the file (about 124; 131 before, with the wrong frames, and 254
# when every request decoded from the first frame).
echo "== MOV (H.264, intra refresh, 480 frames, no sync-sample table): every frame after seeks =="
if ! have_encoder libx264 || ! command -v perl >/dev/null 2>&1; then
    skip "no libx264 encoder in the ffmpeg CLI, or no perl"
elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=160x120:r=24 -frames:v 480 -c:v libx264 -bf 0 -x264-params intra-refresh=1:keyint=48 \
    -pix_fmt yuv420p -movflags faststart "$tmp/clean_h264_ir.mov" ||
    ! perl -0777 -pe 's/stss/free/' "$tmp/clean_h264_ir.mov" > "$tmp/h264_ir_nostss.mov"; then
    echo "FAIL: could not generate h264_ir_nostss.mov"
    rc=1
else
    size=$(wc -c < "$tmp/h264_ir_nostss.mov")
    # shellcheck disable=SC2086
    if ! FFMPEG_READ_TEST_THREADS=1 "$bin" "$tmp/h264_ir_nostss.mov" --frames 480 --max-reverse-bytes $((200 * size)) \
        ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/h264_ir_nostss.out" 2>&1; then
        grep -E '^ *(FAIL|REVERSE-BYTES|MISMATCH)' "$tmp/h264_ir_nostss.out" || echo "FAIL"
        echo "(h264_ir_nostss.mov: reverse order)"
        rc=1
    fi
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/h264_ir_nostss.mov" --reference "$tmp/clean_h264_ir.mov" \
            --reference-frames "$(seq -s, 1 480)" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/h264_ir_nostss.err"; then
            grep '^FAIL' "$tmp/h264_ir_nostss.err" || echo "FAIL"
            echo "(h264_ir_nostss.mov, with $threads decoder threads)"
            rc=1
        fi
    done
fi
# HEVC (GOP 24, B-frames) in MOV without a sync-sample table, with its first packet (the first IDR picture) damaged
# (issue #441): the decoder restarts at the next packet, and outputs nothing until the next IDR picture (frame 25), whose
# frame comes after the next packets, which also have the keyframe flag. These must not restart the decoder before it
# comes: frames 1-24 must fail, and frames 25-48 must be those of the clean file (as the ffmpeg CLI decodes them), in
# every order, with 1 and 8 decoder threads.
echo "== MOV (HEVC, GOP 24, no sync-sample table, damaged first IDR picture) =="
if ! have_encoder libx265 || ! command -v perl >/dev/null 2>&1; then
    skip "no libx265 encoder in the ffmpeg CLI, or no perl"
elif ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -frames:v 48 -c:v libx265 \
    -x265-params keyint=24:min-keyint=24:scenecut=0:log-level=error -tag:v hvc1 -movflags faststart "$tmp/clean_hevc.mov" ||
    ! perl -0777 -pe 's/stss/free/' "$tmp/clean_hevc.mov" > "$tmp/hevc_nostss.mov" ||
    ! ffmpeg -y -loglevel error -i "$tmp/hevc_nostss.mov" -c copy -bsf:v "noise=amount='if(eq(n,0),1,0)'" "$tmp/damaged_hevc_nostss.mov"; then
    echo "FAIL: could not generate damaged_hevc_nostss.mov"
    rc=1
else
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/damaged_hevc_nostss.mov" --reference "$tmp/clean_hevc.mov" \
            --reference-frames "$(seq -s, 25 48)" --fail "$(seq -s, 1 24)" ${FFMPEG_READ_TEST_ARGS:-} 2>"$tmp/damaged_hevc_nostss.err"; then
            grep '^FAIL' "$tmp/damaged_hevc_nostss.err" || echo "FAIL"
            echo "(damaged_hevc_nostss.mov, with $threads decoder threads)"
            rc=1
        fi
    done
fi
check_ts_cc ramp_cc_error.ts "MPEG-TS (H.264 and MP2, a continuity counter error in frame 18, not a truncated file)"
check_damaged_av1 ramp_damaged_av1.mkv "MKV (AV1 with libdav1d, 24 fps, two damaged frames)" libsvtav1 -c:v libsvtav1 -g 8 -preset 8
# Longer damaged runs in ProRes: frames after a run of 100 damaged packets must decode (in any order), and a
# file damaged from some point on must not be read again for each frame.
check_damaged_long ramp_damaged_run100.mov "MOV (ProRes, 300 frames, packets 100-199 damaged)" "between(n,100,199)" 101 200 201,202,203,204,150 12
# The same run of 100 frames, with damaged slices that the decoder conceals (issue #434: each request in the run, in a
# random order, decoded the run again).
check_concealed_run ramp_concealed_run100.mov "MOV (ProRes, 300 frames, packets 100-199 with damaged slices)" 100 199 12
check_damaged_long ramp_damaged_from6.mov "MOV (ProRes, 300 frames, damaged from the 7th packet on)" "gte(n,6)" 7 300 7,8,100 12
# A damaged first keyframe in a long GOP: no frame can be decoded, and the file must be read about twice.
check_damaged_gop damaged_idr_long_gop.mp4 "MP4 (H.264, GOP 300, B-frames, damaged first keyframe)" 250 "if(eq(n,0),1,0)" 1 250 4 \
    -g 300 -bf 2 -movflags +faststart
# A long damaged run (packets 50-150) in a 100-frame GOP with B-frames: after too many damaged packets, the
# decoder still holds the good frames before the run (49 and 52, waiting for their B-frames), which must
# decode, in any order; the frames after the run fail until the next keyframe (frame 201).
check_damaged_gop damaged_run_long_gop.mkv "Matroska (H.264, GOP 100, B-frames, packets 50-150 damaged)" 300 "if(between(n,50,150),1,0)" 53 200 "" \
    -g 100 -bf 2 -x264-params scenecut=0:b-adapt=0
# After a damaged run of more than 64 packets, the frames of the run fail with 1 and with 8 decoder threads (with
# frame threads, the packets after the run were sent when the error of the 65th damaged packet came back).
check_damaged_long ramp_damaged_run65.mov "MOV (ProRes, 300 frames, packets 10-74 and 76 damaged)" "between(n,10,74)+eq(n,76)" 11 75 "" 12
fi

if part damaged-runs-mkv; then
# A damaged run in a long GOP of an H.264 Matroska clip: the frames of the intact GOPs must decode as in the
# clean file, in any order (the decoder restarts at the next keyframe).
check_damaged_mkv_run damaged_g100_50_99.mkv "Matroska (H.264, GOP 100, B-frames, packets 50-99 damaged)" 50 99 "1-48,101-300"
check_damaged_mkv_run damaged_g100_50_113.mkv "Matroska (H.264, GOP 100, B-frames, packets 50-113 damaged)" 50 113 "1-48,201-300"
check_damaged_mkv_run damaged_g100_80_119.mkv "Matroska (H.264, GOP 100, B-frames, packets 80-119 damaged)" 80 119 "1-78,201-300"
check_damaged_mkv_run damaged_g100_120_190.mkv "Matroska (H.264, GOP 100, B-frames, packets 120-190 damaged)" 120 190 "1-118,201-300"
fi

if part damaged-runs-other; then
# The damaged runs of the part damaged-runs-mkv without cues (written to a pipe), and in MP4 (the damage includes the
# IDR frame of packet 100).
check_damaged_mkv_run damaged_g100_pipe_50_113.mkv "Matroska without cues (H.264, GOP 100, B-frames, packets 50-113 damaged)" 50 113 "1-48,201-300" pipe
check_damaged_mkv_run damaged_g100_pipe_80_119.mkv "Matroska without cues (H.264, GOP 100, B-frames, packets 80-119 damaged)" 80 119 "1-78,201-300" pipe
check_damaged_mkv_run damaged_g100_80_119.mp4 "MP4 (H.264, GOP 100, B-frames, packets 80-119 damaged)" 80 119 "1-78,201-300" mp4
# Only the flags byte of the block headers of the packets 80-119: blocks are lost or merged (lacing), and frame 101 (an
# IDR frame, followed by the next keyframe) must decode.
check_damaged_mkv_run damaged_g100_flags_80_119.mkv "Matroska (H.264, GOP 100, B-frames, block flags of packets 80-119 damaged)" 80 119 "1-80,101-101,201-300" mkv flags
fi

if part misc; then
# A GOP of 5 with B-frames and every keyframe from packet 20 damaged: after the damage, the decoder outputs frames whose
# PTS is from before the damage, but whose best_effort_timestamp is the DTS of a later packet; frames 1-18 must decode
# as in the clean file, in any order.
check_damaged_ref damaged_g5_keys.mkv "Matroska (H.264, GOP 5, B-frames, every keyframe from packet 20 damaged)" libx264 400 \
    "if(eq(mod(n,5),0)*gte(n,20),1,0)" "1-18" -g 5 -bf 2 -x264-params scenecut=0
# AVI with MPEG-4 B-frames (the reference frames have no PTS) and packets 60-62 damaged: the frames before the damage
# and after the next keyframe must decode as in the clean file, in any order.
check_damaged_ref damaged_bframes.avi "AVI (MPEG-4, GOP 24, B-frames, packets 60-62 damaged)" mpeg4 200 \
    "if(between(n,60,62),1,0)" "1-59,73-200" -bf 2 -g 24 -q:v 3
# Clean clips decoded with frame threads (issue #159): VP9 with alt-ref frames (superframes), 8 and 10 bits, and without
# alt-ref frames; AV1. WebM only: Matroska is the same demuxer ("matroska,webm"), and the bug was in the decode loop.
check_frame_threads vp9_altref.webm "WebM (VP9, GOP 12, alt-ref frames): frame threads" libvpx-vp9 yuv420p -b:v 300k -auto-alt-ref 1
check_frame_threads vp9_altref10.webm "WebM (VP9 10 bits, GOP 12, alt-ref frames): frame threads" libvpx-vp9 yuv420p10le -b:v 300k -auto-alt-ref 1
check_frame_threads vp9_noaltref.webm "WebM (VP9, GOP 12, no alt-ref frames): frame threads" libvpx-vp9 yuv420p -b:v 300k -auto-alt-ref 0
check_frame_threads av1.mkv "Matroska (AV1, libaom, GOP 12): decoder threads" libaom-av1 yuv420p -b:v 300k -cpu-used 8
# All-intra H.264 (every packet is an IDR frame) with every other packet from packet 20 damaged: decoded as an
# intra-only stream once damage is found (not from the start of the file for each frame), bounded in bytes.
check_damaged_gop damaged_intra_h264.mkv "Matroska (all-intra H.264, every other packet from packet 20 damaged)" 120 \
    "if(eq(mod(n,2),0)*gte(n,20),1,0)" 1 0 6 -preset ultrafast -g 1
# A good frame (181) between two damaged runs must not join a damaged range, whatever the order (with frame
# threads, the error of a packet comes with a later one; #158).
check_damaged_long ramp_damaged_good181.mov "MOV (ProRes, 300 frames, packets 100-179 and 181-183 damaged)" \
    "between(n,100,179)+between(n,181,183)" 101 180 "" 12 101,184,181,182
# Intra-only codecs found from the codec descriptor (AV_CODEC_PROP_INTRA_ONLY), with packets 10-12 and 30 damaged: the
# other frames must decode as in the clean file, in any order.
for intra in "v210 mov -pix_fmt yuv422p10le" "rawvideo avi" "huffyuv avi -pix_fmt yuv422p" "jpeg2000 mkv" "jpegls avi -pix_fmt rgb24" \
    "hap mov -pix_fmt rgba"; do
    read -r codec container args <<<"$intra"
    # shellcheck disable=SC2086
    check_damaged_ref "damaged_$codec.$container" "Intra-only $codec in $container (packets 10-12 and 30 damaged)" "$codec" 48 \
        "if(between(n,10,12)+eq(n,30),1,0)" "1-10,14-30,32-48" ${args:-}
done
# The same damaged JPEG 2000 clip (issue #435): its packet 11 is accepted by the decoder after "unsupported marker",
# without decode_error_flags or AV_FRAME_FLAG_CORRUPT, and its undecoded area kept what the recycled buffer held, so the
# image depended on the threads. The buffers of intra-only codecs are filled with black before decoding
# (FFmpegFile.cpp, BlackFilledBuffer()): the sequential frames must be the same images with 1 and 8 decoder threads
# (their means, printed by --verbose; frames 12 and 13 had a mean of 122.148 with 1 thread and 122.720 with 8, and are
# now black).
echo "== Intra-only jpeg2000 in mkv (packets 10-12 and 30 damaged): the same images with 1 and 8 decoder threads (#435) =="
if ! have_encoder jpeg2000; then
    skip "no jpeg2000 encoder in the ffmpeg CLI"
elif [ ! -s "$tmp/damaged_jpeg2000.mkv" ]; then
    echo "FAIL: no damaged_jpeg2000.mkv (made above)"
    rc=1
else
    jpeg2000_ok=1
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/damaged_jpeg2000.mkv" --frames 48 --verbose ${FFMPEG_READ_TEST_ARGS:-} \
            > "$tmp/jpeg2000_$threads.out" 2>/dev/null; then
            echo "FAIL: ffmpeg_read_test failed with $threads decoder threads"
            jpeg2000_ok=0
        fi
        grep -oE 'frame [0-9]+ sig=[0-9.]+' "$tmp/jpeg2000_$threads.out" > "$tmp/jpeg2000_sigs_$threads.txt" || true
    done
    if [ "$jpeg2000_ok" = 0 ]; then
        rc=1
    elif [ "$(wc -l < "$tmp/jpeg2000_sigs_1.txt")" -ne 48 ] || ! cmp -s "$tmp/jpeg2000_sigs_1.txt" "$tmp/jpeg2000_sigs_8.txt"; then
        echo "FAIL: not 48 frame signatures, or the frames differ between 1 and 8 decoder threads:"
        diff "$tmp/jpeg2000_sigs_1.txt" "$tmp/jpeg2000_sigs_8.txt" | head -8 || true
        rc=1
    else
        echo "PASS"
    fi
fi
# Truncated intra-only files: the missing frames fail, sequentially and after a seek.
# (ENCODER LABEL RAMP_PIX_FMT ENCODER_ARGS...)
for intra in "prores_ks ProRes yuv420p" "mjpeg MJPEG yuvj420p -q:v 2 -pix_fmt yuvj420p" "v210 v210 yuv420p -pix_fmt yuv422p10le"; do
    read -r encoder label pixfmt encargs <<<"$intra"
    # shellcheck disable=SC2086
    RAMP_PIX_FMT=$pixfmt check_truncated_intra "ramp_truncated_${encoder%_ks}.mov" "MOV ($label, faststart, truncated in frame 16)" 16 \
        "$encoder" 0 -c:v "$encoder" $encargs -movflags +faststart
done
check_truncated_intra ramp_truncated_h264.mp4 "MP4 (H.264 with B-frames, faststart, truncated in the 16th packet)" 14 libx264 0 \
    -c:v libx264 -g 8 -bf 2 -x264-params b-adapt=0:scenecut=0 -pix_fmt yuv420p -movflags +faststart
RAMP_PIX_FMT=yuvj420p check_truncated_intra ramp_truncated_mjpeg.mkv "Matroska (MJPEG, truncated in frame 16)" 16 mjpeg 0 -c:v mjpeg -q:v 2 -pix_fmt yuvj420p
# (I0 P3 B1 B2 P6 B4 B5 P7, I8 P11 B9 B10 P14 B12 B13, then P15, cut: frames 1-15 have their packets)
check_truncated_intra ramp_truncated_h264.mkv "Matroska (H.264 with B-frames, truncated in the 16th packet)" 16 libx264 0 \
    -c:v libx264 -g 8 -bf 2 -x264-params b-adapt=0:scenecut=0 -pix_fmt yuv420p
# With an AAC track interleaved: the audio packets before the cut end before the video packets (at 555 ms), and
# frames 1-15 still have their packets.
check_truncated_intra ramp_truncated_h264_aac.mkv "Matroska (H.264 with B-frames and AAC, truncated in the 16th video packet)" 16 libx264 1.9 \
    -c:v libx264 -g 8 -bf 2 -x264-params b-adapt=0:scenecut=0 -pix_fmt yuv420p -c:a aac

# Finding the end of the movie must not read the whole file: a 60 s Matroska with a start time (with
# cues), and FLV files truncated by 7, 377 and 12345 bytes (their last tag is not valid: the duration is
# used, and the tags are not walked back to the start of the file). The end is read through the index (issue #342):
# a 3.5 MB Matroska with a start time, whose cues the demuxer reads at the first seek (802 kB read at open measured;
# 3.7 MB when the index was looked at before that seek), and a 60 s MP4 and AVI, whose index has every sample (113 kB
# and 144 kB measured on master, 0.2 MB with the last-sample check of AVI).
if have_encoder libx264; then
    if ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -t 60 -c:v libx264 -preset ultrafast -g 48 -output_ts_offset 10 "$tmp/long_offset.mkv" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -t 60 -c:v libx264 -preset ultrafast -g 48 -bf 2 "$tmp/long.flv" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=640x360:r=24 -t 20 -c:v libx264 -preset ultrafast -crf 26 -g 48 -bf 2 \
            -output_ts_offset 10 "$tmp/mid_offset.mkv" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -t 60 -c:v libx264 -preset ultrafast -g 48 -bf 2 "$tmp/long.mp4" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=24 -t 60 -c:v mpeg4 -q:v 3 -g 48 "$tmp/long.avi"; then
        check_open long_offset.mkv "Matroska (H.264, 24 fps, 60 s, start time 10 s): bytes read at open" 1440 2000000
        check_open mid_offset.mkv "Matroska (H.264 with B-frames, 24 fps, 20 s, 3.5 MB, start time 10 s): bytes read at open" 480 1200000
        check_open long.mp4 "MP4 (H.264 with B-frames, 24 fps, 60 s): bytes read at open" 1440 400000
        check_open long.avi "AVI (MPEG-4, 24 fps, 60 s): bytes read at open" 1440 400000
        check_open long.flv "FLV (H.264 with B-frames, 24 fps, 60 s): bytes read at open, index after the open" 1440 2000000 --max-indexed-frame 720
        size=$(wc -c < "$tmp/long.flv")
        for cut in 7 377 12345; do
            head -c $((size - cut)) "$tmp/long.flv" > "$tmp/long_cut$cut.flv"
            # (the last tag is not valid: the duration is used, counted from the start of the video, as before,
            # which includes the B-frame delay)
            check_open "long_cut$cut.flv" "FLV (H.264 with B-frames, 24 fps, 60 s, truncated by $cut bytes): frame count and bytes read at open" 1442 2000000
        done
    else
        echo "FAIL: could not generate the 60 s clips"
        rc=1
    fi
else
    echo "== Matroska, FLV, MP4 and AVI (H.264, 24 fps, 60 s), and a 3.5 MB Matroska with a start time: bytes read at open =="
    skip "no libx264 encoder in the ffmpeg CLI"
fi
# A high bit rate FLV (about 400 kB per frame, more than in the first windows read at the end) without the
# duration metadata, with and without a start time: the end must still be read from the last packets.
if have_encoder libx264 && have_encoder aac; then
    for offset in 0 10; do
        if ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=640x360:r=25:d=1.2 -f lavfi -i sine=d=1.2 -vf noise=alls=40:allf=t \
            -c:v libx264 -preset ultrafast -bf 3 -qp 0 -g 250 -pix_fmt yuv420p -c:a aac -flvflags no_duration_filesize \
            -output_ts_offset "$offset" "$tmp/high_bitrate_$offset.flv"; then
            check_open "high_bitrate_$offset.flv" "FLV (H.264 with B-frames, 400 kB per frame, no duration metadata, start time $offset s)" 30 40000000
        else
            echo "FAIL: could not generate high_bitrate_$offset.flv"
            rc=1
        fi
    done
else
    echo "== FLV (H.264 with B-frames, 400 kB per frame, no duration metadata) =="
    skip "no libx264 or aac encoder in the ffmpeg CLI"
fi
# Matroska with a single keyframe, and Matroska without cues (written to a pipe), 160x120 noise (about 9 MB):
# opening must not read the file (the Matroska demuxer parses the clusters to seek without cues,
# libavformat/matroskadec.c:4518-4527 in FFmpeg 9.0.2), and decoding frame 3 after the open reads it at most once
# and a half.
if have_encoder libx264; then
    for kind in onekey pipe; do
        if [ "$kind" = onekey ]; then
            ffmpeg -y -loglevel error -f lavfi -i "nullsrc=s=160x120:r=25,geq=random(1)*255:128:128" -t 20 -c:v libx264 -preset ultrafast \
                -crf 10 -g 100000 -x264-params keyint=infinite:scenecut=0 -pix_fmt yuv420p "$tmp/noise_$kind.mkv"
        else
            ffmpeg -y -loglevel error -f lavfi -i "nullsrc=s=160x120:r=25,geq=random(1)*255:128:128" -t 20 -c:v libx264 -preset ultrafast \
                -crf 10 -g 250 -pix_fmt yuv420p -f matroska pipe:1 > "$tmp/noise_$kind.mkv"
        fi
        size=$(wc -c < "$tmp/noise_$kind.mkv")
        check_open "noise_$kind.mkv" "Matroska ($kind, 20 s of noise, $size bytes): bytes read at open, and decoding frame 3" 500 1000000 \
            --seek-bytes 3,$((size * 3 / 2))
        rm -f "$tmp/noise_$kind.mkv"
    done
else
    echo "== Matroska (one keyframe, and without cues): bytes read at open, and decoding frame 3 =="
    skip "no libx264 encoder in the ffmpeg CLI"
fi
# The same Matroska without cues, written to a pipe with -t and a start time (issue #570): the muxer writes the duration
# as a length (from -t), not as the end of the timeline, and no index reaches the end of the file: the end is read from
# its last clusters (FFmpegFile::walkMatroskaEnd()), before the seek that would load the cues, which parses the clusters
# up to the second keyframe without them. It counted 375 frames for 500 with a start time of 5 s, and 250 with 10 s;
# also with an AAC track. The open must read at most 1/4 of the file (about 5 %, and about half before). With its
# duration rewritten to 200 s (an 8-byte float, EBML ID 0x4489, in milliseconds), the end read from the last clusters
# (30 s) is far from both meanings of the duration (the end, 200 s, or a length from the start, 210 s), and is not used:
# the duration is the end, 4750 frames after the start (a check of the walk, e.g. against a TrackTimestampScale that is
# not 1); that open seeks to load the cues, and may read up to 3/4 of the file.
# pipe_mkv NAME OFFSET [FFMPEG_ARGS...]: 20 s of 160x120 noise at 25 fps, with the start time OFFSET, written to a pipe
pipe_mkv() {
    local name="$1" offset="$2"
    shift 2
    ffmpeg -y -loglevel error -f lavfi -i "nullsrc=s=160x120:r=25,geq=random(1)*255:128:128" "$@" -t 20 -c:v libx264 -preset ultrafast \
        -crf 10 -g 250 -pix_fmt yuv420p -output_ts_offset "$offset" -f matroska pipe:1 > "$tmp/$name"
}
for offset in 5 10 audio far; do
    start="$offset s"
    tsoffset="$offset"
    args=()
    case "$offset" in
    audio) start="10 s, AAC audio"; tsoffset=10; args=(-f lavfi -i sine -c:a aac) ;;
    far) start="10 s, duration rewritten to 200 s"; tsoffset=10 ;;
    esac
    desc="Matroska written to a pipe with -t (start time $start, #570)"
    if ! have_encoder libx264 || { [ "$offset" = audio ] && ! have_encoder aac; }; then
        echo "== $desc =="
        skip "no libx264 or aac encoder in the ffmpeg CLI"
        continue
    fi
    if [ "$offset" = far ] && ! command -v perl >/dev/null 2>&1; then
        echo "== $desc =="
        skip "no perl"
        continue
    fi
    name="noise_pipe_$offset.mkv"
    expected=500
    if ! pipe_mkv "$name" "$tsoffset" ${args[@]+"${args[@]}"}; then
        echo "== $desc =="
        echo "FAIL: could not generate $name"
        rc=1
        continue
    fi
    if [ "$offset" = far ]; then
        expected=4750
        if ! perl -e '
            local $/; open(my $f, "<:raw", $ARGV[0]) or die; my $d = <$f>; close($f);
            my $i = index($d, "\x44\x89\x88"); die "no 8-byte duration\n" if $i < 0;
            substr($d, $i + 3, 8) = pack("d>", 200000);
            open(my $o, ">:raw", $ARGV[0]) or die; print $o $d; close($o);' "$tmp/$name"; then
            echo "== $desc =="
            echo "FAIL: could not rewrite the duration of $name"
            rc=1
            continue
        fi
    fi
    size=$(wc -c < "$tmp/$name")
    maxbytes=$((size / 4))
    [ "$offset" = far ] && maxbytes=$((size * 3 / 4))
    check_open "$name" "$desc" "$expected" "$maxbytes"
    rm -f "$tmp/$name"
done
# A Matroska with a start time whose Cues (99 kB: 4800 cue points, 20 min with a keyframe every 6 frames) do not fit in
# the last 64 kB that the reader looks at for them: its SeekHead lists them (FFmpegFile.cpp, MatroskaSeekHeadListsCues()),
# so the last clusters are not walked, and the open must read at most 400 kB (198 kB measured, as on master).
echo "== Matroska (H.264, 20 min, start time 10 s, 99 kB of cues): bytes read at open (#570) =="
if ! have_encoder libx264; then
    skip "no libx264 encoder in the ffmpeg CLI"
elif ! ffmpeg -y -loglevel error -f lavfi -i color=c=gray:s=64x64:r=24 -t 1200 -c:v libx264 -preset ultrafast -g 6 -output_ts_offset 10 "$tmp/big_cues.mkv"; then
    echo "FAIL: could not generate big_cues.mkv"
    rc=1
else
    # shellcheck disable=SC2086
    "$bin" "$tmp/big_cues.mkv" --frames 28800 --max-open-bytes 400000 --open-only ${FFMPEG_READ_TEST_ARGS:-} || rc=1
    rm -f "$tmp/big_cues.mkv"
fi
# MPEG-TS/PS, whose end is read from the last packets: two programs in a TS (the second starting at 100 s:
# only the program of the video stream counts), an MPEG-PS whose last reference frame has no PTS (it is
# displayed after the B-frames that follow it), VOBs with B-frames, with and without audio (the last
# reference frame has no PTS, and no B-frame follows it). The expected count is the number of video packets.
check_packets() {
    local name="$1" desc="$2" threads
    shift 2
    echo "== $desc =="
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    local packets
    # (sed -n 1p, not head -n 1: with pipefail, ffprobe killed by SIGPIPE after head exits would fail the script)
    packets=$(ffprobe -v error -count_packets -select_streams v:0 -show_entries stream=nb_read_packets -of csv=p=0 "$tmp/$name" | sed -n 1p | tr -d ',')
    for threads in 1 8; do
        # shellcheck disable=SC2086
        FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/$name" --frames "$packets" --open-only "$@" ${FFMPEG_READ_TEST_ARGS:-} || rc=1
    done
}
# An MPEG-PS cut at several offsets (in the middle of a GOP, or on an I-frame followed by the leading B-frames
# of an open GOP): the frames are counted from the start time of the stream (its first PTS) to the last frame
# displayed. The leading B-frames of an open GOP have a PTS before it, and are not counted; after a cut in the
# middle of a GOP, the frames after the start time that cannot be decoded (their reference frames are cut)
# are counted, and fail. The expected count is from the frames decoded by ffprobe (25 fps): from the start
# time to the last decoded frame with a timestamp, plus the frames decoded after it without a timestamp (the
# last reference frame). The count must not depend on the decoder threads.
check_ps_cuts() {
    local name="$1" desc="$2" offset threads start expected
    shift 2
    if ! command -v ffprobe >/dev/null 2>&1; then
        echo "== $desc =="
        skip "no ffprobe CLI"
        return
    fi
    for offset in "$@"; do
        echo "== $desc (cut at byte $offset) =="
        tail -c +"$offset" "$tmp/$name" > "$tmp/cut_$offset.mpg"
        start=$(ffprobe -v error -select_streams v:0 -show_entries stream=start_time -of csv=p=0 "$tmp/cut_$offset.mpg" | sed -n 1p | tr -d ',\r')
        expected=$(ffprobe -v error -select_streams v:0 -show_entries frame=best_effort_timestamp_time -of csv=p=0 "$tmp/cut_$offset.mpg" 2>/dev/null | tr -d ',\r' |
            awk -v s="$start" 'BEGIN { m = -1; na = 0 } $1 == "N/A" { if (m >= 0) na++ } $1 != "N/A" { if ($1 + 0 > m) { m = $1 + 0; na = 0 } } END { printf "%d\n", int((m - s) * 25 + 1.5) + na }')
        for threads in 1 8; do
            # shellcheck disable=SC2086
            FFMPEG_READ_TEST_THREADS=$threads "$bin" "$tmp/cut_$offset.mpg" --frames "$expected" --open-only ${FFMPEG_READ_TEST_ARGS:-} || rc=1
        done
    done
}
if have_encoder mpeg2video && have_encoder mp2 && have_encoder ac3; then
    if ffmpeg -y -loglevel error -f lavfi -i testsrc=d=4 -itsoffset 100 -f lavfi -i testsrc2=d=4 -map 0:v -map 1:v \
        -c:v mpeg2video -program st=0 -program st=1 "$tmp/two_programs.ts" &&
        ffmpeg -y -loglevel error -f lavfi -i "$(ramp 24)" -frames:v "$NFRAMES" -c:v mpeg2video -bf 2 -g 8 -q:v 2 -f mpeg "$tmp/ramp_ps.mpg" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=25 -f lavfi -i sine -t 10 -c:v mpeg2video -bf 2 -g 12 -c:a mp2 -f vob "$tmp/b_frames.vob" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=25 -t 8 -c:v mpeg2video -bf 2 -g 12 -f vob "$tmp/vob_no_audio.vob" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=25 -f lavfi -i sine -t 8 -c:v mpeg2video -bf 2 -g 12 -c:a ac3 -f vob "$tmp/vob_ac3.vob" &&
        ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=640x360:r=25 -f lavfi -i sine -t 10 -c:v mpeg2video -b:v 4M -bf 2 -g 15 -c:a mp2 -f mpeg "$tmp/full_ps.mpg"; then
        check_packets two_programs.ts "MPEG-TS (two programs, the second one starting at 100 s)"
        check_packets ramp_ps.mpg "MPEG-PS (MPEG-2 with B-frames, the last reference frame has no PTS)"
        check_packets b_frames.vob "VOB (MPEG-2 with B-frames, MP2 audio)"
        check_packets vob_no_audio.vob "VOB (MPEG-2 with B-frames, no audio, the last reference frame has no PTS)"
        check_packets vob_ac3.vob "VOB (MPEG-2 with B-frames, AC3 audio, the last reference frame has no PTS)"
        check_ps_cuts full_ps.mpg "MPEG-PS cut" 300000 777777 1000001 1234568 1269589 1500000 2222223 2600000 3000000 4000000
    else
        echo "FAIL: could not generate the MPEG-TS/PS clips"
        rc=1
    fi
else
    echo "== MPEG-TS, MPEG-PS and VOB (MPEG-2 with B-frames): frame count =="
    skip "no mpeg2video, mp2 or ac3 encoder in the ffmpeg CLI"
fi
# An MPEG-TS whose end probe fails: 1 s of video and 8 s of 8-channel 32-bit SMPTE 302M audio (11 MB), so the
# last 4 MB have no video packet. The end is FFmpeg's estimate, and the last frame is held until the end of the
# audio (192 frames; #215, #331).
echo "== MPEG-TS (MPEG-2 with B-frames, 8 s of SMPTE 302M audio after 1 s of video) =="
if have_encoder mpeg2video && have_encoder s302m; then
    if ffmpeg -y -loglevel error -f lavfi -i color=c=gray:s=128x128:r=24:d=1 -f lavfi -i anoisesrc=r=48000:d=8:a=0.5 \
        -map 0:v -map 1:a -c:v mpeg2video -bf 2 -c:a s302m -strict -2 -ac 8 -sample_fmt s32 "$tmp/s302m_long.ts"; then
        # shellcheck disable=SC2086
        "$bin" "$tmp/s302m_long.ts" --frames 192 --open-only ${FFMPEG_READ_TEST_ARGS:-} || rc=1
    else
        echo "FAIL: could not generate s302m_long.ts"
        rc=1
    fi
else
    skip "no mpeg2video or s302m encoder in the ffmpeg CLI"
fi
# A stream copy from a non-keyframe: fewer samples than frame times.
# Its first packet, before the edit list starts, has AV_PKT_FLAG_DISCARD (an edit-list pre-roll), and libavcodec drops its
# frame: a seek to a frame of the first GOP, which lands there, is a restart point, and no request decodes from the start
# of the file (the frame of the first packet after a seek is not checked when it is dropped).
CHECK_HARNESS_ARGS="--order 40,3,20,2,30,5 --order-no-start-seek" \
    check_ss_copy ramp_ss_copy.mov "MOV (stream copy from 0.6 s, edit list; seeks into the first GOP)" 43 0.6
check_ss_copy ramp_ss_copy.mp4 "MP4 (stream copy from 1.3 s, no edit list)" 53 1.3 -use_editlist 0
# VFR MP4 with a one-frame gap, in the middle and before the last frame: the last frame must be counted.
check_vfr ramp_one_gap.mp4 "VFR MP4 (H.264, 24 fps, a one-frame gap)" 41 20 2 1 0 42
check_vfr ramp_end_one_gap.mp4 "VFR MP4 (H.264, 24 fps, a one-frame gap before the last frame)" 41 39 2 1 0 42

# Y'CbCr matrix and range of the conversion to RGB (#210): clips of a constant Y'CbCr color (written as raw yuv444p
# bytes, encoded losslessly, and checked to decode to the same bytes), tagged with each matrix and range, or
# untagged. The expected RGB is computed here from the definition of the matrix (ITU-T H.273: Kr and Kb) and of the
# range (video: Y' = (Y - 16) / 219, Pb = (Cb - 128) / 224, full: Y' = Y / 255, Pb = (Cb - 128) / 255, scaled by
# 2^(bits - 8)), not with FFmpeg. Auto uses the tags of the file (AVFrame.colorspace and color_range), else Rec. 601
# below 720 lines, Rec. 709 from 720 lines, and video range; --matrix and --range override them.
expected_rgb() {
    # expected_rgb Y CB CR BITS MATRIX RANGE: R,G,B on a 0-255 scale; MATRIX is 601, 709, 2020, fcc or 240m;
    # RANGE is tv or pc
    awk -v y="$1" -v cb="$2" -v cr="$3" -v bits="$4" -v m="$5" -v r="$6" 'BEGIN {
        if (m == "601") { kr = 0.299; kb = 0.114 } else if (m == "709") { kr = 0.2126; kb = 0.0722 }
        else if (m == "2020") { kr = 0.2627; kb = 0.0593 } else if (m == "fcc") { kr = 0.30; kb = 0.11 }
        else if (m == "240m") { kr = 0.212; kb = 0.087 } else { exit 1 }
        s = 2 ^ (bits - 8)
        if (r == "tv") { yp = (y - 16 * s) / (219 * s); pb = (cb - 128 * s) / (224 * s); pr = (cr - 128 * s) / (224 * s) }
        else { yp = y / (255 * s); pb = (cb - 128 * s) / (255 * s); pr = (cr - 128 * s) / (255 * s) }
        R = yp + 2 * (1 - kr) * pr; B = yp + 2 * (1 - kb) * pb; G = (yp - kr * R - kb * B) / (1 - kr - kb)
        printf "%.2f,%.2f,%.2f\n", 255 * R, 255 * G, 255 * B
    }'
}
constant_yuv() {
    # constant_yuv W H N BITS Y CB CR: N frames of raw yuv444p (or yuv444p10le) of a constant color on stdout
    perl -e 'my ($w, $h, $n, $bits, @v) = @ARGV; my $np = $w * $h;
        my $f = join("", map { $bits > 8 ? pack("v", $_) x $np : chr($_) x $np } @v); print $f for 1 .. $n' "$@"
}
check_color() {
    # check_color NAME DESC CODEC W H BITS Y CB CR MATRIX RANGE [TAGS -- READER_ARGS]
    # TAGS are the ffmpeg -colorspace/-color_range/-color_primaries/-color_trc options of the clip (also given to the
    # rawvideo input, so that ffmpeg does not convert the samples); MATRIX and RANGE are the expected conversion.
    local name="$1" desc="$2" codec="$3" w="$4" h="$5" bits="$6" y="$7" cb="$8" cr="$9" matrix="${10}" range="${11}"
    shift 11
    echo "== $desc =="
    local tags=() readerargs=()
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do
        tags+=("$1")
        shift
    done
    if [ $# -gt 0 ]; then
        shift
        readerargs=("$@")
    fi
    local pixfmt=yuv444p encargs=()
    if [ "$bits" -gt 8 ]; then
        pixfmt=yuv444p10le
    fi
    case "$codec" in
    libx264) encargs=(-c:v libx264 -qp 0 -preset ultrafast) ;;
    ffv1) encargs=(-c:v ffv1) ;;
    *) encargs=(-c:v "$codec") ;;
    esac
    if ! have_encoder "$codec"; then
        skip "no $codec encoder in the ffmpeg CLI"
        return
    fi
    constant_yuv "$w" "$h" 3 "$bits" "$y" "$cb" "$cr" >"$tmp/$name.yuv"
    if ! ffmpeg -y -loglevel error -f rawvideo -pix_fmt "$pixfmt" -s "${w}x$h" -r 24 ${tags[@]+"${tags[@]}"} -i "$tmp/$name.yuv" \
        "${encargs[@]}" -pix_fmt "$pixfmt" ${tags[@]+"${tags[@]}"} "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    # the clip must hold the constant color exactly (lossless, and not converted by ffmpeg). The samples are written
    # in the decoder's own pixel format, without -pix_fmt: for a full-range clip, FFmpeg's H.264 decoder gives
    # yuvj444p (libavcodec/h264_slice.c:878-884 at n9.0.2), which has the layout of yuv444p, and a -pix_fmt would
    # insert a scale filter.
    if ! ffmpeg -loglevel error -i "$tmp/$name" -f rawvideo - | cmp -s - "$tmp/$name.yuv"; then
        echo "FAIL: $name does not decode to the Y'CbCr samples it was encoded from"
        rc=1
        return
    fi
    ffprobe -v error -select_streams v:0 -show_entries stream=pix_fmt,color_space,color_range,color_primaries,color_transfer -of compact=p=0 "$tmp/$name" || true
    local rgb
    rgb="$(expected_rgb "$y" "$cb" "$cr" "$bits" "$matrix" "$range")"
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --open-only --rgb "$rgb" ${readerargs[@]+"${readerargs[@]}"} ${FFMPEG_READ_TEST_ARGS:-} || rc=1
    rm -f "$tmp/$name.yuv"
}
# A saturated orange: the matrices give R values 6 to 14 levels apart (8 bits), and the ranges differ everywhere.
CY=120 CB=80 CR=200
check_color color_untagged_sd.mp4 "Y'CbCr matrix: untagged SD H.264 (Auto: Rec. 601, video range)" libx264 64 48 8 $CY $CB $CR 601 tv
check_color color_untagged_hd.mp4 "Y'CbCr matrix: untagged 720p H.264 (Auto: Rec. 709, video range)" libx264 1280 720 8 $CY $CB $CR 709 tv
check_color color_bt709_tv.mp4 "Y'CbCr matrix: SD H.264 tagged bt709, video range" libx264 64 48 8 $CY $CB $CR 709 tv \
    -colorspace bt709 -color_range tv -color_primaries bt709 -color_trc bt709
check_color color_bt709_pc.mp4 "Y'CbCr matrix: SD H.264 tagged bt709, full range" libx264 64 48 8 $CY $CB $CR 709 pc \
    -colorspace bt709 -color_range pc -color_primaries bt709 -color_trc bt709
check_color color_bt470bg_tv.mp4 "Y'CbCr matrix: 720p H.264 tagged bt470bg, video range" libx264 1280 720 8 $CY $CB $CR 601 tv \
    -colorspace bt470bg -color_range tv -color_primaries bt470bg -color_trc gamma28
check_color color_smpte170m_pc.mp4 "Y'CbCr matrix: 720p H.264 tagged smpte170m, full range" libx264 1280 720 8 $CY $CB $CR 601 pc \
    -colorspace smpte170m -color_range pc -color_primaries smpte170m -color_trc smpte170m
check_color color_bt2020nc_tv.mp4 "Y'CbCr matrix: SD H.264 tagged bt2020nc, video range" libx264 64 48 8 $CY $CB $CR 2020 tv \
    -colorspace bt2020nc -color_range tv -color_primaries bt2020 -color_trc bt2020-10
check_color color_bt2020nc_pc.mp4 "Y'CbCr matrix: SD H.264 tagged bt2020nc, full range" libx264 64 48 8 $CY $CB $CR 2020 pc \
    -colorspace bt2020nc -color_range pc -color_primaries bt2020 -color_trc bt2020-10
check_color color_fcc_tv.mp4 "Y'CbCr matrix: SD H.264 tagged fcc, video range" libx264 64 48 8 $CY $CB $CR fcc tv \
    -colorspace fcc -color_range tv
check_color color_smpte240m_tv.mp4 "Y'CbCr matrix: SD H.264 tagged smpte240m, video range" libx264 64 48 8 $CY $CB $CR 240m tv \
    -colorspace smpte240m -color_range tv
# The tags of the container only (FFV1 has none in its bitstream): Matroska Colour element, 10 bits.
check_color color_bt2020nc_10bit.mkv "Y'CbCr matrix: SD FFV1 10-bit in Matroska tagged bt2020nc, video range" ffv1 64 48 10 \
    $((CY * 4)) $((CB * 4)) $((CR * 4)) 2020 tv -colorspace bt2020nc -color_range tv -color_primaries bt2020 -color_trc smpte2084
check_color color_bt709_pc_10bit.mkv "Y'CbCr matrix: SD FFV1 10-bit in Matroska tagged bt709, full range" ffv1 64 48 10 \
    $((CY * 4)) $((CB * 4)) $((CR * 4)) 709 pc -colorspace bt709 -color_range pc
# The params override the tags.
check_color color_override_untagged.mp4 "Y'CbCr matrix: untagged SD H.264 read as Rec. 2020, full range (params)" libx264 64 48 8 $CY $CB $CR 2020 pc \
    -- --matrix 3 --range 2
check_color color_override_bt2020.mp4 "Y'CbCr matrix: SD H.264 tagged bt2020nc, full range, read as Rec. 709, video range (params)" libx264 64 48 8 $CY $CB $CR 709 tv \
    -colorspace bt2020nc -color_range pc -- --matrix 2 --range 1
check_color color_override_601.mp4 "Y'CbCr matrix: 720p H.264 tagged bt709, read as Rec. 601 (param), Auto range" libx264 1280 720 8 $CY $CB $CR 601 tv \
    -colorspace bt709 -color_range tv -- --matrix 1
fi

if part paff; then
# Field-coded H.264 (PAFF: each frame coded as two field pictures, one packet each), which no encoder of the ffmpeg CLI
# writes: paff_ramp.h264 (I and P fields), paff_ramp_b.h264 (I, P and B fields) and paff_iref.h264, which
# make_paff_ramp.sh makes with the H.264 reference encoder (JM) in IO_TEST_PAFF_DIR (ctest: paff-assets in the tests
# build directory; see tests/README.md, "Field-coded H.264 test files"). The checks hold on any build of JM: they
# compare the reader with the frames that the ffmpeg CLI decodes, and count frames, which the encoder's configuration
# sets. Each check reads a clip made from one of them by the ffmpeg CLI in every order, with 1 and 8 decoder threads.
# check_paff ASSET NAME DESCRIPTION FRAMES FPS CHECK [HARNESS_ARGS...] [-- FFMPEG_OUTPUT_ARGS...]: NAME is made from the
# ASSET (paff_ramp, paff_ramp_b or paff_iref; read at PAFF_INPUT_RATE fps, default 25, with generated timestamps) with
# FFMPEG_OUTPUT_ARGS (none: the asset itself), and the reader must give FRAMES frames at FPS. CHECK "reference": every
# frame must be the one that the ffmpeg CLI decodes (--reference, against a lossless copy at FPS; sequential, reverse
# and random orders); "orders": for a clip whose frame times are not the decoded frames (e.g. with a gap), every frame
# must be the sequential one in the reverse and random orders, each in a newly opened file (--max-reverse-bytes and
# --max-random-bytes, with a bound that is never reached, unless PAFF_READS_PER_REQUEST=N bounds each order to N reads of
# the clip per request), and after the out-of-order requests.
check_paff() {
    local asset="$1" name="$2" desc="$3" frames="$4" fps="$5" mode="$6" threads
    shift 6
    local harnessArgs=() ffmpegArgs=()
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do
        harnessArgs+=("$1")
        shift
    done
    if [ $# -gt 0 ]; then
        shift
        ffmpegArgs=("$@")
    fi
    echo "== $desc =="
    if ! have_encoder ffv1; then
        skip "no ffv1 encoder in the ffmpeg CLI"
        return
    fi
    local assetFile="${IO_TEST_PAFF_DIR:-}/$asset.h264"
    if [ -z "${IO_TEST_PAFF_DIR:-}" ] || [ ! -s "$assetFile" ]; then
        skip "no $asset.h264 in IO_TEST_PAFF_DIR='${IO_TEST_PAFF_DIR:-}' (made by tests/make_paff_ramp.sh, which needs a C compiler and the network)"
        return
    fi
    local clip="$assetFile"
    if [ ${#ffmpegArgs[@]} -gt 0 ]; then
        clip="$tmp/$name"
        if ! ffmpeg -y -loglevel quiet -fflags +genpts -r "${PAFF_INPUT_RATE:-25}" -i "$assetFile" "${ffmpegArgs[@]}" "$clip"; then
            echo "FAIL: could not generate $name"
            rc=1
            return
        fi
    fi
    local bound=1000000000
    if [ -n "${PAFF_READS_PER_REQUEST:-}" ]; then
        bound=$(($(wc -c <"$clip") * frames * PAFF_READS_PER_REQUEST))
    fi
    local checkArgs=(--max-reverse-bytes "$bound" --max-random-bytes "$bound")
    if [ "$mode" = reference ]; then
        # (at FPS: e.g. the frames of a Matroska copy are 80 ms apart, and the copy would keep a 25 fps frame rate)
        if ! ffmpeg -y -loglevel quiet -threads 1 -i "$clip" -c:v ffv1 -r "$fps" "$tmp/clean_$name.mkv"; then
            echo "FAIL: could not decode $name with the ffmpeg CLI"
            rc=1
            return
        fi
        checkArgs=(--reference "$tmp/clean_$name.mkv" --reference-frames "$(seq -s, 1 "$frames")")
    fi
    for threads in 1 8; do
        # shellcheck disable=SC2086
        if ! FFMPEG_READ_TEST_THREADS=$threads "$bin" "$clip" --frames "$frames" --fps "$fps" "${checkArgs[@]}" \
            ${harnessArgs[@]+"${harnessArgs[@]}"} ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/$name.out" 2>&1; then
            # (the end of the output if it has no failure line, e.g. a library that could not be loaded)
            grep '^FAIL\|REFERENCE\|MISMATCH' "$tmp/$name.out" | head -5 || { echo "FAIL"; tail -3 "$tmp/$name.out"; }
            echo "(with $threads decoder threads)"
            rc=1
            continue
        fi
        # (the info and result lines of the harness, as the other checks show them)
        grep -a '^ *[0-9]*x[0-9]* \|^Result\|decode: read' "$tmp/$name.out" | sed "s/^/($threads threads) /"
        echo "PASS"
    done
}
# The elementary streams (controls: they passed before #498 and #336). The one with B fields can't be stream-copied to a
# container with timestamps by the ffmpeg CLI (the muxer refuses the DTS it generates: "Error muxing a packet").
check_paff paff_ramp paff_ramp.h264 "Field-coded H.264 elementary stream (PAFF test file): 40 frames, every order" 40 25 reference
check_paff paff_ramp_b paff_ramp_b.h264 "Field-coded H.264 elementary stream with B fields: 40 frames, every order" 40 25 reference
# Issue #498: without its 6th packet, the bottom field of frame 2 (0-based), whose top field is then unmatched and
# followed by a field of the same parity. The decoder does not output it: 39 frames. With 8 decoder threads, the frames
# after each seek were one or two frames off (75 reference errors): the H.264 decoder with frame threads decodes such a
# stream differently after avcodec_flush_buffers() than newly opened (upstream report drafted in openfx-io #579), and
# the reader now opens it again at each seek in a field-coded stream (FFmpegFile::flushDecoder()).
check_paff paff_ramp paff_drop5.h264 "Field-coded H.264 elementary stream without one field (#498): 39 frames, every order" 39 25 reference \
    -- -c copy -bsf:v "noise=drop=eq(n\,5)" -f h264
# Issue #336: the stream copied to Matroska, MP4 or MPEG-TS with -r 25 gives each field packet its own timestamp, one
# frame time (40 ms) apart: the decoder outputs 40 frames, 80 ms apart, as ffprobe -count_frames counts them, and the
# reader must give these 40 frames at 12.5 fps (it gave 80 frame times, each frame twice; in MP4, whose last packet,
# a second field, is half a frame after its frame, 41 frames).
check_paff paff_ramp paff_ramp.mkv "Field-coded H.264 in Matroska, a timestamp per field (#336): 40 frames at 12.5 fps" 40 12.5 reference \
    -- -c copy
check_paff paff_ramp paff_ramp.mp4 "Field-coded H.264 in MP4, a timestamp per field (#336): 40 frames at 12.5 fps" 40 12.5 reference \
    -- -c copy
check_paff paff_ramp paff_ramp.ts "Field-coded H.264 in MPEG-TS, a timestamp per field (#336): 40 frames at 12.5 fps" 40 12.5 reference \
    -- -c copy
# Field timestamps 20 ms apart (-r 50, the field rate, as in a 50i capture): the containers then give a frame rate of 50,
# whose frames are the fields, and the reader must give the 40 decoded frames at 25 fps (it gave 80 at 50 fps; in MP4,
# whose last packet, a second field, is half a frame after its frame, the halved rate gave 41 frames)
PAFF_INPUT_RATE=50 check_paff paff_ramp paff_rate50.mkv "Field-coded H.264 in Matroska at the field rate: 40 frames at 25 fps" 40 25 reference \
    -- -c copy
PAFF_INPUT_RATE=50 check_paff paff_ramp paff_rate50.mp4 "Field-coded H.264 in MP4 at the field rate: 40 frames at 25 fps" 40 25 reference \
    -- -c copy
# The same, cut to its first 40 fields (-frames:v 40), whose last packets then last a frame each, as those of FATE's
# CVFI1_Sony_D.jsv: the movie ends half a frame after its last frame (Matroska counted 21 frames for 20), and in MP4,
# shorter than 1 s, the average frame rate (#518) counts that last frame-long packet (24.39 fps instead of 25)
PAFF_INPUT_RATE=50 check_paff paff_ramp paff_rate50_short.mkv "Field-coded H.264 in Matroska at the field rate, cut: 20 frames at 25 fps" 20 25 \
    reference -- -c copy -frames:v 40
PAFF_INPUT_RATE=50 check_paff paff_ramp paff_rate50_short.mp4 "Field-coded H.264 in MP4 at the field rate, cut: 20 frames at 25 fps" 20 25 \
    reference -- -c copy -frames:v 40
# Restart points after a seek (#336): in a field-coded stream, an I frame that is not a keyframe (not an IDR picture,
# nor a recovery point whose recovery_frame_cnt is 0) is not one, since its second field may reference the fields
# before it. paff_iref.h264 (120 frames, a single IDR picture, 2 reference frames) has such I frames every 15 frames,
# which the H.264 decoder takes for random access points: copied to MPEG-TS, whose index can't be trusted, requests in
# a newly opened file or out of order gave the frames decoded from these I frames (120 to 206 reference errors). Its
# cost is bounded: in reverse and in a random order, each request reads the clip about twice (40 MB at 1 thread, 29 MB
# at 8, for a 160 kB clip), and the bound (3 reads per request) fails if a change makes the retries read it more often.
check_paff paff_iref paff_iref.ts "Field-coded H.264 in MPEG-TS, I frames that are not keyframes (#336): 120 frames, every order" \
    120 12.5 reference -- -c copy
PAFF_READS_PER_REQUEST=3 check_paff paff_iref paff_iref_orders.ts \
    "Field-coded H.264 in MPEG-TS, I frames that are not keyframes: bytes read in reverse and random orders" 120 12.5 orders \
    -- -c copy
# The Matroska copy without the 6th packet (#336, #498): the 39 decoded frames on 40 frame times, frame 3 (1-based, as
# the harness counts: the missing field's time) showing frame 2 (--gaps 3), and with 8 threads every order must give the
# sequential frames (13 mismatches before the decoder was opened again at each seek).
check_paff paff_ramp paff_drop5.mkv "Field-coded H.264 in Matroska without one field (#336, #498): 40 frame times, every order" 40 12.5 orders \
    --gaps 3 -- -c copy -bsf:v "noise=drop=eq(n\,5)"
fi

if part dnxhr-10bit; then
# 10-bit DNxHR white (#266): a clip whose samples are all bright must not decode to black. In each 8-column DCT block,
# 5 columns of full-scale white (1023), then 3 of a horizontal ramp (512 + X: 517 to 767). The edge in the block makes
# the white overshoot (a flat white clip does not). FFmpeg's C 10-bit int16 simple IDCT (libavcodec/simple_idct_template.c:
# 199-206 in n9.0.2, ROW_SHIFT 12 at :83) does not saturate its row outputs: a flat 1023 block gives 32736, and the
# overshoot of the quantisation wraps the int16, so that a column of 8 samples decodes to 0. libavcodec/idctdsp.c:248-260
# selects it at 9 and 10 bits whatever the idct option, and the NEON IDCT is not used at high bit depths
# (aarch64/idctdsp_init_aarch64.c:40): the builds without the x86 SIMD IDCT run it (aarch64, and x86 without asm). The
# x86_64 SSE2/AVX IDCT (x86/idctdsp_init.c:115-133) saturates. Natron's FFmpeg is patched (patch-libavcodec-simple_idct10-saturate.diff of its MacPorts port and SDKs).
# An expected failure (XFAIL, a NOTE line): the harness exits with status 3 (--min-sample: libavcodec alone decodes
# samples below the minimum, at least as many as the reader, so the bug is in the linked libavcodec, and the reader adds
# none), on any architecture.
# FFMPEG_READ_TEST_EXPECTED_XFAILS lists it where it must happen (CI's unpatched arm64 FFmpeg), and
# FFMPEG_READ_TEST_STRICT=1 fails on it elsewhere (CI's x86_64 FFmpeg, and Natron's patched arm64 one in macos-natron);
# any other failure, e.g. of the reader, fails.
# check_dnxhr_white NAME DESCRIPTION PROFILE PIXFMT
check_dnxhr_white() {
    local name="$1" desc="$2" profile="$3" pixfmt="$4" status xfail=dnxhr-10bit-white
    local expected=" ${FFMPEG_READ_TEST_EXPECTED_XFAILS:-} "
    echo "== $desc =="
    if ! have_encoder dnxhd; then
        skip "no dnxhd encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "nullsrc=s=256x128:r=24,format=$pixfmt,geq=r='$DNXHR_WHITE':g='$DNXHR_WHITE':b='$DNXHR_WHITE'" \
        -frames:v 2 -c:v dnxhd -profile:v "$profile" -pix_fmt "$pixfmt" "$tmp/$name" 2>"$tmp/$name.log"; then
        echo "FAIL: could not generate $name: $(head -1 "$tmp/$name.log")"
        rc=1
        return
    fi
    status=0
    # (64: far below the darkest sample, 128.9 on a 0-255 scale, and far above 0)
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" --open-only --bit-depth 10 --min-sample 64 ${FFMPEG_READ_TEST_ARGS:-} || status=$?
    if [ "$status" -eq 3 ]; then
        echo "NOTE: XFAIL ($xfail): the linked libavcodec decodes 10-bit DNxHR white to 0 (#266: its C 10-bit IDCT does not saturate)"
        if [ "${FFMPEG_READ_TEST_STRICT:-0}" = 1 ] && [[ "$expected" != *" $xfail "* ]]; then
            echo "FAIL: unexpected XFAIL (FFMPEG_READ_TEST_STRICT=1): $xfail is not in FFMPEG_READ_TEST_EXPECTED_XFAILS"
            rc=1
        fi
    elif [ "$status" -ne 0 ]; then
        rc=1
    elif [[ "$expected" == *" $xfail "* ]]; then
        echo "FAIL: XPASS ($xfail): 10-bit DNxHR white decodes, as FFMPEG_READ_TEST_EXPECTED_XFAILS did not expect: the linked libavcodec is fixed, remove $xfail from it (#266)"
        rc=1
    fi
}
# (geq on a 10-bit planar RGB format: the values are 10-bit codes)
DNXHR_WHITE='if(lt(mod(X,8),5),1023,512+X)'
check_dnxhr_white dnxhr_444_white.mov "DNxHR 444 (gbrp10), full-scale white next to a ramp in each block: no black samples (#266)" dnxhr_444 gbrp10le
fi

if part formats; then
# The default colorspace of ProRes (FFmpegFile::getColorspace(), which only the info line of the harness shows, #341):
# a file tagged with a transfer characteristic gets the colorspace of its tag (it got Gamma 1.8 for 4444 and Gamma 2.2
# for 4:2:2 whatever the tag); an untagged one keeps QuickTime's convention.
check_colorspace() {
    # check_colorspace NAME DESC EXPECTED PROFILE PIX_FMT [TRC]
    local name="$1" desc="$2" expected="$3" profile="$4" pixfmt="$5" trc="${6:-}" filter
    echo "== $desc =="
    if ! have_encoder prores_ks; then
        skip "no prores_ks encoder in the ffmpeg CLI"
        return
    fi
    filter="format=$pixfmt"
    if [ -n "$trc" ]; then
        filter="$filter,setparams=color_trc=$trc:colorspace=bt709:color_primaries=bt709"
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=64x48:r=24 -frames:v 1 -vf "$filter" -c:v prores_ks \
        -profile:v "$profile" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    check_info "$name" colorspace "$expected"
}
# check_info NAME KEY EXPECTED: the KEY=value of the info line of the harness (--open-only) must be EXPECTED. Carriage
# returns are removed: a harness run on a terminal (e.g. under lldb, whose pty turns each newline into CR LF) ends the
# line with one, which was kept in the last value (issue #571).
check_info() {
    local name="$1" key="$2" expected="$3" got
    # shellcheck disable=SC2086
    # (|| true: under set -e, a harness that fails, e.g. with status 77, would end the script; got is then checked)
    got="$("$bin" "$tmp/$name" --open-only ${FFMPEG_READ_TEST_ARGS:-} 2>/dev/null | tr -d '\r' |
        sed -n "s/.* $key=\([^ ]*\).*/\1/p")" || true
    if [ "$got" = "$expected" ]; then
        echo "PASS"
    else
        echo "FAIL: $key '$got', expected '$expected'"
        rc=1
    fi
}
check_colorspace prores_4444_bt709.mov "Colorspace: ProRes 4444 tagged bt709" rec709 4444 yuva444p10le bt709
check_colorspace prores_422_linear.mov "Colorspace: ProRes 422 tagged linear" linear 2 yuv422p10le linear
check_colorspace prores_4444.mov "Colorspace: untagged ProRes 4444 (Gamma 1.8)" Gamma1.8 4444 yuva444p10le
check_colorspace prores_422.mov "Colorspace: untagged ProRes 422 (Gamma 2.2)" Gamma2.2 2 yuv422p10le
# The timecode of the first frame (FFmpegFile::getTimecode(), #206): MOV gives the timecode of its tmcd track to the video
# stream, Matroska and MXF to the file, as the ffmpeg CLI writes them with -timecode; also drop-frame at 29.97 fps. A file
# without one has none.
check_timecode() {
    # check_timecode NAME DESC EXPECTED RATE FFMPEG_OUTPUT_ARGS...
    local name="$1" desc="$2" expected="$3" rate="$4"
    shift 4
    echo "== $desc =="
    if ! have_encoder mpeg2video; then
        skip "no mpeg2video encoder in the ffmpeg CLI"
        return
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "testsrc2=s=64x48:r=$rate" -frames:v 2 -c:v mpeg2video "$@" "$tmp/$name"; then
        echo "FAIL: could not generate $name"
        rc=1
        return
    fi
    check_info "$name" timecode "$expected"
}
check_timecode timecode.mov "Timecode: MOV (tmcd track)" 01:00:00:00 24 -timecode 01:00:00:00
check_timecode timecode_df.mov "Timecode: MOV, drop-frame at 29.97 fps" "00:59:59;28" 30000/1001 -timecode "00:59:59;28"
check_timecode timecode.mkv "Timecode: Matroska (TIMECODE tag)" 10:20:30:12 25 -timecode 10:20:30:12
check_timecode timecode.mxf "Timecode: MXF" 01:02:03:04 25 -timecode 01:02:03:04
check_timecode notimecode.mov "Timecode: MOV without a timecode" - 24
# Issue #571: the info line read through a harness whose lines end with CR LF, as on a terminal (lldb runs the program on
# a pty): the value must not keep the carriage return.
echo "== Timecode: MOV, harness output with CR LF line ends (#571) =="
if [ -f "$tmp/timecode.mov" ]; then
    crlfBin="$tmp/harness_crlf.sh"
    cat > "$crlfBin" <<CRLF
#!/bin/sh
"$bin" "\$@" | awk '{ printf "%s\\r\\n", \$0 }'
CRLF
    chmod +x "$crlfBin"
    realBin="$bin"
    bin="$crlfBin"
    check_info timecode.mov timecode 01:00:00:00
    bin="$realBin"
else
    skip "no timecode.mov (no mpeg2video encoder in the ffmpeg CLI)"
fi

# Bit depth (issue #213): 3 frames of a horizontal gray ramp, one code value per column (876x64, BITS-bit luma
# (64 + X) * 2^(BITS - 10) in video range, neutral chroma; 8 bits: 16 + X / 4), in PIXFMT. The reader must report BITS
# bits: the largest component depth of the decoded pixel format (the vp9, hevc and libdav1d decoders leave
# bits_per_raw_sample at 0, and av_get_bits_per_pixel() / 3 gave 15 / 3 = 5 bits for yuv420p10, which was decoded to
# 8 bits), or for a Bayer format, whose components share one sample, its bits per pixel. Above 8 bits, the ramp must
# decode to at least 512 distinct values (8 bits give at most 256, here 219) and without the steps of 8 bits: adjacent
# columns must differ by at most 0.9 on a 0-255 scale (8-bit output steps by 1 or 2 levels every 4 columns; 10 bits by
# 255 / 876 = 0.29 every column, plus the noise of the lossy codecs, up to 0.6). lavfi cannot make Bayer frames: a
# bayer_rggb16le PIXFMT reads a 16-bit gray ramp (raw gray16le, 64 * (64 + X)) as Bayer samples. A stream that the
# libavcodec of the harness cannot decode (e.g. AV1 without libdav1d) is skipped (--skip-without-decoder).
# check_bitdepth NAME DESCRIPTION BITS PIXFMT ENCODER [FFMPEG_OUTPUT_ARGS...]
check_bitdepth() {
    local name="$1" desc="$2" bits="$3" pixfmt="$4" encoder="$5" lum chroma got status
    shift 5
    echo "== $desc =="
    case "$bits" in
    8) lum="16+trunc(X/4)" ;;
    10) lum="64+X" ;;
    12) lum="4*(64+X)" ;;
    16) lum="64*(64+X)" ;;
    *) echo "FAIL: check_bitdepth: unsupported bit depth $bits"; rc=1; return ;;
    esac
    chroma=$((1 << (bits - 1)))
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    local input=(-f lavfi -i "nullsrc=s=876x64:r=24,format=$pixfmt,geq=lum='$lum':cb=$chroma:cr=$chroma")
    if [[ "$pixfmt" == bayer_* ]]; then
        if ! ffmpeg -y -loglevel error -f lavfi -i "nullsrc=s=876x64:r=24,format=gray16le,geq=lum='$lum'" -frames:v 3 \
            -f rawvideo "$tmp/$name.raw" 2>"$tmp/$name.log"; then
            skip "the ffmpeg CLI could not make the gray16le ramp: $(head -1 "$tmp/$name.log")"
            return
        fi
        input=(-f rawvideo -pix_fmt "$pixfmt" -s 876x64 -r 24 -i "$tmp/$name.raw")
    fi
    if ! ffmpeg -y -loglevel error "${input[@]}" -frames:v 3 -c:v "$encoder" "$@" -pix_fmt "$pixfmt" "$tmp/$name" \
        2>"$tmp/$name.log"; then
        skip "the ffmpeg CLI could not encode $pixfmt with $encoder: $(head -1 "$tmp/$name.log")"
        return
    fi
    got="$(ffprobe -v error -select_streams v:0 -show_entries stream=pix_fmt -of csv=p=0 "$tmp/$name")"
    if [ "$got" != "$pixfmt" ]; then
        skip "$encoder wrote $got, not $pixfmt"
        return
    fi
    local args=(--open-only --skip-without-decoder --bit-depth "$bits")
    if [ "$bits" -gt 8 ]; then
        args+=(--fine-ramp 0.9,512)
    fi
    status=0
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" "${args[@]}" ${FFMPEG_READ_TEST_ARGS:-} || status=$?
    if [ "$status" -eq 77 ]; then
        count_skip "no decoder in the linked libavcodec: $name"
    elif [ "$status" -ne 0 ]; then
        rc=1
    fi
    rm -f "$tmp/$name.raw"
}
check_bitdepth bitdepth_vp9_8.webm "Bit depth: VP9 profile 0, 8 bits, lossless (control)" 8 yuv420p libvpx-vp9 -lossless 1
check_bitdepth bitdepth_vp9_10.webm "Bit depth: VP9 profile 2, 10 bits, lossless" 10 yuv420p10le libvpx-vp9 -lossless 1
check_bitdepth bitdepth_vp9_12.mkv "Bit depth: VP9 profile 2, 12 bits, lossless" 12 yuv420p12le libvpx-vp9 -lossless 1
check_bitdepth bitdepth_vp9_422_10.webm "Bit depth: VP9 profile 3, 4:2:2 10 bits, lossless" 10 yuv422p10le libvpx-vp9 -lossless 1
check_bitdepth bitdepth_av1_10.mkv "Bit depth: AV1 10 bits (SVT-AV1, decoded by libdav1d)" 10 yuv420p10le libsvtav1 -crf 10 -preset 8
check_bitdepth bitdepth_hevc_10.mp4 "Bit depth: HEVC Main 10, lossless (libx265)" 10 yuv420p10le libx265 -x265-params lossless=1:log-level=error
# (VideoToolbox is macOS's: elsewhere this section is not run at all, rather than always skipped)
if [ "$(uname -s)" = Darwin ]; then
    check_bitdepth bitdepth_hevc_vt_10.mp4 "Bit depth: HEVC Main 10 (VideoToolbox)" 10 yuv420p10le hevc_videotoolbox -profile:v main10 -q:v 80
fi
check_bitdepth bitdepth_h264_10.mkv "Bit depth: H.264 High 10 (libx264, sets bits_per_raw_sample)" 10 yuv420p10le libx264 -profile:v high10 -qp 1 -preset ultrafast
# Bayer (FFV1 sets bits_per_raw_sample to 16, and the components of bayer_rggb16 have 4, 8 and 4 bits)
check_bitdepth bitdepth_ffv1_bayer16.mkv "Bit depth: FFV1 bayer_rggb16le" 16 bayer_rggb16le ffv1 -level 4 -strict experimental

# Alpha and palettes (issues #321 and #375): 6 frames made by the ffmpeg CLI from SOURCE, encoded by ENCODER in PIXFMT,
# which must decode to DECODED_PIXFMT (else the clip is skipped), then read by the harness with HARNESS_ARGS:
# - half: red, the left half transparent and the right half opaque (8-bit alpha 0 and 255);
# - half16: the same from a 16-bit source (alpha 0 and 65535; from an 8-bit one, the ffmpeg CLI converts 255 to 65280);
# - half8: the same from an 8-bit source;
# - opaque: an opaque color (48,128,192);
# - for a pal8 PIXFMT, a palette made from the source (palettegen), with a transparent entry for half.
# The reader must give RGBA, with the alpha of the clip (--alpha, mean 127.5 for a half-transparent clip), for every
# pixel format that has an alpha channel (AV_PIX_FMT_FLAG_ALPHA), including those with fewer than 4 components:
# a palette (PNG pal8 + tRNS; the GIF decoder gives bgra, so GIF is a control) and gray + alpha (ya8, ya16). Opaque
# formats stay RGB (--components 3), except a palette, whose entries may have any alpha: an opaque one gives RGBA
# with an alpha of 255. Palette streams in AVI and MOV get their palette once, as side data of the first packet
# (#375): it must be used after the seeks of the open, and after the seeks of an out-of-order decode (--order).
# With --expect-fail first, the alpha check of the harness must fail (exit status 1): it must catch a wrong alpha.
# check_alpha [--expect-fail] NAME DESCRIPTION SOURCE PIXFMT ENCODER DECODED_PIXFMT HARNESS_ARGS... [-- FFMPEG_OUTPUT_ARGS...]
check_alpha() {
    local expectFail=0
    if [ "$1" = "--expect-fail" ]; then
        expectFail=1
        shift
    fi
    local name="$1" desc="$2" source="$3" pixfmt="$4" encoder="$5" decoded="$6" got status filter
    shift 6
    local harnessArgs=() outputArgs=()
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do
        harnessArgs+=("$1")
        shift
    done
    if [ $# -gt 0 ]; then
        shift
        outputArgs=("$@")
    fi
    echo "== $desc =="
    if ! have_encoder "$encoder"; then
        skip "no $encoder encoder in the ffmpeg CLI"
        return
    fi
    if ! command -v ffprobe >/dev/null 2>&1; then
        skip "no ffprobe CLI"
        return
    fi
    case "$source" in
    half | half8) filter="color=c=red:s=64x48:r=24:d=0.25,format=rgba,geq=r=255:g=0:b=0:a='if(lt(X,32),0,255)'" ;;
    half16) filter="color=c=red:s=64x48:r=24:d=0.25,format=rgba64le,geq=r=65535:g=0:b=0:a='if(lt(X,32),0,65535)'" ;;
    opaque) filter="color=c=0x3080C0:s=64x48:r=24:d=0.25,format=rgb24" ;;
    *) echo "FAIL: check_alpha: unknown source $source"; rc=1; return ;;
    esac
    if [ "$pixfmt" = pal8 ]; then
        local reserve=0
        if [ "$source" = half ]; then
            reserve=1
        fi
        filter="$filter,split[a][b];[a]palettegen=reserve_transparent=$reserve:stats_mode=single[p];[b][p]paletteuse=alpha_threshold=128:new=1"
    fi
    if ! ffmpeg -y -loglevel error -f lavfi -i "$filter" -c:v "$encoder" ${outputArgs[@]+"${outputArgs[@]}"} -pix_fmt "$pixfmt" "$tmp/$name" \
        2>"$tmp/$name.log"; then
        skip "the ffmpeg CLI could not encode $pixfmt with $encoder: $(head -1 "$tmp/$name.log")"
        return
    fi
    got="$(ffprobe -v error -select_streams v:0 -show_entries stream=pix_fmt -of csv=p=0 "$tmp/$name")"
    if [ "$got" != "$decoded" ]; then
        skip "$name decodes to $got, not $decoded"
        return
    fi
    status=0
    # shellcheck disable=SC2086
    "$bin" "$tmp/$name" "${harnessArgs[@]}" ${FFMPEG_READ_TEST_ARGS:-} >"$tmp/$name.out" 2>&1 || status=$?
    cat "$tmp/$name.out"
    if [ "$expectFail" -eq 1 ]; then
        # the failure must be that of the alpha check, not another one (e.g. the number of components)
        if [ "$status" -eq 1 ] && grep -q "^FAIL: --alpha: " "$tmp/$name.out"; then
            echo "PASS (the alpha check failed, as expected)"
        else
            echo "FAIL: the harness exited with status $status, expected a failure (1) of the alpha check"
            rc=1
        fi
    elif [ "$status" -ne 0 ]; then
        rc=1
    fi
}
check_alpha alpha_pal8.mov "Alpha: PNG pal8 with a transparent palette entry in MOV" half pal8 png pal8 --open-only --alpha 127.5
check_alpha alpha_pal8.nut "Alpha: PNG pal8 with a transparent palette entry in NUT" half pal8 png pal8 --open-only --alpha 127.5
check_alpha alpha_pal8.gif "Alpha: GIF with a transparent palette entry (decoded as bgra: control)" half pal8 gif bgra --open-only --alpha 127.5
check_alpha alpha_ya8.mov "Alpha: PNG gray + alpha (ya8) in MOV" half ya8 png ya8 --open-only --alpha 127.5
check_alpha alpha_ya16.mov "Alpha: PNG 16-bit gray + alpha (ya16be) in MOV" half16 ya16be png ya16be --open-only --alpha 127.5 --bit-depth 16
check_alpha --expect-fail alpha_ya16_from8.mov "Alpha: PNG ya16be from an 8-bit source (alpha 65280: mean 127.00, must fail --alpha 127.5)" \
    half8 ya16be png ya16be --open-only --alpha 127.5
check_alpha alpha_ya8_ffv1.nut "Alpha: FFV1 gray + alpha (ya8) in NUT" half ya8 ffv1 ya8 --open-only --alpha 127.5
check_alpha alpha_rgba.mov "Alpha: PNG rgba in MOV (control)" half rgba png rgba --open-only --alpha 127.5
check_alpha alpha_pal8_opaque.mov "Alpha: PNG pal8 without a transparent entry in MOV (opaque palette: alpha 255)" opaque pal8 png pal8 \
    --open-only --alpha 255 --rgb 48,128,192,0.1
check_alpha alpha_gray.mov "Alpha: PNG gray in MOV (opaque control: RGB)" half gray png gray --open-only --components 3
check_alpha alpha_rgb24.mov "Alpha: PNG rgb24 in MOV (opaque control: RGB)" opaque rgb24 png rgb24 --open-only --components 3 --rgb 48,128,192,0.1
# VP8 and VP9 with alpha in WebM (#642): the alpha is in the BlockAdditional of each block, signalled by the AlphaMode
# of the track, and the stream parameters (ffprobe) say yuv420p; FFmpeg's native decoders drop it, and only the libvpx
# ones output it. Where the linked libavcodec (the ffmpeg CLI's) has the libvpx decoder, the reader must use it: RGBA
# with the alpha of the clip, also after seeks (--order), and no warning; otherwise RGB, with the warning that the alpha
# is read as opaque, and a SKIPPED line (the alpha is not checked). An opaque VP9 stream with the alpha_mode tag
# (AlphaMode, but no alpha in the blocks: the libvpx decoder outputs yuv420p) must give RGB and the warning, with any
# decoder.
for vpx in vp9:libvpx-vp9 vp8:libvpx; do
    if have_decoder "${vpx#*:}"; then
        vpxRead=(--alpha 127.5 --no-warning --order 6,1,4,2,5,3,1)
    else
        # (a visible skip: the alpha is not checked, only the warning)
        skip "no ${vpx#*:} decoder in the ffmpeg CLI: the alpha of ${vpx%%:*} in WebM is not checked, only the warning"
        vpxRead=(--components 3 --warning "read as opaque" --order 6,1,4,2,5,3,1)
    fi
    vpxArgs=(-auto-alt-ref 0 -crf 4 -b:v 10M)
    if [ "${vpx%%:*}" = vp9 ]; then
        vpxArgs=(-lossless 1)
    fi
    check_alpha "alpha_${vpx%%:*}.webm" "Alpha: ${vpx%%:*} yuva420p in WebM (with the ${vpx#*:} decoder: RGBA, else RGB and a warning)" \
        half yuva420p "${vpx#*:}" yuv420p "${vpxRead[@]}" -- "${vpxArgs[@]}"
done
check_alpha alpha_vp9_tag_only.webm "Alpha: opaque VP9 in WebM with the alpha_mode tag (RGB and a warning)" opaque yuv420p libvpx-vp9 yuv420p \
    --open-only --components 3 --rgb 48,128,192,1.5 --warning "read as opaque" -- -lossless 1 -metadata:s:v:0 alpha_mode=1
# Raw pal8 in AVI is also "BMP in AVI" (an uncompressed DIB, codec tag 0); the ffmpeg CLI's bmp encoder in AVI writes
# whole BMP files with that tag, which FFmpeg itself decodes as raw (black), so it is not a test clip.
check_alpha palette_raw.mov "Palette: raw pal8 in MOV (palette in the first packet only, #375), out of order" opaque pal8 rawvideo pal8 \
    --alpha 255 --rgb 48,128,192,0.1 --order 6,1,4,2,5,3,1
check_alpha palette_raw.avi "Palette: raw pal8 (DIB) in AVI (palette in the first packet only, #375), out of order" opaque pal8 rawvideo pal8 \
    --alpha 255 --rgb 48,128,192,0.1 --order 6,1,4,2,5,3,1
fi

if part hevc-alpha; then
# HEVC with an alpha layer (#642), in MOV: the half-transparent clip of check_alpha (red, the left half transparent),
# 6 frames, encoded by the first HEVC encoder of the ffmpeg CLI that writes an alpha layer. The alpha is an auxiliary
# layer of the stream, whose parameters (ffprobe) are those of its base layer (yuv420p); the decoder outputs a format
# with alpha only when it is chosen (FFmpeg 8's default get_format() does not). The reader must give RGBA with that
# alpha (mean 127.5; hevc_videotoolbox's decodes to 0 and 254, 127.0), also after seeks (--order), and no warning.
# The encoders are those that FFmpeg lists for HEVC (the "encoders:" of its hevc codec), each tried with the first
# pixel format with alpha that it supports (2 or 4 components: about AV_PIX_FMT_FLAG_ALPHA, which the CLI doesn't
# print; a format without alpha would fail the alpha check below).
# libx265 opens with one only if x265 was built with ENABLE_ALPHA, which Ubuntu's, MSYS2's and MacPorts' packages are
# not. hevc_videotoolbox writes it on a Mac's hardware; in a virtual machine (the macOS runners), whether its
# paravirtualized encoder writes it depends on the runner (its image or its host), and it gives no error when it
# doesn't: on macos-15-arm64 image 20261207.0585.1 (Hosted Compute Agent 20261111.635, weekly run 49009912248) it wrote
# none from ayuv at alpha_quality 0.5 (test-writeffmpeg-videotoolbox, #650, #668); on image 20261215.0602.1 (agent
# 20261207.648, weekly run 50470152845) it wrote it from ayuv at 0.5 (that test) and from bgra at 1 (this part passed).
# So the clip's alpha is checked with the ffmpeg CLI before the reader reads it. Without such an encoder, the part is
# skipped (exit status 77, a ctest skip).
echo "== Alpha: HEVC with an alpha layer in MOV =="
hevcAlphaSource="color=c=red:s=64x48:r=24:d=0.25,format=rgba,geq=r=255:g=0:b=0:a='if(lt(X,32),0,255)'"
hevcAlphaTried=""
hevcAlphaClip=""
hevcEncoders="$(ffmpeg -hide_banner -codecs 2>/dev/null |
    sed -n 's/^ [D.]EV[^ ]* hevc .*(encoders: \([^)]*\)).*/\1/p')" || true
alphaFormats=" $(ffmpeg -hide_banner -pix_fmts 2>/dev/null | awk '$3 == 2 || $3 == 4 { printf "%s ", $2 }')" || true
for enc in $hevcEncoders; do
    encHelp="$(ffmpeg -hide_banner -h "encoder=$enc" 2>/dev/null)" || continue
    fmt=""
    for f in $(sed -n 's/^ *Supported pixel formats: //p' <<<"$encHelp"); do
        if [[ "$alphaFormats" == *" $f "* ]]; then
            fmt="$f"
            break
        fi
    done
    [ -n "$fmt" ] || continue
    encArgs=()
    # hevc_videotoolbox writes the alpha layer only with alpha_quality > 0 (default 0; libavcodec/videotoolboxenc.c:595
    # in n9.1): no generic option or capability says so, so an encoder that has this option gets it
    if grep -q '^ *-alpha_quality ' <<<"$encHelp"; then
        encArgs=(-alpha_quality 1)
    fi
    clip="$tmp/alpha_hevc_$enc.mov"
    if ! ffmpeg -y -loglevel error -f lavfi -i "$hevcAlphaSource" \
        -c:v "$enc" ${encArgs[@]+"${encArgs[@]}"} -pix_fmt "$fmt" -tag:v hvc1 -an "$clip" 2>"$clip.log"; then
        hevcAlphaTried="$hevcAlphaTried; $enc ($fmt): $(head -1 "$clip.log")"
        continue
    fi
    # the alpha of its first frame, decoded by the ffmpeg CLI (which chooses the format with alpha): transparent pixels
    if ! ffmpeg -y -loglevel error -i "$clip" -frames:v 1 -vf alphaextract -pix_fmt gray -f rawvideo "$clip.alpha" \
        2>"$clip.log"; then
        hevcAlphaTried="$hevcAlphaTried; $enc ($fmt): the ffmpeg CLI could not decode its alpha: $(head -1 "$clip.log")"
        continue
    fi
    if od -An -tu1 -v "$clip.alpha" | awk '{ for (i = 1; i <= NF; ++i) if ($i < 128) n++ } END { exit !(n > 0) }'; then
        hevcAlphaClip="$clip"
        echo "encoder: $enc, pixel format $fmt"
        break
    fi
    hevcAlphaTried="$hevcAlphaTried; $enc ($fmt): wrote no alpha layer"
done
if [ -z "$hevcAlphaClip" ]; then
    # (CI's FFMPEG_READ_TEST_EXPECTED_SKIPS match this reason with libx265's own refusal in the tried list)
    reason="no HEVC encoder of the ffmpeg CLI writes an alpha layer (libx265 needs an x265 built with ENABLE_ALPHA)"
    skip "$reason${hevcAlphaTried:+: tried${hevcAlphaTried#;}}"
    partSkipped=1
else
    # shellcheck disable=SC2086
    "$bin" "$hevcAlphaClip" --alpha 127.5,1 --no-warning --order 6,1,4,2,5,3,1 ${FFMPEG_READ_TEST_ARGS:-} || rc=1
fi
fi

# A run of one part whose check was skipped (partSkipped) exits with status 77, which ctest reports as a skip
# (SKIP_RETURN_CODE in tests/CMakeLists.txt), unless something failed (with FFMPEG_READ_TEST_STRICT=1, an
# unexpected skip fails)
if [ -s "$timeoutsFile" ]; then
    echo "FAIL: commands that did not finish in $commandTimeout s (FFMPEG_READ_TEST_COMMAND_TIMEOUT):"
    cat "$timeoutsFile"
    rc=1
fi
if [ "$rc" -eq 0 ] && [ -n "$only_part" ] && [ "$partSkipped" = 1 ]; then
    echo "PART $only_part SKIPPED ($nskipped sections not run)"
    exit 77
fi

if [ "$rc" -eq 0 ]; then
    echo "ALL READ-PATH TESTS PASSED ($nskipped sections not run)"
else
    echo "READ-PATH TESTS FAILED ($nskipped sections not run)"
fi
exit "$rc"
