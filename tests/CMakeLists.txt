# The tests of tests/, as ctest tests of the CMake build (add_subdirectory(tests) from the top-level CMakeLists.txt,
# with BUILD_TESTING), one ctest test per run (test-<name>[-<variant>]). They need the libraries of the plug-ins they
# link (the groups of _io_groups) and use this build's compiler, C++ standard (OFX_CXX_STANDARD) and FFmpeg
# (FFMPEG_PKG_CONFIG_PATH).
# The programs are built in build/tests, by the default target; they run there (their output files too).
#
# The build type doesn't apply to the test programs: -O0 -g for the tests that link the plug-ins, -O2 -g -Wall for the
# others, and assert() is enabled (no NDEBUG, no DEBUG).
#
# Options (IO_TESTS_WITH_LIBRAW, IO_TESTS_TIMEOUT, IO_TESTS_SANITIZERS and the tests that it adds,
# IO_TESTS_TSAN_SUPPRESSIONS, IO_TEST_PAFF_DIR, IO_TESTS_ACES_1_2_CONFIG, IO_TESTS_ACES_1_2_DOWNLOAD,
# IO_TESTS_ACES_1_2_URL and IO_TESTS_ASSETS_DIR): see tests/README.md.
# bench-exr is not a test: cmake --build <dir> --target bench-exr.
# tests/nuke is not a ctest test either: a local pytest (tests/README.md, sections 4b to 4d).

option(IO_TESTS_WITH_LIBRAW "Build ReadOIIO's RAW support in the tests that link it, when the bundle has it" ON)
option(IO_TESTS_SANITIZERS "Also build and run the ThreadSanitizer, UBSan and ASan variants of the tests" OFF)
set(IO_TESTS_ACES_1_2_CONFIG "" CACHE FILEPATH
    "The config.ocio of OpenColorIO-Configs' aces_1.2, with its luts, for test-oiio-colorspace (empty: that part skipped)")
option(IO_TESTS_ACES_1_2_DOWNLOAD
       "Without IO_TESTS_ACES_1_2_CONFIG: download the ACES 1.2 config of test-oiio-colorspace (IO_TESTS_ACES_1_2_URL)" OFF)
# the ACES 1.2 config archive of the test-assets release (tests/make_aces_1_2_archive.py) and its SHA-256, also in the
# release's SHA256SUMS
set(_io_aces12_name "ocio-aces_1.2-3af87f1")
set(_io_aces12_sha256 "b43692a254eb254dd0ab0a75fdc9fc3838307e130ba0e319970e285323738e73")
set(_io_aces12_luts 44) # the .spi1d files in its aces_1.2/luts: the name, the hash and this count change together
set(IO_TESTS_ACES_1_2_URL
    "https://github.com/NatronGitHub/openfx-io/releases/download/test-assets/${_io_aces12_name}.tar.xz" CACHE STRING
    "The URL of the ACES 1.2 config archive for IO_TESTS_ACES_1_2_DOWNLOAD (a file:// URL for a local copy)")
set(IO_TESTS_ASSETS_DIR "${CMAKE_CURRENT_BINARY_DIR}/test-assets" CACHE PATH
    "Where IO_TESTS_ACES_1_2_DOWNLOAD keeps the archive and unpacks it (shared by build directories that name the same)")

set(S "${PROJECT_SOURCE_DIR}")
set(T "${CMAKE_CURRENT_SOURCE_DIR}")
set(B "${CMAKE_CURRENT_BINARY_DIR}")

macro(_io_has _g _var)
  if(" ${_io_groups} " MATCHES " ${_g} ")
    set(${_var} ON)
  else()
    set(${_var} OFF)
  endif()
endmacro()
_io_has(FFmpeg _io_t_ffmpeg)
_io_has(OIIO _io_t_oiio)
_io_has(OCIO _io_t_ocio)
_io_has(EXR _io_t_exr)
_io_has(PNG _io_t_png)
_io_has(SeExpr _io_t_seexpr)
_io_has(RunScript _io_t_runscript)
set(_io_t_libraw OFF)
if(IO_TESTS_WITH_LIBRAW AND _io_t_oiio AND OFX_IO_WITH_LIBRAW AND TARGET PkgConfig::LIBRAW)
  set(_io_t_libraw ON)
endif()
# LibRaw built with OpenMP: its headers include <omp.h> (as for the IO target)
set(_io_libraw_openmp OFF)
if(_io_t_libraw AND "${LIBRAW_CFLAGS_OTHER};${LIBRAW_LDFLAGS_OTHER};${LIBRAW_LIBRARIES}" MATCHES "openmp|(^|;)-?l?gomp(;|$)|(^|;)-?l?omp(;|$)")
  set(_io_libraw_openmp ON)
endif()

# The build type's flags (e.g. Release's -O3 -DNDEBUG) don't apply in this directory: each program gets its own
# (io_test_program)
foreach(_c DEBUG RELEASE RELWITHDEBINFO MINSIZEREL ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
  string(TOUPPER "${_c}" _c)
  set(CMAKE_CXX_FLAGS_${_c} "")
endforeach()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# AddressSanitizer (io_test_program drops the SANITIZE flags on MS Windows: MinGW has no sanitizer runtime)
set(_io_asan -fsanitize=address -fno-omit-frame-pointer)

# UBSan's float-cast-overflow and signed-integer-overflow checks, stopping at the first error: test-writer-int-ranges
# and reader_hooks_test (#184)
set(_io_int_ubsan -fsanitize=float-cast-overflow,signed-integer-overflow
                  -fno-sanitize-recover=float-cast-overflow,signed-integer-overflow)

# the OFX C++ Support library (host-facing plug-in runtime): ofxsDrawContextOpenGL.cpp
# (DrawArgs::isOpenGLContextCurrent, used by SupportExt's OverlayDraw) loads OpenGL at run time
set(_io_ofx_support
  ${S}/openfx/Support/Library/ofxsCore.cpp ${S}/openfx/Support/Library/ofxsImageEffect.cpp
  ${S}/openfx/Support/Library/ofxsInteract.cpp ${S}/openfx/Support/Library/ofxsLog.cpp
  ${S}/openfx/Support/Library/ofxsMultiThread.cpp ${S}/openfx/Support/Library/ofxsParams.cpp
  ${S}/openfx/Support/Library/ofxsProperty.cpp ${S}/openfx/Support/Library/ofxsPropertyValidation.cpp
  ${S}/openfx/Support/Library/ofxsDrawContextOpenGL.cpp)

# the libraries of the OFX tests: OpenColorIO, OpenImageIO, FFmpeg (and OpenEXR: IOSupport/ExrThreads.cpp includes
# <IlmThreadPool.h>), the plug-ins' defines and in-repo include paths
if(_io_t_ocio AND _io_t_oiio AND _io_t_ffmpeg)
  add_library(io_tests_ofx INTERFACE)
  target_compile_definitions(io_tests_ofx INTERFACE OFX_EXTENSIONS_VEGAS OFX_EXTENSIONS_NUKE OFX_EXTENSIONS_TUTTLE
                             OFX_EXTENSIONS_NATRON OFX_IO_MT_FFMPEG OFX_IO_USING_OCIO)
  # FFmpeg's include directories as -I, before the -isystem of OpenColorIO's or OpenImageIO's prefix, which may have
  # another FFmpeg (as for the IO target)
  target_include_directories(io_tests_ofx INTERFACE
    ${FFMPEG_INCLUDE_DIRS}
    ${S}/FFmpeg ${S}/OIIO ${S}/RunScript ${S}/IOSupport ${S}/IOSupport/SequenceParsing ${S}/SupportExt
    ${S}/openfx/include ${S}/openfx/Support/include)
  target_link_libraries(io_tests_ofx INTERFACE OpenColorIO::OpenColorIO OpenImageIO::OpenImageIO PkgConfig::FFMPEG
                        $<TARGET_NAME_IF_EXISTS:OpenEXR::OpenEXR>)
  # (HAVE_OPENEXR: the tests may then read EXR headers with OpenEXR, e.g. the lineOrder of test-writeoiio-exr-features)
  if(TARGET OpenEXR::OpenEXR)
    target_compile_definitions(io_tests_ofx INTERFACE HAVE_OPENEXR)
  endif()
  if(_io_t_libraw)
    target_compile_definitions(io_tests_ofx INTERFACE OFX_IO_USING_LIBRAW)
    target_link_libraries(io_tests_ofx INTERFACE PkgConfig::LIBRAW)
  endif()
  # the ICC profile generator of WriteOIIO and WritePNG (IOSupport/ICCProfile.cpp), as in the bundle
  if(_io_icc_generator)
    target_compile_definitions(io_tests_ofx INTERFACE OFX_IO_USING_LCMS2)
    target_link_libraries(io_tests_ofx INTERFACE PkgConfig::LCMS2)
  endif()
  # WriteOIIO offers .jph when the configure-time check of OpenImageIO's .jph output passed (#732, #733), as in the
  # bundle: test-ofx14-full then expects jph among its extensions, and test-writeoiio-files writes .jph files
  if(_io_oiio_jph_output)
    target_compile_definitions(io_tests_ofx INTERFACE OFX_IO_OIIO_JPH_OUTPUT_OK)
  endif()
  # Work around a oneTBB 2023.2 exit crash on macOS (https://github.com/uxlfoundation/oneTBB/pull/1849; patched in
  # Natron's port tree by https://github.com/NatronGitHub/Natron/pull/1253: patch-onetbb-tbbmalloc-pin-macos.diff and
  # patch-onetbb-release-before-unlink.diff; remove this once oneTBB ships the fix): libtbbmalloc's dlopen() of itself,
  # which keeps it loaded, fails outside the dyld search path, and libtbb frees memory through it from a static
  # destructor at exit, after it was unloaded, in programs that link TBB (through OpenImageIO). Linking libtbbmalloc
  # keeps it loaded. Only if it is installed next to libtbb. The hosts of the bundles (io_hostdemo_program) link it too:
  # the bundle is unloaded before exit. (macOS: ld64 keeps the unreferenced library; elsewhere the linker may drop it,
  # e.g. GNU ld's --as-needed on Linux and MSYS2, and the crash was only seen on macOS.)
  if(PKG_CONFIG_FOUND)
    pkg_get_variable(_io_tbb_libdir tbb libdir)
    if(_io_tbb_libdir)
      find_library(IO_TESTS_TBBMALLOC_LIBRARY NAMES tbbmalloc PATHS "${_io_tbb_libdir}" NO_DEFAULT_PATH)
      if(IO_TESTS_TBBMALLOC_LIBRARY)
        target_link_libraries(io_tests_ofx INTERFACE "${IO_TESTS_TBBMALLOC_LIBRARY}")
      endif()
    endif()
  endif()
endif()

# io_check_no_ocio: IOSupport (GenericOCIO, GenericReader, GenericWriter, SequenceParsing), the PFM reader and writer,
# and the PNG reader and writer (when libpng is found) compiled without OFX_IO_USING_OCIO, as in a build with
# -DOFX_IO_WITH_OCIO=OFF (openfx-arena builds IOSupport so too), in a build where the IO target defines it. Not linked:
# it only catches code that uses OpenColorIO-only members outside #ifdef OFX_IO_USING_OCIO, which fails the build
# (hasInputColorspace() read _inputSpace). It covers IOSupport, PFM and PNG only: the other plug-ins' code without
# OpenColorIO is built only by a -DOFX_IO_WITH_OCIO=OFF build.
# openfx::Support gives it the OFX_EXTENSIONS_* and OFX_SUPPORTS_* definitions and the openfx include directories, as
# for the IO target (an object library links nothing, but gets the usage requirements). Built by default, so every CI
# build checks it.
if(OFX_IO_WITH_OCIO AND TARGET OpenColorIO::OpenColorIO)
  add_library(io_check_no_ocio OBJECT ${S}/PFM/ReadPFM.cpp ${S}/PFM/WritePFM.cpp)
  ioSupport_add_sources(io_check_no_ocio ALL NO_OCIO)
  target_link_libraries(io_check_no_ocio PRIVATE openfx::Support)
  if(OFX_IO_WITH_PNG AND TARGET io_png)
    # (libpng's include directories; ReadPNG and WritePNG also use SupportExt's LUT)
    target_sources(io_check_no_ocio PRIVATE ${S}/PNG/ReadPNG.cpp ${S}/PNG/WritePNG.cpp)
    supportext_add_sources(io_check_no_ocio COMPONENTS FILEOPEN LUT)
    target_link_libraries(io_check_no_ocio PRIVATE io_png)
  endif()
  set_target_properties(io_check_no_ocio PROPERTIES CXX_STANDARD ${OFX_CXX_STANDARD} CXX_STANDARD_REQUIRED ON
                        CXX_EXTENSIONS OFF)
endif()

# io_test_program(<name> [OFX] [THREADS] SOURCES <file>... [DEFINITIONS <def>...] [INCLUDES <dir>...]
#                 [SANITIZE <flag>...] [LIBS <lib>...])
# A test program, built from its sources only, each compiled with the flags of the program. OFX: one that links the
# plug-ins (_io_ofx_support, io_tests_ofx, -O0 -g); otherwise -O2 -g -Wall. THREADS: -pthread. SANITIZE: compile and
# link flags, ignored on MS Windows (MinGW has no sanitizer runtime).
function(io_test_program name)
  cmake_parse_arguments(PARSE_ARGV 1 P "OFX;THREADS" "" "SOURCES;DEFINITIONS;INCLUDES;SANITIZE;LIBS")
  if(P_OFX)
    add_executable(${name} ${P_SOURCES} ${_io_ofx_support})
    target_compile_options(${name} PRIVATE -O0 -g)
    target_link_libraries(${name} PRIVATE io_tests_ofx)
    if(_io_libraw_openmp)
      ofx_target_openmp(${name})
    endif()
  else()
    add_executable(${name} ${P_SOURCES})
    target_compile_options(${name} PRIVATE -O2 -g -Wall)
  endif()
  set_target_properties(${name} PROPERTIES CXX_STANDARD ${OFX_CXX_STANDARD} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
  target_compile_definitions(${name} PRIVATE ${P_DEFINITIONS})
  target_include_directories(${name} PRIVATE ${P_INCLUDES})
  if(P_SANITIZE AND NOT WIN32)
    target_compile_options(${name} PRIVATE ${P_SANITIZE})
    target_link_options(${name} PRIVATE ${P_SANITIZE})
  endif()
  if(P_THREADS)
    target_link_libraries(${name} PRIVATE Threads::Threads)
  endif()
  target_link_libraries(${name} PRIVATE ${P_LIBS})
  # SupportExt's grain fit (SeGrain's Analyze Sample) includes pocketfft: as the GRAINFIT component gives it to IO
  if("${S}/SupportExt/ofxsGrainFit.cpp" IN_LIST P_SOURCES)
    supportext_pocketfft(${name} NO_MULTITHREADING)
  endif()
endfunction()

# io_test(<name> [PARALLEL] [DIR <work directory>] [TIMEOUT <seconds>] [ENV <var=value>...] COMMAND <program>
#         [<arguments>...])
# A ctest test, run in build/tests. DIR: removed and created again before the run (tests/run_test.cmake), which fails
# on any non-zero exit status, so that a DIR test can't be skipped with SKIP_RETURN_CODE (77 fails too). TIMEOUT
# (default IO_TESTS_TIMEOUT): a hung test fails instead of running into the CI job's time limit. Under ctest -j, only
# the PARALLEL tests (which write only to their own temporary directory) run at the same time as other tests: the
# others share the RESOURCE_LOCK openfx-io-serial (also the tests of the top-level CMakeLists.txt), and run one at a
# time, as in a serial ctest run (several of them write the same files, e.g. the default OUT of io_render_test()).
set(IO_TESTS_TIMEOUT 1800 CACHE STRING "Time limit of each test-* ctest test, in seconds")
function(io_test name)
  cmake_parse_arguments(PARSE_ARGV 1 P "PARALLEL" "DIR;TIMEOUT" "ENV;COMMAND")
  if(NOT P_TIMEOUT)
    set(P_TIMEOUT ${IO_TESTS_TIMEOUT})
  endif()
  if(P_DIR)
    add_test(NAME ${name} COMMAND "${CMAKE_COMMAND}" "-DDIR=${P_DIR}" -P "${T}/run_test.cmake" -- ${P_COMMAND}
             WORKING_DIRECTORY "${B}")
  else()
    add_test(NAME ${name} COMMAND ${P_COMMAND} WORKING_DIRECTORY "${B}")
  endif()
  set_tests_properties(${name} PROPERTIES TIMEOUT ${P_TIMEOUT})
  if(NOT P_PARALLEL)
    set_tests_properties(${name} PROPERTIES RESOURCE_LOCK openfx-io-serial)
  endif()
  if(P_ENV)
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${P_ENV}")
  endif()
endfunction()

set(_io_ocio_env "OCIO=${T}/test.ocio")
set(_io_swap_env "OCIO=${T}/swap.ocio")
set(_io_asan_env "ASAN_OPTIONS=detect_leaks=0 $ENV{ASAN_OPTIONS}")
# the options of the ThreadSanitizer runs: stop at the first report, and the suppressions of IO_TESTS_TSAN_SUPPRESSIONS
# (default tsan.supp: the races that uninstrumented libraries order themselves; tsan-libs.supp, for libraries built
# with TSan, as in CI's linux-tsan job, #471: races inside them that a newer upstream release fixes; empty: none)
set(IO_TESTS_TSAN_SUPPRESSIONS "${T}/tsan.supp" CACHE FILEPATH
    "ThreadSanitizer suppressions file of the *-tsan tests (empty: none)")
set(_io_tsan_options "halt_on_error=1")
if(IO_TESTS_TSAN_SUPPRESSIONS)
  string(APPEND _io_tsan_options " suppressions='${IO_TESTS_TSAN_SUPPRESSIONS}'")
endif()
set(_io_tsan_env "TSAN_OPTIONS=${_io_tsan_options} $ENV{TSAN_OPTIONS}")
find_program(IO_BASH NAMES bash)

# ---- test-ffmpeg-read-*: the FFmpeg reader-core harness (FFmpegFile.cpp), on clips that the ffmpeg CLI generates
if(_io_t_ffmpeg)
  # (the sources, includes and libraries of ffmpeg_read_test, and of ffmpeg_read_test_asan below)
  set(_io_ffmpeg_read_test_args
    SOURCES ${T}/ffmpeg_read_test.cpp ${S}/FFmpeg/FFmpegFile.cpp ${S}/FFmpeg/PixelFormat.cpp ${T}/ofx_stubs.cpp
    INCLUDES ${FFMPEG_INCLUDE_DIRS} ${S}/FFmpeg ${S}/IOSupport ${S}/SupportExt ${S}/openfx/include
             ${S}/openfx/Support/include
    LIBS PkgConfig::FFMPEG)
  io_test_program(ffmpeg_read_test ${_io_ffmpeg_read_test_args})
  if(IO_BASH)
    # IO_TEST_PAFF_DIR: the field-coded H.264 files of its PAFF checks, made by tests/make_paff_ramp.sh (CI runs it
    # before ctest); without them, these checks are skipped
    set(IO_TEST_PAFF_DIR "${B}/paff-assets" CACHE PATH
        "Directory of the field-coded H.264 test files of test-ffmpeg-read-* (bash tests/make_paff_ramp.sh DIR makes them)")
    # one test per part of run_ffmpeg_read_test.sh (its "if part NAME; then" lines), PARALLEL: each part makes its clips
    # in its own temporary directory. COST: under ctest -j, the longest tests start first. SKIP_RETURN_CODE: hevc-alpha,
    # which can not run without an HEVC encoder that writes alpha (#642), exits with status 77 (only that part: in the
    # others, a status 77 that escapes, e.g. through set -e, must stay a failure).
    set(_io_s "${T}/run_ffmpeg_read_test.sh")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_io_s}")
    file(STRINGS "${_io_s}" _io_parts REGEX "^if part [a-z0-9-]+; then$")
    list(TRANSFORM _io_parts REPLACE "^if part ([a-z0-9-]+); then$" "\\1")
    if(NOT _io_parts)
      message(FATAL_ERROR "no \"if part NAME; then\" line (NAME: [a-z0-9-]+) in ${_io_s}")
    endif()
    foreach(_p IN LISTS _io_parts)
      io_test(test-ffmpeg-read-${_p} PARALLEL ENV "FFMPEG_READ_TEST_BIN=$<TARGET_FILE:ffmpeg_read_test>"
              "IO_TEST_PAFF_DIR=${IO_TEST_PAFF_DIR}"
              COMMAND "${IO_BASH}" "${_io_s}" ${_p})
      set_tests_properties(test-ffmpeg-read-${_p} PROPERTIES COST 1000)
      if(_p STREQUAL "hevc-alpha")
        set_tests_properties(test-ffmpeg-read-${_p} PROPERTIES SKIP_RETURN_CODE 77)
      endif()
    endforeach()
    # test-ffmpeg-strict: its strict mode (FFMPEG_READ_TEST_STRICT, #198), with ffmpeg stubs (no clip, a few seconds)
    io_test(test-ffmpeg-strict PARALLEL COMMAND "${IO_BASH}" "${T}/ffmpeg_read_strict_test.sh")
    # test-ffmpeg-leaks-asan (#519): the AddressSanitizer harness reads one clip with LeakSanitizer on, which the other
    # ASan tests turn off (_io_asan_env). Linux only: Apple clang's AddressSanitizer has no LeakSanitizer ("detect_leaks
    # is not supported on this platform"), and MinGW has no sanitizer runtime.
    if(IO_TESTS_SANITIZERS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
      io_test_program(ffmpeg_read_test_asan ${_io_ffmpeg_read_test_args} SANITIZE ${_io_asan})
      # (detect_leaks=1 last: the last value of an option wins)
      io_test(test-ffmpeg-leaks-asan ENV "FFMPEG_READ_TEST_BIN=$<TARGET_FILE:ffmpeg_read_test_asan>"
              "ASAN_OPTIONS=$ENV{ASAN_OPTIONS}:detect_leaks=1"
              COMMAND "${IO_BASH}" "${T}/run_ffmpeg_leak_test.sh")
    endif()
  endif()
endif()

if(NOT IO_BASH AND _io_t_ffmpeg)
  message(STATUS "bash not found: no test-ffmpeg-* tests")
endif()

# ---- test-sequence-parsing: SequenceParsing's own test (patterns, views, UTF-8 file names, negative frames, %d,
# padding, int limits, extensions), and test-sequence-parsing-utf8 (UTF-8 cases it doesn't cover) (#357). No library.
# With UBSan (not on MS Windows), for SequenceParsing's own arithmetic (INT_MIN, negation, stringToInt): UBSan can't
# detect #357, since the <cctype> preconditions are not core-language UB and the glibc and UCRT tables accept -128..255.
set(_io_sp_ubsan -fsanitize=undefined -fno-sanitize-recover=all)
io_test_program(sequence_parsing_test SOURCES ${S}/IOSupport/SequenceParsing/tests/SequenceParsingTest.cpp
                ${S}/IOSupport/SequenceParsing/SequenceParsing.cpp INCLUDES ${S}/IOSupport/SequenceParsing
                SANITIZE ${_io_sp_ubsan})
io_test(test-sequence-parsing COMMAND $<TARGET_FILE:sequence_parsing_test>)
io_test_program(sequence_parsing_utf8_test SOURCES ${T}/sequence_parsing_utf8_test.cpp
                ${S}/IOSupport/SequenceParsing/SequenceParsing.cpp INCLUDES ${S}/IOSupport/SequenceParsing
                SANITIZE ${_io_sp_ubsan})
io_test(test-sequence-parsing-utf8 COMMAND $<TARGET_FILE:sequence_parsing_utf8_test>)

# ---- the tests that link the plug-ins (OpenColorIO, OpenImageIO, FFmpeg)
if(TARGET io_tests_ofx)
  # the reader/writer plug-ins and their in-repo dependencies
  set(_io_plugin_srcs
    ${S}/FFmpeg/ReadFFmpeg.cpp ${S}/FFmpeg/WriteFFmpeg.cpp ${S}/FFmpeg/FFmpegFile.cpp ${S}/FFmpeg/PixelFormat.cpp
    ${S}/OIIO/ReadOIIO.cpp ${S}/OIIO/WriteOIIO.cpp ${S}/OIIO/OIIOGlobal.cpp
    ${S}/IOSupport/GenericReader.cpp ${S}/IOSupport/ExrThreads.cpp ${S}/IOSupport/GenericWriter.cpp ${S}/IOSupport/GenericOCIO.cpp
    ${S}/IOSupport/ICCProfile.cpp ${S}/IOSupport/SequenceParsing/SequenceParsing.cpp
    ${S}/SupportExt/ofxsMultiPlane.cpp ${S}/SupportExt/ofxsThreadSuite.cpp
    ${S}/SupportExt/ofxsFileOpen.cpp ${S}/SupportExt/ofxsLut.cpp
    ${S}/RunScript/RunScript.cpp ${S}/RunScript/RunScriptWin32.cpp)
  # GenericReader and its in-repo dependencies only
  set(_io_reader_srcs
    ${S}/IOSupport/GenericReader.cpp ${S}/IOSupport/ExrThreads.cpp ${S}/IOSupport/GenericOCIO.cpp ${S}/IOSupport/SequenceParsing/SequenceParsing.cpp
    ${S}/SupportExt/ofxsMultiPlane.cpp ${S}/SupportExt/ofxsThreadSuite.cpp
    ${S}/SupportExt/ofxsFileOpen.cpp ${S}/SupportExt/ofxsLut.cpp)
  # OpenGL render support, as in the bundle (OCIOPluginBase.cpp needs it): its define, include paths and OpenGL sources;
  # libraries: OpenGL, and libdl (glad's loaders use dlopen(), in libdl before glibc 2.34)
  set(_io_gl_defs OFX_SUPPORTS_OPENGLRENDER)
  set(_io_gl_incs ${S}/OCIO ${S}/SupportExt/glad ${S}/openfx/Support/Plugins/include)
  set(_io_gl_srcs ${S}/IOSupport/GenericOCIOOpenGL.cpp ${S}/IOSupport/glsl.cpp ${S}/SupportExt/glad/glad.cpp
                  ${S}/SupportExt/glad/gladegl.cpp ${S}/SupportExt/ofxsOGLUtilities.cpp)
  set(_io_gl_libs OpenGL::GL ${CMAKE_DL_LIBS})
  # the offscreen OpenGL context of the tests that draw (offscreen_gl_context.cpp, #201, #575, #753): CGL on macOS; EGL
  # (Mesa's llvmpipe) on the other Unix systems where OpenGL::EGL is found (Ubuntu: libegl-dev, libopengl-dev,
  # libegl-mesa0, libgl1-mesa-dri); none on MS Windows. _io_glctx_defs and _io_glctx_libs: for the programs that create it.
  set(_io_glctx ${APPLE})
  set(_io_glctx_defs "")
  set(_io_glctx_libs "")
  if(UNIX AND NOT APPLE)
    find_package(OpenGL OPTIONAL_COMPONENTS EGL)
    if(TARGET OpenGL::EGL)
      set(_io_glctx ON)
      set(_io_glctx_defs IO_TESTS_EGL)
      set(_io_glctx_libs OpenGL::EGL)
    else()
      message(STATUS "tests: no test-ofx14-overlays-glctx, test-ofx14-full-overlays-glctx, test-ocio-gl-render-glctx (they need OpenGL::EGL)")
    endif()
  endif()

  # test-ofx-entrypoints: the OFX entry points (enumerate the plug-ins). The action dispatch (Load, Describe,
  # DescribeInContext, Unload) and the declared file extensions are tested by test-ofx14* for every plug-in (#499).
  io_test_program(ofx_entrypoints_test OFX SOURCES ${T}/ofx_entrypoints_test.cpp ${_io_plugin_srcs})
  io_test(test-ofx-entrypoints COMMAND ofx_entrypoints_test fr.inria.openfx.ReadFFmpeg fr.inria.openfx.WriteFFmpeg
          fr.inria.openfx.ReadOIIO fr.inria.openfx.WriteOIIO fr.inria.openfx.RunScript)

  # test-render: WriteFFmpeg encodes, ReadFFmpeg decodes (round trips)
  # (also WritePNG with libpng, for the disk-full part of test-writer-remove-partial-file; and WriteEXR and ReadEXR,
  # for the proxy scale in test-writer-render-scale)
  set(_io_render_srcs ${T}/ofx_render_test.cpp ${_io_plugin_srcs} ${S}/PFM/ReadPFM.cpp ${S}/PFM/WritePFM.cpp)
  set(_io_render_libs)
  if(_io_t_png)
    list(APPEND _io_render_srcs ${S}/PNG/WritePNG.cpp)
    set(_io_render_libs io_png)
  endif()
  if(_io_t_exr)
    list(APPEND _io_render_srcs ${S}/EXR/ReadEXR.cpp ${S}/EXR/WriteEXR.cpp)
  endif()
  io_test_program(ofx_render_test OFX SOURCES ${_io_render_srcs} LIBS ${_io_render_libs})
  io_test(test-render ENV "${_io_ocio_env}" COMMAND ofx_render_test "${B}/.render_out.mov")
  # io_render_test(<name> <option> [OUT <file>] [PROGRAM <program>] [TIMEOUT <seconds>] [ENV <var=value>...]): a run
  # of PROGRAM (default ofx_render_test) with the option, the output file OUT (default ${B}/.render_out.mov; the tests
  # derive the names of their files from it) and OCIO=test.ocio
  function(io_render_test name option)
    cmake_parse_arguments(PARSE_ARGV 2 P "" "OUT;PROGRAM;TIMEOUT" "ENV")
    if(NOT P_OUT)
      set(P_OUT "${B}/.render_out.mov")
    endif()
    if(NOT P_PROGRAM)
      set(P_PROGRAM ofx_render_test)
    endif()
    set(_timeout)
    if(P_TIMEOUT)
      set(_timeout TIMEOUT ${P_TIMEOUT})
    endif()
    io_test(${name} ${_timeout} ENV "${_io_ocio_env}" ${P_ENV} COMMAND ${P_PROGRAM} "${P_OUT}" ${option})
  endfunction()
  # test-dnxhr444-noise (#267): DNxHR 444 on binary RGB noise, FFmpeg's dnxhd encoder must not abort
  io_render_test(test-dnxhr444-noise --dnxhr444-noise OUT "${B}/.render_out.mov.i267.dnxhr444.mov")
  # test-writeffmpeg-encoder-corrections (#389, #330, #269, #255): Codec Options that FFmpeg's encoders mishandle (bf
  # without AV_CODEC_CAP_DELAY, a dnxhd qmax above 256, dnxhd mbd=rd in 10 bits) are corrected with a warning, a
  # timecode track that the mov muxer writes at a wrong rate (read back from the movie) is warned about, and only then,
  # and one that would be too long for the muxer is left out;
  # also, a private encoder option in Codec Options still applies, and a refused render keeps the existing movie
  io_render_test(test-writeffmpeg-encoder-corrections --encoder-corrections OUT "${B}/.render_out.corrections")
  # test-writeffmpeg-begin-failure (#289): a beginSequenceRender that fails after a render of the same instance, then
  # endSequenceRender: no crash, and the next render works
  io_render_test(test-writeffmpeg-begin-failure --begin-failure)
  # test-readffmpeg-timecode (#206): the Start Timecode param shows the timecode of the file (written by the ffmpeg CLI)
  io_render_test(test-readffmpeg-timecode --readffmpeg-timecode OUT "${B}/.render_out.i206")
  # test-readffmpeg-info (#520): the File Info and Frame Info buttons show the properties of the file and of the frame
  # at the time (an interlaced MPEG-2 MOV with a drop-frame timecode, written by the ffmpeg CLI)
  io_render_test(test-readffmpeg-info --readffmpeg-info OUT "${B}/.render_out.i520")
  # test-readffmpeg-film-grain: the Apply Film Grain switch, the Probe Film Grain button (with and without a progress
  # suite) and the film grain line of File Info, on AV1 clips with film grain (also in FLV, and damaged), without, and
  # from frame 5 on, written by the ffmpeg CLI; skipped (exit status 77) without the libaom-av1 encoder, or if the AV1
  # decoder does not export film grain
  io_render_test(test-readffmpeg-film-grain --readffmpeg-film-grain OUT "${B}/.render_out.grain")
  set_tests_properties(test-readffmpeg-film-grain PROPERTIES SKIP_RETURN_CODE 77)
  # test-readffmpeg-film-grain-h274 (#706): the film grain line of File Info and Probe Film Grain on H.264 and HEVC
  # streams (libx264 and libx265, through the ffmpeg CLI) to which the test adds a film grain characteristics SEI
  # message, with and without a colour description of its own, and with B-frames: whether FFmpeg's decoder
  # synthesizes the grain, checked against every frame rendered with Apply Film Grain on and off; H.264 with model 1,
  # also from a later picture on, is unchanged where FFmpeg's frame threads break it (#748: those decode H.264 with one
  # thread from the first frame with grain on), H.264 grain from a later picture on is applied from there, and H.264
  # without grain keeps its frame threads; the cases of a missing encoder are skipped, and the test (exit status 77)
  # without libx264 and libx265
  io_render_test(test-readffmpeg-film-grain-h274 --readffmpeg-film-grain-h274 OUT "${B}/.render_out.h274")
  set_tests_properties(test-readffmpeg-film-grain-h274 PROPERTIES SKIP_RETURN_CODE 77)
  # test-readffmpeg-destroy-closes-file (#290): DestroyInstance closes the movie file, before Unload
  io_render_test(test-readffmpeg-destroy-closes-file --destroy-closes-file OUT "${B}/.render_out.mov.i290.mov")
  # test-readffmpeg-views-concurrent (#291): concurrent renders of the views of a movie with one video stream per view
  # (written by the ffmpeg CLI): each render gets its own view
  io_render_test(test-readffmpeg-views-concurrent --views-concurrent OUT "${B}/.render_out.mov.i291.mov")
  if(IO_TESTS_SANITIZERS AND NOT WIN32)
    # test-readffmpeg-views-concurrent-tsan: the same with ThreadSanitizer
    io_test_program(ofx_render_test_tsan OFX THREADS SOURCES ${T}/ofx_render_test.cpp ${_io_plugin_srcs} SANITIZE -fsanitize=thread)
    io_render_test(test-readffmpeg-views-concurrent-tsan --views-concurrent OUT "${B}/.render_out.mov.i291.tsan.mov"
                   PROGRAM ofx_render_test_tsan ENV "${_io_tsan_env}")
  endif()
  # test-writeffmpeg-dnxhd-profiles (#305): each DNxHD/DNxHR Codec Profile in 1080p and 720p at 23.976 to 60 fps: the
  # expected compression ID, or a clear error where the profile does not exist; DNxHR below 256x120 (#248): a clear error;
  # 1080i with the Field Order (#332), the thin-raster sizes 1440x1080 and 960x720 (#314), DNxHR 444 Y'CbCr (#315); the
  # Codec Profile hints of DNxHR HQX and 444 say 10 bit (#135)
  io_render_test(test-writeffmpeg-dnxhd-profiles --dnxhd-profiles TIMEOUT 600)
  # test-writeffmpeg-field-order (#332): the movies have the field order of the Field Order param, also with an
  # interlaced input; the encoders that can not code interlaced pictures tag them only; each field is converted alone
  io_render_test(test-writeffmpeg-field-order --field-order)
  # test-writeffmpeg-generic-tags (#344, #340): the FourCCs of the Codec menu, the range of every Y'CbCr stream and the
  # NCLC metadata of every Y'CbCr encoder come from FFmpeg's generic API, not from lists of names
  io_render_test(test-writeffmpeg-generic-tags --generic-tags)
  # test-writeffmpeg-quicktime (#335): the compressor names of the QuickTime sample descriptions, and the depth of
  # DNxHD with Alpha checked; the encoder name, as with the ffmpeg CLI, in a Matroska track and for a codec with no
  # QuickTime name
  io_render_test(test-writeffmpeg-quicktime --quicktime)
  # test-writeffmpeg-prores-rates (#335): the data rates of the ProRes profiles, each larger than the one before
  io_render_test(test-writeffmpeg-prores-rates --prores-rates)
  # test-writeffmpeg-rawvideo-riff (#344): the rawvideo pixel formats of AVI and Matroska (the RIFF table) round-trip
  # through FFmpeg exactly, and the formats that WriteFFmpeg selects (unchanged for 8-bit 4:2:0 and 4:2:2) through ReadFFmpeg
  io_render_test(test-writeffmpeg-rawvideo-riff --rawvideo-riff)
  # test-ffmpeg-refusal-messages (#209): WriteFFmpeg says why a codec is refused in a container, and where it is
  # supported; ReadFFmpeg says which decoder is missing (hidden with OFX_IO_TEST_HIDE_DECODERS; needs a shared libavcodec)
  io_render_test(test-ffmpeg-refusal-messages --refusal-messages)
  # test-readffmpeg-webm-alpha (#642): ReadFFmpeg reads the alpha of VP9 in WebM with the libvpx-vp9 decoder, else
  # warns that it is read as opaque, as for an opaque movie with the alpha_mode tag; skipped (exit status 77) without
  # the libvpx-vp9 encoder
  io_render_test(test-readffmpeg-webm-alpha --webm-alpha OUT "${B}/.render_out.i642")
  set_tests_properties(test-readffmpeg-webm-alpha PROPERTIES SKIP_RETURN_CODE 77)
  # test-writeffmpeg-alpha-follow-ups (#149): a warning when Alpha is checked and the pixel format has none; the
  # persistent message is not set again when it did not change; the open test of libx265 prints nothing
  io_render_test(test-writeffmpeg-alpha-follow-ups --alpha-follow-ups)
  # test-writer-no-alpha-colors (#868): the colors of a premultiplied input are not divided by the alpha for a file
  # without alpha (WriteFFmpeg, WritePNG, WriteOIIO)
  io_render_test(test-writer-no-alpha-colors --no-alpha-premult OUT "${B}/.render_out.i868")
  # test-writeffmpeg-encode-failure (#288): frame 1 is aborted or fails a check of encode() while other threads wait
  # for their turn: they fail instead of waiting forever (the test exits after 60 s; the ctest time limit is a backstop)
  io_render_test(test-writeffmpeg-encode-failure --encode-failure OUT "${B}/.render_out.mov.i288.mov" TIMEOUT 300)
  if(NOT WIN32)
    # test-writeffmpeg-encode-failure-disk-full (#288): the same, frame 1 fails to be written (RLIMIT_FSIZE: not on MS
    # Windows, where it would always be skipped)
    io_render_test(test-writeffmpeg-encode-failure-disk-full --encode-failure-disk-full
                   OUT "${B}/.render_out.mov.i288-disk-full.mov" TIMEOUT 300)
    # test-writer-disk-full: the file can not grow beyond 16 KB (RLIMIT_FSIZE, as on a full disk; not on MS Windows):
    # WriteOIIO (#292, #362, #378): the render fails, and the process survives, also with a tiled EXR file and an EXR
    # texture (#605), which hung, and a JPEG 2000 file written by OpenJPH (which throws); WritePFM (#294) fails the
    # render, and keeps an unreadable file when "Overwrite" is unchecked
    io_render_test(test-writer-disk-full --writer-disk-full OUT "${B}/.render_out.i292")
  endif()
  # test-writeoiio-files (#362, #171, #476, #81, #82): WriteOIIO, a 2-view multi-part EXR and an htj2k JPEG 2000
  # (OpenJPH), which OpenImageIO writes by name, are written and read back, also with Tile Size 64 (#378: the JPEG 2000
  # writer wrote only the headers of a tiled file); an RGBA source is written to PFM, PPM and HDR as RGB (their writers
  # have no alpha and refuse 4 channels), with a warning that the alpha is dropped (not for an opaque image); tiled EXR and TIFF files have the pixels of their scan-line files,
  # and an IFF file (tiled by its writer) is written (#378); zstd and lj2k EXRs must warn if the file does not have
  # that compression, and LJ2K Quality is shown only for EXR + lj2k; the Compression menu keeps the option indices of
  # Natron 2.5.0 and lists the EXR options before the TIFF ones (kOfxParamPropChoiceOrder, #846); a PFM file of more than 64 MiB has its rows in order; PFM files of Alpha and RGB inputs hold the raw values; 2 channels to PFM and HDR get a zero third, and Alpha to HDR and IFF is gray (ACES Compliant still refuses it); JPEG XL (Natron#980) has a Quality, and 100 is
  # lossless; EXR and TIFF textures with their Wrap Mode S and T (#81, #835); a Display P3 PNG has its cICP chunk (#82)
  io_render_test(test-writeoiio-files --writeoiio-files OUT "${B}/.render_out.i362")
  # test-writeoiio-exr-features (#619, #682, #799): WriteOIIO, Line Order randomY (a tiled file and a texture; increasingY
  # in a scan-line file; the texture's MIP-map levels rounded down), Tile Size Custom (64x32 tiles in EXR and TIFF, at most the
  # image size rounded up to a multiple of 16, or for a power of two the smallest power of two that holds the image,
  # so that a single-channel dwaa EXR stays dwaa), ACES Compliant (the container's header, a texture refused), Autocrop
  # (EXR, TIFF, the parts of a 2-view EXR, an image of zeros), and the channel names of a 2-view EXR with a depth layer
  # (Standard Layer Names, Hero View, Truncate Channel Names, First Part Layer), read back with OpenImageIO
  io_render_test(test-writeoiio-exr-features --writeoiio-exr-features OUT "${B}/.render_out.i619")
  # test-writeoiio-views-rod (#593): WriteOIIO, a 2-view EXR whose views have different RoDs, with Views "All": each
  # part of a view has the RoD of its view as its data window, a single part their union, and every part one display
  # window; the output of the render of each view is its input view (#742); with one view selected, the render of
  # another view outputs the selected view's input, has its RoD, writes no file and leaves the file as it is (#757)
  io_render_test(test-writeoiio-views-rod --writeoiio-views-rod OUT "${B}/.render_out.i593")
  # test-writeoiio-windows-metadata (#81, #558): WriteOIIO, Clip To RoD writes the data and display windows in DPX
  # and RLA (not only in the tiled formats) and EXR, cropped to x >= 0, y >= 0 in DPX; a TIFF of a format at a
  # negative offset moved to (0,0); a project format not at (0,0), with Clip To RoD: the windows of the format at
  # (0,0), moved by the offset where the format holds negative origins (#558); the PAR of the output format (Input,
  # Project, Fixed) as the PixelAspectRatio of EXR, TIFF and DPX files, and with Clip To RoD the display window in
  # the source's pixels; the Metadata param's typed and guessed attributes in EXR, TIFF and a texture, its SMPTE
  # timecode and keycode in EXR and DPX, and its refused and invalid lines; wrapmodes in plain EXR and TIFF files,
  # refused in a texture (#835)
  io_render_test(test-writeoiio-windows-metadata --writeoiio-windows-metadata OUT "${B}/.render_out.i81")
  # test-writeoiio-clip-prefs (#536): WriteOIIO in a multi-planar host, Writer and General contexts: the
  # getClipPreferences that finds the output plane again shows Output Components and sets the clip components and the
  # Process checkboxes from it in the same call (the PNG file has the 3 channels of Output Components RGB); a selected
  # output layer that the input loses stays in the menu, and the render fails with an error that names it (but
  # succeeds with All Planes, an input without planes, the layer back, and Color after an RGBA to RGB change); so does
  # one that a load gives while the input lacks it (the menu sets kNatronOfxParamPropChoiceKeepsMissingOption); with a
  # disconnected input that reports no components, the menu keeps Color, with the Output clip's channels (or RGBA)
  io_render_test(test-writeoiio-clip-prefs --writeoiio-clip-prefs OUT "${B}/.render_out")
  # test-writeoiio-views-hidden: WriteOIIO in a multi-planar host with 2 views: Views, hidden by the host for a %V view
  # pattern in the file name (Natron), stays hidden after the first getClipPreferences, a change of the project's views
  # and a compression change, and each view asks for its own input view (also with Views All, #742; with Views main,
  # both views ask for view main, #757); an EXR file name
  # shows it, a TIFF one hides it
  io_render_test(test-writeoiio-views-hidden --writeoiio-views-hidden OUT "${B}/.render_out.views-hidden")
  # test-icc-profile (#82): the ICC profiles generated from OCIO colour spaces (tests/icc.ocio: sRGB, Rec.709, Display
  # P3, ACEScg, a look; an OCIO 1 config, written by the test, through the fallback) match OCIO through lcms2; WritePNG
  # and WriteOIIO embed them (and From File profiles), generated once per sequence; None embeds nothing
  io_render_test(test-icc-profile --icc-profile OUT "${B}/.render_out.i82" ENV "ICC_TEST_OCIO=${T}/icc.ocio")
  # test-writer-remove-partial-file (#251): a failed or aborted render of an image file leaves no partial file (a test
  # writer; WritePNG and RLIMIT_FSIZE, except on MS Windows and without libpng), and a render that fails before the
  # file is written keeps the previous one
  io_render_test(test-writer-remove-partial-file --writer-remove-partial-file OUT "${B}/.render_out")
  # test-premult-rule (SupportExt#414): GenericReader (ReadOIIO, float TIFF) and GenericWriter (a test writer, and
  # WritePNG with libpng) (un)premultiply by the Reference rule at the edge alphas (subnormal, FLT_EPSILON, 1.5,
  # +-inf, NaN...), around the conversions of swap.ocio, and the round trips give back the image at every alpha > 0
  io_render_test(test-premult-rule --premult-rule OUT "${B}/.render_out")
  # test-writer-no-alpha-premult: a writer, for a format without alpha (WriteOIIO's JPEG, HDR, PNM, and most movies,
  # #868), gets the input's RGB as it is, with and without a colour conversion, premultiplied or not
  io_render_test(test-writer-no-alpha-premult --writer-no-alpha-premult OUT "${B}/.render_out")
  # test-swscale-exact (#207, #220, #316): the conversions between Y'CbCr and RGB of ReadFFmpeg and WriteFFmpeg give
  # exact values (rawvideo written and decoded without swscale)
  io_render_test(test-swscale-exact --swscale-exact)
  # test-writeffmpeg-param-change (#304): param and clip changes (kOfxActionInstanceChanged) and
  # kOfxActionSyncPrivateData between the frames of a render: every frame is encoded
  io_render_test(test-writeffmpeg-param-change --param-change OUT "${B}/.render_out.mov.i304.mov")
  # test-writeffmpeg-codec-params (#343): the settings that WriteFFmpeg shows and the pixel format it selects for each
  # encoder of its Codec menu, and each encoder encodes with them
  io_render_test(test-writeffmpeg-codec-params --codec-params OUT "${B}/.render_out.i343")
  # test-writeffmpeg-codec-edit-during-begin (#319): the Codec edited on the main thread while beginSequenceRender runs
  # on a render thread: every frame is encoded
  io_render_test(test-writeffmpeg-codec-edit-during-begin --codec-edit-during-begin OUT "${B}/.render_out.mov.i319.mov")
  if(IO_TESTS_SANITIZERS AND NOT WIN32)
    # test-writeffmpeg-codec-edit-during-begin-tsan: the same with ThreadSanitizer (ofx_render_test_tsan, above), no
    # data race in WriteFFmpeg
    io_render_test(test-writeffmpeg-codec-edit-during-begin-tsan --codec-edit-during-begin
                   OUT "${B}/.render_out.mov.i319tsan.mov" PROGRAM ofx_render_test_tsan ENV "${_io_tsan_env}")
  endif()
  # test-writeffmpeg-pixfmt-choice (#218): the pixel format that WriteFFmpeg selects fits the Pref. Pixel Coding
  # (FFV1: yuv422p, not yuv440p, for 4:2:2), and the Pref. Bit Depth is kept when no format has the coding (#76);
  # libx265 with alpha encodes, and without alpha gets the closest pixel format without alpha (#136)
  io_render_test(test-writeffmpeg-pixfmt-choice --pixfmt-choice OUT "${B}/.render_out.i218")
  # test-pfm-read-errors (#296): ReadPFM's getRegionOfDefinition fails on a header with an empty, negative or huge size
  io_render_test(test-pfm-read-errors --pfm-read-errors)
  # test-writer-render-scale (Natron#2413): the writers (WritePFM, WriteOIIO EXR and PNG, WritePNG, WriteFFmpeg) in the
  # Writer context at render scales 0.5 and 0.75 write the output RoD at that scale (EXR: also with two views, and the
  # display window); an interactive render at that scale that would write a file fails with an error message; a movie
  # frame at another scale than its begin's fails; the General context and a non-uniform scale fail (#438); the EXR
  # proxies of WriteOIIO and WriteEXR hold their proxy scale, which ReadOIIO and ReadEXR read back
  io_render_test(test-writer-render-scale --writer-render-scale)
  if(NOT WIN32)
    # test-writer-umask (#458): with umask 000 (DaVinci Resolve), the files that WriteOIIO, WritePFM, WritePNG and
    # WriteFFmpeg write are 0644, not writable by everyone, also over an existing 0666 file; with umask 002 they are
    # 0664; an existing file that a render keeps (Overwrite unchecked) keeps its mode
    io_render_test(test-writer-umask --writer-umask)
  endif()
  # test-writer-no-overwrite (#470): WriteFFmpeg with "Overwrite" unchecked writes a new movie; for an existing one,
  # beginSequenceRender fails with an error, and the movie is kept
  io_render_test(test-writer-no-overwrite --writer-no-overwrite)
  # test-writer-overlapping-begin-end (#507): WriteFFmpeg, the endSequenceRender of a rejected beginSequenceRender
  # (overlapping, at render scale 0.5, interactive, with another frame range; ended at once, never, or after a new
  # begin; ends with and without the frame range, NatronGitHub/openfx#443) does not end the active movie render, and
  # the active render's end always ends it
  io_render_test(test-writer-overlapping-begin-end --writer-overlapping-begin-end)
  # test-display-time-offset (#237): the frames in ReadFFmpeg's and WriteFFmpeg's messages include the output clip's
  # kOfxImageClipPropDisplayTimeOffset
  io_render_test(test-display-time-offset --display-time-offset)
  # test-writer-sequence-guard (#470): GenericWriter's guard of the active sequence render: two overlapping one-frame
  # sequence renders on one WritePFM instance (as Natron renders image files) both succeed and write their files; in
  # WriteFFmpeg, the file changes from a movie to an image during a render: the next sequence render of the movie begins
  io_render_test(test-writer-sequence-guard --writer-sequence-guard OUT "${B}/.render_out")
  # test-writeffmpeg-interactive (#460): WriteFFmpeg writes a movie of several frames when the host sets
  # kOfxPropIsInteractive, and refuses a single-frame interactive render
  io_render_test(test-writeffmpeg-interactive --writeffmpeg-interactive)
  # test-writer-input-connect (#457, #522, #521, #548): connecting the input sets a writer's Input Premult, unless the
  # user set it (also in a loaded project), and keeps the Output Components, and WriteFFmpeg's saved FPS; it clears
  # WriteFFmpeg's error of an earlier render
  io_render_test(test-writer-input-connect --writer-input-connect)
  if(IO_TESTS_SANITIZERS AND NOT WIN32)
    # test-writer-input-connect-ubsan-debug (#522): the same, in a DEBUG build (which set the Output Components from the
    # input), with UBSan's checks of ofx_render_test_ubsan: an opt-in build, as the other DEBUG tests (*-tsan-debug),
    # which CI's linux-sanitizers job runs
    io_test_program(ofx_render_test_ubsan_debug OFX SOURCES ${_io_render_srcs} LIBS ${_io_render_libs} DEFINITIONS DEBUG
                    SANITIZE ${_io_int_ubsan})
    io_render_test(test-writer-input-connect-ubsan-debug --writer-input-connect PROGRAM ofx_render_test_ubsan_debug
                   OUT "${B}/.render_out_debug.mov")
  endif()
  # test-spec-statuses (#473, #474): the writers fail render and beginSequenceRender with kOfxStatFailed (the failure
  # that the OFX spec lists for them) and an error message; the test host brackets instanceChanged with
  # Begin/EndInstanceChanged
  io_render_test(test-spec-statuses --spec-statuses)
  # test-writer-int-ranges (#184): GenericWriter's Project format and WriteFFmpeg's frame range, step, frames and fps,
  # with host values out of the range of int (or NaN): built with UBSan's float-cast-overflow and
  # signed-integer-overflow checks, stopping at the first error (ofx_render_test_ubsan); on MS Windows (MinGW has no
  # UBSan runtime), ofx_render_test.
  if(WIN32)
    io_render_test(test-writer-int-ranges --int-ranges)
  else()
    io_test_program(ofx_render_test_ubsan OFX SOURCES ${_io_render_srcs} LIBS ${_io_render_libs} SANITIZE ${_io_int_ubsan})
    io_render_test(test-writer-int-ranges --int-ranges PROGRAM ofx_render_test_ubsan)
  endif()
  # test-writeffmpeg-selected-encoder (#348): WriteFFmpeg encodes with the encoder selected in the Codec menu, not with
  # the default encoder of its codec ID; skipped (exit status 77) if the FFmpeg build has no such encoder to check
  io_render_test(test-writeffmpeg-selected-encoder --selected-encoder OUT "${B}/.render_out.i348")
  set_tests_properties(test-writeffmpeg-selected-encoder PROPERTIES SKIP_RETURN_CODE 77)
  # test-writeffmpeg-missing-encoder (#388): WriteFFmpeg fails the render when the encoder of the selected Codec menu
  # entry is missing from the FFmpeg build (prores_ks, hidden by OFX_IO_TEST_HIDE_ENCODERS; needs a shared libavcodec)
  io_render_test(test-writeffmpeg-missing-encoder --missing-encoder OUT "${B}/.render_out.i388"
                 ENV "OFX_IO_TEST_HIDE_ENCODERS=prores_ks")
  # test-writeffmpeg-hardware-encoders (#76): the hardware encoders that take frames in system memory are in the Codec
  # menu, selected by capability, after every other entry; a project saved with a hardware encoder that this FFmpeg
  # does not have fails with an error that names it (no encoder is opened: no device is needed)
  io_render_test(test-writeffmpeg-hardware-encoders --hardware-encoders OUT "${B}/.render_out.i76")
  # test-writeffmpeg-encoder-platform-hints (#660): the hint of each hardware encoder of the Codec menu says that it is
  # one and where it works (from its hw configs' device types, e.g. macOS for VideoToolbox, NVIDIA for NVENC), so that
  # a plug-in reference generated from one FFmpeg build says which entries depend on the platform; a software
  # encoder's hint does not (a SKIP line when this FFmpeg has no hardware encoder in the menu)
  io_render_test(test-writeffmpeg-encoder-platform-hints --encoder-platform-hints)
  # test-writeffmpeg-hardware-fallback (#76): the hardware H.264, HEVC and ProRes encoders that do not open (made to
  # fail through $OFX_IO_TEST_FAIL_OPEN_ENCODERS, which the test sets itself, or on Windows the ones without their
  # device): the warning of the probe, Software Fallback on and off, and the Hardware Encoders button; skipped (exit
  # status 77) without a hardware and a software H.264 encoder
  io_render_test(test-writeffmpeg-hardware-fallback --hardware-fallback OUT "${B}/.render_out.i76fb")
  set_tests_properties(test-writeffmpeg-hardware-fallback PROPERTIES SKIP_RETURN_CODE 77)
  if(APPLE)
    # test-writeffmpeg-videotoolbox (#76): h264, hevc and prores_videotoolbox round trips (PSNR bound), read back by
    # ReadFFmpeg; without the hardware encoder (e.g. in a VM) it uses Apple's software encoder (require_sw=1), and it is
    # skipped (exit status 77) only where neither opens; the alpha layer of hevc_videotoolbox is checked where it is
    # written, elsewhere (the paravirtualized encoder of some CI runners, #650) WriteFFmpeg's warning that it is
    # dropped
    io_render_test(test-writeffmpeg-videotoolbox --videotoolbox OUT "${B}/.render_out.i76vt")
    set_tests_properties(test-writeffmpeg-videotoolbox PROPERTIES SKIP_RETURN_CODE 77)
    # test-writeffmpeg-videotoolbox-no-alpha (#650): the same, with hevc_videotoolbox made to write no alpha layer
    # ($OFX_IO_TEST_VT_NO_ALPHA), as on some CI runners, on every Mac: WriteFFmpeg must warn that the alpha is
    # dropped
    io_render_test(test-writeffmpeg-videotoolbox-no-alpha --videotoolbox OUT "${B}/.render_out.i650vt" ENV "OFX_IO_TEST_VT_NO_ALPHA=1")
    set_tests_properties(test-writeffmpeg-videotoolbox-no-alpha PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  # test-writeffmpeg-format-from-filename (#382): WriteFFmpeg sets the Format menu from the output filename with
  # av_guess_format(); for each extension it declares, the file is written in the expected container;
  # skipped (exit status 77) if no row of its table is checkable in this FFmpeg build
  io_render_test(test-writeffmpeg-format-from-filename --format-from-filename OUT "${B}/.render_out.i382")
  set_tests_properties(test-writeffmpeg-format-from-filename PROPERTIES SKIP_RETURN_CODE 77)
  # test-usual-colorspaces: the colorspaces that WriteFFmpeg, WriteOIIO and ReadFFmpeg pick from the usual names
  # (GenericOCIO::colorspaceNameInConfig()) in ocio_default/natron_names.ocio, the names of Natron 2.6's natron config
  io_render_test(test-usual-colorspaces --usual-colorspaces OUT "${B}/.render_out.usual"
                 ENV "IO_TEST_NATRON_NAMES_OCIO=${T}/ocio_default/natron_names.ocio")

  # test-layers: ReadOIIO's EXR channel name -> view/layer mapping (the test includes ReadOIIO.cpp), and a multiView
  # attribute that is not an array of strings (#557)
  set(_io_srcs ${_io_plugin_srcs})
  list(REMOVE_ITEM _io_srcs ${S}/OIIO/ReadOIIO.cpp)
  io_test_program(oiio_layers_test OFX SOURCES ${T}/oiio_layers_test.cpp ${_io_srcs})
  io_test(test-layers COMMAND oiio_layers_test)

  # test-reader-hooks: GenericReader's hooks, on test readers (also the rounding to the tiles, #564, and empty render
  # windows, #568)
  # with the UBSan checks of test-writer-int-ranges (#184: tiles and sequence times near the limits of an int)
  io_test_program(reader_hooks_test OFX THREADS SOURCES ${T}/reader_hooks_test.cpp ${_io_reader_srcs} SANITIZE ${_io_int_ubsan})
  io_test(test-reader-hooks ENV "${_io_ocio_env}" COMMAND reader_hooks_test "${B}/.reader_hooks")

  # every OCIO plug-in and OCIOPluginBase: the bundle's list (_io_src_OCIO, top-level CMakeLists.txt), for the tests
  # that register all of them (test-ocio-processor-cache, test-ocio-plugin-base, ocio_parity_render, test-ofx14), so
  # that a new OCIO plug-in is in each of them
  list(TRANSFORM _io_src_OCIO PREPEND "${S}/" OUTPUT_VARIABLE _io_ocio_plugin_srcs)

  # test-ocio-cdl: the CDL files of the OCIO plug-ins: OCIOCDLTransform's Export param writes a .cc file that OCIO reads
  # back, and its "Read from file" param; OCIOFileTransform's CCC Id param and an empty File; with AddressSanitizer
  set(_io_ocio_cdl_srcs ${S}/OCIO/OCIOCDLTransform.cpp ${S}/OCIO/OCIOPluginBase.cpp ${S}/IOSupport/GenericOCIO.cpp
      ${_io_gl_srcs} ${S}/SupportExt/ofxsThreadSuite.cpp ${S}/SupportExt/ofxsFileOpen.cpp)
  io_test_program(ocio_cdl_test OFX SOURCES ${T}/ocio_cdl_test.cpp ${S}/OCIO/OCIOFileTransform.cpp ${_io_ocio_cdl_srcs}
                  DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} SANITIZE ${_io_asan} LIBS ${_io_gl_libs})
  io_test(test-ocio-cdl ENV "${_io_ocio_env}" "${_io_asan_env}" COMMAND ocio_cdl_test)
  # the same in a host with OpenGL render: the OpenGL render support follows Mix and the Mask
  io_test(test-ocio-cdl-gl ENV "${_io_ocio_env}" "${_io_asan_env}" OFX14_GL=1 COMMAND ocio_cdl_test)

  # test-ocio-gl-render-glctx: the OCIO plug-ins' OpenGL render (GenericOCIOOpenGL.cpp, glsl.cpp) compared with their
  # CPU render, in the offscreen OpenGL context (_io_glctx: macOS, and Linux with OpenGL::EGL), with OCIOCDLTransform
  # (versions 1 and 2), OCIOFileTransform (a 1D and a 3D LUT) (#753), OCIONamedTransform (#789), and the features of
  # #766 (OCIODisplay's Saturation, Direction Inverse and Matte overlay, the Working Space), with ocio_features.ocio
  if(_io_glctx)
    io_test_program(ocio_gl_render_test OFX SOURCES ${T}/ocio_gl_render_test.cpp ${T}/offscreen_gl_context.cpp
                    ${S}/OCIO/OCIODisplay.cpp ${S}/OCIO/OCIOFileTransform.cpp ${S}/OCIO/OCIONamedTransform.cpp
                    ${_io_ocio_cdl_srcs}
                    DEFINITIONS ${_io_gl_defs} ${_io_glctx_defs}
                    INCLUDES ${_io_gl_incs} LIBS ${_io_gl_libs} ${_io_glctx_libs})
    io_test(test-ocio-gl-render-glctx ENV "OCIO=${T}/ocio_features.ocio" OFX14_GL=1
            COMMAND ocio_gl_render_test "${T}/ocio_nt/ntA.ocio")
  endif()

  # test-ocio-processor-cache: the processor caches of the OCIO plug-ins (#282, #283, #284) and GenericOCIO's config
  # (#275), and with ThreadSanitizer
  set(_io_ocio_pc_srcs ${_io_ocio_plugin_srcs} ${S}/IOSupport/GenericOCIO.cpp ${_io_gl_srcs}
      ${S}/SupportExt/ofxsThreadSuite.cpp ${S}/SupportExt/ofxsFileOpen.cpp)
  io_test_program(ocio_processor_cache_test OFX THREADS SOURCES ${T}/ocio_processor_cache_test.cpp ${_io_ocio_pc_srcs}
                  DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} LIBS ${_io_gl_libs})
  # (with DIR, run_test.cmake runs the program: give its path, not the target name)
  io_test(test-ocio-processor-cache DIR "${B}/.ocio_processor_cache"
          COMMAND $<TARGET_FILE:ocio_processor_cache_test> "${B}/.ocio_processor_cache")
  if(IO_TESTS_SANITIZERS AND NOT WIN32)
    io_test_program(ocio_processor_cache_test_tsan OFX THREADS SOURCES ${T}/ocio_processor_cache_test.cpp ${_io_ocio_pc_srcs}
                    DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} SANITIZE -fsanitize=thread LIBS ${_io_gl_libs})
    io_test(test-ocio-processor-cache-tsan DIR "${B}/.ocio_processor_cache_tsan"
            ENV "${_io_tsan_env}"
            COMMAND $<TARGET_FILE:ocio_processor_cache_test_tsan> "${B}/.ocio_processor_cache_tsan")
    # test-ocio-processor-cache-renders-tsan: the same without the purges and the config changes during renders, whose
    # only reports with uninstrumented OpenColorIO libraries are false positives (CI's linux-sanitizers runs this one on
    # every pull request; the purges and config changes during renders run only in the weekly linux-tsan, which runs
    # both tests against a TSan-built OpenColorIO, #471, and locally on macOS)
    io_test(test-ocio-processor-cache-renders-tsan DIR "${B}/.ocio_processor_cache_renders_tsan"
            ENV "${_io_tsan_env}"
            COMMAND $<TARGET_FILE:ocio_processor_cache_test_tsan> --no-purge-during-renders --no-config-change-during-renders
                    "${B}/.ocio_processor_cache_renders_tsan")
  endif()

  # test-ocio-plugin-base: what the OCIO plug-ins share through OCIOPluginBase, with the version 1 config v1.ocio:
  # version 2 of ColorSpace, CDLTransform, FileTransform, LogConvert and LookTransform leaves alpha as it is (#723),
  # and a param change keeps the error of a config that doesn't load (#728)
  io_test_program(ocio_plugin_base_test OFX SOURCES ${T}/ocio_plugin_base_test.cpp ${_io_ocio_pc_srcs}
                  DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} LIBS ${_io_gl_libs})
  io_test(test-ocio-plugin-base ENV "OCIO=${T}/v1.ocio" COMMAND ocio_plugin_base_test "${T}")

  # test-ocio-features: the features of the OCIO plug-ins that follow the reference host's nodes (#766), with
  # ocio_features.ocio: OCIODisplay's Saturation, Direction Inverse and Matte overlay channel view, the Working Space of
  # OCIOCDLTransform and OCIOFileTransform, and OCIOLookTransform's Ignore Errors
  io_test_program(ocio_features_test OFX SOURCES ${T}/ocio_features_test.cpp ${_io_ocio_pc_srcs}
                  DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} LIBS ${_io_gl_libs})
  io_test(test-ocio-features ENV "OCIO=${T}/ocio_features.ocio" COMMAND ocio_features_test)
  # (-no-ocio: the Working Space with $OCIO unset, the raw config)
  io_test(test-ocio-features-no-ocio COMMAND ocio_features_test --no-ocio)
  set_tests_properties(test-ocio-features-no-ocio PROPERTIES ENVIRONMENT_MODIFICATION "OCIO=unset:")

  # test-ocio-v2: the OpenColorIO 2 features of OCIODisplay and OCIOColorSpace (#354) with the OCIO 2 config v2.ocio:
  # viewing rules, a shared view with a view transform, named transforms in the colorspace menus (-cascading: their
  # entries in a host with cascading menus, where a "/" in a name is not a submenu, #724)
  set(_io_ocio_v2_srcs ${_io_ocio_cdl_srcs})
  list(REMOVE_ITEM _io_ocio_v2_srcs ${S}/OCIO/OCIOCDLTransform.cpp)
  io_test_program(ocio_v2_test OFX SOURCES ${T}/ocio_v2_test.cpp ${S}/OCIO/OCIOColorSpace.cpp ${S}/OCIO/OCIODisplay.cpp
                  ${_io_ocio_v2_srcs} DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} LIBS ${_io_gl_libs})
  io_test(test-ocio-v2 ENV "OCIO=${T}/v2.ocio" COMMAND ocio_v2_test "${T}/test.ocio")
  io_test(test-ocio-v2-cascading ENV "OCIO=${T}/v2.ocio" COMMAND ocio_v2_test "${T}/test.ocio" --cascading)
  # -not-natron: OCIODisplay's display and view after a change of config, in a host without their menus (#718)
  io_test(test-ocio-v2-not-natron ENV "OCIO=${T}/v2.ocio" COMMAND ocio_v2_test "${T}/test.ocio" --not-natron)

  # test-ocio-default-*: the colorspaces, display and view of a new instance of OCIOColorSpace, OCIOLookTransform and
  # OCIODisplay (#720), with the configs of tests/ocio_default: version 2 takes the role scene_linear, as the reference
  # host, else the config's default role, else its first colorspace (-a: scene_linear and reference differ, -b: no
  # reference, -c1: no scene_linear, -c2: no scene_linear, reference or default, -builtin: OCIO's built-in cg config,
  # OpenColorIO 2.4 and later, else skipped, exit status 77); version 1 keeps reference; no declared default (always
  # saved); -b-not-natron: in a host that is not Natron; also (#783) the readers and writers (ReadPFM, WritePFM), the
  # node's own config file (-a), version 1's menu default and OCIOLookTransform's Look (-d: no reference, two looks;
  # -d-not-natron: its params with the node's own config file in a host that is not Natron); -a: the lookup of the usual
  # colorspace names (GenericOCIO::colorspaceNameInConfig()) in ocio_default/natron_names.ocio, Natron 2.6's names;
  # -nonascii: a.ocio, copied by the test into a folder whose name is not ASCII, which it sets $OCIO to
  io_test_program(ocio_default_test OFX SOURCES ${T}/ocio_default_test.cpp ${S}/OCIO/OCIOColorSpace.cpp ${S}/OCIO/OCIODisplay.cpp
                  ${S}/OCIO/OCIOLookTransform.cpp ${S}/PFM/ReadPFM.cpp ${S}/PFM/WritePFM.cpp ${S}/IOSupport/GenericWriter.cpp
                  ${_io_reader_srcs} ${_io_ocio_v2_srcs} DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs}
                  LIBS ${_io_gl_libs})
  foreach(_m a b c1 c2 d)
    io_test(test-ocio-default-${_m} ENV "OCIO=${T}/ocio_default/${_m}.ocio" COMMAND ocio_default_test ${_m})
  endforeach()
  io_test(test-ocio-default-b-not-natron ENV "OCIO=${T}/ocio_default/b.ocio" COMMAND ocio_default_test b --not-natron)
  io_test(test-ocio-default-d-not-natron ENV "OCIO=${T}/ocio_default/d.ocio" COMMAND ocio_default_test d --not-natron)
  io_test(test-ocio-default-builtin ENV "OCIO=ocio://cg-config-v2.2.0_aces-v1.3_ocio-v2.4" COMMAND ocio_default_test builtin)
  set_tests_properties(test-ocio-default-builtin PROPERTIES SKIP_RETURN_CODE 77)
  io_test(test-ocio-default-nonascii ENV "OCIO=${T}/ocio_default/a.ocio" COMMAND ocio_default_test nonascii)

  # test-ocio-named-transform: OCIONamedTransform (functional), with the hand-written configs of tests/ocio_nt: its
  # menu, renders, name lookup (aliases, case, an inactive name), errors, context params, mask, mix and premult, the
  # source's alpha kept bit for bit, config changes and loaded projects, in a Natron-like host with cascading menus;
  # -not-natron: in another host; -builtin: a built-in OCIO config (OpenColorIO 2.4 and later, else skipped, exit
  # status 77)
  io_test_program(ocio_named_transform_test OFX SOURCES ${T}/ocio_named_transform_test.cpp ${S}/OCIO/OCIONamedTransform.cpp
                  ${_io_ocio_v2_srcs} DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} LIBS ${_io_gl_libs})
  io_test(test-ocio-named-transform ENV "OCIO=${T}/ocio_nt/ntA.ocio" COMMAND ocio_named_transform_test "${T}/ocio_nt")
  io_test(test-ocio-named-transform-not-natron ENV "OCIO=${T}/ocio_nt/ntA.ocio"
          COMMAND ocio_named_transform_test "${T}/ocio_nt" --not-natron)
  io_test(test-ocio-named-transform-builtin ENV "OCIO=${T}/ocio_nt/ntA.ocio"
          COMMAND ocio_named_transform_test "${T}/ocio_nt" --builtin)
  set_tests_properties(test-ocio-named-transform-builtin PROPERTIES SKIP_RETURN_CODE 77)

  # ocio_parity_render: not a test, the render program of the OCIO parity tests with the reference host (the
  # reference-host parts of tests/nuke: tests/README.md, section 4d), built here so that a change that breaks it fails
  # the build
  io_test_program(ocio_parity_render OFX SOURCES ${T}/nuke/ocio_parity_render.cpp ${_io_ocio_pc_srcs}
                  DEFINITIONS ${_io_gl_defs} INCLUDES ${T} ${_io_gl_incs} LIBS ${_io_gl_libs})

  # test-ocio-static-params: the colorspace params of GenericOCIO and the like don't animate (#544): the descriptors,
  # the keys of a project saved when they animated, the menus, Swap Colorspaces and expressions, in a host that
  # animates strings and choices like Natron (and in another host)
  io_test_program(ocio_static_params_test OFX SOURCES ${T}/ocio_static_params_test.cpp ${S}/OCIO/OCIOColorSpace.cpp
                  ${S}/OCIO/OCIODisplay.cpp ${S}/OCIO/OCIOLookTransform.cpp ${S}/OCIO/OCIONamedTransform.cpp
                  ${S}/OCIO/OCIOPluginBase.cpp ${_io_gl_srcs}
                  ${_io_plugin_srcs} DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_gl_incs} LIBS ${_io_gl_libs})
  io_test(test-ocio-static-params ENV "${_io_swap_env}" COMMAND ocio_static_params_test)
  io_test(test-ocio-static-params-not-natron ENV "${_io_swap_env}" OCIO_STATIC_NOT_NATRON=1
          COMMAND ocio_static_params_test)

  # test-oiio-threads: OpenImageIO's thread pool is stopped when the last OIIO plug-in is unloaded, not the first one
  io_test_program(oiio_threadpool_test OFX SOURCES ${T}/oiio_threadpool_test.cpp ${_io_plugin_srcs} ${S}/OIIO/OIIOResize.cpp
                  INCLUDES ${S}/openfx/Support/Plugins/include)
  io_test(test-oiio-threads ENV "${_io_ocio_env}" COMMAND oiio_threadpool_test)
  if(IO_TESTS_SANITIZERS AND NOT WIN32)
    # test-oiio-threads-tsan: the same with ThreadSanitizer (the instances are counted from several threads, #250)
    io_test_program(oiio_threadpool_test_tsan OFX THREADS SOURCES ${T}/oiio_threadpool_test.cpp ${_io_plugin_srcs}
                    ${S}/OIIO/OIIOResize.cpp INCLUDES ${S}/openfx/Support/Plugins/include SANITIZE -fsanitize=thread)
    io_test(test-oiio-threads-tsan ENV "${_io_ocio_env}" "${_io_tsan_env}"
            COMMAND oiio_threadpool_test_tsan)
  endif()

  # test-oiio-edge: OIIOResize and OIIOText with degenerate inputs, and images they can't render (kOfxStatFailed and a
  # message, #494); OIIOResize keeps a size set before the Source is connected (#523); with OpenGL (OIIOText's interact)
  io_test_program(oiio_edge_test OFX SOURCES ${T}/oiio_edge_test.cpp ${_io_plugin_srcs} ${S}/OIIO/OIIOResize.cpp
                  ${S}/OIIO/OIIOText.cpp ${S}/SupportExt/ofxsOGLTextRenderer.cpp ${S}/SupportExt/ofxsOGLFontData.cpp
                  INCLUDES ${S}/openfx/Support/Plugins/include LIBS ${_io_gl_libs})
  io_test(test-oiio-edge ENV "${_io_ocio_env}" COMMAND oiio_edge_test)

  # test-reader-window: ReadOIIO, ReadPFM and ReadPNG (with libpng): render windows narrower than the image, render
  # scale 1/2, files rewritten while rendering, ReadOIIO's multi-resolution files (#73, #563, #566) and the reduced
  # resolutions of JPEG, JPEG 2000 and HTJ2K files (#73), with AddressSanitizer
  set(_io_rw_srcs ${S}/OIIO/ReadOIIO.cpp ${S}/OIIO/OIIOGlobal.cpp ${S}/PFM/ReadPFM.cpp)
  set(_io_rw_defs "")
  set(_io_rw_libs "")
  if(_io_t_png)
    list(APPEND _io_rw_srcs ${S}/PNG/ReadPNG.cpp)
    set(_io_rw_defs HAVE_PNG)
    set(_io_rw_libs io_png)
  endif()
  # OpenEXR (linked by io_tests_ofx when found) writes the 2-part MIP-mapped EXR of test-reader-window-multiplane (#73)
  if(TARGET OpenEXR::OpenEXR)
    list(APPEND _io_rw_defs HAVE_OPENEXR)
  endif()
  # also UBSan's signed-integer-overflow check, stopping at the first error (PNG offsets near the limits of an int at
  # scales 1/2 and 1/4, #371; tiled data windows that end near INT_MAX, #466; windows at the limits of int, #485), not
  # on MS Windows
  set(_io_rw_sanitize ${_io_asan} -fsanitize=signed-integer-overflow -fno-sanitize-recover=signed-integer-overflow)
  # (READ_OIIO_COUNT_OPENS: ReadOIIO counts the files it opens, which the test checks for a render, #73)
  io_test_program(reader_window_test OFX THREADS SOURCES ${T}/reader_window_test.cpp ${_io_rw_srcs} ${_io_reader_srcs}
                  DEFINITIONS ${_io_rw_defs} READ_OIIO_COUNT_OPENS INCLUDES ${S}/PFM ${S}/PNG SANITIZE ${_io_rw_sanitize}
                  LIBS ${_io_rw_libs})
  io_test(test-reader-window DIR "${B}/.reader_window" ENV "${_io_ocio_env}" "${_io_asan_env}"
          COMMAND $<TARGET_FILE:reader_window_test> "${B}/.reader_window")
  # the 2-part EXR tests (also MIP-mapped parts, #73), in a Natron-like host (the second run of reader_window_test)
  io_test(test-reader-window-multiplane DIR "${B}/.reader_window_multiplane" ENV "${_io_ocio_env}" "${_io_asan_env}"
          READER_WINDOW_MULTIPLANE=1 COMMAND $<TARGET_FILE:reader_window_test> "${B}/.reader_window_multiplane")
  # test-reader-window-raw-fringes (#647, #704, with LibRaw): the colour fringes of LibRaw's half-size image of Bayer
  # and X-Trans files at an edge (a stock LibRaw, or one centred by the half-size centring patch: a NOTE says which),
  # ReadOIIO at scale 1/2 from that level (or level 0 halved without Natron's OpenImageIO), and a LinearRaw DNG read at
  # full resolution (#703). OMP_NUM_THREADS=1: a stock LibRaw built with OpenMP races on the X-Trans half size (both
  # rows of a block write its pixel), which would make its decodes differ
  if(_io_t_libraw)
    io_test(test-reader-window-raw-fringes DIR "${B}/.reader_window_raw_fringes" ENV "${_io_ocio_env}" "${_io_asan_env}"
            READER_WINDOW_RAW_FRINGES=1 OMP_NUM_THREADS=1 COMMAND $<TARGET_FILE:reader_window_test> "${B}/.reader_window_raw_fringes")
  endif()

  # test-oiio-layer-menu: ReadOIIO's output-layer menu rebuilt on the main thread while render threads render the
  # same instance and call isIdentity (#298), in a Natron-like host, with assert() (the menu's size in decodePlane)
  set(_io_layer_menu_srcs ${T}/oiio_layer_menu_test.cpp ${S}/OIIO/ReadOIIO.cpp ${S}/OIIO/OIIOGlobal.cpp ${_io_reader_srcs})
  io_test_program(oiio_layer_menu_test OFX THREADS SOURCES ${_io_layer_menu_srcs})
  io_test(test-oiio-layer-menu DIR "${B}/.oiio_layer_menu" ENV "${_io_ocio_env}"
          COMMAND $<TARGET_FILE:oiio_layer_menu_test> "${B}/.oiio_layer_menu")
  if(IO_TESTS_SANITIZERS AND NOT WIN32)
    # test-oiio-layer-menu-tsan: the same with ThreadSanitizer, without assert() (which would stop it before the report)
    io_test_program(oiio_layer_menu_test_tsan OFX THREADS SOURCES ${_io_layer_menu_srcs} DEFINITIONS NDEBUG
                    SANITIZE -fsanitize=thread)
    io_test(test-oiio-layer-menu-tsan DIR "${B}/.oiio_layer_menu_tsan" ENV "${_io_ocio_env}"
            "${_io_tsan_env}" COMMAND $<TARGET_FILE:oiio_layer_menu_test_tsan> "${B}/.oiio_layer_menu_tsan")
  endif()

  # test-oiio-ocio-reload: ReadOIIO renders on one thread while the main thread sets its OCIO config file param, again
  # and again, to $OCIO and to a missing file: the renders' persistent warning read the config of the main thread
  # (GenericOCIO::mainConfig()), which Natron crashed on, on a null config
  set(_io_ocio_reload_srcs ${T}/oiio_ocio_reload_test.cpp ${S}/OIIO/ReadOIIO.cpp ${S}/OIIO/OIIOGlobal.cpp ${_io_reader_srcs})
  io_test_program(oiio_ocio_reload_test OFX THREADS SOURCES ${_io_ocio_reload_srcs})
  io_test(test-oiio-ocio-reload DIR "${B}/.oiio_ocio_reload" ENV "${_io_ocio_env}"
          COMMAND $<TARGET_FILE:oiio_ocio_reload_test> "${B}/.oiio_ocio_reload")
  if(IO_TESTS_SANITIZERS AND NOT WIN32)
    # test-oiio-ocio-reload-tsan: the same with ThreadSanitizer, which reported the data race on every run without the
    # fix on macOS. Its config changes during renders give false positives with uninstrumented OpenColorIO libraries
    # (see test-ocio-processor-cache-renders-tsan below, and tests/tsan.supp): CI's linux-sanitizers job excludes it,
    # and the weekly linux-tsan runs it against a TSan-built OpenColorIO (#471); it also runs locally on macOS
    io_test_program(oiio_ocio_reload_test_tsan OFX THREADS SOURCES ${_io_ocio_reload_srcs} DEFINITIONS NDEBUG
                    SANITIZE -fsanitize=thread)
    io_test(test-oiio-ocio-reload-tsan DIR "${B}/.oiio_ocio_reload_tsan" ENV "${_io_ocio_env}"
            "${_io_tsan_env}" COMMAND $<TARGET_FILE:oiio_ocio_reload_test_tsan> "${B}/.oiio_ocio_reload_tsan")
  endif()

  # test-oiio-one-channel: ReadOIIO's output components and pixels for files of one channel (and of a channel and
  # alpha, or a one-channel layer and another layer), by channel name, as the reference host reads them (tests/nuke),
  # and grey TIFF files whose PhotometricInterpretation is MinIsWhite (#595); -multiplane: also the Output Layer menu,
  # a layer picked in it and a Read restored from an old project, in a Natron-like host
  io_test_program(oiio_one_channel_test OFX SOURCES ${T}/oiio_one_channel_test.cpp ${S}/OIIO/ReadOIIO.cpp
                  ${S}/OIIO/OIIOGlobal.cpp ${_io_reader_srcs})
  io_test(test-oiio-one-channel DIR "${B}/.oiio_one_channel" ENV "${_io_ocio_env}"
          COMMAND $<TARGET_FILE:oiio_one_channel_test> "${B}/.oiio_one_channel")
  io_test(test-oiio-one-channel-multiplane DIR "${B}/.oiio_one_channel_multiplane" ENV "${_io_ocio_env}"
          COMMAND $<TARGET_FILE:oiio_one_channel_test> "${B}/.oiio_one_channel_multiplane" --multiplane)

  # test-oiio-colorspace (#644): ReadOIIO's Input Colorspace from the oiio:ColorSpace of a file (lin_p3d65_scene,
  # lin_rec2020_scene, lin_rec709_scene, srgb_rec709_scene, g22_rec709_scene...): the colorspace of the config by name
  # or alias, by Color Interop ID, or as OCIO identifies it (built-in configs, and the ACES 1.2 config of
  # IO_TESTS_ACES_1_2_CONFIG, else a SKIP line), else the guess from the bit depth with a persistent warning
  # (tests/test.ocio, and a copy without rec709 for 8-bit PPM and TIFF files); the names of Natron 2.6's natron config
  # (ocio_default/natron_names.ocio: an AdobeRGB file); the pixels against OCIO's conversion;
  # OpenEXR files, Ultra HDR JPEG files (a SKIP line without libuhdr), a PPM file (a SKIP line if OpenImageIO doesn't
  # read it as Rec709), and a TIFF file with an ICC profile name
  # (the test writes its EXR files with OpenEXR, linked by io_tests_ofx when found)
  if(TARGET OpenEXR::OpenEXR)
    io_test_program(oiio_colorspace_test OFX SOURCES ${T}/oiio_colorspace_test.cpp ${S}/OIIO/ReadOIIO.cpp
                    ${S}/OIIO/OIIOGlobal.cpp ${_io_reader_srcs})
    # IO_TESTS_ACES_1_2_DOWNLOAD: the config.ocio of OpenColorIO-Configs' aces_1.2 at 3af87f1, with its LICENSE.md and the
    # .spi1d luts, but not the .spi3d ones (431 MB): a truncated config, whose Output colorspaces don't work (the test
    # doesn't use them). Under a lock on IO_TESTS_ASSETS_DIR (build directories configured at the same time share it),
    # the archive is downloaded there (3 tries, 5 s apart), unless it is there with its SHA-256, checked, and unpacked
    # into a temporary directory, which is checked (config.ocio and the luts) and then renamed; the stamp .sha256 in
    # it, written last, says that it is complete, and which archive it holds. Done again when the stamp is missing or
    # differs. Any failure stops the configuration, without a stamp, and removes the partial files.
    set(_io_aces12 "${IO_TESTS_ACES_1_2_CONFIG}")
    if(NOT _io_aces12 AND IO_TESTS_ACES_1_2_DOWNLOAD)
      set(_io_aces12_dir "${IO_TESTS_ASSETS_DIR}/${_io_aces12_name}")
      set(_io_aces12_archive "${_io_aces12_dir}.tar.xz")
      set(_io_aces12 "${_io_aces12_dir}/aces_1.2/config.ocio")
      function(_io_aces12_fail _what)
        file(REMOVE_RECURSE "${_io_aces12_dir}.tmp" "${_io_aces12_archive}.part")
        message(FATAL_ERROR "${_what}\n"
                "Set IO_TESTS_ACES_1_2_CONFIG to a local aces_1.2/config.ocio, or IO_TESTS_ACES_1_2_DOWNLOAD=OFF.")
      endfunction()
      file(MAKE_DIRECTORY "${IO_TESTS_ASSETS_DIR}")
      file(LOCK "${IO_TESTS_ASSETS_DIR}/.lock" GUARD PROCESS TIMEOUT 600 RESULT_VARIABLE _io_lock)
      if(NOT _io_lock EQUAL 0)
        # (no cleanup: the partial files belong to the configure that holds the lock)
        message(FATAL_ERROR "Failed to lock ${IO_TESTS_ASSETS_DIR}/.lock: ${_io_lock}")
      endif()
      set(_io_stamp "")
      if(EXISTS "${_io_aces12_dir}/.sha256")
        file(READ "${_io_aces12_dir}/.sha256" _io_stamp)
        string(STRIP "${_io_stamp}" _io_stamp)
      endif()
      if(NOT _io_stamp STREQUAL _io_aces12_sha256)
        set(_io_sha "")
        if(EXISTS "${_io_aces12_archive}")
          file(SHA256 "${_io_aces12_archive}" _io_sha)
        endif()
        set(_io_msg "")
        foreach(_io_try 1 2 3)
          if(_io_sha STREQUAL _io_aces12_sha256)
            break()
          endif()
          if(_io_try GREATER 1)
            execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 5)
          endif()
          message(STATUS "Downloading ${IO_TESTS_ACES_1_2_URL} (try ${_io_try} of 3)")
          file(DOWNLOAD "${IO_TESTS_ACES_1_2_URL}" "${_io_aces12_archive}.part" STATUS _io_status TLS_VERIFY ON
               INACTIVITY_TIMEOUT 60)
          list(GET _io_status 0 _io_code)
          if(_io_code EQUAL 0)
            file(SHA256 "${_io_aces12_archive}.part" _io_sha)
            if(_io_sha STREQUAL _io_aces12_sha256)
              file(RENAME "${_io_aces12_archive}.part" "${_io_aces12_archive}" RESULT _io_result)
              if(NOT _io_result EQUAL 0)
                set(_io_msg "${_io_result}")
                set(_io_sha "")
              endif()
            else()
              set(_io_msg "SHA-256 ${_io_sha}, expected ${_io_aces12_sha256}")
            endif()
          else()
            list(GET _io_status 1 _io_msg)
          endif()
          file(REMOVE "${_io_aces12_archive}.part")
        endforeach()
        if(NOT _io_sha STREQUAL _io_aces12_sha256)
          _io_aces12_fail("Failed to download ${IO_TESTS_ACES_1_2_URL}: ${_io_msg}")
        endif()
        file(REMOVE_RECURSE "${_io_aces12_dir}.tmp" "${_io_aces12_dir}")
        file(MAKE_DIRECTORY "${_io_aces12_dir}.tmp")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xf "${_io_aces12_archive}"
                        WORKING_DIRECTORY "${_io_aces12_dir}.tmp" RESULT_VARIABLE _io_result)
        # (cmake -E tar can exit with 0 on a truncated archive: the files are checked too)
        file(GLOB _io_luts "${_io_aces12_dir}.tmp/aces_1.2/luts/*.spi1d")
        list(LENGTH _io_luts _io_nluts)
        if(NOT _io_result EQUAL 0 OR NOT EXISTS "${_io_aces12_dir}.tmp/aces_1.2/config.ocio"
           OR NOT _io_nluts EQUAL _io_aces12_luts)
          _io_aces12_fail("Failed to unpack ${_io_aces12_archive}: status ${_io_result}, ${_io_nluts} luts")
        endif()
        file(RENAME "${_io_aces12_dir}.tmp" "${_io_aces12_dir}" RESULT _io_result)
        if(NOT _io_result EQUAL 0)
          _io_aces12_fail("Failed to rename ${_io_aces12_dir}.tmp: ${_io_result}")
        endif()
        file(WRITE "${_io_aces12_dir}/.sha256" "${_io_aces12_sha256}\n")
      endif()
      file(LOCK "${IO_TESTS_ASSETS_DIR}/.lock" RELEASE)
    endif()
    io_test(test-oiio-colorspace DIR "${B}/.oiio_colorspace" ENV "${_io_ocio_env}"
            "IO_TEST_ACES_1_2_OCIO=${_io_aces12}"
            "IO_TEST_NATRON_NAMES_OCIO=${T}/ocio_default/natron_names.ocio"
            COMMAND $<TARGET_FILE:oiio_colorspace_test> "${B}/.oiio_colorspace")
  endif()

  # test-reader-late-guess: a file that is missing when the File is set (GenericReader can't guess its params then),
  # there when the project loads: its params are guessed then (guessParamsPending), but not those the user set, nor
  # those of a project saved without that param; the frame range of a sequence or a video, as an edit of the file name
  # finds it (not that the user set), and a video's frame rate and Start Timecode; the proxy scale of a proxy file
  # that was missing (proxyScalePending), but not a Proxy threshold that the user set; ReadOIIO (a JPEG file, a JPEG
  # sequence, numbered stills) and ReadEXR (written with OpenImageIO), ReadFFmpeg (a MOV file, written by the ffmpeg CLI)
  set(_io_late_guess_srcs ${T}/reader_late_guess_test.cpp ${S}/OIIO/ReadOIIO.cpp ${S}/OIIO/OIIOGlobal.cpp
                          ${S}/FFmpeg/ReadFFmpeg.cpp ${S}/FFmpeg/FFmpegFile.cpp ${S}/FFmpeg/PixelFormat.cpp ${_io_reader_srcs})
  set(_io_late_guess_defs)
  if(_io_t_exr)
    list(APPEND _io_late_guess_srcs ${S}/EXR/ReadEXR.cpp)
    set(_io_late_guess_defs IO_TESTS_WITH_EXR)
  endif()
  io_test_program(reader_late_guess_test OFX THREADS SOURCES ${_io_late_guess_srcs} DEFINITIONS ${_io_late_guess_defs})
  io_test(test-reader-late-guess DIR "${B}/.reader_late_guess" ENV "${_io_ocio_env}"
          COMMAND $<TARGET_FILE:reader_late_guess_test> "${B}/.reader_late_guess")

  # test-png-corrupt: ReadPNG and WritePNG on libpng errors (#235): corrupt PNG files fail cleanly (no crash, no
  # AddressSanitizer report, no leak); an image offset out of range and a huge image (#276, #297). With
  # AddressSanitizer and UBSan's signed-integer-overflow check, which aborts (not on MS Windows); also the colorspaces
  # that ReadPNG and WritePNG pick in ocio_default/natron_names.ocio (Natron 2.6's names)
  if(_io_t_png)
    set(_io_png_san ${_io_asan} -fsanitize=signed-integer-overflow -fno-sanitize-recover=signed-integer-overflow)
    io_test_program(png_corrupt_test OFX THREADS SOURCES ${T}/png_corrupt_test.cpp ${S}/PNG/ReadPNG.cpp ${S}/PNG/WritePNG.cpp
                    ${S}/IOSupport/GenericWriter.cpp ${S}/IOSupport/ICCProfile.cpp ${_io_reader_srcs} INCLUDES ${S}/PNG
                    SANITIZE ${_io_png_san} LIBS io_png)
    io_test(test-png-corrupt DIR "${B}/.png_corrupt" ENV "${_io_ocio_env}" "${_io_asan_env}"
            "IO_TEST_NATRON_NAMES_OCIO=${T}/ocio_default/natron_names.ocio"
            COMMAND $<TARGET_FILE:png_corrupt_test> "${B}/.png_corrupt")
  endif()

  # test-reader-window-host: the same readers and ReadFFmpeg, in a bundle of their own, rendered by reader_window_host
  # (hostdemo/reader_window.cpp), a host built on HostSupport (OfxHost: with IO_HOSTDEMO_TESTS, or
  # OFX_BUILD_HOSTSUPPORT) and hostDemo's host classes; hostdemo/reader_window.sh writes the files with oiiotool and
  # ffmpeg (skipped without oiiotool). Not with IO_HOSTDEMO_TESTS: io-reader-window (../CMakeLists.txt) then runs the
  # same script and host source on the same readers, those of the installed (Release) IO.ofx bundle (#499); the
  # in-process test-reader-window keeps the asserts-on renders of the same kinds of windows. The check needs the
  # target io_reader_window, which ../CMakeLists.txt defines before add_subdirectory(tests). The bundle is still
  # built, for test-exit-without-unload and test-raw-unload.
  if(TARGET OfxHost AND IO_BASH)
    set(_io_hd "${S}/openfx/HostSupport/examples")
    # io_hostdemo_program(<name> <source> [LIBS <lib>...]): a host built on HostSupport (OfxHost) and hostDemo's host
    # classes. It links libtbbmalloc if found (see io_tests_ofx): when the host unloads the bundle, the bundle no
    # longer keeps libtbbmalloc loaded, but libtbb may stay loaded (with a library that can't be unloaded, such as
    # OpenVDB, which MacPorts' OpenImageIO links), and its static destructor frees through the unmapped libtbbmalloc
    # at exit. (Only on macOS, where ld64 keeps the unreferenced library: GNU ld's --as-needed drops it on Linux and
    # MSYS2.)
    function(io_hostdemo_program name src)
      cmake_parse_arguments(PARSE_ARGV 2 P "" "" "LIBS")
      if(IO_TESTS_TBBMALLOC_LIBRARY)
        list(APPEND P_LIBS "${IO_TESTS_TBBMALLOC_LIBRARY}")
      endif()
      add_executable(${name} ${src} "${_io_hd}/hostDemoClipInstance.cpp" "${_io_hd}/hostDemoEffectInstance.cpp"
                     "${_io_hd}/hostDemoHostDescriptor.cpp" "${_io_hd}/hostDemoParamInstance.cpp")
      target_compile_options(${name} PRIVATE -O0 -g)
      target_include_directories(${name} PRIVATE "${_io_hd}")
      target_link_libraries(${name} PRIVATE OfxHost ${P_LIBS})
      set_target_properties(${name} PROPERTIES CXX_STANDARD ${OFX_CXX_STANDARD} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    endfunction()
    # the bundle, with the flags of the tests that link the plug-ins
    set(_io_rw_bundle "${B}/.reader_window_host/plugins/ReaderWindow.ofx.bundle/Contents/${ARCHDIR}")
    add_library(io_reader_window_plugins MODULE ${_io_rw_srcs} ${S}/FFmpeg/ReadFFmpeg.cpp ${S}/FFmpeg/FFmpegFile.cpp
                ${S}/FFmpeg/PixelFormat.cpp ${_io_reader_srcs} ${_io_ofx_support})
    target_compile_options(io_reader_window_plugins PRIVATE -O0 -g)
    target_compile_definitions(io_reader_window_plugins PRIVATE ${_io_rw_defs})
    target_include_directories(io_reader_window_plugins PRIVATE ${S}/PFM ${S}/PNG)
    target_link_libraries(io_reader_window_plugins PRIVATE io_tests_ofx ${_io_rw_libs})
    if(_io_libraw_openmp)
      ofx_target_openmp(io_reader_window_plugins)
    endif()
    # only the OFX entry points are exported, the same two that add_ofx_plugin exports from the real bundles (it also
    # compiles with hidden visibility; the export list alone is enough here): with GCC, the GNU unique symbols (the
    # static variables of inline functions and templates) in the dynamic symbol table make dlclose() a no-op on Linux,
    # so the binary stayed loaded after the unload (#264)
    if(APPLE)
      set(_io_rw_exports "${S}/openfx/Support/include/osxSymbols")
      target_link_options(io_reader_window_plugins PRIVATE "LINKER:-exported_symbols_list,${_io_rw_exports}")
    elseif(CMAKE_SYSTEM_NAME MATCHES "Linux|FreeBSD")
      set(_io_rw_exports "${S}/openfx/Support/include/linuxSymbols")
      target_link_options(io_reader_window_plugins PRIVATE "LINKER:--version-script=${_io_rw_exports}")
    endif()
    if(_io_rw_exports)
      set_property(TARGET io_reader_window_plugins APPEND PROPERTY LINK_DEPENDS "${_io_rw_exports}")
    endif()
    set_target_properties(io_reader_window_plugins PROPERTIES CXX_STANDARD ${OFX_CXX_STANDARD} CXX_STANDARD_REQUIRED ON
                          CXX_EXTENSIONS OFF PREFIX "" SUFFIX ".ofx" OUTPUT_NAME ReaderWindow
                          LIBRARY_OUTPUT_DIRECTORY "${_io_rw_bundle}" RUNTIME_OUTPUT_DIRECTORY "${_io_rw_bundle}")
    foreach(_c ${CMAKE_CONFIGURATION_TYPES})
      string(TOUPPER "${_c}" _c)
      set_target_properties(io_reader_window_plugins PROPERTIES LIBRARY_OUTPUT_DIRECTORY_${_c} "${_io_rw_bundle}"
                            RUNTIME_OUTPUT_DIRECTORY_${_c} "${_io_rw_bundle}")
    endforeach()
    if(NOT TARGET io_reader_window)
      io_hostdemo_program(reader_window_host ${T}/hostdemo/reader_window.cpp)
      io_test(test-reader-window-host ENV "${_io_ocio_env}"
              COMMAND "${IO_BASH}" "${T}/hostdemo/reader_window.sh" $<TARGET_FILE:reader_window_host>
                      "${B}/.reader_window_host/plugins" "${B}/.reader_window_host/work")
      set_tests_properties(test-reader-window-host PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    # test-exit-without-unload: a host that renders ReadOIIO, destroys its instance and exits without
    # kOfxActionUnload, 10 times, must exit (#250); linked with OpenImageIO, whose pool it also checks
    io_hostdemo_program(exit_without_unload ${T}/hostdemo/exit_without_unload.cpp LIBS OpenImageIO::OpenImageIO)
    add_dependencies(exit_without_unload io_reader_window_plugins)
    io_test(test-exit-without-unload ENV "${_io_ocio_env}"
            COMMAND "${IO_BASH}" "${T}/hostdemo/exit_without_unload.sh" $<TARGET_FILE:exit_without_unload>
                    "${B}/.reader_window_host/plugins" "${B}/.exit_without_unload")
    set_tests_properties(test-exit-without-unload PROPERTIES SKIP_RETURN_CODE 77)
    # test-raw-unload: a host that renders a DNG file with ReadOIIO (LibRaw: OpenMP on Linux and MS Windows), unloads
    # the plug-ins, keeps running, then exits, 5 times: the OpenMP runtime loaded after the render must still be loaded
    # after the unload, and no run may crash (#239); not linked with OpenImageIO, LibRaw or OpenMP (only libtbbmalloc,
    # see io_hostdemo_program), so that nothing else keeps them loaded
    io_hostdemo_program(raw_unload ${T}/hostdemo/raw_unload.cpp)
    add_dependencies(raw_unload io_reader_window_plugins)
    io_test(test-raw-unload ENV "${_io_ocio_env}"
            COMMAND "${IO_BASH}" "${T}/hostdemo/raw_unload.sh" $<TARGET_FILE:raw_unload>
                    "${B}/.reader_window_host/plugins" "${B}/.raw_unload")
    set_tests_properties(test-raw-unload PROPERTIES SKIP_RETURN_CODE 77)
  else()
    message(STATUS "tests: no test-reader-window-host, test-exit-without-unload or test-raw-unload (they need HostSupport, e.g. IO_HOSTDEMO_TESTS=ON or OFX_BUILD_HOSTSUPPORT=ON, and bash)")
  endif()

  if(_io_t_exr)
    # test-exr: ReadEXR: pixels, data/display windows, UINT, a truncated file, concurrent renders
    # (with OIIOGlobal.cpp: the test creates OIIO plug-in instances' OIIOThreadsUser while ReadEXR renders, #250)
    # (with ReadOIIO: ReadEXR presents the same planes in a multi-planar host, test-exr-multiplanar, #386)
    set(_io_exr_srcs ${T}/exr_read_test.cpp ${S}/EXR/ReadEXR.cpp ${S}/OIIO/ReadOIIO.cpp ${S}/OIIO/OIIOGlobal.cpp ${_io_reader_srcs})
    io_test_program(exr_read_test OFX THREADS SOURCES ${_io_exr_srcs} INCLUDES ${S}/EXR ${S}/OIIO)
    io_test(test-exr DIR "${B}/.exr_read" ENV "${_io_ocio_env}" COMMAND $<TARGET_FILE:exr_read_test> "${B}/.exr_read")
    io_test(test-exr-multiplanar DIR "${B}/.exr_read_multiplanar" ENV "${_io_ocio_env}"
            COMMAND $<TARGET_FILE:exr_read_test> --multiplanar "${B}/.exr_read_multiplanar")
    # bench-exr (not a test, not built by default: cmake --build <dir> --target bench-exr): ReadEXR's render time on
    # 2048x1556 RGBA half files, ZIP, PIZ and DWAA (EXR_THREADS: OpenEXR's thread count). exr_read_test, optimized
    # (-O2 after io_test_program's -O0: the last one wins), as the plug-in is in a release build.
    io_test_program(exr_read_bench OFX THREADS SOURCES ${_io_exr_srcs} INCLUDES ${S}/EXR ${S}/OIIO)
    target_compile_options(exr_read_bench PRIVATE -O2)
    set_target_properties(exr_read_bench PROPERTIES EXCLUDE_FROM_ALL ON)
    add_custom_target(bench-exr
      COMMAND "${CMAKE_COMMAND}" -E rm -rf "${B}/.exr_bench"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${B}/.exr_bench"
      COMMAND "${CMAKE_COMMAND}" -E env "${_io_ocio_env}" $<TARGET_FILE:exr_read_bench> --bench "${B}/.exr_bench"
      DEPENDS exr_read_bench WORKING_DIRECTORY "${B}" USES_TERMINAL VERBATIM)

    # test-ofx14 and test-ofx14-scan: every plug-in of IO.ofx (the sources of the IO target; the SeExpr and PNG ones
    # if the bundle has them), in the OFX 1.4-only host of ofx_test_host.h, and in the full host, with OpenGL render
    # support
    set(_io_ofx14_srcs ${T}/ofx14_host_test.cpp
      ${S}/EXR/ReadEXR.cpp ${S}/EXR/WriteEXR.cpp
      ${S}/FFmpeg/ReadFFmpeg.cpp ${S}/FFmpeg/WriteFFmpeg.cpp ${S}/FFmpeg/FFmpegFile.cpp ${S}/FFmpeg/PixelFormat.cpp
      ${S}/OIIO/ReadOIIO.cpp ${S}/OIIO/WriteOIIO.cpp ${S}/OIIO/OIIOGlobal.cpp ${S}/OIIO/OIIOText.cpp ${S}/OIIO/OIIOResize.cpp
      ${S}/PFM/ReadPFM.cpp ${S}/PFM/WritePFM.cpp
      ${_io_ocio_plugin_srcs}
      ${S}/IOSupport/GenericReader.cpp ${S}/IOSupport/ExrThreads.cpp ${S}/IOSupport/GenericWriter.cpp ${S}/IOSupport/GenericOCIO.cpp
      ${S}/IOSupport/ICCProfile.cpp ${S}/IOSupport/GenericOCIOOpenGL.cpp ${S}/IOSupport/glsl.cpp ${S}/IOSupport/SequenceParsing/SequenceParsing.cpp
      ${S}/RunScript/RunScript.cpp ${S}/RunScript/RunScriptWin32.cpp
      ${S}/SupportExt/ofxsMultiPlane.cpp ${S}/SupportExt/ofxsThreadSuite.cpp
      ${S}/SupportExt/ofxsFileOpen.cpp ${S}/SupportExt/ofxsLut.cpp ${S}/SupportExt/ofxsOGLTextRenderer.cpp
      ${S}/SupportExt/ofxsOGLFontData.cpp ${S}/SupportExt/ofxsRamp.cpp ${S}/SupportExt/ofxsGenerator.cpp
      ${S}/SupportExt/ofxsTransformInteract.cpp ${S}/SupportExt/ofxsRectangleInteract.cpp ${S}/SupportExt/ofxsOGLUtilities.cpp
      ${S}/SupportExt/glad/glad.cpp ${S}/SupportExt/glad/gladegl.cpp ${T}/offscreen_gl_context.cpp)
    set(_io_ofx14_libs ${_io_gl_libs})
    if(_io_t_seexpr)
      list(APPEND _io_ofx14_srcs ${S}/SeExpr/SeExpr.cpp ${S}/SeExpr/SeGrain.cpp ${S}/SeExpr/SeNoise.cpp ${S}/SupportExt/ofxsGrainFit.cpp)
      list(APPEND _io_ofx14_libs SeExpr::SeExpr)
    endif()
    if(_io_t_png)
      list(APPEND _io_ofx14_srcs ${S}/PNG/ReadPNG.cpp ${S}/PNG/WritePNG.cpp)
      list(APPEND _io_ofx14_libs io_png)
    endif()
    set(_io_ofx14_incs ${S}/EXR ${S}/OCIO ${S}/PFM ${S}/PNG ${S}/SeExpr ${S}/SupportExt/glad ${S}/openfx/Support/Plugins/include)
    # OFX14_GLCTX's offscreen OpenGL context (_io_glctx): only ofx14_host_test links EGL, not the sanitizer variants,
    # which don't use OFX14_GLCTX
    io_test_program(ofx14_host_test OFX THREADS SOURCES ${_io_ofx14_srcs}
                    DEFINITIONS ${_io_gl_defs} ${_io_glctx_defs} INCLUDES ${_io_ofx14_incs} LIBS ${_io_ofx14_libs} ${_io_glctx_libs})
    set(_p $<TARGET_FILE:ofx14_host_test>)
    # io_ofx14_test(<name> [ENV <var=value>...] [ARGS <arg>...]): a run of ofx14_host_test with $OCIO and the variables
    # of its host variant (see ofx14_host_test.cpp), in its own work directory
    function(io_ofx14_test name)
      cmake_parse_arguments(PARSE_ARGV 1 P "" "" "ENV;ARGS")
      io_test(${name} DIR "${B}/.${name}" ENV "${_io_ocio_env}" ${P_ENV} COMMAND ${_p} ${P_ARGS} "${B}/.${name}")
    endfunction()
    # the OFX 1.4-only host; an OFX 1.1 host; OFX 1.4 with the optional OpenGL render suite and a sequential render
    # status of 0; the host of DaVinci Resolve (#455); the full host
    io_ofx14_test(test-ofx14)
    io_ofx14_test(test-ofx14-11 ENV OFX14_LEVEL=11)
    io_ofx14_test(test-ofx14-gl ENV OFX14_GL=1 OFX14_SEQSTATUS=0)
    io_ofx14_test(test-ofx14-resolve ENV OFX14_GL=1 OFX14_HOSTNAME=DaVinciResolve)
    io_ofx14_test(test-ofx14-full ARGS --full)
    # test-ofx14-no-ocio: every plug-in with no OCIO config ($OCIO empty, the same as unset; MS Windows deletes
    # the variable): no action may crash (OCIOLookTransform's Append dereferenced the NULL config). The OCIO plug-ins and
    # the readers' and writers' colour conversions then fail their renders with an error, as they should, so only the
    # end of the run is checked (its "Result:" line, which a crash never prints), not the exit status.
    io_test(test-ofx14-no-ocio DIR "${B}/.ofx14-no-ocio" ENV "OCIO=" COMMAND ${_p} "${B}/.ofx14-no-ocio")
    set_tests_properties(test-ofx14-no-ocio PROPERTIES PASS_REGULAR_EXPRESSION "Result: failures=[0-9]+")
    # the overlays (#201): in the full host with overlays and the DrawSuite (a stub that checks the draw context and
    # counts the calls), each entry of each overlay (V1, and V2 where the plug-in has one) gets Draw without and with a
    # draw context, the pen, key and focus actions: V2 draws with the DrawSuite only, V1 never with it; on macOS and
    # Linux, also with an offscreen OpenGL context during the overlay actions, in the OFX 1.4-only host (V1 only) and
    # the full host: V1 draws pixels, V2 none
    io_ofx14_test(test-ofx14-full-overlays ENV OFX14_OVERLAYS=1 OFX14_DRAWSUITE=1 ARGS --full)
    if(_io_glctx)
      io_ofx14_test(test-ofx14-overlays-glctx ENV OFX14_GLCTX=1)
      io_ofx14_test(test-ofx14-full-overlays-glctx ENV OFX14_OVERLAYS=1 OFX14_DRAWSUITE=1 OFX14_GLCTX=1 ARGS --full)
    endif()
    # instanceChanged (kOfxChangePluginEdited) sent from inside the plug-ins' setValue (#459): every plug-in in the
    # full host, once the instance is created (as Natron does on its main thread); SeNoise in the OFX 1.1 host, also
    # during CreateInstance (beyond the spec, ofxCore.h), where its conversion of its default center must not count as
    # a user edit (every plug-in is run so in the full host, test-ofx14-full-setvalue-create)
    io_ofx14_test(test-ofx14-full-setvalue ENV OFX14_SETVALUE_CHANGED=1 ARGS --full)
    # test-ofx14-full-setvalue-create (#531, #549): every plug-in in the full host, also during CreateInstance (beyond
    # the spec): the readers and writers (#531) and the OCIO plug-ins (#549) crashed in GenericOCIO's constructor, whose
    # setValue reached their changedParam(). OFX14_SETINT sets a colorspace menu index that doesn't match the
    # colorspace string (as when a project with a non-default colorspace is loaded: the menus are not saved), so
    # GenericOCIO sets the menu there; ofx14_host_test fails if no tested plug-in has that param
    io_ofx14_test(test-ofx14-full-setvalue-create
      ENV OFX14_SETVALUE_CHANGED=2 OFX14_SETINT=ocioInputSpaceIndex=1 ARGS --full)
    if(_io_t_seexpr)
      io_ofx14_test(test-ofx14-11-setvalue
        ENV OFX14_LEVEL=11 OFX14_SETVALUE_CHANGED=2 ARGS --only net.sf.openfx.SeNoise)
    endif()
    # render scales 0.75 (not a power of two) and 0.5, the writers at scale 1 (#194)
    io_ofx14_test(test-ofx14-scale075 ENV OFX14_SCALE=0.75)
    io_ofx14_test(test-ofx14-scale05 ENV OFX14_SCALE=0.5)
    # after a plug-in scan (Load and Describe every plug-in, then Unload them all; openfx #174), in the OFX 1.4-only and
    # full hosts
    io_ofx14_test(test-ofx14-scan ARGS --scan)
    io_ofx14_test(test-ofx14-scan-full ARGS --full --scan)
    # test-ofx14-rowbytes: every plug-in renders with its images in packed, padded and top-down rows (a negative
    # kOfxImagePropRowBytes; OFX14_ROWBYTES) and must give the same output in each layout (#456), in the OFX 1.4-only and
    # full hosts; with AddressSanitizer and UBSan's pointer-overflow check, stopping at the first error (none with MinGW,
    # which has neither)
    # (and UBSan's enum check, for test-ofx14-choices: an out-of-range value loaded from an enum, as a Choice value cast
    # without a range check gives)
    set(_io_rowbytes_san ${_io_asan} -fsanitize=pointer-overflow,enum -fno-sanitize-recover=pointer-overflow,enum)
    io_test_program(ofx14_host_test_rowbytes OFX THREADS SOURCES ${_io_ofx14_srcs}
                    DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_ofx14_incs} SANITIZE ${_io_rowbytes_san} LIBS ${_io_ofx14_libs})
    set(_p $<TARGET_FILE:ofx14_host_test_rowbytes>)
    set(_io_rowbytes_env "${_io_ocio_env}" "${_io_asan_env}" "UBSAN_OPTIONS=print_stacktrace=1 $ENV{UBSAN_OPTIONS}" OFX14_ROWBYTES=1)
    io_test(test-ofx14-rowbytes DIR "${B}/.ofx14rowbytes" ENV ${_io_rowbytes_env} COMMAND ${_p} "${B}/.ofx14rowbytes")
    io_test(test-ofx14-rowbytes-full DIR "${B}/.ofx14rowbytesfull" ENV ${_io_rowbytes_env}
            COMMAND ${_p} --full "${B}/.ofx14rowbytesfull")
    # test-ofx14-choices: every Choice param of every plug-in out of the range of its options (-1, the number of
    # options, INT_MAX; OFX14_CHOICES), as a project or a script can set it, in the full host, with the same
    # sanitizers (UBSan's enum check too): no action may crash; each succeeds (with a valid option) or fails with an
    # error message, and the render of every visible Choice param fails, except those of kChoiceMayRender
    io_test(test-ofx14-choices DIR "${B}/.ofx14choices" ENV "${_io_ocio_env}" "${_io_asan_env}"
            "UBSAN_OPTIONS=print_stacktrace=1 $ENV{UBSAN_OPTIONS}" OFX14_CHOICES=1 COMMAND ${_p} --full "${B}/.ofx14choices")

    if(IO_TESTS_SANITIZERS AND NOT WIN32)
      # test-ofx14-scan-asan: the same with AddressSanitizer (without LeakSanitizer, as the other ASan tests: the
      # OfxPlugin structs of the Support library's generatePlugInfo() are only deleted when a plug-in is unloaded,
      # never at exit)
      io_test_program(ofx14_host_test_asan OFX THREADS SOURCES ${_io_ofx14_srcs}
                      DEFINITIONS ${_io_gl_defs} INCLUDES ${_io_ofx14_incs} SANITIZE ${_io_asan} LIBS ${_io_ofx14_libs})
      set(_p $<TARGET_FILE:ofx14_host_test_asan>)
      io_test(test-ofx14-scan-asan DIR "${B}/.ofx14scanasan" ENV "${_io_ocio_env}" "${_io_asan_env}"
              COMMAND ${_p} --scan "${B}/.ofx14scanasan")
      io_test(test-ofx14-scan-asan-full DIR "${B}/.ofx14scanasanfull" ENV "${_io_ocio_env}" "${_io_asan_env}"
              COMMAND ${_p} --full --scan "${B}/.ofx14scanasanfull")
      # test-exr-tsan: test-exr with ThreadSanitizer
      io_test_program(exr_read_test_tsan OFX THREADS SOURCES ${_io_exr_srcs} INCLUDES ${S}/EXR ${S}/OIIO
                      SANITIZE -fsanitize=thread)
      io_test(test-exr-tsan DIR "${B}/.exr_read_tsan" ENV "${_io_ocio_env}" "${_io_tsan_env}"
              COMMAND $<TARGET_FILE:exr_read_test_tsan> "${B}/.exr_read_tsan")
      io_test(test-exr-multiplanar-tsan DIR "${B}/.exr_read_multiplanar_tsan" ENV "${_io_ocio_env}"
              "${_io_tsan_env}"
              COMMAND $<TARGET_FILE:exr_read_test_tsan> --multiplanar "${B}/.exr_read_multiplanar_tsan")
      # test-exr-ubsan: with UndefinedBehaviorSanitizer, stopping at the first error, with an allocator that fills new
      # memory with a pattern
      io_test_program(exr_read_test_ubsan OFX THREADS SOURCES ${_io_exr_srcs} INCLUDES ${S}/EXR ${S}/OIIO
                      SANITIZE -fsanitize=undefined,float-cast-overflow -fno-sanitize=pointer-overflow -fno-sanitize-recover=all)
      io_test(test-exr-ubsan DIR "${B}/.exr_read_ubsan" ENV "${_io_ocio_env}" MallocPreScribble=1 MallocScribble=1
              MALLOC_PERTURB_=170 COMMAND $<TARGET_FILE:exr_read_test_ubsan> "${B}/.exr_read_ubsan")
      io_test(test-exr-multiplanar-ubsan DIR "${B}/.exr_read_multiplanar_ubsan" ENV "${_io_ocio_env}" MallocPreScribble=1
              MallocScribble=1 MALLOC_PERTURB_=170
              COMMAND $<TARGET_FILE:exr_read_test_ubsan> --multiplanar "${B}/.exr_read_multiplanar_ubsan")
      # test-exr-tsan-debug: test-exr and test-reader-hooks, DEBUG builds (the Support library's property validation
      # and logging) with ThreadSanitizer
      set(_io_tsan_debug_env "${_io_ocio_env}" "TSAN_OPTIONS=${_io_tsan_options} abort_on_error=0 $ENV{TSAN_OPTIONS}")
      io_test_program(exr_read_test_tsan_debug OFX THREADS SOURCES ${_io_exr_srcs} INCLUDES ${S}/EXR ${S}/OIIO
                      DEFINITIONS DEBUG
                      SANITIZE -fsanitize=thread)
      io_test(test-exr-tsan-debug DIR "${B}/.exr_read_tsan_debug" ENV ${_io_tsan_debug_env}
              COMMAND $<TARGET_FILE:exr_read_test_tsan_debug> "${B}/.exr_read_tsan_debug")
      io_test_program(reader_hooks_test_tsan_debug OFX THREADS SOURCES ${T}/reader_hooks_test.cpp ${_io_reader_srcs}
                      DEFINITIONS DEBUG SANITIZE -fsanitize=thread)
      io_test(test-reader-hooks-tsan-debug ENV ${_io_tsan_debug_env}
              COMMAND reader_hooks_test_tsan_debug "${B}/.reader_hooks_tsan_debug")
    endif()
  endif()

  # test-seexpr: SeExpr, SeNoise and SeGrain, with the SeExpr of this build
  if(_io_t_seexpr)
    set(_io_seexpr_test_srcs ${T}/seexpr_test.cpp
      ${S}/SeExpr/SeExpr.cpp ${S}/SeExpr/SeNoise.cpp ${S}/SeExpr/SeGrain.cpp ${S}/SupportExt/ofxsGrainFit.cpp
      ${S}/SupportExt/ofxsRectangleInteract.cpp ${S}/SupportExt/ofxsTransformInteract.cpp ${S}/SupportExt/ofxsRamp.cpp
      ${S}/SupportExt/ofxsOGLTextRenderer.cpp ${S}/SupportExt/ofxsOGLFontData.cpp
      ${S}/SupportExt/ofxsThreadSuite.cpp)
    io_test_program(seexpr_test OFX SOURCES ${_io_seexpr_test_srcs}
      INCLUDES ${S}/openfx/Support/Plugins/include LIBS SeExpr::SeExpr OpenGL::GL)
    io_test(test-seexpr COMMAND seexpr_test)
    if(IO_TESTS_SANITIZERS AND NOT WIN32)
      # test-seexpr-ubsan: the same with UBSan, stopping at the first error. It instruments the plug-ins and the test;
      # the conversions inside libSeExpr (its noise, fbm, cellnoise and voronoi lattice indices) are only checked when
      # libSeExpr is built with UBSan too, as CI's linux-sanitizers job builds it
      io_test_program(seexpr_test_ubsan OFX SOURCES ${_io_seexpr_test_srcs}
        INCLUDES ${S}/openfx/Support/Plugins/include LIBS SeExpr::SeExpr OpenGL::GL
        SANITIZE -fsanitize=undefined -fsanitize=float-cast-overflow -fno-sanitize-recover=all)
      io_test(test-seexpr-ubsan ENV "UBSAN_OPTIONS=print_stacktrace=1 $ENV{UBSAN_OPTIONS}" COMMAND seexpr_test_ubsan)
    endif()
    # test-time-domain: the time domain of the plug-ins whose non-mask inputs are all optional (SeExpr, SeExprSimple,
    # SeNoise, and RunScript if it is built) in the general context, and in their other contexts (Natron#3010)
    set(_io_time_domain_srcs)
    set(_io_time_domain_defs)
    if(_io_t_runscript)
      set(_io_time_domain_srcs ${S}/RunScript/RunScript.cpp ${S}/RunScript/RunScriptWin32.cpp)
      set(_io_time_domain_defs IO_TEST_RUNSCRIPT)
    endif()
    io_test_program(time_domain_test OFX SOURCES ${T}/time_domain_test.cpp
      ${S}/SeExpr/SeExpr.cpp ${S}/SeExpr/SeNoise.cpp ${_io_time_domain_srcs}
      ${S}/SupportExt/ofxsRectangleInteract.cpp ${S}/SupportExt/ofxsTransformInteract.cpp ${S}/SupportExt/ofxsRamp.cpp
      ${S}/SupportExt/ofxsOGLTextRenderer.cpp ${S}/SupportExt/ofxsOGLFontData.cpp
      ${S}/SupportExt/ofxsThreadSuite.cpp
      DEFINITIONS ${_io_time_domain_defs}
      INCLUDES ${S}/openfx/Support/Plugins/include ${S}/RunScript LIBS SeExpr::SeExpr OpenGL::GL)
    io_test(test-time-domain COMMAND time_domain_test)
  endif()
elseif(_io_t_ocio OR _io_t_oiio OR _io_t_ffmpeg)
  message(STATUS "tests: no tests that link the plug-ins (they need OpenColorIO, OpenImageIO and FFmpeg)")
endif()

# ---- test-runscript: RunScript on MS Windows (argument quoting, running a program, a batch file and a shebang script);
# on all systems: splitting the script's stderr into lines, with bounded memory; on POSIX: aborting the script
if(_io_t_runscript)
  if(WIN32)
    # test-runscript-win32: MS Windows only (elsewhere, it would pass without testing anything, #309); CommandLineToArgvW
    # is in shell32
    io_test_program(runscript_win32_test SOURCES ${T}/runscript_win32_test.cpp ${S}/RunScript/RunScriptWin32.cpp
                    INCLUDES ${S}/RunScript LIBS shell32 advapi32)
    io_test(test-runscript-win32 COMMAND runscript_win32_test)
  endif()
  io_test_program(runscript_output_test SOURCES ${T}/runscript_output_test.cpp INCLUDES ${S}/RunScript)
  io_test(test-runscript-output TIMEOUT 300 COMMAND runscript_output_test)
  if(NOT WIN32)
    # test-runscript-render (POSIX): an aborted render kills the script (#287); only the OFX Support library
    io_test_program(runscript_render_test THREADS
                    SOURCES ${T}/runscript_render_test.cpp ${S}/RunScript/RunScript.cpp ${S}/RunScript/RunScriptWin32.cpp
                            ${S}/SupportExt/ofxsThreadSuite.cpp ${_io_ofx_support}
                    DEFINITIONS OFX_EXTENSIONS_VEGAS OFX_EXTENSIONS_NUKE OFX_EXTENSIONS_TUTTLE OFX_EXTENSIONS_NATRON
                    INCLUDES ${S}/RunScript ${S}/IOSupport ${S}/SupportExt ${S}/openfx/include ${S}/openfx/Support/include)
    io_test(test-runscript-render TIMEOUT 300 COMMAND runscript_render_test)
  endif()
endif()

# ---- io-majors: no plug-in of the build tree's bundle has a major more than 1 above its identifier's highest major in
# the previous release, tests/released-versions.txt, and a plug-in that the release did not ship is major 1
# (check_majors.cmake), with io-load's program (io_verify_plugin_loads) and environment. After each release (the
# post-release step in the Maintainer Guide's Releases checklist), SupportExt/tools/released_versions.py
# tests/released-versions.json > tests/released-versions.txt updates the file; until then, a warning says so.
# PARALLEL: it only lists the plug-ins of the bundle.
set(_io_majors_env "")
if(APPLE)
  set(_io_majors_env "DYLD_FALLBACK_LIBRARY_PATH=${_io_dirs}")
endif()
io_test(io-majors PARALLEL TIMEOUT 300 ENV ${_io_majors_env}
        COMMAND "${CMAKE_COMMAND}" "-DVERIFY=$<TARGET_FILE:io_verify_plugin_loads>" "-DBINARY=$<TARGET_FILE:IO>"
                "-DBUNDLE=${_io_bundle}" "-DRELEASED=${T}/released-versions.txt" "-DSOURCE_DIR=${S}"
                -P "${T}/check_majors.cmake")

# ---- test-nuke-harness: the parts of tests/nuke (the reference-host parity tests, a local pytest: tests/README.md,
# sections 4b to 4d) that need no reference host, hostDemo or bundle: test_conftest.py, the rule of the parity fixtures
# (with $REFHOST_RUN set, a reference host that can't render fails the reader and OCIO parity tests; unset, they skip),
# test_harness.py, harness.py's runs of the reference host through SupportExt's parity/refhost.py, with a stand-in,
# and test_ocio.py, ocio.py's search for the reference's OCIO configurations, on fake installations.
# Only where Python, 3.10 or later, has pytest, NumPy and OpenImageIO's module (Python_EXECUTABLE chooses the
# Python). PARALLEL: it writes only to its own directory (pytest's --basetemp); no __pycache__ in the source tree.
find_package(Python COMPONENTS Interpreter QUIET)
set(_io_nuke_python OFF)
if(Python_Interpreter_FOUND AND NOT WIN32)
  # (Python 3.10 or later: openfx's ofxhost package, which reads and writes the PFM files)
  execute_process(COMMAND "${Python_EXECUTABLE}" -c
                          "import sys; assert sys.version_info >= (3, 10); import numpy, OpenImageIO, pytest"
                  RESULT_VARIABLE _io_rv OUTPUT_QUIET ERROR_QUIET TIMEOUT 60)
  if(_io_rv EQUAL 0)
    set(_io_nuke_python ON)
  endif()
endif()
if(_io_nuke_python)
  io_test(test-nuke-harness PARALLEL DIR "${B}/.nuke_harness" TIMEOUT 600 ENV PYTHONDONTWRITEBYTECODE=1
          COMMAND "${Python_EXECUTABLE}" -m pytest -q -rfs --basetemp "${B}/.nuke_harness/run"
                  "${T}/nuke/test_conftest.py" "${T}/nuke/test_harness.py"
                  "${T}/nuke/test_ocio.py")
else()
  message(STATUS "tests: no test-nuke-harness (it needs a Python 3.10 or later with pytest, NumPy and "
                 "OpenImageIO's module, and runs shell-script stubs: not on MS Windows)")
endif()
