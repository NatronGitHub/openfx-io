#!/usr/bin/env bash
# ffmpeg_read_strict_test.sh: the strict mode of run_ffmpeg_read_test.sh (#198). With ffmpeg and ffprobe stubs that
# have no encoder but libsvtav1, and make only the clip of the AV1 bit-depth section (bitdepth_av1_10.mkv), every
# section of run_ffmpeg_read_test.sh skips: that one through the harness, which exits with status 77 ("no decoder in
# the linked libavcodec"), the others in the script.
#   - by default, the run passes and its last line counts the skipped sections, at least MIN_SKIPS (all of today's
#     sections: a block that skips without a SKIPPED line lowers the count);
#   - with FFMPEG_READ_TEST_STRICT=1, it fails, with one "FAIL: unexpected skip" line per skipped section;
#   - with FFMPEG_READ_TEST_STRICT=1 and FFMPEG_READ_TEST_EXPECTED_SKIPS matching every reason, it passes, and a
#     pattern that matches only one reason (the harness's) fails the others;
#   - an invalid FFMPEG_READ_TEST_EXPECTED_SKIPS is an error (exit status 2), reported once;
#   - each part (run_ffmpeg_read_test.sh PART, the ctest tests test-ffmpeg-read-PART, names [a-z0-9-]+ as CMake reads
#     them) passes (hevc-alpha, whose only check skips, exits with status 77, a ctest skip), and together they skip
#     as many sections as the whole run: every section that skips here (all but the checks that need no clip) is in
#     one part, and only one (outside the parts, it would run in each of them, and a part whose name CMake would not
#     read would not run); an unknown part, or a FFMPEG_READ_TEST_COMMAND_TIMEOUT that is not a number of seconds,
#     is an error (exit status 2);
#   - hevc-alpha with FFMPEG_READ_TEST_STRICT=1 fails (exit status 1, not 77) unless FFMPEG_READ_TEST_EXPECTED_SKIPS
#     matches its reason, and then exits with status 77 (#642).
# FFMPEG_READ_TEST_BIN is a stub: it exits with status 77 on the AV1 clip, and passes the checks that need no clip
# (FFmpegFile::isImageFile()).
# The expected failures (XFAIL): the stubs also have a dnxhd encoder, which makes only the clip of the 10-bit DNxHR
# section (dnxhr_444_white.mov), on which the harness stub exits with status STUB_DNXHR_STATUS (default 0, a pass;
# 3: the failure is libavcodec's, an XFAIL; 1: a failure). In the part dnxhr-10bit:
#   - an XFAIL passes by default, with a "NOTE: XFAIL" line, and also with FFMPEG_READ_TEST_STRICT=1 when
#     FFMPEG_READ_TEST_EXPECTED_XFAILS lists it; with FFMPEG_READ_TEST_STRICT=1 alone, it fails ("unexpected XFAIL");
#   - a pass that FFMPEG_READ_TEST_EXPECTED_XFAILS lists fails ("XPASS"), and a failure (status 1) fails, even if listed.
#
# Usage: tests/ffmpeg_read_strict_test.sh. Exit status: 0 on success, 1 on failure.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# the sections of run_ffmpeg_read_test.sh today (the VideoToolbox one only runs on macOS); raise it with new sections
MIN_SKIPS=273
if [ "$(uname -s)" = Darwin ]; then
    MIN_SKIPS=274
fi

mkdir "$work/bin"
cat > "$work/bin/ffmpeg" <<'EOF'
#!/bin/sh
for a; do last=$a; done
case " $* " in
*" -h encoder=libsvtav1 "*) echo "Encoder libsvtav1 [SVT-AV1]:"; exit 0 ;;
*" -h encoder=dnxhd "*) echo "Encoder dnxhd [VC3/DNxHD]:"; exit 0 ;;
esac
case "$last" in */bitdepth_av1_10.mkv | */dnxhr_444_white.mov) : > "$last"; exit 0 ;; esac
exit 1
EOF
cat > "$work/bin/ffprobe" <<'EOF'
#!/bin/sh
for a; do last=$a; done
case "$last" in */bitdepth_av1_10.mkv) echo yuv420p10le; exit 0 ;; esac
exit 1
EOF
cat > "$work/bin/harness" <<'EOF'
#!/bin/sh
case "$1" in
*/bitdepth_av1_10.mkv) echo "SKIPPED: no decoder in the linked libavcodec: stub"; exit 77 ;;
*/dnxhr_444_white.mov) exit "${STUB_DNXHR_STATUS:-0}" ;;
esac
exit 0
EOF
chmod +x "$work/bin/ffmpeg" "$work/bin/ffprobe" "$work/bin/harness"

rc=0
# run NAME EXPECTED_STATUS [VAR=VALUE...] [-- PART]: runs run_ffmpeg_read_test.sh [PART] with the stubs and VAR=VALUE;
# its output is in $work/NAME.log. Without a time limit per command (FFMPEG_READ_TEST_COMMAND_TIMEOUT=0): the stubs
# can't hang, and a timeout(1) for each of their many runs would make this test about 1.5 times slower.
run() {
    local name="$1" expected="$2" status=0 vars=()
    shift 2
    while [ $# -gt 0 ] && [ "$1" != -- ]; do
        vars+=("$1")
        shift
    done
    [ $# -eq 0 ] || shift
    env -u FFMPEG_READ_TEST_STRICT -u FFMPEG_READ_TEST_EXPECTED_SKIPS -u FFMPEG_READ_TEST_EXPECTED_XFAILS -u FFMPEG_READ_TEST_KEEP -u STUB_DNXHR_STATUS \
        FFMPEG_READ_TEST_COMMAND_TIMEOUT=0 PATH="$work/bin:$PATH" FFMPEG_READ_TEST_BIN="$work/bin/harness" ${vars[@]+"${vars[@]}"} \
        bash "$here/run_ffmpeg_read_test.sh" "$@" > "$work/$name.log" 2>&1 || status=$?
    if [ "$status" -ne "$expected" ]; then
        echo "FAIL: $name: exit status $status, expected $expected; its last lines:"
        tail -5 "$work/$name.log"
        rc=1
        return 1
    fi
}
count() { grep -c -- "$1" "$work/$2.log" || true; }
harness_reason='no decoder in the linked libavcodec: bitdepth_av1_10.mkv'

if run default 0; then
    skipped=$(count '^SKIPPED: ' default)
    if [ "$skipped" -lt "$MIN_SKIPS" ] ||
        ! tail -1 "$work/default.log" | grep -q "^ALL READ-PATH TESTS PASSED ($skipped sections not run)$"; then
        echo "FAIL: default: $skipped SKIPPED lines (at least $MIN_SKIPS expected), last line: $(tail -1 "$work/default.log")"
        rc=1
    elif [ "$(count '^SKIPPED: no decoder in the linked libavcodec: stub$' default)" -ne 1 ]; then
        echo "FAIL: default: the harness's skip (exit status 77) is missing"
        rc=1
    elif [ "$(count '^FAIL' default)" -ne 0 ]; then
        echo "FAIL: default: FAIL lines without FFMPEG_READ_TEST_STRICT"
        rc=1
    else
        echo "PASS: default: the run passes, $skipped sections not run"
    fi
fi
if run strict 1 FFMPEG_READ_TEST_STRICT=1; then
    skipped=$(count '^SKIPPED: ' strict)
    unexpected=$(count '^FAIL: unexpected skip (FFMPEG_READ_TEST_STRICT=1): ' strict)
    harness=$(count "^FAIL: unexpected skip (FFMPEG_READ_TEST_STRICT=1): $harness_reason\$" strict)
    if [ "$unexpected" -ne "$skipped" ] || [ "$skipped" -lt "$MIN_SKIPS" ] ||
        [ "$(count '^FAIL' strict)" -ne "$unexpected" ] || [ "$harness" -ne 1 ]; then
        echo "FAIL: strict: $skipped SKIPPED lines, $unexpected unexpected skips ($harness of the harness)," \
            "$(count '^FAIL' strict) FAIL lines"
        rc=1
    else
        echo "PASS: strict: the run fails, $unexpected unexpected skips (also the harness's)"
    fi
fi
# every reason of the stubs: a missing encoder, ffprobe or decoder, or a clip that could not be made
if run expected 0 FFMPEG_READ_TEST_STRICT=1 \
    'FFMPEG_READ_TEST_EXPECTED_SKIPS=^(no |the ffmpeg CLI could not |[^ ]+ wrote )'; then
    if [ "$(count '^FAIL' expected)" -ne 0 ]; then
        echo "FAIL: expected: FAIL lines although every skip is expected"
        rc=1
    else
        echo "PASS: expected: the run passes, all skips are expected"
    fi
fi
# a pattern that matches only the harness's reason, as its SKIPPED line gives it: the others still fail
if run partial 1 FFMPEG_READ_TEST_STRICT=1 'FFMPEG_READ_TEST_EXPECTED_SKIPS=^no decoder in the linked libavcodec: '; then
    skipped=$(count '^SKIPPED: ' partial)
    unexpected=$(count '^FAIL: unexpected skip' partial)
    if [ "$(count "^FAIL: unexpected skip.*: $harness_reason\$" partial)" -ne 0 ] || [ "$unexpected" -ne $((skipped - 1)) ]; then
        echo "FAIL: partial: $skipped SKIPPED lines, $unexpected unexpected skips"
        rc=1
    else
        echo "PASS: partial: only the harness's skip is expected ($unexpected unexpected skips)"
    fi
fi
# an invalid pattern: one error, before any section
if run invalid 2 FFMPEG_READ_TEST_STRICT=1 'FFMPEG_READ_TEST_EXPECTED_SKIPS=(no hap'; then
    if [ "$(count '^error: FFMPEG_READ_TEST_EXPECTED_SKIPS is not a valid' invalid)" -ne 1 ] ||
        [ "$(count '^SKIPPED' invalid)" -ne 0 ]; then
        echo "FAIL: invalid: no single error before the sections"
        rc=1
    else
        echo "PASS: invalid: an invalid pattern is an error (exit status 2)"
    fi
fi
# the parts: together, the sections of the whole run, each once
parts=$(sed -n 's/^if part \([a-z0-9-][a-z0-9-]*\); then$/\1/p' "$here/run_ffmpeg_read_test.sh")
total=0
for p in $parts; do
    # a part whose check can not run at all exits with status 77, a ctest skip: hevc-alpha, without an HEVC encoder
    # that writes an alpha layer (#642)
    expected=0
    [ "$p" != hevc-alpha ] || expected=77
    if run "part-$p" "$expected" -- "$p"; then
        total=$((total + $(count '^SKIPPED: ' "part-$p")))
    fi
done
if [ -z "$parts" ] || [ "$total" -ne "$(count '^SKIPPED: ' default)" ]; then
    echo "FAIL: parts: $total SKIPPED lines in the parts (${parts//$'\n'/ }), $(count '^SKIPPED: ' default) in the whole run"
    rc=1
else
    echo "PASS: parts: $(echo "$parts" | wc -l | tr -d ' ') parts, $total sections not run, as in the whole run"
fi
# hevc-alpha in strict mode (#642): its skip fails the part unless it is expected, and an expected one is a ctest skip
if run part-hevc-alpha-strict 1 FFMPEG_READ_TEST_STRICT=1 -- hevc-alpha; then
    echo "PASS: part-hevc-alpha-strict: an unexpected skip fails the part (exit status 1)"
fi
if run part-hevc-alpha-expected 77 FFMPEG_READ_TEST_STRICT=1 \
    'FFMPEG_READ_TEST_EXPECTED_SKIPS=^no HEVC encoder of the ffmpeg CLI writes an alpha layer' -- hevc-alpha; then
    echo "PASS: part-hevc-alpha-expected: an expected skip exits with status 77 (a ctest skip)"
fi
# the expected failures: run_xfail NAME EXPECTED_STATUS LINE [VAR=VALUE...]: the part dnxhr-10bit must exit with
# EXPECTED_STATUS, with LINE (an extended regular expression, empty: no XFAIL, XPASS or unexpected-XFAIL line)
run_xfail() {
    local name="$1" expected="$2" line="$3" got
    shift 3
    run "$name" "$expected" "$@" -- dnxhr-10bit || return 0
    got=$(grep -E '^(NOTE: XFAIL|FAIL: XPASS|FAIL: unexpected XFAIL)' "$work/$name.log" || true)
    if { [ -z "$line" ] && [ -n "$got" ]; } || { [ -n "$line" ] && ! grep -Eq "$line" <<<"$got"; }; then
        echo "FAIL: $name: XFAIL lines: '${got//$'\n'/ | }', expected '$line'"
        rc=1
    else
        echo "PASS: $name: exit status $expected${line:+, $line}"
    fi
}
listed=FFMPEG_READ_TEST_EXPECTED_XFAILS=dnxhr-10bit-white
run_xfail xfail 0 '^NOTE: XFAIL \(dnxhr-10bit-white\)' STUB_DNXHR_STATUS=3
run_xfail xfail-listed 0 '^NOTE: XFAIL \(dnxhr-10bit-white\)' STUB_DNXHR_STATUS=3 FFMPEG_READ_TEST_STRICT=1 "$listed"
run_xfail xfail-unexpected 1 '^FAIL: unexpected XFAIL' STUB_DNXHR_STATUS=3 FFMPEG_READ_TEST_STRICT=1
run_xfail pass 0 '' FFMPEG_READ_TEST_STRICT=1
run_xfail xpass 1 '^FAIL: XPASS \(dnxhr-10bit-white\)' FFMPEG_READ_TEST_STRICT=1 "$listed"
run_xfail fail-listed 1 '' STUB_DNXHR_STATUS=1 FFMPEG_READ_TEST_STRICT=1 "$listed"
if run unknown-part 2 -- no-such-part; then
    if [ "$(count '^usage: ' unknown-part)" -ne 1 ]; then
        echo "FAIL: unknown-part: no usage line"
        rc=1
    else
        echo "PASS: unknown-part: an unknown part is an error (exit status 2)"
    fi
fi
if run bad-timeout 2 FFMPEG_READ_TEST_COMMAND_TIMEOUT=5m; then
    if [ "$(count '^error: FFMPEG_READ_TEST_COMMAND_TIMEOUT=' bad-timeout)" -ne 1 ]; then
        echo "FAIL: bad-timeout: no error line"
        rc=1
    else
        echo "PASS: bad-timeout: a time limit that is not a number of seconds is an error (exit status 2)"
    fi
fi
exit "$rc"
