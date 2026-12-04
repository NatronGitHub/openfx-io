#!/bin/bash
# Make a Linux testing bundle self-contained, and check it (the linux and linux-natron jobs of ci.yml):
#
#   make_linux_testing_bundle.sh <binary directory of the bundle> <search directories...>
#
# Run from the source directory, after the CMake build (build/CMakeCache.txt gives linuxCheckBundle.sh), with the
# OFX_ABI_* limits of linuxCheckBundle.sh and DESKTOP_LIBS_RE in the environment, and with natron-licences (at the
# root of the source directory), the checkout of Natron's collect_bundled_licenses.sh (NATRON_LICENCES_COMMIT in
# ci.yml); NATRON_SDK_HOME: Natron's Linux SDK (/opt/Natron-sdk), if the libraries come from it. <binary directory>
# is <dir>/IO.ofx.bundle/Contents/Linux-x86-64.
# Writes IO.manifest and bundle-sources.txt in the current directory.
# 1. find_and_copy_deps.py copies the libraries of IO.ofx, found in the search directories, into the bundle, except the
#    system libraries (see find_and_copy_deps.py and "Linux runtime requirements" in README.md);
# 2. Natron's collect_bundled_licenses.sh copies their licences (their Ubuntu or Rocky Linux packages' licence files,
#    Natron's licence texts of the components of Natron's Linux SDK, and those of the libraries that CI builds) into
#    Contents/Resources/Licenses (-s: a missing licence fails);
# 3. IO.ofx gets the rpath $ORIGIN, and so does every copied library that has an rpath (e.g. the /opt/Natron-sdk/lib
#    of the SDK's libraries, or a RUNPATH of an Ubuntu library): the bundled libraries are all in the directory of
#    IO.ofx;
# 4. linuxCheckBundle.sh: no system library may be bundled (--no-needed: the copied libraries find their dependencies
#    in the system), and neither may the desktop libraries (X11..., DESKTOP_LIBS_RE, the sonames of the system's
#    library directory: /usr/lib/x86_64-linux-gnu on Ubuntu, /usr/lib64 on Rocky Linux);
# 5. check_bundled_licenses.sh: every bundled library comes with its licence (#272).

set -euo pipefail

if [ $# -lt 1 ]; then
  echo "usage: $0 <binary directory of the bundle> <search directories...>" >&2
  exit 2
fi
bindir=$1
shift
here=$(dirname "$0")
contents=$(dirname "$bindir")
licdir=$contents/Resources/Licenses
# the directory that contains IO.ofx.bundle
plugins=$(dirname "$(dirname "$contents")")

python3 "$here/find_and_copy_deps.py" --manifest=IO.manifest --sources=bundle-sources.txt "$bindir/IO.ofx" "$bindir" "$@"
bash "$here/../../natron-licences/.github/workflows/collect_bundled_licenses.sh" -s -f bundle-sources.txt linux \
  "$(dirname "$contents")" ${NATRON_SDK_HOME:+"$NATRON_SDK_HOME"}
# shellcheck disable=SC2016 # $ORIGIN is for the dynamic loader
patchelf --force-rpath --set-rpath '$ORIGIN' "$bindir/IO.ofx"
# (every bundled library is in the directory of IO.ofx: an rpath of $ORIGIN alone is right for all of them)
for f in "$bindir"/*; do
  case "$f" in *.ofx) continue ;; esac
  # shellcheck disable=SC2016
  [ -z "$(patchelf --print-rpath "$f")" ] || patchelf --set-rpath '$ORIGIN' "$f"
done

syslibdir=/usr/lib/x86_64-linux-gnu
test -d "$syslibdir" || syslibdir=/usr/lib64
# (grep || true: if nothing matches, the check below says so)
desktop=$(find "$syslibdir" -maxdepth 1 -printf '%f\n' | { grep -E "$DESKTOP_LIBS_RE" || true; } | sort | tr '\n' ' ')
[[ " $desktop " == *" libX11.so.6 "* && " $desktop " == *" libxcb.so.1 "* ]] ||
  { echo "no X11 libraries in DESKTOP_LIBS_RE's list: $desktop"; exit 1; }
check=$(sed -n 's/^OFX_LINUX_CHECK_BUNDLE:FILEPATH=//p' build/CMakeCache.txt)
test -n "$check" || { echo "OFX_LINUX_CHECK_BUNDLE is not in build/CMakeCache.txt"; exit 1; }
OFX_ABI_SYSTEM_LIBS="$desktop" "$check" -v --no-needed "$plugins"

bash "$here/check_bundled_licenses.sh" "$bindir" "$licdir"
