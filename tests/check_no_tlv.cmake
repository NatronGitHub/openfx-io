# ctest io-no-tlv (macOS): the plug-in binary has no thread-local variables. dyld never unloads an image that has them
# (the MH_HAS_TLV_DESCRIPTORS header flag; MachOAnalyzer::neverUnload(), dyld common/MachOAnalyzer.cpp), so the host
# would get the same image, with its static state, after it unloads and reloads the plug-ins (#264). The same check as
# openfx's Support/tests/PluginUnloadTest.cpp, on the real bundle: test-raw-unload unloads a test bundle with the
# readers only.
#
#   cmake -DBINARY=<.../IO.ofx> -P check_no_tlv.cmake

execute_process(COMMAND otool -hv "${BINARY}" OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _r)
if(_r OR NOT _out MATCHES "MH_MAGIC")
  message(FATAL_ERROR "otool -hv ${BINARY} failed (${_r}):\n${_out}${_err}")
endif()
if(_out MATCHES "HAS_TLV_DESCRIPTORS")
  message(FATAL_ERROR "${BINARY} has thread-local variables (MH_HAS_TLV_DESCRIPTORS): macOS never unloads it (#264)\n"
                      "${_out}")
endif()
message(STATUS "no MH_HAS_TLV_DESCRIPTORS in ${BINARY}:\n${_out}")
