#!/bin/bash
# The corresponding source of the Ubuntu libraries of a testing bundle (ci.yml's linux-ubuntu24 job), as the -f lines
# of Natron's tools/license/source-archive.sh collect ("<name><TAB><sha256><TAB><urls><TAB><size>"): the files of the
# Debian source package of each library (its .dsc, and its orig and debian tarballs), which source-archive.sh can't
# list itself (it maps no Linux library to a package):
#
#   debian_sources.sh <LIBRARIES.txt> [<package>...]
#       <LIBRARIES.txt>: the bundle's Contents/Resources/Licenses/LIBRARIES.txt ("<library> <package> <version>"
#       lines, written by Natron's collect_bundled_licenses.sh, the package being the Debian binary package that owns
#       the library, at its installed version); <package>: a package of that list whose source is listed otherwise
#       (the libraries that CI builds from upstream tarballs: FFmpeg, OpenColorIO...). Every other library must be a
#       Debian package's, installed at the version that LIBRARIES.txt gives: else it fails, naming the library. Each
#       binary package gives its source package and version (dpkg-query ${source:Package} ${source:Version}), whose
#       files are those of its record in the deb-src indexes (apt-cache showsrc, from the indexes that apt has checked
#       against the archive's signature: deb-src must be enabled, and apt-get update run). It fails if a source package
#       has no record at that version.
#   debian_sources.sh --lines <source package> <version>
#       The -f lines of that source package at that version, from the Sources records ("Package:", "Version:",
#       "Directory:", "Checksums-Sha256:" fields; apt-cache showsrc's output, or a Sources index) on the standard input
#       (tested on a stanza of archive.ubuntu.com's Sources index).
#
# Each file is named Ubuntu/<Directory>/<file> under Third_Party/Sources (Ubuntu/pool/universe/x/x264/...), as in the
# archive, and has two URLs: the archive's pool (https://archive.ubuntu.com/ubuntu/), which keeps a version until it is
# superseded, and Launchpad's +sourcefiles, which keeps every published version. A file name with a character that
# source-archive.sh doesn't take in a name (a Debian version with "~") fails, naming it.

set -euo pipefail
export LC_ALL=C

readonly ARCHIVE=https://archive.ubuntu.com/ubuntu
readonly LAUNCHPAD=https://launchpad.net/ubuntu/+archive/primary/+sourcefiles

# lines SOURCE VERSION: the -f lines of SOURCE at VERSION, from the Sources records on stdin; status 1 if none
lines() {
    awk -v src="$1" -v ver="$2" -v archive="$ARCHIVE" -v lp="$LAUNCHPAD" '
        function flush(  i, enc) {
            if (pkg == src && version == ver && dir != "" && nf > 0) {
                # (the version in a URL path: the ":" of an epoch as %3A)
                enc = ver; gsub(/:/, "%3A", enc)
                for (i = 1; i <= nf; i++) {
                    # (the same version in several pockets, e.g. -updates and -security: one record each)
                    if (fname[i] in done) continue
                    done[fname[i]] = 1
                    if (fname[i] !~ /^[A-Za-z0-9_+-][A-Za-z0-9._+-]*$/) { bad = bad " " fname[i]; continue }
                    printf "Ubuntu/%s/%s\t%s\t%s/%s/%s %s/%s/%s/%s\t%s\n", dir, fname[i], fsha[i],
                        archive, dir, fname[i], lp, src, enc, fname[i], fsize[i]
                    if (fname[i] ~ /\.dsc$/) dsc = 1
                }
                found = 1
            }
            pkg = version = dir = ""; nf = 0; insha = 0
        }
        /^$/ { flush(); next }
        /^[^ \t]/ { insha = 0 }
        /^Package: / { pkg = $2 }
        /^Version: / { version = $2 }
        /^Directory: / { dir = $2 }
        /^Checksums-Sha256:/ { insha = 1; next }
        insha && /^ / { nf++; fsha[nf] = $1; fsize[nf] = $2; fname[nf] = $3 }
        END {
            flush()
            e = "debian_sources.sh: " src " " ver
            if (bad != "") { print e ": file names that source-archive.sh refuses:" bad > "/dev/stderr"; exit 2 }
            if (!found) {
                print "debian_sources.sh: no Sources record of " src " " ver " (is deb-src enabled, and apt-get" \
                    " update run? A version superseded since it was installed has no record either: upgrade it)" \
                    > "/dev/stderr"
                exit 1
            }
            if (!dsc) { print e ": no .dsc in its record" > "/dev/stderr"; exit 1 }
        }'
}

main() {
    if [ "${1:-}" = --lines ]; then
        [ $# -eq 3 ] || { echo "usage: $0 --lines <source package> <version> < Sources records" >&2; exit 2; }
        lines "$2" "$3"
        return
    fi
    [ $# -ge 1 ] && [ -f "$1" ] || { echo "usage: $0 <LIBRARIES.txt> [<package>...]" >&2; exit 2; }
    local index=$1
    shift
    local covered=" $* " work bad=0 lib pkg version installed src ver
    work=$(mktemp -d)
    # shellcheck disable=SC2064 # expanded now: work is local
    trap "rm -rf '$work'" EXIT
    while read -r lib pkg version _; do
        [ -n "$lib" ] || continue
        case $covered in *" $pkg "*) continue ;; esac
        # (a library without a Debian package: collect_bundled_licenses.sh's "-" version, or its none or
        # natron-components package; one version per line, so that a package of two architectures fails clearly)
        installed=$(dpkg-query -W -f '${Version}\n' "$pkg" 2> /dev/null | sort -u | paste -sd ' ' - || true)
        if [ "$version" = - ] || [ -z "$installed" ]; then
            echo "debian_sources.sh: $lib ($pkg) is from no Debian package," \
                "nor from a package whose source is listed otherwise" >&2
            bad=1; continue
        fi
        if [ "$installed" != "$version" ]; then
            echo "debian_sources.sh: $lib: $pkg is installed at $installed, not $version (LIBRARIES.txt)" >&2
            bad=1; continue
        fi
        dpkg-query -W -f '${source:Package} ${source:Version}\n' "$pkg" >> "$work/sources"
    done < "$index"
    [ "$bad" = 0 ] || exit 1
    [ -s "$work/sources" ] || { echo "debian_sources.sh: no Debian package in $index" >&2; exit 1; }
    # (the while loop runs in a subshell: its "exit 1" ends only the loop, and pipefail makes it the script's status;
    # the lines printed before a failure are partial, and ci.yml fails the step, so they are never used)
    sort -u "$work/sources" | while read -r src ver; do
        # (apt's own errors kept, e.g. "You must put some 'deb-src' URIs in your sources.list")
        apt-cache showsrc --only-source "$src" > "$work/records" || true
        lines "$src" "$ver" < "$work/records" || exit 1
    done | sort -u
}

main "$@"
