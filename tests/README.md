# openfx-io command-line tests

Runnable, dependency-light test harnesses for the IO reader/writer code.

The CMake build builds them ([`CMakeLists.txt`](CMakeLists.txt), with `BUILD_TESTING`, the default) in `build/tests`,
with the compiler, C++ standard (`OFX_CXX_STANDARD`) and FFmpeg (`FFMPEG_PKG_CONFIG_PATH`) of the build, and
[`ctest`](https://cmake.org/cmake/help/latest/manual/ctest.1.html) runs them, as CI does:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ...   # from the repository root
cmake --build build -j4
ctest --test-dir build --output-on-failure          # everything (with io-load, io-icons, io-majors, io-plugin-unload, io-hostdemo: ../README.md)
ctest --test-dir build -R '^test-ofx-entrypoints$'    # one test
ctest --test-dir build -R '^test-ofx14([-](11|gl|resolve|full|no-ocio|scale075|scale05|11-setvalue|full-setvalue|full-setvalue-create|full-overlays|overlays-glctx|full-overlays-glctx))?$'   # the 14 runs of the test-ofx14 group below (not test-ofx14-scan*, -rowbytes*, -choices)
ctest --test-dir build -R '^test-ofx14([-]|$)'          # every test-ofx14* test, those groups too (19; 21 with IO_TESTS_SANITIZERS)
cmake --build build --target ofx_render_test          # one test program
```

The test programs are compiled with their own flags (`-O0 -g` for those that link the plug-ins, `-O2 -g -Wall` for
the others, and `assert()` enabled), whatever the build type. Each ctest test is one run of a program, and a group
of runs shares a name prefix (`test-<name>`, plus a suffix for each further run: `test-ofx-entrypoints` is
`test-ofx`; `test-ocio-static-params` and `test-ocio-static-params-not-natron` are
`test-ocio-static-params`; `test-ofx14`, `test-ofx14-11`, `test-ofx14-gl`, `test-ofx14-resolve`, `test-ofx14-full`, `test-ofx14-no-ocio`,
`test-ofx14-11-setvalue`, `test-ofx14-full-setvalue`, `test-ofx14-full-setvalue-create`, `test-ofx14-full-overlays`,
`test-ofx14-overlays-glctx` and `test-ofx14-full-overlays-glctx` (macOS, and Linux with `OpenGL::EGL`), `test-ofx14-scale075` and
`test-ofx14-scale05` are `test-ofx14`; `test-ofx14-scan` and `test-ofx14-scan-full` are `test-ofx14-scan`; `test-ofx14-rowbytes`, `test-ofx14-rowbytes-full` and `test-ofx14-choices` are `test-ofx14-rowbytes`;
`test-runscript-win32` (MS Windows only), `test-runscript-output` and `test-runscript-render` (POSIX only) are
`test-runscript`). A test is only added if the bundle has the plug-ins
it links (e.g. `test-seexpr`, with the SeExpr of the build). The programs run in `build/tests`, where they write their
files. CMake options ([`CMakeLists.txt`](CMakeLists.txt)):

* `IO_TESTS_WITH_LIBRAW` (ON): the tests that link ReadOIIO also build its RAW support, when the bundle has it;
* `IO_TESTS_TIMEOUT` (1800): the time limit of each test, in seconds;
* `IO_TESTS_SANITIZERS` (OFF): also `test-ofx14-scan-asan` (and `-full`), `test-exr-tsan`, `test-exr-ubsan`,
  `test-exr-multiplanar-tsan`, `test-exr-multiplanar-ubsan`, `test-writer-input-connect-ubsan-debug`, `test-oiio-layer-menu-tsan`, `test-oiio-ocio-reload-tsan`, `test-oiio-threads-tsan`,
  `test-ocio-processor-cache-tsan` (and `-renders-tsan`), `test-exr-tsan-debug`, `test-reader-hooks-tsan-debug`,
  `test-readffmpeg-views-concurrent-tsan`, `test-writeffmpeg-codec-edit-during-begin-tsan`, `test-seexpr-ubsan` (with
  SeExpr), and on Linux
  `test-ffmpeg-leaks-asan` (it needs a compiler with
  `-fsanitize=address,thread,undefined`, and does nothing on MS Windows, where MinGW has no sanitizer runtime):
  `ctest --test-dir build -R '[-](a|t|ub)san([-]|$)'` (`[-]`: a value of `-R` can't start with `-`).
  CI's `linux-sanitizers` job (Ubuntu 26.04, #399, every pull request) builds with it and runs those that are
  reliable against Ubuntu's libraries, which are not built with TSan: the ASan and UBSan tests, and
  `test-readffmpeg-views-concurrent-tsan`, `test-writeffmpeg-codec-edit-during-begin-tsan`, `test-oiio-threads-tsan`,
  `test-oiio-layer-menu-tsan`, `test-ocio-processor-cache-renders-tsan` and `test-reader-hooks-tsan-debug`. It
  excludes (`ctest -E`) `test-ocio-processor-cache-tsan`, `test-oiio-ocio-reload-tsan`, `test-exr-tsan`,
  `test-exr-multiplanar-tsan` and `test-exr-tsan-debug`: TSan reports races that OpenColorIO's file cache (the purges during renders), its config's
  processor cache (the config changes during renders) and OpenEXR order with synchronisation it can't see. CI's
  `linux-tsan` job (weekly and manual runs only) runs all the ThreadSanitizer tests (`-R '[-]tsan([-]|$)'`) against
  OpenEXR, OpenColorIO and OpenImageIO built with TSan ([#471](https://github.com/NatronGitHub/openfx-io/issues/471)),
  at the versions of Ubuntu 26.04's packages (OpenColorIO 2.5.1 keeps the GetEnvVariable() race of OpenColorIO < 2.6
  that `test-ocio-processor-cache-tsan` checks):
  [`.github/workflows/tsan_libs_build.sh`](../.github/workflows/tsan_libs_build.sh) builds them, and CI caches them.
  `test-ocio-processor-cache-renders-tsan` is `ocio_processor_cache_test_tsan --no-purge-during-renders
  --no-config-change-during-renders`: the same tests without the purges and the config changes while 3 threads render,
  so that the concurrent renders are checked on every pull request; the purges and config changes during renders run
  only in `linux-tsan` and locally on macOS. On macOS, TSan ignores uninstrumented libraries
  (`ignore_noninstrumented_modules=1` by default on Darwin), so all the TSan tests run with MacPorts' libraries.
* `IO_TESTS_ACES_1_2_CONFIG` (empty): the `config.ocio` of [OpenColorIO-Configs](https://github.com/colour-science/OpenColorIO-Configs)' `aces_1.2`, with its `luts` (the `.spi1d` files are enough), for the ACES 1.2 part of `test-oiio-colorspace`; empty: the config of `IO_TESTS_ACES_1_2_DOWNLOAD`, else that part is skipped, with a `SKIP:` line;
* `IO_TESTS_ACES_1_2_DOWNLOAD` (`OFF`; CI's `linux`, `macos` and `windows` jobs: `ON` in the weekly and manual runs
  only, as every opt-in test that needs a download): without `IO_TESTS_ACES_1_2_CONFIG`, configuring downloads
  `ocio-aces_1.2-3af87f1.tar.xz` (4 MB) from `IO_TESTS_ACES_1_2_URL` (default: the
  [test-assets release](https://github.com/NatronGitHub/openfx-io/releases/tag/test-assets); a `file://` URL for a
  local copy) into `IO_TESTS_ASSETS_DIR` (default: `test-assets` in the tests build directory; build directories that
  name the same one share the download, under a lock, also when configured at the same time), with 3 tries 5 s
  apart, checks its SHA-256 (in `tests/CMakeLists.txt`, and in the release's `SHA256SUMS`) and unpacks it there. The download goes through CMake's libcurl, which honours the
  `https_proxy`, `HTTPS_PROXY`, `all_proxy` and `no_proxy` environment variables. A stamp file (`.sha256`) marks a
  complete unpack: configuring again downloads and unpacks nothing, unless the stamp is missing or the archive changed.
  A failed download, a SHA-256 that differs or a failed unpack stops the configuration, without a stamp. The archive
  holds `aces_1.2/config.ocio`, its `.spi1d` luts and its `LICENSE.md` (the
  [ACES licence](https://github.com/colour-science/OpenColorIO-Configs/blob/3af87f1d70ca3ea2a19cfd431b80de8014a00763/aces_1.2/LICENSE.md))
  from OpenColorIO-Configs at
  [3af87f1](https://github.com/colour-science/OpenColorIO-Configs/tree/3af87f1d70ca3ea2a19cfd431b80de8014a00763/aces_1.2).
  It is a truncated config: it leaves out the 431 MB of `.spi3d` luts of its Output colorspaces, which therefore don't
  work (the test doesn't use them; a test that does needs the full config, through `IO_TESTS_ACES_1_2_CONFIG`).
  [`make_aces_1_2_archive.py`](make_aces_1_2_archive.py) makes it, the same byte for byte (LF line endings):
  ```sh
  git -c core.autocrlf=false clone https://github.com/colour-science/OpenColorIO-Configs.git
  git -C OpenColorIO-Configs checkout 3af87f1d70ca3ea2a19cfd431b80de8014a00763
  python3 tests/make_aces_1_2_archive.py OpenColorIO-Configs ocio-aces_1.2-3af87f1.tar.xz
  ```
* `IO_TEST_PAFF_DIR` (`paff-assets` in the tests build directory): the field-coded H.264 files of `test-ffmpeg-read-paff`,
  which `make_paff_ramp.sh` makes ("Field-coded H.264 test files" below); without them, its PAFF checks are skipped;
* `IO_TESTS_TSAN_SUPPRESSIONS` (`tests/tsan.supp`): the ThreadSanitizer suppressions file of the TSan tests
  (`TSAN_OPTIONS=suppressions=...`); empty: none. For libraries built with TSan (CI's `linux-tsan`):
  [`tsan-libs.supp`](tsan-libs.supp), the races inside them that a newer upstream release fixes (one entry,
  `race:internal_exr_match_decode`: OpenEXR 3.1.13's half-to-float selection, fixed in OpenEXR 3.5.3). [`tsan.supp`](tsan.supp)
  has one entry, `called_from_lib:libOpenImageIO_Util.so` (OpenImageIO's thread pool), with its stacks, its reason and
  what it hides. TSan then ignores the interceptors (allocation, `memcpy`, mutexes) called directly from that library,
  also their synchronisation, while the accesses of instrumented code, ours included, are still checked. The same
  entries for OpenEXR and OpenColorIO gave "unlock of an unlocked mutex" reports (their mutexes are also unlocked from
  code that TSan sees), so on Linux the tests that need them run only against TSan-built libraries.

`ctest --output-on-failure` shows the output of the failing tests only: `tests/ctest_skips.sh build` lists what all
tests of the last run skipped (e.g. the sections of `test-ffmpeg-read-*` whose encoder is missing; CI runs it after ctest,
and adds one warning per test with skips). A test reports each part it does not run with a line that starts with
`SKIP: ` or `SKIPPED: ` (after optional blanks), followed by what is not run and why; only those lines are counted, not
summaries such as "3 plug-ins skipped". A line that starts with `NOTE: ` reports something to look at that skipped
nothing (e.g. a control clip of `test-ffmpeg-read-*` that no longer shows its bug): `ctest_skips.sh` lists and counts notes
apart from the skips (a notice per test in CI), and they don't fail `FFMPEG_READ_TEST_STRICT=1`. A test that can never
run on a platform is not registered there.

`bench-exr` is not a ctest test: `cmake --build build --target bench-exr`. Nor is `tests/nuke`, a local pytest
(sections 4b, 4c and 4d), except `test-nuke-harness`, its parts that need no reference host. The tests (ctest names,
or the prefixes of the groups above):

```sh
test-ffmpeg-read # FFmpeg reader-core: frame-accuracy + seek validation (test-ffmpeg-read-PART: one test per part of run_ffmpeg_read_test.sh)
test-ffmpeg-leaks-asan # the reader core frees what it allocates: LeakSanitizer on one clip (#519; Linux, IO_TESTS_SANITIZERS)
test-ofx-entrypoints # the OFX C entry points: plug-in count, identifiers, versions (the actions: test-ofx14)
test-render   # full WriteFFmpeg encode -> ReadFFmpeg decode round-trip
test-dnxhr444-noise # WriteFFmpeg DNxHR 444 on binary RGB noise: FFmpeg's encoder must not abort (#267)
test-writeffmpeg-encoder-corrections # WriteFFmpeg: Codec Options that FFmpeg's encoders mishandle are corrected with a warning (bf without AV_CODEC_CAP_DELAY #389, dnxhd qmax #330 and 10-bit mbd=rd #269); the wrong timecode track rate of FFmpeg 9.1 (12.5 fps) and 8.0.4, 8.1.4, 9.0.3 (119.88 fps) is warned about (#255)
test-writeffmpeg-begin-failure # WriteFFmpeg: a failed beginSequenceRender after a render, then endSequenceRender (#289)
test-writeffmpeg-dnxhd-profiles # WriteFFmpeg: each DNxHD/DNxHR profile in 1080p and 720p uses the expected CID (#305); DNxHR below 256x120 fails clearly (#248); 1080i (#332), thin raster (#314), DNxHR 444 Y'CbCr (#315); a resized image keeps its shape (#514)
test-writeffmpeg-field-order # WriteFFmpeg: ProRes and v210 movies have the field order of the Field Order param (#332)
test-writeffmpeg-generic-tags # WriteFFmpeg: Codec menu FourCCs, Y'CbCr range and NCLC tags from FFmpeg's generic API (#344, #340)
test-writeffmpeg-quicktime # WriteFFmpeg: QuickTime compressor names, DNxHD depth with Alpha (#335)
test-writeffmpeg-prores-rates # WriteFFmpeg: each ProRes profile keeps its data rate, larger than the one before (#335)
test-writeffmpeg-rawvideo-riff # WriteFFmpeg rawvideo in AVI and Matroska: the RIFF pixel formats round-trip, and the selected formats (#344)
test-ffmpeg-refusal-messages # WriteFFmpeg and ReadFFmpeg: a refused codec or container says why (#209)
test-readffmpeg-webm-alpha # ReadFFmpeg: the alpha of VP9 in WebM with the libvpx-vp9 decoder, else a warning that it is read as opaque (#642)
test-writeffmpeg-alpha-follow-ups # WriteFFmpeg: alpha-dropped warning, persistent message not set again, silent open test (#149)
test-writer-no-alpha-colors # WriteFFmpeg, WritePNG, WriteOIIO: the colors of a premultiplied input are not divided by the alpha for a file without alpha (#868)
test-writeffmpeg-encode-failure # WriteFFmpeg: frame 1 is aborted or fails while other threads wait (#288)
test-writeffmpeg-encode-failure-disk-full # the same, frame 1 fails to be written (#288; not on MS Windows)
test-writer-disk-full # WriteOIIO and WritePFM: a write that runs out of space fails the render (#292, #362, #294; not on MS Windows)
test-writeoiio-files # WriteOIIO: multi-part EXR and OpenJPH files, which OpenImageIO writes by name (#362); JPH files, when OpenImageIO passed the .jph check (#732, #733); EXR zstd and lj2k warning (#171); LJ2K Quality shown only for EXR + lj2k; PFM row order (#476); PFM of Alpha and RGB inputs, raw values bit for bit; 2 channels to PFM and HDR, written with a zero third, and Alpha to HDR and IFF, written as gray (not with ACES Compliant); RGBA source or layer to PFM, PPM and HDR, written as RGB, with a warning that the alpha is dropped; JPEG XL quality (Natron#980); EXR and TIFF textures, Wrap Mode S and T (#81, #835); Display P3 PNG tagged with cICP from its Color Interop ID (#82); Output Components shown in a multi-planar host (#540)
test-writeoiio-views-rod # WriteOIIO: a 2-view EXR whose views have different RoDs, Views All: each part of a view has the RoD of its view, a single part their union, every part one display window; the output of each view is its input view (#742), converted when its components differ (#758); with one view selected, another view outputs it and writes nothing (#757); Clip To RoD shown in a format with a display window, any Format Type (#593)
test-writeoiio-exr-features # WriteOIIO: Tile Size Custom (#682), ACES Compliant, Autocrop, and the EXR channel names (Standard Layer Names, Hero View, Truncate Channel Names, First Part Layer) (#619); a layer that a view lacks, with each Parts option (#680)
test-writeoiio-windows-metadata # WriteOIIO: Clip To RoD writes the data and display windows in DPX, RLA and EXR, a RoD past the format cropped in DPX, a TIFF of a format at a negative offset moved to (0,0), the windows of a project format not at (0,0) with Clip To RoD (#558); the PixelAspectRatio of the output format (Input, Project, Fixed) in EXR, TIFF and DPX, and with Clip To RoD the display window in the source's pixels; the Metadata param, typed and guessed attributes, SMPTE timecode and keycode, refused and invalid lines (#81); wrapmodes in plain EXR and TIFF files, refused in a texture (#835); DateTime from SOURCE_DATE_EPOCH
test-writeoiio-clip-prefs # WriteOIIO: the getClipPreferences that finds the output plane again sets the clips and the Process checkboxes from Output Components, in the Writer and General contexts (#536); a selected output layer that the input loses, or that a load gives while the input lacks it, stays in the menu and fails the render
test-writeoiio-views-hidden # WriteOIIO: Views, hidden by the host for a %V view pattern, stays hidden after getClipPreferences, a change of the project's views and a compression change, and each view asks for its own input view; an EXR file name shows it, a TIFF one hides it
test-icc-profile # WriteOIIO and WritePNG: the ICC profiles generated from OCIO colour spaces (tests/icc.ocio, and an OCIO 1 config through the fallback) match OCIO through lcms2; they and From File profiles are embedded, generated once per sequence; None writes the same files (#82); the fallback's warning only after a sequence that embedded the profile, never instead of a frame's error (#527); in a build without the generator (no lcms2), From OCIO Colour Space fails the render with its message
test-writer-umask # with umask 000 (DaVinci Resolve), WriteOIIO, WritePFM, WritePNG and WriteFFmpeg write files of mode 0644, not writable by everyone, also over an existing 0666 file; with umask 002, 0664; a file that a render keeps (Overwrite unchecked) keeps its mode (#458; not on MS Windows)
test-writer-remove-partial-file # a failed or aborted render of an image file leaves no partial file (#251; the WritePNG part: not on MS Windows, needs libpng)
test-premult-rule # GenericReader (ReadOIIO) and GenericWriter (a test writer, WritePNG) (un)premultiply by the Reference rule at the edge alphas, around the conversions of swap.ocio; the round trips give back the image at every alpha > 0 (SupportExt#414; the WritePNG part needs libpng)
test-writer-no-alpha-premult # GenericWriter: a writer that expects premultiplied colours, for a format without alpha (WriteOIIO's JPEG, HDR, PNM), gets the input's RGB as it is, with and without a color conversion, from a premultiplied or an unpremultiplied input
test-swscale-exact # ReadFFmpeg/WriteFFmpeg Y'CbCr <-> RGB conversions give exact values (#207, #220, #316)
test-writeffmpeg-param-change # WriteFFmpeg: param and clip changes, sync private data, during a render (#304)
test-writeffmpeg-codec-params # WriteFFmpeg: the settings and pixel formats of each encoder, and its movies (#343)
test-writeffmpeg-codec-edit-during-begin # WriteFFmpeg: the Codec edited during beginSequenceRender (#319)
test-writeffmpeg-codec-edit-during-begin-tsan # the same with ThreadSanitizer: no data race (IO_TESTS_SANITIZERS)
test-writeffmpeg-pixfmt-choice # WriteFFmpeg: the selected pixel format fits the Pref. Pixel Coding (#218); pixel format codings (#403); libx265 with and without alpha (#136)
test-writeffmpeg-selected-encoder # WriteFFmpeg encodes with the encoder selected in the Codec menu (#348)
test-writeffmpeg-missing-encoder # WriteFFmpeg fails the render if the selected encoder is missing (#388)
test-writeffmpeg-hardware-encoders # WriteFFmpeg: the hardware encoders of the Codec menu, by capability, at its end; a project with a missing one fails (#76)
test-writeffmpeg-encoder-platform-hints # WriteFFmpeg: the hint of each hardware encoder of the Codec menu says where it works, a software one's does not (#660)
test-writeffmpeg-hardware-fallback # WriteFFmpeg: a hardware encoder that does not open: the warning, Software Fallback on and off, the Hardware Encoders button (#76)
test-writeffmpeg-videotoolbox # WriteFFmpeg: VideoToolbox round trips, PSNR bound, hardware or Apple's software encoder (#76; macOS only, skipped where neither opens)
test-writeffmpeg-format-from-filename # WriteFFmpeg: the Format menu entry chosen from the output filename (#382)
test-readffmpeg-timecode # ReadFFmpeg: the Start Timecode param shows the timecode of the file (#206)
test-readffmpeg-info # ReadFFmpeg: the File Info and Frame Info buttons (#520)
test-readffmpeg-film-grain-h274 # ReadFFmpeg: H.274 film grain in H.264 (also with B-frames) and HEVC: File Info and Probe Film Grain say whether it is applied (#706), and every frame that Apply Film Grain changes; H.264 with B-frames and model 1 (also from a later picture on) unchanged, decoded with one thread from its first frame with grain on the FFmpeg versions whose frame threads break it, and H.264 without grain kept on frame threads (#748)
test-readffmpeg-destroy-closes-file # ReadFFmpeg: DestroyInstance closes the movie, before Unload (#290)
test-pfm-read-errors # ReadPFM's RoD fails on a header with an invalid size (#296)
test-writer-render-scale # the writers (Writer context) at a render scale equal to Proxy Scale (0.5, 0.75) write the output RoD at that scale to Proxy File and keep File; another scale, an empty Proxy File, or Proxy File equal to File fails; an interactive render at that scale that would write a file fails; the General context and non-uniform scales fail; WriteOIIO's and WriteEXR's EXR proxy holds its proxy scale, which ReadOIIO and ReadEXR read back (Natron#2413)
test-writer-no-overwrite # WriteFFmpeg, Overwrite unchecked: a new movie is written; an existing one fails the render and is kept (#470)
test-writer-overlapping-begin-end # WriteFFmpeg: the end of a rejected begin (or none) doesn't end the active movie render (#507)
test-display-time-offset # ReadFFmpeg and WriteFFmpeg: the frames in their messages include the display time offset (#237)
test-writer-sequence-guard # two overlapping one-frame sequence renders of an image writer both succeed; WriteFFmpeg: a file change from .mov to .png during a render doesn't block the next one (#470)
test-writeffmpeg-interactive # WriteFFmpeg writes a movie when the host sets kOfxPropIsInteractive for several frames (#460)
test-writer-input-connect # connecting the input keeps the Input Premult that the user set (#457) and the Output Components (#522); WriteFFmpeg follows the input's FPS in a new instance, keeps a saved FPS (#521), and clears an earlier error (#548)
test-writer-input-connect-ubsan-debug # the same in a DEBUG build, with UBSan (#522; IO_TESTS_SANITIZERS)
test-spec-statuses # the writers fail with kOfxStatFailed and a message, also for a reversed render window (#545); the test host brackets instanceChanged (#473, #474)
test-writer-int-ranges # GenericWriter and WriteFFmpeg with host values out of the range of int, with UBSan (#184)
test-readffmpeg-views-concurrent # ReadFFmpeg: concurrent renders of the views of a stereo movie get their own view (#291)
test-readffmpeg-views-concurrent-tsan # the same with ThreadSanitizer
test-layers   # ReadOIIO EXR channel names -> views/layers (multi-view EXRs); a multiView attribute that is not an array of strings is ignored (#557); which subimages are layers, and their indexes in the file (#563); which MIP levels ReadOIIO reads at scales below 1, on synthetic specs (decoded levels rounded up, a JPEG 2000 image offset on and off the level grid, stored levels exact only, odd heights; #73)
test-reader-hooks # GenericReader's isOutputFrameVarying()/getRenderTime()/refreshFrameBounds()/clipToFile()/getFrameBoundsAndMipmapLevel() hooks (#96, #163, #232, #73); a render window not in the output image fails (#545); tile rounding (#564), empty render windows (#568); IOUtility's proxyScaleFromFloat() and isAtProxyScale() (the proxy scale of a file)
test-ocio-cdl # OCIOCDLTransform's Export writes a .cc file that OCIO reads back; the premult checkbox and the input (#457); the mask weight clamped in version 2, not in version 1; OCIOFileTransform's CCC Id param, and an empty File (the identity: a render copies the source, RGBA and RGB); with AddressSanitizer
test-ocio-cdl-gl # the same in a host with OpenGL render: the OpenGL render support follows Mix and the Mask
test-ocio-gl-render-glctx # the OCIO plug-ins' OpenGL render, in an offscreen OpenGL context, matches their CPU render: OCIOFileTransform's alpha-kept and alpha-processed shaders on a matrix that changes alpha, OCIOCDLTransform (a changed grade, bounds off the origin), OCIOFileTransform (1D and 3D LUTs), OCIONamedTransform, OCIODisplay's saturation, inverse direction and Matte overlay, and the working space (#753, #789, #766; macOS, and Linux with OpenGL::EGL)
test-ocio-processor-cache # the OCIO plug-ins' processor caches and configs: concurrent renders, changed config or context, Reload, purge caches (#275, #282-#284, #361, #402); the mask clamp of each masked OCIO plug-in, in both versions
test-ocio-processor-cache-tsan # the same with ThreadSanitizer (IO_TESTS_SANITIZERS)
test-ocio-v2 # OCIO 2 features (tests/v2.ocio): OCIODisplay's View menu follows the viewing rules, a view transform renders, named transforms in OCIOColorSpace's menus; the Display menu follows a new config (#354)
test-ocio-v2-cascading # the same program, in a host with cascading menus: the named transforms' entries are family/name (#354); a "/" in a name is not a submenu (#724)
test-ocio-v2-not-natron # the same program, in a host that is not Natron: OCIODisplay's display and view follow a new config (#718)
test-ocio-features # the reference host's features that the OCIO plug-ins follow (tests/ocio_features.ocio): OCIODisplay's Saturation, Direction Inverse and Matte overlay channel view, the Working Space of OCIOCDLTransform and OCIOFileTransform, OCIOLookTransform's Ignore Errors; none in version 1 (#766)
test-ocio-features-no-ocio # the Working Space with $OCIO unset: scene_linear, shown as text, and OCIOCDLTransform and OCIOFileTransform apply their transform as it is (#766)
test-ocio-plugin-base # the OCIO plug-ins' shared render and messages (tests/v1.ocio): version 2 keeps alpha bit for bit, version 1 hands it to OCIO (#723); a param change keeps a config's error (#728); the Help message's header (GenericOCIO::helpHeader()); version 2 and OCIONamedTransform (un)premultiply by the Reference rule (also with Invert, at Mix 0.5; an identity transform stays an identity, which renders as the source), at the alphas 0, -0, -1, -inf, 0.25, 0.5, 1, 1.5, +inf and NaN, version 1 by its released rule (#765)
test-ocio-named-transform # OCIONamedTransform (tests/ocio_nt): menu, renders, name lookup, errors, context, mask/mix/premult, alpha kept bit for bit, config changes and loaded projects
test-ocio-named-transform-not-natron # the same in a host that is not Natron, without cascading menus
test-ocio-named-transform-builtin # OCIONamedTransform with a built-in OCIO config (OpenColorIO 2.4 and later, else skipped)
test-ocio-default-a # a new OCIOColorSpace, OCIOLookTransform or OCIODisplay (tests/ocio_default/a.ocio, scene_linear and reference differ): version 2 takes scene_linear, as the reference host, version 1 reference; no declared default, so always saved (#720)
test-ocio-default-b # the same with b.ocio, without the role reference: version 2 renders at its defaults; version 1 keeps the name reference
test-ocio-default-b-not-natron # the same with b.ocio, in a host that is not Natron
test-ocio-default-c1 # the same with c1.ocio, without scene_linear: version 2 takes the config's default role
test-ocio-default-c2 # the same with c2.ocio, without scene_linear, reference or default: version 2 takes the first colorspace
test-ocio-default-d # the same with d.ocio, without the role reference but with default: version 1's menu reset gives default (#783); OCIOLookTransform's Look, a saved string param, filled with the first look, version 1's saved menu index, a menu with an expression and an index past the looks; the Look menu, Append and Single Look shown once a config that loads is set (#783); the Look menu rebuilt on a config-file change by the user or by a script
test-ocio-default-d-not-natron # OCIOLookTransform in a host that is not Natron: the Look menu, Append and Single Look are hidden with the node's own config file, and shown again with that of $OCIO (#783)
test-ocio-default-builtin # the same with OCIO's built-in cg config, without the role reference (OpenColorIO 2.4 and later, else skipped)
test-ocio-default-nonascii # a.ocio in a folder whose name is not ASCII, set in $OCIO (on Windows, in the wide environment): the config file param's default is that path, in UTF-8, and the config loads (Natron#1081)
test-ocio-static-params # the OCIO colorspace params and the like don't animate: descriptors, keys of an old project, menus, Swap (#544)
test-runscript # RunScript: stderr line splitting (all systems); on MS Windows, quoting, program/batch/shebang launch, abort, a sorted environment block, WSL's bash.exe skipped or rejected, also through an alias of the system directory, which a Unix-style name skips in the PATH too, stderr that is not UTF-8 read in the OEM code page, the private directory removed with what the script wrote in it (not a junction's target), stale private directories of dead processes removed (only those), and the Windows PowerShell 5.1 option allowlist checked with the real powershell.exe (#131); on POSIX, an aborted render kills the script and its process group (#287), a render at scale 0.5 fails with an error message (#438), InstanceChanged and getRegionsOfInterest at scales 0.75 and 0.5 succeed (#194), and a script that can only be written in part (RLIMIT_FSIZE of 64 bytes) fails the render instead of running
test-oiio-threads # OIIO's thread pool is stopped by the last OIIO instance's destruction and the last OIIO plug-in's unload
test-oiio-threads-tsan # the same with ThreadSanitizer (instances counted from several threads)
test-exit-without-unload # a host renders ReadOIIO, destroys the instance and exits without kOfxActionUnload (10 times)
test-raw-unload # a host renders a DNG file with ReadOIIO (LibRaw, OpenMP), unloads IO.ofx, keeps running, exits (5 times)
test-sequence-parsing # SequenceParsing: its own test (patterns, views, UTF-8, negative frames, %d, padding, int limits) and UTF-8 cases (UBSan)
test-oiio-edge # OIIOResize and OIIOText with degenerate inputs (empty source, huge RoDs and positions, missing font); images and render windows they can't render fail with kOfxStatFailed and a message (#494, #545); OIIOResize keeps a Type, Size or Format set before the Source is connected (#523), and selects the source's format on the first connection (square_2K included), and its Format gives the size of the format in pixels with and without multiple clip PARs, and its Size is in pixels in version 3
test-exr      # ReadEXR: pixels, data/display windows, UINT, luminance/chroma and luminance files (#641), truncated file, concurrent renders, layers, views; ReadOIIO: deep files read flattened (#641)
test-exr-tsan # test-exr, built with ThreadSanitizer
test-exr-ubsan # test-exr, built with UndefinedBehaviorSanitizer
test-exr-tsan-debug # test-exr and test-reader-hooks, DEBUG builds with ThreadSanitizer
test-reader-window # ReadOIIO, ReadPFM, ReadPNG: narrow render windows, render scales (1/2, 1/4, 0.75, 1/3, 0.5 x 0.75, 1 x 0.5, 2), rewritten files, ReadOIIO windows at the limits of int (#466, #485), ReadOIIO display window params shown for the formats with a display window (#335), ReadOIIO multi-resolution files at scales below 1, from their MIP levels (#73, #563, #566), and the reduced resolutions of JPEG, JPEG 2000 and HTJ2K files (#73) (ASan, UBSan, guard pages); test-reader-window-multiplane: its 2-part EXR run in a Natron-like host, and 2-part MIP-mapped EXRs written with the OpenEXR API (both parts with levels, or only the first) read at scales below 1 (#73); test-reader-window-raw-fringes (with LibRaw): the colour fringes of LibRaw's half-size image of Bayer and X-Trans files at an edge (a stock LibRaw, or one centred by the half-size centring patch), ReadOIIO's RAW output at scale 1/2 from that level, and LinearRaw DNGs read at full resolution (#647, #703, #704)
test-oiio-layer-menu # ReadOIIO: the output-layer menu rebuilt by a file change while renders and isIdentity run on other threads (#298); the pages of a pyramid or multi-page TIFF are not layers (#563); the parts of a stereo EXR file, and the options that Natron 2.5.0 saved for them
test-oiio-layer-menu-tsan # the same with ThreadSanitizer (IO_TESTS_SANITIZERS)
test-oiio-ocio-reload # ReadOIIO renders on one thread while the main thread sets its OCIO config file param to $OCIO and to a missing file, 10000 times: its persistent warning read the main thread's config, which Natron crashed on (a null config); a render with a config that didn't load names that file, not the current param
test-oiio-ocio-reload-tsan # the same with ThreadSanitizer, which reported that data race on every run without the fix on macOS (IO_TESTS_SANITIZERS; not in CI's linux-sanitizers job: false positives of uninstrumented OpenColorIO)
test-oiio-one-channel # ReadOIIO: files of one channel (and of a channel and alpha) by channel name, as the reference host (tests/nuke): A (alpha) is Alpha, R, G or B that color only, any other channel (Y, a grey TIFF, PNG, JPEG or PNM file, Z, mask) grey RGB, rendered as guessed, as RGBA and as Alpha; a one-channel layer next to another layer (Y and Z) read as its layer; grey TIFF files whose PhotometricInterpretation is MinIsWhite read inverted in 8, 16 and 32 bits (not their alpha), a floating-point one as it is; test-oiio-one-channel-multiplane: also the Output Layer menu, a layer picked in it (depth.Z: RGB), a layer of two channels without alpha (uv) read as RGBA ((u, v, 0, 1)) and into Alpha (1, #741), and a Read restored from a Natron 2.5.0 project ("Color.Alpha" and Alpha: RGB for a Y file, unchanged for an alpha file or after a file change; "depth.RGBAZ", a layer of 5 channels: depth.RGBA, its first 4), in a Natron-like host
test-oiio-colorspace # ReadOIIO: the File Colorspace of a file from its oiio:ColorSpace (lin_p3d65_scene, lin_rec2020_scene as in an Ultra HDR JPEG file, also srgb_rec709_scene and g22_rec709_scene): the colorspace of the config by name or alias, by Color Interop ID, or as OCIO's IdentifyBuiltinColorSpace() finds it, else the guess from the bit depth (sRGB for an 8-bit file, also when its colorspace is one the config lacks, e.g. Rec709 for a PPM file, or a known ICC profile name such as "HDTV (Rec. 709)" in a TIFF file) with a persistent warning that names the File Colorspace, set when the file is set and after each render, until the user sets the File Colorspace (even to the guess); the pixels against OCIO's conversion (#644)
test-png-corrupt # ReadPNG and WritePNG on libpng errors: corrupt PNG files fail cleanly, with kOfxStatFailed (#494) (ASan, UBSan, no leak)
test-reader-late-guess # GenericReader: a file that is missing when the File is set keeps the reader's default params (e.g. the scene_linear role for a JPEG file); they are guessed when the project loads with the file there (guessParamsPending), except the File Colorspace that the user set and the params that the user changed; a project saved without guessParamsPending (Natron 2.5), or a file still missing, changes nothing; the frame range of a sequence or a video (1..1 while it was missing) is found then too, as an edit of the file name finds it (a numbered still: one file in Natron), unless the user set First or Last Frame, with the Starting Time or Time Offset that the user set kept; a video also gets its frame rate and Start Timecode; a proxy file missing when it is set gets its proxy scale at that load too (proxyScalePending), except a Proxy threshold that the user set (ReadOIIO, ReadEXR, ReadFFmpeg; needs the ffmpeg CLI)
test-reader-window-host # the same readers and ReadFFmpeg in a host built on openfx's HostSupport (needs expat, oiiotool, ffmpeg); only without IO_HOSTDEMO_TESTS, which runs io-reader-window instead
test-ofx14    # every plug-in described, instantiated and rendered in an OFX 1.4-only host (and the full host); half float images that a filter or reader didn't declare fail with kOfxStatFailed and a message (#494); a reversed render window fails or renders nothing (#545)
test-ofx14-scan # the same after a plug-in scan (Load, Describe, then Unload of every plug-in, openfx #174)
test-ofx14-scan-asan # the same, built with AddressSanitizer
test-ofx14-rowbytes # every plug-in with images in padded and top-down rows (negative kOfxImagePropRowBytes), with ASan and UBSan's pointer-overflow and enum checks (#456)
test-ofx14-choices # every Choice param of every plug-in out of its range (-1, its number of options, INT_MAX), with ASan and UBSan's enum check: no crash; the render fails with an error where the option selects what is rendered or written (WritePNG's Bit Depth crashed, #299)
test-seexpr   # SeExpr's frames needed, cpixel() domain (black beyond 1e100, as the frames needed, #489) and param variables at the render time, SeNoise/SeGrain degenerate params (the SeExpr of the build, SEEXPR_HOME); a render window not in the output image fails (#545); Impulse at pixel edges, interp numbers; the mask weight clamped in the new versions, not in the old ones; SeExpr's Format region in pixels in version 3, not in version 2; SeGrain 2's noise transform, 2-D size and alpha mask, its presets' Correlation, SeGrain 1's output unchanged (#653), SeGrain 2's PAR and size 0 (#777); SeNoise 2's X Rotate, Y Rotate and sample position as NoiseOFX's, SeNoise 1's kept (#731); SeNoise's Reset Center at a scale near DBL_MAX (#714); SeNoise's noise 0 where its coordinates would overflow SeExpr's lattice index (#779)
test-seexpr-ubsan # the same, built with UBSan (IO_TESTS_SANITIZERS; libSeExpr's own conversions only with a libSeExpr built with UBSan)
test-nuke-harness # tests/nuke without the reference host: the rule of its parity fixtures (test_conftest.py), harness.py's runs of the reference host through refhost.py (test_harness.py), ocio.py's search for the reference's OCIO configurations (test_ocio.py), where Python, 3.10 or later, has pytest, NumPy and OpenImageIO's module
test-time-domain # the time domain of SeExpr, SeExprSimple, SeNoise and RunScript (all non-mask inputs optional): the union of the connected non-mask inputs in the general context (an infinite start or end stays infinite), not trapped without inputs or in the other contexts (Natron#3010)
bench-exr     # not a test: ReadEXR's render time, 2048x1556 RGBA half, ZIP/PIZ/DWAA (EXR_THREADS=n: OpenEXR's threads)
```

Requires: a C++17 compiler, CMake, `pkg-config`, and dev libs for FFmpeg, OpenColorIO 2.x,
OpenImageIO (+ `fmt`), plus the `ffmpeg` and `oiiotool` CLIs for the media harnesses (`test-ffmpeg-read-*`, a bash script, with
`FFMPEG_READ_TEST_BIN`, required: the `ffmpeg_read_test` to run, which ctest sets, e.g.
`build/tests/ffmpeg_read_test` by hand; `reader_window.sh`, which writes its files with both).

## The tests

### 1. `test-ofx` — OFX entry points, plugin code linked directly

This is the "unit test the OFX entry points / integrate against the real plugin
code" suite. It compiles the plugin translation units (`ReadFFmpeg`, `WriteFFmpeg`,
`ReadOIIO`, `WriteOIIO`, `RunScript` + their in-repo deps) and links them with
the OFX C++ **Support library** (`openfx/Support/Library/ofxs*.cpp`), which
provides the C-ABI entry points `OfxGetNumberOfPlugins` / `OfxGetPlugin`.
No `.ofx` bundle, no `dlopen`, no external host.

* `ofx_entrypoints_test.cpp` (`test-ofx-entrypoints`) — verifies the C-ABI: `OfxGetNumberOfPlugins() > 0`,
  each `OfxGetPlugin(i)` has the expected `pluginApi`, identifier, version, and
  non-null `setHost`/`mainEntry`.

The action dispatch (`setHost` -> `kOfxActionLoad` -> `kOfxActionDescribe` -> `kOfxImageEffectActionDescribeInContext`
in each context -> `kOfxActionUnload`) is tested for every plug-in of IO.ofx by `test-ofx14` and its variants
(section 1f3), which also check the declared file extensions of the full host's runs (`test-ofx14-full` and the
others with `--full`), as described below (`checkDeclaredExtensions()` in `ofx14_host_test.cpp`; it replaced
`ofx_actions_test.cpp`, #499).

The full-host runs of `test-ofx14` print the extensions of ReadFFmpeg and WriteFFmpeg, and check them (issue
[#335](https://github.com/NatronGitHub/openfx-io/issues/335)): those of the usual video containers, also of the
demuxers that declare none (mpeg, mpegts, mxf, asf, and the extensions of the files that WriteFFmpeg writes in
their formats, e.g. `vob`, `m2t`, `wmv`), and no demuxer or muxer name (`matroska`, `image2`,
`png_pipe`, `md5`), none of a sample of the audio, music, subtitle and playlist formats that
`FFmpeg/FFmpegFile.cpp` leaves out (`wav`, `ec3`, `wma`, `mid`, `m3u8`, `scc`, ...), no image format of the OIIO
and PFM plug-ins, all in lower case.

They also check WriteOIIO's extensions (issue [#80](https://github.com/NatronGitHub/openfx-io/issues/80)): only those that OpenImageIO can write, without the formats
that it only reads or that are not files, and with the common ones. `jph` must be absent, unless the configure-time
check of OpenImageIO's `.jph` output passed, and then it must be present (issues #732, #733). That check
(`cmake/IOCheckOIIOJphOutput.cmake`, which builds and runs `cmake/oiio_jph_output_check.cpp` with the OpenImageIO
of the build) writes `.jph` files as WriteOIIO does: RGBA in uint8, uint16 and float, with no compression and with
htj2k256 and htj2k32, a greyscale file (htj2k256), and a file through an IOProxy. Each must be a JPH file (the
JPEG 2000 signature box, then a valid File Type box with the `jph ` brand) and read back with its pixels. An OpenJPH
error (an invalid code block size) must be reported, by a call that returns false with an error message, not thrown.
A scan line written after the image, and a tile written after `close()` or after a failed `open()`, must not crash,
abort or throw. The configure prints its result, `OpenImageIO .jph output: ON`, or
`OFF` with the checks that failed (and the check that was running if the program stopped); its output is in
`<build>/CMakeFiles/io_oiio_jph_check/run.log`. It is the compile definition `OFX_IO_OIIO_JPH_OUTPUT_OK` of the
bundle and of these tests: OpenImageIO 3.2.3 fails it, Natron's patched OpenImageIO passes it. The CMake cache
variable `OFX_IO_OIIO_JPH_OUTPUT` sets how the result is used: `AUTO` (the default) as above, `ON` makes a failed
check, or one that can't be built or run, a configure error that names the failing check (and a build without
WriteOIIO an error), and `OFF` never offers
`.jph` and doesn't run the check.

RAW support (LibRaw, which may need OpenMP) is only built when the bundle has it (`IO_TESTS_WITH_LIBRAW`); it is not needed to exercise the entry points.

`kOfxActionCreateInstance` + the render action are covered by `test-render`
(section 1b), which drives a full encode/decode round-trip through the plugins.

### 1b. `test-render` — full encode/decode round-trip through the plugins

`ofx_render_test.cpp` uses an extended in-process host (`ofx_test_host.h`) with param *values*, image
clips with pixel buffers, and the `FnOfxImageEffectPlaneSuiteV2` so it can drive
the real render pipeline, linked directly (no host binary):

* **WriteFFmpeg**: `CreateInstance` (Writer) -> set the `filename` param ->
  `beginSequenceRender` -> `render` each of 10 frames of a gray ramp
  (frame N gray = N/11) -> `endSequenceRender`. The plugin encodes a real
  ProRes `.mov` (confirmed by `ffprobe`: prores, 128x128, 10 frames).
* **ReadFFmpeg**: `CreateInstance` (Reader) -> filename `changedParam` ->
  `getClipPreferences` (which requests RGB output) -> `getRegionOfDefinition`
  (returns the encoded 128x128) -> `render` each frame into a host output image.
  The decoded gray levels ramp 0.091..0.909 (== N/11), i.e. the decode
  round-trips the encode.
* **ReadFFmpeg missing frames** (issue #134): extend the frame range to
  0..N+3 and render frames 0 and N+3, which the movie doesn't have, with each
  "On Missing Frame" option, into an image filled with NaN. Hold previous, Load
  next and Load nearest render the first or last frame of the movie, Error fails
  with a persistent message, Black renders transparent black (also with RGBA
  output: alpha 0, not the opaque alpha 1 of the movie); no NaN may remain on
  success. Then a movie written with Fast Start is truncated in the middle of its
  `mdat` atom: frame 1 is decoded, and frame N, which is in the movie but can't be
  decoded, fails with a persistent message whatever the option (Black only applies
  to frames outside of the movie).
* **Container round trips**, one table of cases (a case whose encoder is missing prints a `SKIP:` line, and so does
  an AV1 case whose container does not take libaom-av1; an AVI case that can not be written fails):
* **AVI with B-frames** ([#339](https://github.com/NatronGitHub/openfx-io/issues/339)): WriteFFmpeg
  writes H.264 and MPEG-2 with B-frames in AVI, which has no PTS, and ReadFFmpeg must read them back.
* **Matroska at 24 fps** (PR #138): WriteFFmpeg writes a 24 fps MKV (millisecond
  timestamps) and ReadFFmpeg must decode every frame with the right content.
* **AV1 in Matroska and MP4** ([#247](https://github.com/NatronGitHub/openfx-io/issues/247)): the same with
  libaom-av1 (skipped without the encoder), which gives its packets a duration in the codec time base: the
  movie must last N frames, and the last frame must not be lost.
* **WriteFFmpeg views** (issue #116): render views 1 and 0 of each frame (view
  1 is the negative of the ramp), view 1 first, then view 0 first. The movie
  holds a single view, view 0, whatever the order: ReadFFmpeg must decode the
  ramp. With beginSequenceRender for view 1
  ([#129](https://github.com/NatronGitHub/openfx-io/issues/129)), the movie
  holds view 1 (the negative ramp), also when only view 1 is rendered, and when
  an interactive beginSequenceRender for view 0, which must fail, comes during
  the render; without a view in beginSequenceRender (an OFX 1.4 host), view 0.
  With beginSequenceRender for view 0 and only view 1 rendered, nothing is
  encoded: endSequenceRender must fail ("No frame was written to the file");
  but not when nothing is rendered, or when every render is aborted (then no
  movie is kept, since it would be incomplete).
* **WriteFFmpeg Codec Options / Format Options** (issue #71), in an MP4: encode
  MPEG-4 part 2 with Keyframe Interval = 5 (some P frames), then with the codec
  option `g=1`, which must override it (every frame decoded by libavcodec in
  the test is an I frame), and the format option `movflags=+faststart` (the
  `moov` atom must precede `mdat`). With Fast Start checked,
  `movflags=+use_metadata_tags` must be appended to the plug-in movflags
  (faststart kept, `mdta` keys written), and `movflags=use_metadata_tags` must
  replace them. Options the encoder or muxer does not apply must be reported
  in a warning (with the user's value). Spaces around `=` are allowed
  (`g = 1`, `bogus_sp= 'x=y:z'`), as in FFmpeg's `av_get_token`. Syntax errors
  (issue #109: a key without `=` as in `tune preset=slow`, an unquoted `:` or
  space in a key as in `g:=1` or `a :=1`, a `=` after a complete pair as in
  `g=1 =2`, an empty value, an unterminated single quote, double quotes) must
  make `beginSequenceRender` fail with an error that says what is wrong and at
  which character, and so must invalid values (`g=abc`, `write_tmcd=abc`).
  Issue [#127](https://github.com/NatronGitHub/openfx-io/issues/127): the ffmpeg
  command line (`-preset slow`, `preset slow`, `-bf`) gets a hint
  (`write "preset=slow", not "-preset slow"`), positions count UTF-8
  characters, not bytes, an empty quoted value or key (`g=''`, `a= ''`,
  `''=x`) is a "missing value" or "missing key" with its position, and a
  double quote is reported as such, also where it causes another error first
  (`x264-params= "keyint=1:bframes=0"`, `a "b"=1`).
* **WriteFFmpeg sets no param in beginSequenceRender** ([#398](https://github.com/NatronGitHub/openfx-io/issues/398)):
  the `codecShortName` param is set after `kOfxActionCreateInstance` to mpeg4,
  or to v308 when FFmpeg (9) has no v308 encoder, while the Codec param is
  ProRes 4444, and no `kOfxActionInstanceChanged` comes before the render. The
  test host counts the `paramSetValue` calls: `beginSequenceRender` must make
  none, and neither must the frames and `endSequenceRender` (ofxParam.h
  allows them only in `kOfxActionInstanceChanged` and interact actions); the
  movie must be mpeg4, or rawvideo with the v308 tag (skipped, with a SKIP
  line, when FFmpeg 8 has a v308 encoder). A project saved with v308 at the
  Codec index of rawvideo: the first `kOfxActionInstanceChanged` must set
  `codecShortName` to rawvideo and Pref. Pixel Coding to 4:4:4.
* **WriteFFmpeg, the file of each frame** (issues [#137](https://github.com/NatronGitHub/openfx-io/issues/137), [#140](https://github.com/NatronGitHub/openfx-io/issues/140)):
  from the second frame on, the file param names the open file through
  another path (`.` and `..` components, a `file:` url, a symbolic link to the
  directory, `/tmp` and `/private/tmp` on macOS, another case on Windows and
  on a case-insensitive file system): the frames are encoded (WriteFFmpeg
  writes the movie to a temporary file, so the file can not be hard-linked
  during the render; the `std::filesystem::equivalent()` fallback is thus
  covered on case-insensitive file systems, i.e. macOS, only); another file is an error. Not on Windows: a symbolic link
  in the path of the open file is retargeted after the first frame, and the
  next frames, rendered through the directory where the file is, are encoded;
  `dir/lnk/../file`, where `lnk` links to a directory elsewhere, is another
  file (lexically, it is `dir/file`), and is an error.
* **WriteFFmpeg start timecode** (issue #78): write short `.mov` and `.mp4`
  files with the `startTimecode` param set (including a drop-frame timecode at
  29.97 fps), and read them back with libavformat: the timecode (tmcd) track
  and the video stream must have the expected `timecode` tag, as `ffprobe`
  shows it. Invalid timecodes (syntax, field ranges, drop-frame frame numbers
  and frame rates, more than 255 fps in mov) must make `beginSequenceRender`
  fail without writing a file, and must be reported as soon as the param is
  edited; an empty one must write no timecode track. The cases are one table, and each prints its own section
  title (the container, the timecode, the frame rate, and whether it is valid).
  Issue #110: 47.952, 95.904 and 119.88 fps (drop-frame) movies must be written
  at 48000/1001, 96000/1001 and 120000/1001 fps (video stream and tmcd track);
  the 255 fps limit must only apply when a tmcd track is written (not in 3gp,
  nor with `write_tmcd=0`, but in 3gp with `write_tmcd=1`); and the persistent
  message must show all the current errors (timecode, and codec not supported
  by the container) after editing any param. MPEG-4 part 2 at 119.88 fps must be
  written at a rate close to 120000/1001 (40999/342, as the ffmpeg CLI does), and
  with the Format "Default", the format must be guessed from the filename param
  before the first render (a .m4v file has no 255 fps limit).
* **WriteFFmpeg color tags and Y'CbCr matrix, ReadFFmpeg round trip**: encode a
  constant color (0.8, 0.3, 0.1) with H.264 (libx264, MP4/MOV/Matroska), ProRes 4444
  and 422 HQ, and QuickTime Animation (qtrle, RGB), with the OCIO output colorspaces
  rec709, Rec2020, sRGB, Gamma2.2 and the linear ones of `test.ocio`, in SD (128x96) and
  720p. The stream must keep the primaries and transfer function of the OCIO
  colorspace (ProRes: only the transfer functions of SMPTE RDD 36, so sRGB is
  unspecified there, and the frame header must have the same codes as the stream),
  its Y'CbCr matrix must be BT.2020 NCL
  with the BT.2020 primaries, else BT.709 in HD and SMPTE 170M in SD, and `gbr` (RGB) for
  qtrle; the Y' that libavcodec decodes must be the one of that matrix
  (Y' = Kr R + (1 - Kr - Kb) G + Kb B, video range), and ReadFFmpeg (Auto matrix and
  range) must decode the color back within 0.01. In Matroska, the OCIO output
  colorspace must be in the `uk.co.thefoundry.Colorspace` metadata, and ReadFFmpeg
  must use it as its File Colorspace. DNxHR HQX and HQ (720p, Rec2020, and HQ in SD,
  rec709) must use the BT.709 matrix, the one of the DNxHD frame header that FFmpeg's
  encoder writes and FFmpeg's decoder uses, whatever the primaries and size; DNxHR 444
  is RGB (`gbr`). With the linear colorspaces of `test.ocio` (issue #222), the transfer
  function must be linear and the primaries those the name gives: BT.709 for
  "Linear sRGB / REC.709 D65", `lin_rec709_srgb` and `linear` (the reference of
  nuke-default), BT.2020 for "Linear Rec.2020", P3-D65 (SMPTE 432) for "Linear P3-D65",
  and unspecified for ACES2065-1 and ACEScg (AP0 and AP1 have no ITU-T H.273 code), with
  ProRes 4444 (ACES2065-1) too. A colorspace WriteFFmpeg doesn't know (ProRes 422 HQ, SD,
  AlexaV3LogC) still gets the default SMPTE 170M primaries and BT.709 transfer function.
* **WriteFFmpeg, Fixed Format**: the RoD has the size of the format in pixels, and not one more in x, once rounded
  outwards: HD at a pixel aspect ratio of 1.33 and 40/33 (1920 * 1.33 / 1.33 is just above 1920), and a ratio of 0,
  which is invalid and replaced by 1.
* **WriteFFmpeg, output RoD changed during the render**: from the second frame
  on, the render window and the source image are smaller (64x32) or larger
  (192x160) than the movie (128x128, the RoD at `beginSequenceRender`), as when
  Natron sets the project format from the first Reader once the render has
  started. The movie must keep its size, with the part of the image that is in
  the frame, and black elsewhere (ProRes, 16-bit buffer, and MPEG-4, 8-bit).
  WriteFFmpeg read the image as if it had the size of the movie: out of its
  buffer when it is smaller (a crash in NatronRenderer).
* **WriteFFmpeg libx265 with 1 or 2 frames** (issues [#217](https://github.com/NatronGitHub/openfx-io/issues/217), [#352](https://github.com/NatronGitHub/openfx-io/issues/352)):
  run first, 20 times each: libx265 leaves the dts of the first packets
  uninitialized when fewer frames than its B-frame delay are encoded. Each
  movie must have all its frames, and the dts of its packets must increase
  and not be after their pts. WriteFFmpeg replaces that dts, and must not log
  its garbage value as a warning (`invalid dts -4756802377372372607 for pts
  0`): only at the verbose level.
* **WriteFFmpeg uncompressed codecs** (issue #170): a color pattern (with an
  alpha ramp for the formats with alpha) is written with v210 and with
  rawvideo in QuickTime (2vuy, raw RGB and ARGB, v308, v408 and v410), Matroska, NUT and AVI. libavformat must read back the expected
  codec, tag and pixel format (and the BT.601 matrix in QuickTime and Matroska,
  also for the v308 and v410 encoders of FFmpeg < 9, since #210 tags every
  Y'CbCr stream; video range in Matroska), and ReadFFmpeg must decode the pattern exactly for
  RGB, or within the Y'CbCr conversion error. The pattern is 64x48 with values
  on the 8-bit grid, and also has values on no grid (as float, 10-bit and
  16-bit images: 16-bit RGB must be exact within 1e-4, a lower depth fails)
  and an odd size (63x47). RGB with 10 or 16 bits in QuickTime must write
  8-bit RGB with a warning (b48r is not written: QuickTime reads it
  byte-swapped), Y'CbCr with 12 or 16 bits v410; RGB with an odd width in
  QuickTime must write ARGB (FFmpeg and QuickTime do not read the padded RGB24
  rows); v210 with an odd width must fail with an error that contains "the
  v210 encoder may need a width that is a multiple of 2 with the yuv422p10le
  pixel format" (#208). A project saved with the v308 or v410 encoder must
  write rawvideo with the same tag when FFmpeg (9) does not have them, with a
  warning that is still shown after the render (and v308 in Matroska, whose
  RIFF set has it since #344). When a frame fails after a good one (another file in encode(),
  or an Output image that can not be fetched in render()) while a warning is
  set, the error must stay the persistent message after endSequenceRender.
  Every frame of the NUT files is checked, including the last one (#215).
* **WriteFFmpeg, odd sizes with chroma subsampling** ([#208](https://github.com/NatronGitHub/openfx-io/issues/208)):
  a 257x121 movie of two gray frames is written with MPEG-4 (4:2:0), DNxHR
  HQ (4:2:2), libx264 4:4:4 and ProRes 4444, and a 259x121 one with ProRes 422
  HQ. Not 257: FFmpeg's prores_ks rounds the chroma width down
  (`libavcodec/proresenc_kostya.c:363,593` in n9.0.2), and at a width of 16n+1
  it codes the last chroma column as 0 (green), so WriteFFmpeg refuses ProRes
  422 at 257x121 with an error that says it (#449). The stream must have that size
  and pixel format (not padded, nor 4:4:4), and ReadFFmpeg must decode the
  gray in every pixel, the last column and row included. libx264 refuses
  257x121 and 258x121 in 4:2:0, and 257x121 in 4:2:2: beginSequenceRender
  must fail without writing a file, with an error that contains "the libx264
  encoder may need a width and a height that are multiples of 2", "... may
  need a height that is a multiple of 2" or "... may need a width that is a
  multiple of 2". Encoders that are not available are skipped.
* **WriteOIIO** (regression test for issue #79): render a JPEG while the
  host's `clipGetImage` fails with `kOfxStatFailed` (input RoD outside of the
  render window), with the R/G/B/A checkboxes visible (as in Natron) and hidden.
  The plugin must write a black image the size of the render window. Same
  with a valid RGB source image whose bounds do not intersect the render
  window (all four R/G/B/A checkboxes checked, so the channels are packed):
  the written PNG and the output image must be black (run under ASan to
  catch the out-of-bounds read this used to cause).
* **WriteOIIO, no pending OpenImageIO error** (issue #228): create an instance
  and get its clip preferences with no file name and with an extension that
  OpenImageIO cannot write. `OIIO::geterror()` must then be empty (otherwise
  OpenImageIO prints the error when the process exits).

`test-dnxhr444-noise` (issue #267) runs `ofx_render_test OUT --dnxhr444-noise`: WriteFFmpeg encodes two
256x120 frames of binary RGB noise in DNxHR 444. FFmpeg's dnxhd encoder stores the qscale of each macroblock
in a `uint8_t` (`libavcodec/dnxhdenc.h:101`) while its default qmax is 1024, so on such images it used to
abort (`put_bits.h` assertion), which killed the host; WriteFFmpeg now limits qmax to 256, also when the Codec
Options set it. The frames must
encode, or fail with "Cannot encode frame". It is a test of its own, so that an abort only fails it.

`test-writeffmpeg-encoder-corrections` (issues #389, #330, #269, #255) runs `ofx_render_test OUT
--encoder-corrections`. WriteFFmpeg applies the Codec Options before it opens the encoder, and corrects what FFmpeg's
encoders mishandle, with a warning: `bf` for an encoder without `AV_CODEC_CAP_DELAY` (libxvid lost the frames it
held back, mjpeg refused to open; every frame must be decoded), a dnxhd `qmax` above 256 (binary noise in DNxHR 444
must not abort), and dnxhd `mbd=rd` in 10 bits (DNxHR HQX must decode within 0.05 of the image; in 8 bits, DNxHR HQ,
no warning). Then a Start Timecode in QuickTime at 12.5, 25, 23.976, 95.904, 119.88 and 25.025 fps (1000999/40000),
also with `video_track_timescale=200000` in the Format Options, in MPEG-4 part 2 at 119.88 fps (time base 342/40999)
and in MP4: the tmcd track of each movie is read back, and WriteFFmpeg must warn, naming the rate of that track,
exactly when it is neither the frame rate nor the encoder's rate. The mov muxer of FFmpeg 9.1 writes the tmcd track of
a rate that is neither an integer nor x/1001 (12.5 fps) at the rounded rate, that of FFmpeg 8.0.4, 8.1.4 and 9.0.3 does
the same for every non-integer rate above a video track timescale of 100000 (119.88 fps, 120000/1001), and that of
Natron's patched SDK FFmpeg for the rates whose numerator is above 100000 (1000999/40000); the earlier releases copy
the video track timescale, which gives MPEG-4 part 2 a tmcd track at the encoder's rate, without drift. WriteFFmpeg
finds out by writing a movie in memory with the muxer in use, so the test holds with every FFmpeg. The tmcd track is
also a single sample, and the muxer aborts the process if it lasts more than `INT_MAX` ticks (at 119.88 fps, past 4.97
hours): `timecodeTrackFits()` is checked at that boundary, and a render whose frame range is above it (2200000 frames
at 119.88 fps, of which only 3 are rendered, so that the movie is not kept) must warn that the timecode track is left
out, when this FFmpeg's tmcd timescale at 119.88 fps makes it too long.
Also: a private encoder option in Codec Options still applies (prores_ks `vendor=`,
read back from the ProRes frame header), an explicit `qmax=1024` for dnxhd is reduced with a warning, and a refused
render (ProRes 422 at 257x121) keeps the existing movie of the same name. WriteFFmpeg writes a movie to a temporary
file next to it (`<name>.writing-<letters>.<ext>`) and renames it over the file only once the movie is complete: a
render whose muxer init fails (Format Options `movflags=nosuchflag`) or whose frames are all aborted keeps the
existing movie, a complete render replaces it, and no temporary file is left. Not on MS Windows (where
beginSequenceRender refuses it): a complete movie that can not replace the file (a non-empty directory of that name)
is kept under its temporary name, which the error of endSequenceRender gives; and a symbolic link whose target does not exist yet is written through (the
target is the movie, and the link is kept). `testWriteFFmpeg()` removes the temporary files of its output that an
earlier run left (e.g. after a crash) before it renders, and fails if one is left after the render. It is a test of
its own, so that an abort only fails it.

`test-writeffmpeg-begin-failure` (issue #289) runs `ofx_render_test OUT --begin-failure`: WriteFFmpeg renders a
movie, then on the same instance a beginSequenceRender fails (an interlaced source clip; DNxHD 36 in 720p, which only
exists in 1080p; the Codec Options `nitris_compat=2`, which FFmpeg's encoder rejects in `avcodec_open2()`), then the
host calls endSequenceRender, as Natron 2.5 did (Natron 2.6 ends only the begins that succeeded). It used to write the trailer of a file whose header was never written
(with a NULL `AVIOContext`), and crash. The next render of the instance must work.

`test-writeffmpeg-dnxhd-profiles` (issue #305) runs `ofx_render_test OUT --dnxhd-profiles`: WriteFFmpeg encodes one
frame with each DNxHD Codec Profile, in 1920x1080 and 1280x720, at 23.976, 24, 25, 29.97, 30, 50, 59.94 and 60 fps
(the DNxHR profiles, which do not depend on the frame rate, at 23.976 fps only).
The compression ID (CID) in the frame header (offset 0x28, [SMPTE ST 2019-1](https://pub.smpte.org/latest/st2019-1/)
Table 8) must be the one of the profile: DNxHR 444, HQX, HQ, SQ and LB are CIDs 1270 to 1274; DNxHD 440x and 220x are
1235 in 1080p (220x is 1250 in 720p), 220 is 1238 (1251), 145 is 1237 (1252) and 36 is 1253. DNxHD 440x and 36 do not
exist in 720p: beginSequenceRender must fail with a message that says so. FFmpeg's encoder only uses the bitrate that
WriteFFmpeg sets to choose the CID (`ff_dnxhd_find_cid()` in `libavcodec/dnxhddata.c`), so a wrong bitrate makes
`avcodec_open2()` fail. The same run checks that the Codec Profile hints of DNxHR HQX and 444 say 10 bit, not 12
(issue #135).
The same test then checks each DNxHR profile at 128x96, 255x120 and 256x119 (issue #248): FFmpeg's encoder refuses
images smaller than 256x120 ([`libavcodec/dnxhdenc.c:406-410`](https://github.com/FFmpeg/FFmpeg/blob/n9.1/libavcodec/dnxhdenc.c#L406-L410)),
so beginSequenceRender must fail with a message that gives this limit and the image size, and 256x120 and 257x121
(there is no alignment constraint) must encode with the CID of the profile.
The same test then checks a table of cases with the Field Order param (issue
[#332](https://github.com/NatronGitHub/openfx-io/issues/332)), the thin-raster HDV sizes (issue
[#314](https://github.com/NatronGitHub/openfx-io/issues/314)) and the DNxHR 444 Y'CbCr profile (issue
[#315](https://github.com/NatronGitHub/openfx-io/issues/315)). Each movie must have the expected CID, the interlacing
bit of the frame header (bit 7 of byte 0x2c is 0 when interlaced) and the field of its first coding unit (byte 5: 1
progressive, 2 top field, 3 bottom field; the mov muxer writes no `fiel` atom for DNxHD), the expected size, sample
aspect ratio and pixel format:
- 1080i: DNxHD 220x, 220 and 145 give CIDs 1241, 1243 and 1242, top or bottom field first; DNxHD 440x and 36,
  DNxHR, and 1280x720 interlaced must fail with a message that says why;
- thin raster: DNxHD 145 writes 1440x1080p (CID 1259), 1440x1080i (1244) and 960x720p (1258) as they are, with the
  4/3 pixel aspect ratio of the input (the project's); DNxHD 220 still resizes 1440x1080 to 1920x1080 (CID 1238);
- a resized image keeps its shape (issue [#514](https://github.com/NatronGitHub/openfx-io/issues/514)): the sample
  aspect ratio is the input's times inW·outH/(outW·inH), so DNxHD 220 makes 1440x1080 PAR 4/3 square pixels (1:1), and
  DNxHD 36 makes 720x576 PAR 16/15 into 1920x1080 with 3:4 (on master, both kept the input's PAR);
- DNxHR 444 Y'CbCr is CID 1270 in `yuv444p10le`, with the BT.709 matrix and video range; DNxHR 444 stays `gbrp10le`.

`test-writeffmpeg-field-order` (issue [#332](https://github.com/NatronGitHub/openfx-io/issues/332)) runs
`ofx_render_test OUT --field-order`:
- ProRes 422 with each Field Order, v210, libx264, mjpeg and h263p (in AVI) with an interlaced Field Order, some with an
  interlaced input. The stream's `field_order` (the `fiel` atom; none for H.264) must be `progressive`, `tb` or `bt`;
  the ProRes frame header must have the interlace mode of the field order (bits 2-3 of `frame_flags`, SMPTE RDD 36);
  the decoded ProRes and H.264 frames must be interlaced (the encoder coded fields). mjpeg and h263p refuse the
  flags of field coding (`mpegvideo_enc.c:766-770`): the movie must be written, tagged only, with a warning. An input
  whose field order differs from the Field Order must give a warning.
- DNxHR HQ: setting the Field Order to Top Field First must show the error at once (not only at render).
- rawvideo I420 at 64x49 and 64x50 with Top Field First must be refused: the two fields would not have the same
  number of lines, or of chroma lines.
- An image whose even lines are red and odd lines blue, written interlaced: rawvideo I420 in AVI (lossless) must keep
  the colour of each field in its chroma lines (Progressive, the control, mixes them), and DNxHD 220 at 720x576,
  Bottom Field First, resized field by field to 1920x1080i (CID 1243), must keep alternating lines.

`test-writeffmpeg-generic-tags` (issues [#344](https://github.com/NatronGitHub/openfx-io/issues/344) and
[#340](https://github.com/NatronGitHub/openfx-io/issues/340)) runs `ofx_render_test OUT --generic-tags`: the labels of
the Codec menu start with the FourCC of the codec in QuickTime or AVI (e.g. `avc1` for libx264, `jpeg` for mjpeg,
"Photo JPEG"); libx264 and mpeg4 in Matroska are tagged video range (they were not tagged), mjpeg full range; the
Y'CbCr streams have the Rec. 601 matrix at SD (and mjpeg at 1280x720), and libx264 gets the NCLC metadata when Write
NCLC is checked (it was only written for a list of encoders that did not include libx264).

`test-writeffmpeg-quicktime` (issue [#335](https://github.com/NatronGitHub/openfx-io/issues/335)) runs
`ofx_render_test OUT --quicktime`. In MOV, the compressor name of the sample description is the QuickTime name of the
codec (ProRes 422 HQ, ProRes 4444, DNxHR HQ, Photo JPEG, PNG; ProRes 4444 XQ in a fragmented movie, whose `moov` atom
is written with the header; prores_videotoolbox, where it opens, with the profile of its Codec Options or its default
auto), and the software atom keeps the encoder name; DNxHD with Alpha checked has the depth 24
(it has no alpha; it was 32), ProRes 4444 with alpha 32.

`test-writeffmpeg-prores-rates` (issue [#335](https://github.com/NatronGitHub/openfx-io/issues/335)) runs
`ofx_render_test OUT --prores-rates`: each ProRes profile (Proxy, LT, 422, HQ, 4444, 4444 XQ), on a noisy 1280x720
picture, is at least 1.25 times larger than the one before: the profiles keep their own data rates (they all had 8000
bits per macroblock, which made 4444 and 4444 XQ the same size). With alpha, prores_ks multiplies the rate of the
profile by 20, so that 4444 and 4444 XQ with a noisy alpha are still the same size, as with the `ffmpeg` command: the
test measures that too and prints a NOTE line (not a failure, since CI installs a rolling FFmpeg), which says when
FFmpeg changes it, that is when 4444 XQ with alpha is at least 5 % larger than 4444 (an FFmpeg whose alpha has its own
budget, as Natron's patched SDK FFmpeg, makes it about 1.12 times larger on that noisy alpha).

`test-writeffmpeg-rawvideo-riff` (issue [#344](https://github.com/NatronGitHub/openfx-io/issues/344), row 18 of
[#335](https://github.com/NatronGitHub/openfx-io/issues/335)) runs `ofx_render_test OUT --rawvideo-riff`. WriteFFmpeg
writes rawvideo in AVI and Matroska with the pixel formats that `FFmpeg::rawvideoPixelFormatsOfMuxer()` computes from
each muxer's own `codec_tag` tables (the rawvideo FourCCs of the RIFF table, which the muxers keep, `libavformat/mux.c`),
only those that swscale can write, without the YUVJ formats and the formats that the selection can not tell from an
earlier one (e.g. YUY2 after UYVY), plus BI_RGB in AVI. The test uses the same function:
- each format of the lists (13 in AVI, 12 in Matroska with FFmpeg 9.0.2, printed by the test) is written with
  libavformat's rawvideo encoder and muxer (64x48, 2 frames, each component a different ramp over its whole depth),
  demuxed and decoded by FFmpeg: the pixel format and every sample must come back exactly, and ReadFFmpeg must render
  the file; `uyyvyy411` (Y411), which swscale can not write, must be left out;
- the whole grid of WriteFFmpeg's Pref. params (5 Pixel Codings, 4 Bit Depths, Alpha) in both containers (80 rows):
  the selected pixel format must be the one of the test's table (which also says what WriteFFmpeg 1.4 selected), the
  movie must be read back by ReadFFmpeg within the tolerances of the other uncompressed tests, and the fallback warning
  must be shown exactly when the format does not fit the Pref. params.

Only FFmpeg's demuxers and decoder are tested: VLC, QuickTime with Perian, Resolve and the other readers are not.

`test-ffmpeg-refusal-messages` (issue [#209](https://github.com/NatronGitHub/openfx-io/issues/209)) runs
`ofx_render_test OUT --refusal-messages`: rawvideo in MP4, ffv1 in QuickTime and mjpeg in MPEG-TS are refused with
an error that says why (the container can not store the pixel format of rawvideo, the muxer can not store the codec,
or the muxer does not say which codecs it can store) and lists the containers that support the codec, both in the
persistent message and in beginSequenceRender. Then ReadFFmpeg renders a ProRes movie with
`OFX_IO_TEST_HIDE_DECODERS=prores`: `ofx_render_test` defines its own `avcodec_find_decoder()`, which FFmpegFile calls
(as for `avcodec_find_encoder_by_name()` in `test-writeffmpeg-missing-encoder`, it needs a shared libavcodec), and the
error must say that this FFmpeg build has no prores decoder.

`test-readffmpeg-webm-alpha` (issue [#642](https://github.com/NatronGitHub/openfx-io/issues/642)) runs
`ofx_render_test OUT --webm-alpha`: a lossless VP9 yuva420p movie in WebM, whose alpha FFmpeg's native vp9 decoder
drops, must be read by ReadFFmpeg with its alpha and no persistent warning where FFmpeg has the libvpx-vp9 decoder,
and otherwise as RGB with the persistent warning that the alpha is read as opaque (with a `SKIP:` line: the alpha
is not checked); an opaque VP9 movie with the `alpha_mode` tag must give RGB and that warning. Skipped (exit status
77) without the libvpx-vp9 encoder.

`test-writeffmpeg-alpha-follow-ups` (issue [#149](https://github.com/NatronGitHub/openfx-io/issues/149)) runs
`ofx_render_test OUT --alpha-follow-ups`: with Alpha checked, ProRes 422 HQ, which has no alpha, gets a warning that
alpha is dropped, ProRes 4444 none. The warning must not be set again by param changes that keep it (Bitrate, Bit
Depth, FPS), and must be shown again after a param of GenericWriter, which clears the message, and after a sequence
render that fails before it reaches WriteFFmpeg (Overwrite unchecked, the file exists). With libx265 (skipped if the
FFmpeg build has none), checking Alpha makes WriteFFmpeg test whether the encoder opens with `yuva420p`: neither FFmpeg
("Loaded libx265 does not support alpha layer encoding", at the level that FFmpeg's default callback prints) nor x265
(its own warnings on stderr, not checked on MS Windows) may print anything.

`test-writer-no-alpha-colors` (issue [#868](https://github.com/NatronGitHub/openfx-io/issues/868)) runs
`ofx_render_test OUT --no-alpha-premult`: a semi-transparent constant color, as an opaque, a premultiplied and an
unpremultiplied input, written with and without an alpha channel in the file. Only a premultiplied input to a file with
alpha may be divided by the alpha. The files without alpha are those of a codec without it (ProRes 422), of Alpha
unchecked, of an encoder setting that drops it (`alpha_bits=0`, Hap 1 and Hap Q, and Codec Options that override the
plug-in's settings: `format=hap`, `profile=hq`), of a container that can't store it (VP9 in MP4), of the A checkbox
unchecked, and JPEG. After Software Fallback, whose encoder gets no Codec Options, `alpha_bits=0` must not count.
Each file is compared with one of the expected opaque color, written with the same settings, within one 8-bit step. With
Alpha checked, a movie without alpha must say so in a warning, and one with alpha must not.

`test-writeffmpeg-encode-failure` (issue #288) runs `ofx_render_test OUT --encode-failure`: frames 2 to 4 are
rendered on other threads, which wait in `encode()` for frame 1, then frame 1 is aborted (the host's abort stays
true, as when the user cancels a render in Natron: `GenericWriterPlugin::render()` returns before `encode()`), or is
rendered to another file (it fails a check of `encode()`). The waiting renders must fail instead of waiting forever (a
deadlock in Natron, which waits for its render threads before endSequenceRender): the test fails after 60 s.
`test-writeffmpeg-encode-failure-disk-full` (`--encode-failure-disk-full`) does the same, with frame 1 failing to be
written because the file can not grow (`RLIMIT_FSIZE`, as on a full disk: the real write error path of avio, the
muxer and `writeToFile()`, without a test hook in the plug-in). It is not run (not registered) on MS Windows, which
has no `RLIMIT_FSIZE`.

`test-writer-disk-full` (issues #292, #362, #294) runs `ofx_render_test OUT --writer-disk-full`: WritePFM first, in the
plain host (see the PFM section below), then WriteOIIO, in a Natron-like multi-planar host. WriteOIIO writes
a 512x512 noise image to EXR (also a 2-view EXR with Parts "Split Views", multi-part), TIFF, DPX, PNG and JPEG files
that can not grow beyond 16 KB (`RLIMIT_FSIZE`, as on a full disk), so that a write fails after `open()` succeeded.
The render must fail, with an error that names the file, and the process must survive: OpenImageIO 3.1's PNG writer
ignores write errors, and its JPEG writer exits the process on them when it writes through a "file" proxy (libjpeg's
default `error_exit()`). A tiled EXR file and an EXR texture (#378, #605) must not hang: OpenImageIO went on
writing rows of tiles after a failed one, and OpenEXR then waited forever. A JPEG 2000 file written by OpenJPH, which
throws on a write error, is also written. An `atexit()` handler restores the limit, reports such an exit, removes the file and exits
with status 3. The same instance must then write a file that OpenImageIO reads back, with the expected parts,
channels and views, without the limit. A failed render leaves no partial file (#251,
`test-writer-remove-partial-file`). It is not run on MS Windows.

`test-writeoiio-files` (issue #362) runs `ofx_render_test OUT --writeoiio-files`: WriteOIIO writes files that
OpenImageIO writes by name, although the plug-in gives it a proxy: a 2-view EXR (the test host has 2 views) with
Parts "Split Views,Layers" and "Split Views" (multi-part; with a single layer, both write a part per view) and
"Single Part" (8 channels), and a JPEG 2000 file with the htj2k256 compression (OpenJPH). Each file must be read back
by OpenImageIO, with its parts, channels and views, and Output Components must be shown (issue #540: in this
multi-planar host, the Source clip has its Color plane, `kFnOfxImageEffectPropComponentsPresent`, as in Natron, so
the output plane is found; these renders used to go through the hidden path). One more multi-part EXR case gives
the Source clip no planes, as a multi-planar host may: Output Components stays hidden, and the file is still
written. Without OpenJPH, the JPEG 2000 cases with the htj2k256 compression print a `SKIP:` line, and the result
is "PASS (N cases skipped)". Two JPH files (`.jph`, HTJ2K in the JPH file format, also with Tile Size 64; issues
#732, #733) are written and read back as well, and must start with the JPH boxes (the JPEG 2000 signature box and a
file type box with the `jph ` brand), but only when the configure-time check of OpenImageIO's `.jph` output passed
(section 1); otherwise WriteOIIO does not offer `.jph`, and these cases print a `SKIP:` line. An RGBA source is
written to PFM, PPM and Radiance HDR, and an RGBA layer other than the colour one, written alone, to PFM,
whose OpenImageIO writers have no alpha and refuse more than 3 channels: each file must have 3 channels, the first 3
channels of each 4-float source pixel (the premultiplication rule is tested by `test-writer-no-alpha-premult`).
A premultiplied RGBA image written to JPEG and to PFM, and an unpremultiplied one to JPEG, must end with a persistent
warning that the alpha channel is dropped, which names the writer and the extension (e.g. "pnm writer (.pfm)"), and
an opaque one (an RGB source written as RGBA, or Input Premult Opaque), or one written to EXR, without it; the same
instance, after the JPEG warning, then writes an EXR file without a warning.
It then checks that LJ2K Quality is shown only for an EXR file with the lj2k compression (not for TIFF, nor for
another EXR compression), and writes EXR files with the zstd and lj2k (lossy HTJ2K) compressions (issue #171).
OpenImageIO < 3.2.1, or one built with OpenEXR < 3.5, writes zip instead without an error: if the file read back
does not have that compression, the render must end with a persistent warning that names it, and otherwise with no
warning. The next render of the same instance, with the zip compression, must end with no warning.
Then it writes a 4096x1500 RGB float PFM file (73.7 MB, issue #476) whose rows hold their row and column numbers,
and reads it back as bytes: row k of the file (PFM is stored bottom row first) must hold row k of the image. With
OpenImageIO < 3.2.1, `write_image()` wrote the file in chunks of about 64 MiB, each stored bottom row first on its
own, and the rows of the file were rotated: WriteOIIO now writes scanline files with one `write_scanlines()` call.
Two PFM files of an Alpha and of an RGB input, with the defaults (32-bit float, the `scene_linear` output colorspace),
must be a 1-channel (`Pf`) and a 3-channel (`PF`) file holding the input's values bit for bit, below 0 and above 1
included: the raw values, as WritePFM writes them. Two checked channels of an RGB input (R and B to PFM, R and G to
HDR, whose OpenImageIO writers refuse 2 channels) must give a 3-channel file holding those 2 channels (bit for bit in
the PFM, within the 8-bit mantissa of RGBE in the HDR) and a third channel of zeros, and an Alpha input to HDR and to
IFF (a tiled file), whose writers also refuse 1 channel, a 3-channel gray file (the channel in R, G and B), as WritePFM
writes them. Then 2 channels to a PFM file in a directory that doesn't exist must fail with the file-system error, and
an Alpha input with ACES Compliant (OpenImageIO 3.1.7 and later, else a `SKIPPED:` line) must stay refused with
OpenImageIO's ACES reason, not be written as gray.
Last, it writes JPEG XL files ([Natron#980](https://github.com/NatronGitHub/Natron/issues/980)), if OpenImageIO
has a jpegxl plug-in (else a `SKIPPED:` line): the Quality param must be visible for a .jxl file; the default
quality, 100, must be lossless (the same pixels as a 16-bit TIFF file of the same image); quality 50 must be lossy,
and smaller with OpenImageIO 3.0.12, 3.1.7 or later, which map the quality to a JPEG XL distance as libjxl does
(OpenImageIO [#4933](https://github.com/AcademySoftwareFoundation/OpenImageIO/pull/4933)).

`test-writeoiio-views-rod` (issue #593) runs `ofx_render_test OUT --writeoiio-views-rod`: WriteOIIO writes a 2-view
EXR with Views "All", whose view 0 is 16x8 at (0,0) and view 1 24x12 at (5,-2), each with a black, transparent 1-pixel
border (as a Crop gives in Natron), so that each view has its own RoD and neither RoD contains the other (the test
host's plane suite V2 gives the image and RoD of each view). The render of view 0 writes both views. With Clip To RoD
and the project format, Parts "Split Views,Layers" and "Split Views" must give each part the RoD of its view as its data
window, and "Single Part" the union of the RoDs (8 channels). With Format "Input" and without Clip To RoD, the format of
each view is its own RoD (the test host has no clip format): "Split Views" and "Single Part" must keep those data
windows, and every part must have one display window, the union (OpenEXR refuses a multi-part file whose parts have
different display windows). In each view, R must hold one value in the image of the view and 0 everywhere else.
With Views "All", the render of each view must also output its own input view (issue #742: the render of view 1 left
its output image unwritten): black for a view without an input image, black around an input image smaller than the
render window (also with an RGB output of an RGBA input; an RGB input in an RGBA output is opaque there, and an Alpha
input in an RGBA output goes to its alpha channel), an input of other components than the output converted as Natron
converts them (issue #758: alpha to alpha and colour or XY to colour, not by position; RGBA in Alpha is its alpha, RGB
or XY in Alpha 0, Alpha in RGB or XY black, XY in RGBA opaque; also in the render of view 0, whose input image is the
render window with packed rows, where the output was refused with "wrong components", and whose file must hold the
input as it is), each plane of a colour and depth render, no error when the render is aborted, and a failed render
when the output image can not be fetched otherwise.
GenericWriter wrote every view in the RoD of view 0, and the part of view 1 was cropped.
With one view selected (Views "main"), as in the reference host, the render of view "right" must output the input of
view "main" (each view has its own colour), write no file and report no error, both after the render of view "main",
which writes the file with view "main" only (one subimage) and which the render of view "right" leaves as it is, and
alone (issue #757: it failed with "Inconsistent view to render requested"). With Clip To RoD and a RoD per view, the
RoD of view "right" must be that of view "main". When the render of view "right", which writes no file, is aborted
while the file is written again (as by a render of view "main" at the same time; the test host's abort callback
writes it), it must leave the file as it is, also with Views "All" (it removed it as its own partial file).
It then checks that Clip To RoD is shown in a format that holds a display window (EXR, not PNG), with any Format Type,
also after the Format Type or the file changes, and in a node created with an empty file name and then given an EXR
file name: the instance creation showed it only with the project format.

`test-writeoiio-exr-features` (issues #619, #682) runs `ofx_render_test OUT --writeoiio-exr-features`: WriteOIIO's
EXR features of the reference host's Write node, each read back with OpenImageIO. Tile Size Custom writes 64x32 tiles
in EXR and TIFF, at most the image size rounded up to a multiple of 16, or for a power of two the smallest power of
two that is at least the image size and 16 (for a 40x24 image, 1000x500 is written as 48x32, 32xINT_MAX as 32x32, and
1024x1024 as 64x32, which keeps a single-channel dwaa EXR dwaa), and tiles of 64 are kept for a 40x24 image in EXR,
TIFF and IFF. ACES Compliant (OpenImageIO
3.1.7 and later; else the param must be hidden) writes a single-part, scan-line file of half floats without
compression, with `acesImageContainerFlag` 1 and the AP0 chromaticities, whatever Bit Depth, Compression, Tile Size and
Parts say, and refuses a texture. With an OCIO config written by the test, an ACEScg image, with ACEScg as the disabled
Output Colorspace, is written as ACES2065-1 (the AP1 to AP0 matrix), and a config without ACES2065-1 fails the render.
A stereo ACES file has the channels R, G, B, A and `left.*` and `multiView` right, left with Hero View right; the
default hero view (left) is refused. Autocrop gives the data window of the pixels that are
not 0 in EXR and TIFF, and in each part of a 2-view EXR with Parts "Split Views,Layers"; an image of zeros is its
bottom-left pixel. With the views left and right, the colour layer and a depth layer: the channel names of a single
part (`right.depth.Z`, or `depth.right.Z` with Standard Layer Names), Hero View right (`left.R`, and `multiView` right
first), Truncate Channel Names (31 bytes; two names that become the same fail the render), and First Part Layer depth
(the depth parts first; a layer that is not written fails the render), and First Part Layer rgba with a third layer
(the other layers in alphanumeric order). Hero View and Standard Layer Names are shown only for a single-part EXR with
two views, and First Part Layer only with Split Views,Layers (EXR and TIFF). These are the names that the reference host
writes for the same options. A layer that the right view lacks (the host gives no image of it), with each Parts
option, is black in its part or its channels, and the other layers keep theirs (#680: with Split Views,Layers, the
next layer was written into its part). A layer that the rendered view lacks (the left one, which writes every view)
is black in the writer's output too. A layer that the right view has with other channels than the left one (RGB, not
RGBA) fails the render.

`test-writeoiio-windows-metadata` (issue #81) runs `ofx_render_test OUT --writeoiio-windows-metadata`. WriteOIIO writes a
48x32 frame to DPX, RLA and EXR files, with Clip To RoD (shown for the formats that OpenImageIO writes with a display
window, `ImageOutput::supports("displaywindow")`) and without it, for an input RoD in the format, (8,4)-(40,28), and
one past its left and top edges, (-6,4)-(40,36). With Clip To RoD, the file read back must have the RoD as its data
window (y down: 32x24 at (8,4), or 46x32 at (-6,-4)) and the format as its display window, 48x32 at (0,0), and the
pixels of the frame written without it where the data window is in the format. A format without negative origins
(DPX) has the RoD cropped to x >= 0 and y >= 0 (40x28 at (0,0)), so that the image keeps its position. WriteOIIO set
the windows only for the formats that OpenImageIO writes with tiles, so the DPX and RLA files were a RoD-sized image
at (0,0). Without Clip To RoD, a TIFF file (no negative origin) of a project format at a negative offset,
(-6,-10), must be the whole 48x32 image at (0,0), with the pixels of the same frame with the format at (0,0): both
windows move to 0, and only Clip To RoD crops.
Then ([#558](https://github.com/NatronGitHub/openfx-io/issues/558)) it writes the same frame with the project format
at (0,0), at (-6,-10) and at (6,10), the source image and its RoD moved with it, with Clip To RoD in DPX, RLA and EXR
(the RoD in the format and past its left and top edges): the windows of the file at the offset must be those of the
file at (0,0) moved by the offset in the formats that hold negative origins (EXR, RLA), the same in DPX (which stores
no display window origin), and the pixels the same. With Clip To RoD, WriteOIIO flipped the data window in a display
window at y = 0, so in EXR (since Natron 2.5.0) and RLA it was the format's y1 rows off; in DPX it cropped the data
window to x >= 0 and y >= 0 before moving it to the display window's origin, which dropped the columns and rows of the
format left of and above (0,0), and at a positive offset it kept the format's x offset. Without Clip To RoD (EXR, Clip
To RoD set to 0), where the data window is the display window, the windows are moved by the offset: that path is
unchanged, and the case is a guard that passes on master too.
Then it writes a frame to EXR, TIFF and DPX files (each skipped if OpenImageIO has no writer for it), from a 48x32
source, with Clip To RoD off: with Format Type Input, a source of PAR 2 (a canonical RoD 96 wide) and one of PAR 1;
with Project, a project of PAR 3 (144x32 canonical) and a source of PAR 2; with Fixed, PAL (720x576, PAR 1.09) and a
source of PAR 2. The output RoD must be the format in canonical coordinates (96x32, 48x32, 144x32, 784.8x576), and the
file read back must have the PAR of the output format as its `PixelAspectRatio` attribute (2, then 3, then 1.09; for
PAR 1, no attribute or 1) and the format's size in pixels (48x32, then 720x576). The test host sets no
`kOfxImageClipPropFormat`, so Format Type Input takes the format from the source RoD (the fallback for OFX 1.4
hosts), divided by the PAR. With Clip To RoD (EXR and DPX; it is hidden for TIFF, which has no display window),
Fixed PAL and a source of PAR 2, the file has the source's PAR (2) and RoD (48x32), and its display window is PAL in
the source's pixels, 392x576 (784.8 / 2): it was PAL's 720x576 pixels, 1440 canonical units wide at the file's PAR.
Then it writes EXR and TIFF files, and an EXR texture, with the Metadata param: in EXR, `take = 3` must be an int,
`gain = 1.5` a float, `shot = sh010` and `string takeName = 42` strings (not named `version`, OpenEXR's required int
header attribute), and the `matrix`, `vector` and `rational` lines (`24000/1001` and `4 3`) those types with their
values, `float tiny = 1e-400` and `float u = 1e-99999999999` 0, and `double big = 123.5e305`, `float lz = 00012e36`
and `double z = 0.0000123e310` those numbers, and `where = Inf` and `level = nan` strings; in TIFF, ImageDescription
and Artist must be there; in the texture, Artist and shot. Each invalid line must show its error as soon as the
param changes, and fail the render with the same error, which names the line: a line without `=`, an unsupported
type (`pointer`, `float[]`, `string[2]`, `timecode[3]`, `keycode[2]`), an empty name, a name with blanks, a value that is not a
decimal number of its type (`abc`, `nan`, `-inf`, `0x1p3`, `0x10`, `+-5`, `70000` for a uint16) or is out of the
range of its type (`1e39` for a float, `1e400` and `1e99999999999` for a double), or has the wrong count of numbers,
a rational whose denominator is 0, a timecode that is not `hh:mm:ss:ff` or `hh:mm:ss;ff` with hours below 24,
minutes and seconds below 60 and frames below 30 (`24:00:00:00`, `01:00:60:00`, `01:00:00:30`, `01:00:00:45`, whose
tens digit would set the drop frame flag, three or five fields, `;` before the minutes,
three digits, the two packed numbers), a keycode with a number out of OpenEXR's ranges (0 perforations per frame,
a film manufacturer code of 100, 121 perforations per count) or without its 7 numbers, more than 1024 numbers
(`matrix[2000000000]`), a name given twice (case-insensitive), a name that the plug-in writes from its params
(Orientation, PixelAspectRatio, CompressionQuality, ICCProfile, multiView, textureformat, dataWindow,
DisplayWindow) and the `oiio:` and `maketx:` prefixes. A valid text then clears the error. `wrapmodes =
clamp,periodic` (#835) must be in a plain EXR and a plain TIFF file, and fail the render of an EXR texture with
"is written by this plug-in", shown as soon as the Metadata param, the Texture Format or the file name (from
PNG to EXR) changes. Before, `timecode` was
an unsupported type; a keycode with 0 perforations per frame was written, and OpenEXR's reader then refused the file
(`exrheader`: "Invalid key code number of perforations per frame (must be between 1 and 15)"); `box2i dataWindow =
0 0 1 1` was written over the data window by OpenImageIO's OpenEXR writer, which cropped the image to 2x2 pixels;
and `textureformat = Plain Texture` made it open a regular tiled image as MIP-mapped. Last, EXR and DPX files
written with `timecode smpte:TimeCode = 01:02:03:04`, `23:59:59;29` (drop frame) and `0:0:0:0`, and keycodes at the
ends of their ranges, must read back with OpenImageIO as those packed time codes (binary-coded decimal in OpenEXR's
60-field packing, user data 0) and key codes; in DPX, the first 4 numbers of the key code are compared, and the 5th, the perforation offset, when it
is below 100, since DPX stores it in 2 digits; OpenImageIO's DPX reader gives back 4 and 64 perforations per frame
and per count whatever was written (it compares the NUL-padded format field with the film format names, an upstream
bug, issue #582), so the perforations are checked through `dpx:Format`, the film format name that the writer gives
them. Then it writes EXR (plain, texture, ACES Compliant where OpenImageIO has it), TIFF and PNG files with the environment
variable `SOURCE_DATE_EPOCH` set to a number of seconds: their `DateTime` must be that time in UTC (`1700000000` is
`2023:11:14 22:13:20`), or the DateTime of the Metadata param if there is one, whatever the case of its name. Without the variable, or with a value that
is empty, negative, past the year 3000 or not a decimal number, it must be the current time, which OpenImageIO sets.

`test-writeoiio-clip-prefs` (issue #536) runs `ofx_render_test OUT --writeoiio-clip-prefs`, in a multi-planar host
(dynamic choices), in the Writer and the General contexts. WriteOIIO hides Output Components while its output plane
can not be found. Here Output Components is RGB, and the Source clip is RGBA: a first `getClipPreferences`, while the
Source clip has no planes, must hide it; once the clip has its Color plane, a single `getClipPreferences` must show it,
show the Process R, G and B checkboxes (A hidden), and ask for RGB on the Source and Output clips; in the Writer
context, where the OFX spec does not let an effect remap them (issue #538), RGB or nothing. The render, with the images
that the clip preferences ask for, must write a PNG file with 3 channels. Before the fix, WriteOIIO showed Output
Components after GenericWriter had read it as hidden, so that call set none of these, and the file had the 4 channels
of the input.
In the General context, the output layer menu keeps a selected layer that the Source clip loses, and the render then
fails with an error that names it and writes no file (it succeeds with All Planes, a Source clip without planes, the
layer back, and Color after an RGBA to RGB change). The menu also keeps a layer that a load gives while the Source clip
already lacks it: the menu is described with `kNatronOfxParamPropChoiceKeepsMissingOption`, and the test appends the
saved layer after the described options, with its name as its label, and selects it before the instance is created,
as Natron does; the first `getClipPreferences` keeps it last, and the render fails until the Source clip has it.

`test-writeoiio-views-hidden` runs `ofx_render_test OUT --writeoiio-views-hidden`, in a multi-planar host with 2
views. Natron hides WriteOIIO's Views param for a `%v` or `%V` view pattern in the file name, after the instance is
created (also by a project load) and after each change of the file name; the plug-in cannot see the pattern, which
Natron replaces in the file name that it gets. While Views is shown, at its default All, view 0 asks for every view and
the other views for their own, but Natron renders each view of a `%V` file name separately, so every view went into the
file of view 0. The test hides Views after CreateInstance, as Natron does: the first `getClipPreferences`, which fills
the Views and Hero View menus with the views, a change of the project's views (to 3) and a change of the compression
must keep it hidden, and each view must ask for its own input view (`GetFrameViewsNeeded`). A new EXR file name must
show it (then view 0 asks for both views, view 1 for its own), a later `getClipPreferences` keep it shown, and a TIFF file
name hide it. Before the fix, that first `getClipPreferences` showed Views again (Natron's
`WriteNodeViewsTest.LoadProjectWithViewPattern`), and so did a change of the compression.

`test-writer-remove-partial-file` (issue #251) runs `ofx_render_test OUT --writer-remove-partial-file`. With
"Overwrite" unchecked, a render takes an existing file for a written frame and skips it, so a failed or aborted render
must not leave a partial file. A test writer (in `ofx_render_test`, with a non-ASCII file name) writes part of the file,
then fails or sets the host's abort flag, with no previous file and over a previous file: no file must be left. WritePNG
writes a 512x512 noise image to a file that can not grow beyond 16 KB (`RLIMIT_FSIZE`, as on a full disk), with no
previous file and over a whole one: the render must fail and leave no file. A render that fails before the file is
written (no R/G/B/A checkbox checked) must leave the previous file unchanged. After each failure, a render with
"Overwrite" unchecked must write the whole file. The WritePNG part is skipped, with a `SKIP:` line, on MS Windows (no
`RLIMIT_FSIZE`) and without libpng (WritePNG is linked into `ofx_render_test` only with libpng).

`test-premult-rule` ([SupportExt#414](https://github.com/NatronGitHub/openfx-supportext/issues/414)) runs
`ofx_render_test OUT --premult-rule`. GenericReader and GenericWriter (un)premultiply by SupportExt's Reference rule
(`PremultRuleEnum::ePremultRuleReference`), as the reference host's Read and Write do: with a the alpha, the colour is
divided by every 0 < a < 1 (subnormals and alphas below `FLT_EPSILON` included) and multiplied back by a, left as it
is where a is 1 or more, +inf or NaN, and black after the premult where a is 0 or less (-inf included); the alpha is
kept bit for bit. The images have the alphas -0.5, -0, 0, 1e-40, 1e-9, `FLT_EPSILON`, 1e-6, 0.5, 1, 1.5, +inf, -inf
and NaN, and the colours (0.25, 1, 0), (0.6, -0.25, 3) and (+inf, NaN, -inf); the conversions are those of
`swap.ocio` (next to `$OCIO`). ReadOIIO premultiplies a straight float TIFF, and unpremultiplies, converts (x2 to x1)
and premultiplies a premultiplied one; a test writer unpremultiplies (for a straight format), premultiplies (a straight
input for a premultiplied format), and unpremultiplies, converts (x1 to x2) and premultiplies. Each output is compared
bit for bit with the rule, computed by the test from its statement. The round trips (a straight file read
premultiplied and written straight; a premultiplied image unpremultiplied, converted and premultiplied) give back the
image at every alpha > 0, within the rounding of the products (exact where the colour is neither divided nor
multiplied). WritePNG (16 bits, only with libpng) writes the straight colours of a premultiplied image: the rule,
clamped and quantized, within 1 LSB (a NaN sample as 0, as SupportExt's `floatToInt()` writes it), which at every
alpha > 0 is the straight file's colour. The test fails with the Legacy rule.

`test-writer-no-alpha-premult` runs `ofx_render_test OUT --writer-no-alpha-premult`: the test writer of
`test-premult-rule`, for a format without alpha (`supportsAlpha()` false), which expects premultiplied colours, as
WriteOIIO does for JPEG, Radiance HDR, PNM and Z files, or unpremultiplied ones, as WriteFFmpeg does. With a
premultiplied and with an unpremultiplied input, x1 to x1 (the identity) and x1 to x2 of `swap.ocio`, `encode()` must
get the input's RGB as it is (halved by x1 to x2), bit for bit, as GenericWriter's table says for a format without
alpha. An unpremultiplied input used to be premultiplied (merged over black) when the conversion was the identity only,
and a premultiplied one was divided by the alpha for a writer that expects unpremultiplied colours (#868). A
premultiplied input must also be written so for a format with alpha when the A checkbox is unchecked.

`test-swscale-exact` (issues #207, #220, #316) runs `ofx_render_test OUT --swscale-exact`. ReadFFmpeg reads rawvideo
(8 bits) and FFV1 (10 and 12 bits) written with libavcodec, without swscale (4:2:0, 4:2:2 and 4:4:4, 8, 10 and 12 bits, video and full range, with alpha,
odd widths), and must give the exact R'G'B' of [ITU-T H.273](https://www.itu.int/rec/T-REC-H.273) §8.3 in every pixel:
the last column included (#220: swscale's unscaled 4:2:0/4:2:2 path never wrote it at odd widths), rounded to the
nearest at 8 bits (#207), and white is 1 at more than 8 bits (#316: swscale gave 65283/65535,
[FFmpeg #25681](https://code.ffmpeg.org/FFmpeg/FFmpeg/issues/25681)). An MPEG-4 movie at 49x48 checks the last column of
a real codec. WriteFFmpeg's files, decoded without swscale: the 4:2:0 and 4:2:2 chroma of red and blue lines and columns
must be the average of the pixels (#207: `SWS_POINT` took one of them), and the Y'CbCr at 10 and 16 bits the exact one
(#316: white was 943 at 10 bits).

`test-writeffmpeg-param-change` (issue #304) runs `ofx_render_test OUT --param-change`: the frames of a movie are
rendered on a render thread, and between them the main thread calls `kOfxActionInstanceChanged` on the params and
the clip whose change updates the pixel format info (Codec, Format, the Pref. params, Show Avail., DNxHD Codec
Profile, Hap Format, the Source clip), as Natron does when the user edits them during a render, and
`kOfxActionSyncPrivateData`, as when the project is saved. Each action must succeed, every frame must be encoded and
the file complete: these actions used to free the format context of the render (`freeFormat()`), which made the next
frame fail ("file is not open") and lost the trailer, or, if a frame was being encoded, freed it under the render
thread.

`test-writeffmpeg-codec-params` (issue #343) runs `ofx_render_test OUT --codec-params`: for each encoder of the Codec
menu, it prints the encoder settings that WriteFFmpeg shows (`-` hidden, `d` disabled, `E` enabled: Output Quality,
Encoding Speed, Global Quality, Bitrate, Bitrate Tolerance, Quality, Keyframe Interval, Max B-Frames) and the pixel
format it selects for each Pref. Pixel Coding, Bit Depth and Alpha. Then it encodes 3 frames of a color pattern that
changes with the frame, in the first of mov, mkv, nut and avi whose muxer takes the codec (`avformat_query_codec()` and
`avformat_init_output()`), with the default settings, with Keyframe Interval = 1, Max B-Frames = 2 and Output Quality =
Lossless if they are shown, and with Alpha checked. Every movie must be encoded: a setting that is shown must work (e.g.
Max B-Frames, which the mpegvideo encoders without `AV_CODEC_CAP_DELAY` refuse), except Output Quality = Lossless with an
encoder that has no lossless mode (libvpx), which may fail with an error that says it. The test prints the codec, pixel
format, color tags, number of packets and of key packets, and a hash of the packets of each movie. To check that a change
of WriteFFmpeg keeps the settings and the movies of every encoder, diff the output of two builds.

`test-writeffmpeg-codec-edit-during-begin` (issue [#319](https://github.com/NatronGitHub/openfx-io/issues/319)) runs
`ofx_render_test OUT --codec-edit-during-begin`: WriteFFmpeg writes rawvideo in QuickTime with Pref. Pixel Coding RGB
and Bit Depth 16, which rawvideo does not write there, so `beginSequenceRender` sends a persistent warning. It runs on a
render thread, which the test host's `setPersistentMessage` stops there (`gPersistentMessageHook`), without
synchronizing with the main thread (relaxed atomics), while the main thread calls `kOfxActionInstanceChanged` on the
Codec (a user edit), as Natron may do: the OFX spec says that "an instance must be able to handle simultaneous actions
called on the main and render threads". Then the frames are rendered, and the file must be complete.
`test-writeffmpeg-codec-edit-during-begin-tsan` runs it in `ofx_render_test_tsan`, built with
[ThreadSanitizer](https://clang.llvm.org/docs/ThreadSanitizer.html) (ctest `test-writeffmpeg-codec-edit-during-begin-tsan`,
with `IO_TESTS_SANITIZERS`): the replaced codec of a project (`_codecReplaced`), which `beginSequenceRender` reads and
the Codec edit clears, was not guarded, and ThreadSanitizer reported the data race.
`test-writeffmpeg-pixfmt-choice` (issue [#218](https://github.com/NatronGitHub/openfx-io/issues/218)) runs
`ofx_render_test OUT --pixfmt-choice`: WriteFFmpeg must select a pixel format that fits the Pref. Pixel Coding. 4:4:0
(one chroma sample per 1x2 luma samples) used to count as 4:2:2, so FFV1, which lists yuv440p before yuv422p, was
encoded in yuv440p with the default preferences. FFV1 is encoded at 720x576 and 720x480 with each Pref. Pixel Coding
(4:2:0, 4:2:2, 4:4:4) and Bit Depth (8, 10, 12, 16; the source clip is float): the stream must have the format of that
coding and depth, e.g. yuv422p with the defaults; with Alpha (at 720x576), a format with alpha, at least that depth, and
the chroma subsampling of the coding, or RGB; a less subsampled format only where FFV1 has no format with alpha of that
subsampling and depth (yuva422p12 for 4:2:0 at 12 bits: FFV1 has no yuva420p12). Then, for every encoder of
the Codec menu that lists a 4:2:2, 4:4:4 or RGB format, the Selected Pixel Coding must not be 4:4:0 with a 4:2:2 or 4:4:4
preference, with or without Alpha. First, the same option checks that the coding and bit depth of each pixel format come
from its descriptor (issue [#403](https://github.com/NatronGitHub/openfx-io/issues/403)): formats of each kind by name,
p210, nv24 and y210 included, which a list of names used to classify as "none" with a bit depth of 0, and every pixel
format of the FFmpeg build, except the hardware ones, must have a coding and a bit depth. It also checks, on a fixed
list so that it runs on every platform (issue [#76](https://github.com/NatronGitHub/openfx-io/issues/76)), that when no
format has the Pref. Pixel Coding or a better one, the Pref. Bit Depth is kept: h264_amf's nv12, yuv420p and p010 give
an 8-bit format for 8 bits and p010 for 10 bits, a list without that depth or alpha gives none, 4:2:2 comes before
4:2:0 at the same depth (for the 4:4:4 Pref.), without a format of that depth the best coding of the deeper ones is
taken (cfhd's gbrp12 for XYZ at 8 bits, its yuv422p10 at 10 bits), and a color Pref. never gives a gray format
(jpegls). Last, libx265 (issue [#136](https://github.com/NatronGitHub/openfx-io/issues/136)): with Alpha unchecked and
Bit Depth 10 or 12, the pixel format has no alpha, even with an 8-bit-only libx265; with Alpha checked (YUV420, 8 to
12 bits), the encode succeeds, alpha being dropped with a warning by a libx265 built without alpha support.

`test-writeffmpeg-selected-encoder` (issue [#348](https://github.com/NatronGitHub/openfx-io/issues/348)) runs
`ofx_render_test OUT --selected-encoder`: for each encoder of the Codec menu that is not the default encoder of its codec
ID (`avcodec_find_encoder()`), e.g. libx264rgb and libopenh264 (H.264), libxvid (MPEG-4) and libopenjpeg (JPEG 2000) when
the FFmpeg build has them, it encodes 3 frames with the default settings, with an `av_log` callback that records the
encoders whose codec context logs at the debug level. Only the selected encoder may log: WriteFFmpeg used to open the
default encoder of the codec ID instead (libx264, mpeg4, jpeg2000), and libx264rgb failed in every container. Positive
control: the default encoder must be in the menu and log when it is selected, else the pair is reported as not checkable
(e.g. ProRes: prores_ks is in the menu, its default encoder prores is not). An encoder that logs nothing (libxvid) is
reported as not confirmed, but the default encoder must still not log. The test fails if the Codec menu is empty, and is
skipped (exit status 77) if no pair is checkable.

`test-writeffmpeg-missing-encoder` (issue [#388](https://github.com/NatronGitHub/openfx-io/issues/388)) runs
`ofx_render_test OUT --missing-encoder` with `OFX_IO_TEST_HIDE_ENCODERS=prores_ks`. `ofx_render_test` defines its own
`avcodec_find_encoder_by_name()`, which the plug-in sources linked into it call. It does not find the encoders of that
comma-separated list, and is FFmpeg's otherwise. This needs a shared libavcodec: with `libavcodec.a`, `ofx_render_test`
fails to link. The Codec menu must still list the six ProRes entries, so that the menu indices of saved projects do not
change. Two writers must fail the render with an error that names prores_ks: one on the default Codec (index 0, ProRes
4444) with an empty codecShortName, as in a project saved by an old version, and one configured for ProRes 422 HQ.
WriteFFmpeg used to encode them with the default encoder of the container. Positive control: the first encoder of the
menu that is not hidden must render.

`test-writeffmpeg-hardware-encoders` (issue [#76](https://github.com/NatronGitHub/openfx-io/issues/76)) runs
`ofx_render_test OUT --hardware-encoders`. It opens no encoder, so it needs no device: the CI FFmpeg builds list NVENC,
QSV or AMF encoders without the hardware. A hardware encoder is one with `AV_CODEC_CAP_HARDWARE` or
`AV_CODEC_CAP_HYBRID`, or with neither flag but a hw config (`avcodec_get_hw_config()`) that takes a hardware device
or frames context (`AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX` or `HW_FRAMES_CTX`), such as `h264_videotoolbox` in
FFmpeg 8, which sets neither flag; a NOTE line lists the encoders that are hardware only by their hw configs. Every
hardware encoder that takes frames in system memory (a pixel format without `AV_PIX_FMT_FLAG_HWACCEL`), is not
experimental, and whose codec mov or Matroska stores, must be in the Codec menu, and the ones that only take hardware
frames (VAAPI, Vulkan, D3D12) must not. The hardware entries must come after every other entry, so that the other
indices do not change. As a smoke check that the rule does not take common software encoders for hardware ones,
FFmpeg's `mpeg4`, `mjpeg` and `ffv1` encoders must be software entries of the menu, before the hardware ones. A project
saved with a hardware encoder that this FFmpeg does not have (at an index past the end of the menu) must fail with an
error that names it, and a project saved with mpeg4 at the index of the last entry must be encoded with mpeg4. The
tests over the whole Codec menu (`codecMenuShortNames()`) leave the hardware encoders out, by the same rule.

`test-writeffmpeg-encoder-platform-hints` (issue [#660](https://github.com/NatronGitHub/openfx-io/issues/660)) runs
`ofx_render_test OUT --encoder-platform-hints`. It only describes WriteFFmpeg. The hint of each hardware encoder's
Codec menu entry must start with "Hardware encoder" and, when one of its hw configs (`avcodec_get_hw_config()`) has the
VideoToolbox, CUDA, QSV or AMF device type, name macOS, NVIDIA, Intel or AMD, so that a plug-in reference generated
from one FFmpeg build says which entries depend on the platform. The option ID (what a project stores) must still be the
encoder's name, and no software encoder's hint may say "Hardware encoder". Without a hardware encoder in the menu, a
SKIP line says that the hardware part is not checked.

`test-writeffmpeg-hardware-fallback` (issue [#76](https://github.com/NatronGitHub/openfx-io/issues/76)) runs
`ofx_render_test OUT --hardware-fallback` with the hardware H.264, HEVC and ProRes encoders of the Codec menu, which it
makes fail to open: `ofx_render_test` defines `avcodec_open2()`, which fails with `ENODEV` for the encoders named in
`$OFX_IO_TEST_FAIL_OPEN_ENCODERS` (set by the test before any instance exists) and calls libavcodec's
(`dlsym(RTLD_NEXT)`) for the others. Windows has no `dlsym()`, so there it takes the hardware encoders that do not open
without their device (the CI runners have none). Selected, the H.264 one must be reported in the persistent warning
(it does not open without the Codec Options), with what renders do (fall back to software, or fail when Software
Fallback is unchecked), and the warning must go when mpeg4 is selected. With Software Fallback (the default), the render
must succeed with the first software encoder of the codec in the Codec menu, which the warning names, with no error
set before it, in a format of the chroma subsampling, bit depth and alpha of the hardware encoder's format (the one the
Info shows: nv12 gives libx264 yuv420p, H.264 High, at the default Pref. 4:2:2 and at 4:2:0; for HEVC at 10 bits,
p010 with the Pref. 4:2:0 gives libx265 yuv420p10le, Main 10, and hevc_videotoolbox's p210 with the default 4:2:2
gives yuv422p10le), without the Codec Options (H.264 is also given `g=abc`, which would make it fail), and read back at
35 dB at least. ProRes falls back to the prores_ks entry of the hardware encoder's profile (issue
[#637](https://github.com/NatronGitHub/openfx-io/issues/637)): its default (auto, at 4:2:2) must write ProRes 422, and
the Codec Options `profile=hq` and `profile=4444` must write HQ and 4444; selected, the warning must name prores_ks.
Unchecked, the render must fail with the error that names the hardware encoder, and keep the previous movie. The Hardware Encoders button
must report one line per hardware encoder of the menu (`<name> (<long name>): available` or `unavailable: <reason>`,
these ones unavailable), then the Software Fallback line. It is skipped (exit status 77) without a hardware H.264
encoder in the menu (on Windows, one that does not open) or a software H.264 encoder in the menu; the button is
still checked. The cases it skips with a message: HEVC or ProRes where the menu has no hardware encoder of them (ProRes
runs on macOS only); the coding check of a case where the hardware encoder's coding can not be told from its formats
(none of the Pref. chroma and depth, and those of the Pref. depth differ in coding; the H.264 case at Pref. 4:2:0
8 bits matches nv12 on every hardware H.264 encoder, so the High check runs on CI) or where the software encoder has
no format of it; and the check after selecting mpeg4, without mpeg4 in the menu.

`test-writeffmpeg-videotoolbox` (issue [#76](https://github.com/NatronGitHub/openfx-io/issues/76), macOS only) runs
`ofx_render_test OUT --videotoolbox`: 5 frames of 320x240 encoded with h264_videotoolbox, hevc_videotoolbox and
prores_videotoolbox (default settings) and read back by ReadFFmpeg must have a PSNR of at least 35 dB (hardware output
differs between devices: there is no golden). Whether an encoder can run is decided by a bare `avcodec_open2()`, not by
WriteFFmpeg: with the hardware encoder if it opens, else with Apple's software encoder (Codec Options `require_sw=1`;
FFmpeg requires the hardware encoder by default, which the CI runners, VMs, do not have). Once the bare open works,
WriteFFmpeg must encode, so a WriteFFmpeg regression fails the test. h264_videotoolbox and hevc_videotoolbox are also
encoded with the quality mode of the Codec param's hint (Bitrate 0, `global_quality=65`), each where a bare open with it
succeeds: Apple's software H.264 encoder does not open with it (macOS 27.2), its software HEVC encoder does, so on the CI
runners the mode is covered by HEVC. h264_videotoolbox is also encoded with Field Order Top Field First (VideoToolbox
codes no fields: the render must succeed, with the warning that the stream is only marked interlaced), and with a bad
Codec Option (`g=abc`): that render must fail with an error that names the encoder and says that it uses hardware,
and keep the previous movie, even with Software Fallback where the encoder opens without the Codec Options (the device
is available; elsewhere Software Fallback is unchecked for it). That path (the device is present, a Codec Option makes
the open fail, and the render fails with no fallback) runs only on a Mac with the VideoToolbox hardware, never on the
CI runners or with `OFX_IO_TEST_VT_REQUIRE_SW`. Where h264_videotoolbox does not open without options
(no hardware, e.g. the CI runners), its default settings must fall back to software. The Hardware Encoders button must report each
VideoToolbox encoder available where it opens without options, unavailable elsewhere.
h264_videotoolbox is encoded with Alpha: it has no pixel format with alpha, and WriteFFmpeg must warn that the alpha
channel is dropped. hevc_videotoolbox is also encoded with Alpha (WriteFFmpeg gives hardware encoders Y'CbCr formats
only): without `alpha_quality`, FFmpeg's decoder must find no alpha and WriteFFmpeg must warn that it is dropped; with
`alpha_quality=0.5`, the decoder must find an alpha plane, WriteFFmpeg must not warn, and the alpha that ReadFFmpeg
reads back (the alpha layer) must be within the PSNR bound. With `alpha_quality=0`, the warning must not call the value a
default. Two copies of the alpha stream, muxed by the ffmpeg CLI, must be two RGBA views; the stream without alpha after
the alpha stream must not be a view. Whether the encoder writes the alpha layer with `alpha_quality=0.5` is first
probed outside WriteFFmpeg: one frame of its Y'CbCr format with alpha, encoded and decoded by FFmpeg (the probe prints
the decoded format and the layers of the extradata; a probe that fails is a failure). Where it writes no alpha layer
(issue [#650](https://github.com/NatronGitHub/openfx-io/issues/650): the paravirtualized HEVC encoder of the macOS CI
runners, which are virtual machines, did so on macos-15-arm64 image 20261207.0585.1 with Hosted Compute Agent
20261111.635, and wrote the alpha layer on image 20261215.0602.1 with agent 20261207.648: it depends on the runner, its
image or its host), a `SKIP:` line says so, the alpha and the views are not checked, and WriteFFmpeg must warn that the
alpha channel is dropped. It is also encoded with the RGB Pref. Pixel Coding (a Y'CbCr format is written; the PSNR bound
holds). An encoder that is not in the FFmpeg build, or that opens neither way, is skipped with a message; the test is
skipped (exit status 77) only if none ran. With `OFX_IO_TEST_VT_REQUIRE_SW` set, only Apple's software encoders are
tried, to run the path of the CI runners on a Mac that has the hardware encoders.

`test-writeffmpeg-videotoolbox-no-alpha` (issue [#650](https://github.com/NatronGitHub/openfx-io/issues/650), macOS
only) runs the same program with `OFX_IO_TEST_VT_NO_ALPHA=1`: the program's `avcodec_open2()` opens every encoder that
has an `alpha_quality` option with `alpha_quality=0`, so hevc_videotoolbox writes no alpha layer, as on some CI
images. The probe must find no alpha (else the test fails), and WriteFFmpeg's warning is required on every Mac, not
only on those runners.

`test-writeffmpeg-format-from-filename` (issue [#382](https://github.com/NatronGitHub/openfx-io/issues/382)) runs
`ofx_render_test OUT --format-from-filename`: for each extension that WriteFFmpeg declares, plus `MKV` and `WebM`, it
creates a WriteFFmpeg instance with the file `OUT.<extension>` and reads the Format menu entry that it chose. The file
would be written in that container, or, with "guess from filename", in the muxer that `av_guess_format()` guesses from
the filename. That container must be the guessed muxer, except for the extensions of the test's table: `mkv`,
`matroska` and `webm` give matroska, `mpg` and `mpeg` give mpeg, `ts`, `m2t`, `m2ts` and `mts` give mpegts, and
`mov`, `mp4`, `3gp`, `3g2`, `avi`, `flv` and `ogv` give the muxer of that name. Before #382, `3gp` and `3g2` gave mp4.
A row whose extension, in lower case, is not declared fails: GenericWriter rejects it before WriteFFmpeg sees it. A row
whose muxer is not built, or not in the Format menu, is skipped; if every row of the table is skipped, the test is
skipped (exit status 77).

`test-readffmpeg-destroy-closes-file` (issue #290) runs `ofx_render_test OUT --destroy-closes-file`: a ReadFFmpeg
instance renders a frame of a movie, which must then be open, and is destroyed: the movie must be closed before
kOfxActionUnload (the open files of ReadFFmpeg belong to the plug-in, keyed by the address of the instance, and used
to stay open until Unload). Twice, with the movie rewritten at another size in between: the second instance, which
may get the address of the first one (the test prints whether it does), must have the region of definition of the new
movie. "Open" is a file descriptor of the process on the same device and inode (`/proc/self/fd` on Linux, `/dev/fd`
on macOS), or, on MS Windows, a sharing violation when the test opens the file with `DELETE` access.

`test-readffmpeg-timecode` (issue #206) runs `ofx_render_test OUT --readffmpeg-timecode`: the ffmpeg CLI writes a MOV
with the timecode 01:02:03:04 (a tmcd track, which the demuxer gives to the video stream) and one without; the Start Timecode
param of a ReadFFmpeg instance must show the timecode of the file after each change of the file name (with, without,
then with again), and be empty for the one without. The timecode found in MOV, Matroska and MXF files and in drop-frame
MOV is checked by `test-ffmpeg-read-*` (`check_timecode`).

`test-readffmpeg-info` (issue [#520](https://github.com/NatronGitHub/openfx-io/issues/520)) runs `ofx_render_test OUT
--readffmpeg-info`: the ffmpeg CLI writes an interlaced MPEG-2 MOV at 30000/1001 fps with the drop-frame timecode
00:00:59;28 (a tmcd track, and the GOP header, whose timecode the decoder gives to the first frame as
`AV_FRAME_DATA_GOP_TIMECODE` side data), and one without a timecode. ReadFFmpeg's File Info button must send a message
with the codec, pixel format, field order (as ffprobe shows it), frame count and Start Timecode; its Frame Info button,
at times 1 and 3, a message with the frame of the file, its timecode computed in drop-frame (00:01:00;02 for frame 3:
frames 00 and 01 of minute 1 are skipped), the GOP timecode of frame 1, the picture type, the interlaced flags and the
decode flags; without a timecode, "none".

In the same `test-writer-disk-full` run (issue #294), first, in the plain host, WritePFM writes a 512x512 file
that can not grow beyond 16 KB (`RLIMIT_FSIZE`, as on a full disk): the render must fail with an error that names the
file (`fwrite()` or `fclose()` fails), and the same instance must then write the whole file without the limit. Then,
with "Overwrite" unchecked, the file exists but can not be read (mode 000): the render must leave it as it is (this
part is skipped when running as root). It is not run on MS Windows, which has no `RLIMIT_FSIZE`.

`test-pfm-read-errors` (issue #296) runs `ofx_render_test OUT --pfm-read-errors`: ReadPFM reads headers with an empty,
negative or huge size (more than 65535, as in `decode()`): `getRegionOfDefinition` must fail with an error that names
the file, instead of giving the host that RoD; a valid 3x2 header gives the RoD `[0 0 3 2]`.

`test-writer-render-scale` (Natron#2413, issue #194) runs `ofx_render_test OUT --writer-render-scale`: the writers in
the Writer context at render scales 0.5 and 0.75 (they refused any scale other than 1, #438), as a host renders to disk
at a proxy scale. WritePFM, WriteOIIO (EXR and PNG) and WritePNG: `getRegionOfDefinition` must succeed with the RoD of
scale 1 (canonical coordinates: a host that probes render-scale support calls it at another scale, as Natron's
render-scale branch for Natron#2413 does for writers; Natron 2.5 and RB-2.6 never probe a writer and render it at scale
1 only), `isIdentity` must say "not an identity", and the begin, render and end, with Proxy Scale set to that scale,
must succeed and write the output RoD at that scale (8x4 at 0.5: 4x2) to Proxy File, with the source's pixels in PFM and
EXR, and leave File (an existing file) byte for byte as it was. The renders at that scale below write Proxy File too.
WriteOIIO's EXR with Clip To RoD must have the format at that scale as its display window, and a 2-view EXR with Split
Views (scan-line and tiled) a part per view with its view's RoD at that scale, both with the format at that scale as
display window. An interactive render (`kOfxImageEffectPropInteractiveRenderStatus` 1) at that scale that would write a
file (WritePFM, WriteOIIO EXR) must fail with an error message, write no file and keep an existing one; one that writes
no file ("Overwrite" unchecked and the file exists, or a view that is passed through) must succeed; an interactive
render at scale 1 still writes the file. WriteFFmpeg: a movie at that scale has the scaled size; an interactive begin at
that scale fails and creates no file, and its end does not end a movie render, at scale 1 or, in an interactive session,
at the same scale (#507); a frame at another render scale than its begin's fails with an error message, in both
directions. In the General context, the writers keep #438's refusal (getRegionOfDefinition fails without a message, the
begin and render with one), and a non-uniform scale (0.5 x 1) fails the begin and render with an error message. Proxy
File and Proxy Scale (WritePFM, at scale 0.5): a Proxy Scale of 0.25, an empty Proxy File, Proxy File equal to File (the
same name, and through `/./`) and a Proxy File with another extension than File's each fail the render with their
message, and change neither file. So do a Proxy File that is a hard link to File (skipped, with a SKIP line, where the
file system makes no hard links) and File's name in another case, on a case-insensitive file system only (a SKIP line on
the others, e.g. on Linux); a case variant of a File that does not exist yet fails and writes nothing on MS Windows and
macOS, and is written as Proxy File on the others (as `sameFileUtf8()`, IOUtility.h, decides). For an image sequence
rendered from frame 1 to 3 while the host's current time is frame 5, the begin compares the two names at frame 1: it
fails when Proxy File is File's pattern, and succeeds when Proxy File is File's name at frame 5. At scale 1, File is
written and Proxy File is not used. WriteFFmpeg at scale 0.5: a Proxy Scale of 0.25 and an empty Proxy File fail the
begin, which creates no file. WriteOIIO's and WriteEXR's EXR at a Proxy Scale of 0.33, rendered at 0.33 (1 + 1e-9) (a
render scale that a host computes may differ in its last bits; it is within the tolerance): the 3x2 proxy holds the
float attribute `proxyScale` 0.33, and the full-size file none; ReadOIIO and ReadEXR, with File and Proxy File set to
them, set their proxy threshold and original proxy scale to exactly 0.33 (not the ratio of the formats: 3/8 x 1/4 for
WriteOIIO's proxy, whose format is the format at the scale, 3 x 1, and 3/8 x 1/2 for WriteEXR's), and their render at
that render scale reads the proxy. For a proxy of other software, with no proxy scale, whose data window (1 x 1) is a
crop of its display window (4 x 2, for an 8 x 4 File), ReadOIIO and ReadEXR set the original proxy scale to the ratio of
the formats, 0.5 x 0.5 (they took that of the data windows, which a file crops to its content). Without OpenEXR,
ofx_render_test has no WriteEXR and ReadEXR, and prints a SKIP line for each of their cases.

`test-runscript` checks that RunScript's render at a render scale other than 1 fails with an error message
(`runscript_render_test`, POSIX only), which also checks that a short write of the script file (RLIMIT_FSIZE of 64
bytes) fails the render with an error message instead of running the truncated script, that a script file that can't be
created (mkostemp() fails with EMFILE, RLIMIT_NOFILE at the lowest free file descriptor) fails the render with an error
message (it had none), and that InstanceChanged ("Number of Parameters", "Validate") and getRegionsOfInterest at render
scales 0.75 and 0.5 succeed, and update RunScript's params (they used to fail with no message, #194: they fetch no
image).

`test-writer-no-overwrite` (issue #470) runs `ofx_render_test OUT --writer-no-overwrite`: WriteFFmpeg with
"Overwrite" unchecked renders 3 frames to a new movie, which must have 3 frames (on master, `beginEncode()` created
the file, which `renderFile()` took for an existing one: every frame was skipped and the render failed). A second
`beginSequenceRender` during that render must fail with "Another render is currently active", and the first render
must still write its 3 frames (the host does not end the rejected begin, as Natron 2.6, #507). A second instance renders another image to the same movie: its `beginSequenceRender` must
fail, with an error that says that the movie exists and "Overwrite" is unchecked, and the movie must be unchanged
byte for byte. With "Overwrite" checked, the movie is written again.

`test-writer-overlapping-begin-end` (issue #507) runs `ofx_render_test OUT --writer-overlapping-begin-end`: on a
WriteFFmpeg instance, a sequence render of 3 frames begins, and a second `beginSequenceRender` is rejected. The OFX
spec doesn't say whether a host ends a rejected begin, and Natron 2.6 doesn't. The host orders: no end for the
rejected begin (as Natron 2.6), for one with the active render's arguments, at scale 0.5, an interactive one, or one
of frames 1 to 2; its `endSequenceRender` at once, at render scale 0.5 or for a begin of frames 1 to 2, which must do
nothing; a begin at scale 0.5 rejected while nothing is active, whose end comes after the active render began; a
rejected begin at scale 0.5 and its end, then the active render's end at scale 0.5 (an end with other arguments than
its begin, which is still its end); and a host whose ends have no frame range and step. The active render must then
write its 3 frames and end, and the next render of the instance must write the movie again. An end with the active
render's arguments (scale 1, frames 1 to 3, or no frame range in the ends) ends the active render, even right after a
rejected begin with the same arguments, so that the active movie always gets its trailer (maintainer decision,
2026-12-02): there, the instance must still render the next movie. On master, the rejected begin's end closed the
movie (the frames failed), and before this change a rejected begin with the active render's arguments that the host
never ended took the active render's end (the movie had no trailer, and the instance refused later movie renders).
GenericWriter tells the ends apart by their arguments (render scale, interactive, and the frame range and step, which
the Support library passes to `endSequenceRender` since
[NatronGitHub/openfx#443](https://github.com/NatronGitHub/openfx/issues/443)) and by the rejected begins it saw.

`test-display-time-offset` (issue #237) runs `ofx_render_test OUT --display-time-offset`: the frame numbers in the
messages of the readers and writers are those the host shows the user, the time plus the output clip's
`kOfxImageClipPropDisplayTimeOffset` ("Plugins should add this value to internal OFX frame numbers when displayed in
a plugin user interface", ofxImageEffect.h). With an offset of 1000, ReadFFmpeg's Frame Info button at time 3, with
no file, must say "no file at frame 1003", and WriteFFmpeg, given frame 1 after frames 1 to 3 of a movie, must fail
with "Frame 1001 was rendered after frame 1003"; with an offset of 1000000, the frames must print as integers
("Frame 1000001", not "1e+06"); without the property, the frames are the times. On master, the messages showed the
times.

`test-writer-sequence-guard` (issue #470) runs `ofx_render_test OUT --writer-sequence-guard`, which tests GenericWriter's
guard of the active sequence render twice. First, the guard against overlapping sequence renders is for movies only. A host renders each frame of an image writer as
a sequence render of one frame, `beginSequenceRender(t, t)` ... `endSequenceRender`, and Natron renders them
concurrently. On one WritePFM instance, `begin(1, 1)`, `begin(2, 2)`, both renders and both ends must succeed, and
both files must be written.

Then WriteFFmpeg begins a sequence render of a `.mov`, the file param is changed to a `.png` (an image file for
WriteFFmpeg), the render ends, and the file is set back to the `.mov`. The next `beginSequenceRender` must succeed
and write the movie: `endSequenceRender` releases the guard against overlapping movie renders whatever the file is
then.

`test-writeffmpeg-interactive` (issue #460) runs `ofx_render_test OUT --writeffmpeg-interactive`: WriteFFmpeg with
`kOfxPropIsInteractive` set in `beginSequenceRender`, as Resolve, Fusion and Flame set it for final renders. Frames
1 to 3 must write a movie of 3 frames; a single frame (a viewer render) must fail with the "non-interactive" error and
create no file.

`test-writer-input-connect` (issue #457) runs `ofx_render_test OUT --writer-input-connect`: the Source clip of
WritePFM (GenericWriter) is connected with a user edit (`kOfxActionInstanceChanged`, `kOfxChangeUserEdited`), as some
hosts do when they load a project. On a new instance, its premultiplication sets Input Premult, also for another
input; once the user set Input Premult (a user edit of the param), connecting an input keeps it. An instance created
with the saved values of a project in which the user set it (`inputPremultSet`) keeps it when the input is connected.
Output Components set to RGB is kept when an RGBA input is connected (issue #522). WriteFFmpeg (issue #548: its
`changedClip()` did not call GenericWriter's): a new instance follows the frame rate of a 25 fps input, then of a
30 fps input it is reconnected to, and keeps 30 when the input is disconnected (frame rate 0); an instance
created with the saved FPS of a project (30, issue #521), one whose FPS the user set to 24 (the default), and one
created with a saved `fpsSet` keep their FPS (WriteFFmpeg's `setOutputFrameRate()` changes only a default FPS that the
user did not set). After a WriteFFmpeg render that fails with an error (a single-frame interactive render),
connecting the input must clear the error, and connecting an unpremultiplied input must set Input Premult; on master,
Input Premult and the FPS stayed at their defaults (WriteFFmpeg's own settings check happened to clear the message).
A `changedClip` on the Output clip (Natron 3 sends them) must keep WriteFFmpeg's settings error (an invalid Start
Timecode): the base clears the message, and WriteFFmpeg shows it again. `test-writer-input-connect-ubsan-debug` (with `IO_TESTS_SANITIZERS`) runs the same in
`ofx_render_test_ubsan_debug`, a DEBUG build with UBSan's checks of `ofx_render_test_ubsan`: on master, DEBUG builds
set the Output Components from the input.

`test-spec-statuses` (issues #473 and #474) runs `ofx_render_test OUT --spec-statuses`. A failed `render` or
`beginSequenceRender` of a writer must return `kOfxStatFailed` with a persistent error message, the failure that the
OFX spec lists for these actions ("kOfxStatFailed, something wrong, but no error code appropriate, plugin to post
message", `ofxImageEffect.h`): WritePFM with an unsupported file extension (`beginSequenceRender`, `render`, and
`kOfxActionInstanceChanged` on the file), WriteFFmpeg given a frame at another pixel aspect ratio, and WritePFM given
a reversed render window (x1 > x2, y1 > y2, or both, [#545](https://github.com/NatronGitHub/openfx-io/issues/545):
GenericWriter's buffers got a negative or wrapped-around size), which must also leave no file. They returned
`kOfxStatErrImageFormat` and `kOfxStatErrFormat`. The test host's `instanceChanged()` must send
`kOfxActionBeginInstanceChanged`, `kOfxActionInstanceChanged` and `kOfxActionEndInstanceChanged`, with the same
change reason, as the spec asks (`ofxCore.h`): a recording plug-in checks it.

`test-writer-int-ranges` (issue #184) runs `ofx_render_test_ubsan OUT --int-ranges`: `ofx_render_test` built with
UBSan's `float-cast-overflow` and `signed-integer-overflow` checks, stopping at the first error (on MS Windows, where
MinGW has no UBSan runtime, `ofx_render_test` itself). Values from the host that are out of the range of int, or NaN,
and that the plug-ins converted to int (undefined behaviour):
* GenericWriter's Project format (WritePFM) of a 1e10 x 1e10 project, of a 3e10 x 3e10 one at -2e10, or with a PAR
  of 1e-300: the RoD is the format clamped to `INT_MIN`/`INT_MAX` (times the PAR); an 8x4 project is unchanged.
* GenericWriter (WritePFM, an image writer): a NaN frame range, frames 1 to +inf and -inf to 1: `beginSequenceRender`
  fails with "... is out of the range of frame numbers", before it reads File at the first frame.
* WriteFFmpeg: frames `INT_MAX - 2` to `INT_MAX` (the last frame plus the step overflowed an int, and gave the value
  that means "failed") and `INT_MIN + 1` to `INT_MIN + 3` write 3 frames; frames 3e9 to 3e9 + 2, `INT_MIN` to
  `INT_MIN + 2`, 1 to +inf, -inf to 1, and a NaN frame range and step: `beginSequenceRender` fails with "... is out of the range of frame
  numbers"; fielded renders (a frame step of 0.5, rendered at 1, 1.5, ..., 3 and at -3, -2.5, ..., -1; the step was 0,
  and the second frame waited forever: the test fails after 5 minutes) write the 3 images rendered at the whole frames
  (grey levels 0.2, 0.5 and 0.8; the half frames are white), checked on the luma of the movie; an fps of 1e12.

`test-readffmpeg-views-concurrent` (issue #291) runs `ofx_render_test OUT --views-concurrent`: the ffmpeg CLI writes a
movie with two matching video streams (MPEG-4 with B-frames, 64x48, 20 frames), the second one the negative of the
first, which ReadFFmpeg reads as views 0 and 1. One instance renders every frame of view 0, then of view 1, on one
thread (view 1 must be the negative of view 0), then both views of each frame, as a host renders a stereo movie, and a
random order of frames and views on one thread, then a random order on 8 threads at once: each render must give the
image of its view and frame, bit for bit. The renders of the views share the open file of the instance, and ReadFFmpeg
selected the stream of the view, then decoded it in a separate call, so a concurrent render of the other view could get
its stream. The streams also share the demuxer, which drops the packets of the other streams: a view decoded after the
other one without a seek missed packets, even on one thread. `test-readffmpeg-views-concurrent-tsan` runs it built with
ThreadSanitizer (`ofx_render_test_tsan`), which also reports that race. The same option then reads a Matroska movie
with two VP9 streams of the same size, yuv420p and yuv420p10le (skipped without the libvpx-vp9 encoder): the streams
must not match as views, since ReadFFmpeg sizes the decode buffer from the first stream (the render of view 1 wrote
16-bit samples into an 8-bit buffer), so view 1 must give the image of view 0.

`test-render` sets `OCIO=test.ocio` (a minimal committed OpenColorIO config)
because the plugins' GenericOCIO layer requires a loadable config. The test
generates its own media (WriteFFmpeg), so it needs no external clip.

### 1c. `test-reader-hooks` — GenericReader's hooks for animated reader params

`reader_hooks_test` is built with UBSan's `float-cast-overflow` and `signed-integer-overflow` checks, stopping at the
first error (not on MS Windows), for the cases near the limits of an int (#184).

`reader_hooks_test.cpp` defines three minimal test readers (`GenericReaderPlugin`
subclasses reading fake files that only need to exist: still images, or "video"
files of 10 frames) and drives them through the OFX actions with the in-process
host of `ofx_test_host.h`, linked with `GenericReader.cpp` and its dependencies only:

* **`isOutputFrameVarying()`**: after `getClipPreferences`, the output
  `kOfxImageEffectFrameVarying` is 0 for a still image held before and after with
  the default implementation, and 1 when the reader overrides it to return true.
* **An image sequence whose files do not exist yet** (Original Range 1 to 1, as Natron sets it): the output is frame
  varying if First Frame and Last Frame differ, or if Before or After is not Hold. These four params are clip
  preferences slave params. When the user sets First Frame or Last Frame, the slider of the other one keeps an ordered
  range.
* **The pixel aspect ratio of the output**: the first file's in a host with multiple clip PARs. In a host without them,
  whose PAR is 1.5, a file with a PAR of 2 leaves it, and the region of definition is the file's size times 1.5.
* **`getRenderTime()`**: `decode()` records it and its `time` argument, and fills
  the image with a value computed from it (like a reader evaluating an animated
  param at the render time). For renders at integer and non-integer times, of a
  held still image and of a video with a time offset and a restricted frame
  range, `getRenderTime()` is the render time while `time` is the sequence time,
  and the output image depends on the render time.
* The previous value is restored when `render()` returns or throws, including for
  a render nested in another one's `decode()` on the same thread.
* Two threads rendering different times concurrently (synchronized inside
  `decode()`) each see their own render time.
* **A file param switched during renders** (#373): four threads render (one instance each) while the main thread
  switches the file param between two files of different sizes and contents, as the OFX spec allows
  (`ofxThreadSafety.rst`). Each output must be one of the two files. Before the fix, `render()` read the file param
  a second time to look up the proxy file, and a debug build aborted on `assert(proxyFile == filename)`.
* **A proxy file** (#373): a 16x8 file with an 8x4 proxy: setting the proxy param sets `proxyThreshold` to 1/2, a
  render at scale 1/2 reads the proxy, and a render at scale 1 the full-resolution file.
* **A proxy file at scale 1/3** (#194): a 24x12 file with an 8x4 proxy: a render at scale 1/3 reads the proxy and
  writes its pixels as they are; at 0.75 and 1, the full-resolution file is read (and resampled at 0.75).
* **A proxy file whose aspect ratio is not the original's** (#439): a 16x8 file with a 10x5 proxy, rendered at scale
  1/2 in a 10x5 window: the proxy's pixels are written in the RoD (8x4 at that scale) only, the rest is transparent
  black.
* **An up-to-date RoD at a pixel aspect ratio of 40/33** (#163, #465): the canonical RoD of a 1920-pixel-wide file must
  be 1920 pixels wide once rounded outwards to pixels. It was `x2 = 1920 * 40/33`, which converts back to 1921 pixels
  with IEEE division (1920.0000000000002) and to 1920 in a host built with fast-math. A host may still have that RoD:
  renders of windows of both pixel RoDs must not call `refreshFrameBounds()`. The two pixel RoDs are given, not
  computed, so that the test is the same at `-Ofast`.
* **A RoD one pixel larger than the frame bounds, at 1920 pixels and near INT_MAX and INT_MIN** (#532): on each side,
  a render of a window in the host's RoD and across its larger side must call `refreshFrameBounds()` once, and a
  render with an up-to-date RoD not at all. GenericReader's shrink of the host's RoD before its conversion to pixels
  was 1e-6 relative, so more than a pixel above about 1e6; it is now at most 1e-2 (the same below 1e4).
* **Time Offset frame mode** (#260): the user's time offset is kept when the file changes to a sequence with another
  first frame, with or without `originalFrameRange` (Natron sets it first); the starting time follows. In Starting
  Time mode, the starting time is kept.
* **A frame that exists but can not be read** (#414, POSIX only, not as root): with "Hold previous", a frame of mode
  000 is decoded, not replaced by the previous one (GenericReader tests whether the file exists, as on MS Windows).
* The same through `decodePlane()`, with a multi-planar test reader (the host
  then declares `kFnOfxImageEffectPropMultiPlanar`).
* **`clipToFile()`** (#232), called directly: float RGBA and 8-bit RGB images, with padded and negative row bytes,
  and files in, larger than, across, out of the render window, or empty: it returns the part of the window in the
  file, clears the rest of the window, and leaves everything else (and the row padding) untouched.
* **An Opaque file rewritten smaller between `getFrameBounds()` and `decode()`** (#232, the known issue of #225): a
  test reader whose `getFrameBounds()` is larger than the image that `decode()` reads, at scale 1 (`decode()` writes in
  the output image) and 1/2 (in GenericReader's buffer): alpha is 1 only where `decode()` wrote the image (the window
  that `clipToFile()` returned, or the one it reported with `setDecodedWindow()`), and the rest of the render window
  is transparent black.
* **MIP levels** (`getFrameBoundsAndMipmapLevel()`, [#73](https://github.com/NatronGitHub/openfx-io/issues/73)): the
  mipmap test reader reports MIP levels 1 and 2, the frame bounds at that level, with their own pixels; frame bounds
  of 16x8 at (0,0) and at (4,4), rendered at scales 1, 1/2, 1/4 and 1/8, the whole RoD and the bottom right pixel
  only: `decode()` gets the render scale of the level (1/4 at scale 1/8), the RoD is the full-resolution frame bounds,
  and the output is the level's pixels, halved once at scale 1/8 (the 2x2 box cut by the edges). The same with and
  without tiles (`getFrameBounds()` reports them or not). Each render calls the hook once, which also gives the frame
  bounds (so that a reader opens the file once), asking for a level only at scales below 1. Levels whose samples the
  reader reports off the middle of their boxes ([#647](https://github.com/NatronGitHub/openfx-io/issues/647)), as
  JPEG 2000's ((1 - 2^-m) / 2 level pixels left and up), linear in x and y: the output is the level at the middle of
  each box (the nearest sample at the edges), halved once at scale 1/8, with and without tiles, for the whole RoD and
  for one-pixel windows in a corner and inside (which need level pixels out of the window).
* **Frame bounds on the infinite flags** (#371): a test reader whose bounds touch `INT_MAX` or `INT_MIN`
  (`kOfxFlagInfiniteMax`/`kOfxFlagInfiniteMin`), rendered at scales 1/2 and 1/4: the render succeeds (GenericReader
  clamps the bounds one pixel inside the flags).
* **An output image without pixel data** (#278): a host whose `clipGetImage` succeeds with a NULL `kOfxImagePropData`:
  the render fails with kOfxStatFailed and an error message, and `decode()` is not called.
* **A render window not in the output image**
  ([#545](https://github.com/NatronGitHub/openfx-io/issues/545)): past the image, or reversed (x1 > x2, y1 > y2, or
  both) with its ends in the image, which `renderWindowInBounds()` (IOUtility.h) accepted, and `decode()` got the
  reversed window: the render fails with kOfxStatFailed and an error message, and `decode()` is not called. An empty
  window (x1 == x2) in the image renders (below).
* **An empty render window** ([#568](https://github.com/NatronGitHub/openfx-io/issues/568)): x1 == x2, y1 == y2, or
  both, in the output image, at scales 1 and 1/2: the render succeeds, and `decode()` is not called (there is nothing
  to write; the readers got a zero-size window, which they were not tested with).
* **The render window rounded to the tiles** ([#564](https://github.com/NatronGitHub/openfx-io/issues/564)): a test
  reader with 16x16 tiles, top-down and bottom-up (`isTileOrientationTopDown()`), and 64x60 frame bounds at (10, 7)
  (60 rows: the grids from the top and from the bottom differ),
  an UnPreMultiplied file (GenericReader decodes into its buffer): a 4x4 window is rounded outwards to the tiles that
  start at the left and top (or bottom) edges of the frame bounds, not to the whole width of the frame (top-down tiles)
  or to a grid at (0, 0); the window's pixels are the file's. A performance bug: the window that `decode()` gets is
  checked, not the time.
* **Tiles near the limits of an int** (#184): a test reader with 64x64 tiles (top-down) and frame bounds of 100 rows
  from y = -2147483600: the render window, rounded to the tiles that start at the top edge of the frame (distances
  from it above `INT_MAX`), is the exact window (it was computed in int), and the window's pixels are the file's.
* **Loop, Bounce and Hold with 4e9 frames** (#184): the frame range params from -2e9 to 2e9, rendered at -2.1e9 and
  2.1e9 (Loop and Bounce: the offset and the number of frames overflowed an int) and at +-1e12 (Hold, and Loop: the
  time was converted to int): the sequence frame that `decode()` gets is exact, or in the frame range.
* **`getLevelFromScale()` of a NaN scale** (#184): 0 (the full resolution), without converting NaN to int.

Like `test-render`, it sets `OCIO=test.ocio`.

### 1d. `test-ocio-cdl` — OCIOCDLTransform's Export to a .cc file (#105)

`ocio_cdl_test.cpp` drives `OCIOCDLTransform` (linked with `OCIOPluginBase.cpp`,
`GenericOCIO.cpp` and its OpenGL sources, as in the bundle) with the in-process host
of `ofx_test_host.h`, in the Filter context:

* with non-default slope, offset, power and saturation, the user sets the Export
  param to a new file in a scratch directory of the temporary directory
  (`kOfxActionInstanceChanged`, reason user edited): the file must be a
  ColorCorrection XML that an OCIO `FileTransform` reads back as a CDL with the
  same values, no error must be reported, and the param must be reset to its default;
* exporting to an existing file must report an error, leave the file unchanged, and
  reset the param;
* exporting an inverse grade (which a .cc file can't express) must report an error and
  write no file;
* exporting to a file that can't be created must report an error, without a persistent
  message (which would stop rendering), and reset the param.
* exporting with the param's default file name (empty) must report an error, without a
  persistent message, and write no file, in an empty current directory: the default used
  to be a placeholder text, written as a file of that name (#302).
* the premult checkbox (`OCIOPluginBase`, shared by the six OCIO plug-ins) when the Source clip is
  connected with a user edit, as some hosts do when they load a project (#457): on a new instance,
  it follows the premultiplication of the input; once the user set it, or in an instance created
  with the saved `premultSet` of a project in which the user set it, it is kept.
* the shared render (premult, a source with alpha < 1, Mix 0.5 and a Mask), pixel by pixel, with mask values outside
  [0, 1] (2, 4, -1): version 2 clamps the weight of the effect, Mix times the mask, to [0, 1], as the reference host
  (a mask of 2 or 4 applies the effect fully, -1 not at all); version 1, kept for old projects, doesn't (a mask of 4
  gives a weight of 2).

The test itself needs OCIO >= 2 (it reads the file back with `Processor::createGroupTransform()`).

With OCIO 2, Export used to fail (`GroupTransform::write()` with a nonexistent "CDL"
format, on an empty group), leaving an empty file. It sets `OCIO=test.ocio`.

### 1d2. OCIOFileTransform's CCC Id param, in `test-ocio-cdl`, with AddressSanitizer

`ocio_cdl_test.cpp` (the `filetransform` namespace), which reads the same CDL files and is built with
`-fsanitize=address` (not with MinGW), also creates an OCIOFileTransform
instance (whose file name is empty) and changes the file name: the CCC Id param must be shown for a `.cdl`, `.cc` or
`.ccc` file only (the extension after the last `.`, in any case), not for `cc` or `x.icc`. `updateCCCId()` compared the end of the file name with the extensions with `std::equal` on the reversed
strings, which read before the start of a file name shorter than the extension, as the default, empty, one (an ASan
stack-buffer-underflow). With libstdc++ (Linux), ASan doesn't see that read, which stays inside the
`std::string` object (its short-string buffer): only libc++ (macOS) catches the old bug. An empty File is the
identity, and a render copies the source, RGBA and RGB images (#683).

### 1d3. `test-ocio-processor-cache` — the processor caches of the OCIO plug-ins (#282, #283, #284, #402) and GenericOCIO's config (#275)

`ocio_processor_cache_test.cpp` drives OCIOCDLTransform, OCIODisplay, OCIOFileTransform, OCIOLogConvert and
OCIOLookTransform and OCIOColorSpace (GenericOCIO), which cache their last OCIO processor in an `OCIOProcessorCache`
(`IOSupport/OCIOProcessorCache.h`).
It writes its own OCIO configs and CDL files in its directory, and sets `$OCIO` to the first config.
- Concurrent renders: for each plug-in, a param that changes the processor is animated (the host's `numberAtTime`:
  one value at frame 1, another at frame 2), and 4 threads render the instance at alternating frames, each its own
  row of the image: every row must have the value of its frame (OCIOColorSpace: its Inverse param).
- A changed config during renders (#275): the main thread switches the OCIO config file param of OCIOLogConvert,
  OCIOColorSpace and OCIODisplay between two configs while 3 threads render. Every row must have the value of one
  of the two configs.
- `OCIOProcessorCache` itself is checked with a build counter: a hit doesn't build, and a failed build leaves the
  cache unchanged. The key that it replaces is released after its lock: a key type whose release makes another thread
  get from the cache, which must not wait for the lock.
- Before the fixes, three of the plug-ins copied the cached processor after releasing its mutex while another
  thread replaced it, and GenericOCIO reset and reloaded its config without a lock (a crash on a null config).
  `test-ocio-processor-cache-tsan` reports these data races: it is the same test, built with
  [ThreadSanitizer](https://clang.llvm.org/docs/ThreadSanitizer.html) (ctest `test-ocio-processor-cache-tsan`, with
  `IO_TESTS_SANITIZERS`; CI's weekly `linux-tsan` job runs it against a TSan-built OpenColorIO, and
  `linux-sanitizers` runs `test-ocio-processor-cache-renders-tsan`, without the purges and the config changes during
  renders, on every pull request).
- A changed context or config: OCIODisplay and OCIOLookTransform render the colorspace `ctx`, a CDL file whose name
  has the context variable `S`; setting `S` with the context params, or OCIODisplay's OCIO config file param, must
  change the output. Before the fix, OCIODisplay kept its old processor, and OCIOLookTransform ignored the context
  params.
- Reload (#361): OCIOFileTransform renders a CDL file, the file is rewritten with another slope, and its Reload
  button is pressed: the next render must use the new file. Before the fix, the processor cache of the OCIO config
  (which `OCIO::ClearAllCaches()` doesn't clear) returned the processor of the old file.
- Purge caches (#402): OCIOColorSpace, OCIODisplay and OCIOLookTransform render the colorspace `lut`, a CDL file,
  the file is rewritten with another slope, and the host purges the caches (`kOfxActionPurgeCaches`): the next
  render must use the new file. Before the fix, none of them handled the action, and `GenericOCIO::purgeCaches()`
  (also used by the readers and writers) didn't clear the processor caches of its config and instance. Then the
  main thread purges the caches while 3 threads render: every row must have the new slope (and
  `test-ocio-processor-cache-tsan` must report no data race).
- The mask clamp follows the version: OCIOCDLTransform, OCIOColorSpace, OCIOFileTransform, OCIOLogConvert and
  OCIOLookTransform, each with a transform that doubles its input, render with Premult off, Mix 0.5 and a mask of 2,
  4, -1 and 0.5. Version 2 clamps the weight of the effect, Mix times the mask, to [0, 1], as the reference host;
  version 1, kept for old projects, doesn't (a mask of 4 gives a weight of 2).
- OCIONamedTransform, which has its own config and processor cache, goes through the same checks: concurrent renders
  of one processor, config changes during renders, a context param, another config, the purge of a LUT file (also
  during renders) and the mask clamp (its version 1 clamps). The configs have the named transforms `nt_x2`, `nt_ctx`
  and `nt_lut`, the transforms of `x2`, `ctx` and `lut`.

### 1d4. `test-ocio-v2` — the OpenColorIO 2 features of the OCIO plug-ins (#354)

`ocio_v2_test.cpp` drives OCIODisplay and OCIOColorSpace in a Natron-like host (`kNatronOfxHostIsNatron`: the
instances build their menus from their config, and a param that the plug-in sets is reported to it), with
`OCIO=v2.ocio`, a small [OpenColorIO 2](https://opencolorio.readthedocs.io/en/latest/guides/authoring/overview.html)
config with [viewing rules](https://opencolorio.readthedocs.io/en/latest/guides/authoring/rules.html#viewing-rules),
shared views and named transforms, whose transforms are scales.
- Viewing rules (functional): OCIODisplay's View menu has the views that the rules allow for the Input Colorspace
  (by its name or its encoding; a role is its colorspace), and the views without a rule. A user edit of the input
  colorspace that makes the view unavailable gives it the colorspace's default view, as a change of display does;
  another change keeps it (the View string param is then shown), and it still renders.
- A shared view with a view transform renders (functional).
- Named transforms (functional): OCIOColorSpace's menus list them after the colorspaces, and it applies them as
  OCIO's ColorSpaceTransform does (forward as the input, inverted as the output; the other side is then ignored);
  OCIODisplay's input menu has none. Regression: a named transform typed in the string param stays (v2.ocio has no
  `default` role, for which `canonicalizeColorSpace()` took any name that is not a colorspace).
- The View menu's entries are those of its last rebuild: with an Input Colorspace that varies (an expression: it
  doesn't animate, #544), choosing an entry at another time sets the view that the entry shows. With no view for the
  colorspace (the display `studio`), the menu is empty and the View string param is shown; with an Input Colorspace
  that the config lacks, the instance is created and the menu has all the views.
- Regression: after a change of the OCIO config file param, OCIODisplay's Display and View menus are those of the new
  config (`test.ocio`, the program's argument), and a display that the new config lacks gets its default display;
  before, the Display menu kept the displays of the old config. With no valid config, the string params are shown.
- `test-ocio-v2-cascading` runs the named-transform menu check in a host with cascading menus
  (`kNatronOfxParamPropChoiceCascading`): an entry is `family/name`, where a `/` of the family makes a submenu and a
  `/` of the name (the colorspace `log/alt` and the named transform `1/4` of v2.ocio) shows as U+2215 DIVISION
  SLASH, so that it doesn't; the entry still sets the name (#724).
- `test-ocio-v2-not-natron` runs, in a host that is not Natron (no Display and View menus), the regression check of
  a change of the OCIO config file param: to `v2-monitor.ocio`, which has the display but not the view, the display
  stays and the view gets the display's default view; to `test.ocio`, the display gets the new config's default
  display and the view its default view; and it renders. Before, the display and view were kept and the render failed
  (#718).

### 1d5. `test-ocio-named-transform` — OCIONamedTransform

`ocio_named_transform_test.cpp` drives OCIONamedTransform in a Natron-like host with cascading menus, with the
OpenColorIO 2 configs of [`ocio_nt/`](ocio_nt) (`ntA.ocio` to `ntG.ocio`, `ntR1.ocio`, and the 1D LUTs `a.cube`,
x2, and `b.cube`, x0.5), hand-written for this test (`OCIO=ocio_nt/ntA.ocio`). The input is 24x1, pixel x
(0.04 x, 0.3, 1 - 0.04 x, 0.5); the tolerance is relative, 1e-5 (5e-5 for an ExponentTransform, whose power function
OCIO approximates; for +inf, +inf or at least 1e19). It checks:
- the menu: the active named transforms in the config's order, as family/name (a family with `/` gives more
  levels, none puts the entry at the top level; a `/` of the name shows as U+2215 DIVISION SLASH, #724), without the
  inactive ones; a new instance gets the first one, set by
  the plug-in (the default is empty, so that the host always saves the name); a config without an active named
  transform gives an empty menu, an empty name and a render error; a user's change of the config file then gives an
  empty name the first named transform of the new config (a plug-in edit, as in a project load, doesn't: "No named
  transform selected."; nor does a user's change to a config without an active named transform: the name stays
  empty, with that config's error); an empty name (also without a config, or with one that doesn't load) gives that error at
  creation too, as a persistent message, which stays after a change of another param (Help) and is cleared once a
  name is set;
- the renders: the forward transform, or the inverse of the inverse transform when there is no forward one; a
  cross-channel matrix; a LUT named with a context variable of the config; values outside [0, 1], inf and NaN, not
  clamped; an RGB source; a no-op is an identity;
- the name: a name or an alias, in any case, is rewritten to the name on every path (a new instance, a loaded
  project, an edit); `/` in a name or an alias works; a prefix, a menu label or an unknown name fails the render and
  is kept, and so is an inactive name (the lookup of the menu, among the active named transforms only);
- the errors: a transform that can't be built (a missing LUT, also when an inverse transform exists) fails the
  render with the name and OCIO's message, and so does a config file that doesn't load;
- the context params set the variables of the context, and the processor cache follows them;
- Mix, the mask, premult, and the output alpha, which is the source's bit for bit (also 2, inf, NaN, -1, with Mix
  and premult): OCIO sees an alpha of 1, which is then restored (`OCIOAlphaEnum::eAlphaKept`,
  `OCIO/OCIOPluginBase.h`). With `ntG.ocio`, whose transforms change or read alpha, premult multiplies RGB by the
  source's alpha, and a transform sees alpha as 1, also in an RGB image, whatever the version of OpenColorIO. A render window of two rows inside a 24x3 image with top-down padded rows writes only the window;
- `isIdentity` fails, as the render does, for an unknown name or a transform that can't be built;
- a change of config, and a project loaded with another config: the name always wins (found again at its new index,
  or kept with an error, and working again when the config comes back).

`test-ocio-named-transform-not-natron` runs it in a host that is not Natron, without cascading menus: the entries are
the names, and with a config other than `$OCIO` the menu (built from `$OCIO`) is hidden and the string param shown.
`test-ocio-named-transform-builtin` renders the named transform `sRGB - Curve` of the built-in config
`ocio://cg-config-v2.2.0_aces-v1.3_ocio-v2.4`; it needs OpenColorIO 2.4 (else exit status 77, a ctest skip).

### 1d6. `test-ocio-plugin-base` — the render and the messages that the OCIO plug-ins share (#723, #728, #765)

`ocio_plugin_base_test.cpp` drives the OCIO plug-ins in a Natron-like host, with `OCIO=v1.ocio`, a version 1
config whose transforms are the cross-channel matrix R' = R + 0.5 G (a diagonal matrix is applied as a scale, which
leaves alpha alone). The input is 6x1, with the alphas 0.7 (on a pixel whose R is +inf), 2, +inf, NaN, -1 and 1.
- Alpha (regression, #723): version 2 of OCIOColorSpace, OCIOCDLTransform (a power of 2), OCIOFileTransform (the
  matrix file `skew.spimtx`), OCIOLogConvert and OCIOLookTransform applies the transform and gives the source's
  alpha, bit for bit: OCIO sees an alpha of 1. Version 1, kept for old projects, hands alpha to OCIO, as the released
  version: the matrix makes the alpha of the infinite pixel NaN, and the CDL, with a version 1 config, clamps the
  alphas NaN and -1 to 0. (OCIONamedTransform's alpha is checked by `test-ocio-named-transform`; OCIODisplay
  processes alpha.)
- The config error (regression, #728): in OCIOColorSpace, OCIODisplay, OCIOLookTransform, OCIOLogConvert and
  OCIONamedTransform (with `v2.ocio`, so that it has a named transform), a config file that doesn't load gives a
  persistent error (OCIOLogConvert, which then uses the current config: a persistent warning that says so), which
  the Help button, a param change that doesn't render, no longer clears; once the config file loads again, the
  message is gone. OCIOCDLTransform and OCIOFileTransform use the current config, which always loads.
- The (un)premult rule (#765): with (Un)premult checked, on a 10x1 input of colour (0.2, 0.1, 0.15), then its negation (whose op is negative where d <= 0), and alphas 0, -0,
  -1, -inf, 0.25, 0.5, 1, 1.5, +inf and NaN, version 2 of the six plug-ins above and OCIONamedTransform (`v2.ocio`) use
  SupportExt's Reference rule (`PremultRuleEnum::ePremultRuleReference`): with d the alpha (1 - alpha with Invert),
  black (+0) where d is 0 or less (d a zero of either sign), op(c / d) d where 0 < d < 1, op(c) where d is 1 or more, +inf
  and NaN included, and the source's alpha, bit for bit, where op is the plug-in's transform rendered by the same
  instance with (Un)premult off. The comparison is exact (the same bits go to OCIO, and the premult is one float
  multiplication); a NaN colour is accepted only where op is NaN and d is 1 or more (OCIODisplay's 4x4 matrix at the
  alphas +inf and NaN, OCIO's output, which openfx-io#768 keeps). The CDL's power of 2, which isn't linear, tells the
  rules apart at b = 1.5; for the linear transforms, only the alphas +inf and NaN do. OCIODisplay (the view `Skewed`,
  gain 2, which applies to alpha too) multiplies by the source's alpha, not by the one that OCIO gave, and has no
  Invert param (the reference's OCIODisplay has no (un)premult); the others have it in these versions only. At Mix
  0.5, the colour is the mix of that output and the source, and the alpha is still the source's. OCIOColorSpace from
  `linear` to `linear` (no processor) and OCIOCDLTransform's default grade (a no-op processor) are identities with
  (Un)premult off and on, with and without Invert, as on the reference host, and version 2 renders them as the source,
  bit for bit. Version 1 (released) keeps its rule: a NaN alpha gives a black colour, and it has no Invert param.
  The OpenGL render doesn't (un)premultiply (the CPU renders while (Un)premult is checked).
- The Help message: in the same plug-ins, with a config that loads, it starts with `GenericOCIO::helpHeader()`'s
  lines, where the description of `v1.ocio`, on two lines, shows on one (OCIOLogConvert showed it as it was;
  OCIONamedTransform's `v2.ocio` has no description).

### 1d7. `test-ocio-gl-render-glctx` — the OCIO plug-ins' OpenGL render (#753, #789)

`ocio_gl_render_test.cpp` renders with OpenGL, as Natron does, through the code that no other test reaches:
`OCIOPluginBase::renderGPU()`, `GenericOCIO::applyGL()` (`IOSupport/GenericOCIOOpenGL.cpp`, its fragment shader) and
OCIO's shader and LUT texture builder (`IOSupport/glsl.cpp`). It gives `ofx_test_host.h` (with `OFX14_GL=1`) an
OpenGL render suite that loads the input clip into a float texture, and binds a framebuffer object whose float
texture is the output, with a viewport and an orthographic projection in pixels, in the offscreen OpenGL context of
`offscreen_gl_context.h` (the software renderers of the `-glctx` tests of section 1f3: CGL's on macOS, Mesa's llvmpipe
through EGL on Linux). The instance gets its context data from `kOfxActionOpenGLContextAttached`, as in Natron.

Each case renders a 16x8 premultiplied RGBA float image, with values from -0.25 to 1.5 and alphas from 0 to 1, on the
CPU and with OpenGL; every component must agree within the case's tolerance, relative above 1 (rounding, not bit for
bit: 2e-5 for the CDL and 3e-7 for the others, just above the differences measured with both renderers; CI's macOS
runner's renderer was not measured, and its results are informative). The cases:

* OCIOFileTransform version 2 (the shader that keeps the source's alpha: OCIO sees an alpha of 1) and version 1 (the
  shader that hands alpha to OCIO), with a 4x4 matrix in an Autodesk CTF file that reads and writes alpha, written by
  the test: the two versions' CPU renders must differ, in R and in alpha, and each OpenGL render must match its own
  version's, so that a `keepAlpha` that is inverted or constant fails;
* OCIOCDLTransform version 2 and version 1, then version 2 after a change of the grade, with the same context data
  (the cached shader must be rebuilt), and version 2 with the images and the render window at (-3, 5)-(13, 13): the
  host's projection is the render window's, as in Natron, and the plug-in draws its quad at the source's bounds;
* OCIOFileTransform version 2 with a 1D LUT (`.spi1d`) and a 3D LUT (`.spi3d`), written by the test, which the shader
  reads from OCIO's textures;
* OCIONamedTransform (the shader that keeps the source's alpha) with the named transform `both` of
  `tests/ocio_nt/ntA.ocio`, a matrix, the config given to the test on its command line (#789);
* the reference host's features (#766), with `$OCIO`, `tests/ocio_features.ocio`: OCIODisplay (the shader that hands
  alpha to OCIO) with the gain, the saturation and the gamma of the view `Square root`, then the same in the inverse
  direction, then with the Matte overlay channel view (an overlay after OCIO's function in the shader), changed to the
  RGB channel view, whose processor is the same: the cached shader must be rebuilt without the overlay (tolerance
  4e-5: the powers of the view and the gamma, up to 2.3e-5 in the inverse direction); OCIOCDLTransform and
  OCIOFileTransform (the 1D LUT) in the working space `x2`.

The test also checks the host's own OpenGL setup before each render (so that its errors aren't blamed on the
plug-in), that the OpenGL render frees the textures it loads, and that it leaves no OpenGL error. It runs on macOS
and on Linux where CMake finds `OpenGL::EGL` (CI's Linux job checks that it is registered), not on MS Windows, whose
CI runners have no OpenGL 2 driver.

### 1d8. `test-ocio-default-*` — the colorspaces of a new OCIO node, reader or writer (#720, #783)

`ocio_default_test.cpp` creates OCIOColorSpace, OCIOLookTransform and OCIODisplay, versions 1 and 2, in a
Natron-like host (or, `-not-natron`, another host), with the hand-written configs of [`ocio_default/`](ocio_default),
whose colorspaces are First, SceneLin, RefLin and Raw, or OCIO's built-in cg config. The reference host's OCIO nodes
default their colorspaces to the role `scene_linear` with every config, and fail when the config doesn't have it
(black-box runs of its OCIOColorSpace, OCIOLookTransform, OCIODisplay, OCIOCDLTransform and OCIOFileTransform,
2026-12-19, with the configs natron, its cg config v3.0.0 and nuke-default, and with configs without `scene_linear`). It
checks:
- version 2: the colorspace params, and OCIODisplay's Display and View, have no declared default, so that their names,
  which depend on the config, are always saved; a new instance gets `scene_linear` (`a.ocio`, where it differs from
  `reference`; `b.ocio` and the built-in config, which have no `reference`), else the config's `default` role
  (`c1.ocio`: `default`, Raw, under its canonical name, as a menu edit names it), else its first colorspace (`c2.ocio`: First), the config's default display, and the display's
  default view for the Input Colorspace (`a.ocio` has a viewing rule that makes it differ from the display's own); it
  renders; a reset of a param to its empty default, by the user or by a plug-in (`kOfxChangePluginEdited`), sets the
  same value again, and a reset of a colorspace menu gives the same colorspace;
- version 1, which Natron 2.5.0 shipped: an instance whose params are not set (a new one, or a 2.5.0 project, which
  didn't save a param left at its default) gets the role `reference`, the declared default of 2.5.0 with a config
  that has that role (with one that lacks it, 2.5.0's was the unresolved role name `scene_linear` or `default`, and
  the unresolved name `reference` is kept), the config's default display and the display's own default view;
- in both versions, saved values stay; a reset of a version 1 colorspace menu, whose string param keeps an unresolved
  `reference`, gives the colorspace that an unknown name gets, the config's `default` role (`d.ocio`: Raw), else its
  first colorspace (#783).

In every mode, it also checks the readers and writers (ReadPFM and WritePFM, #783): their colorspace params have no
declared default either; the colorspaces of a new instance (`scene_linear`) are recorded in secret params that are
not saved (`ocioInputSpaceNew`, `ocioOutputSpaceNew`), and a new instance, or a project that didn't save them, gets
them resolved in its config, as the declared default that they replace (without fallback, as before); resets and
saved values as above. With `a.ocio`, an OCIOColorSpace whose own OCIO Config File is `c1.ocio` gets c1's colorspace,
and its menus' default entry is that colorspace in c1, not in `$OCIO`. With `d.ocio`, OCIOLookTransform's Look, a
string param without a declared default, gets the first look (Half), renders it, follows the menu, and gets the first
look again on a reset; a saved look stays; version 1, whose menu is saved by index as Natron 2.5.0 did, gets the look
of a saved index when the project has no Look string param, renders the look of the menu's index when the menu has an
expression (which Natron reports as keys), and fails the render when the saved index is past the looks; an instance
created without a config shows the Look menu, Append and Single Look once a config file that loads is set; the Look
menu is rebuilt with the looks of the new config file (none in `c1.ocio`, then d's two again), whether the user or a
plug-in or a script changes it (`kOfxChangePluginEdited`, as Natron reports a project script's change); Single Look
defaults to checked, whatever `$OCIO`. In a host that is not Natron (`test-ocio-default-d-not-natron`), whose menu
keeps the looks of `$OCIO`, another config file hides the Look menu, Append and Single Look, and the config of `$OCIO`
shows them again.

`test-ocio-default-builtin` needs OpenColorIO 2.4 (else exit status 77, a ctest skip).

`test-ocio-default-nonascii` copies `a.ocio` into a folder named `ocio é日本`, in a new folder of the temporary
directory, and sets `$OCIO` to it: the default of the config file param is that path in UTF-8, and the config loads.
Plug-ins that read `$OCIO` with `getenv()` fail it only on Windows, where that gives the path in the ANSI code page
(https://github.com/NatronGitHub/Natron/issues/1081).

### 1d9. `test-ocio-features` — the reference host's features that the OCIO plug-ins follow (#766)

`ocio_features_test.cpp` renders an 8x1 RGBA float image, with positive colours and alphas from 0 to 1, through the
latest version of the OCIO plug-ins, with `OCIO=ocio_features.ocio`, a config whose colorspace `x2` is twice the
reference (scene_linear, `x1`), whose display `monitor` has the view `Square root`, whose luma coefficients are
(0.25, 0.5, 0.25), and whose look `missinglook` reads a file that doesn't exist. The expected values are computed by
the test; the renders with a power are compared within 4e-5, relative above 1 (OCIO's CPU processor computes powers
with a fast approximation: up to 2.7e-5 here).
- OCIODisplay's Saturation: with gain 2, saturation 0.5 and gamma 1.25, the view renders
  sqrt(luma + 0.5 (2 x - luma))^(1 / 1.25), luma that of 2 x, and alpha (2 a)^(1 / 1.25) (the gain and the gamma
  apply to alpha too).
- OCIODisplay's Direction Inverse: the inverse of that render gives back the source; with the Luminance channel
  view, the channel view is applied after the inverse (the luma of the source); a Gain or a Saturation of 0, which
  can't be inverted, fails the render.
- OCIODisplay's Matte overlay channel view: on the view `Plain` (the identity), exactly the overlay of
  `OCIOOverlayEnum` (`IOSupport/GenericOCIO.h`), in float, RGBA, with an infinite red and green at alpha 0 (they stay
  infinite), and RGB, where alpha is 1; on the view `Square root` with gain 2 and gamma 1.25, the overlay of the
  displayed colour and alpha (it comes after the view, the gain and the gamma); with (Un)premult on a premultiplied
  image, the overlay of the unpremultiplied colours, premultiplied: c (1 - a / 2) + a² / 2 in red.
- The Working Space of OCIOCDLTransform and OCIOFileTransform (a `.cc` file of the same grade): in `x2`, the grade of
  x / 2, times 2; a new instance has the role `scene_linear`, which grades the image as it is; an unknown working
  space fails the render; OCIOCDLTransform's Export refuses a grade in `x2` (the `.cc` format has no colorspace) and
  writes it in `scene_linear`.
- OCIOLookTransform's Ignore Errors: the look whose file is missing fails the render, unless Ignore Errors is
  checked, which renders the conversion from the input to the output colorspace (`x1` to `x2`: halved), in both
  directions; a look that exists is applied; a look that is not in the config still fails.
- Version 1 of each plug-in, kept for old projects, has none of these params, and OCIODisplay's channel view has 6
  entries there (7 in version 2).

`test-ocio-features-no-ocio` runs the same program with `--no-ocio` and `$OCIO` unset (OpenColorIO's raw config): a
new OCIOCDLTransform or OCIOFileTransform has the Working Space `scene_linear`, shown as text (the raw config has no
such colorspace, so the menu is hidden), and applies its grade to the image as it is, without an error.

### 1e. `test-ocio-static-params` — the OCIO colorspace params don't animate (#544)

`ocio_static_params_test.cpp` drives `OCIOColorSpace`, `OCIODisplay`, `OCIOLookTransform`, `OCIONamedTransform`,
`WriteOIIO`, `ReadOIIO`, `WriteFFmpeg` and `ReadFFmpeg` (linked with the reader/writer plug-ins of the tests and the OpenGL sources of
`ocio_cdl_test`) with `ofx_test_host.h`, whose parameter suite it replaces with one that animates string and choice
params like Natron, and declares `kNatronOfxHostIsNatron`:

* held values; a param with an expression reports keys at 0 and 1; string params are read at `floor(t + 0.5)`;
* a param that doesn't animate keeps the keys of a project saved when it animated, and follows them: the plug-in's
  `paramSetValue` only sets its static value, as in Natron (`Node::loadKnob()` clones the saved curves before
  `kOfxActionCreateInstance`);
* the plug-in's changes re-enter `kOfxActionInstanceChanged` before they return, once the instance is created.

The config is `swap.ocio` (`OCIO=swap.ocio`), where xN is N times the reference, so that the renders tell the
colorspaces apart. The test checks:

* the descriptors: the colorspace params and their menus, the OCIO config file, the context variables, OCIODisplay's
  Display and View (and their menus) and OCIOLookTransform's Look and Look Combination have
  `kOfxParamPropAnimates` 0 (and OCIODisplay's Gain still animates);
* a new instance deletes no key; a menu edit sets the string param, and a string edit sets the menu;
* loading a project saved when these params animated (keys on the colorspaces, one at a fractional time, on the
  context variables, on OCIODisplay's View and its menu, on OCIOLookTransform's Look and Look Combination, and on
  WriteOIIO's and ReadOIIO's colorspaces): each param gets the value of its first key and has no keys, and only
  the params that had keys are changed (OCIOColorSpace's renders follow; `swap.ocio` has no looks, so
  OCIOLookTransform is not rendered); ReadOIIO doesn't take that for a user edit of its colorspace, and WriteOIIO
  then guesses the output colorspace from a new file name, unless the user set it;
* Swap Colorspaces swaps the string params in one edit block (and does nothing for equal colorspaces);
* a host that refuses `paramDeleteAllKeys` during `kOfxActionCreateInstance` (an error status, or no function): the
  instance is still created, and the params keep their keys (best effort, ofxParam.h's V1.4 note);
* a string param with an expression (as in a duplicated node; during a Natron project load, expressions are restored
  after `kOfxActionCreateInstance`) keeps its keys, the menu shows the expression's value, and neither a menu edit
  nor Swap Colorspaces sets it; a menu with an expression (e.g. that of Link to) sets the string param;
* OCIONamedTransform: its string param and menu don't animate, and a string param with an expression (an alias, in
  another case) is not rewritten to the name, neither on its own change nor on a menu edit, and still renders; nor
  is one whose value is empty filled with the first named transform when the user changes the config file;
* a host that doesn't animate strings (like hostDemo), and an instance without a config;
* the plug-ins never set a key.

`test-ocio-static-params-not-natron` (`OCIO_STATIC_NOT_NATRON=1`) runs it in another host than Natron (no
`kNatronOfxHostIsNatron`: OCIODisplay has no menus; string params read at the given time).

### 1f. `test-oiio-threads` — OpenImageIO's thread pool, shared by the OIIO plug-ins (#118, #250, #256)

`oiio_threadpool_test.cpp` loads ReadOIIO, WriteOIIO and OIIOResize in the in-process
host of `ofx_test_host.h`, which share OpenImageIO's default thread pool, as in IO.ofx.
The instances of the OIIO plug-ins are counted (`OIIOThreadsUser`, OIIOGlobal.h): the first one starts the pool, and
the destruction of the last one stops it, for a host that exits without kOfxActionUnload (OpenImageIO requires its
pools to be shut down before exit, #250). Each OIIO plug-in also stops the pool in its unload action, but only if it
is the last OIIO plug-in loaded. The test checks that:
* WriteOIIO's load starts OpenEXR's pool (OpenImageIO's OpenEXR writer starts it when the load creates an
  `ImageOutput` for `.exr`), and on MS Windows that the pool is stopped at the end of that load, while no instance
  exists (#256); with an instance, it must run (`ExrThreadsUser`, ExrThreads.h, starts it again). Built without
  OpenEXR's headers, these checks cannot run, and the test fails if OpenImageIO has an EXR writer;
* after ReadOIIO's unload (and a reload and unload, as in a plug-in scan) while an OIIOResize instance exists, the
  pool must keep its `hardware_concurrency() - 1` threads and OIIOResize must render (`ImageBufAlgo::resize()`, with
  the host's 4 CPUs);
* with two instances, the destruction of one keeps the threads; the destruction of the last one stops the pool (0
  threads), while the plug-ins are still loaded, and a new instance starts it again;
* the unload of the last OIIO plug-in leaves it stopped;
* 8 threads create and destroy `OIIOThreadsUser` objects concurrently: the pool must run while each one exists, and
  be stopped at the end. `test-oiio-threads-tsan` builds and runs it with
  [ThreadSanitizer](https://clang.llvm.org/docs/ThreadSanitizer.html) (ctest `test-oiio-threads-tsan`, with
  `IO_TESTS_SANITIZERS`).

It sets `OCIO=test.ocio`.

`test-exit-without-unload` (when the build has HostSupport) builds
`hostdemo/exit_without_unload.cpp`, a host built on HostSupport and linked with OpenImageIO, and runs it 10 times
(`hostdemo/exit_without_unload.sh`, with a 120 s watchdog each) with the test-only reader bundle (`.reader_window_host/plugins`): it renders
a TIFF file (written by `oiiotool`) with ReadOIIO, destroys the instance, and returns from `main()` without
kOfxActionUnload. Each run must exit. When the plug-in uses the program's OpenImageIO (the bundle is not deployed with
its own copy), the pool must have
`hardware_concurrency() - 1` threads with the instance, and 0 after it was destroyed.

`test-raw-unload` (when the build has HostSupport, #239) builds `hostdemo/raw_unload.cpp`,
a host built on HostSupport, not linked with OpenImageIO, LibRaw or OpenMP (so that nothing else keeps them loaded),
and runs it 5 times (`hostdemo/raw_unload.sh`, with `OMP_NUM_THREADS=4` and `OMP_WAIT_POLICY=active`, and a 120 s
watchdog each) with the test-only reader bundle (`.reader_window_host/plugins`). It renders a 640x480 DNG file with ReadOIIO, destroys the
instance, unloads the plug-ins (kOfxActionUnload, then `dlclose()` or `FreeLibrary()`), keeps running for 3 s, and
exits. LibRaw's demosaic uses OpenMP on Linux (libgomp) and MS Windows (MSYS2's libgomp-1.dll), whose idle workers
outlive the render: ReadOIIO keeps the OpenMP runtime loaded (`pinOpenMPRuntime()`, OIIOGlobal.h). Each run checks:
* the OpenMP runtime loaded after the render is still loaded after the unload (the main check: an unloaded runtime does
  not always crash within the run); without one, the run prints a note, and fails with `IO_HOSTDEMO_STRICT=1` on Linux
  and MS Windows, where LibRaw uses OpenMP (so that the test can't silently stop exercising anything);
* the render was demosaiced by LibRaw: RGB or RGBA output, with R, G and B not all equal (a TIFF reader reads the CFA
  as one channel, which ReadOIIO outputs as Alpha);
* no crash, within the 3 s after the unload or at exit;
* the plug-in binary is unmapped after the unload
  ([#264](https://github.com/NatronGitHub/openfx-io/issues/264)): otherwise a reload gets the same image, with its
  static state, and the runtime stays loaded whatever the pin does. The bundle exports only the OFX entry points, with
  the export list of the real ones: on Linux, GCC's GNU unique symbols (the static variables of inline functions and
  templates) in the dynamic symbol table make `dlclose()` a no-op. On macOS, dyld never unloads an image that has
  thread-local variables (the `MH_HAS_TLV_DESCRIPTORS` header flag): the per-thread values of GenericReader, of
  openfx's Support library and of SupportExt's overlays use `OFX::MultiThread::ThreadScope` (ofxsMultiThread.h).
  This test unloads the test bundle, which has only the readers; `io-plugin-unload` (CMake, not on Windows) unloads
  the real IO.ofx twice with openfx's `plugin-unload-test`, which also checks that it has no thread-local variables
  (`MH_HAS_TLV_DESCRIPTORS` on macOS, a `PT_TLS` program header on Linux), #524.

It also prints the thread counts (Linux, MS Windows). macOS does not exercise the pin: MacPorts' LibRaw has no OpenMP,
so the test bundle links no OpenMP runtime.
The DNG file is written by `raw_unload --write-dng`: an uncompressed 16-bit RGGB CFA DNG with the minimal DNG tags,
which LibRaw reads (OpenImageIO's `raw` reader), since no RAW file can be committed, and a download would make the
test depend on the network.

### 1f2. `test-oiio-edge` — OIIOResize and OIIOText with degenerate inputs

`oiio_edge_test.cpp` links the OIIO plug-ins with `OIIOResize.cpp` and `OIIOText.cpp`, in the Filter context:

* **OIIOResize, empty source**: an empty (0x0) source image resized to 32x32 with the default filter renders black
  (it segfaulted in `ImageBufAlgo::resize()`).
* **OIIOResize, filtered resize** (a regression check): a 16x16 source with a non-constant pattern resized to 8x8
  (the default filter is then lanczos3) and to 32x32 (blackman-harris) keeps the checksums measured with the
  `Filter2D*` form of `ImageBufAlgo::resize()`, to 1e-5 relative. OpenImageIO 3 builds use its form with keyword
  arguments, which must give the same image.
* **OIIOResize, Preserve PAR**: the coordinates of a source RoD of +-DBL_MAX or +-inf are clamped to +-5e289 before
  the sizes and ratios (inf / inf was NaN, converted to int): 100x100, and 100x0 for DBL_MAX x 10; sizes above INT_MAX
  give the same RoD as before (an infinite x and y 0..3e9: 100x69); 200x100 into 100x100 gives 100x50.
* **OIIOResize, infinite source RoD**: when the source clip changes, the Size param is the RoD size clamped to INT_MAX
  (the subtraction overflowed int). In versions 2 and 3, as the Preserve PAR cases.
* **OIIOText**: a text position of +-DBL_MAX or 1e12 renders the source (it was converted to int).
* **OIIOText, a font that doesn't exist**: the render fails (`kOfxStatFailed`) with OpenImageIO's error message
  about the font (it succeeded, and passed the source through without the text, #295).
* **OIIOText, a render window not in the output image**: past it, or reversed in x or in y with its ends in the image
  ([#545](https://github.com/NatronGitHub/openfx-io/issues/545): it was accepted, and OIIOText allocated a buffer of
  a negative size): the render fails (`kOfxStatFailed`) with an error message.
* **OIIOResize, Type, Size or Format set before the Source is connected**
  ([#523](https://github.com/NatronGitHub/openfx-io/issues/523)): the user sets one of them (a user edit), then
  connects an 8x8 Source: the Type, the Size (100x50) and the Format are kept; they were replaced by the source's. Without
  such an edit, the first connection still sets the Size to the source's.
* **OIIOResize, the source's format on the first connection**: an HD Source sets Type Format and HD, and a
  2048x2048 Source Type Format and square_2K (the search stopped before the last format, so it set Type Size).
  A 914x778 Source with a PAR of 2 sets 1K_Cinemascope (its canonical size, 1828x778, was compared with the format's, so
  it set Type Size); in a host without multiple clip PARs, the size in pixels alone selects the format.
* **OIIOResize, a Format whose pixel aspect ratio is not the host's**, in a host with and without multiple clip PARs:
  the Output's PAR is the format's, or stays the host's, and the image has the size of the format in pixels in both.
  Without multiple clip PARs, 1K_Cinemascope (914x778, PAR 2) gave 1828x778 pixels in a host of PAR 1, and HD 1800x1080
  in one of PAR 768/720. A Source of the format's size is passed through only if it has the Output's PAR.
* **OIIOResize, Type Size with a Source whose pixel aspect ratio is not 1**: in version 3, the Size is in pixels (a Size
  of 300x200 gives 300x200 pixels), Preserve PAR included, a Source of that size is passed through, and the first
  connection sets the Size of the Source in pixels. In version 2, kept for the projects of Natron 2.5.0, the Size is in
  canonical units (300x200 gives 150x200 pixels with a PAR of 2). A Size of 1920 with a PAR of 1.33 gives 1920 pixels, not
  1921 (1920 * 1.33 / 1.33 is just above 1920).
* **OIIOResize, a Source whose region ends inside its last pixel** (0..1919.5): it is passed through for 1920 pixels, as in
  Natron 2.5.0, and 0..1920.4 is not.
* **OIIOResize, the clip preferences slave params**: the Type, the Format and the Size, which give the output format.

OIIOText needs one of OpenImageIO's default fonts (DroidSans, cour, Courier New or FreeMono; on Ubuntu:
`fonts-freefont-ttf`), or a directory with one of them in `OPENIMAGEIO_FONTS` (OpenImageIO only searches the system
font directories one level deep, see `.github/workflows/ci.yml`).

The conversions are only detected by UBSan: build it in a separate build directory configured with
`-DCMAKE_CXX_FLAGS="-fsanitize=undefined,float-cast-overflow -fno-sanitize-recover=all"`
(`cmake --build <dir> --target oiio_edge_test`).
It sets `OCIO=test.ocio`.

### 1f3. `test-ofx14` — every plug-in in an OFX 1.4-only host

Every plug-in must work in a host that supports only OFX 1.4 or older: the features of OFX 1.5 and later, and the
Natron, Nuke, Vegas and other extensions, are optional. `ofx14_host_test.cpp` links every plug-in of `IO.ofx` (the
sources of the `IO` target of [`../CMakeLists.txt`](../CMakeLists.txt), with OpenGL render support as in the bundle; the SeExpr plug-ins if SeExpr 2.11 is in
`SEEXPR_HOME`, the PNG ones if pkg-config finds libpng) with the host of `ofx_test_host.h` in its OFX 1.4-only mode
(`gOfx14Only`):

* `fetchSuite` returns NULL for every suite but the mandatory ones of OFX 1.4 (Property, ImageEffect, Parameter,
  Memory, MultiThread V1, Message V1 and V2, Interact V1): no OpenGL render suite, DrawSuite, MultiThread V2,
  multi-plane suite, camera suite...;
* any property that is not defined in the OFX 1.4 headers (`ofx14_names.h`, generated from the headers of
  [OFX_Release_1_4_TAG](https://github.com/AcademySoftwareFoundation/openfx/tree/OFX_Release_1_4_TAG/include),
  without the optional `ofxOpenGLRender.h`) is unknown, on every property set: reading it, or setting it, fails with
  `kOfxStatErrUnknown`. So the host has no Natron or other extension property, no colour management and no OpenGL;
* the plug-ins get the host from `OfxPlugin::setHost`; `OfxSetHost` (OFX 1.5) is never called.

A known property that was never set has its default value (0, "" or NULL), as in a real host, but only on the
property sets it belongs to (e.g. `kOfxParamProp*` on a param): on the host, on the action arguments, or on another
property set, it is unknown (`kOfxStatErrUnknown`), and so is its dimension.

For each plug-in: Load, Describe (and the overlay interact's Describe and CreateInstance, which must be an
OverlayInteractV1), DescribeInContext in each of its contexts, with an instance and an InstanceChanged on each of
its params, then in the filter context (filters) or the general context (readers, writers): CreateInstance,
GetClipPreferences, GetTimeDomain, GetRegionOfDefinition, GetRegionsOfInterest, GetFramesNeeded, IsIdentity,
Begin/EndSequenceRender, the render of one frame, DestroyInstance, Unload. Each must succeed without an error message;
filters and readers must write their whole output; the writers write the files that the readers then read (PNG, EXR,
PFM, TIFF, MOV), whose images must be the writer's input; the writers' time domain must be their input's frame range
(1..3: the default frame range is the time line's, and the host has no TimeLine suite, which is optional), and their
RoD the input's, also with the input format (`formatType` 0: the host has no `kOfxImageClipPropFormat`); the OCIO
plug-ins that are an identity with `test.ocio` must output their input. A plug-in of the binary without a test fails.
In the full host (`--full`), the file extensions that WriteOIIO, ReadFFmpeg and WriteFFmpeg declare are checked
(section 1; the OFX 1.4-only host doesn't know the property).
Each filter and reader then renders once more with a half float output image (and source)
([#494](https://github.com/NatronGitHub/openfx-io/issues/494)), a depth that only RunScript declares: a plug-in that
did not declare it must fail with `kOfxStatFailed` and an error message, the code that the OFX spec lists for render
("plugin to post message"; no message in the OFX 1.1 host, which has no Message suite V2); GenericReader, the OCIO plug-ins, SeExpr, SeGrain and SeNoise returned
`kOfxStatErrFormat`, `kOfxStatErrImageFormat` or `kOfxStatErrUnsupported`, mostly without a message. (Not the
writers: a failed render removes their file, which the readers read; `test-spec-statuses` checks them.)
Each filter and reader also renders with a reversed render window (x1 > x2, then y1 > y2) whose ends are in the
output image ([#545](https://github.com/NatronGitHub/openfx-io/issues/545)): it must fail with `kOfxStatFailed` and
an error message (GenericReader, the OCIO plug-ins and OIIOText, which accepted it: ReadOIIO then failed an assert in
a debug build, and ReadPNG, the OCIO plug-ins and OIIOText ran out of memory; and SeExpr, which didn't check the
window), or render nothing (SeGrain,
SeNoise and RunScript use SupportExt's processors, which return early). A plug-in that doesn't support tiles
(`kOfxImageEffectPropSupportsTiles` 0: OIIOResize, which renders its whole output image) may also render as for its
RoD.
It also checks some host quirks of
[openfx-misc's README-hosts.txt](https://github.com/NatronGitHub/openfx-misc/blob/master/README-hosts.txt), for every
plug-in and context: every XY or XYAbsolute param with a non-zero default sets `kOfxParamPropDefaultCoordinateSystem`
(Nuke defaults it to normalised), every int or double param (1D, 2D or 3D) has a range and a display range (Resolve
clamps it to 0..0 or -1..1 otherwise), the GenericReader and GenericWriter frame params range over INT_MIN..INT_MAX,
and a plug-in whose descriptor
sets `kOfxImageEffectInstancePropSequentialRender` also sets it on its instance (Resolve and Nuke ignore it on the
descriptor). The host honours normalised defaults (a never-set param with a normalised default is its default times
the project size, plus the project offset for a position), except where it rejects
`kOfxParamPropDefaultCoordinateSystem` (OFX 1.1, Resolve); in every host, the default transform center of SeNoise must
be the project centre, without setting its "center changed" flag. Each context is also described a second time in a
host that resets the display range when the range is set, as OFX 1.5.1 asks (`ofxParam.h`, `kOfxParamPropMin`:
"Setting this will also reset ::kOfxParamPropDisplayMin"; `gResetDisplayRangeOnSetRange` in `ofx_test_host.h`): every
param must keep its display range there, i.e. the plug-in sets the range before the display range.

`test-ofx14` runs it in five hosts, twice more with instanceChanged from setValue, once more in the full host with
overlays (and, on macOS and Linux, twice with an OpenGL context), and twice more in the OFX 1.4-only host:

* OFX 1.4 only;
* OFX 1.1 (`OFX14_LEVEL=11`): also without the properties of OFX 1.2 to 1.4 (e.g.
  `kOfxImageEffectPropSequentialRenderStatus`, `kOfxPropAPIVersion`), the Message suite V2 and RGB images;
* OFX 1.4 with the optional OpenGL render suite (`OFX14_GL=1`, which renders on the CPU), and a sequential render
  status of 0 (`OFX14_SEQSTATUS=0`);
* the same OpenGL render suite in a host named `DaVinciResolve` (`OFX14_HOSTNAME`), which never renders with it, and
  which rejects `kOfxParamPropDefaultCoordinateSystem`, as Resolve does: the OCIO plug-ins must disable their
  `enableGPU` param there, and SeNoise's default transform center must still be the project centre;
* the full host (`--full`), where an OverlayInteractV2 also requires an OverlayInteractV1;
* instanceChanged sent from inside the plug-ins' setValue (`OFX14_SETVALUE_CHANGED`,
  [#459](https://github.com/NatronGitHub/openfx-io/issues/459)): every `paramSetValue` and `paramSetValueAtTime` of a
  plug-in sends `kOfxActionInstanceChanged` with `kOfxChangePluginEdited` from inside the call, on the calling thread,
  nested in the action that set it, and each of these actions must succeed. `test-ofx14-full-setvalue` runs every
  plug-in in the full host with `OFX14_SETVALUE_CHANGED=1`: once the instance is created, as Natron does on its main
  thread (Natron delivers a change made on another thread later, on its main thread, and sends none while it loads a
  project). `test-ofx14-11-setvalue` runs SeNoise in the OFX 1.1 host with `OFX14_SETVALUE_CHANGED=2`: also during
  `kOfxActionCreateInstance`, which is beyond the spec (`kOfxActionInstanceChanged` requires that
  `kOfxActionCreateInstance` "has been called on the instance handle", `ofxCore.h`), but which SeNoise handles: its
  conversion of its default center to the project centre must not set its "center changed" flag. In every host, a new
  source (twice as large) must re-centre SeNoise's center, with the flag still clear;
* instanceChanged during `kOfxActionCreateInstance` for every plug-in (`test-ofx14-full-setvalue-create`, the full
  host with `OFX14_SETVALUE_CHANGED=2`, [#531](https://github.com/NatronGitHub/openfx-io/issues/531)): the readers and
  writers (GenericReader, GenericWriter) crashed, because the `GenericOCIO` constructor sets params and their
  `changedParam()` used it before it was assigned; they now create it last in their constructor and ignore the action
  until then. The OCIO plug-ins (OCIOColorSpace, OCIODisplay, OCIOLookTransform) now do the same
  ([#549](https://github.com/NatronGitHub/openfx-io/issues/549)). The run sets `OFX14_SETINT=ocioInputSpaceIndex=1`
  (`param=value,...`, set in the main instance of each plug-in that has the param; the run fails if none has it), a
  colorspace menu index that doesn't match the colorspace string (as when a project with a non-default colorspace is
  loaded: the menus are not saved), so `GenericOCIO` sets the menu during `kOfxActionCreateInstance`;
* no OCIO config (`test-ofx14-no-ocio`, the OFX 1.4-only host with `$OCIO` empty, the same as unset):
  no action of any plug-in may crash, and the run must reach its `Result:` line; the OCIO plug-ins and the colour
  conversions of the readers and writers fail their renders with an error there, as they should, so the run's failures
  and exit status are not checked. OCIOLookTransform's Append dereferenced the NULL config (it now does nothing then);
* the overlays ([#201](https://github.com/NatronGitHub/openfx-io/issues/201)): in every host, each entry of a
  plug-in's overlay interact (V1, and V2 in a host with the DrawSuite) is described, and on the instance it gets
  Draw (V2 without a draw context, and with one where the host has the DrawSuite; V1 with an OpenGL context, see
  below), pen down, motion and up at the project centre, key down, repeat and up, gain and lose focus, then
  DestroyInstance; each action must succeed, without an error message. The overlays that draw nothing by default are
  shown first (SeExpr's and SeExprSimple's Region of Definition set to Size, SeNoise's transform group
  open), and their params and those that the pens set are restored afterwards. `test-ofx14-full-overlays` runs the
  full host with overlays (`OFX14_OVERLAYS=1`) and the OFX 1.5 DrawSuite (`OFX14_DRAWSUITE=1`: a stub in
  `ofx_test_host.h` that draws nothing, checks that each call has the draw context of the draw in progress and valid
  values, and counts the calls). "If this is called via kOfxImageEffectPluginPropOverlayInteractV2, drawing MUST use
  DrawSuite. If this is called via kOfxImageEffectPluginPropOverlayInteractV1, drawing SHOULD use OpenGL"
  (`ofxInteract.h`, `kOfxInteractActionDraw`): a V2 draw must make DrawSuite calls with a draw context and none
  without, and a V1 draw none, even with a draw context (HostSupport passes one to every overlay). On macOS and
  Linux, `test-ofx14-overlays-glctx` (the OFX 1.4-only host) and `test-ofx14-full-overlays-glctx` also make an
  offscreen OpenGL context current during the overlay actions (`OFX14_GLCTX=1`), with canonical coordinates in pixels:
  a V1 draw must draw pixels, and a V2 draw none. The context uses a software renderer: on macOS, CGL's and a
  framebuffer object, as openfx's `DrawContextOpenGLTest.cpp`; on Linux
  ([#575](https://github.com/NatronGitHub/openfx-io/issues/575)), EGL on Mesa's llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`)
  with a pbuffer, on Mesa's surfaceless platform (no display server). The Linux tests are added only if CMake finds
  `OpenGL::EGL` (Ubuntu: `libegl-dev`, `libopengl-dev`, `libegl-mesa0` and `libgl1-mesa-dri`, as CI's Linux job installs); MS Windows has none.
  Without that context, a V1 draw must succeed and make no DrawSuite call. It draws nothing, since SupportExt's
  overlays check for a current OpenGL context before any OpenGL call
  ([NatronGitHub/openfx-supportext#325](https://github.com/NatronGitHub/openfx-supportext/issues/325); before,
  `PointsInteract::drawPoints()`, OIIOText's overlay, crashed in `glGetDoublev()`).
  The host's unset int param properties have the spec's defaults (`gDefaultUnsetProps`): an unset
  `kOfxParamPropEnabled` is 1, as are `kOfxParamPropEvaluateOnChange`, `kOfxParamPropCanUndo`,
  `kOfxParamPropPersistant`, `kOfxParamPropGroupOpen` and `kOfxParamPropStringFilePathExists` ("Default - 1",
  `ofxParam.h`), and `kOfxParamPropDigits` is 2; with 0, OIIOText's overlay saw its Position param disabled, and drew
  nothing (the double properties still read 0). An unset `kOfxParamPropAnimates` is 1 for the types that animate by
  default, and 0 for Group, Page and PushButton params, which cannot animate, and for Custom, String, Boolean, Choice
  and StrChoice params, which "do **not** animate by default" in a host that supports their animation (OFX 1.5.1
  `ofxParameter.rst`, "Animation"); the test checks these defaults before it loads the plug-ins;
* render scales 0.75 (not a power of two) and 0.5 (`OFX14_SCALE`: the render scale of the plug-ins that support
  multiple resolutions, except the writers, which render at scale 1 here, so that the readers read full-size files;
  `test-writer-render-scale` tests the writers at other scales): the readers
  read the writers' files at that scale, and every plug-in that supports multiple resolutions writes its whole render
  window (#194).

Local debugging knobs, which no ctest test or CI job sets (see `ofx_test_host.h` and `ofx14_host_test.cpp`):
`OFX14_NOSUITE` (suites to drop), `OFX14_COMPS` and `OFX14_DEPTHS` (the host's components and depths), `OFX14_NOTILES`,
`OFX14_NOMULTIRES`, `OFX14_NOOVERLAYS`, `OFX14_FORCESCALE` (`OFX14_SCALE` for every plug-in, including the writers and
the plug-ins without multiple resolutions), `OFX14_SKIPPARAMS`, `OFX14_NOCTX` (no
instance in every context), `OFX14_KEEPMSG2` (the Message suite V2 even with `OFX14_LEVEL` below 12), and
`--only <plug-in identifier>`. With `OFX14_FORCESCALE` and an `OFX14_SCALE` other than 1, the writers fail by design:
this host creates them in the General context, where they render at scale 1 only (#438; `test-writer-render-scale`
tests them in the Writer context at other scales). It sets `OCIO=test.ocio`; a build configured
with `-DSEEXPR_HOME=/opt/local` (the
[`seexpr211`](https://github.com/NatronGitHub/Natron/tree/RB-2.6/tools/MacPorts/graphics/seexpr211) port of Natron's
MacPorts tree) includes the SeExpr plug-ins.

`test-ofx14-scan` runs the OFX 1.4-only and the full hosts with `--scan`: before the tests, every plug-in gets
Load and Describe, then they all get Unload, as in the plug-in scan of a host that unloads the binary after it (the
default of openfx's HostSupport since [openfx #174](https://github.com/NatronGitHub/openfx/pull/174), whose hostDemo
keeps it loaded with `OFX_HOSTDEMO_KEEP_LOADED=1`). Each test then loads, describes and uses its plug-in again, in the
same process, as a host that keeps the binary loaded does (`OFX_HOSTDEMO_KEEP_LOADED=1`): the plug-ins' global state
must survive Unload and be initialised again by Load and Describe. After the scan, the Support library must have
forgotten the host description, and the plug-ins must not have stopped OpenEXR's global thread pool, which they did
not start. `test-ofx14-scan-asan` runs the same with
[AddressSanitizer](https://clang.llvm.org/docs/AddressSanitizer.html). The real unload of the binary (`dlclose`) is
tested by `io-hostdemo` (CMake, `IO_HOSTDEMO_TESTS`), whose hostDemo unloads it after its scan.

`test-ofx14-rowbytes` ([#456](https://github.com/NatronGitHub/openfx-io/issues/456)) runs the OFX 1.4-only and the
full hosts with `OFX14_ROWBYTES=1`, built with [AddressSanitizer](https://clang.llvm.org/docs/AddressSanitizer.html) and
[UBSan](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html)'s `pointer-overflow` and `enum` checks (stopping at the first
error; neither with MinGW). "Row bytes can be negative, which allows hosts with a native top down row order
to pass image into OFX without having to repack pixels" (`ofxImageEffect.h`, `kOfxImagePropRowBytes`), and they need
not be packed. The source is then a pattern that differs in every row and column, alpha included (in (0, 1]), and each plug-in renders four
times, with the images (source and output) in each row layout of `ofx_test_host.h` (`gRowLayout`): packed bottom-up
rows, rows padded with 3 components of `0xa5` bytes, top-down rows (a negative `kOfxImagePropRowBytes`,
`kOfxImagePropData` at the last row of the buffer) and padded top-down rows. Each render must give the same output
image as the packed one, byte for byte (a writer: the same file, except for the date and time of a TIFF `DateTime`
tag), and leave the padding untouched. The writers also render with the same input and output colour spaces and an
unpremultiplied input, so that GenericWriter may give the input image itself to the writer's `encode()`, which needs
packed bottom-up rows, and with an opaque input, whose alpha GenericWriter sets to 1 whatever the rows; the readers
render with the same file and output colour spaces and an unpremultiplied output, so that
GenericReader decodes straight into the output image. The colour checks of the other runs are skipped (the source is not a constant colour). The plug-ins
that link OpenImageIO (OIIOResize, OIIOText) are checked by their output: ASan does not see the accesses of OpenImageIO
itself.

`test-ofx14-choices` ([#299](https://github.com/NatronGitHub/openfx-io/issues/299)) runs the full host with
`OFX14_CHOICES=1`, with the sanitizers of `test-ofx14-rowbytes` (whose UBSan `enum` check catches an out-of-range
value loaded from an enum). A Choice param holds an int, and a project, a script or a host can give it any value: the
OFX spec doesn't ask the host to keep it in the range of the options (`ofxParam.h`, `kOfxParamTypeChoice`), and setting
WritePNG's Bit Depth to 2 from a script (it has 2 options, 0 and 1) crashed in `WritePNGPlugin::encode()`, which wrote
16-bit samples into a buffer of 8-bit ones. After each plug-in's render, each of its Choice params in turn gets -1, its
number of options and INT_MAX, then an InstanceChanged on it, GetClipPreferences, GetRegionOfDefinition, IsIdentity
and a sequence render of one frame. No action may crash, and each one succeeds or fails with `kOfxStatFailed` and an
error message. The plug-ins check the Choice params that select what is rendered or written, read as the render reads
them, at the start of the render (and of a writer's beginSequenceRender, the params that its beginEncode() reads), or
where the render reads them, and fail with an error such as WritePNG's "Depth: the value 2 is not one of its options
(0 to 1)." rather than render or write another option (`checkChoiceValue()` in `IOSupport/IOUtility.h`); the other
actions use a default option (`ofxsChoiceToEnum()`). The render of every visible Choice param must fail so, except
those of `kChoiceMayRender`, each listed with its reason (they select nothing that is rendered: the Frame Range, the
colorspace menus that mirror their string params, ReadOIIO's raw params, fixed menus that apply only to raw files...).
The hidden params are not used (e.g. WriteFFmpeg's DNxHD Codec Profile with the default codec), and may render.
RunScript is also run with one argument, whose Type must then fail the render, and its Number of Parameters (an int
param) set to 11 and -1 must fail it too; SeNoise is also run with the Voronoi Noise Type, whose Voronoi Type must fail
the render whatever its visibility (the render checks it where it reads it). `test.ocio` has an identity look, so that
OCIOLookTransform's Look menu is checked. Then the params are restored, and the render must succeed again.

### 1g. `test-exr` — ReadEXR (#123)

`exr_read_test.cpp` writes EXR files with OpenEXR in a scratch directory (`.exr_read`),
and reads them with ReadEXR (linked with `GenericReader.cpp` and its dependencies) in
the in-process host of `ofx_test_host.h`, in the Reader context:

* **describe** (both runs): render thread safety FullySafe, version 1.3 (1.0 projects load as is,
  #386; 1.2: #641; 1.3: sequences whose files do not exist yet).
* **pixels**: FLOAT and HALF files, with ZIP, PIZ or no compression, and the data and
  display windows of `hostdemo/run.sh` (offset, crop, overscan): the RoD, and every
  pixel and channel of the image, must be exact (the display window moved to (0,0), y
  flipped, the 1-pixel border black); the channels that are not in the file are 0; UINT
  channels are normalized by 2^32-1, as in ReadOIIO; channels whose names are empty once the digits and dots are
  removed (`1`, `2.3`, `.`, `..`), or not ASCII, are ignored (ReadEXR read out of bounds on them, #293); R, G, B
  and A named `diffuse.R`, `right.R`, `1R` or `R.1` (also UINT, and `diffuse.Y/RY/BY`) are read from those
  channels, not as zeros (#358); the channels come from one group: plain R, G, B and A win over the others
  (`Beauty.R`, `1G`, `B.1`), a plain RGB image stays opaque next to `matte.A`, and `diffuse.RGBA` is not mixed with
  `albedo.G` (and wins over `specular.RGBA`, which sorts after it).
* **luminance/chroma** (#641): files of Y, RY and BY (RY and BY subsampled 2x2, FLOAT, also `diffuse.Y/RY/BY`, with
  the data and display windows apart), and a file with alpha written by OpenEXR's `RgbaOutputFile` (`WRITE_YCA`) from
  a smooth RGBA image, are converted to RGB: every pixel is exactly what OpenEXR's `RgbaInputFile` reads (the reference:
  OpenImageIO's reader on OpenEXR's C++ API reads them so too), also in a narrow render window, and the `WRITE_YCA` file
  is within 1/64 of its image. A file of Y alone (and `diffuse.Y`, and a tiled file of Y: OpenEXR refuses subsampled
  channels in tiled files, checked too) is grey, R = G = B = Y. In the `--multiplanar` run, the converted chroma is
  not a layer: the file has the color plane only; a layer `diffuse.Y/RY/BY` (with or without `diffuse.A`) next to R,
  G, B, A is an RGB (RGBA) plane, exactly `RgbaInputFile`'s RGB(A) of that layer, and the color plane stays R, G, B,
  A; a layer with other channels too (`diffuse.Y/RY/BY/A/Z`) is not converted: its plane is Y, A and Z as they are
  in the file; in a multi-view file (`left`, `right`) of Y, RY, BY and `right.Y/RY/BY`, each view's color plane is
  `RgbaInputFile`'s RGBA of that view. Y, RY and BY that are not subsampled are not luminance/chroma for
  `RgbaInputFile`: they are read as R, G, B, and are layers (below).
* **ReadOIIO, deep files** (#641, both runs): deep OpenEXR files (scanline, and tiled 16x16; RGBA half and Z float;
  0, 1 or 2 samples per pixel, stored front to back or back to front) are read flattened, as the reference host's
  Read reads them: red 0.5 with alpha 0.5 at Z 2 over blue b with alpha 1 at Z 5 is (0.5, 0, b/2, 1) (the reference
  host gives (0.5, 0, 0.5, 1) for b = 1), one sample is itself, none is black; the RoD is the data window and its
  black border, and a narrow render window has the same pixels. A line of deep cases (an empty pixel, one opaque
  sample, red over blue, three greys, samples stored out of order, a NaN Z, and a pixel of 200001 samples whose front
  one is stored last) has the expected RGBA, and in the `--multiplanar` run the expected Z (plane `depth.Z`: the
  blend of the depths of the samples that show, 0 without samples, NaN for the NaN Z behind a sample that does not
  cover the pixel); the Z of the files above is 2, 3.5 or 0. A deep file without alpha fails when it is rendered,
  with an error that says so. In the `--multiplanar` run, a multi-part file of a flat part and a deep part has both:
  the flat part is the color plane, and the deep part's RGBA and Z (planes `deep` and `deep.2`) are the flattened
  cases; with a deep part without alpha, only that part's plane fails, and the flat part is read. (Every part of
  these files has the `version` attribute, which OpenEXR 3.1's core reader requires of every part of a file with deep
  data.) A file that OpenImageIO can't open (an OpenEXR header cut short) fails in the region of definition, with
  OpenImageIO's error.
* **a layer of 9 channels** (`--multiplanar`): `depth.R/G/B/A/Z/Zback/u/v/w` is three planes in ReadEXR and ReadOIIO,
  `depth` (R, G, B, A), `depth.2` (Z, Zback, u, v) and `depth.3` (w), since a plane has 4 channels at most, and each
  reads its channels (ReadOIIO rendered the 9-channel plane as nothing, without an error).
* **render windows** (#156): narrower than the data window (decode()'s buffer, in blocks of
  256 lines): exact inside, nothing written outside.
* **render scales 0.75 and 1/2** (#194): every pixel of an RGB file's render is the area-weighted mean of the pixels
  of its render at scale 1 that it covers (GenericReader used to write a crop of the image at 0.75); the same for an
  RGBA file whose data window is smaller than its display window (#160: a debug build of ReadEXR 1.0 asserted on the
  full-resolution render window that GenericReader passes at scale 1/2).
* **a rewritten file**: with larger and smaller windows, the next RoD and image are the new
  file's (the next render updates the header cache; so does the purge caches action); and
  with the RoD the host got before the rewrite, at scale 1 (straight into the output image,
  and through GenericReader's buffer) and 1/2: the whole render window is written, black
  out of the new frame bounds.
* **a reverted file**: rewritten with a smaller data window and rendered (the header cache
  then has the new header), then reverted to the first header, whose RoD the host still has:
  the render is the first image, not cropped to the cached data window (#163).
* **a truncated file**: the render must fail, with an error message.
* **concurrent renders**: 6 instances render 2 files (3 instances per file) 8 times each
  from 6 threads at once: each render must give the same image as a single-threaded one.
* **OpenEXR's thread pool** (`IOSupport/ExrThreads.h`, #250, #132): it is counted by the instances of its users
  (ReadEXR, WriteEXR, and the OIIO plug-ins through their `OIIOThreadsUser`). With the pool at 0 threads, as in a
  process where no OIIO instance ever existed, a ReadEXR instance starts it with `hardware_concurrency()` threads; the
  destruction of the last user stops it on MS Windows and leaves it elsewhere; a new instance starts it again; an OIIO
  instance created and destroyed while a ReadEXR instance exists (as Natron's Read node does with a temporary ReadOIIO)
  leaves it running (it is linked with `OIIOGlobal.cpp` for this).
* **a multi-view file in a host without planes**: the color plane of view 0 is the default view's R, G, B, A (#386).
* **layers and views** (#386), in a second run (`exr_read_test --multiplanar`: `test-exr-multiplanar`, and
  `test-exr-multiplanar-tsan` and `test-exr-multiplanar-ubsan` with `IO_TESTS_SANITIZERS`), in a Natron-like host
  (multiple planes, dynamic choices, the host's views by name):
  * ReadEXR is multi-planar, and the planes of its getClipComponents, for the views 0 and 1, are those of ReadOIIO
    (linked in) for the same files: `diffuse.RGBA`, `specular.RGB` and `depth.Z`; plain R, G, B, A with `specular.RGB`
    and `Z`; Y, RY, BY (not subsampled); `P.X`, `P.Xa.R`, `P.Y`, `P.Z` (layer P's channels are not contiguous in the file); multi-view
    files (views `left` and `right`, OpenEXR's `depth.right.Z` and Nuke's `right.depth.Z`, a layer in the left view
    only, and a right view without alpha); and `right.RGBA` in a file without views.
  * Each plane of each view reads the file's channels: alpha 1 for a plane without one, in 4 components (a layer, or
    the color plane, e.g. the right view without `right.A`); black for a layer that the view doesn't have. The views
    are matched by name (the host's view 0 may be `right`), and the color plane is the view's plain R, G, B, A, else
    one layer (#384).
  * The parts `rgba.left`, `depth.left`, `rgba.right` and `depth.right` of a multi-part file: ReadOIIO's plane `depth`
    reads the part of the view that is rendered.
  * getClipComponents and renders run on other threads while the main thread switches files: the planes are those of
    one of the files, and the renders that succeed are right. Data races are caught only under ThreadSanitizer
    (`test-exr-tsan`).
* **ReadEXR renders while OIIO instances come and go**: 4 instances render 20 times each from 4 threads while another
  thread creates and destroys 400 `OIIOThreadsUser`, under a 300 s watchdog: stopping OpenEXR's pool while a render
  adds tasks could leave a task that no thread runs, and the render waiting forever.

`test-exr-tsan` builds and runs it with ThreadSanitizer (`-fsanitize=thread`,
with the suppressions of `IO_TESTS_TSAN_SUPPRESSIONS`). With an OpenEXR that is not instrumented (Ubuntu's or MacPorts'
packages), the race on a shared `Imf::InputFile` is found by the image comparison, not by ThreadSanitizer; CI's
weekly `linux-tsan` job runs it against an OpenEXR built with TSan.
`test-exr-tsan-debug` builds and runs this test and `test-reader-hooks` (which renders
from two threads) with `-fsanitize=thread -DDEBUG`, also with `halt_on_error=1` and the same
suppressions (and `abort_on_error=0`: a race exits with an error, without a crash report). `DEBUG` enables the OFX Support library's property validation and logging,
which run while other threads render: this catches races in the Support library itself, such as
those on `PropertySet::_gPropLogging` and `PropertyDescription::_exists` fixed by openfx #144.
`bench-exr` (`cmake --build build --target bench-exr`, an optimized build of the test) times 5 renders of 2048x1556 RGBA half files with ZIP,
PIZ and DWAA compression (`EXR_THREADS=n` sets OpenEXR's global thread count).
It sets `OCIO=test.ocio`.

### 1h. `test-reader-window` — render windows and scales of ReadOIIO, ReadPFM and ReadPNG (#160, #163, #194, #232, #234, #242, #466, #563, #566, #73)

`reader_window_test.cpp` writes files in a scratch directory (`.reader_window`): float TIFF (grey, RGB, RGBA), scanline
and tiled EXR with a data window smaller than the display window, and an EXR whose data window has a negative origin
and extends past the display window, with OpenImageIO, for ReadOIIO; an RGB and a grey PFM for ReadPFM; 8-bit RGB and RGBA, 16-bit
grey and RGBA, and interlaced (Adam7) 8-bit RGB and 16-bit RGBA PNG, with libpng, for ReadPNG (only if `pkg-config`
finds libpng). It is built with [AddressSanitizer](https://clang.llvm.org/docs/AddressSanitizer.html) and
[UBSan](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html)'s `signed-integer-overflow` check, which stops at
the first error (neither on MS Windows), and the output image is between two guard pages (`mprotect()`, `VirtualProtect()` on MS Windows), flush
against one of them. Each file is read with two `filePremult` values, for both paths of `GenericReader::render()` at
scale 1: `decode()` into the output image (Opaque RGB files, PreMultiplied RGBA files), and into GenericReader's
buffer, which it then premultiplies (UnPreMultiplied files):

* **render scale 1/2**: GenericReader decodes a full-resolution window into its buffer: decode() gets a render scale
  of 1 (ReadPFM asserts it, #160; ReadOIIO gets the scale of the MIP level that it reads, #73).
* **alpha 1 for files without alpha** (#234, `testRGBAlpha()`): an RGB and a grey PFM, TIFF, and an RGB PNG, read as RGBA with each
  `filePremult` (Opaque, PreMultiplied, UnPreMultiplied), without and with an OCIO conversion (from `x2` to `x1` of
  `swap.ocio`, next to `$OCIO`, which multiplies the colours by 2, so that GenericReader unpremultiplies, converts and
  premultiplies a PreMultiplied file): the colours are the file's (times 2 with OCIO), and alpha is 1. ReadPFM used
  to write alpha = 0, so with UnPreMultiplied, or PreMultiplied and OCIO, its colours were 0.
* **multi-resolution files**: tiled MIP-mapped files written with OpenImageIO (EXR "Plain Texture" levels; TIFF MIP
  levels, or reduced-image subimages, as maketx writes them; the log says which), every level with its own pixels
  (level 0's plus 10 times the level), rendered whole at scales 1, 1/2, 1/4 and 1/8: 64x48 RGB EXR and TIFF files, a
  64x48 RGBA EXR read UnPreMultiplied (premultiplied after the level), an EXR whose 60x40 data window is in a 64x48
  display window (without and with the black border of Edge Pixels Auto), an EXR whose 48x40 data window starts at
  (8, 8) in a 64x64 display window, one whose 60x48 data window starts at x = 2, a 61x44 EXR (odd width), with levels
  rounded down and with levels rounded up (ROUND_UP; the test first checks that OpenImageIO reads back the rounding
  mode and a 31x22 level 1), and a 64x46 one, an EXR with a PixelAspectRatio of 2
  ([#566](https://github.com/NatronGitHub/openfx-io/issues/566)), and a pyramid TIFF
  ([#563](https://github.com/NatronGitHub/openfx-io/issues/563)) whose reduced images are plain subimages (no texture
  format, so OpenImageIO doesn't report them as MIP levels, as in the pyramid TIFFs of ImageMagick or libvips; the test
  first checks that OpenImageIO reads back the subimages written). At scale 1/2^L the pixels are those of the file's
  MIP level L, or of the largest level below it whose pixels are exactly the 2^L boxes that GenericReader halves into
  one (no rounded size, the data window's left and top edges on multiples of 2^L, no black border), halved by
  GenericReader down to the scale (#73): levels 1 to 3 of the 64x48 files, levels 1 and 2 of the 60x40 data window
  without border, levels 1 to 3 of the data window at (8, 8), level 1 of the 64x46 file and of the data window at
  x = 2, and level 0 of the odd width (also rounded up: the tools that write stored levels stretch a rounded level over
  the image, OpenEXR's exrmaketiled too), the black border and the pyramid TIFF. The
  RoD is the full-resolution one at every scale, and the PAR the file's. The TIFF files are also rendered at scale 1/2 in narrow
  windows (a box across tiles, the bottom rows, the last column): only the window is written.
* **reduced resolutions** ([#73](https://github.com/NatronGitHub/openfx-io/issues/73)): 8-bit RGB JPEG, JPEG 2000 and
  HTJ2K files of a smooth image (64x48, JPEG 2000 files of 60x44, 61x44 and 64x45, a 61x44 HTJ2K file and a 61x48 JPEG
  file), written with OpenImageIO; an
  uncompressed 64x48 DDS file with 4 levels, each the rounded 2x2 box mean of the one above (OpenImageIO has no DDS
  writer, the test writes it); and, with LibRaw, a 64x48 16-bit CFA DNG of a smooth gradient (`dng_writer.h`, also
  used by `test-raw-unload`), without and with Auto Bright, and a 63x48 one. They are rendered at scales 1 to 1/8 with an identity OCIO
  conversion. ReadOIIO opens files with the `oiio:ReducedResolutions` hint, with which an OpenImageIO with Natron's
  patches decodes the reduced resolutions of JPEG, JPEG 2000 and RAW files as MIP levels; others ignore it. At scale
  1/2^L the pixels are those of the level m that OpenImageIO gives with the hint and ReadOIIO's open config (the largest
  m <= L whose size is level 0's divided by 2^m, rounded up for the decoded levels, exactly for DDS's stored ones and
  for RAW's (for an odd size, LibRaw drops a Bayer image's last column or row, or rounds the half size up with cut
  2x2 blocks, which a flip moves to the left or top edge), and
  whose top edge, y = height in OFX's coordinates, is on the 2^m grid: levels 1 to 3 of the 64x48 files and of the
  61x48 JPEG, levels 1 and 2 of the 60x44 and 61x44 ones, none of the 64x45 one and of the 63x48 DNG), halved L - m times; the last pixel of
  a rounded-up row or column covers the rest of the image; with an OpenImageIO without the patch, m = 0 except for the DDS file,
  and the log has a `NOTE:` line for each file (`READER_WINDOW_REQUIRE_REDUCED=1` makes it a failure, as in the
  linux-natron job, whose SDK has the patches). The 63x48 DNG is the exception: Natron's patches give it no level (its
  half-size image doesn't halve exactly), older ones give level 1, which ReadOIIO doesn't use, and
  `READER_WINDOW_REQUIRE_REDUCED=1` fails if OpenImageIO gives it a level. The samples of a JPEG 2000 level are on the full-resolution pixels 2^m
  k, the top-left pixel of each box ([#647](https://github.com/NatronGitHub/openfx-io/issues/647)): the expected level
  is interpolated bilinearly at the middle of each box (its sample is (1 - 2^-m) / 2 level pixels left and up of it; the
  nearest sample at the edges), as ReadOIIO does. RAW's half-size level is read too; with a stock LibRaw, its R and B
  are half a full-resolution pixel off before the camera-to-sRGB matrix mixes them, which the tolerance allows for
  (that shift times the gradient, times 3.2 for the matrix). A level differs from level 0 halved
  but stays close to it: within 2/255 (1.3/255 measured for JPEG 2000 level 3, whose samples, not interpolated, would be
  10.5/255 off), and on the edge pixels of the output within 2/255 plus the shift of the samples ((2^m - 1) / 2 pixels)
  times the image's gradient; level 0 halved is the same. The mean brightness at scale 1/2 is that of scale 1 (within
  2/255 plus 0.1 %), also with Auto Bright, which LibRaw computes on the image it processes. At scale 1, the file read
  without the hint. A render at a scale below 1 calls ImageInput::open() on the file as many times as at scale 1
  (ReadOIIO, built with `READ_OIIO_COUNT_OPENS` for this test, counts those calls; OpenImageIO's JPEG and RAW readers
  may reopen the file themselves to seek a level), except the first render of a DNG at its level, which opens it once
  more for its CFA, once per file. A format that this OpenImageIO can't write (e.g. HTJ2K without OpenJPH) is
  skipped with a `SKIP:` line, as the DNG without LibRaw.
* **RAW fringes at scale 1/2** (`test-reader-window-raw-fringes`, a run of its own, `READER_WINDOW_RAW_FRINGES=1`, only
  with LibRaw, with `OMP_NUM_THREADS=1`, since a stock LibRaw built with OpenMP races on the X-Trans half size;
  [#647](https://github.com/NatronGitHub/openfx-io/issues/647),
  [#704](https://github.com/NatronGitHub/openfx-io/issues/704)): CFA DNGs of a neutral edge, 5 degrees from the
  vertical, so that it crosses the CFA cells at every phase, blurred as by a lens (a Gaussian of 1 sensor pixel): a
  128x128 Bayer one, and a 512x512 X-Trans one (the X-Pro1's 6x6 CFA and a Make of FUJIFILM, for which OpenImageIO
  reports an X-Trans `raw:FilterPattern`; LibRaw demosaics X-Trans files of at least 512x512 only). The
  `raw:FilterPattern` that OpenImageIO reports must be the file's (`RGGB`, or the 6 rows of the X-Trans CFA), with
  OpenImageIO 3.1 or later (older ones report other strings, and make no RAW level: a `NOTE:` line gives it). Each
  channel is normalised from 0 on the dark flat to 1 on the bright flat; the fringe is the largest difference between
  the channels near the edge, relative to the edge contrast, and the edge position of R and B is measured from that of
  G. LibRaw's half-size image (`raw:half_size`) is either a stock LibRaw's, whose colours are off the middle of the 2x2
  blocks (Bayer: R and B at least 0.25 pixel apart, 1.21 measured, fringes 1.02; X-Trans: fringes of at least 1, 1.88
  measured), or one with the half-size centring patch of Natron's SDKs (R and B within 0.2 pixel of G, 0.102 and 0.046
  measured; fringes of at most 0.3 for Bayer, 0.23 measured, and 0.5 for X-Trans, 0.34 measured); the log says which
  with a `NOTE:` line, anything between fails, and a stock LibRaw fails with `READER_WINDOW_REQUIRE_CENTRED=1` (the
  linux-natron job, whose SDK has the patch). With the `oiio:ReducedResolutions` hint, level 1 must be that image, and
  ReadOIIO at scale 1/2 must be level 1 (a `NOTE:` line with an OpenImageIO without Natron's patches, a failure with
  `READER_WINDOW_REQUIRE_REDUCED=1` as in the linux-natron job: then ReadOIIO reads level 0 and halves it, which must
  have fringes of at most 0.1 and R and B within 0.05 pixel of G; Bayer 0.016 and 0.009, X-Trans 0.002 and 0.001
  measured, which the log gives in every case). A LinearRaw DNG (RGB, no CFA), whose half-size image OpenImageIO 3.2.3
  garbles ([#703](https://github.com/NatronGitHub/openfx-io/issues/703)), must be read at scale 1/2 as level 0 halved.
* **the file's pixels** at scale 1, including alpha: the file's alpha for RGBA files, 1 for Opaque RGB files (also in
  the black border that ReadOIIO adds around a data window, which is in the RoD), 0 out of the data window otherwise.
* **an Alpha output** that the host chooses in the generator context, whatever Output Components asks (#694): the same
  alpha in every reader. With Output Components from the file, an RGB or grey file is Opaque (alpha 1, as declared);
  with Output Components RGBA, the alpha of an RGBA TIFF and PNG, the grey of a grey TIFF and PFM, and 1 for an RGB
  TIFF, PFM and PNG (ReadPFM gave the red channel, and GenericReader's conversion, used by ReadPNG and ReadFFmpeg, gave
  0). ReadPNG lists no Alpha output: its case checks that conversion. Also Output Components Alpha set by the user on
  an RGB PFM, in the reader context: declared PreMultiplied, alpha 1.
* **the Output Components guessed** when the file is set: RGB for a grey file in ReadPFM, ReadOIIO (TIFF) and ReadPNG,
  as grey is luminance ([#740](https://github.com/NatronGitHub/openfx-io/issues/740): ReadPFM guessed Alpha).
* **narrow render windows**: a few columns, a few rows, a box, a pixel, the edges, at scale 1 and 1/2, in an output
  image of the RoD (and, for ReadOIIO, which supports tiles, of the window): only the window is written, with the
  pixels of the render of the whole RoD (#163). ReadPNG reads a non-interlaced file only down to the last row of the
  window: these pixels are bit-identical to those of the whole image.
* **windows partly or entirely out of the RoD** (across an edge or a corner, longer than the RoD, the RoD with a
  border, beside it), in an image that covers the RoD and the window (and, for ReadOIIO, of the window only): the
  part in the RoD is the render of the whole RoD, the rest transparent black (#232).
* **PNG offsets near the limits of an int** (oFFs: x1 = -2^31 + 4 and y1 = 2^24, and x2, y2 just below `INT_MAX`), at
  scales 1/2 and 1/4: the RoD and the pixels are those of the same file without an offset, translated. GenericReader
  computed the windows at the render scale and the pixel offsets in `int`, which overflowed (#371).
* **tiled data windows that end near `INT_MAX`** (37x9 RGB at x = y = `INT_MAX - 128`, rendered Opaque at scale 1,
  the narrow windows and the RoD), in a synthetic tiled format that the test registers with
  `OIIO::declare_imageio_format()` (`*.rw466tile`: the origin and the tile size), as no real format carries such an
  origin on every OpenImageIO (OpenEXR rejects data windows beyond `INT_MAX / 2`, the TIFF reader drops origins of
  2^30 or more from 3.1.18). With tiles of 128 (the last tile ends at `INT_MAX`), the pixels are those of the same
  image at x = y = 128; with tiles of 129, the last tile ends past `INT_MAX`, and every render fails with an error
  message and writes nothing. ReadOIIO rounded the window to the tiles in `int`, which overflowed (#466), and
  OpenImageIO's `read_tiles()` steps from tile to tile in `int` too before 3.1.19 and 3.2.2
  ([OpenImageIO#5494](https://github.com/AcademySoftwareFoundation/OpenImageIO/pull/5494)).
* **render scales that are not a power of two** (0.75, 1/3), **not the same in x and y** (0.5 x 0.75, 1 x 0.5), **or
  above 1** (2), for an RGB TIFF, an RGBA EXR with a data window, an RGB tiled EXR, an RGB PFM and an RGBA PNG: each
  pixel of the render of the whole RoD is the mean of the file's pixels that it covers, weighted by the covered area
  (`areaMean()`, from the file's values), and the windows are checked as above. The files are read Opaque or
  PreMultiplied (GenericReader resamples into the output image), and the RGBA ones also UnPreMultiplied (GenericReader
  resamples, then premultiplies: the mean colour times the mean alpha). The tolerance is 1e-6 relative: the reader
  computes in float. GenericReader used the nearest power of two (#194). Scale 1/2 checks that reference on the
  power-of-two path. The PNG offsets near the limits of an int are also rendered at scale 0.75.
* **a rewritten file**: smaller or larger, rendered with the RoD the host got before: only the window is written; for
  an Opaque RGB file (also a tiled EXR with a smaller data window, and an interlaced PNG), alpha is 1 in the new image
  and the rest of the window is transparent black.
* **concurrent renders** of narrow windows by 4 instances while another thread replaces the file by smaller and
  larger ones: only the windows are written, and alpha is 1 in the image, 0 in the black (the green of these files is
  never 0). For ReadOIIO, also while the TIFF file is overwritten in place (truncated, then written): renders may fail
  ("File changed while it was read"), but must not write out of their windows or out of ReadOIIO's buffers (#242).
  A render that a write overlapped may have read the header of one file and pixels of the other (which can decode
  without an error), so its alpha is only checked if no write overlapped it. At least one replacement must succeed;
  on MS Windows, where an open file may not be replaced or written, the test prints SKIPPED if none did. `READER_WINDOW_ONLY=in-place` runs only the in-place test.

* **a 2-part EXR** (`READER_WINDOW_MULTIPLANE=1`, a second run in a Natron-like host: dynamic choices and the plane
  suite): part 1, smaller than part 0, read into the color plane as Opaque: alpha is 1 in the whole RoD (the union of
  the parts), also out of part 1.

`READER_WINDOW_ONLY=text` runs only the tests whose title contains `text`. `READER_WINDOW_DUMP=dir` writes the render
of the whole RoD of each test to `dir` (raw RGBA float), to compare two builds bit by bit. `test-render` also renders
narrow windows of ReadFFmpeg, at scale 1 and 1/2. It sets `OCIO=test.ocio`.

### 1i. `test-sequence-parsing` — SequenceParsing, the file sequence parser (#357)

`sequence_parsing_test` is SequenceParsing's own test (`IOSupport/SequenceParsing/tests/SequenceParsingTest.cpp`):
`####`, `%0Nd`, `%d`, `%v` and `%V` patterns, file name generation, sequence detection (`FileNameContent`,
`SequenceFromFiles`), UTF-8 file names, negative frames, int limits and overflow, paddings, and numbers in extensions;
its directory listing and size estimation of real files (in a `mkdtemp()` directory in `/tmp`) are not run on MS Windows.
`sequence_parsing_utf8_test.cpp` (`test-sequence-parsing-utf8`) adds the UTF-8 cases it doesn't cover: 3-byte
characters ("日本") in `####` and `%04d` patterns, a frame number right after a non-ASCII byte, `%v` of "日本" (the whole
first character) and of an empty view name (nothing, not a NUL byte), and `%V`. Both link only `SequenceParsing.cpp`,
and are built with UBSan (`-fsanitize=undefined -fno-sanitize-recover=all`), except on MS Windows (MinGW has no UBSan
runtime), for SequenceParsing's own arithmetic (INT_MIN, negation, `stringToInt`). UBSan can't detect #357 (non-ASCII
bytes, negative `char`s, passed to the `<cctype>` functions): those preconditions are not core-language undefined
behaviour, and the glibc and UCRT tables accept -128..255; the tests check the results instead.

### 1j. `test-png-corrupt` — ReadPNG and WritePNG on libpng errors (#235, #276, #297)

libpng reports an error by `longjmp()`ing to `png_jmpbuf(png)`, which must be set with `setjmp()` in the function that
makes the libpng call ([libpng-manual.txt](https://github.com/pnggroup/libpng/blob/libpng16/libpng-manual.txt),
"Setup"). `png_corrupt_test.cpp` (with AddressSanitizer) writes two valid 8-bit RGB PNG files with libpng (one IDAT
chunk, and IDAT chunks of 256 bytes) in `.png_corrupt`, and reads them with ReadPNG. It then makes corrupt files from
them: an invalid IHDR with a valid CRC (zero width, bit depth 7), a bad IHDR CRC, files truncated in the middle of IHDR
and just after it, garbage after the signature, a bad CRC in the only IDAT chunk and in the first of several, IDAT data
truncated, corrupt zlib data (with a valid CRC), a bad signature and an empty file. For each one, it creates a ReadPNG
instance, asks for the Image Info, the RoD and renders it: the RoD (corrupt header) or the render (corrupt image data)
must fail with a persistent error message that has libpng's message (`libpng error: ...`), and a failed render with
`kOfxStatFailed`, the code that the OFX spec lists for render (it was `kOfxStatErrFormat`,
[#494](https://github.com/NatronGitHub/openfx-io/issues/494)). It also renders an image
wider than libpng's limit (1000001 pixels) with WritePNG, which must fail with libpng's message. ReadPNG must reject an
image offset (oFFs chunk) for which `x1 + width` or `y1 + height` is `INT_MAX` (which is `kOfxFlagInfiniteMax`) or more
(#297): the test is also built with UBSan's `-fsanitize=signed-integer-overflow -fno-sanitize-recover`, which aborts on
a signed overflow. The Image Info of a tEXt and a zTXt chunk must label each with its own compression (#297). An
interlaced 16-bit RGBA image of 1000000x1000000 pixels (libpng's limit), which ReadPNG reads whole in an 8 TB buffer,
must fail with `kOfxStatErrMemory` and a message (#276): the test's `__asan_default_options()` sets
`allocator_may_return_null=1`, so that AddressSanitizer's allocator returns NULL (it can't allocate more than 1 TB),
whatever the memory of the machine; MS Windows, where the test has no AddressSanitizer, doesn't overcommit, so
`malloc()` returns NULL too (skipped on other systems without AddressSanitizer). It then reads all the corrupt files 8
more times, and checks that the memory allocated (`__sanitizer_get_current_allocated_bytes()`) and the lowest free file
descriptor are the same as before (without AddressSanitizer, e.g. on MS Windows, only the file descriptors are checked).
It sets `OCIO=test.ocio`.

### 1k. `io-reader-window` and `test-reader-window-host` — the readers in a host built on HostSupport (#232)

`hostdemo/reader_window.cpp` (adapted from openfx-arena's `tests/readerwindow/reader_window.cpp`) is a host built on
openfx's HostSupport and hostDemo's host classes (`openfx/HostSupport/examples`; hostDemo itself renders the whole
RoD of a plug-in without tiles, whatever its `--window`). The build makes it (with expat, from `pkg-config`), and
`test-reader-window-host` also a bundle of ReadOIIO, ReadPFM, ReadPNG and ReadFFmpeg (`.reader_window_host/plugins`); then
`hostdemo/reader_window.sh` writes files with `oiiotool` (8-bit RGB and 16-bit RGBA PNG, float RGB and RGBA TIFF, an
EXR with a data window, a tiled EXR), `reader_window --write-pfm` (an RGB PFM: OpenImageIO's oiiotool writes PFM
only from 2.5.12, pnmoutput.cpp:71 in v2.5.12.0) and `ffmpeg` (a ProRes MOV); a file that can't be written is
skipped, with the reason (with `IO_HOSTDEMO_STRICT=1`, as in CI, it fails the test, as does a missing bundle or
oiiotool, or no passed run). It renders each reader with both `filePremult` paths, at scale 1 and 1/2. A reference
render of the whole RoD, then windows in the image (the middle, edges, a row, a column, a pixel) and partly or
entirely out of the RoD, each in a new image of the RoD and the window (and, for a reader that supports tiles, of
the window only), filled with hostDemo's NaN sentinel: the window must have the reference's bits in the RoD and
transparent black out of it, and nothing outside the window may be written. The OFX spec allows such windows: "A
host can ask an effect to render an arbitrary window of pixels, generally these should be clipped to an effect's
region of definition, however, depending on the host, they may not be. [...] If an effect is asked to render outside
of its region of definition, it should fill those pixels in with black transparent pixels"
([ofxRendering.rst](https://github.com/AcademySoftwareFoundation/openfx/blob/main/Documentation/sources/Reference/ofxRendering.rst)).
It is skipped without `oiiotool`, and ReadFFmpeg without `ffmpeg`. With `-DIO_HOSTDEMO_TESTS=ON` (as in CI), ctest
runs it as `io-reader-window`, on the readers of the installed `IO.ofx` bundle; a build that has HostSupport without
it (`OFX_BUILD_HOSTSUPPORT`) runs it as `test-reader-window-host`, on the bundle of its own, built with `-O0` and
assertions (#499: not both. They run the same script, host source and readers. CI no longer runs `reader_window.sh` against
readers built with `-O0` and assertions on: `io-reader-window` runs the Release build that is shipped, and `test-reader-window` keeps the assertions-on renders of the same kinds of windows, in its
own host, for ReadOIIO, ReadPFM and ReadPNG). The 2-part EXR run of `test-reader-window` is `test-reader-window-multiplane`.

### 1l. `test-seexpr` — SeExpr, SeNoise and SeGrain

`seexpr_test.cpp` links `SeExpr.cpp`, `SeNoise.cpp` and `SeGrain.cpp` with SeExpr 2.11 (the SeExpr 1 API, found in
`SEEXPR_HOME`, as for the plug-ins; the test is skipped if it is not there; ctest runs it as `test-seexpr`
with the SeExpr of the CMake build), in the Filter context:

* **frames needed**: the frames that `cpixel()` fetches, at frame 10, are found by an analysis of the parse tree
  (no NaN, no sampling): the values of the local variables (and of `frame` once assigned) are followed through the
  assignments and if blocks, computed from `frame` and constants only, and every call is analyzed, whether or not it
  would be evaluated (`x > 1e6 ? cpixel(1, frame + 3, x, y) : ...` gives 13). Known: `frame - 2`,
  `f = frame - 2; ... f` (8), `o = 3`, `frame -= 2`, `y = 2; ... frame - y`, both branches of `x > 0 ? frame :
  frame + 1` or of an if, `(1 || x) * 5`, `(x > 0 || frame > 0)`, `printf()` (0), `pick(frame, 0, 3)` (the builtins
  that convert an argument to int, with valid arguments). Anything that depends on another variable gives the input
  frame range (-5..5) and frame 10: `x`, `round(clamp(u, 0, 1) * 10)` (slit-scan), `Cs[0] - Cs[1]`, `x = x + frame`,
  a pixel value; and the builtins with invalid arguments (`pick(1, 0, 1e9)`, whose alloca overflowed the stack). The
  564 cases of the review corpus where an earlier version gave fewer frames than before #176 (`seexpr_test_pre176.inc`,
  generated with bc4c45c) must have at least the frames of bc4c45c, or be a documented NaN artifact (`kNaNArtifacts`:
  bc4c45c evaluated the expression with NaN for the other variables, e.g. `frame + max(x, 0)` gave the frame); the
  cases that this build of SeExpr can not parse or prep are skipped (with MacPorts' SeExpr 2.11, 533 are checked, 1
  is a NaN artifact and 30 are skipped). No NaN or infinite value is computed by the analysis
  ([#286](https://github.com/NatronGitHub/openfx-io/issues/286)): the arguments of each operator and function are
  checked against its domain first, and a value out of it (`sqrt(frame - 20)`, `log(frame - 10)`, `exp(frame * 100)`,
  a division by 0, `hash(-frame)`), or above 1e100 (`1e400`), is unknown; the frames are exact again in the domain
  (`frame + sqrt(frame - 1)` gives 13), a `?:` evaluates only the branch it selects (`frame > 20 ? sqrt(frame - 20) :
  ...`), and no floating-point exception (invalid, overflow, division by zero) is raised. `pick()` of a vector
  (`pick(frame, [0, 0, 0], [3, 3e6, 3])[0]`) checks the range of each component (its alloca overflowed the stack).
  `curve()`/`ccurve()` with constant control points at distinct integer positions keep their exact frames (a retime
  `curve(frame, 1, 1, 4, 100, 50, 4)` at 100 gives 50); coincident or non-integer positions, a control point that
  reads a variable, `angle()`, `up()`, `hsi()`, `midhsi()` and `ortho()` of large operands give the default range.
  The FE-flag checks are evidence at -O2 only (no FENV_ACCESS); at -Ofast, the evidence is the exact frames.
  The work of the whole evaluations is capped (5e6 nodes): `floor(sin(sin(...(a + b))))` with two locals of 32
  values is exact with 90 nested functions, and gives the default range with 100 (in well under 2 s).
* **render**: `cpixel()` with coordinates of 1e9, 1e12 or -1e99 gives the edge pixel, as before (they are clamped to
  +-1e9 before their conversion to int); the frame is clamped to the range of int (1e12; and in the frames needed,
  `frame + 1e12` and `frame - 1e12` give `INT_MAX` or `INT_MIN`, since hosts convert frames to int, #184;
  `frame + 2e9` is an int frame, used as is); a coordinate or frame that is NaN (`sqrt(x - 100)`), infinite (`x +
  1e400`) or beyond 1e100 (`x - 1e300`) gives black
  ([#489](https://github.com/NatronGitHub/openfx-io/issues/489)): the render uses only the values that the frames-needed
  analysis can compute (at most 1e100 in magnitude), tested on the bits of the value rather than by comparing
  doubles, so that no NaN is detected and the result is the same at -Ofast. An infinite frame (`frame + 1e400`,
  `exp(frame * 100)`) or one beyond 1e100 (`frame * 1e60 * 1e60`) gives black, and the frames needed are the default
  range and the current frame, not `INT_MAX` or `INT_MIN`: the render clamped an infinite frame and fetched it, but
  the analysis did not declare it. The parameter variables (`x1`, `pos1`, `color1`) and `mix`,
  animated by a param suite whose `paramGetValueAtTime(t)` gives their value at `t` and `paramGetValue()` their
  value at another time (70), have their value at the render time (10, then 20), even when the variable is only
  read at one pixel (`x == 3 && y == 3 ? color1 : 0`): it was not initialized on its first evaluation. The RoD
  (Region of Definition "Size") has the animated `bottomLeft` and `size` at the requested time.
* **edge sampling**: `cpixel()` with Impulse (its default) takes the source pixel that contains the
  position, and a position within 1e-9 pixel of a pixel edge is on the edge (SupportExt's `ofxsNearestPixel()`,
  [NatronGitHub/openfx-misc#492](https://github.com/NatronGitHub/openfx-misc/issues/492)): on a source whose red is
  the column, `x + 0.5 - 1e-12` at pixel 3 gives column 4 (it gave 3), and `x + 0.5 - 1e-6` still gives 3.
* **interp**: `cpixel(1, frame, x + 0.25, y, N)` on a source whose red depends only on the column gives, for N = 0
  to 8, the value of the filter of SeExpr's help (impulse, bilinear, cubic, Keys, Simon, Rifman, Mitchell, Parzen,
  notch; SupportExt's 1D filters are the reference), and notch above 8. Before, N was cast to SupportExt's
  `FilterEnum`, where 1 is Box (black in SeExpr) and 2 to 8 are the filters documented one lower (9 and above gave
  notch, as now). A negative value, or one that is not bounded (`1e300`, `1e400`, `sqrt(-1)`), gives impulse, and
  `1e99` notch.
* **render window**: a window past the 8x8 output image, across its right edge, or reversed fails with
  `kOfxStatFailed` and a message ([#545](https://github.com/NatronGitHub/openfx-io/issues/545): SeExpr's processor
  wrote the window without checking it, out of the image's buffer); a window in the image renders.
* **SeNoise** with a noise size of 0, a denormal size (1e-310) or a render scale of 0, and **SeGrain** with a render
  scale of 0: no output value may be NaN or infinite. A positive noise size below 0.001 (0.0005) is used as is.
* **SeNoise X Rotate and Y Rotate** ([#731](https://github.com/NatronGitHub/openfx-io/issues/731)): SeNoise 2, with
  the Noise type, samples the noise of the pixel (x, y) at Rx(-xRotate) Ry(-yRotate) (u, v, z), (u, v) = (x, y) / size,
  NoiseOFX's plane (SupportExt's `noisePlane()`), against a model written in the test; SeNoise 1 (obsolete) keeps
  rotY * rotX, rotY a rotation about Y with permuted axes, at (u, v) = (x + 1, y + 1) / size. Each version differs
  from the model with the other's rotation, and from the model with the other's sample position.
* **SeNoise Reset Center**: after the user moves the center (which sets the hidden `transformCenterChanged` flag),
  Reset Center sets the center and the translation, and clears the flag, all inside one
  `paramEditBegin`/`paramEditEnd` block, so that undo restores the flag too
  ([#351](https://github.com/NatronGitHub/openfx-io/issues/351)). Its Translate is the old one plus M d - d (M the
  rotation, skew and scale, d the move of the center) at Scale 2, and stays as it was at Scale DBL_MAX / 2, where M d
  would overflow to infinity and the noise would be NaN
  ([#714](https://github.com/NatronGitHub/openfx-io/issues/714)).
* **SeNoise handles**, versions 2 and 1, in Natron and in another host: opening or closing the Transform or the Color tab
  in Natron sets no param (it marked the project as modified); in the other hosts, folding the Transform group sets its
  Show Interact only. The transform's handles take the pen while its tab or group is open, the ramp's whenever there is a
  ramp, even in a project saved with the ramp's Show Interact unchecked, and first where both are at the same place. Handles
  hidden during a drag, while the pen moves or is pressed, then shown again: the drag doesn't go on. Drawn with the
  DrawSuite, the transform's handles are yellow and the ramp's are not where the host suggests no colour; the host's
  suggested colour wins for both.
* **rectangle hidden during a drag**: SeExpr's rectangle (its Region of Definition no longer Size) and SeGrain's (its
  Sample disconnected), hidden during a drag while the pen moves or is pressed, then shown again: the drag doesn't go on.
* **SeNoise out of range**, versions 2 and 1: where a noise coordinate would overflow SeExpr's int lattice index
  (`SeExpr/SeExprNoiseRange.h`), the noise is 0, so a Z0 of 1e15 renders the Noise type as 0.5 everywhere, and FBM
  sums only the octaves in range: with 1000 octaves (gain 1) on the 8x8 image of noise size 3, it renders as with 21
  octaves, the octave k being at 2^k p + 1234 (2^k - 1), and 21 octaves differ from 20; Voronoi at a Z0 of 1e15,
  with FBM Scale 0 and 0.5, is 0. The bounds themselves are checked at their edges: the lattice index is in range
  for -2^31 + 1 <= x < 2^31 - 2, the cell index for -2^31 + 1 <= x < 2^32 - 1 (one unit spare on each side, against a
  fused multiply-add in SeExpr), NaN is out of range, and SeGrain's two octaves are in range up to p = 2^30 - 618
  and from -(2^30 + 616.5) on.
* **mask clamp**: SeExpr and SeExprSimple 3, SeGrain and SeNoise 2, with Mix 0.5 and a mask of 1, 2, 0.5, 4, 0.25,
  0, -1 and 0.75, give the source plus the effect (the output with Mix 1 and no mask, minus the source) times Mix
  times the mask clamped to [0, 1], as the reference host; SeExpr and SeExprSimple 2, SeGrain and SeNoise 1, kept for
  old projects, don't clamp it.
* **Region of Definition, Format**: SeExpr and SeExprSimple 3 give the size of the format in pixels, in a host with
  multiple clip PARs (the Output has the format's PAR) and in one without them (it keeps the host's), and never one pixel
  more once the host rounds the region outwards (HD at a PAR of 1.33: 1920 * 1.33 / 1.33 is just above 1920); version 2,
  kept for old projects, takes that size as canonical units, so that 1K_Cinemascope (914x778, PAR 2) gives 457x778 pixels.
  Region of Definition and Format are both clip preferences slave params, as both change the PAR of the Output.
* **SeGrain 2** ([#653](https://github.com/NatronGitHub/openfx-io/issues/653)): the render against a model written in
  the test, SeExpr's FBM at Rx(-a) Ry(-a) (x / (rs w), y / (rs h), z) at the pixel (x, y), with a 2-D size per
  channel, at render scales 1 and 0.5 (a is 45 irregularity degrees, rs the render scale): irregularity 0 is the
  identity transform, and the pixel (0, 0), at an integer z, is a lattice point, so it has no grain (sampled at the
  pixel centre, it had). At PAR 2, at render scales 1 and 0.5, the width is in square pixels, x par / (rs w) (as
  openfx-misc's Grain; the reference's Grain ignores the pixel aspect ratio), and a width or height of 0 gives no
  grain in that channel (the Source's values; it was clamped to 0.001, a grain smaller than a pixel), also with
  Correlation, where red keeps its grain mixed with the luminance of (red, 0, 0); a width of 1e-9 still renders as
  0.001, and a seed of 1e15, which puts the noise coordinates past SeExpr's int lattice index, gives no grain and no
  NaN ([#777](https://github.com/NatronGitHub/openfx-io/issues/777)). Apply Only Through Alpha (on by default) weights
  the grain by the Source's alpha clamped to [0, 1] (0, 0.25, 1, 1.5, -0.5...), Invert Alpha by one minus it, Invert
  Alpha alone changes nothing, the alpha passes through, and an RGB Source is opaque; without a Source (RGB output,
  Black 0.1), there is no grain through the alpha and the grain from Black without it. With a Mask and Mix, the grain
  weighted by the alpha is weighted again by Mix times the mask, clamped to [0, 1]. The Digital Noise preset sets
  Correlation to 1 (the same grain in the three channels, as the Grain_CB preset it comes from) and the other presets
  to 0; at Correlation 1, its intensity 0.216 gives the standard deviation that its fitted intensity, 0.162, gives at
  Correlation 0 on a 256x256 render (measured within 0.7 %, tolerance 3 %). **SeGrain 1**'s output on an 8x4
  image whose alpha varies, with its defaults at render scale 1, and at render scale 0.5 with other sizes,
  irregularities 0, 0.3 and 1, Black, Minimum and Correlation, is the output of the code before #653
  (`seexpr_test_segrain_v1.inc`, printed by `SEEXPR_TEST_PRINT_SEGRAIN_V1=1 seexpr_test`), within 4 ulp.

It also passes when built with `-O3 -ffast-math`. `test-seexpr-ubsan` (with `IO_TESTS_SANITIZERS`) runs it built with
`-fsanitize=undefined -fsanitize=float-cast-overflow -fno-sanitize-recover=all`, stopping at the first error. That
instruments the plug-ins and the test only: the conversions inside libSeExpr (the lattice indices of its noise, fbm,
cellnoise and voronoi) are checked only with a libSeExpr built with UBSan too, as CI's `linux-sanitizers` job builds it
(`SEEXPR_CXX_FLAGS_RELEASE` in `.github/workflows/ci.yml`). The out-of-range checks of the test catch a regression of
SeNoise's and SeGrain's range checks without UBSan.

### 1m. `test-time-domain` — the time domain of the plug-ins whose non-mask inputs are all optional (Natron#3010)

`time_domain_test.cpp` links `SeExpr.cpp`, `SeNoise.cpp` and `RunScript.cpp` (with the SeExpr of the build, as
`test-seexpr`) and calls `kOfxImageEffectActionGetTimeDomain` on every registered major of SeExpr, SeExprSimple, SeNoise
and RunScript. The OFX spec only calls that action in the general context, where its default is "the union of all the
frame ranges of the non optional input clips, infinite if there are no non optional input clips" (`ofxImageEffect.h`).
These plug-ins have no non-optional input there, so they trap it: with inputs of different frame ranges connected, the
time domain is the union of their ranges; an unconnected input and a connected Mask do not count, and an input whose
range is infinite on one side makes the union infinite on that side; with no input connected, or only Mask, the action is not
trapped (`kOfxStatReplyDefault`) and the host decides. In the other contexts (filter,
generator, paint), it is not trapped either.

### 2. `test-ffmpeg-read-*` — FFmpeg reader core (direct coverage of the reader fixes)

`run_ffmpeg_read_test.sh` groups its sections into parts (its `if part NAME; then` blocks), each a ctest test,
`test-ffmpeg-read-NAME` (`containers`, `intra-refresh`, `damaged`, `damaged-runs-mkv`, `damaged-runs-other`, `misc`,
`paff`, `dnxhr-10bit`, `formats`, `hevc-alpha`; tests/CMakeLists.txt reads the names, `[a-z0-9-]+`, from the script),
from a few seconds (`hevc-alpha`) to 3.5 minutes (`intra-refresh`) on a recent Mac. Each part makes its own clips
in its own temporary directory, so they run in parallel under `ctest -j` (CI runs ctest with one job per core); the
other tests share a `RESOURCE_LOCK` and still run one at a time, since several of them write the same files.
`run_ffmpeg_read_test.sh PART` runs one part, and without an argument every part.

`ffmpeg_read_test.cpp` links `FFmpeg/FFmpegFile.cpp` directly (plus `ofx_stubs.cpp`
for the one Support symbol it references, `OFX::MultiThread::getNumCPUs`). It
decodes sequentially for a ground-truth per-frame signature, then re-decodes out of
order (backward and long jumps seek; short forward jumps may decode forward, without a
seek) and asserts frame-accuracy; `--monotonic` also checks the
sequential signatures strictly increase. `--ramp OFFSET,STEP` checks that every
decoded frame f, sequential or out of order, holds the content of that frame
(OFFSET + STEP * (f - 1)), which catches a wrong frame as well as a missing one,
`--frames N` checks the number of frames the reader reports, `--fps F` its frame
rate (to 0.001 fps), and `--positions
P0,P1,...` describes a variable frame rate clip with timestamp gaps: ramp frame i is
at frame Pi, and a frame in a gap must be identical to the last ramp frame at or
before it, as players display it (and, with `--ramp`, hold its content).
`--max-seeks N` checks that decoding every frame sequentially seeks at most N times
(`FFmpegFile::getSeekCount()`), and `--order-seek F1,F2,...` and `--order-no-seek
F1,F2,...` that the requests of these `--order` frames seek, or do not;
`--order-no-start-seek` that no `--order` request seeks to the start of the file
(`FFmpegFile::getStartSeekCount()`), and `--order-max-seeks N` that none seeks more than N times.
`--max-random-bytes N` checks that decoding every frame in a fixed random order (the one of `--reference`), in a newly
opened file, reads at most N bytes, as `--max-reverse-bytes N` does in reverse order. `--matrix N` and `--range N` set the Y'CbCr matrix
(0 = Auto, 1 = Rec. 601, 2 = Rec. 709, 3 = Rec. 2020) and range (0 = Auto, 1 = Video,
2 = Full) of the conversion to RGB (`FFmpegFile::setColorOverrides()`, the ReadFFmpeg
"YCbCr Matrix" and "YCbCr Range" params), and `--rgb R,G,B[,TOL]` checks the mean RGB
of the first and the last frame (0-255 scale, default tolerance 1.5). `--bit-depth N` checks
the bit depth the reader reports (`FFmpegFile::getBitDepth()`), and `--fine-ramp MAX_STEP,MIN_LEVELS`
that the first frame, a horizontal gray ramp with one code value per column, decodes to at
least MIN_LEVELS distinct values (more than 256 needs more than 8 bits) with steps of at most
MAX_STEP (0-255 scale) between the means of adjacent columns. `run_ffmpeg_read_test.sh` uses
them on 10-bit VP9 (4:2:0 and 4:2:2), AV1 (decoded by libdav1d), HEVC Main 10 (libx265, or
VideoToolbox on macOS) and H.264 High 10, 12-bit VP9, 16-bit Bayer FFV1, and an 8-bit VP9
control (issue #213: the VP9, HEVC and libdav1d decoders leave `bits_per_raw_sample` at 0, and
4:2:0 10-bit was decoded to 8 bits). With `--skip-without-decoder`, a stream that the linked
libavcodec cannot decode (e.g. AV1 without libdav1d) exits with status 77 (skipped).
`--components N` checks that the reader gives N components (3 = RGB, 4 = RGBA), and `--alpha A[,TOL]`
that it gives RGBA with a mean alpha of A on the first and the last frame (0-255 scale, default
tolerance 0.1: the alpha of the test clips is exact; `--alpha` with `--components 3` is an error).
`run_ffmpeg_read_test.sh` uses them on half-transparent clips (issue #321): PNG pal8 with a transparent
palette entry (in MOV and NUT), gray + alpha (PNG ya8 and ya16be in MOV, FFV1 ya8 in NUT), and as
controls a GIF (FFmpeg decodes GIF to bgra) and PNG rgba; a ya16be clip made from an 8-bit source
(alpha 65280, mean 127.00) must fail `--alpha 127.5`. An opaque PNG pal8 gives RGBA with an alpha of
255, and PNG gray and rgb24 give RGB. Raw pal8 in MOV and AVI (an uncompressed DIB, as "BMP in AVI"),
whose palette is only in the first packet (issue #375), must give the colors of the clip with an alpha
of 255, also in an out-of-order decode (`--order`). VP8 and VP9 with alpha in WebM (issue #642), whose alpha is in
the BlockAdditional of each block and which only the libvpx decoders output, must give RGBA with the alpha of the clip,
also in an out-of-order decode, where the ffmpeg CLI lists the libvpx decoder (the harness links the same libavcodec),
and otherwise RGB with the warning that the alpha is read as opaque, and a `SKIPPED:` line (the alpha is not
checked); an opaque VP9 clip with the `alpha_mode` tag must give RGB and that warning. `--warning TEXT` checks that
the warning of the file (`FFmpegFile::getWarning()`, ReadFFmpeg's persistent warning) contains TEXT, and
`--no-warning` that there is none.
HEVC with an alpha layer (issue #642) is `test-ffmpeg-read-hevc-alpha`: the half-transparent clip in MOV, made by the
first HEVC encoder of the ffmpeg CLI that writes an alpha layer, must give RGBA with its alpha, also in an out-of-order
decode, and no warning. libx265 writes one only when x265 is built with `ENABLE_ALPHA`, and hevc_videotoolbox on a
Mac's hardware, and in a virtual machine only on some runners (the paravirtualized encoder of the macOS runners wrote
it on macos-15-arm64 image 20261215.0602.1 with Hosted Compute Agent 20261207.648, and gives no error when it
doesn't: the clip's alpha is checked with the ffmpeg CLI first). The test runs on real Macs, wherever x265 has
`ENABLE_ALPHA`, and on the `macos` CI job while its runner writes the alpha layer; it is skipped elsewhere (exit
status 77, a ctest skip, with the reason in its `SKIPPED:` line): in the Linux and Windows jobs, since the x265 of
Ubuntu, MSYS2 and MacPorts has no alpha, and the jobs on Natron's SDKs don't run it. The strict mode of the CI jobs
expects the skip only with libx265's own refusal in the list of tried encoders. A strict step in `linux-natron` and
`macos-natron`, once the SDKs' x265 has alpha, is tracked in
[Natron#2933](https://github.com/NatronGitHub/Natron/issues/2933).
`--min-sample V` checks that no color sample of the first frame is below V (0-255 scale); if some are, the harness
decodes that frame again with libavcodec alone, and exits with status 3 instead of 1 if the decoder itself gives
samples below V, and at least as many as the reader (a bug of the linked libavcodec, to which the reader adds
nothing). Only an RGB decoder (e.g. gbrp10) is compared: the samples of a Y'CbCr one can't be, and fail plainly.
`test-ffmpeg-read-dnxhr-10bit` uses it on 10-bit DNxHR 444 (issue #266): full-scale white next to a ramp (512 + X)
in each 8-column block must not decode to black. FFmpeg's C 10-bit IDCT wraps on that white. The builds without the
x86 SIMD IDCT run it (aarch64, and x86 without asm); the x86_64 SIMD IDCT saturates, and Natron's FFmpeg is
patched. That exit status 3 is an expected failure (a `NOTE: XFAIL (dnxhr-10bit-white)` line), on any
architecture. `FFMPEG_READ_TEST_EXPECTED_XFAILS` (a list of names) gives the expected failures that must happen:
CI's macOS job lists `dnxhr-10bit-white` (the ffmpeg8 port is not patched), and an unexpected pass (XPASS) fails,
so that it is removed from the list once FFmpeg is fixed. With `FFMPEG_READ_TEST_STRICT=1`, an expected failure
that is not in the list fails (CI's x86_64 jobs, and the `macos-natron` job, whose arm64 FFmpeg is Natron's
patched one). `test-ffmpeg-strict` checks these branches with stubs.

`run_ffmpeg_read_test.sh` generates 40-frame gray-ramp clips (frame N luma = 16 + 4*N,
H.264 with GOP 8 + B-frames unless noted): MP4 (`start_time 0`, edit list), MP4 with a
non-zero start time, MOV, MPEG-TS (`start_time ~1.48 s`), Matroska at 23.976, 24, 25,
30 and 60 fps, ProRes in Matroska, VP9 and VP8 in WebM, and a Matroska file with
jittered (VFR) timestamps. The MPEG-TS clip stresses the non-zero stream start PTS.
Frame counts (issue #145): an AVCHD-like M2TS (interlaced H.264 at 29.97 fps, with an
AC3 audio track that starts before the video) must count the frames from the start of
the video stream; Matroska with a non-zero start time and FLV with B-frames (with and
without a start time, starting after the audio, and without the duration metadata, as
written to a pipe) store a duration that is not counted from the start of the movie, while
a Matroska duration rewritten as a length (as mkvmerge writes split parts, which needs
`perl`; with GOP 8 and with the default GOP) must not cut the end, and AAC audio ending
40 ms after the video in an FLV without the duration metadata must not add a frame; FLVs of 3 to 10 frames
(H.264 and FLV1, at 24, 60 and 30000/1001 fps), whose `r_frame_rate` libavformat estimated from a few millisecond
timestamps (e.g. 143/6 fps for 3 frames at 24 fps), must report the frame rate of the clip, the average frame rate of
its header ([#518](https://github.com/NatronGitHub/openfx-io/issues/518)); MP4
and MOV with B-frames and no edit list (fragmented MP4 with H.264 and HEVC,
`-use_editlist 0`) start at the B-frame delay and must keep their last frames, as must MOV/MP4
stream copies from a non-keyframe and VFR MP4 with a one-frame gap (fewer samples than frame
times); opening a 60 s Matroska with a start time, and a 60 s FLV, also truncated by 7, 377 and
12345 bytes, must read at most 2 MB (`--max-open-bytes`, `FFmpegFile::getBytesReadAtOpen()`), a 3.5 MB Matroska with
a start time (cues read at the first seek) at most 1.2 MB, and a 60 s MP4 and a 60 s AVI (indexes of every sample) at
most 400 kB each ([#342](https://github.com/NatronGitHub/openfx-io/issues/342)), a 9 MB Matroska written to a pipe with
`-t` and a start time of 5 or 10 s (also with AAC audio), without cues, whose duration is a length, must count its 500
frames from its last clusters, read by hand before the seek that would load the cues (which parses about half of the
file without them), when its SeekHead lists no cues, and read at most 1/4 of the file at open (about 5 %); a 20 min
Matroska with a start time and 99 kB of cues must read at most 400 kB (198 kB, as without the walk); with its duration rewritten to 200 s, the end
read from the last clusters is far from both meanings of the duration and is not used: 4750 frames
([#570](https://github.com/NatronGitHub/openfx-io/issues/570)), and
the index of the FLV must not reach its end after the open (`--max-indexed-frame`: an index entry
near the end, added while reading the last packets, made the seeks decode from near the start); a high
bit rate FLV without the duration metadata (400 kB per frame), with and without a start time, must
count its frames from its last packets, as must an FLV at 0.5 fps with AAC audio (its last 64
tags are audio tags and the AVC end of sequence); an MPEG-TS with two programs (the second one at
100 s), an MPEG-PS whose last reference frame has no PTS, and VOBs with B-frames (with MP2, AC3 or
no audio; the last reference frame has no PTS and no B-frame follows it) must count their video
packets, with 1 and 8 decoder threads (`FFMPEG_READ_TEST_THREADS`, read by `ofx_stubs.cpp`); an
MPEG-PS cut at 10 offsets (in the middle of a GOP, or on an I-frame followed by the leading
B-frames of an open GOP) must count its frames from the start time of the stream (its first PTS)
to the last frame that ffprobe decodes, with 1 and 8 threads: the leading B-frames of an open GOP
are before the start time, and not counted, while the frames after it whose reference frames are
cut are counted (they fail).
NUT stores the start of the last packet of any stream as its duration (#215), and without an index,
the PTS of the last syncpoint (#331). NUT clips must count all their frames, and the frames held by
a longer audio track:
- FFV1, also with a non-zero start time and with PCM audio of the same length or longer;
- MPEG-4, ProRes, and MPEG-4 and H.264 with B-frames (MPEG-4 with B-frames has no start time);
- without an index: FFV1, also with a non-zero start time, and MPEG-4 and H.264 with B-frames;
- larger than the 4 MB that the end probe reads (about 10 MB of FFV1), with and without an index,
  also with a non-zero start time and with 3 s of audio;
- a single GOP larger than the probe (about 10 MB of lossless H.264), with and without an index (only
  the frame count is checked: every seek in a single GOP decodes from its start).

Frame counts and timestamps of the other clips:
- an MPEG-TS with 1 s of video and 8 s of SMPTE 302M audio, whose end probe fails, must count 192 frames;
- an MPEG-2 elementary stream with B-frames has no timestamps, and its last frame has no PTS;
- MPEG-1 video at 24 fps (r_frame_rate 48 fps) with B-frames must count 40 frames in MPEG-TS, MPEG-PS and an elementary
  stream ([#353](https://github.com/NatronGitHub/openfx-io/issues/353)), and so must a 1920x1080 MPEG-1 elementary
  stream (only the count and rate), whose duration estimated from the bit rate is wrong;
- in MPEG-PS and VOB clips whose demuxer packets hold several small pictures and lack a PTS (MPEG-1 and MPEG-2 with
  B-frames in `-f mpeg`, MPEG-2 with B-frames and 128x128 MPEG-2 without B-frames in `-f vob`), every frame must be right
  sequentially and after seeks: the parser gave a picture that ends in the next demuxer packet the PTS of that packet,
  and after a seek the first packet read is the end of a picture, so that the frames after it were one frame late or
  early, also with `ffmpeg -ss` ([#436](https://github.com/NatronGitHub/openfx-io/issues/436),
  [#336](https://github.com/NatronGitHub/openfx-io/issues/336),
  [#189](https://github.com/NatronGitHub/openfx-io/issues/189));
- 240-frame clips (an MPEG-1 PS with B-frames, MPEG-2 VOBs with and without B-frames, and an MPEG-4 Part 2 VOB without
  B-frames, whose PTS libavformat interpolates for MPEG-4), long enough for seeks that do not decode from the start of
  the file, must give the frames that the ffmpeg CLI decodes in order, in every order, with 1 and 8 decoder threads, and
  seek at most once per request, also for the first request in a newly opened file and for one in the first second. The
  timestamps of the last pictures of the 128x128 VOB without B-frames are one frame late, and those of the 240-frame VOB
  with B-frames two frames early, with no later PTS to correct them: they counted 41 frames for 40 and 238 for 240, and
  the last 11 frames of the first one showed the previous picture
  ([#336](https://github.com/NatronGitHub/openfx-io/issues/336)); the end is read from the timestamps of the demuxer
  packets, and a run of late timestamps that reaches the end of the file is corrected. The same 128x128 VOB without its
  ramp frame 35 (a real gap 5 frames before the end) must count 41 frame times (42 before). The same for an MPEG-1 PS and a low-delay MPEG-2 PS
  without B-frames, where the parser gave a picture that ends in the next demuxer packet the timestamps of the next
  picture, so that runs of frames up to the next PTS were one frame late, also in order
  ([#481](https://github.com/NatronGitHub/openfx-io/issues/481)), also at 29.97 fps (MPEG-1, 3003 ticks of 1/90000 s per
  frame: the reader compares the distances between timestamps in ticks, within half a frame), and followed by 120
  frames with B-frames (two PS files joined, [#517](https://github.com/NatronGitHub/openfx-io/issues/517)): a decoded
  B-frame turned the correction off for the rest of the file, so that in reverse order, or after a seek back once the
  B-frames were read, a run of the first part (frames 174-183) was one frame late;
- an MPEG-TS whose PES packets each hold one frame, with one PES header without a PTS (as after damage), must give the
  frames of the clean file in every order, with at most 2 seeks per request, as the clean file: one such packet does not
  make the reader treat the stream's timestamps as shifting;
- B-frames with a negative first DTS (MPEG-4 in an elementary stream and Matroska, MPEG-2 in MXF) must decode their
  first frames;
- H.264 (with and without B-frames) and HEVC elementary streams, whose packets libavformat gives no timestamps at all,
  and PNG image pipes, in which libavformat cannot seek, were counted as 1 frame
  ([#336](https://github.com/NatronGitHub/openfx-io/issues/336),
  [#162](https://github.com/NatronGitHub/openfx-io/issues/162),
  [#450](https://github.com/NatronGitHub/openfx-io/issues/450)): every frame must be counted and right, sequentially and
  after seeks, and in 240-frame clips (H.264 with a GOP of 24, HEVC with open GOPs, PNG with small frames and with 30 KB
  frames) every frame must be the one that the ffmpeg CLI decodes
  in order, in every order, with 1 and 8 decoder threads, with at most 1 seek per request, and in the PNG pipes without
  decoding from the start of the file: the reader seeks to the byte position of the PNG file, which it found at open
  ([#491](https://github.com/NatronGitHub/openfx-io/issues/491); the seeks decoded every frame from the start); also a
  PNG pipe with two damaged frames, whose frame times show the previous frame (a request just before a
  keyframe of H.264 or HEVC sought twice: the index is on the DTS, and the frames are later by the decoder delay,
  [#490](https://github.com/NatronGitHub/openfx-io/issues/490); the same for 240 frames of H.264 with B-frames in AVI); an
  H.264 stream cut at its 6th packet must count and give the 216 frames from its first keyframe, as the ffmpeg CLI, and
  so must an HEVC stream cut at its 6th packet, whose first keyframe is an open-GOP CRA picture: the decoder does not
  output the 3 RASL pictures after it, and the reader counted them, so that frame 1 failed
  ([#492](https://github.com/NatronGitHub/openfx-io/issues/492)), and an H.264 stream with open GOPs cut at its 6th
  packet (216 frames: the decoder does not output the 2 leading B-frames of its first I-frame; it counted 218);
  opening a 15 MB 1920x1080 H.264 elementary stream must read it once, plus what `avformat_find_stream_info()` reads (at
  most 7/4 of its size; the file was read twice);
- field-coded H.264 (PAFF, two packets per frame), which no encoder of the ffmpeg CLI writes, from the `paff_ramp.h264`
  and `paff_ramp_b.h264` test files (I and P fields, and with B fields; see "Field-coded H.264 test files" below; the
  checks are skipped without them): 40 frames of the gray ramp, in every order (`--reference` against the frames that the ffmpeg CLI
  decodes), with 1 and 8 decoder threads, as elementary streams (controls, which passed before); without its 6th packet
  (an unmatched top field followed by another top field: 39 frames), where after each seek the frames were one or two
  frames off with 8 threads, because the H.264 decoder with frame threads decodes such a stream differently after
  `avcodec_flush_buffers()` than newly opened (upstream report drafted in
  [#579](https://github.com/NatronGitHub/openfx-io/issues/579)): the reader opens it again at each seek in a
  field-coded stream
  ([#498](https://github.com/NatronGitHub/openfx-io/issues/498)); stream-copied to Matroska, MP4 and MPEG-TS with
  `-r 25`, where each field packet has its own timestamp, one frame time apart: the reader must give the 40 decoded
  frames at 12.5 fps, as `ffprobe -count_frames` counts them, not 80 frame times (nor 41 frames in MP4, whose last
  packet is a second field, [#336](https://github.com/NatronGitHub/openfx-io/issues/336)); copied to Matroska and MP4
  with `-r 50` (field timestamps 20 ms apart, as in a 50i capture): 40 frames at 25 fps, also cut to their first 40
  fields (`-frames:v 40`, whose last packets last a frame each, as those of FATE's `CVFI1_Sony_D.jsv`): 20 frames at
  25 fps (Matroska counted 21 from the end half a frame after the last frame, and the MP4, shorter than 1 s, was read at
  the average rate of [#518](https://github.com/NatronGitHub/openfx-io/issues/518), 24.39 fps); and the Matroska copy
  without its 6th packet (the bottom field of frame 2, 0-based): 40 frame times, frame 3 (1-based, as the harness
  counts: the time of the missing field) showing frame 2 (`--gaps 3`), the same frames in every order with 8 threads
  (#498); after a seek, only a keyframe of a field-coded stream (an IDR picture, or a recovery point whose
  recovery_frame_cnt is 0) is a restart point, since the second field of another I frame may reference the fields
  before it: `paff_iref.h264` (120 frames, a single IDR picture, I frames whose second fields reference the frame
  before) copied to MPEG-TS must give the frames that the ffmpeg CLI decodes in every order, with 1 and 8 threads (it
  gave the frames decoded from its I frames: 120 to 206 reference errors; FATE's `CVFI1_Sony_D.jsv` gave a wrong frame
  16), and, as the cost of the rule, its reverse and random orders must read the clip at most 3 times per request
  (about twice today). Not tested: B-field pairs in a container with timestamps (the ffmpeg CLI cannot
  stream-copy the elementary stream with B fields into one: its muxer refuses the generated DTS);
- MP4 edit lists that do not display the first 1 or 3 frames, and a MOV edit list that does not display the first 2
  (negative timestamps), must not count these frames; in the one that does not display the first 3, and in a MOV
  stream-copied from 0.6 s (`ramp_ss_copy.mov`), the frames of the first GOP, decoded after far frames (`--order`), must
  not decode from the start of the file (`--order-no-start-seek`): the first packet of the edit list has
  AV_PKT_FLAG_DISCARD, libavcodec drops its frame, and the reader must not take that for a seek that did not land on a
  restart point (issue [#442](https://github.com/NatronGitHub/openfx-io/issues/442));
- a 150-frame MPEG-TS and M2TS (H.264 with B-frames, AC3 audio) stream-copied with `-output_ts_offset 95440` and
  `95441`, so that their 33-bit timestamps wrap during the clip (libavformat then gives the frames before the wrap
  negative timestamps), must count all 150 frames and give exactly the images of the clean clip in every order, with 1
  and 8 threads (issue #189: only the MOV/MP4 demuxer has edit-list pre-rolls);
- AVI (MPEG-4 with B-frames) has no PTS, and every frame must still decode at its own frame.

Any FFmpeg decoder is used ([#339](https://github.com/NatronGitHub/openfx-io/issues/339)): DV, UtVideo in AVI,
and H.264 (with and without B-frames), MPEG-2 with B-frames and MPEG-1 in AVI must be read frame-accurately (with
H.264 B-pyramids the decoded frames are 2 frames behind the DTS, and the frame count must not lose the last 2; with
MPEG-1, only the first packet buffered at open has a PTS, and the reader probes again after a seek); an AVI with one
MPEG-1 picture and 120 s of PCM audio must read at most 4 MB at open (the probe of the packets after the first one
read the whole file, [#510](https://github.com/NatronGitHub/openfx-io/pull/510)), and so must one with an MPEG-4 Part 2
picture encoded with `-bf 2` (the decode of the first packets, whose decoder waits for a second picture, read the whole
file, [#511](https://github.com/NatronGitHub/openfx-io/issues/511)).
An APNG of `testsrc2` in RGBA (opaque, [#162](https://github.com/NatronGitHub/openfx-io/issues/162)) has partial
frames blended over the previous ones (blend op OVER, dispose op PREVIOUS). After seeks, in reverse and in a random
order, with 1 and 8 decoder threads, every frame must be the sequential one.
`ffmpeg_read_test --image-files NAME=0|1...` checks which files
`FFmpegFile::isImageFile()` takes for single images: the extensions of FFmpeg's image2 muxer, except those that a
demuxer declares (AVIF, animated JPEG XL).
Forward requests ([#311](https://github.com/NatronGitHub/openfx-io/issues/311)): a request
up to the largest keyframe interval seen (in packets, at least 1 s and at most 10 s) after the
held frame decodes forward, without a seek, unless the index shows a keyframe between. H.264
with a GOP of 50 frames in MP4, Matroska and MPEG-TS is decoded in the order 10, 12, 15, 60,
55: 12 and 15 must not seek, 60 (after the next keyframe) and 55 (backward) must; and in
the order 30, 40, 45, where 40 and 45 must not seek. An H.264
MPEG-TS with a 20 s timestamp jump and an MPEG-4 ASF whose index is removed (with `perl`)
must seek for requests far ahead, and an HEVC MP4 with open GOPs must decode forward for
requests close ahead, also leading pictures; every frame must be the sequential one, with 1
and 8 decoder threads.
Leading pictures of open GOPs ([#328](https://github.com/NatronGitHub/openfx-io/issues/328)):
HEVC (x265 `open-gop=1:bframes=3`) and H.264 (x264 `open-gop=1`, 3 B-frames) in MP4, with a GOP
of 24 frames, are decoded in the orders 10, 23, 26, 47, 50, 70 (leading pictures after a far
frame), 70, 47, 23, 95, 72, 46, 22, in reverse order and in a random order, with 1 and 8 decoder
threads. The MP4 index is on the DTS, so a seek for a leading picture finds the keyframe displayed
after it: every frame must be the sequential one, decoded from the keyframe before, with at most 2
seeks per request and none to the start of the file. Open-GOP H.264 in MPEG-TS, whose index is not
used for this, must not seek more than twice per request either. Open-GOP H.264 and HEVC in
MPEG-TS and MPEG-2 in MPEG-PS (`-f vob`, FFmpeg's own `mpeg2video` encoder, whose GOPs are open
without `-flags +cgop`), all with a GOP of 24 frames and 7 B-frames, decoded in reverse order from
frame 96 to 70 and in the order 90, 75, 95, 72, 80, must not seek to the start of the file either,
with at most 2 seeks per request ([#334](https://github.com/NatronGitHub/openfx-io/issues/334)): a
request whose seek lands after it, or after the last keyframe (no frame up to the end of the
file), decodes from a timestamp earlier by twice the largest keyframe interval seen (at least 2 s
in all, at most 20 s), which also covers the leading pictures. The range stops at frame 70
because a request within twice that interval of the start (about 56 frames here: the keyframe
packets are up to 28 packets apart in decoding order) still decodes from the start, which costs
the same. The checks bound the seeks, not the bytes decoded per request (up to the two
intervals). The script first checks with
`ffprobe` that each clip has leading pictures (a keyframe packet followed by a lower PTS).
HEVC in MP4 with a CRA every 2 frames ([#162](https://github.com/NatronGitHub/openfx-io/issues/162)) has a leading
picture before each CRA, which the decoder drops after a seek to that CRA. In the same orders, every frame must be
the sequential one, with at most 2 seeks per request and none to the start of the file. The same clip in MPEG-TS
([#437](https://github.com/NatronGitHub/openfx-io/issues/437): at 1 thread, requests for leading pictures failed with
"no frame could be decoded", until [#432](https://github.com/NatronGitHub/openfx-io/pull/432)) must give the
sequential frames too, with at most 2 seeks per request (without an index to trust, the retries of the frames of its
first 2 s reach the start of the file).
H.264 with intra refresh in MP4 (libx264 `-intra-refresh 1`, 240 frames, 320x240, GOP 24, no B-frames; issue
[#442](https://github.com/NatronGitHub/openfx-io/issues/442)): after the first IDR frame, the keyframes are recovery points with a recovery frame count, which the
MP4 muxer flags as sync samples, and whose frames the decoder only outputs from the recovery point on. After a seek to
the ones whose frame_num is 0 (frames 97 and 193), the decoder lacks references, and the next 24 frames differed from
the sequential ones. The script first checks that the `ffmpeg` CLI shows this (`-ss` at each keyframe compared with the
sequential decode by pts, `-f framemd5`); otherwise it prints a `NOTE: ` line that names #442 (FFmpeg may have fixed its
decoder; not a skip, so it neither counts nor fails strict mode), and still runs the other checks, which hold either way. Every frame must be the sequential one, in every
order, with 1 and 8 decoder threads: a request whose seek lands on a keyframe whose frame the decoder does not output
decodes from two keyframes before. Decoding every frame in reverse order must read at most 120 times the file (about
85 measured; 54 before). The same clip with damage, in MP4 and remuxed to Matroska (issue
[#516](https://github.com/NatronGitHub/openfx-io/issues/516)): after the damage, the decoder restarted at each keyframe
before it could recover from the previous one (it outputs nothing until the recovery frame count), and every frame
after the damage failed. It now goes on from the first recovery point after the damage, and the frames are used from
the second keyframe after it, in every order, with 1 and 8 decoder threads. With the first (and only) IDR picture
damaged, frames 1-72 must fail and frames 73-240 must be those of the clean file (the `ffmpeg` CLI outputs frames
43-240). With packet 80 damaged (frame 81), the restart is at frame 97, a recovery point whose frame_num is 0: every
frame must be that of a reference made from the clean file with frames 81-144 frozen on frame 80 (`freezeframes`, in
FFV1), since the damaged frame and the frames up to the restart point show frame 80; from the first keyframe after the
restart (frame 121) to frame 144, the decoder outputs wrong frames without any flag
([#442](https://github.com/NatronGitHub/openfx-io/issues/442)), which is why the second keyframe is the restart point.
With B-frames (`-bf 2`, issue [#543](https://github.com/NatronGitHub/openfx-io/issues/543)), libx264's recovery frame
count is in reference frames, the refresh spans the next keyframe, and the decoder outputs its first frame after the
restart only after the next keyframe packet: the reader restarted the decoder at each keyframe, and every frame after
the damage failed. The frames are now used from the second keyframe after the restart (MP4 and Matroska, 1 and 8
decoder threads, every order): with the first IDR picture damaged, frames 1-76 must fail and frames 77-240 must be
those of the clean file; with packet 60 damaged (restart at frame 77, restart point at frame 128), every frame must be
that of a reference made from the clean file with frames 60-61 frozen on frame 59 and frames 63-127 on frame 62.
VFR clips with timestamp gaps (24 fps Matroska, MP4 and MOV, as in screen recordings
or phone videos with dropped frames) have gaps after a B-frame (24 frames, 2 frames
apart after frame 12), after the first GOP (frames 8-12 missing), and at the end (a
longer audio track makes the movie last longer than its last video frame). VFR
Matroska clips have a corrupted frame (8 bytes of slice data overwritten, so that it
decodes with errors) just before a gap: the gap must show the corrupted frame, as
decoded at its own frame, rather than fail. With a 20-frame gap after it, and with a
35-frame gap at the end, the sequential decode must seek only twice (for frame 1, and
to decode from the start once), not once per frame in the gap. A MOV clip has broken
timestamps (two PTS swapped with the `setts` bitstream filter): every frame must
decode, identically after a seek except at the two swapped frame times
(`--no-seek-check`): there, FFmpeg 8 gives timestamps after a seek that depend on the
timestamps decoded before, since `avcodec_flush_buffers()` does not reset its
best_effort_timestamp heuristic.
Damaged packets (issue #151): the `noise` bitstream filter (with expressions) modifies every byte of chosen packets, which the decoder rejects with
AVERROR_INVALIDDATA: an H.264 P-frame, IDR frame or B-frame in Matroska, two B-frames in a VFR
Matroska clip, and two frames of ProRes (MOV) and MJPEG (AVI), each with 1 and 8 decoder
threads (`FFMPEG_READ_TEST_THREADS`, read by `ofx_stubs.cpp`). The reader must drop them and
go on decoding: the frame time of a damaged packet shows the previous frame, with its ramp
content (`--gaps`, or `--positions` for the VFR clip), sequentially and after a seek (for the
intra-only codecs, the reader decodes from the previous frames). The other frames of the GOP
of a damaged H.264 frame (and the last frames of the previous GOP, which the decoder outputs
after the next reference frame) show what the decoder conceals: they must decode, but their
content is not checked (`--concealed`). With a damaged first GOP, its frames must fail with
an error message, without making the file invalid (`FFmpegFile::isInvalid()`, which makes the
plug-in refuse every frame), and the other frames must decode (`--fail`). An AV1 clip (libdav1d,
which reports damage as AVERROR(ENOMEM) with threads; the second half of two packets is
scrambled with `perl`, since the muxers reject AV1 packets damaged by `noise`) must decode every
frame. Two damaged frames of CineForm (CFHD, MOV, issue #312), whose decoder flags no frame as a
keyframe and rejects the packets with AVERROR(EINVAL), must show the previous frame (`--gaps`), and
every later frame must decode, also when decoded first in a newly opened file (`--fresh`): the
reader restarts the decoder at the next keyframe packet, and while no clean keyframe was decoded
since the file was opened, an intra frame (or one without a picture type) decoded there without an
error ends the damage. The guard against that rule: MPEG-4 Part 2 in a MOV without a sync-sample
table (every packet has the keyframe flag) with a damaged first keyframe, where the decoder decodes
the next P-frame from a gray frame without an error: frames 1-12 must fail and frames 13-48 must be
those of the clean file, in every order (`--reference` with `--fail`). A seek in such a file lands on
a P-frame, also without damage: every frame of an undamaged file with 2 B-frames must be that of the
clean file, in every order (the longer MOVs below, 160x120 and 480 frames, check it with the same
codec options without B-frames, and in MPEG-2 with 2 B-frames; issue
[#366](https://github.com/NatronGitHub/openfx-io/issues/366): the reader used the P-frames decoded
from a gray frame after the seek; it now decodes from the start of the file when the frame of the
packet that a seek landed on is a predicted frame). In such a file with a single 48-frame GOP,
decoding every frame in reverse order, with 1 decoder thread, must read at most 38 times the file
(`--max-reverse-bytes`): the reader stops at the first predicted frame after the requested one
(about 29 times the file), rather than at the end of the file (about 49 times). Longer MOVs without a sync-sample table
(480 frames, 160x120, GOP 12: MPEG-4 Part 2, and H.264 and MPEG-2 with 2 B-frames), decoded in reverse order with 1
decoder thread, must read at most 25 times the file (`--max-reverse-bytes`; about 6, 4 and 13 times, decoded from the
intra frame before each request once it is known, [#468](https://github.com/NatronGitHub/openfx-io/issues/468); 49, 62
and 62 times before, and 209, 226 and 266 times before #440), and every frame must be that of the clean file, in every order, with 1 and 8 decoder threads
(issue [#440](https://github.com/NatronGitHub/openfx-io/issues/440)). Every sample is in the index as a keyframe, so the reader does not trust that index, and a
backward request whose seek lands on a P-frame (decoded from a gray frame by the MPEG-4 Part 2 decoder; the H.264 and
MPEG-2 decoders output nothing until the next intra frame) decodes from twice the keyframe interval seen before it
(here 2 s, since every packet has the keyframe flag), then 4, 8, ... times, rather than from the start of the file.
H.264 with a 5 s GOP (`-g 120`, 2 B-frames, 480 frames) in such a MOV needs the 4 s and 8 s retries: the requests 470,
400, 399, 300, 250 and 239, in a newly opened file, must not decode from the start of the file
(`--order-no-start-seek`), and every frame must be that of the clean file, in every order; decoding every frame in
reverse order must read at most 150 times the file (about 74, 238 before,
[#468](https://github.com/NatronGitHub/openfx-io/issues/468)): a request up to the last frame decoded after an intra
frame decodes from that intra frame, by a seek to the DTS of its sample. H.264 with x264's intra refresh in such a MOV
(a single IDR picture, recovery points whose frame_num is 0, after which FFmpeg's H.264 decoder outputs wrong frames
up to the recovery of the next one): every frame must be that of the clean file, in every order, with 1 and 8 decoder threads (a first request in a
newly opened file at a recovery point gave another picture), and reverse order must read at most 200 times the file
(about 124): the frames that the decoder outputs after a recovery point are not used, and a request is decoded from
the recovery point two before it, once the recovery points were read. HEVC (GOP 24, B-frames) in such a MOV, with its first packet (the first IDR picture) damaged
(issue [#441](https://github.com/NatronGitHub/openfx-io/issues/441)): frames 1-24 must fail and frames 25-48 must be those of the clean file (as the `ffmpeg` CLI
decodes them), in every order, with 1 and 8 decoder threads. The decoder restarts at the packet after the damaged one,
and the next packets, which all have the keyframe flag, must not restart it again before the frame of that restart
keyframe, or a clean keyframe (the next IDR picture), comes. In CI (`CI` set),
a missing `perl` fails the script, since the checks of the clips that it edits would be skipped. Truncated ProRes and MJPEG in MOV (faststart, cut
in frame 16, a packet that the demuxer flags as corrupt) must fail for the missing frames, with an
error, sequentially and after a seek, as for issue #134. A run of 4 damaged ProRes and MJPEG frames
must show the frame before them, also when each one is decoded first in a newly opened file
(`--fresh`, in reverse and in another order). The MJPEG clips (yuvj420p) are made from a ramp
generated directly in yuvj420p (`RAMP_PIX_FMT`), without a round trip through the video range: on
every FFmpeg version, that round trip loses a luma level (32 becomes 31, hidden by the `--ramp`
tolerance of 1.6), to which FFmpeg n8.0 adds a chroma bias
([#345](https://github.com/NatronGitHub/openfx-io/issues/345)). Two ProRes frames whose slices are damaged (packets 2 and 18, about one byte in 60 modified, issue #219), which
the decoder outputs with `decode_error_flags` and with undecoded slices that depend on its buffers (the read order and
the threads), must show the previous frame too (`--gaps`, also decoded first in a newly opened file, `--fresh`). The
script first checks that the ffmpeg CLI decodes every frame, with one "corrupt decoded frame" warning per damaged
packet (`CHECK_DAMAGED_NOISE`), and fails otherwise. A first ProRes frame with damaged slices (packet 0) has no previous
frame to show and must fail, with an error (`--fail 1`). A truncated H.264 MP4 (faststart,
with B-frames) must fail from the DTS of the truncated packet, found in the index at open, in any
render order. Truncated MJPEG and H.264 (with B-frames) Matroska files, cut in the 16th packet
([#189](https://github.com/NatronGitHub/openfx-io/issues/189)), must fail from frame 16, instead of holding frame
15, also with an interleaved AAC track. Their frame count comes from the duration in the header, and the demuxer
drops the partial last block. Video-only VFR Matroska and MP4 clips whose last frame lasts 6 frames (BlockDuration,
stts) are not truncated: that frame holds until the end of the movie. In a 300-frame ProRes MOV with packets 100-199 damaged, the frames after the run must
decode, sequentially and decoded first in a newly opened file, with 1 and 8 threads; in one damaged
from its 7th packet on, decoding every frame sequentially, and in reverse order in a newly opened
file, must read at most 12 times the file (`--max-seq-bytes`, `--max-reverse-bytes`: the reader
remembers the damaged ranges, instead of reading the damaged packets again for each frame).
The same run of 100 frames with damaged slices instead (3 times 128 random bytes at 30, 50 and 70 % of each packet,
with `perl`; the script first checks that the `ffmpeg` CLI decodes every frame, with 100 "corrupt decoded frame"
warnings), which the decoder conceals, must fail in the same way, and decoding every frame sequentially, in reverse
order and in a random order (`--max-random-bytes`) must read at most 12 times the file (issue [#434](https://github.com/NatronGitHub/openfx-io/issues/434): a frame
that conceals damage counts as a damaged packet; in a random order, each request in the run decoded the whole run
again, 115 to 130 times the file).
In one with packets 100-179 and 181-183 damaged, decoding frames 101, 184, 181 and 182 in that
order in a newly opened file (`--order`) must fail for 101, and give frame 181 for the other
three: with frame threads, the error of a damaged packet comes with a later packet, and the good
frame 181 must not join a damaged range. In a long-GOP H.264 MP4 (GOP 300) with a damaged first keyframe, every
frame must fail, and decoding every frame sequentially and in reverse order must read at most 4
times the file (the frames that cannot be decoded from the start of the file are not decoded again
for each request). In a Matroska H.264 clip with a GOP of 100 and B-frames, with packets 50-150
damaged, frames 49 and 52 (decoded before the run, and still in the decoder when it gives up after
too many damaged packets) must decode in any order, and frames 53-200 must fail. In a 300-frame ProRes MOV with packets 10-74 and 76 damaged (a run of more than 64
packets), frames 11-75 must fail with 1 and with 8 decoder threads (with frame threads, the
packets after the run were already sent when the error of the 65th damaged packet came back).
In a 12 s H.264 Matroska clip with a GOP of 100 and B-frames, where 200 bytes at offset 8 of the
packets 50-99, 50-113, 80-119 or 120-190 are overwritten with random bytes (`perl`, seeded; the
damage also hits the Matroska block headers, which gives keyframe flags to damaged packets, and
damaged packets are parsed as H.264 parameter sets), the frames that the reader decoded before
damaged packets were skipped (1-48 and 101-300, 1-48 and 201-300, 1-78 and 201-300, 1-118 and
201-300) must give exactly the images of the clean file (`--reference`), sequentially, in reverse
order, in a random order, with frame 120 then frame 1 in a newly opened file, and each frame in
its own newly opened file, with 1 and 8 threads; the same without cues (a stream copy written to
a pipe: the Matroska index is then only built from the blocks read, including the damaged ones), for
the packets 50-113 and 80-119, and in MP4 (a stream copy, packets 80-119, including the IDR frame of
packet 100). Opening a Matroska file with a single keyframe, and one without cues (20 s of 160x120
noise, about 9 MB), must read at most 1 MB, and decoding frame 3 after the open at most 1.5 times
the file. With only the flags byte of the block headers of the packets 80-119 damaged (some values
turn on lacing: blocks are lost or merged), frames 1-80, 101 and 201-300 must give the clean images
in every order. In a 400-frame H.264 Matroska clip with a GOP of 5 and B-frames, with every
keyframe from packet 20 damaged (the decoder then outputs frames whose best_effort_timestamp is the
DTS of a later packet), frames 1-18 must give the clean images in every order (the others fail:
the stream ends in damage). In an AVI with MPEG-4 B-frames (the reference frames have no PTS) with
packets 60-62 damaged, frames 1-59 and 73-200 must give the clean images in every order. Clean
48-frame VP9 clips (issue #159; 256x160, GOP 12, `libvpx-vp9` in 2 passes, since libvpx only makes
alt-ref frames in 2 passes), in WebM (Matroska is the same demuxer), in 8 and 10 bits, with alt-ref frames (superframes,
which the VP9 decoder splits into a hidden and a shown frame) and without (`-auto-alt-ref 0`), and an
AV1 clip (`libaom-av1`), must give exactly the images of their lossless copy (FFV1, or lossless VP9
for 10 bits, which the reader decodes to 8 bits), decoded by the ffmpeg CLI with 1 thread (`--reference`), in every order, with 1, 4 and 8 decoder threads: with frame
threads, the VP9 decoder refuses a packet with AVERROR(EAGAIN) after a superframe, and the reader lost
it when the drain gave the requested frame. In all-intra H.264
(`-g 1`, 120 frames) with every other packet from packet 20 damaged, every frame must decode
(the damaged ones show the previous frame), and decoding every frame sequentially, and in reverse
order, must read at most 6 times the file. Intra-only codecs that the reader finds from the codec descriptor
(`AV_CODEC_PROP_INTRA_ONLY`; before, only ProRes, DNxHD, MJPEG, PNG, DPX, TGA and TIFF were known):
v210 in MOV, rawvideo, HuffYUV and JPEG-LS in AVI, JPEG 2000 in Matroska and Hap in MOV, 48 frames
with packets 10-12 and 30 damaged, must give the clean images for the other frames in every order,
with 1 and 8 threads, and a truncated v210 MOV (faststart, cut in frame 16) must fail from frame 16, as
ProRes and MJPEG. In the JPEG 2000 clip, a damaged packet that the decoder accepts without flagging its frame must give
the same image with 1 and 8 threads: the buffers of intra-only decoders are filled with black first, and its undecoded
area is black instead of what the recycled buffer held
([#435](https://github.com/NatronGitHub/openfx-io/issues/435)). An MPEG-TS with a continuity counter error (a packet flagged
as corrupt, but not at the end of the file) must decode every frame, with 1 and 8 threads.
Matroska and WebM store timestamps in milliseconds: at 24 fps the third frame is at
83 ms, which `Stream::ptsToFrame()` must round to frame 2 (it used to truncate it to
frame 1, so that every third frame could not be decoded), and the movie duration
(1667 ms for 40 frames) must not count a 41st frame. Clips whose encoder is missing
from the `ffmpeg` CLI are skipped, each with a `SKIPPED: ` line (also printed by the harness when it exits with status 77),
and the last line gives their number: `ALL READ-PATH TESTS PASSED (N sections not run)`, or
`READ-PATH TESTS FAILED (N sections not run)`. `FFMPEG_READ_TEST_KEEP=dir` keeps the clips.
Each run of `ffmpeg`, `ffprobe` or the harness may take at most `FFMPEG_READ_TEST_COMMAND_TIMEOUT` seconds (a whole
number, 300 by default; 0: no limit; anything else is an error, exit status 2), with `timeout(1)`; one that takes
longer is killed, named with its arguments in a `TIMEOUT: ` line, at once and again at the end, and fails the run.
A watchdog also ends the hangs that `timeout(1)` doesn't end, and those of the script itself: when no command has
started or ended for 60 s more than the limit, it prints a `TIMEOUT: ` line that names the last command. If that
command is still running, the watchdog kills it with its processes (`taskkill /T` on MS Windows, elsewhere through
`pgrep -P`), which also gives the ordinary `TIMEOUT` line, and the run goes on; if nothing changes in the next 60 s,
the watchdog kills the script and its processes. If the command had exited, or none was running, it kills the script
and its processes at once.
Without a `timeout(1)` that takes `--foreground`, `-k` and `-s` (GNU coreutils, as in MSYS2, and macOS's do), a
`NOTE: ` line says so and the commands run without a limit.
With `FFMPEG_READ_TEST_STRICT=1` (CI, #198), a skipped section fails the run, with a
`FAIL: unexpected skip (FFMPEG_READ_TEST_STRICT=1): <reason>` line, unless its reason (the text after `SKIPPED: `)
matches `FFMPEG_READ_TEST_EXPECTED_SKIPS`, a bash extended regular expression (each CI job lists the skips of its
FFmpeg, e.g. `'^no hap encoder'` on MS Windows). A section that the harness skips (exit status 77) has the reason
`no decoder in the linked libavcodec: <clip>`. An invalid expression is an error (exit status 2); one that never
matches is allowed silently. Off by default, so that a minimal `ffmpeg` CLI still runs the rest.
`test-ffmpeg-strict` ([`ffmpeg_read_strict_test.sh`](ffmpeg_read_strict_test.sh))
checks the strict mode in a few seconds, with `ffmpeg`, `ffprobe` and harness stubs that make every section skip (one
through the harness's exit status 77): the run must pass by default with at least today's number of skipped sections
(so that a section that skips without a `SKIPPED` line is caught), fail with `FFMPEG_READ_TEST_STRICT=1` (one `FAIL`
line per skip), pass when every reason is expected, fail the others when only the harness's is, and stop on an
invalid expression. It also runs each part: together, they must skip as many sections as the whole run (so a section
that skips under the stubs, i.e. all but the checks that need no clip, is caught if it is outside the parts, where it
would run in every part, or in a part whose name CMake does not read), and an unknown part, or a
`FFMPEG_READ_TEST_COMMAND_TIMEOUT` that is not a number of seconds, is an error. Its runs set no time limit per
command (`FFMPEG_READ_TEST_COMMAND_TIMEOUT=0`): the stubs can't hang.
`test-ffmpeg-leaks-asan` ([`run_ffmpeg_leak_test.sh`](run_ffmpeg_leak_test.sh),
[#519](https://github.com/NatronGitHub/openfx-io/issues/519); with `IO_TESTS_SANITIZERS`, on Linux only: Apple clang's
AddressSanitizer has no LeakSanitizer, and MinGW has no sanitizer runtime) runs `ffmpeg_read_test_asan`, the harness
built with AddressSanitizer, with `ASAN_OPTIONS=detect_leaks=1` (the other ASan tests turn leaks off): an MPEG-1 PS
without B-frames (240 frames), read in order and after seeks, whose packets go through the lookahead of the #481
correction. It fails on the packet leak that #515 fixed (every packet read by `readDecodePacket()`).
Y'CbCr matrix and range (`check_color`): clips of a constant Y'CbCr color (Y' 120, Cb 80,
Cr 200, written as raw yuv444p bytes with `perl`, in lossless H.264 with the tags in the
VUI, and in 10-bit FFV1 in Matroska with the tags in the container only), tagged bt709,
bt470bg, smpte170m, bt2020nc, fcc and smpte240m, in video and full range, and untagged
(64x48 and 1280x720), must decode to the RGB computed by the script from the Kr and Kb of
the matrix (ITU-T H.273) and from the range, not with FFmpeg (each clip is first checked to
decode to the samples it was encoded from): Auto uses the tags, else Rec. 601 below 720
lines and Rec. 709 from 720 lines, in video range, and `--matrix`/`--range` override them.
The default colorspace of ProRes, as the info line of `ffmpeg_read_test` shows it (`FFmpegFile::getColorspace()`, which
ReadFFmpeg does not use; `check_colorspace`, [#341](https://github.com/NatronGitHub/openfx-io/issues/341)):
ProRes 4444 tagged bt709 and ProRes 422 tagged linear must report the colorspace of their transfer characteristic
(`rec709`, `linear`), which they ignored (Gamma 1.8 and Gamma 2.2), and untagged ones keep QuickTime's Gamma 1.8 (4444)
and Gamma 2.2 (422). The timecode of the first frame (`check_timecode`,
[#206](https://github.com/NatronGitHub/openfx-io/issues/206), the `timecode=` of the info line of `ffmpeg_read_test`,
`-` if none): MOV (the tmcd track, which the demuxer gives to the video stream), drop-frame MOV at 29.97 fps
(`00:59:59;28`), Matroska (a TIMECODE tag of the file) and MXF (the file) written by the ffmpeg CLI with `-timecode`
must give their timecode, and a MOV without one none. The MOV timecode is also read through a harness whose output
lines end with CR LF, as on the pty of lldb, where `check_info` kept the carriage return in the value, so that the
timecode checks failed when the harness ran under lldb ([#571](https://github.com/NatronGitHub/openfx-io/issues/571)).

Note on the `frameToPts` fix: the harness shows the reader is frame-accurate
with and without that fix (a mis-targeted seek is recovered by the forward scan in
`demuxAndDecode`, which uses the correct `ptsToFrame`). So that bug does not cause
wrong frames; the fix stands on correctness-of-intent and repairing the
divide-by-zero guard. No performance claim is made.

#### Field-coded H.264 test files

No encoder of the ffmpeg CLI writes field-coded (PAFF) H.264, so `make_paff_ramp.sh OUTDIR` makes the three files of
the PAFF checks with the H.264 reference encoder ([JM](https://vcgit.hhi.fraunhofer.de/jvet/JM), fetched with git at a
pinned commit, which git checks by content, and built with the C compiler): `paff_ramp.h264` (40 frames of the gray
ramp, I and P fields), `paff_ramp_b.h264` (the same with B fields) and `paff_iref.h264` (120 frames whose I frames'
second fields reference earlier fields). It takes about a minute, and needs https access to vcgit.hhi.fraunhofer.de.
test-ffmpeg-read-paff finds them in `IO_TEST_PAFF_DIR` (ctest sets it to the CMake cache variable of the same name, by default
`paff-assets` in the tests build directory); without them, the PAFF checks are skipped (a `SKIPPED:` line each, which
`FFMPEG_READ_TEST_STRICT=1` fails). CI makes them before ctest, cached by the hash of the script (which holds the JM
commit), and makes them again in weekly and dispatched runs; if that step fails, the other tests still run, and
test-ffmpeg-read-paff fails on the skips:

```
bash tests/make_paff_ramp.sh build/tests/paff-assets
ctest --test-dir build -R '^test-ffmpeg-read-paff$'
```

The structure of the files (field pictures, picture types, reference counts) comes from the encoder's configuration,
and the checks compare the reader with the frames that the ffmpeg CLI decodes, so they hold on any build of JM (checked
with files encoded at other quantizers). The script also checks what the checks rely on, whatever the bytes: the ramps
have 80 packets (two fields per frame), and the I frame 15 of `paff_iref.h264` decodes to another frame from itself
than in order (its second field references earlier fields, the bug of the restart check), so that each check still
fails on the bug it guards. JM's mode decisions use floating point: the files are known byte for byte on macOS arm64
(Apple clang 21, FFmpeg 9.0.2), where the script fails on a SHA-256 that differs by default; elsewhere, and in CI, it
only reports it (`PAFF_CHECKSUMS=strict` or `report` forces either). FFmpeg FATE's `CVFI1_Sony_D.jsv`, used before to
reproduce #336 and #498, is an ITU-T H.264.1 conformance bitstream for which we found no licence that allows
redistributing it ([Natron Maintainer Guide, Tests](https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#tests):
such a sample isn't used).

### 4. `io-hostdemo` — every plug-in of the installed bundle, rendered by openfx's Python host

A ctest test of the CMake build, with `-DIO_HOSTDEMO_TESTS=ON` (CI turns it on),
which builds openfx's Python host from the `openfx` submodule: the ofxh module (`openfx/HostSupport/python`,
`OFX_PYTHON_BINDINGS`, with HostSupport, which needs the system expat, and with Python >= 3.10,
[nanobind](https://github.com/wjakob/nanobind) and [NumPy](https://numpy.org); `-DPython_EXECUTABLE=...` chooses the
Python). The test runs its hostDemo command line, `python -m ofxhost.hostdemo` (openfx's
`HostSupport/examples/python/hostdemo-inprocess`, with `OFXHOST_PYTHON` and `PYTHONPATH` set by ctest), which takes
the same arguments as openfx's C++ `hostDemo` and writes the same images and `--report` fields (#261). It runs after
`cmake --install`, on the installed bundle (it is skipped if the bundle is not installed):

```sh
cmake -S . -B build -G Ninja -DIO_HOSTDEMO_TESTS=ON -DPython_EXECUTABLE=/opt/local/bin/python3.11 \
  -DCMAKE_INSTALL_PREFIX=$PWD -DPLUGIN_INSTALLDIR=Bundle ...
cmake --build build -j4 && cmake --install build
ctest --test-dir build -R io-hostdemo --output-on-failure
# or directly:
OFXHOST_PYTHON=/opt/local/bin/python3.11 PYTHONPATH=$PWD/build/openfx/HostSupport/python \
  tests/hostdemo/run.sh openfx/HostSupport/examples/python/hostdemo-inprocess Bundle/IO.ofx.bundle \
  build/io_verify_plugin_loads /tmp/hostdemo
```

`run.sh` also runs with openfx's C++ `hostDemo` as its first argument (built with `-DBUILD_EXAMPLE_HOSTS=ON` and
`cmake --build build --target hostDemo`), as ctest `io-hostdemo-ofx11` does.

`io-hostdemo-ofx14` runs the same tests with `--ofx14` (`HOSTDEMO_ARGS=--ofx14`, work directory
`build/hostdemo-ofx14`), a host that implements only OFX 1.4: only the OFX 1.4 host properties and suites (no
DrawSuite, plane suite V2 or Vegas suites), no `OfxSetHost`, no StrChoice or Bytes params, no
`kOfxParamPropChoiceEnum` on Choice params, no `kOfxImageClipPropFormat` on clips, and one view (its output files are
`<prefix>.<t>.ppm`, without the `l`/`r` suffix). Readers, writers and filters must work there as in the default host.

`io-hostdemo-ofx11` ([#478](https://github.com/NatronGitHub/openfx-io/issues/478)) runs them with openfx's C++
`hostDemo` (`IO_HOSTDEMO_TESTS` turns on `BUILD_EXAMPLE_HOSTS`; the Python host has no OFX 1.1 profile) and `--ofx11`
(work directory `build/hostdemo-ofx11`): a host that imitates an OFX 1.1 host such as VEGAS Pro, with only the OFX 1.1
host properties and suites, no interact suite, no tiles, no multiple resolutions, no overlays, byte and float depths,
a single clip PAR, no `kOfxImageEffectInstancePropSequentialRender`, no normalised defaults, no
`kOfxParamPropChoiceEnum` on Choice params, no `kOfxImageClipPropFormat` on clips, and one view. Every
plug-in must work there too. In a host without multiple resolutions, the RoDs, images and project sizes "are exactly
the same, always" (`ofxProcessingArch.rst`): HostSupport replaces each RoD with the project extent at the origin
(`getSingleResolutionFrame()`), so the EXR data and display window tests check that RoD (hostDemo's PAL frame,
720x576) instead of the files' windows. There, where the readers put an offset or cropped data window inside the frame
is only compared between ReadEXR and ReadOIIO, which both go through GenericReader; the other two runs check it.

`hostdemo/run.sh` lists the plug-ins of the bundle with `io_verify_plugin_loads`, and renders each one with
`hostDemo` (frames 0 and 1, two views, default parameters, `OCIO=tests/test.ocio`, on hostDemo's PAL SD input: at
time t, the left view is red and the right view cyan, at grey level t, so both are black at t=0):

* the writers, in the general context, write `image.png` (WritePNG), `image.exr` and `half.exr` (WriteEXR, 32-bit
  float and 16-bit half), `image.pfm` (WritePFM), `image.tif` and `image.jpg` (WriteOIIO) and `movie.mov`
  (WriteFFmpeg), which must exist and be non-empty. A still image file holds the last render (t=1, right view: cyan),
  the movie one frame per time (the left view, red);
* the readers, in the general context, read them back: ReadPNG, ReadEXR, ReadPFM, ReadOIIO (TIFF, JPEG, PNG, EXR) and
  ReadFFmpeg (MOV, its frames 1 and 2). No test file is committed. Their images are compared with those the writer
  rendered (`hostdemo/compare.py`, on hostDemo's `--report` files): each render of the reader must have the writer's
  bounds and component means, within 0.001 for the lossless formats (PNG, TIFF, EXR, PFM) and 0.03 for JPEG and MOV,
  the lossless ones also the same CRC-32 of the image (which catches flipped, mirrored or shifted images), and no
  pixel may be left unwritten (NaN). Since the two views and the two times differ, this also catches swapped or
  missing channels, black images, and the wrong movie frame;
* the filters (filter context): the OCIO plug-ins, OIIOText, OIIOResize, SeExpr, SeExprSimple, SeGrain, SeNoise and
  RunScript, with default parameters, except where defaults can't render: OCIOFileTransform gets an identity 1D
  LUT (it has no default file), and SeExpr, SeExprSimple (in hosts other than Natron) and RunScript get
  `validate=1` (they don't render a script that was not validated; RunScript's default script does nothing).
  OIIOText needs one of OpenImageIO's default fonts (DroidSans, cour, Courier New or FreeMono; on Ubuntu:
  `fonts-freefont-ttf`).

A plug-in fails on any load, describe, instance or render error (hostDemo's exit status), on a crash, on an error
message from the plug-in (`OfxMessageError`, `OfxMessageFatal`), if an output frame is missing, if a writer's file is
missing or empty (and then the reader of that file fails too), if a reader's images differ from its writer's, or on a
timeout: `HOSTDEMO_TIMEOUT` (120 s) per hostDemo run, and `HOSTDEMO_TOTAL_TIMEOUT` (600 s, less than ctest's 900 s)
for all of them. A timeout tells whether the render had finished (hostDemo writes its `--report` file before it
unloads the plug-ins). Every plug-in of the bundle must have a test, or an explicit skip with its reason in the
script's `SKIPS` list (none at the moment): a new plug-in without either fails the test. Tests of plug-ins that are not
in the bundle (their libraries were not found at build time) are reported, and a bundle that is not installed skips
the test, unless `IO_HOSTDEMO_STRICT=1` (as in CI), which makes both fail. The script needs Python 3 (`PYTHON`). In
CI, the outputs (`build/hostdemo/out`) are uploaded as an artifact when the job fails.

With `-DIO_HOSTDEMO_TESTS=ON`, the CMake configuration fails if the test can't be added (no bash, no Python with
nanobind, or `BUILD_TESTING=OFF`).

ReadOIIO's RAW support (LibRaw) is not rendered here but by `test-raw-unload`, on the DNG file that
`raw_unload --write-dng` writes.

### 4b. `tests/nuke` — ReadOIIO and the reference host on multi-resolution files and one-channel files (local only)

A local pytest, not a ctest test (CI has no reference host), modelled on openfx-misc's
[tests/nuke](https://github.com/NatronGitHub/openfx-misc/tree/master/tests/nuke) (see its README for signing in). It
writes multi-resolution sample files ([`nuke/samples.py`](nuke/samples.py): pyramid TIFF files with reduced pages,
TIFF textures, a maketx texture, a multi-page TIFF whose pages halve, MIP-, RIP- and one-level tiled OpenEXR files
(from OpenImageIO and from `exrmaketiled`), a data window smaller than the display window, and 61x44 versions). It
reads each of them with the reference host's Read node and with ReadOIIO in openfx's hostDemo, at full scale and at
proxy scales 1/2 and 1/4, and compares the output bounds, the stored level that the pixels come from (each level that
the test writes has its own blue value), and the pixels ([`nuke/cases.py`](nuke/cases.py) says what the reference
does, and which differences are known or accepted: at proxy scales, ReadOIIO reads the stored MIP levels of the
MIP-mapped OpenEXR files and TIFF textures, where the reference downscales level 0, so for these cases the test
expects the stored level and compares ReadOIIO's pixels with that level as OpenImageIO reads it). It also reads files of one channel, or of a channel and alpha
(OpenEXR Y, R, G, B, A, Z and mask, grey TIFF and PNG files, a grey and alpha PNG, OpenEXR Y and A, R and A), and
compares the output components and all four channels (cases with `"channels"`). A known difference is a strict
expected failure whose reason is the maintainer's decision; the change that fixes it removes the case's `known` entry.

Not tested here: the layers that ReadOIIO offers (only subimages with their own name or view are layers). hostDemo
reports a choice param's value, not its options, so the ReadOIIO change
([#578](https://github.com/NatronGitHub/openfx-io/pull/578)) tests the layer menu with a ctest,
`test-reader-window-multiplane` ([`reader_window_test.cpp`](reader_window_test.cpp)). `cases.py` also says why SubIFD,
ICO, 32-bit float TIFF, PSD and GIF files are left out.

Requirements: a build with openfx's example hosts (`-DBUILD_EXAMPLE_HOSTS=ON`, target `hostDemo`) and the `IO`
bundle, Python 3.10 or later with OpenImageIO's module, NumPy and pytest, `maketx` and `exrmaketiled` (the cases
that need a missing tool are skipped), and the reference host, signed in (a Non-Commercial licence is enough: one process per case), which
runs through SupportExt's [`parity/refhost.py`](../SupportExt/parity/refhost.py), as in section 4c: `$REFHOST_RUN`
names a program called as `$REFHOST_RUN SCRIPT.py LOG`, which runs the script headless in the reference host's Python,
without the user's init files and plug-in path (the host's `--safe`), so that the reference has only its own knob
defaults (with a wrapper that runs only the scripts under some directories, give `--keep` one of them). Without the
Python modules, the bundle, hostDemo or `$REFHOST_RUN`, every test is skipped. With `$REFHOST_RUN` set, a reference
host that fails to render a Constant node makes every test fail, as in section 4c, so that a broken reference setup is
not a pass ([`nuke/test_conftest.py`](nuke/test_conftest.py) checks this without the reference host, in the ctest
`test-nuke-harness`, registered where the Python of the build, `Python_EXECUTABLE`, 3.10 or later, has pytest, NumPy and
OpenImageIO's module: CI's `linux` job runs it; [`nuke/test_harness.py`](nuke/test_harness.py) runs harness.py's
reference-host calls there too, through `parity/refhost.py` and a `$REFHOST_RUN` that runs the script with a stand-in
`nuke` module). On the shared Mac, inside the build slot:

```sh
REFHOST_RUN=... IO_TEST_WRAPPER=/tmp/ff9/natron-lldb.sh timeout -s TERM 1800 /tmp/ff9/natron-lldb.sh \
  /opt/local/bin/python3.11 -m pytest tests/nuke/test_reader_parity.py --io-plugin-path build/Plugins \
  --hostdemo build/openfx/HostSupport/examples/hostDemo [--keep DIR] [-n 2]
```

- `--io-plugin-path` and `--hostdemo` default to `$IO_PLUGIN_PATH` and `$HOSTDEMO_BIN`.
- `$IO_TEST_WRAPPER` is a command that runs hostDemo (e.g. `natron-lldb.sh`). It is not openfx-misc's `$HOSTDEMO`,
  which replaces hostDemo itself.
- A hostDemo run that times out gets SIGTERM, and SIGKILL only 10 s later if it still runs; a reference run gets
  `$REFHOST_TIMEOUT` (300 s per case), then `refhost.py`'s SIGTERM to the wrapper.
- hostDemo always gets [`test.ocio`](test.ocio) as `$OCIO`: its colour spaces are identities, as the reference reads
  raw.
- pytest-xdist: `-n 2` at most (two reference sessions at once); more is refused.
- `--keep DIR` keeps the scripts, logs and images of each case; the samples are written again at each run.
- Tested on macOS 27 (arm64), with OpenImageIO 3.1.17 and the reference host's current release.

### 4c. `tests/nuke` — SeGrain and the reference host's Grain, by the statistics of the grain (local only)

Grain is random, so this local pytest ([`nuke/test_grain_parity.py`](nuke/test_grain_parity.py)) compares the
statistics of the grain, never its pixels. The cases ([`nuke/grain_cases.py`](nuke/grain_cases.py)) are SeGrain's 11
presets, a large grain, irregularities 0 and 2, Black, Minimum, and the alpha mask (Apply Only Through Alpha, without
and with Invert Alpha, on an input whose alpha goes from -0.5 to 1.5 across the image). Each case renders flat grey
720x576 images of a few brightness levels through SeGrain in openfx's hostDemo and through the reference host's Grain
node, at four seeds on each side, each at a frame and at the frames 1 and 16 after it (hostDemo's clips have PAL's pixel
aspect ratio, 768/720, which SeGrain applies to the grain width and the reference's Grain ignores, so SeGrain's widths
are multiplied by it): the reference with the
case's params, SeGrain with the values that
`tools/segrain_presets.py` fits to the reference's renders of those params (with SupportExt's grain fit,
[`parity/grainfit.py`](../SupportExt/parity/grainfit.py); the same script fits SeGrain's presets).
[`nuke/grain.py`](nuke/grain.py) takes the grain (the output minus the input) of each channel and level and compares
three kinds of statistics, measured and compared by SupportExt's
[`parity/grainstats.py`](../SupportExt/parity/grainstats.py):

- the histogram (the `histogram` tests): the mean in standard deviations, the standard deviation (the intensity) and
  the shape, the quantiles minus the mean, divided by the standard deviation;
- the power spectrum (the `spectrum` tests): its radial average, normalised to a sum of 1, whose centroid gives the
  grain size and whose L1 distance between the two sides gives the difference of their shapes; its integral is the
  variance, already compared by the histogram;
- the correlations (the `correlation` tests): between the channels (red and green, red and blue, green and blue), and
  between the grain of a frame and that of the frame 1 later (flicker) and 16 later (a repeat), in each channel.

Both sides scale one grain pattern by the level, so the levels check that scaling. Each case's standard tolerances are
twice its sampling spread, the largest difference between two seeds of one side. A known difference is a strict expected
failure, and its twin, `<case>/<check>, bound`, must pass at a tolerance set just above the measured difference, so that
a difference that grows still fails (a change that brings SeGrain closer passes it). A reference defect that differs at
every channel, level and seed, by far more than a tight bound (at irregularity 0, the reference's flicker and its repeat
every 16 frames, correlations off by 0.4 to 1), is left out of the twin, which checks instead that SeGrain's own
correlations stay near 0, so that copying the defect fails. Measured with the reference host's
current release ([`nuke/grain_cases.py`](nuke/grain_cases.py) has the numbers): with the fitted params, SeGrain's
grain has the reference's intensity (within 1.4 %, but up to 4.5 % where Minimum clamps it, and with it the mean in
standard deviations) at every irregularity, and its size, the centroid of the spectrum, within 1.1 % for Kodak 5248,
5279 and irregularity 0 (2.1 % for the large grain, within its sampling spread), but 1.2 to 3.7 % off for the other
presets, 6.8 % at irregularity 2 and 2.6 % for Black at level 0, where the output is clamped: the fit matches the
reference's correlations between neighbouring pixels, not the centroid. Its histogram is symmetric where the
reference's is skewed (a longer tail above the mean), and the shape of its spectrum differs for every preset but Kodak
5248. The channels are uncorrelated on both sides. The grain of one frame and that of the next are anticorrelated on
both sides, but more in the reference, the more so the lower the irregularity (-0.06 against -0.04 at irregularity 0.6,
-0.15 to -0.22 against 0 to -0.03 at 0.3); 16 frames apart they are uncorrelated on both sides, but at irregularity 0,
where the reference's grain flickers (-0.37) and repeats every 16 frames, defects that SeGrain doesn't copy. These
differences come from SeExpr's noise, which SeGrain keeps: they are accepted under option (c) of
[#653](https://github.com/NatronGitHub/openfx-io/issues/653), where SeGrain keeps SeExpr's noise, its presets are fitted
to the reference's grain, and the other shape (the skew) is accepted. Through the alpha mask, the grain fades in the
same way on both sides, and the alpha-mask cases differ only by that skew. SeGrain's Correlation has no knob in the
reference, so no case changes it: the "Digital Noise" case is that preset at Correlation 0 with its fitted intensity,
not SeGrain 2's preset, which sets Correlation 1 and makes up for the weaker mix with its intensity (test-seexpr).

[`nuke/grain_probe.py`](nuke/grain_probe.py), not a test, measures on the reference's renders what SeGrain 2 takes
from its Grain beyond the knob values of its Grain2.gizmo: the weight of its alpha mask, the sampling at the pixel
(the grain is 0 at the lattice points), and the order of the rotations (a lattice period along the rotated z axis is
a whole-pixel shift for Rx(-a) Ry(-a) only, measured by grainstats' pair correlation). It runs on its own, with
`$REFHOST_RUN` set, and ends with `PASS` when each measurement is as expected. Give it a new work directory under
`/tmp/ff9` (as the other local tests' work directories, so that the reference host and the EXR files stay out of
`~/Documents`):
`python3 tests/nuke/grain_probe.py "$(mktemp -d /tmp/ff9/grain_probe.XXXXXX)"`. What the reference does with an RGB
input and the mask on is printed for information only.

SeGrain's presets (`gPresets` in `SeExpr/SeGrain.cpp`) and the cases' params (`_FITTED` in
[`nuke/grain_cases.py`](nuke/grain_cases.py)) come from one command, not a test, which renders the reference's Grain at
the original values (1920x1080, eight seeds, at level 1: with Black 0 the grain at another level is the same pattern
scaled) and fits SeGrain's sizes and intensities to its grain on SeGrain's noise, with no blur and no mix (the fit
reports a blur and its flags, and the sizes along x and y), in under 2 minutes and about 2.6 GB of renders:
`REFHOST_RUN=... python3 tools/segrain_presets.py --work "$(mktemp -d /tmp/ff9/segrain_fit.XXXXXX)" --cases` (a
`$REFHOST_RUN` with a timeout of its own must allow the script's `REFERENCE_TIMEOUT`). It prints the rows of `gPresets`
and the lines of `_FITTED`, and writes the whole fit to `fit.json` in the work directory.

Requirements: as section 4b, with the reference host through `$REFHOST_RUN` (all the cases in one process). Without
`$REFHOST_RUN`, the bundle or hostDemo, every test is skipped; with `$REFHOST_RUN` set, a reference host that fails
makes every test fail, as in section 4b, and a render with a NaN or an infinite value fails its case.

```sh
REFHOST_RUN=... /opt/local/bin/python3.11 -m pytest tests/nuke/test_grain_parity.py --io-plugin-path build/Plugins \
  --hostdemo build/openfx/HostSupport/examples/hostDemo [--keep DIR]
```

`--keep DIR` keeps the reference's script, its log, the images and each case's `statistics.json`.

### 4d. `tests/nuke` — the OCIO plug-ins and the reference host's OCIO nodes (local only)

This local pytest ([`nuke/test_ocio_parity.py`](nuke/test_ocio_parity.py)) renders one row of pixels through each OCIO
plug-in, at its latest major version, and through the reference host's node of the same name, with the same OCIO
configuration and params, and compares the output pixels. The row ([`nuke/ocio.py`](nuke/ocio.py), `INPUT`) has a grey
ramp from -1 to 16, colour patches, a large and a negative colour, alphas from -0.5 to 2, and infinite and NaN values in
the colour and in alpha. The cases ([`nuke/ocio_cases.py`](nuke/ocio_cases.py)) cover OCIOColorSpace (conversions
between colourspaces and roles, the inverse, (Un)premult and its Invert, an identity with (Un)premult, Mix, a mask ramp,
context variables, an unknown colourspace), OCIODisplay (an ACES 2.0 view, gain and gamma, the R, A and Luminance
channel views, an un-tone-mapped view, a context variable, the defaults), OCIOCDLTransform (values, the inverse, .cc and
.ccc files), OCIOFileTransform (1D and 3D LUTs with each interpolation param value, their inverses, a .ccc file),
OCIOLogConvert, OCIOLookTransform (a look, its inverse, look combinations with `-` and the `|` fallback, a context
variable, a missing look file and an unknown look, the defaults) and OCIONamedTransform, with three configurations: the
reference host's ACES 2.0 cg configuration and its nuke-default configuration (found in its installation by the
reference script, without assuming the install layout: in the `plugins/OCIOConfigs/configs` that the reference's docs
give, in the macOS bundle's `Contents/Resources/OCIOConfigs/configs`, then in any `OCIOConfigs/configs` at most 4 levels
below its executable's directory, failing with the paths it tried; our side reads the same files), and `ctx.ocio`, a
small configuration written by the test with its LUT and CDL files, for context variables, looks and displays.
OpenColorIO 2 renders a LUT's nearest interpolation as linear and a 3D LUT's best as tetrahedral, on both sides (the
OpenColorIO v2.6.0 source, `src/OpenColorIO/ops/lut1d/Lut1DOpData.cpp:223` and
`src/OpenColorIO/ops/lut3d/Lut3DOpData.cpp:293-301`), so those cases check that the param is accepted, not that the
interpolation differs.

Our side runs `ocio_parity_render` ([`nuke/ocio_parity_render.cpp`](nuke/ocio_parity_render.cpp), built by
`tests/CMakeLists.txt` with the other test programs, in `build/tests`), which links the OCIO plug-in sources with the
tests' in-process host ([`ofx_test_host.h`](ofx_test_host.h)) and gets the configuration as `$OCIO`. The reference reads
the row with a raw Read node and samples each node at the pixel centres, in batches of 7 cases per process (a
Non-Commercial session allows 10 nodes; the cases that must fail get batches of their own, since the reference renders
black the nodes made after one that fails). Each case has two tests, `rgb` and `alpha`, within the standard tolerance,
1e-5 relative above 1 (the two sides use different OpenColorIO libraries, 2.4.2 in the reference host; the cases that
match differ by less than 4e-6); a case that must fail checks only that both sides fail (`error`). A known difference
is a strict expected failure, and its twin, `<case>/<check>, bound`, must pass at the bound set just above the
measured deviation (a count of values allowed past the standard tolerance, each within a looser one, and the pixels
left out where one side is NaN or about 1e16 against 0). A NaN fails, unless the source pixel has a NaN in the compared
channels or the case lists the pixel, with its reason, where both sides give NaN (e.g. the CDL of an infinite red).
Measured on macOS arm64 with the reference host's current release:

- Mix: where the conversion gives a NaN, the reference keeps it, the plug-ins give 0;
- OCIODisplay: the reference clamps its output to 0 where it is negative or NaN, and its A channel view shows 0 at the
  first pixel of the row whatever its value (a black-box run of a row and its reverse), 0 where the alpha is negative
  or NaN, and 0 where the red is infinite or NaN (ours NaN); its Matte overlay view also shows 0 at the first pixel
  (`d_matte`);
- OCIODisplay's inverse (`d_inv`): at and above the display's peak, the reference gives about 127.9997 and the
  plug-in 127.947 to 128.015, the values of their libraries (the reference's bundled PyOpenColorIO 2.4.2 and
  OpenColorIO 2.6.0, run black box outside the nodes), within 4.2e-4.

The reference's features that the plug-ins follow from its docs (OCIODisplay's invert, saturation and Matte overlay
view, the working space of OCIOCDLTransform and OCIOFileTransform, OCIOLookTransform's ignore errors: the cases
`d_inv`, `d_sat`, `d_matte`, `cdl_ws`, `ft_ws` and `lt_ignore_errors`) otherwise match; the saturation's alpha is NaN
on both sides where the red is infinite or NaN (a 4x4 matrix), and so is the Matte overlay's colour where the alpha is
NaN. The plug-ins' own params that the reference lacks (the OCIO Config File param, OCIODisplay's (Un)premult) are not tested
here.

Requirements: the test programs (`ocio_parity_render`), OpenImageIO's Python module and NumPy, pytest, and the reference
host through `$REFHOST_RUN`, as in section 4b. Without `$REFHOST_RUN` or the program, every test is skipped; with
`$REFHOST_RUN` set, a reference host that fails to render a Constant node makes every test fail
([`nuke/test_conftest.py`](nuke/test_conftest.py) checks both). A failure of one configuration's renders fails only
its cases, and a case that fails in the reference makes the later cases of its batch fail as broken, never as expected
failures. A run takes about 40 s (11 reference-host processes: the check and 10 batches).

```sh
REFHOST_RUN=... IO_TEST_WRAPPER=/tmp/ff9/natron-lldb.sh /opt/local/bin/python3.11 -m pytest \
  tests/nuke/test_ocio_parity.py --ocio-render build/tests/ocio_parity_render [--keep DIR]
```

- `--ocio-render` defaults to `$OCIO_PARITY_RENDER`; `$IO_TEST_WRAPPER` runs it, as hostDemo in section 4b.
- `--keep DIR` keeps the data files, the reference's scripts, logs and results (`ref_<config>_<batch>.json`) and our
  side's case files, logs and results (`ours_<config>.json`), in `DIR/ocio-<worker>` (with a `$REFHOST_RUN` that runs
  only the scripts under some directories, give `--keep` one of them).

### 5. FFmpeg version compile check

The FFmpeg plug-ins support [FFmpeg](https://ffmpeg.org) 8.0.1 and later (libavcodec 62.11.100, libavformat 62.3.100,
libavutil 60.8.100 and libswscale 9.1.100, the versions of the [n8.0 release](https://github.com/FFmpeg/FFmpeg/blob/n8.0/doc/APIchanges),
which 8.0.1 keeps): `FFmpeg/FFmpegFile.h` stops with an `#error` with older libraries, and the CMake configuration with an
error message. 8.0 itself has the same library versions as 8.0.1, so `FFmpegFile.h` rejects it by
its release name (`FFMPEG_VERSION`, a `static_assert`), and the plug-ins' load action fails if `av_version_info()` is
8.0 at run time. CI builds with FFmpeg 8.0.1 (Linux, [Ubuntu 26.04](https://packages.ubuntu.com/resolute/libavcodec-dev)),
8.x (macOS, MacPorts' `ffmpeg8`) and 9 (Windows). `ffmpeg_syntax_check.sh` compiles `WriteFFmpeg.cpp`, `ReadFFmpeg.cpp`,
`FFmpegFile.cpp` and `PixelFormat.cpp` with `-fsyntax-only` against the FFmpeg found by `pkg-config`, e.g. to check a given FFmpeg version
after changing the FFmpeg plug-ins. Run it from the repository root (with the submodules), with `PKG_CONFIG_PATH` set
to the FFmpeg to check, or in a container, e.g. with [podman](https://podman.io) (or docker):

```sh
# a local FFmpeg build, installed in $prefix
PKG_CONFIG_PATH=$prefix/lib/pkgconfig sh tests/ffmpeg_syntax_check.sh c++
# FFmpeg 8.0.1 on Ubuntu 26.04
podman run --rm -v "$PWD":/src:ro -w /src docker.io/library/ubuntu:26.04 sh -c '
  apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y --no-install-recommends g++ pkg-config \
    libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev &&
  sh tests/ffmpeg_syntax_check.sh g++'
```

## Files

| File | Purpose |
|------|---------|
| `ofx_test_host.h`           | Minimal in-process OFX host (suites, param values, image clips) and test helpers (`check()`, `instanceChanged()`...) shared by the test programs that link the plug-ins; its property and param suite calls lock the host's data (reads shared, writes exclusive), so that render threads may read params while the main thread sets them. |
| `ofx_test_reader.h`         | The reader instance (context descriptor, instance, output clip, and the actions that every reader test calls) from which the reader tests (`reader_hooks_test`, `reader_window_test`, `exr_read_test`, `png_corrupt_test`) derive their own `Reader`. |
| `ofx_render_test.cpp`       | Full WriteFFmpeg encode -> ReadFFmpeg decode round-trip through the plugins, and the tests of WriteOIIO, WritePFM, ReadPFM, WritePNG and GenericWriter (with a test writer). |
| `seexpr_test.cpp`           | SeExpr's frames needed, `cpixel()` domain and parameter variables at the render time, SeNoise and SeGrain with degenerate params, SeGrain 2's noise transform and alpha mask, SeGrain 1's unchanged output (`test-seexpr`, `test-seexpr-ubsan`); `seexpr_test_pre176.inc`: the frames needed before #176 for the review corpus; `seexpr_test_segrain_v1.inc`: SeGrain 1's output before #653. |
| `time_domain_test.cpp`      | The time domain of SeExpr, SeExprSimple, SeNoise and RunScript, whose non-mask inputs are all optional, in the general context and the others (`test-time-domain`, Natron#3010). |
| `reader_hooks_test.cpp`     | GenericReader's `isOutputFrameVarying()`, `getRenderTime()`, `refreshFrameBounds()`, `clipToFile()` and `getFrameBoundsAndMipmapLevel()` hooks, on test readers. |
| `sequence_parsing_utf8_test.cpp` | SequenceParsing on UTF-8 file names, the cases that SequenceParsing's own test (built as `sequence_parsing_test`) doesn't cover: 3-byte characters, `%v` of an empty view name, `%V` (`test-sequence-parsing`). With UBSan except on MS Windows, for SequenceParsing's arithmetic: UBSan can't detect #357. |
| `ocio_cdl_test.cpp`         | OCIOCDLTransform's Export and "Read from file" params; OCIOFileTransform's CCC Id param and empty File; with AddressSanitizer. |
| `ocio_processor_cache_test.cpp` | The OCIO plug-ins' processor caches: concurrent renders with an animated param, a changed config or context, Reload and purge caches, and the mask clamp of both versions (`test-ocio-processor-cache`, `test-ocio-processor-cache-tsan`). |
| `exr_read_test.cpp`         | ReadEXR (`test-exr`, `test-exr-tsan`, `test-exr-ubsan`, `test-exr-tsan-debug`, `test-exr-multiplanar`, `-tsan`, `-ubsan`, `bench-exr`): pixels, windows, UINT, luminance/chroma, a truncated file, concurrent renders, layers and views (the same planes as ReadOIIO, `--multiplanar`), and timings. |
| `reader_window_test.cpp`    | ReadOIIO, ReadPFM and ReadPNG (`test-reader-window`): narrow render windows, windows out of the RoD, render scale 1/2, scales that are not a power of two (#194), PNG offsets near the int limits at scales 1/2 and 1/4, rewritten files, with ASan, UBSan (signed-integer-overflow) and guard pages. |
| `oiio_layer_menu_test.cpp`  | ReadOIIO's output-layer menu, rebuilt by file changes on the main thread while 4 threads render one instance and call isIdentity, in a Natron-like host (`test-oiio-layer-menu`, `test-oiio-layer-menu-tsan`, #298); the subimages that are layers (#563); the parts of a stereo EXR file, one layer in both views, and the options that Natron 2.5.0 saved for them. |
| `oiio_ocio_reload_test.cpp` | ReadOIIO renders on one thread while the main thread sets its OCIO config file param, again and again, to `$OCIO` and to a missing file: the persistent warning of each render must use the render's copy of the config (`GenericOCIO::getConfig()`), not the main thread's (`test-oiio-ocio-reload`, `test-oiio-ocio-reload-tsan`). |
| `oiio_one_channel_test.cpp` | ReadOIIO's output components, pixels (as guessed, as RGBA and as Alpha) and Output Layer menu for files of one channel and of a channel and alpha: OpenEXR Y, R, G, B, A, alpha, Z and mask, grey TIFF, 8- and 16-bit PNG, JPEG, PGM and PBM, grey and alpha PNG and OpenEXR, R and A OpenEXR; a one-channel layer next to another layer (OpenEXR Y and Z, R and Z); grey and grey-and-alpha TIFF files whose PhotometricInterpretation is MinIsWhite, in 8, 16 and 32 bits and float; in a Natron-like host, a layer picked in the Output Layer menu (depth.Z: RGB), a two-channel layer without alpha read as RGBA and into Alpha (uv: (u, v, 0, 1) and 1) and Reads restored from a Natron 2.5.0 project ("Color.Alpha" and Alpha: RGB for a Y file, unchanged for an alpha file or after a file change; "depth.RGBAZ", a layer of 5 channels: depth.RGBA, its first 4) (`test-oiio-one-channel`, `test-oiio-one-channel-multiplane`). |
| `oiio_colorspace_test.cpp` | ReadOIIO's Input Colorspace, warning and pixels for files whose oiio:ColorSpace is a Color Interop ID, in OCIO's built-in config (names and aliases), a copy of it without aliases (Color Interop IDs), the built-in studio config for OCIO 2.1 and the ACES 1.2 config (`IO_TESTS_ACES_1_2_CONFIG` or `IO_TESTS_ACES_1_2_DOWNLOAD`, else a `SKIP:` line) (IdentifyBuiltinColorSpace()), and tests/test.ocio (no equivalent: the warning; no pixel check, its colorspaces are identities); OpenEXR files written with OpenEXR (colorInteropID and oiio:ColorSpace, read by OpenImageIO 3 and 2.5), and Ultra HDR JPEG files when OpenImageIO writes them and reads their colorspace back, else a `SKIP:` line (`OIIO_COLORSPACE_REQUIRE_UHDR=1` makes it a failure, as in the linux-natron job, whose SDK's OpenImageIO has libuhdr) (`test-oiio-colorspace`, #644, #685). |
| `png_corrupt_test.cpp`      | ReadPNG and WritePNG on libpng errors (`test-png-corrupt`): corrupt and truncated PNG files, an image too wide for libpng, an oFFs offset out of range, text chunk labels, an 8 TB image, with ASan, UBSan (signed overflow) and a leak check. |
| `nuke/*.py`, `nuke/pytest.ini` | ReadOIIO and the reference host on multi-resolution and one-channel files: samples, cases, harness and tests (a local pytest, section 4b); SeGrain and the reference host's Grain by the statistics of the grain: `grain.py`, `grain_cases.py`, `test_grain_parity.py` (section 4c); the OCIO plug-ins and the reference host's OCIO nodes: `ocio.py`, `ocio_cases.py`, `test_ocio_parity.py` and the render program `ocio_parity_render.cpp` (section 4d); `test_conftest.py`: with `$REFHOST_RUN` set, a reference host that can't render fails the reader and OCIO parity tests (sections 4b and 4d); `test_ocio.py`: `ocio.py`'s search for the reference's configurations, on fake installations (section 4d). |
| `hostdemo/reader_window.cpp`, `hostdemo/reader_window.sh` | The readers' render windows in a host built on HostSupport (ctest `io-reader-window`, or `test-reader-window-host` without `IO_HOSTDEMO_TESTS`). |
| `oiio_edge_test.cpp`        | OIIOResize and OIIOText with degenerate inputs and images they can't render, OIIOResize's size set before the Source is connected (`test-oiio-edge`). |
| `oiio_threadpool_test.cpp`  | OpenImageIO's thread pool, started and stopped by the OIIO plug-ins' instances, loads and unloads, also from several threads (`test-oiio-threads`, `test-oiio-threads-tsan`, #118, #250, #256). |
| `ocio_gl_render_test.cpp`   | The OCIO plug-ins' OpenGL render compared with their CPU render, in an offscreen OpenGL context, with an OpenGL render suite that loads float textures (`test-ocio-gl-render-glctx`, #753). |
| `offscreen_gl_context.h`, `offscreen_gl_context.cpp` | The offscreen OpenGL context of the tests that draw: CGL's software renderer on macOS, EGL on Mesa's llvmpipe elsewhere (`test-ofx14-overlays-glctx`, `test-ofx14-full-overlays-glctx`, `test-ocio-gl-render-glctx`). |
| `ocio_features_test.cpp`, `ocio_features.ocio` | The reference host's features that the OCIO plug-ins follow: OCIODisplay's Saturation, Direction Inverse and Matte overlay, the Working Space, OCIOLookTransform's Ignore Errors (`test-ocio-features`, #766); the config is also that of `test-ocio-gl-render-glctx`. |
| `ocio_plugin_base_test.cpp` | The OCIO plug-ins' shared render and messages: the alpha of versions 1 and 2 (#723), a config error kept after a param change (#728), the (un)premult rule (#765) (`test-ocio-plugin-base`). |
| `ocio_default_test.cpp`, `ocio_default/` | The colorspaces, display and view of a new OCIO node, versions 1 and 2, with configs with and without the roles `scene_linear`, `reference` and `default` (`test-ocio-default-*`, #720). |
| `v2-monitor.ocio`           | OpenColorIO 2 config with `v2.ocio`'s display, monitor, but not its view Film (`test-ocio-v2-not-natron`). |
| `v1.ocio`, `skew.spimtx`    | OpenColorIO version 1 config whose transforms are a cross-channel matrix, and the same matrix as a file (`test-ocio-plugin-base`). |
| `ocio_static_params_test.cpp` | The OCIO colorspace params and the like don't animate (#544): descriptors, keys of an old project, menus, Swap Colorspaces, with a Natron-like param suite (`test-ocio-static-params`). |
| `ofx14_host_test.cpp`       | Every plug-in in an OFX 1.4-only host, and in the full host (`test-ofx14`, `test-ofx14-rowbytes`, `test-ofx14-choices`). |
| `runscript_output_test.cpp` | RunScript's stderr line splitting (`test-runscript`, all systems). |
| `runscript_render_test.cpp` | RunScript's render: an aborted render kills the script and its process group (#287), a render at scale 0.5 fails with an error message (#438), a short write of the script file (RLIMIT_FSIZE of 64 bytes) fails the render with "cannot write the script" instead of running the truncated script, and a script file that can't be created (RLIMIT_NOFILE) with "cannot create the script file" (`test-runscript`, POSIX only). |
| `runscript_win32_test.cpp`  | RunScript on MS Windows: quoting, program/batch/shebang launch, abort, the child's environment block sorted, WSL's bash.exe skipped by `#!bash` and rejected by its full path, also through an alias of the system directory (`System32\.`, `..`, `\\?\`, and an 8.3 name when it differs, which it does not on a standard install), which a Unix-style name skips in the PATH too (#131). The rest of #131: a line of stderr that is not valid UTF-8 is read in the OEM code page (`stderrLineToUtf8()`, and a batch file's `echo`, skipped if the OEM code page is not 437, 850 or 858), and is unchanged after `chcp 65001`; the private directory is removed with a file, a read-only file, a subdirectory and a junction that the script wrote in it, and the junction's target is kept; `removeStaleDirectories()` removes the private directory of a process that has exited, with a junction in it removed itself, and keeps a directory with an inherited DACL, a junction named `runscript<pid>_*`, the current process's directory and that of another running process (the exited process's handle is kept open until the check, so that its id is not reused) (skipped if the temporary directory has no ACLs); and each allowed Windows PowerShell 5.1 option (its shortest form, full name, `/` dash, other case) runs the script with `-File` in the real `powershell.exe`, with the arguments as literal strings, while the other options (a typo, `--name`, a Unicode dash, a missing value, a bare word, `-NoExit`, `-Version`, ...) are an error and run nothing, as is a control character (a NUL) on the shebang line. The check of the private directory after it is opened has only its normal path tested (#131): an owner mismatch and a junction in its place need a second account, and the skip on a file system without ACLs (FAT, exFAT) and the removal after a failed query need another file system or a failing system call (`test-runscript`, MS Windows only). |
| `hostdemo/exit_without_unload.cpp`, `hostdemo/exit_without_unload.sh` | A host that renders ReadOIIO, destroys the instance and exits without kOfxActionUnload (`test-exit-without-unload`, #250). |
| `dng_writer.h` | Writes a minimal uncompressed 16-bit CFA DNG file (Bayer or X-Trans), or a LinearRaw (RGB) one, that LibRaw reads (`test-raw-unload`, `test-reader-window`, `test-reader-window-raw-fringes`). |
| `hostdemo/raw_unload.cpp`, `hostdemo/raw_unload.sh` | A host that renders a DNG file with ReadOIIO (LibRaw, OpenMP), unloads the plug-ins and keeps running; the binary must be unmapped (`test-raw-unload`, #239, #264). |
| `ofx14_names.h`             | The names defined by the OFX 1.4 headers, for the OFX 1.4-only mode of `ofx_test_host.h`. |
| `oiio_layers_test.cpp`      | ReadOIIO's EXR channel name -> view/layer mapping (OpenEXR and Nuke multi-view layouts, parts named after their view), on in-memory `ImageSpec`s, also with a `multiView` that is a float[5] (#557). |
| `test.ocio`                 | Minimal OpenColorIO config for the render test (GenericOCIO needs `$OCIO`). |
| `swap.ocio`                 | OpenColorIO config where xN is N times the reference (`test-ocio-static-params`, `hostdemo/run.sh`). |
| `ofx_entrypoints_test.cpp`  | OFX C-ABI enumeration/identity unit test. |
| `ffmpeg_read_test.cpp`      | Standalone FFmpeg reader-core harness (links `FFmpegFile.cpp`). |
| `ofx_stubs.cpp`             | Minimal OFX Support stub (`getNumCPUs`) for the reader-core harness. |
| `run_ffmpeg_read_test.sh`   | Generates known clips and runs the reader harness, by part (`run_ffmpeg_read_test.sh [PART]`, ctest `test-ffmpeg-read-PART`). |
| `make_paff_ramp.sh`         | Makes the field-coded H.264 test files of test-ffmpeg-read-paff with the H.264 reference encoder (JM) (see "Field-coded H.264 test files"). |
| `make_aces_1_2_archive.py`  | Makes the ACES 1.2 config archive of test-oiio-colorspace on the test-assets release (`IO_TESTS_ACES_1_2_DOWNLOAD`), a truncated config (no `.spi3d` luts). |
| `run_ffmpeg_leak_test.sh`   | Runs the AddressSanitizer reader harness on one clip with LeakSanitizer on (`test-ffmpeg-leaks-asan`, Linux, #519). |
| `tsan.supp`                 | ThreadSanitizer suppressions of the `*-tsan` tests (`IO_TESTS_TSAN_SUPPRESSIONS`): races ordered by uninstrumented libraries, each with its reason and what it hides. |
| `tsan-libs.supp`            | ThreadSanitizer suppressions of the `*-tsan` tests against libraries built with TSan (CI's `linux-tsan`): races inside them that a newer upstream release fixes, each with the upstream fix and what it hides. |
| `ffmpeg_read_strict_test.sh` | The strict mode of `run_ffmpeg_read_test.sh` (`FFMPEG_READ_TEST_STRICT`), with `ffmpeg` stubs (`test-ffmpeg-strict`). |
| `ffmpeg_syntax_check.sh`    | Compile check of the FFmpeg plug-ins against the FFmpeg found by pkg-config (e.g. a given FFmpeg version). |
| `hostdemo/run.sh`           | Renders every plug-in of the installed bundle with a host with hostDemo's command line: openfx's Python host, `ofxhost.hostdemo` (ctest `io-hostdemo`), or the C++ hostDemo (ctest `io-hostdemo-ofx11`). |
| `verify_plugin_loads.cpp`   | Loads an `IO.ofx` with openfx's HostSupport and lists its plug-ins (ctest `io-load`, the CI load checks, `tools/compare_bundles.sh`); linked with a copy of openfx's `ofxhBinary.cpp` that uses `RTLD_NOW` instead of `RTLD_LAZY`, so that a missing symbol makes loading fail, and with `ofxhUtilities.cpp` (its `OFX::Host::logMessage()`). |
| `check_icons.cmake`         | Every plug-in of the CMake build tree's bundle has its icon, `Contents/Resources/<identifier>.png` (ctest `io-icons`). |
| `check_licences.cmake`      | The CMake build tree's bundle, and the installed one once it is installed, carry in `Contents/Resources/Licenses` the notices of the code compiled into `IO.ofx` whose licence requires them in a binary distribution: pocketfft's (BSD-3-Clause), compiled with SupportExt's grain fit for SeGrain; and the build tree's `upstream-sources.txt` has one `<name><TAB><sha256><TAB><url>` line (the format of Natron's `source-archive.sh collect -f`) for pocketfft's source (ctest `io-licences`). |
| `check_majors.cmake`        | No plug-in of the CMake build tree's bundle has a major more than 1 above its identifier's highest major in the previous release, `released-versions.txt`, and a plug-in that the release did not ship is major 1, with `io_verify_plugin_loads` (ctest `io-majors`); it warns, without failing, when the git tags have a newer `Natron-X.Y.Z` release than the file's. |
| `released-versions.txt`     | The highest major of each plug-in identifier in the previous release (its first line names it), for `check_majors.cmake`; after each release (the post-release step in the Maintainer Guide's Releases checklist), `SupportExt/tools/released_versions.py tests/released-versions.json > tests/released-versions.txt` regenerates it from the sources at the release tag. |
| `released-versions.json`    | The configuration of `SupportExt/tools/released_versions.py` for `released-versions.txt`: the header of the file, the release's `IO/Makefile` (RunScript's conditional objects included, which every OS but MS Windows built), and, for the releases built with CMake, the `.cpp` files that the top-level `CMakeLists.txt` names, outside `tests/`. |
| `hostdemo/compare.py`       | Compares a reader's images with its writer's, from hostDemo's `--report` files (for `run.sh`). |
| `hostdemo/check_report.py`  | Checks the param values and keys, and the mean of each render, in a hostDemo `--report` file (for `run.sh`). |
| `hostdemo/hang.sh`          | Writes the native stacks of a hung test program with gdb or lldb, then kills it (sourced by `run.sh`, `reader_window.sh` and `raw_unload.sh`, #244). |
| `CMakeLists.txt`            | The test programs and their runs, as ctest tests of the CMake build (`test-*`), and the `bench-exr` target. |
| `run_test.cmake`            | ctest helper: empties a work directory, then runs a test program (`test-exr`, `test-ofx14`, ...). |
| `ctest_skips.sh`            | Lists the `SKIP: `/`SKIPPED: ` lines (and, apart, the `NOTE: ` lines) of all tests of the last ctest run (`ctest_skips.sh build`), which `ctest --output-on-failure` hides, e.g. the sections of `test-ffmpeg-read-*` without their encoder; CI runs it after ctest (#309). |

## Notes / limitations

* The OFX action tests link a curated subset of the plug-ins and their dependencies (LibRaw only with
  `IO_TESTS_WITH_LIBRAW`, when the bundle has it); this is enough for the entry points. The tests that need OpenGL (`test-ocio-cdl`, `test-ofx14`,
  `test-oiio-edge`...), SeExpr (`test-seexpr`) or OpenEXR (`test-exr`) link them.
* Building the loadable `IO.ofx` and running it in a real host (Natron/Nuke) remains
  the way to test end-to-end rendering with UI; the harnesses here cover the
  library/entry-point layers without a host.
