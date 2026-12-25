openfx-io [![GPL2 License](http://img.shields.io/:license-gpl2-blue.svg?style=flat-square)](https://github.com/NatronGitHub/openfx-io/blob/master/LICENSE) [![Open Hub](https://www.openhub.net/p/openfx-io/widgets/project_thin_badge?format=gif&ref=Thin+badge)](https://www.openhub.net/p/openfx-io?ref=Thin+badge) [![CI](https://github.com/NatronGitHub/openfx-io/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/NatronGitHub/openfx-io/actions/workflows/ci.yml)
=========

A set of Readers/Writers plugins written using the [OpenFX](https://openfx.readthedocs.io/) standard.

To contribute, see [CONTRIBUTING.md](CONTRIBUTING.md).

License
-------

<!-- BEGIN LICENSE BLOCK -->
Copyright (C) 2013-2018 INRIA

openfx-io is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

openfx-io is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with openfx-io.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
<!-- END LICENSE BLOCK -->

## Getting the sources from github

To fetch the latest sources from github, execute the following commands:

    git clone https://github.com/NatronGitHub/openfx-io.git
    cd openfx-io
    git submodule update --init --recursive

GitHub's source archives (the "Source code" tarballs and zips of releases and tags, and `archive/<ref>.tar.gz`) don't
contain the submodules, and they have no `.git`, so `git submodule update` can't fetch them. Either clone the tag
with its submodules:

    git clone --recursive --branch <tag> https://github.com/NatronGitHub/openfx-io.git

or extract the archive of each submodule into its path, at the commit that GitHub shows next to its directory in the
parent repository's tree (e.g. "openfx @ <sha>" in openfx-io's tree at that tag; tinydir's parent is SequenceParsing):

- `openfx`: [NatronGitHub/openfx](https://github.com/NatronGitHub/openfx)
- `SupportExt`: [NatronGitHub/openfx-supportext](https://github.com/NatronGitHub/openfx-supportext)
- `IOSupport/SequenceParsing`: [NatronGitHub/SequenceParsing](https://github.com/NatronGitHub/SequenceParsing)
- `IOSupport/SequenceParsing/tinydir`: [NatronGitHub/tinydir](https://github.com/NatronGitHub/tinydir)

In order to get a specific tag, corresponding to a source release, do `git tag -l`
to get the list of tags, and then `git checkout tags/<tag_name>`
to checkout a given tag.

## Requirements

- A C++17 compiler. The plug-ins also compile as C++20.
- On Linux, GCC 9 or later (`std::filesystem` without `-lstdc++fs`;
  [OpenImageIO](https://github.com/AcademySoftwareFoundation/OpenImageIO/blob/main/INSTALL.md) 3.x needs 9.3 or later)
- [OpenColorIO](https://opencolorio.org) 2.5 or later (the build stops with an older one)
- [OpenImageIO](https://github.com/AcademySoftwareFoundation/OpenImageIO) 2.5.3 or later (the build stops with an
  older one; 2.5.3 is the first with `default_thread_pool_shutdown()`, and 2.5.4.0 the first 2.5 release), with
  [LibRaw](https://www.libraw.org) 0.19 or later for the RAW formats
- [OpenEXR](https://openexr.com) and [Imath](https://github.com/AcademySoftwareFoundation/Imath)
- [LittleCMS](https://www.littlecms.com) 2 (lcms2, optional): the ICC profiles that WriteOIIO and WritePNG generate
  from the OCIO colour space. Without it, "From OCIO Colour Space" fails the render with a message
- [FFmpeg](https://ffmpeg.org) 8.0.1 to 9 (the [n8.0 release](https://github.com/FFmpeg/FFmpeg/blob/n8.0/doc/APIchanges)'s
  libavcodec 62.11.100, libavformat 62.3.100, libavutil 60.8.100 and libswscale 9.1.100, or later), but not 8.0 itself,
  whose libswscale truncates in its range conversions ([fixed in
  8.0.1](https://github.com/FFmpeg/FFmpeg/commit/44bfe0da6167c19221810f4865ba578e3ddd2c39)). The build stops with an
  older FFmpeg, and the FFmpeg plug-ins don't load if the FFmpeg libraries found at run time are 8.0 (this only
  matters for builds that use the system's FFmpeg, such as unbundled Linux builds; a host's plug-in cache may hide the
  failed load until the cache is cleared).
  [`tests/ffmpeg_syntax_check.sh`](tests/ffmpeg_syntax_check.sh) checks that the FFmpeg plug-ins compile against a given
  FFmpeg version
- [libpng](http://www.libpng.org/pub/png/libpng.html)
- [SeExpr](https://github.com/wdas/SeExpr) [2.11](https://github.com/wdas/SeExpr/releases/tag/v2.11), which has the SeExpr 1 API (`SeExpression.h`); SeExpr 3.x
  (the SeExpr2 API) does not work
- [pocketfft](https://github.com/mreineck/pocketfft) (its header-only C++ version, BSD-3-Clause), for SeGrain's
  Analyze Sample: SupportExt's grain fit compiles it into IO.ofx. CMake downloads it at configure time, at the commit
  that [`SupportExt/cmake/pocketfft.cmake`](https://github.com/NatronGitHub/openfx-supportext/blob/master/cmake/pocketfft.cmake)
  pins; an offline build gives it with `-DSUPPORTEXT_POCKETFFT=<path to pocketfft_hdronly.h>`. Its licence notice is
  installed in `IO.ofx.bundle/Contents/Resources/Licenses/pocketfft`

The [CI workflow](.github/workflows/ci.yml) builds and tests the plug-ins on Linux (Ubuntu packages),
on Windows with [MSYS2](https://www.msys2.org) [UCRT64](https://www.msys2.org/docs/environments/), and on macOS with
[Xcode](https://developer.apple.com/xcode/)'s clang and [MacPorts](https://www.macports.org). It is the reference for the
packages to install and the commands to run on each platform. It builds with [CMake](https://cmake.org) and tests with
[`ctest`](https://cmake.org/cmake/help/latest/manual/ctest.1.html): a Release C++17 build on every push to master,
`RB-*` and tags, and on pull requests once they are ready for review (draft pull requests run no CI). A pull
request labelled `ci:skip` (the local tier of the
[Maintainer Guide](https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#ci-and-packages), tested
locally and on Linux) runs only the Windows job, and only if it changes C or C++ code (sources, headers, CMake files
or a submodule) or a CI file (under `.github`); set the label before marking it ready, since a label change starts
no run. Pushes, tags, weekly and manual runs ignore the label. Weekly (on Saturdays) and on demand, it also builds a
Debug C++20 variant, with the same tests. The weekly run builds on Linux, Windows and macOS every week, since
Ubuntu's updates, MSYS2 and MacPorts move. Natron's testing bundles are built with Natron's prebuilt SDKs, except the
one for hosts built on Ubuntu 24.04 (see [Natron's testing bundles](#natrons-testing-bundles)).
[Natron](https://github.com/NatronGitHub/Natron) 2.6 builds the plug-ins on [Rocky Linux](https://rockylinux.org) 9 (see [Linux runtime requirements](#linux-runtime-requirements)), on macOS 14 and later (arm64 and x86_64), and on
MSYS2 UCRT64.

### Linux runtime requirements

Linux release bundles carry their libraries (OpenImageIO, OpenColorIO, FFmpeg, …) but no system libraries, which
come from the system:

- [glibc](https://sourceware.org/glibc/) 2.34 or later;
- [libstdc++](https://gcc.gnu.org/onlinedocs/libstdc++/) and `libgcc_s` from [GCC](https://gcc.gnu.org) 11 or later;
- [libgomp](https://gcc.gnu.org/onlinedocs/libgomp/), GCC's [OpenMP](https://www.openmp.org) runtime, when LibRaw
  uses OpenMP, and `libatomic` (GCC), when a library needs it (e.g. Ubuntu 26.04's GLib);
- `libGL` and `libGLX` ([libglvnd](https://gitlab.freedesktop.org/glvnd/libglvnd)),
  [libdrm](https://gitlab.freedesktop.org/mesa/drm) (`libdrm.so.2`, `libdrm_*`), and
  [Mesa](https://www.mesa3d.org)'s `libgbm` and `libglapi`: they must match the system's graphics driver (Mesa's
  drivers load in the same process, and a bundled older copy breaks them);
- `libudev` (from [systemd](https://systemd.io): it reads the running udev's database, whose format follows the
  system's udev) and [libselinux](https://github.com/SELinuxProject/selinux);
- the GPU drivers: `libcuda`, NVIDIA's `libnvidia-*` and `libnvcuvid`, and the OpenCL drivers (the vendor ICDs:
  `libnvidia-opencl`, `libamdocl*`, `libigdrcl`, `libintelocl`, `libMesaOpenCL`, `libRusticlOpenCL`, `libpocl`), which
  the OpenCL ICD loader finds through `/etc/OpenCL/vendors/*.icd` and `dlopen()`s;
- the desktop libraries, which must match the system's display server and sound system: the X11 client libraries
  (`libX*`, e.g. `libX11`, `libX11-xcb`, `libXext`, `libXfixes`, `libXrender`, `libXau`, `libXdmcp`, and
  [libxcb](https://xcb.freedesktop.org) and its extensions, e.g. `libxcb-render`, `libxcb-shm`, `libxcb-dri3`: a
  bundled libxcb older than the system's breaks the system's libX11), `libSM`, `libICE`,
  [libxkbcommon](https://xkbcommon.org) and `libxkbcommon-x11`, and [ALSA](https://www.alsa-project.org)'s
  `libasound`.

These are the system libraries of openfx's
[`linuxCheckBundle.sh`](https://github.com/NatronGitHub/openfx/blob/master/Support/include/linuxCheckBundle.sh), which
must never be bundled, plus the desktop libraries, as in Natron's Linux installer (`SYSTEM_LIBS_RE` in
[`tools/jenkins/build-Linux-installer.sh`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/tools/jenkins/build-Linux-installer.sh)).
Everything else is bundled, including the [OpenCL ICD loader](https://github.com/OCL-dev/ocl-icd) (`libOpenCL.so.1`,
needed by some FFmpeg builds such as Ubuntu's libavutil): it is vendor-neutral and not in a default install (Ubuntu's
[`ocl-icd-libopencl1`](https://packages.ubuntu.com/noble/ocl-icd-libopencl1), Rocky Linux's `ocl-icd`), and it finds
the system's OpenCL drivers by itself.

Release builds target [Rocky Linux](https://rockylinux.org) [9](https://docs.rockylinux.org/releases/release_notes/9_0/)
(glibc 2.34, GCC 11), with [GCC Toolset](https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/9/html/developing_c_and_cpp_applications_in_rhel_9/assembly_additional-toolsets-for-development-rhel-9_developing-applications)
(e.g. `gcc-toolset-14`) if a newer compiler is needed: GCC Toolset links the newer parts of the C++ runtime statically,
so the plug-ins still only need the system's libstdc++. Their symbol versions must not be newer than those of Rocky
Linux 9: `GLIBC_2.34` (Rocky Linux 9's glibc 2.34 also has a few backported `GLIBC_2.35` symbols, e.g. `__memcmpeq`),
`GLIBCXX_3.4.29` and `CXXABI_1.3.13` (libstdc++), `GCC_7.0.0` (libgcc_s, x86-64), `GOMP_5.0.1` and `OMP_5.0.1`
(libgomp). The Linux bundles built by CI are testing builds, not releases (see [Natron's testing
bundles](#natrons-testing-bundles)).

#### The Linux testing bundles

CI's Linux testing bundles (see [Natron's testing bundles](#natrons-testing-bundles)) follow the same rules: the
`rocky9` one with the libraries of Natron's Linux SDK and Rocky Linux 9 (and the symbol version limits above, which
`linuxCheckBundle.sh` checks), and the `ubuntu_24` and `ubuntu_26` ones with Ubuntu's libraries (and, for `ubuntu_24`,
FFmpeg, OpenColorIO, libjxl and OpenImageIO built by CI). Each bundled library comes with its
licence, in `IO.ofx.bundle/Contents/Resources/Licenses` (see [Natron's testing bundles](#natrons-testing-bundles)).
The `rocky9` bundle is checked in the container that builds it (`linuxCheckBundle.sh`, and `verify_plugin_loads` and
hostDemo without `LD_LIBRARY_PATH`), and, weekly and on demand, in a clean Rocky Linux 9 container (the `rocky9-clean`
job). The system libraries that the bundles need today are provided by the Ubuntu (and Debian) packages
`libc6 libstdc++6 libgcc-s1 libgomp1 libatomic1 libgl1 libdrm2 libselinux1 libudev1 libx11-6 libx11-xcb1 libxau6
libxdmcp6 libxext6 libxfixes3 libxrender1 libxcb1 libxcb-dri3-0 libxcb-render0 libxcb-shm0`
(`RUNTIME_PACKAGES` in [`check_testing_bundle.sh`](.github/workflows/check_testing_bundle.sh), also printed in the
`ubuntu_26` bundle's `README.txt`), and by the Rocky Linux 9 packages (BaseOS and AppStream)
`glibc libstdc++ libgcc libgomp libatomic libglvnd-glx mesa-libGL libdrm libselinux systemd-libs libX11 libX11-xcb
libXau libXdmcp libXext libXfixes libXrender libxcb` (`RUNTIME_PACKAGES_RPM`). CI checks each bundle in two ways:

1. strictly: every library that a file of the bundle needs (`DT_NEEDED`) and that the bundle doesn't carry must be one
   of the sonames that these packages provide (`RUNTIME_SONAMES`);
2. it loads `IO.ofx` (with `RTLD_NOW`) in a clean container of its system (`ubuntu:24.04` or `ubuntu:26.04`, or
   `rockylinux/rockylinux:9` for the `rocky9` bundle) where only these packages and their dependencies are installed
   (`libgl1` and `mesa-libGL`, for instance, bring Mesa's GLX driver).

The other system libraries above (e.g. `libgbm`, `libglapi`, `libdrm_*`, `libEGL`, `libOpenGL`, `libGLES*`,
`libcrypt`, the GPU drivers and OpenCL ICDs, `libSM`, `libxkbcommon`, `libasound`) are never bundled either: when a
bundled library first needs one, it must be added to `RUNTIME_SONAMES`, `RUNTIME_PACKAGES` and
`RUNTIME_PACKAGES_RPM`, and here.

The `ubuntu_26` bundle also carries Ubuntu's [libva](https://github.com/intel/libva) (`libva.so.2`, `libva-drm.so.2`,
`libva-x11.so.2`) and `libvdpau`, because Ubuntu's libavutil.so.58 needs them (and libavcodec.so.60 needs
`libva.so.2`). A bundled libva only finds the VA-API drivers of the distribution it was built on, but nothing uses
them: the plug-ins don't use FFmpeg's hardware decoding, and neither does OpenImageIO.

## Compiling with CMake

[CMake](https://cmake.org) (3.21 or later) is the only build system: it builds the combined `IO.ofx` bundle and the
tests. (Older release tags, e.g. `Natron-2.5.0`, carry their own Makefiles.) It needs an out-of-tree build
directory, and builds with [Ninja](https://ninja-build.org) (the Xcode generator is an alternative, see
[IDE projects](#ide-projects)):

    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release [-DSEEXPR_HOME=...] [-DFFMPEG_PKG_CONFIG_PATH=...]
    cmake --build build -j<N>
    cmake --install build --prefix <prefix>   # installs <prefix>/OFX/Plugins/IO.ofx.bundle

`PLUGIN_INSTALLDIR` (default `OFX/Plugins`) is relative to the install prefix. Use the prefix of the
standard OFX plug-in folder of each OS:
- Linux, FreeBSD: `sudo cmake --install build --prefix /usr` (`/usr/OFX/Plugins`)
- macOS: `sudo cmake --install build --prefix /Library` (`/Library/OFX/Plugins`; `/usr` is read-only on
  macOS)
- Windows: `cmake --install build --prefix "C:/Program Files/Common Files"`
  (`C:/Program Files/Common Files/OFX/Plugins`)

The bundle is also assembled in `build/Plugins/IO.ofx.bundle`. A group of plug-ins is left out when its
libraries are not found, unless `OFX_IO_REQUIRE_ALL` is ON. Options:

| Option | Default | Description |
|---|---|---|
| `OFX_IO_WITH_<group>` | ON | Build the group if its libraries are found. Groups: `OCIO`, `EXR`, `FFMPEG`, `OIIO`, `LIBRAW` (RAW support in ReadOIIO), `PNG`, `SEEXPR`, `RUNSCRIPT`, `LCMS2` (the ICC profiles that WriteOIIO and WritePNG generate). |
| `OFX_IO_REQUIRE_ALL` | OFF | Fail if a group that is not disabled can't be built (for packagers). |
| `OFX_IO_OIIO_JPH_OUTPUT` | AUTO | WriteOIIO's `.jph` (HTJ2K) output: `AUTO` offers it if the OpenImageIO of the build passes a configure-time write check ([`cmake/IOCheckOIIOJphOutput.cmake`](cmake/IOCheckOIIOJphOutput.cmake)); `ON` requires it: a failed check, one that can't be built or run, or a build without WriteOIIO is a configure error (for builds against an OpenImageIO known to write JPH files); `OFF` never offers it and skips the check. Any case is accepted. |
| `SEEXPR_HOME` | empty (CMake's search paths) | SeExpr 2.11 prefix (`include/SeExpression.h`, `lib/libSeExpr`). |
| `FFMPEG_PKG_CONFIG_PATH` | empty (pkg-config's search path) | pkg-config directory of the FFmpeg to use, e.g. `/opt/local/libexec/ffmpeg8/lib/pkgconfig` for MacPorts' [`ffmpeg8`](https://ports.macports.org/port/ffmpeg8/) port, which MacPorts' OpenImageIO links. |
| `CMAKE_OSX_DEPLOYMENT_TARGET` | `14.0` when building natively on macOS, unless the `MACOSX_DEPLOYMENT_TARGET` environment variable is set and non-empty; no default when cross-compiling to another system. An existing build directory keeps its cached value: use a new one, or pass `-DCMAKE_OSX_DEPLOYMENT_TARGET=14.0` | Minimum macOS version of the plug-ins ([`CMAKE_OSX_DEPLOYMENT_TARGET`](https://cmake.org/cmake/help/latest/variable/CMAKE_OSX_DEPLOYMENT_TARGET.html)). |
| `OFX_CXX_STANDARD` | `CMAKE_CXX_STANDARD`, or 17 | C++ standard of the plug-ins and of the OFX Support library. |
| `OFX_DEPLOY_BUNDLES` | OFF | Make the installed bundle self-contained (macOS: [`osxDeploy.sh`](https://github.com/NatronGitHub/openfx/blob/master/Support/include/osxDeploy.sh)). |
| `PLUGIN_INSTALLDIR` | `OFX/Plugins` | Where the bundle is installed (relative to `CMAKE_INSTALL_PREFIX`). |
| `OFX_PLUGIN_RPATH` | empty | Extra install rpath directories of the plug-in (`;`-separated; ignored on Windows). |
| `OFX_IO_SDK_RPATH` | OFF | Builds against an SDK outside the system, e.g. Natron's Linux SDK: put the library directories of FFmpeg and LibRaw and of their dependencies into the rpath of the build-tree and installed `IO.ofx` (Linux and FreeBSD: DT_RPATH; ignored elsewhere), so that they load without the SDK's `LD_LIBRARY_PATH`. See [Builds against an SDK](#builds-against-an-sdk). |
| `OFX_X86_64_V2` | ON | x86-64 builds (Linux, MS Windows, macOS x86_64): compile the plug-ins and the OFX Support library with `-march=x86-64-v2`, so the bundle requires a processor with SSE4.2, as Natron 2.6 does. An `-march` (or `/arch:`) that the builder already chose is kept: in the C or C++ flags (`CMAKE_CXX_FLAGS`, which starts from `CXXFLAGS`), in those of the configuration built, or in an `add_compile_options()` made before openfx is added. Other architectures and universal macOS builds are unchanged. It needs GCC 11 or Clang 12 or later: configuring fails with an older or unknown compiler, which needs `-DOFX_X86_64_V2=OFF` (the compiler's default). |
| `OFX_USE_OPENMP` | ON | Link [OpenMP](https://www.openmp.org) when LibRaw's pkg-config file asks for it. |
| `BUILD_TESTING` | ON | Build the test programs of [`tests/`](tests) ([`tests/CMakeLists.txt`](tests/CMakeLists.txt)), with this build's compiler, C++ standard and FFmpeg, and run them with `ctest` (`test-*`, besides `io-load`, `io-icons`, `io-licences` (the bundle carries pocketfft's licence notice, and `upstream-sources.txt` its source), `io-majors` (no plug-in's major is more than 1 above its highest major in the previous release, [`tests/released-versions.txt`](tests/released-versions.txt), and a plug-in that the release did not ship is major 1), `io-plugin-unload` (not on Windows: IO.ofx is really unloaded by `dlclose()`, and has no thread-local variables; openfx's `plugin-unload-test`), `io-load-installed`, and `io-cmake-unknown-arch`: configuring for a system without an OFX bundle folder, `ARCHDIR`, must fail). See [tests/README.md](tests/README.md). |
| `IO_TESTS_*` | see [tests/README.md](tests/README.md) | The options of the tests (`IO_TESTS_WITH_LIBRAW`, `IO_TESTS_TIMEOUT`, `IO_TESTS_SANITIZERS`, `IO_TESTS_TSAN_SUPPRESSIONS`): see [tests/README.md](tests/README.md). |
| `IO_HOSTDEMO_TESTS` | OFF | Build openfx's [Python host](https://github.com/NatronGitHub/openfx/tree/master/HostSupport/examples/python) (the ofxh module: needs Python >= 3.10, [nanobind](https://github.com/wjakob/nanobind) and [NumPy](https://numpy.org); `Python_EXECUTABLE` chooses the Python); `ctest` renders every plug-in of the installed bundle with its hostDemo command line, `ofxhost.hostdemo` (`io-hostdemo`, [`tests/hostdemo/run.sh`](tests/hostdemo/run.sh)), and again in an OFX 1.4-only host, `--ofx14` (`io-hostdemo-ofx14`), and in an OFX 1.1 host, with openfx's C++ hostDemo (`BUILD_EXAMPLE_HOSTS`, which it turns on) and `--ofx11` (`io-hostdemo-ofx11`); it also renders the readers of the installed bundle with render windows partly or entirely out of their RoD (`io-reader-window`, [`tests/hostdemo/reader_window.sh`](tests/hostdemo/reader_window.sh)). Needs `BUILD_TESTING`. |

## Platform notes

See the [CI workflow](.github/workflows/ci.yml) for the complete package lists and build commands.

- **Linux**: install the development packages of the libraries above from the distribution. On [Ubuntu
  26.04](https://packages.ubuntu.com/resolute/) (whose [FFmpeg](https://packages.ubuntu.com/resolute/libavcodec-dev) is 8.0.1): `cmake ninja-build libgl-dev libegl-dev libopencolorio-dev libopenimageio-dev libopenexr-dev libimath-dev libraw-dev
  liblcms2-dev libpng-dev libwebp-dev libtiff-dev libopenjp2-7-dev libavcodec-dev libavformat-dev libavutil-dev
  libswscale-dev`, plus `libfmt-dev libexpat1-dev ffmpeg openimageio-tools python3-dev python3-nanobind nanobind-dev python3-numpy` for the tests and
  openfx's Python host.
  Ubuntu doesn't package SeExpr 2.11: CI builds it from source (with [`bison`](https://www.gnu.org/software/bison/) and [`flex`](https://github.com/westes/flex)) and passes its
  prefix in `SEEXPR_HOME`.
- **Builds against an SDK**<a name="builds-against-an-sdk"></a> (Linux, FreeBSD), e.g. Natron's Linux SDK with its
  environment (`natron-sdk-env.sh`): the SDK's directories are in `LIBRARY_PATH`, so CMake takes them for system
  directories and gives `IO.ofx` no rpath into the SDK; it then loads only with the SDK's `LD_LIBRARY_PATH`.
  `-DOFX_IO_SDK_RPATH=ON` adds the `-L` directories that `pkg-config --static` gives for FFmpeg and LibRaw (so also
  those of their dependencies), except the system ones, as a `DT_RPATH`: the SDK's FFmpeg libraries have no rpath of
  their own, and only a `DT_RPATH` of `IO.ofx` also applies to their dependencies, e.g. libavformat's
  `libmodplug.so.1` ([ld.so(8)](https://man7.org/linux/man-pages/man8/ld.so.8.html)). It is OFF by default: it puts
  build-machine paths into the installed `IO.ofx` (`linuxCheckBundle.sh` reports them unless `OFX_ABI_RPATH_ALLOW`
  lists them), and a `DT_RPATH` takes precedence over `LD_LIBRARY_PATH`.
- **macOS**: CI uses MacPorts and Xcode's clang (`/usr/bin/clang++`), with `/opt/local/bin` first in
  `PATH` so that MacPorts' `pkg-config`, `cmake` and `ninja` are used:
  `port install pkgconfig cmake ninja openimageio opencolorio openexr libraw ffmpeg8 libpng lcms2 libomp` (and `python311 py311-nanobind py311-numpy` for `IO_HOSTDEMO_TESTS`).
  Install `x265 +highdepth` first (CI does): MacPorts' default x265 is 8-bit only, and `test-ffmpeg-read-formats` needs
  libx265's 10-bit output.
  Link the FFmpeg plug-ins with the FFmpeg that OpenImageIO links
  (`FFMPEG_PKG_CONFIG_PATH=/opt/local/libexec/ffmpeg8/lib/pkgconfig`). If they would link two different
  FFmpeg builds with the same library names, the build stops, because the bundle could only contain one of
  them. For SeExpr 2.11, install the [`seexpr211`](https://github.com/NatronGitHub/Natron/tree/RB-2.6/tools/MacPorts/graphics/seexpr211) port of
  Natron's MacPorts tree ([`tools/MacPorts`](https://github.com/NatronGitHub/Natron/tree/RB-2.6/tools/MacPorts) in the
  Natron repository, RB-2.6 branch) and use `SEEXPR_HOME=/opt/local`; CI instead builds SeExpr 2.11 from source with that
  port's patches.
  The plug-ins target macOS 14.0 (`CMAKE_OSX_DEPLOYMENT_TARGET`; see Apple's
  [macOS Deployment Target](https://developer.apple.com/documentation/xcode/build-settings-reference#macOS-Deployment-Target)
  setting), as Natron 2.6 does. MacPorts builds its libraries for the build machine's macOS unless the
  `macosx_deployment_target` option (read by [`macports.tcl`](https://github.com/macports/macports-base/blob/master/src/macports1.0/macports.tcl),
  not documented) is set in [`macports.conf`](https://guide.macports.org/chunked/internals.configuration-files.html):
  check the `minos` of the bundled libraries with `otool -l` (`LC_BUILD_VERSION`); a library that requires a newer macOS
  prevents the plug-ins from loading on older versions. After setting `macosx_deployment_target`, rebuild the installed ports from source
  (`sudo port -s upgrade --force installed`). With `OFX_DEPLOY_BUNDLES`, CMake warns about such libraries, and fails with
  `-DOFX_DEPLOY_STRICT_MINOS=ON` (recommended for release packages).
- **MS Windows**: build in an [MSYS2](https://www.msys2.org) [UCRT64](https://www.msys2.org/docs/environments/) shell, with the `mingw-w64-ucrt-x86_64-` packages of the
  libraries above. MSYS2 packages SeExpr 2.11 ([`mingw-w64-ucrt-x86_64-seexpr`](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-seexpr)), so `SEEXPR_HOME` is
  `$MINGW_PREFIX`, as a Windows path for CMake (with the `mingw-w64-ucrt-x86_64-ninja` package):
  `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSEEXPR_HOME="$(cygpath -m "$MINGW_PREFIX")"`.

## Known limitations

### ReadFFmpeg

- **MPEG-PS (VOB) with small pictures and a dropped frame**: when the pictures of an MPEG-PS without B-frames are smaller
  than its packets, FFmpeg's parser gives some of them the timestamps of the next picture, and the reader corrects such
  a run of late frames when a later timestamp repeats one, or when the run reaches the end of the file. A run that ends
  at a real one-frame gap (a frame dropped by the encoder or the capture) has the same timestamps as two real gaps with
  right frames in between, so it stays one frame late up to the gap. The timestamps of the demuxer packets, which the
  reader reads at open for the end of the file, would tell them apart, but reading them again for each such run while
  decoding would cost a second pass over it.
- **10-bit DNxHD/DNxHR on arm64** (and in FFmpeg builds without assembly) decodes with black vertical streaks in
  full-scale white areas with FFmpeg 8 and 9: their C 10-bit IDCT, the only one on arm64, does not saturate its row
  outputs. Natron's [MacPorts FFmpeg port](https://github.com/NatronGitHub/Natron/tree/RB-2.6/tools/MacPorts/multimedia/ffmpeg)
  carries the fix; other FFmpeg builds show the streaks.

## IDE projects

The repository has no IDE project files. Generate one from the CMake build instead (as an alternative to Ninja):
`cmake -S . -B build-xcode -G Xcode` for an [Xcode](https://developer.apple.com/xcode/) project on macOS, with the
same `-D` options as above and `/opt/local/bin` first in `PATH` (the libraries are found through their CMake config files
or `pkg-config`). [Xcode](https://cmake.org/cmake/help/latest/generator/Xcode.html) is a multi-configuration generator,
so `CMAKE_BUILD_TYPE` is ignored: choose the configuration when building (`cmake --build build-xcode --config Release`,
`ctest --test-dir build-xcode -C Release`) or in the Xcode scheme. Any IDE that reads `CMakeLists.txt` directly also works. On MS Windows, the only supported toolchain is MSYS2 UCRT64 (above);
MSVC and Visual Studio projects are not supported.

## Testing

The tests in [`tests/`](tests) link the plug-in sources with a minimal in-process host and need no OFX host
application; [tests/README.md](tests/README.md) says how to build and run them.

### Natron's testing bundles

[Natron](https://github.com/NatronGitHub/Natron)'s CI ([`.github/workflows/ci.yml`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/.github/workflows/ci.yml)
on RB-2.6) tests Natron with the plug-ins of the assets of openfx-io's
[`natron_testing`](https://github.com/NatronGitHub/openfx-io/releases/tag/natron_testing) release:

| Asset | Natron's job | Built by (CI job, artifact) |
|-------|--------------|-----------------------------|
| `openfx-io-build-rocky9-testing.zip` | none yet (Natron's Linux CI runs on `ubuntu-24.04`; Natron's Linux packages are built on Rocky Linux 9, like this bundle) | `linux-natron` (a `rockylinux/rockylinux:9` container, Natron's Linux SDK), `openfx-io-build-rocky9-testing` |
| `openfx-io-build-ubuntu_24-testing.zip` | Linux, `ubuntu-24.04` (Natron built with Ubuntu's libraries) | `linux-ubuntu24` (`ubuntu-24.04`, Ubuntu's libraries), `openfx-io-build-ubuntu_24-testing` |
| `openfx-io-build-windows_ucrt64-testing.zip` | Windows, MSYS2 | `windows-natron` (MSYS2 UCRT64, Natron's package repository), `openfx-io-build-windows_ucrt64-testing` |
| `openfx-io-build-macos_arm64-testing.zip` | none yet (for Natron's macOS Tests job, arm64) | `macos-natron` (macOS 15 for macOS 14.0, Natron's macOS arm64 SDK), `openfx-io-build-macos_arm64-testing` |

Of the two Linux bundles, `rocky9` is for Natron's own Rocky Linux 9 packages: it carries the libraries of Natron's
Linux SDK that the plug-ins need, including libpng and those that FFmpeg's librsvg pulls in (GLib, cairo, fontconfig).
`ubuntu_24` is for hosts built on Ubuntu 24.04's libraries, such as Natron's Linux CI: it carries no GLib, cairo or
fontconfig, and the Ubuntu libraries that it does carry (e.g. libpng) are Ubuntu's own files.

These bundles are built on standard GitHub runners, with Natron's own scripts at the Natron commit `NATRON_CI_COMMIT`
of [`ci.yml`](.github/workflows/ci.yml), and, except `ubuntu_24`, like Natron's own packages, with Natron's prebuilt
SDK of the platform: the one that the RB-2.6 lines of Natron's
[`tools/sdk-pins.txt`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/tools/sdk-pins.txt) pin at that commit,
read in the `natron-sdks` job by Natron's own parsers (`linux_sdk.sh pin`, `macos_sdk.sh pin`), never the newest
archive of the SDK release. Two runs at one `NATRON_CI_COMMIT` build against the same SDKs, which move only when it
is bumped:
- Linux: [Rocky Linux](https://rockylinux.org) 9 with
  [GCC Toolset](https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/9/html/developing_c_and_cpp_applications_in_rhel_9/assembly_additional-toolsets-for-development-rhel-9_developing-applications)
  14 and Natron's pinned Linux SDK (the `linux-x86_64` pin, `natron-sdk-linux-x86_64-<key>-<YYYYMMDD>-<run>`: the
  archive `<id>.tar.zst` of Natron's [`linux-sdk`](https://github.com/NatronGitHub/Natron/releases/tag/linux-sdk)
  release, downloaded by Natron's
  [`sdk_release.sh`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/.github/workflows/sdk_release.sh), whose
  `natron-sdk.txt` must name the pin's id and image digest, unpacked into `/opt/Natron-sdk`, whose
  `natron-sdk-setup.sh` installs the image's packages):
  FFmpeg 9, OpenImageIO, OpenColorIO, LibRaw (the SDK's GPL build that its OpenImageIO uses: `libraw-gpl2`, or
  `libraw-gpl3` with the GPL 3.0 AMaZE demosaic pack), SeExpr 2.11. The job loads the build-tree
  `IO.ofx` (`io-load`, `io-icons`, with the SDK's `LD_LIBRARY_PATH`), and loads and renders every plug-in of the
  self-contained bundle with openfx's C++ hostDemo ([`tests/hostdemo/run.sh`](tests/hostdemo/run.sh)), without
  `LD_LIBRARY_PATH`.
- Linux, for hosts built on Ubuntu 24.04 (`ubuntu_24`): Natron's Linux CI builds Natron with Ubuntu's own libraries
  (Qt, cairo, fontconfig, GLib, libpng...), which are loaded when it loads `IO.ofx`. The `rocky9` bundle doesn't load
  there: a library whose soname the process has already loaded is not loaded again, and the libraries of Natron's
  Linux SDK need newer versions of these than Ubuntu 24.04's (the SDK's OpenImageIO needs `png_get_cICP`, which
  Ubuntu 24.04's libpng 1.6.43 lacks, and its FFmpeg's librsvg needs `FcConfigSetDefaultSubstitute`, which Ubuntu
  24.04's fontconfig 2.15 lacks). So this bundle
  is built on `ubuntu-24.04` against Ubuntu's libraries, which it carries as Ubuntu's own files, with FFmpeg 9,
  OpenColorIO, libjxl and OpenImageIO, which Ubuntu 24.04 has too old, built from source
  ([`ubuntu24_libs_build.sh`](.github/workflows/ubuntu24_libs_build.sh), in the versions of Natron's Linux SDK:
  FFmpeg 9.1 and OpenImageIO 3.2.3 with the SDK's patches, OpenColorIO 2.6.0, and libjxl 0.13.0 with highway 1.4.0
  built into it), and
  SeExpr 2.11. It differs from the `rocky9` bundle in its other libraries, which are Ubuntu 24.04's: FFmpeg has all
  the SDK's external libraries except librsvg and libtheora (no SVG decoding, which the plug-ins don't use, and no
  Theora encoder: Ubuntu's libtheora links cairo), OpenEXR is 3.1 (no HTJ2K compression) and LibRaw 0.21 (fewer
  cameras than 0.22), and OpenImageIO reads and writes neither HEIF, HTJ2K JPEG 2000 nor Ultra HDR JPEG, and
  no PNG CICP (Ubuntu 24.04's libpng 1.6.43 has no cICP chunk).
  The job loads it (with `RTLD_NOW`) without `LD_LIBRARY_PATH`, also in a process that has loaded Ubuntu's cairo,
  fontconfig, GLib and libpng16 first; checks that every undefined symbol of the bundle is defined when the libraries
  that Ubuntu also has come from Ubuntu
  ([`check_host_symbols.py`](.github/workflows/check_host_symbols.py)); checks that its OpenImageIO has the `jpegxl`
  format; renders every plug-in with hostDemo; and loads it in a clean `ubuntu:24.04` container.
- Windows: [MSYS2](https://www.msys2.org) UCRT64 with Natron's package repository (`natron_package_repo-<version>.zip`
  on Natron's [`windows-mingw-package-repo`](https://github.com/NatronGitHub/Natron/releases/tag/windows-mingw-package-repo)
  release, at the version that Natron pins in `tools/MINGW-packages/windows_pacman_repo_version.txt`), downloaded and
  installed by Natron's `install_natron_pacman_repo.sh`: Natron's OpenImageIO, GPL FFmpeg 9 and LibRaw (the one
  that Natron's OpenImageIO depends on: `natron_libraw-gpl2`, or `natron_libraw-gpl3` with the GPL 3.0 AMaZE
  demosaic pack), and SeExpr 2.11.
- macOS (arm64 on every run, x86_64 on the weekly, manual and tag runs): macOS 15 targeting macOS 14.0, with Natron's
  pinned macOS SDK of the architecture (the `macos-arm64` and `macos-x86_64` pins: the archive `<id>.tar.zst` of
  Natron's `macos-sdk` release, checked against the pin's SHA-256, downloaded and unpacked into `/opt/local` by
  Natron's `macos_sdk.sh`). Natron's CI uses no macOS bundle yet.

They run on pushes to master, `RB-*` and tags, weekly and on demand, not for pull requests: the per-PR `linux`,
`windows` and `macos` jobs use Ubuntu's, MSYS2's and MacPorts' packages.

The release also holds the older `ubuntu_22` and `windows_latest` assets, which no Natron RB-2.6 workflow downloads,
and `openfx-io-build-ubuntu_24-testing-20261122.zip`, the last `ubuntu_24` bundle made before the weekly publication,
kept as a fallback (no weekly run deletes it): to go back to it, download it and upload it as
`openfx-io-build-ubuntu_24-testing.zip` (`gh release upload --clobber`).

Natron unzips each asset into its `Plugins` directory: the zip holds `IO.ofx.bundle` (with its libraries) and a
`README.txt` at its root.

openfx-io is licensed under the GPL 2.0 or later, so it can be distributed under the GPL 3.0. Every testing bundle
also carries libraries under licences that are compatible with the GPL 3.0 but not the GPL 2.0 (e.g. OpenImageIO:
Apache 2.0; libheif: LGPL 3.0; a LibRaw with the AMaZE demosaic pack: GPL 3.0), so each bundle is distributed under the
GPL 3.0 as a whole, and says so in its `README.txt`.
Each bundle has, at the root of the zip, `SOURCES.txt`, which says where the complete corresponding source of everything
in the bundle is, and `sources/`, the list of those sources, both written by Natron's
[`source-archive.sh collect`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/tools/license/source-archive.sh).
`SOURCES.txt` is also published next to each dated zip, as
`openfx-io-master-<platform>-<YYYYMMDD>-<short-sha>.SOURCES.txt`. Before the bundles are published, the `sources` job of
[`ci.yml`](.github/workflows/ci.yml) uploads openfx-io's own source to this repository's `natron-sources` release:
openfx-io at the bundles' commit, with its submodules, and the list of each bundle's sources. The upstream archives are
not copied there: `SOURCES.txt` points to Natron's mirrors
([SourceForge](https://sourceforge.net/projects/natron/files/Third_Party/Sources/) and the `natron-sources-upstream-<N>`
releases of [Natron](https://github.com/NatronGitHub/Natron/releases)), except the Debian source packages, which keep
their official URLs and SHA-256. The `sources` job checks that every upstream file of the lists is on one of Natron's
mirrors, one platform at a time: a platform whose list has a missing file keeps last week's bundle, and the others are
published. After the publication, the `sources-prune` job deletes, after 30 days, the `natron-sources` files of the
commits whose bundles are no longer published. The `ubuntu_24` bundle, built without Natron's SDK, lists its sources
itself: the upstream archives of what CI builds (FFmpeg, OpenColorIO, libjxl, OpenImageIO, SeExpr and their
dependencies) with Natron's SeExpr patches, and, for the Ubuntu libraries it carries (x264, x265, ...), the files of
their Debian source packages (`.dsc`, original and Debian tarballs), at the versions installed on the runner
([`debian_sources.sh`](.github/workflows/debian_sources.sh)).
A bundle built with SeExpr (whose SeGrain compiles pocketfft), testing or not, also carries in
`IO.ofx.bundle/Contents/Resources/Licenses` the notice that pocketfft's licence requires in binary distributions:
`pocketfft/LICENSE_pocketfft.txt` (BSD-3-Clause), which CMake installs and `io-licences` checks.
pocketfft is not in openfx-io's source tree (SupportExt downloads it when CMake configures the build), so CMake also
writes its corresponding source, the URL and SHA-256 of the header at SupportExt's pin, to `upstream-sources.txt` in
the build directory, the `-f` file of Natron's
[`source-archive.sh collect`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/tools/license/source-archive.sh);
`io-licences` checks its format.
Each testing bundle carries the licences of its libraries in `IO.ofx.bundle/Contents/Resources/Licenses`, where
`LIBRARIES.txt` gives the package and version of each library. Natron's
[`collect_bundled_licenses.sh`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/.github/workflows/collect_bundled_licenses.sh)
collects them, from Natron's checkout at `NATRON_CI_COMMIT` (in `ci.yml`, not RB-2.6's latest), and
[`check_bundled_licenses.sh`](.github/workflows/check_bundled_licenses.sh) checks them. A package that has no licence
file gets Natron's licence texts of its component (Natron's
[`tools/license/components`](https://github.com/NatronGitHub/Natron/tree/RB-2.6/tools/license/components), as
[`bundled-libraries.txt`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/tools/license/bundled-libraries.txt)
gives them), which are not every library's own notice (e.g. FFmpeg's, LibRaw's, x264's):
- Ubuntu's libraries: the [Debian copyright file](https://www.debian.org/doc/debian-policy/ch-docs.html) of each
  package, and in `common-licenses` the licences of `/usr/share/common-licenses` that these files refer to (GPL-2,
  LGPL-2.1, Apache-2.0...);
- the [SeExpr](https://github.com/wdas/SeExpr) that CI builds: its licence files;
- Rocky Linux's libraries (none today: the `rocky9` bundle's all come from Natron's SDK): the licence files of each
  package (`rpm -qL`);
- the libraries of Natron's Linux SDK, which has no licence file per library: in `natron-sdk`, Natron's licence texts
  of their components, and the SDK's `natron-sdk.txt`, which says which SDK (id, or hash in the older SDKs; image,
  Natron commit) they come from;
- Windows: the licence files (`share/licenses`) and the [`pacman -Qi`](https://man.archlinux.org/man/pacman.8)
  information (`PACKAGE-INFO.txt`) of each [MSYS2](https://www.msys2.org/) or Natron package. Some packages install
  no licence file: MSYS2's ffmpeg and giflib, Natron's FFmpeg, LibRaw and SeExpr, for instance, get Natron's texts of
  their component, and also, in `spdx`, the texts of the licences that they declare as SPDX ids (`spdx:` in
  `pacman -Qi`), which can differ from their component's (MSYS2's ffmpeg declares GPL-3.0-or-later); a licence
  declared by a legacy name (Natron's LibRaw `GPL2` or `GPL3`, SeExpr `Apache2`) gets no SPDX text; the others (gmp, gnutls, lz4...:
  `NO_LICENCE_FILE_PACKAGES` in `check_bundled_licenses.sh`) get, in `spdx`, the texts of the SPDX ids that pacman
  reports (or of the legacy names that map to them, from
  [SPDX's licence list](https://github.com/spdx/license-list-data)), but not the projects' copyright notices;
- macOS (`macos_arm64`, `macos_x86_64`): the licence files of each [MacPorts](https://www.macports.org/) port (or
  its `port info`, `PORT-INFO.txt`), and always Natron's texts of its component.

The other artifacts (`openfx-io-build-ubuntu_26-testing` of the `linux` job, which needs Ubuntu 26.04,
`openfx-io-build-windows_ucrt64-msys2-testing` of the `windows` job, with MSYS2's libraries, and the macOS x86_64
bundle) are not used by Natron.

The weekly CI run publishes the `rocky9`, `ubuntu_24`, `windows_ucrt64` and `macos_arm64` bundles on the
`natron_testing` release (the `weekly-publish` job, with Natron's
[`weekly_release.yml`](https://github.com/NatronGitHub/Natron/blob/RB-2.6/.github/workflows/weekly_release.yml)), each
once its own checks have passed, and only if the run's tests (the `linux`, `linux-sanitizers` and `windows` jobs) have
passed; a bundle whose job failed keeps its previous assets. Each is uploaded twice: under its stable name above, and
dated, as `openfx-io-master-<platform>-<YYYYMMDD>-<commit>.zip`, with its `.sha256`, and the build key that the run
records (`-build-key.txt`, `-build-inputs.txt`: the commits of openfx-io, its submodules and Natron's scripts, the
`.github` tree of openfx-io, and Natron's Linux and macOS arm64 SDKs), and its test results (`-tests.txt`: the output of
the bundle's checks, and the address of the run, which has the other jobs' results). The dated assets are deleted after
30 days, except the two newest of each platform; the stable names are never deleted. A manual run on master publishes
them the same way, e.g. after a merge that Natron's tests need:

```sh
gh workflow run ci.yml -R NatronGitHub/openfx-io --ref master
```

A manual run on another branch, a push or a tag publishes nothing (a manual run on another branch still uploads the
bundles as artifacts). The weekly and manual runs are never cancelled by a newer run: a second manual run waits for
the first one.

[`tools/compare_bundles.sh`](tools/compare_bundles.sh) `BUNDLE_A BUNDLE_B` compares two bundles on Linux or macOS, e.g. the `IO.ofx.bundle`
of a release and the one installed by a CMake build: file list, `Info.plist`, resources, exported
symbols, linked libraries and rpaths, and the plug-ins each binary loads. It also checks that each bundle
is self-contained. Run it without arguments for its options. On macOS, configure CMake with
`-DOFX_DEPLOY_BUNDLES=ON` for this comparison: release bundles are deployed
([`osxDeploy.sh`](https://github.com/NatronGitHub/openfx/blob/master/Support/include/osxDeploy.sh)), and without that option the bundle installed by CMake is not self-contained, so all
its libraries differ.
