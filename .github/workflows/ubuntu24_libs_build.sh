#!/bin/bash
# Build FFmpeg, OpenColorIO and OpenImageIO for the ubuntu_24 testing bundle (ci.yml's linux-ubuntu24 job), against
# Ubuntu 24.04's libraries:
#
#   ubuntu24_libs_build.sh <root> <Natron checkout>
#
# Ubuntu 24.04's FFmpeg, OpenColorIO (2.1) and OpenImageIO (2.4) are older than the plug-ins' minimums (FFmpeg 8.0.1,
# OpenColorIO 2.5, OpenImageIO 2.5.3). Their versions and checksums are this script's: FFmpeg 9.0.2, OpenColorIO
# 2.6.0 and OpenImageIO 3.1.17.0 (Natron's Linux SDK at NATRON_CI_COMMIT in ci.yml has FFmpeg 9.1 and OpenImageIO
# 3.2.3: tools/jenkins/include/scripts/pkg/ffmpeg.sh, opencolorio.sh and openimageio.sh); FFmpeg gets the SDK's
# patches, from <Natron checkout> (tools/jenkins/include/patches/FFmpeg); every other library is Ubuntu's (the -dev
# packages of UBUNTU24_LIBS_DEPS in ci.yml). So this bundle differs from the rocky9 one:
# - in the libraries that a host built on Ubuntu has already loaded in its own version: FFmpeg has no librsvg (which
#   brings pango, cairo, fontconfig and GLib: the SDK's pangoft2 needs FcConfigSetDefaultSubstitute, which Ubuntu
#   24.04's fontconfig 2.15 lacks), no libharfbuzz (which brings GLib; it is only used by the drawtext filter) and no
#   libtheora (Ubuntu's libtheoradec and libtheoraenc link cairo, for the decoder's telemetry; FFmpeg's own decoder
#   reads Theora, so only the Theora encoder is missing), and
#   OpenImageIO uses Ubuntu's libpng (the SDK's uses png_get_cICP and png_set_cICP, which Ubuntu 24.04's libpng 1.6.43
#   lacks);
# - in the other libraries, which are Ubuntu 24.04's versions, e.g. OpenEXR 3.1.5 and LibRaw 0.21.2 (the SDK has 3.5
#   and 0.22: no HTJ2K EXR compression, fewer RAW cameras), and in OpenImageIO's formats: no JPEG XL (Ubuntu 24.04's
#   libjxl is 0.7) and no HEIF (libheif would bring its codecs).
# FFmpeg has the SDK's other external libraries (--disable-autodetect: nothing else that the runner happens to have).
#
# Each library is installed into its own prefix, <root>/FFmpeg, <root>/OpenColorIO and <root>/OpenImageIO, with
# CMAKE_INSTALL_LIBDIR lib, and with its licence files (and those of the sources built into it) in the only directory
# of <prefix>/share/licenses, where Natron's collect_bundled_licenses.sh finds them. OpenColorIO's pystring and
# minizip-ng, and OpenImageIO's fmt and robin-map, are built from checked archives into private prefixes, as in the
# SDK, instead of being downloaded by their CMake. The CI cache key contains this script's hash, NATRON_CI_COMMIT and
# the versions of the UBUNTU24_LIBS_DEPS packages: anything else that changes the build belongs here.
#
# Run from any directory: the sources are downloaded (and checked against their SHA-256) and built in a temporary
# directory, with CMAKE_BUILD_PARALLEL_LEVEL jobs (default: one per processor); the CMake builds use Ninja (ninja
# must be in PATH).

set -euo pipefail

if [ $# -ne 2 ]; then
    echo "usage: $0 <root> <Natron checkout>" >&2
    exit 2
fi
mkdir -p "$1"
root=$(cd "$1" && pwd)
patches=$(cd "$2" && pwd)/tools/jenkins/include/patches/FFmpeg
test -d "$patches" || { echo "$0: $patches not found" >&2; exit 2; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-$(getconf _NPROCESSORS_ONLN)}

# fetch <name> <url> <SHA-256>: download the archive url, check it, and unpack it into $work/<name>, which src is set to
fetch() {
    local archive="$work/$1.archive"
    curl -fsSL --retry 3 --retry-all-errors -o "$archive" "$2"
    echo "$3  $archive" | sha256sum -c -
    src="$work/$1"
    mkdir "$src"
    tar -xf "$archive" -C "$src" --strip-components=1
}

# licences <name> <files...>: install the licence files into <root>/<name>/share/licenses/<name>
licences() {
    local name=$1
    shift
    mkdir -p "$root/$name/share/licenses/$name"
    cp "$@" "$root/$name/share/licenses/$name/"
}

cmake_build() {
    cmake -S "$1" -B "$1/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON "${@:2}"
    cmake --build "$1/build" -j"$jobs"
    cmake --install "$1/build"
}

# FFmpeg 9.0.2 with the SDK's two patches (the 10-bit simple IDCT saturation, and the dnxhd encoder's 16-bit
# mb_qscale), a GPL build as the SDK's ffmpeg-gpl2; the patches come from the SDK's FFmpeg 9.1 tree and must still apply
# to 9.0.2
fetch ffmpeg https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz 8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e
(
    cd "$src"
    patch -p0 -i "$patches/patch-libavcodec-simple_idct10-saturate.diff"
    patch -p0 -i "$patches/patch-libavcodec-dnxhdenc-mb_qscale.diff"
    # (the SDK's options, without --enable-librsvg, --enable-libharfbuzz and --enable-libtheora, see above)
    ./configure --prefix="$root/FFmpeg" --libdir="$root/FFmpeg/lib" --enable-shared --disable-static --disable-programs \
        --disable-doc --disable-autodetect --enable-gpl --enable-zlib --enable-libmp3lame --enable-libvorbis \
        --enable-libopus --enable-libopenh264 --enable-libopenjpeg --enable-libsnappy \
        --enable-libmodplug --enable-libvpx --enable-libsoxr --enable-libspeex --enable-lzma --enable-libaom \
        --enable-libdav1d --enable-lcms2 --enable-libwebp --enable-libx264 --enable-libx265 --enable-libxvid --disable-debug
    make -j"$jobs"
    make install
)
licences FFmpeg "$src"/LICENSE.md "$src"/COPYING.*

# OpenColorIO 2.6.0 (Ubuntu's expat, yaml-cpp, Imath and zlib), with pystring 1.1.4 and minizip-ng 4.2.2 built into it
ext="$work/ocio-ext"
fetch pystring https://github.com/imageworks/pystring/archive/v1.1.4.tar.gz 49da0fe2a049340d3c45cce530df63a2278af936003642330287b68cefd788fb
pystring=$src
fetch minizip https://github.com/zlib-ng/minizip-ng/archive/4.2.2.tar.gz 71af7b9799856d8b03619df3949e9c1be9703f8de0795af71399ba283cb27aac
minizip=$src
fetch opencolorio https://github.com/AcademySoftwareFoundation/OpenColorIO/archive/v2.6.0.tar.gz 784ac37bde5b9c6e5dc15f23d1235bd1452d376cdc03627d6d6dd310f375a735
# (OpenColorIO's own CMakeLists.txt for pystring, as its Installpystring.cmake)
cp "$src/share/cmake/projects/Buildpystring.cmake" "$pystring/CMakeLists.txt"
cmake_build "$pystring" -DCMAKE_CXX_STANDARD=17 -DCMAKE_INSTALL_PREFIX="$ext" -DCMAKE_INSTALL_LIBDIR=lib
# (the options of OpenColorIO's Installminizip-ng.cmake)
cmake_build "$minizip" -DCMAKE_INSTALL_PREFIX="$ext" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF \
    -DMZ_OPENSSL=OFF -DMZ_LIBBSD=OFF -DMZ_BUILD_TESTS=OFF -DMZ_COMPAT=OFF -DMZ_BZIP2=OFF -DMZ_LZMA=OFF -DMZ_LIBCOMP=OFF \
    -DMZ_ZSTD=OFF -DMZ_PPMD=OFF -DMZ_PKCRYPT=OFF -DMZ_WZAES=OFF -DMZ_SIGNING=OFF -DMZ_ZLIB=ON -DMZ_ICONV=OFF \
    -DMZ_FETCH_LIBS=OFF -DMZ_FORCE_FETCH_LIBS=OFF
# OCIO_INSTALL_EXT_PACKAGES=NONE: never download anything at configure or build time
cmake_build "$src" -DCMAKE_CXX_STANDARD=17 -DCMAKE_INSTALL_PREFIX="$root/OpenColorIO" -DCMAKE_INSTALL_LIBDIR=lib \
    -DOCIO_BUILD_SHARED=ON -DOCIO_BUILD_STATIC=OFF -DOCIO_BUILD_APPS=OFF -DOCIO_BUILD_NUKE=OFF -DOCIO_BUILD_PYTHON=OFF \
    -DOCIO_BUILD_TESTS=OFF -DOCIO_BUILD_GPU_TESTS=OFF -DOCIO_BUILD_DOCS=OFF -DOCIO_BUILD_OPENFX=OFF \
    -DOCIO_INSTALL_EXT_PACKAGES=NONE -Dpystring_ROOT="$ext" -Dminizip-ng_ROOT="$ext" -DFETCHCONTENT_FULLY_DISCONNECTED=ON
licences OpenColorIO "$src/LICENSE" "$src/THIRD-PARTY.md"
cp "$pystring/LICENSE" "$root/OpenColorIO/share/licenses/OpenColorIO/LICENSE.pystring"
cp "$minizip/LICENSE" "$root/OpenColorIO/share/licenses/OpenColorIO/LICENSE.minizip-ng"

# OpenImageIO 3.1.17.0 (Ubuntu's OpenEXR, Imath, libtiff, libjpeg-turbo, libpng, libwebp, OpenJPEG, giflib, FreeType
# and LibRaw), with fmt 12.1.0 (copied into its headers) and robin-map 1.4.0 (used internally). Its tools too:
# oiiotool writes the EXR window files of tests/hostdemo/run.sh. USE_<PKG>=OFF: the SDK's other options (no FFmpeg,
# OpenCV, OpenVDB...), and no JPEG XL or HEIF (see above), so
# that what the cached library links doesn't depend on what the runner happens to have; OpenImageIO_REQUIRED_DEPS:
# the formats it must have. The rpath: its own and OpenColorIO's prefixes (for oiiotool; the bundle gets $ORIGIN).
ext="$work/oiio-ext"
fetch fmt https://github.com/fmtlib/fmt/archive/12.1.0.tar.gz ea7de4299689e12b6dddd392f9896f08fb0777ac7168897a244a6d6085043fea
fmt=$src
fetch robinmap https://github.com/Tessil/robin-map/archive/v1.4.0.tar.gz 7930dbf9634acfc02686d87f615c0f4f33135948130b8922331c16d90a03250c
robinmap=$src
fetch openimageio https://github.com/AcademySoftwareFoundation/OpenImageIO/archive/v3.1.17.0.tar.gz 92a26c0af4ffc6676d72d9dfe0e991eb45fdf3192abee3d0855a24d6c721b013
cmake_build "$fmt" -DCMAKE_INSTALL_PREFIX="$ext" -DCMAKE_INSTALL_LIBDIR=lib -DFMT_DOC=OFF -DFMT_TEST=OFF
cmake_build "$robinmap" -DCMAKE_INSTALL_PREFIX="$ext"
cmake_build "$src" -DCMAKE_CXX_STANDARD=17 -DCMAKE_INSTALL_PREFIX="$root/OpenImageIO" -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_INSTALL_RPATH="$root/OpenImageIO/lib;$root/OpenColorIO/lib" \
    -DOpenImageIO_BUILD_MISSING_DEPS= -DOpenImageIO_BUILD_LOCAL_DEPS= -DOpenColorIO_ROOT="$root/OpenColorIO" \
    -Dfmt_ROOT="$ext" -DRobinmap_ROOT="$ext" -DOpenImageIO_REQUIRED_DEPS="PNG;Freetype;GIF;LibRaw;OpenJPEG;WebP" \
    -DOIIO_BUILD_TESTS=OFF -DOIIO_BUILD_TOOLS=ON -DUSE_PYTHON=OFF -DUSE_QT=OFF -DUSE_FFMPEG=OFF -DUSE_OPENCV=OFF \
    -DUSE_OPENSSL=OFF -DUSE_TBB=OFF -DUSE_DCMTK=OFF -DUSE_PTEX=OFF -DUSE_OPENVDB=OFF -DUSE_LIBUHDR=OFF -DUSE_NUKE=OFF \
    -DUSE_JXL=OFF -DUSE_LIBHEIF=OFF -DUSE_OPENJPH=OFF -DBUILD_DOCS=OFF -DINSTALL_DOCS=OFF -DINSTALL_FONTS=OFF \
    -DSTOP_ON_WARNING=OFF
licences OpenImageIO "$src/LICENSE.md" "$src/THIRD-PARTY.md"
cp "$fmt/LICENSE" "$root/OpenImageIO/share/licenses/OpenImageIO/LICENSE.fmt"
cp "$robinmap/LICENSE" "$root/OpenImageIO/share/licenses/OpenImageIO/LICENSE.robin-map"

# Natron's collect_bundled_licenses.sh takes the only directory of each prefix's share/licenses
for name in FFmpeg OpenColorIO OpenImageIO; do
    n=$(find "$root/$name/share/licenses" -mindepth 1 -maxdepth 1 | wc -l)
    [ "$n" = 1 ] || { echo "$0: $root/$name/share/licenses has $n entries, not one" >&2; exit 1; }
done
