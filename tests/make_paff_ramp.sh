#!/usr/bin/env bash
#
# make_paff_ramp.sh OUTDIR: makes the field-coded (PAFF) H.264 test files of test-ffmpeg-read-paff in OUTDIR (tests/README.md,
# "Field-coded H.264 test files"), which the tests find through IO_TEST_PAFF_DIR (ctest: paff-assets in the build
# directory). No encoder of the ffmpeg CLI writes field pictures (libx264 writes MBAFF), so they are made by the H.264
# reference encoder, JM, which is downloaded and built here. Each is coded with every frame as two field pictures,
# 160x128 at 25 fps, Main profile, CAVLC, an I frame every 15 frames and a single IDR picture (as FATE's
# CVFI1_Sony_D.jsv, an ITU-T H.264.1 conformance bitstream that cannot be redistributed):
# - paff_ramp.h264 (I and P fields) and paff_ramp_b.h264 (I, P and B fields): 40 frames of the gray ramp of
#   run_ffmpeg_read_test.sh (frame N, 0-based, has luma 16 + 4 * N), 5 reference frames;
# - paff_iref.h264: 120 frames whose I frames' second fields reference the fields before them, 2 reference frames.
# The structure of the streams (field pictures, picture types, reference counts, frame numbers) comes from the
# configuration. JM computes its mode decisions in floating point: lencod is built with -ffp-contract=off (no fused
# multiply-add), and the files are known byte for byte on macOS arm64 (Apple clang 21, FFmpeg 9.0.2), where a SHA-256
# that differs fails. Elsewhere (another compiler or architecture may make other choices), a SHA-256 that differs is
# only reported: the tests check the decoded frames, not the bytes.
#
# Needs: the ffmpeg and ffprobe CLIs, git (and https access to vcgit.hhi.fraunhofer.de), a C compiler ($CC, default cc), and
# shasum or sha256sum. RUN=command runs lencod through it (e.g. a debugger wrapper). PAFF_CHECKSUMS=strict (or report)
# forces the checksum policy.
# Exit status: 0 if the files were made (and, where the checksums are checked, have their SHA-256), 1 otherwise.
set -euo pipefail

if [ $# -ne 1 ]; then
    echo "usage: $0 OUTDIR" >&2
    exit 2
fi
mkdir -p "$1"
out="$(cd "$1" && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$work"
strict="${PAFF_CHECKSUMS:-}"
if [ -z "$strict" ]; then
    if [ "$(uname -s)" = Darwin ] && [ "$(uname -m)" = arm64 ]; then strict=strict; else strict=report; fi
fi
sha256() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi
}
# check FILE SHA256: a SHA-256 that differs fails where the files are known byte for byte, and is reported elsewhere
check() {
    local got
    got="$(sha256 "$1")"
    if [ "$got" != "$2" ]; then
        if [ "$strict" = strict ]; then
            echo "FAIL: $1 has the SHA-256 $got, expected $2" >&2
            exit 1
        fi
        echo "NOTE: $1 has the SHA-256 $got, not $2 (macOS arm64's): other floating-point choices of JM" >&2
    fi
}

# JM 19.1, https://vcgit.hhi.fraunhofer.de/jvet/JM, at this commit, fetched with git, which checks every object by its
# hash down from the commit id (a shallow fetch of a commit by its id; 3 tries)
JM_COMMIT=8b34eee1576952dc2a04cd2fdb52febfde4030b2
git init -q jm
git -C jm config core.autocrlf false
fetched=0
for try in 1 2 3; do
    if git -C jm -c protocol.allow=never -c protocol.https.allow=always fetch -q --depth 1 \
        https://vcgit.hhi.fraunhofer.de/jvet/JM.git "$JM_COMMIT"; then
        fetched=1
        break
    fi
    echo "NOTE: fetching JM failed (try $try)" >&2
    sleep 10
done
[ "$fetched" = 1 ] || { echo "FAIL: could not fetch JM $JM_COMMIT" >&2; exit 1; }
# (core.autocrlf=false: the files as committed, e.g. win32.h's lines that the MinGW branch below matches, also under a
# Windows git that converts line ends)
git -C jm -c core.autocrlf=false -c advice.detachedHead=false checkout -q FETCH_HEAD
got="$(git -C jm rev-parse HEAD)"
if [ "$got" != "$JM_COMMIT" ]; then
    echo "FAIL: JM is at commit '$got', expected $JM_COMMIT" >&2
    exit 1
fi
jm=jm
cc="${CC:-cc}"
winlibs=()
# MinGW (e.g. MSYS2 UCRT64's gcc): JM's win32.h takes its Windows path (WIN32), written for MSVC; three of its lines
# break MinGW: "typedef int intptr_t" (for MSVC before 2005, _MSC_VER < 1400, which is also true without _MSC_VER;
# MinGW's intptr_t is a long long), "#define inline _inline" and "#define forceinline __forceinline" (MinGW's
# __forceinline is "extern __inline__ ...", which "static forceinline" makes two storage classes). They are changed in
# the working copy (after the commit check above), and rtp.c's Winsock calls need ws2_32. Checked with clang's
# x86_64-w64-mingw32 target and MSYS2's UCRT64 headers (-fsyntax-only); not linked locally.
# (the predefined macros, read whole: grep -q in a pipe could exit first, and pipefail would take the compiler's
# SIGPIPE for "not MinGW")
predefined="$("$cc" -dM -E - </dev/null)"
case "$predefined" in
*__MINGW32__*) mingw=1 ;;
*) mingw=0 ;;
esac
if [ "$mingw" = 1 ]; then
    h="$jm/source/lib/lcommon/win32.h"
    for line in '^typedef int   intptr_t;$' '^# define  inline   _inline$' '^# define  forceinline __forceinline$'; do
        grep -q "$line" "$h" || { echo "FAIL: $h has no line matching $line" >&2; exit 1; }
    done
    sed -e 's/^typedef int   intptr_t;$/# include <stdint.h>/' -e '/^# define  inline   _inline$/d' \
        -e 's/^# define  forceinline __forceinline$/# define  forceinline inline/' "$h" >"$h.mingw"
    mv "$h.mingw" "$h"
    winlibs=(-lws2_32)
fi
# lencod only, without JM's CMake build (which turns warnings into errors)
"$cc" -O2 -ffp-contract=off -w -DNDEBUG -I"$jm/source/lib/lcommon" -I"$jm/source/app/lencod" "$jm"/source/app/lencod/*.c \
    "$jm"/source/lib/lcommon/*.c -lm -lpthread ${winlibs[@]+"${winlibs[@]}"} -o lencod

ffmpeg -y -loglevel error -f lavfi \
    -i "color=c=gray:s=160x128:r=25,format=gray,geq=lum='16+4*N':cb=128:cr=128,format=yuv420p" \
    -frames:v 40 -f rawvideo ramp.yuv
check ramp.yuv 47d82239072b5eda7a8bdb5ba84f9cfb35bdfa64405b0c908a0758093f705398

# paff_iref.h264's input: 120 frames of a pattern that moves with the frame number, whose I frames (every 15 frames,
# after the first) have a top field unlike any other and a bottom field equal to that of the frame before: the encoder
# codes that bottom field as a P field that references the field before the I frame (as in CVFI1_Sony_D.jsv)
iref="if(eq(mod(N\,15)\,0)*gt(N\,0)\,N-eq(mod(Y\,2)\,1)\,N)"
ffmpeg -y -loglevel error -f lavfi \
    -i "color=c=gray:s=160x128:r=25,format=gray,geq=lum='if(eq(mod(N\,15)\,0)*gt(N\,0)*eq(mod(Y\,2)\,0)\,235-mod(X*7+Y*13\,40)\,40+2*mod($iref\,60)+mod(X*7+Y*13+5*$iref\,40))':cb=128:cr=128,format=yuv420p" \
    -frames:v 120 -f rawvideo iref.yuv
check iref.yuv 605fa7aa420bad335ce07dca1156a864585a6ec5f8864e52f15c4e0b2ad9d05e

# encode INPUT FRAMES OUTPUT B_FRAMES REFERENCES: JM's Main-profile configuration with field coding (PicInterlace=1)
encode() {
    ${RUN:-} ./lencod -d "$jm/cfg/encoder_main.cfg" -p InputFile="$1" -p FramesToBeEncoded="$2" -p FrameRate=25.0 \
        -p SourceWidth=160 -p SourceHeight=128 -p OutputWidth=160 -p OutputHeight=128 -p OutputFile="$3" \
        -p ReconFile=rec.yuv -p StatsFile=stats.dat -p IntraPeriod=15 -p IDRPeriod=0 -p NumberBFrames="$4" \
        -p QPBSlice=22 -p SymbolMode=0 -p PicInterlace=1 -p MbInterlace=0 -p NumberReferenceFrames="$5" -p QPISlice=20 \
        -p QPPSlice=20 -p RDOptimization=0 -p SearchRange=16 >"$3.log"
    test -s "$3" || { echo "FAIL: lencod made no $3 (its log ends with: $(tail -1 "$3.log"))" >&2; exit 1; }
}
encode ramp.yuv 40 paff_ramp.h264 0 5
check paff_ramp.h264 5651acd43f351f50ca629b7d94884191e4326f2943d70a137d42b6fc9ba045e5
encode ramp.yuv 40 paff_ramp_b.h264 1 5
check paff_ramp_b.h264 233dee8023e56a872c27116221583c85d9b9eb44e8360a2265e6b8d89dd050a1
# 2 reference frames: the H.264 decoder then takes its I frames for random access points (h264_refs.c:815-826 in n9.0.2)
encode iref.yuv 120 paff_iref.h264 0 2
check paff_iref.h264 ba50e0a94b8f8c6830b6afebd375271b28daa1ffb2152c19f2f872f9030826bf

# What the checks rely on, whatever the bytes (another build of JM may make other choices):
# - every frame of the ramps is two field pictures: 80 packets for 40 frames;
# - the second field of paff_iref.h264's I frame 15 (0-based) references earlier fields: decoded from that I frame
#   (its first 30 packets dropped, in Matroska, whose extradata keeps the parameter sets), frame 15 differs from the
#   whole decode (it is the bug that its restart check guards against, #336).
for f in paff_ramp.h264 paff_ramp_b.h264; do
    packets="$(ffprobe -v error -count_packets -select_streams v:0 -show_entries stream=nb_read_packets -of csv=p=0 "$f")"
    [ "$packets" = 80 ] || { echo "FAIL: $f has $packets packets, expected 80 (40 frames of two fields)" >&2; exit 1; }
done
ffmpeg -y -loglevel error -i paff_iref.h264 -c copy iref.mkv
ffmpeg -y -loglevel error -i iref.mkv -c copy -bsf:v "noise=drop=lt(n\,30)" iref_cut.mkv
# frame N FILE: "PTS HASH" of the Nth frame (1-based) that the decoder outputs, from framemd5 with -copyts
frame() {
    ffmpeg -v fatal -copyts -i "$2" -f framemd5 - | awk -F', *' -v n="$1" '!/^#/ && (++i == n) { print $2, $6 }'
}
# (the 16th frame of the whole decode, frame 15, and the first frame decoded from that I frame: same PTS, other image)
whole="$(frame 16 iref.mkv)"
cut="$(frame 1 iref_cut.mkv)"
if [ -z "$whole" ] || [ -z "$cut" ] || [ "${whole% *}" != "${cut% *}" ] || [ "${whole#* }" = "${cut#* }" ]; then
    echo "FAIL: paff_iref.h264's I frame 15 decoded from itself ('$cut': PTS, framemd5) is not another image of the" \
        "same frame as in order ('$whole'): its second field does not reference earlier fields, and the restart check" \
        "would not catch its bug" >&2
    exit 1
fi
cp paff_ramp.h264 paff_ramp_b.h264 paff_iref.h264 "$out/"
echo "made $out/paff_ramp.h264, $out/paff_ramp_b.h264 and $out/paff_iref.h264 (checksums: $strict)"
