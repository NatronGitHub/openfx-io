# ctest io-licences: the bundle carries the licence notices of the code compiled into IO.ofx whose licence requires
# them in a binary distribution, in Contents/Resources/Licenses: NOTICES, paths relative to that directory (a
# ;-separated list). Each must exist and hold a copyright notice and the conditions of a BSD-style licence (the only
# kind there is today). The build tree's bundle is checked, and the installed bundle too if it is installed (the one
# that the packages ship).
#
#   cmake -DBUNDLE=<.../IO.ofx.bundle> [-DINSTALLED=<.../IO.ofx.bundle>] -DNOTICES=<path>[;<path>...] -P check_licences.cmake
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
if(_errors)
  message(FATAL_ERROR "licence notices:${_errors}")
endif()
list(LENGTH _bundles _nb)
message(STATUS "the licence notices (${NOTICES}) are in ${_nb} bundle(s): ${_bundles}")
