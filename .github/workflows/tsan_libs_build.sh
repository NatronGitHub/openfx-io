#!/bin/bash
# Build and install OpenEXR, OpenColorIO and OpenImageIO with ThreadSanitizer, for CI's linux-tsan job (#471):
#
#   tsan_libs_build.sh <install prefix> [openexr|opencolorio|openimageio...]
#
# Without a library name, all three, in this order: OpenImageIO is built against the prefix's OpenEXR and OpenColorIO
# (OpenColorIO's library needs only Ubuntu's Imath, not OpenEXR). TSAN_LIBS_VERSIONS ("openexr=<v> opencolorio=<v>
# openimageio=<v>", the versions of Ubuntu 26.04's packages) and TSAN_LIBS_FLAGS (the compile flags, with
# -fsanitize=thread) come from the environment (ci.yml's linux-tsan job). The CI cache key contains these two, the
# compiler version, the versions of the Ubuntu packages they are built against, and this script's hash: anything else
# that changes the build belongs here.
#
# Ubuntu's packages of these libraries are not built with TSan: TSan can't see their synchronisation (OpenEXR's
# IlmThread task groups, OpenColorIO's cache locks, OpenImageIO's thread pool) and reports false races, and
# suppressing them hides real ones (tests/tsan.supp). Built with TSan, they need no suppression.
#
# Only the libraries: no tools, tests, Python bindings or documentation. Each library has the rpath $ORIGIN, so that
# it loads the others from the prefix (not an uninstrumented copy from the system), also through a program's
# DT_RUNPATH, which doesn't apply to the libraries' own dependencies.
#
# To use the prefix outside CI, configure openfx-io as the linux-tsan job does: -DCMAKE_PREFIX_PATH=<prefix>,
# -DIO_TESTS_TSAN_SUPPRESSIONS= (tests/tsan.supp's called_from_lib entry would hide the mutexes of a TSan-built
# OpenImageIO, "unlock of an unlocked mutex") and -DCMAKE_CXX_FLAGS=-DOIIO_THREAD_ALLOW_DCLP=0.
#
# Run from any directory: the sources are downloaded (and checked against their SHA-256) and built in a temporary
# directory, with Ninja (ninja must be in PATH) and CMAKE_BUILD_PARALLEL_LEVEL jobs (default: one per processor). The
# caller's CMAKE_PREFIX_PATH (if any) is searched after the prefix.

set -euo pipefail

if [ $# -lt 1 ]; then
    echo "usage: $0 <install prefix> [openexr|opencolorio|openimageio...]" >&2
    exit 2
fi
prefix=$1
shift
if [ $# -eq 0 ]; then
    set -- openexr opencolorio openimageio
fi
: "${TSAN_LIBS_VERSIONS:?}" "${TSAN_LIBS_FLAGS:?}"
case " $TSAN_LIBS_FLAGS " in
    *" -fsanitize=thread "*) ;;
    *)
        echo "$0: TSAN_LIBS_FLAGS ('$TSAN_LIBS_FLAGS') has no -fsanitize=thread" >&2
        exit 2
        ;;
esac

# version <name>: its version in TSAN_LIBS_VERSIONS
version() {
    local entry
    for entry in $TSAN_LIBS_VERSIONS; do
        if [ "${entry%%=*}" = "$1" ]; then
            echo "${entry#*=}"
            return
        fi
    done
    echo "$0: no $1=<version> in TSAN_LIBS_VERSIONS ('$TSAN_LIBS_VERSIONS')" >&2
    exit 2
}

# The SHA-256 of the GitHub tag archives (https://github.com/<repo>/archive/refs/tags/v<version>.tar.gz) of each
# pinned version: a version that is not listed here fails, so that a new pin comes with its checksum.
sha256_of() {
    case $1 in
        openexr-3.1.13) echo 26d265d8cf8df4dad115b066ba209118ca8832cda076ec704ce1a57f827c75c6 ;;
        opencolorio-2.5.1) echo 08cb6213ea4edee550ab050509d38204004bee6742c658166b1cf825d0a9381b ;;
        openimageio-2.5.19.1) echo adb73f270f2eaae81c3c7cde311239944ae9faf6d206552da4ee12d746628b26 ;;
        *)
            echo "$0: no SHA-256 for $1 (add it to sha256_of)" >&2
            exit 2
            ;;
    esac
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-$(getconf _NPROCESSORS_ONLN)}
if command -v sha256sum >/dev/null; then
    sha256=(sha256sum)
else
    sha256=(shasum -a 256) # macOS, for local runs
fi

# build <name> <GitHub repository> <cmake arguments...>
build() {
    local name=$1 repo=$2 v sum archive src
    shift 2
    v=$(version "$name")
    sum=$(sha256_of "$name-$v")
    archive="$work/$name-$v.tar.gz"
    curl -fsSL --retry 3 --retry-all-errors -o "$archive" "https://github.com/$repo/archive/refs/tags/v$v.tar.gz"
    echo "$sum  $archive" | "${sha256[@]}" -c -
    src="$work/$name-$v"
    mkdir "$src"
    tar -xzf "$archive" -C "$src" --strip-components=1
    # Release with -O2 -g1 (TSAN_LIBS_FLAGS) instead of Release's -O3: the build type's flags are only -DNDEBUG.
    # CMAKE_INSTALL_LIBDIR: lib, the directory that the rpath $ORIGIN and the caller expect.
    cmake -S "$src" -B "$src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_PREFIX_PATH="$prefix${CMAKE_PREFIX_PATH:+;$CMAKE_PREFIX_PATH}" \
        -DCMAKE_C_FLAGS="$TSAN_LIBS_FLAGS" -DCMAKE_CXX_FLAGS="$TSAN_LIBS_FLAGS" \
        -DCMAKE_C_FLAGS_RELEASE=-DNDEBUG -DCMAKE_CXX_FLAGS_RELEASE=-DNDEBUG \
        -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=thread \
        -DCMAKE_MODULE_LINKER_FLAGS=-fsanitize=thread -DCMAKE_INSTALL_RPATH="\$ORIGIN" -DBUILD_SHARED_LIBS=ON "$@"
    cmake --build "$src/build" -j"$jobs"
    cmake --install "$src/build"
}

for lib in "$@"; do
    case $lib in
        openexr)
            # (Ubuntu's Imath)
            build openexr AcademySoftwareFoundation/openexr -DBUILD_TESTING=OFF -DOPENEXR_BUILD_TOOLS=OFF \
                -DOPENEXR_INSTALL_TOOLS=OFF -DOPENEXR_INSTALL_EXAMPLES=OFF -DBUILD_DOCS=OFF
            ;;
        opencolorio)
            # OCIO_INSTALL_EXT_PACKAGES=NONE: its dependencies (expat, yaml-cpp, pystring, minizip-ng, Imath, zlib)
            # are Ubuntu's, as for Ubuntu's package (debian/rules), none built here
            build opencolorio AcademySoftwareFoundation/OpenColorIO -DOCIO_INSTALL_EXT_PACKAGES=NONE \
                -DOCIO_BUILD_APPS=OFF -DOCIO_BUILD_TESTS=OFF -DOCIO_BUILD_GPU_TESTS=OFF -DOCIO_BUILD_PYTHON=OFF \
                -DOCIO_BUILD_DOCS=OFF -DOCIO_BUILD_OPENFX=OFF -DOCIO_BUILD_NUKE=OFF
            ;;
        openimageio)
            # OIIO_THREAD_ALLOW_DCLP=OFF: OIIO::spin_mutex::lock() spins on a non-atomic read, which TSan reports
            # (OpenImageIO's src/include/OpenImageIO/thread.h, v2.5.19.1, "it confuses Thread Sanitizer"); the
            # linux-tsan job also builds openfx-io with -DOIIO_THREAD_ALLOW_DCLP=0, for that header's inline code.
            # USE_<PKG>=OFF: none of the optional libraries that no TSan test uses (FFmpeg: ReadFFmpeg is openfx-io's
            # own; the other formats; Freetype: no OIIOText; TBB), so that what the cached library links doesn't
            # depend on what the runner happens to have installed (only TSAN_LIBS_DEPS, in the cache key).
            # STOP_ON_WARNING=OFF, INSTALL_FONTS=OFF: as for Ubuntu's package (debian/rules).
            build openimageio AcademySoftwareFoundation/OpenImageIO -DOIIO_BUILD_TOOLS=OFF -DOIIO_BUILD_TESTS=OFF \
                -DUSE_PYTHON=OFF -DUSE_QT=OFF -DUSE_FFMPEG=OFF -DUSE_WEBP=OFF -DUSE_OPENJPEG=OFF -DUSE_LIBHEIF=OFF \
                -DUSE_GIF=OFF -DUSE_FREETYPE=OFF -DUSE_TBB=OFF -DUSE_OPENCV=OFF -DUSE_DCMTK=OFF -DUSE_PTEX=OFF \
                -DUSE_OPENVDB=OFF -DBUILD_DOCS=OFF -DINSTALL_DOCS=OFF \
                -DINSTALL_FONTS=OFF -DSTOP_ON_WARNING=OFF -DOIIO_THREAD_ALLOW_DCLP=OFF -DCMAKE_CXX_STANDARD=17
            ;;
        *)
            echo "$0: unknown library '$lib' (openexr, opencolorio or openimageio)" >&2
            exit 2
            ;;
    esac
done
