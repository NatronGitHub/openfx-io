# Contributing to openfx-io

openfx-io follows the [Natron Maintainer Guide][guide], which covers what all the Natron and OpenFX repositories
share: [pull requests][pr], [commits][commits], [reviews][reviews] and their [standards][standards],
[CI][ci], [issues][issues] (including upstream bugs), [tests][tests], [descriptions and the CHANGELOG][changelog]
(every pull request description ends with a `### CHANGELOG` section; openfx-io has no changelog file), the
[plug-in code][code] and the [OpenFX specification and ABI][ofx]. The [differences between the repositories][diff]
list openfx-io's exceptions, e.g. one commit per pull request. This file only adds what is specific to openfx-io.

## Building

Clone with the submodules ([Getting the sources](README.md#getting-the-sources-from-github)): without them,
configuring fails. [CMake](https://cmake.org) is the only build system: see
[Requirements](README.md#requirements) for the dependencies and their versions, and
[Compiling with CMake](README.md#compiling-with-cmake).

## Format- and codec-agnostic readers and writers

The generic image (OIIO) and video (FFmpeg) readers and writers must not branch on a container, codec, encoder or
file extension name. Use the library's generic API instead:

- FFmpeg: the `AVFMT_*`, `AV_CODEC_CAP_*` and `AV_CODEC_PROP_*` flags,
  [`AVCodecDescriptor`](https://ffmpeg.org/doxygen/trunk/structAVCodecDescriptor.html),
  [`AVPixFmtDescriptor`](https://ffmpeg.org/doxygen/trunk/structAVPixFmtDescriptor.html),
  `avcodec_get_supported_config()`, `duration_estimation_method`, and the codecs' `AVOption`s;
- OpenImageIO: [`ImageInput`](https://openimageio.readthedocs.io/en/latest/imageinput.html) and
  [`ImageOutput`](https://openimageio.readthedocs.io/en/latest/imageoutput.html) `supports()`, and the
  `ImageSpec` attributes.

Add a format- or codec-specific case only when no generic solution exists (e.g. profile menus such as ProRes and
DNxHD, bitstream constraints that an encoder doesn't enforce, or quality lists that OIIO can't query), and say why in
a comment. The existing cases are listed in [#335](https://github.com/NatronGitHub/openfx-io/issues/335).

## FFmpeg code

- Model ReadFFmpeg's behaviour on FFmpeg's own [fftools](https://github.com/FFmpeg/FFmpeg/tree/n8.0.1/fftools) and
  libav* sources, and compare with the `ffmpeg` and `ffprobe` command lines.
- Cite FFmpeg n8.x or n9.x sources, as file:line (with a link to the tag).
- Don't add code or comments that support or mention FFmpeg versions older than 8.

## Tests

The tests are in [`tests/`](tests): they link the plug-in sources with a minimal in-process host, so they need no OFX
host application. The CMake build builds them, and [`ctest`](https://cmake.org/cmake/help/latest/manual/ctest.1.html)
runs them:

    ctest --test-dir build --output-on-failure      # all of them
    ctest --test-dir build -R '^test-ofx-actions$'  # one test

To add a test, declare it in [`tests/CMakeLists.txt`](tests/CMakeLists.txt) (`io_test_program()` for the program,
`io_test()` for the ctest test), and describe it in [tests/README.md](tests/README.md), which lists every test and
its options. The tests will be split into `functional/`, `regression/` and `common/`, as the guide's [Tests][tests]
section asks ([#499](https://github.com/NatronGitHub/openfx-io/issues/499)); until that lands, new tests go in
`tests/` as now.

## Plug-in versions

Projects saved with older versions must keep loading: before changing a plug-in's parameters or version, read the
"Saved projects" row of the guide's [differences between the repositories][diff].

## Style

Use the repository's [`.clang-format`](.clang-format), and `OVERRIDE` and `FINAL` from SupportExt's
[`ofxsMacros.h`](https://github.com/NatronGitHub/openfx-supportext/blob/master/ofxsMacros.h). New source files start
with the GPLv2 header in [`gpl-header-c.txt`](gpl-header-c.txt).

[guide]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html
[pr]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#pull-requests
[commits]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#commits
[reviews]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#reviews
[standards]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#review-standards
[ci]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#ci-and-packages
[issues]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#issues
[tests]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#tests
[changelog]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#descriptions-and-the-changelog
[code]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#code-plug-ins
[ofx]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#openfx-specification-and-abi
[diff]: https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#differences-between-the-repositories
