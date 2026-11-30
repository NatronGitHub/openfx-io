#!/usr/bin/env bash
#
# test-ffmpeg-leaks-asan (issue #519): the FFmpeg reader core (FFmpegFile.cpp) must free what it allocates. The
# AddressSanitizer build of the harness (ffmpeg_read_test_asan) reads one clip with LeakSanitizer on
# (ASAN_OPTIONS=detect_leaks=1, set by tests/CMakeLists.txt for this test only): an MPEG-1 PS without B-frames, of 240
# frames, in order, then after backward and forward seeks. Its packets go through the lookahead of the #481 correction
# (FFmpegFile::readDecodePacket() and correctHighRun()), and every packet read leaked before #515 (av_read_frame() does
# not unref the packet it is given, FFmpeg n9.0.2 libavformat/avformat.h:2390-2391): LeakSanitizer reports such a
# leak at exit, and the harness then exits with a non-zero status.
#
# Environment:
#   FFMPEG_READ_TEST_BIN=path  the AddressSanitizer harness (required; ctest sets it)
#
# Exit status: 0 = no leak and every frame right, non-zero otherwise.
set -euo pipefail

bin="${FFMPEG_READ_TEST_BIN:-}"
if [ -z "$bin" ] || [ ! -x "$bin" ]; then
    echo "error: FFMPEG_READ_TEST_BIN='$bin' is not the ffmpeg_read_test_asan program" >&2
    exit 2
fi
if ! command -v ffmpeg >/dev/null 2>&1; then
    echo "error: ffmpeg CLI not found (needed to generate the clip)." >&2
    exit 2
fi
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

echo "== MPEG-PS (MPEG-1 video, no B-frames, 240 frames): no leak, in order and after seeks =="
ffmpeg -y -loglevel error -f lavfi -i "color=c=gray:s=128x96:r=24,format=gray,geq=lum='16+mod(N*3\,200)':cb=128:cr=128,format=yuv420p" \
    -frames:v 240 -c:v mpeg1video -bf 0 -q:v 2 -f mpeg "$tmp/leak_mpeg1_nob.mpg"
"$bin" "$tmp/leak_mpeg1_nob.mpg" --frames 240 --order 200,120,60,180,90,10,230,30
echo "PASS"
