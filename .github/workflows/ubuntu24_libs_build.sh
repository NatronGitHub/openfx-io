#!/bin/bash
# Build FFmpeg, OpenColorIO, libjxl and OpenImageIO for the ubuntu_24 testing bundle (ci.yml's linux-ubuntu24 job),
# against Ubuntu 24.04's libraries:
#
#   ubuntu24_libs_build.sh <root> <Natron checkout>
#
# Ubuntu 24.04's FFmpeg, OpenColorIO (2.1) and OpenImageIO (2.4) are older than the plug-ins' minimums (FFmpeg 8.0.1,
# OpenColorIO 2.5, OpenImageIO 2.5.3), and its libjxl (0.7) is older than OpenImageIO's (0.10.1). They are built in the
# versions of Natron's Linux SDK at NATRON_CI_COMMIT in ci.yml (tools/jenkins/include/scripts/pkg/ffmpeg.sh,
# opencolorio.sh, libjxl.sh, highway.sh and openimageio.sh), with the same checksums: FFmpeg 9.1, OpenColorIO 2.6.0,
# libjxl 0.13.0 with highway 1.4.0, and OpenImageIO 3.2.3.0 (https://github.com/NatronGitHub/Natron/issues/2770), and
# with the SDK's patches, from <Natron checkout> (tools/jenkins/include/patches/FFmpeg and OpenImageIO/3.2); every other
# library is Ubuntu's (the -dev packages of UBUNTU24_LIBS_DEPS in ci.yml), libjxl's brotli and Little CMS included. So
# this bundle differs from the rocky9 one:
# - in the libraries that a host built on Ubuntu has already loaded in its own version: FFmpeg has no librsvg (which
#   brings pango, cairo, fontconfig and GLib: the SDK's pangoft2 needs FcConfigSetDefaultSubstitute, which Ubuntu
#   24.04's fontconfig 2.15 lacks) and no libtheora (Ubuntu's libtheoradec and libtheoraenc link cairo, for the
#   decoder's telemetry; FFmpeg's own decoder reads Theora, so only the Theora encoder is missing), and
#   OpenImageIO uses Ubuntu's libpng 1.6.43, which has no cICP chunk (OpenImageIO's PNG plug-in then reads and writes
#   no CICP attribute: its png_get_cICP and png_set_cICP calls are under PNG_cICP_SUPPORTED);
# - in the other libraries, which are Ubuntu 24.04's versions, e.g. OpenEXR 3.1.5, LibRaw 0.21.2 and libvpl 2023.3.0
#   (the SDK has 3.5, 0.22 and 2.17.0: no HTJ2K EXR compression, fewer RAW cameras), and in OpenImageIO's formats: no
#   HEIF (libheif would bring its codecs), no HTJ2K JPEG 2000 (OpenJPH) and no Ultra HDR JPEG (libultrahdr), so the
#   SDK's patch for Ultra HDR colour spaces (oiio-3.2.3-jpeg-uhdr-colorspace.patch) is not applied;
# - in highway: the SDK ships a shared libhwy, but here it is built static into libjxl, so that it can't meet Ubuntu
#   24.04's highway 1.0.7, whose library has the same soname, libhwy.so.1, and which a host built on Ubuntu may have
#   loaded (through its own libjxl 0.7): the bundle's libjxl would then get it instead of 1.4.0. libjxl itself has
#   its own soname (libjxl.so.0.13, Ubuntu's is libjxl.so.0.7), but both export Jxl*@JXL_0, so a host that loaded
#   0.7 into its global scope could interpose them; Natron loads OFX plug-ins with RTLD_LOCAL and doesn't load libjxl
#   itself.
# FFmpeg has the SDK's other external libraries (--disable-autodetect: nothing else that the runner happens to have),
# including the NVENC, AMF and QSV hardware encoders: the nv-codec-headers and AMF headers are the SDK's, libvpl is
# Ubuntu's.
#
# Each library is installed into its own prefix, <root>/FFmpeg, <root>/OpenColorIO, <root>/libjxl and
# <root>/OpenImageIO, with CMAKE_INSTALL_LIBDIR lib, and with its licence files (and those of the sources built into
# it) in the only directory of <prefix>/share/licenses, where Natron's collect_bundled_licenses.sh finds them.
# <root>/upstream-sources.txt lists every archive downloaded ("<name><TAB><SHA-256><TAB><url>", the -f file of
# Natron's tools/license/source-archive.sh collect), under the names that Natron's Linux SDK gives them (the patches
# are those of Natron's tree at NATRON_CI_COMMIT, which the bundle's SOURCES.txt lists too).
# OpenColorIO's pystring and minizip-ng, libjxl's highway (static, see above), and OpenImageIO's fmt and robin-map,
# are built from checked archives into private prefixes instead of being downloaded by their CMake. The CI cache key contains
# this script's hash, NATRON_CI_COMMIT and the versions of the UBUNTU24_LIBS_DEPS packages: anything else that changes
# the build belongs here.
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
patches=$(cd "$2" && pwd)/tools/jenkins/include/patches
for d in FFmpeg OpenImageIO/3.2; do
    test -d "$patches/$d" || { echo "$0: $patches/$d not found" >&2; exit 2; }
done

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# the corresponding source of what is built here, the -f file of Natron's source-archive.sh collect (fetch): each
# archive, under its name in Natron's Linux SDK, which has the same ones (and the patches, which are Natron's tree)
echo "# the upstream archives of ubuntu24_libs_build.sh, for Natron's tools/license/source-archive.sh collect -f" \
    > "$root/upstream-sources.txt"
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-$(getconf _NPROCESSORS_ONLN)}

# fetch <name> <file> <url> <SHA-256>: download the archive url, check it, and unpack it into $work/<name>, which src
# is set to; and record it in <root>/upstream-sources.txt, under <file>, the name of that archive in Natron's Linux SDK
fetch() {
    local archive="$work/$1.archive"
    curl -fsSL --retry 3 --retry-all-errors -o "$archive" "$3"
    echo "$4  $archive" | sha256sum -c -
    printf '%s\t%s\t%s\n' "$2" "$4" "$3" >> "$root/upstream-sources.txt"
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

# FFmpeg 9.1 with the SDK's patches (the 10-bit simple IDCT saturation, the dnxhd encoder's 16-bit mb_qscale, the
# prores_ks alpha series of #815 and the mov muxer's timecode track rate of #255), a GPL build as the SDK's
# ffmpeg-gpl2, with the SDK's nv-codec-headers 13.0.19.1 and AMF headers 1.5.3 (header-only: NVENC and AMF load the
# driver at run time) in a private prefix
ext="$work/ffmpeg-ext"
fetch nvcodec nv-codec-headers-13.0.19.1.tar.gz https://github.com/FFmpeg/nv-codec-headers/archive/n13.0.19.1.tar.gz c293161bd92dac53f2f8fab08abcd4f96773c3644a57b23c2260b4be2311ab2f
make -C "$src" PREFIX="$ext" LIBDIR=lib install
nvcodec=$src
fetch amf AMF-headers-v1.5.3.tar.gz https://github.com/GPUOpen-LibrariesAndSDKs/AMF/releases/download/v1.5.3/AMF-headers-v1.5.3.tar.gz 0f521ad98041f8001147cded4a660127f18b1c27a801a5cd691bda1fa48381be
mkdir -p "$ext/include"
cp -R "$src/AMF" "$ext/include/"
amf=$src
fetch ffmpeg ffmpeg-9.1.tar.xz https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz 1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
(
    cd "$src"
    patch -p0 -i "$patches/FFmpeg/patch-libavcodec-simple_idct10-saturate.diff"
    patch -p0 -i "$patches/FFmpeg/patch-libavcodec-dnxhdenc-mb_qscale.diff"
    # (in order, as the SDK's ffmpeg.sh; the prores_ks_vulkan fixes among them are compiled out: no Vulkan here)
    for p in 1-vulkan-overquant-align 2-vulkan-gather-size 3-vulkan-field-alpha 4-fate-alpha-tests 5-alpha-budget \
        6-alpha-estimate-runflag; do
        patch -p0 -i "$patches/FFmpeg/patch-libavcodec-prores-815-$p.diff"
    done
    patch -p0 -i "$patches/FFmpeg/patch-libavformat-movenc-tmcd-rate-255.diff"
    # (the SDK's options, without --enable-librsvg and --enable-libtheora, see above)
    PKG_CONFIG_PATH="$ext/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}" ./configure --prefix="$root/FFmpeg" \
        --libdir="$root/FFmpeg/lib" --enable-shared --disable-static --disable-programs --disable-doc \
        --extra-cflags="-I$ext/include" --disable-autodetect --enable-pthreads --enable-x86asm --enable-avfilter \
        --enable-swscale --enable-swresample --enable-zlib --enable-bzlib --enable-lzma --enable-lcms2 --enable-libaom \
        --enable-libdav1d --enable-libvpx --enable-libopenh264 --enable-libopenjpeg --enable-libsnappy --enable-libwebp \
        --enable-libmp3lame --enable-libopus --enable-libvorbis --enable-libspeex --enable-libsoxr --enable-libmodplug \
        --enable-ffnvcodec --enable-nvenc --enable-amf --enable-libvpl --disable-iconv --disable-debug \
        --enable-gpl --enable-libx264 --enable-libx265 --enable-libxvid
    # (as the SDK's ffmpeg_check_license: GPL version 2 or later, no version3 or nonfree code)
    grep -q -F '#define FFMPEG_LICENSE "GPL version 2 or later"' config.h ||
        { echo "$0: FFmpeg is not configured as GPL version 2 or later: $(grep FFMPEG_LICENSE config.h)" >&2; exit 1; }
    if grep -q -E -e '--enable-(nonfree|version3)' config.h; then
        echo "$0: FFmpeg is configured with version3 or nonfree code" >&2
        exit 1
    fi
    # (as the SDK: configure leaves out an encoder whose headers lack something, instead of failing)
    for e in H264_NVENC HEVC_NVENC AV1_NVENC H264_AMF HEVC_AMF AV1_AMF H264_QSV HEVC_QSV AV1_QSV; do
        grep -q -x "#define CONFIG_${e}_ENCODER 1" config_components.h ||
            { echo "$0: FFmpeg has no ${e} encoder" >&2; exit 1; }
    done
    make -j"$jobs"
    make install
)
licences FFmpeg "$src"/LICENSE.md "$src"/COPYING.*
# (the header tarballs have no licence file: the notices of the headers, as the SDK's share/licenses)
for h in nvEncodeAPI.h dynlink_loader.h; do
    awk '{ print } /\*\//{ exit }' "$nvcodec/include/ffnvcodec/$h"
    echo
done > "$root/FFmpeg/share/licenses/FFmpeg/LICENSE.nv-codec-headers"
awk '/^\/\//{ print; next } { exit }' "$amf/AMF/core/Version.h" > "$root/FFmpeg/share/licenses/FFmpeg/LICENSE.amf-headers"

# OpenColorIO 2.6.0 (Ubuntu's expat, yaml-cpp, Imath and zlib), with pystring 1.1.4 and minizip-ng 4.2.2 built into it
ext="$work/ocio-ext"
fetch pystring pystring-1.1.4.tar.gz https://github.com/imageworks/pystring/archive/v1.1.4.tar.gz 49da0fe2a049340d3c45cce530df63a2278af936003642330287b68cefd788fb
pystring=$src
fetch minizip minizip-ng-4.2.2.tar.gz https://github.com/zlib-ng/minizip-ng/archive/4.2.2.tar.gz 71af7b9799856d8b03619df3949e9c1be9703f8de0795af71399ba283cb27aac
minizip=$src
fetch opencolorio OpenColorIO-2.6.0.tar.gz https://github.com/AcademySoftwareFoundation/OpenColorIO/archive/v2.6.0.tar.gz 784ac37bde5b9c6e5dc15f23d1235bd1452d376cdc03627d6d6dd310f375a735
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

# libjxl 0.13.0 (OpenImageIO's JPEG XL), with the SDK's options: Ubuntu's brotli (1.1.0: libjxl needs no minimum
# version) and Little CMS (2.14, libjxl needs 2.12), highway 1.4.0 built into it (static, see above; libjxl links it
# with --exclude-libs=ALL, so it exports none of its symbols), and none of its tools, plug-ins, tests, benchmarks or
# docs. The rpath: its own prefix (libjxl needs libjxl_cms; the bundle gets $ORIGIN).
ext="$work/jxl-ext"
fetch highway highway-1.4.0.tar.gz https://github.com/google/highway/releases/download/1.4.0/highway-1.4.0.tar.gz 36f672ab48ddb3c8555e9e89e16fe400cd7d16c6eb455a1a3d0c146a63ababdc
highway=$src
cmake_build "$highway" -DCMAKE_INSTALL_PREFIX="$ext" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TESTING=OFF -DHWY_ENABLE_TESTS=OFF -DHWY_ENABLE_EXAMPLES=OFF -DHWY_ENABLE_CONTRIB=OFF
fetch libjxl libjxl-0.13.0.tar.gz https://github.com/libjxl/libjxl/archive/v0.13.0.tar.gz 24d18c9af2d1f5a17730b3f8d3f70a5c16e5ac303f5d9d5fe9dc00cf7ca82af2
cmake_build "$src" -DCMAKE_INSTALL_PREFIX="$root/libjxl" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_PREFIX_PATH="$ext" \
    -DCMAKE_INSTALL_RPATH="$root/libjxl/lib" -DBUILD_SHARED_LIBS=ON -DBUILD_TESTING=OFF \
    -DJPEGXL_FORCE_SYSTEM_BROTLI=ON -DJPEGXL_FORCE_SYSTEM_HWY=ON -DJPEGXL_FORCE_SYSTEM_LCMS2=ON -DJPEGXL_ENABLE_SKCMS=OFF \
    -DJPEGXL_ENABLE_TOOLS=OFF -DJPEGXL_ENABLE_DEVTOOLS=OFF -DJPEGXL_ENABLE_BENCHMARK=OFF -DJPEGXL_ENABLE_EXAMPLES=OFF \
    -DJPEGXL_ENABLE_DOXYGEN=OFF -DJPEGXL_ENABLE_MANPAGES=OFF -DJPEGXL_ENABLE_JNI=OFF -DJPEGXL_ENABLE_SJPEG=OFF \
    -DJPEGXL_ENABLE_OPENEXR=OFF -DJPEGXL_ENABLE_PLUGINS=OFF -DJPEGXL_ENABLE_VIEWERS=OFF -DJPEGXL_ENABLE_FUZZERS=OFF \
    -DJPEGXL_ENABLE_TCMALLOC=OFF -DJPEGXL_BUNDLE_LIBPNG=OFF
licences libjxl "$src/LICENSE" "$src/PATENTS"
cp "$highway/LICENSE" "$root/libjxl/share/licenses/libjxl/LICENSE.highway"

# OpenImageIO 3.2.3.0 (Ubuntu's OpenEXR, Imath, libtiff, libdeflate, zstd, libjpeg-turbo, libpng, libwebp, OpenJPEG,
# giflib, FreeType and LibRaw, and the libjxl above), with fmt 12.1.0 (copied into its headers) and robin-map 1.4.1
# (used internally), and the SDK's patches but the Ultra HDR one (see above). Its tools too: oiiotool writes the EXR
# window files of tests/hostdemo/run.sh.
# USE_<PKG>=OFF: the SDK's other options (no FFmpeg, OpenCV, OpenVDB...), and no HEIF, OpenJPH or libultrahdr (see
# above), so that what the cached library links doesn't depend on what the runner happens to have;
# OpenImageIO_REQUIRED_DEPS: the formats it must have. The rpath: its own, OpenColorIO's and libjxl's prefixes (for
# oiiotool; the bundle gets $ORIGIN).
ext="$work/oiio-ext"
fetch fmt fmt-12.1.0.tar.gz https://github.com/fmtlib/fmt/archive/12.1.0.tar.gz ea7de4299689e12b6dddd392f9896f08fb0777ac7168897a244a6d6085043fea
fmt=$src
fetch robinmap robin-map-1.4.1.tar.gz https://github.com/Tessil/robin-map/archive/v1.4.1.tar.gz 0e3f53a377fdcdc5f9fed7a4c0d4f99e82bbb64175233bd13427fef9a771f4a1
robinmap=$src
fetch openimageio OpenImageIO-3.2.3.0.tar.gz https://github.com/AcademySoftwareFoundation/OpenImageIO/archive/v3.2.3.0.tar.gz c6d1211d3869852032eaaffe9a22f964ff2fe0feeee6b93b115dfb57c50a816e
# (in name order, as the SDK: oiio-3.2.3-jpeg-ioproxy-reopen.patch must come before
# oiio-3.2.3-jpeg-reducedresolutions.patch)
while IFS= read -r p; do
    [ "$(basename "$p")" = oiio-3.2.3-jpeg-uhdr-colorspace.patch ] && continue
    echo "*** applying $p"
    patch -d "$src" -p1 -i "$p"
done < <(find "$patches/OpenImageIO/3.2" -type f | LC_ALL=C sort)
cmake_build "$fmt" -DCMAKE_INSTALL_PREFIX="$ext" -DCMAKE_INSTALL_LIBDIR=lib -DFMT_DOC=OFF -DFMT_TEST=OFF
cmake_build "$robinmap" -DCMAKE_INSTALL_PREFIX="$ext"
cmake_build "$src" -DCMAKE_CXX_STANDARD=17 -DCMAKE_INSTALL_PREFIX="$root/OpenImageIO" -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_INSTALL_RPATH="$root/OpenImageIO/lib;$root/OpenColorIO/lib;$root/libjxl/lib" \
    -DOpenImageIO_BUILD_MISSING_DEPS= -DOpenImageIO_BUILD_LOCAL_DEPS= -DOpenColorIO_ROOT="$root/OpenColorIO" \
    -DJXL_ROOT="$root/libjxl" -Dfmt_ROOT="$ext" -DRobinmap_ROOT="$ext" \
    -DOpenImageIO_REQUIRED_DEPS="PNG;Freetype;GIF;LibRaw;OpenJPEG;WebP;JXL" \
    -DOIIO_BUILD_TESTS=OFF -DOIIO_BUILD_TOOLS=ON -DUSE_PYTHON=OFF -DUSE_QT=OFF -DUSE_FFMPEG=OFF -DUSE_OPENCV=OFF \
    -DUSE_OPENSSL=OFF -DUSE_TBB=OFF -DUSE_DCMTK=OFF -DUSE_PTEX=OFF -DUSE_OPENVDB=OFF -DUSE_LIBUHDR=OFF -DUSE_NUKE=OFF \
    -DUSE_JXL=ON -DUSE_LIBHEIF=OFF -DUSE_OPENJPH=OFF -DBUILD_DOCS=OFF -DINSTALL_DOCS=OFF -DINSTALL_FONTS=OFF \
    -DSTOP_ON_WARNING=OFF
licences OpenImageIO "$src/LICENSE.md" "$src/THIRD-PARTY.md"
cp "$fmt/LICENSE" "$root/OpenImageIO/share/licenses/OpenImageIO/LICENSE.fmt"
cp "$robinmap/LICENSE" "$root/OpenImageIO/share/licenses/OpenImageIO/LICENSE.robin-map"

# Natron's collect_bundled_licenses.sh takes the only directory of each prefix's share/licenses
for name in FFmpeg OpenColorIO libjxl OpenImageIO; do
    n=$(find "$root/$name/share/licenses" -mindepth 1 -maxdepth 1 | wc -l)
    [ "$n" = 1 ] || { echo "$0: $root/$name/share/licenses has $n entries, not one" >&2; exit 1; }
done
