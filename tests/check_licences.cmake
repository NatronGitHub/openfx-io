# ctest io-licences: the bundle carries the licence notices of the code compiled into IO.ofx whose licence requires
# them in a binary distribution, in Contents/Resources/Licenses: NOTICES, paths relative to that directory (a
# ;-separated list). Each must exist and hold a copyright notice and the conditions of a BSD-style licence (the only
# kind there is today). The build tree's bundle is checked, and the installed bundle too if it is installed (the one
# that the packages ship).
#
# SOURCES: the build tree's upstream-sources.txt, the corresponding sources of that code (the -f file of Natron's
# tools/license/source-archive.sh collect): each line, other than "#" comments, must be
# "<name><TAB><sha256><TAB><url>", a subset of what collect -f accepts (its extra_files(): one URL, no size column),
# and for each prefix of SOURCE_NAMES (a ;-separated list) exactly one line's name must start with it. The file must
# have LF line ends: collect -f rejects a line that ends with a CR, which file(STRINGS) drops.
#
#   cmake -DBUNDLE=<.../IO.ofx.bundle> [-DINSTALLED=<.../IO.ofx.bundle>] -DNOTICES=<path>[;<path>...]
#         [-DSOURCES=<upstream-sources.txt> -DSOURCE_NAMES=<prefix>[;<prefix>...]] -P check_licences.cmake
#
# pocketfft (BSD-3-Clause), compiled with SupportExt's grain fit for SeGrain: clause 2, "Redistributions in binary form
# must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation
# and/or other materials provided with the distribution."

if(NOT BUNDLE OR NOT NOTICES)
  message(FATAL_ERROR "usage: cmake -DBUNDLE=<bundle> [-DINSTALLED=<bundle>] -DNOTICES=<paths> -P check_licences.cmake")
endif()
set(_bundles "${BUNDLE}")
if(INSTALLED AND EXISTS "${INSTALLED}/Contents")
  list(APPEND _bundles "${INSTALLED}")
else()
  message(STATUS "not installed (only the build tree's bundle is checked): ${INSTALLED}")
endif()
set(_errors "")
foreach(_b IN LISTS _bundles)
  foreach(_n IN LISTS NOTICES)
    set(_f "${_b}/Contents/Resources/Licenses/${_n}")
    if(NOT EXISTS "${_f}")
      string(APPEND _errors "\n  missing: ${_f}")
      continue()
    endif()
    file(READ "${_f}" _text)
    foreach(_needed "Copyright" "Redistribution and use in source and binary forms"
                    "Redistributions in binary form must reproduce the above copyright")
      string(FIND "${_text}" "${_needed}" _at)
      if(_at EQUAL -1)
        string(APPEND _errors "\n  ${_f}: no \"${_needed}\"")
      endif()
    endforeach()
  endforeach()
endforeach()
if(SOURCES)
  if(NOT EXISTS "${SOURCES}")
    string(APPEND _errors "\n  missing: ${SOURCES}")
  else()
    # (in hexadecimal: file(READ) drops the CRs too; a CR is a 0d byte at an even position)
    file(READ "${SOURCES}" _hex HEX)
    string(REGEX MATCH "^(..)*0d" _cr "${_hex}")
    if(_cr)
      string(APPEND _errors "\n  ${SOURCES}: has a CR (CRLF line ends), which collect -f rejects")
    endif()
    file(STRINGS "${SOURCES}" _lines)
    set(_names "")
    foreach(_l IN LISTS _lines)
      if(_l MATCHES "^#" OR _l STREQUAL "")
        continue()
      endif()
      # (no ; in a line: the name, sha256 and URL have none)
      if(NOT _l MATCHES "^([A-Za-z0-9_+-][A-Za-z0-9._+-]*(/[A-Za-z0-9_+-][A-Za-z0-9._+-]*)*)\t[0-9a-f]+\t[a-z]+://[^ \t]+$")
        string(APPEND _errors "\n  ${SOURCES}: not \"<name><TAB><sha256><TAB><url>\": ${_l}")
        continue()
      endif()
      set(_name "${CMAKE_MATCH_1}")
      string(REGEX REPLACE "^[^\t]*\t([^\t]*)\t.*$" "\\1" _sha "${_l}")
      string(LENGTH "${_sha}" _len)
      if(NOT _len EQUAL 64)
        string(APPEND _errors "\n  ${SOURCES}: not a SHA-256: ${_l}")
      endif()
      list(APPEND _names "${_name}")
    endforeach()
    foreach(_p IN LISTS SOURCE_NAMES)
      set(_n 0)
      foreach(_name IN LISTS _names)
        string(FIND "${_name}" "${_p}" _at)
        if(_at EQUAL 0)
          math(EXPR _n "${_n} + 1")
        endif()
      endforeach()
      if(NOT _n EQUAL 1)
        string(APPEND _errors "\n  ${SOURCES}: ${_n} lines whose name starts with ${_p} (1 expected)")
      endif()
    endforeach()
  endif()
endif()
if(_errors)
  message(FATAL_ERROR "licence notices and sources:${_errors}")
endif()
list(LENGTH _bundles _nb)
message(STATUS "the licence notices (${NOTICES}) are in ${_nb} bundle(s): ${_bundles}")
if(SOURCES)
  message(STATUS "${SOURCES} lists the corresponding sources (${SOURCE_NAMES})")
endif()
