#!/bin/bash
# Check that every library of a testing bundle comes with its licence (#272): each file of the bundle's binary
# directory, except the plug-in (*.ofx), must be listed in <licence directory>/LIBRARIES.txt (lines
# "<library> <package> ...", written by Natron's collect_bundled_licenses.sh), and <licence directory>/<package> must
# contain a licence file. The package manager's information (PACKAGE-INFO.txt: pacman, dpkg or rpm; PORT-INFO.txt:
# MacPorts) doesn't count. Natron's licence texts of the package's component, which collect_bundled_licenses.sh
# copies for a package without licence files, do, and every file that the info file's "Licence texts (Natron's
# tools/license/components): <component>: <files>" line names must be there (a second check of the collector's
# copies).
# The only exceptions are the packages of NO_LICENCE_FILE_PACKAGES, which install no licence file and whose component
# Natron's lists don't have: they have only their licence names (the info file) and the generic SPDX texts of these
# licences (the spdx/ files that the info file's "Licence texts (SPDX):" line lists, which must exist).
# (collect_bundled_licenses.sh -s fails on a library without any licence text, and on a common licence that a Debian
# copyright file refers to and that doesn't exist.)
#
#   check_bundled_licenses.sh <binary directory of the bundle> <licence directory>

set -euo pipefail

# The packages that install no licence file and whose libraries Natron's tools/license/bundled-libraries.txt doesn't
# list: MSYS2 (UCRT64) packages, without their mingw-w64-ucrt-x86_64- prefix (checked against MSYS2's ucrt64.files
# database; the windows job's bundle of run 47166183814, with Natron cbeb267c's script), or MacPorts ports
# (none today). A new one fails the check: add it here only after checking that its licence is in its info file, or
# better, have its library added to Natron's bundled-libraries.txt and bump NATRON_CI_COMMIT. One that installs
# licence files again gets a warning annotation, and is removed from the list (lz4 since its 1.11.1-3 package, weekly
# run 49009912248).
NO_LICENCE_FILE_PACKAGES="gmp gnutls libssh nettle p11-kit ptex rtmpdump"

if [ $# -ne 2 ]; then
  echo "usage: $0 <binary directory of the bundle> <licence directory>" >&2
  exit 2
fi
bindir=$1
licdir=$2
test -d "$bindir" || { echo "$bindir is not a directory" >&2; exit 2; }
index=$licdir/LIBRARIES.txt
known=" $NO_LICENCE_FILE_PACKAGES "

fail=0
n=0
names_only=""
for f in "$bindir"/*; do
  lib=$(basename "$f")
  case "$lib" in *.ofx) continue ;; esac
  n=$((n + 1))
  pkg=$(awk -v l="$lib" '$1 == l {print $2; exit}' "$index" 2> /dev/null || true)
  if [ -z "$pkg" ]; then
    echo "error: $lib is bundled, but not in $index"
    fail=1
    continue
  fi
  base=${pkg#mingw-w64-*x86_64-}
  info=
  for i in PACKAGE-INFO.txt PORT-INFO.txt; do
    if [ -f "$licdir/$pkg/$i" ]; then info=$licdir/$pkg/$i; fi
  done
  # the component texts that the info file names ("<component>: <files>"; the component's name has no ": ")
  if [ -n "$info" ]; then
    listed=$(sed -n "s/^Licence texts (Natron's tools\/license\/components): //p" "$info")
    for t in ${listed:+${listed##*: }} ${listed:+README.md}; do
      test -f "$licdir/$pkg/$t" || { echo "error: $licdir/$pkg/$t, which $info lists, doesn't exist"; fail=1; }
    done
  fi
  if [ -n "$(find "$licdir/$pkg" -type f ! -name PACKAGE-INFO.txt ! -name PORT-INFO.txt 2> /dev/null | head -1)" ]; then
    echo "  $lib: $pkg"
    if [[ "$known" == *" $base "* ]]; then
      msg="$pkg has licence files now: remove $base from NO_LICENCE_FILE_PACKAGES in $0"
      echo "warning: $msg"
      # (an annotation in GitHub Actions, where a plain line in the log goes unseen)
      if [ -n "${GITHUB_ACTIONS:-}" ]; then echo "::warning::$msg"; fi
    fi
  elif [[ "$known" == *" $base "* ]] && [ -n "$info" ]; then
    texts=$(sed -n 's/^Licence texts (SPDX)://p' "$info")
    echo "  $lib: $pkg (licence names only, in $(basename "$info"); texts:${texts:- missing})"
    if [ -z "$texts" ] || [ "$texts" = " none" ]; then
      echo "error: $info lists no SPDX licence text (\"Licence texts (SPDX):\" line)"
      fail=1
    else
      for t in $texts; do
        test -f "$licdir/$t" || { echo "error: $licdir/$t (of $pkg) doesn't exist"; fail=1; }
      done
      [[ " $names_only " == *" $pkg "* ]] || names_only+=" $pkg"
    fi
  else
    echo "error: $lib is bundled (package $pkg), but $licdir/$pkg has no licence file"
    fail=1
  fi
done
test "$n" -gt 0 || { echo "error: no library in $bindir: nothing was checked" >&2; exit 1; }

if [ "$fail" != 0 ]; then
  echo "error: some of the $n bundled libraries have no licence (see Natron's collect_bundled_licenses.sh)"
  exit 1
fi
packages=$(awk '{print $2}' "$index" | sort -u | wc -l)
k=$(wc -w <<< "$names_only")
echo "== OK: the $n bundled libraries ($((packages)) packages) have their licences in $licdir"
echo "  $((k)) packages have only their licence names (their info file) and their generic SPDX texts" \
  "(spdx/):${names_only:- none}"
