# ctest io-majors: no plug-in of the bundle has a major more than 1 above the highest major of its identifier in the
# previous release (tests/released-versions.txt, whose first line names the release), and a plug-in whose identifier
# the release did not ship is major 1. An incompatible change gets one new major per release cycle, and a major that no
# release shipped changes in place. After each release (the post-release step in the Maintainer Guide's Releases
# checklist), SupportExt/tools/released_versions.py tests/released-versions.json > tests/released-versions.txt updates
# the file; until then, a warning (not a failure) says that the git tags of SOURCE_DIR have a newer Natron-X.Y.Z
# release than the file's.
#
#   cmake -DVERIFY=<io_verify_plugin_loads> -DBINARY=<.../IO.ofx> -DBUNDLE=<.../IO.ofx.bundle> \
#         -DRELEASED=<tests/released-versions.txt> -DSOURCE_DIR=<repository> -P check_majors.cmake

# _exit(STATUS): exits with STATUS (cmake_language(EXIT), CMake 3.29), or fails with status 1 on an older CMake.
# The statuses: 3 for a plug-in whose major is not allowed, 2 for a missing or malformed baseline.
function(_exit _status)
  if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.29)
    cmake_language(EXIT ${_status})
  endif()
  message(FATAL_ERROR "io-majors: failed (see above)")
endfunction()
# _fail(LINE): prints LINE as it is (message(FATAL_ERROR) would rewrap it), then exits with status 2
function(_fail _line)
  message(NOTICE "${_line}")
  _exit(2)
endfunction()

# the baseline: "# release <tag> <date>" on line 1 (and only there: a later one would silently replace the release),
# then comment lines and "identifier major" lines
if(NOT EXISTS "${RELEASED}")
  _fail("FAIL  ${RELEASED}: missing")
endif()
file(STRINGS "${RELEASED}" _lines)
set(_release "")
set(_num 0)
foreach(_l IN LISTS _lines)
  math(EXPR _num "${_num} + 1")
  if(_num EQUAL 1 AND _l MATCHES "^# release [ \t]*([^ \t]+)([ \t]|$)")
    set(_release "${CMAKE_MATCH_1}")
  elseif(_num GREATER 1 AND _l MATCHES "^# release ")
    # only line 1 names the release
    _fail("FAIL  ${RELEASED}:${_num}: \"# release\" after line 1: '${_l}'")
  elseif(_l MATCHES "^#" OR _l MATCHES "^[ \t]*$")
    continue()
  elseif(_l MATCHES "^[ \t]*([^ \t]+)[ \t]+([0-9]+)[ \t]*$")
    set("_base_${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}")
  else()
    _fail("FAIL  ${RELEASED}:${_num}: expected \"identifier major\": '${_l}'")
  endif()
endforeach()
if(_release STREQUAL "")
  _fail("FAIL  ${RELEASED}: line 1 is not \"# release <tag> <date>\"")
endif()

# the plug-ins of the bundle: "plugin[i] : <identifier> v<major>.<minor>"
execute_process(COMMAND "${VERIFY}" "${BINARY}" OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _r)
if(_r)
  message(FATAL_ERROR "${VERIFY} ${BINARY} failed (${_r}):\n${_out}${_err}")
endif()
string(REGEX MATCHALL "plugin\\[[0-9]+\\] : [^ \n]+ v[0-9]+" _plugins "${_out}")
if(NOT _plugins)
  message(FATAL_ERROR "no plug-in found in ${BINARY}:\n${_out}${_err}")
endif()
get_filename_component(_bundle "${BUNDLE}" NAME)
set(_bad 0)
foreach(_p IN LISTS _plugins)
  string(REGEX REPLACE "^plugin\\[[0-9]+\\] : ([^ ]+) v([0-9]+)$" "\\1;\\2" _p "${_p}")
  list(GET _p 0 _id)
  list(GET _p 1 _major)
  if(NOT DEFINED "_base_${_id}")
    if(NOT _major EQUAL 1)
      message(NOTICE "FAIL  ${_id} v${_major} (${_bundle}): major ${_major} "
                     "(a plug-in not in ${_release} must be major 1)")
      math(EXPR _bad "${_bad} + 1")
    endif()
  else()
    math(EXPR _allowed "${_base_${_id}} + 1")
    if(_major GREATER _allowed)
      message(NOTICE "FAIL  ${_id} v${_major} (${_bundle}): major ${_major}, at most ${_allowed} "
                     "(its highest major in ${_release} is ${_base_${_id}})")
      math(EXPR _bad "${_bad} + 1")
    endif()
  endif()
endforeach()
if(_bad EQUAL 1)
  message(NOTICE "majors: 1 major not allowed, against ${_release} (tests/released-versions.txt)")
elseif(_bad)
  message(NOTICE "majors: ${_bad} majors not allowed, against ${_release} (tests/released-versions.txt)")
else()
  message(NOTICE "majors: ok, against ${_release} (tests/released-versions.txt)")
endif()

# A release newer than the file's: a warning, not a failure. The newest of the Natron-X.Y.Z tags merged into HEAD
# (not Natron-X.Y.Z-*), by version; nothing without git, a repository (git doesn't look above SOURCE_DIR) or tags.
find_program(_git git)
if(_git AND SOURCE_DIR AND _release MATCHES "^Natron-([0-9]+\\.[0-9]+\\.[0-9]+)$")
  set(_base_version "${CMAKE_MATCH_1}")
  get_filename_component(_ceiling "${SOURCE_DIR}" DIRECTORY)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${_ceiling}"
                          "${_git}" -C "${SOURCE_DIR}" tag --merged HEAD
                  OUTPUT_VARIABLE _tags ERROR_QUIET RESULT_VARIABLE _r)
  if(_r EQUAL 0)
    string(REGEX MATCHALL "[^\n]+" _tags "${_tags}")
    set(_newest "")
    set(_newest_version "${_base_version}")
    foreach(_t IN LISTS _tags)
      if(_t MATCHES "^Natron-([0-9]+\\.[0-9]+\\.[0-9]+)$" AND CMAKE_MATCH_1 VERSION_GREATER _newest_version)
        set(_newest "${_t}")
        set(_newest_version "${CMAKE_MATCH_1}")
      endif()
    endforeach()
    if(_newest)
      message(NOTICE "WARNING  majors baseline is ${_release} but ${_newest} is released: "
                     "regenerate tests/released-versions.txt")
    endif()
  endif()
endif()
if(_bad)
  _exit(3)
endif()
