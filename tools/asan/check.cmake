# cmake -DPROBE=<alamo_asan_probe.exe> -DRUNTIME=<LLVM's runtime DLL> -P check.cmake
# The probe runs on LLVM's AddressSanitizer runtime, not on the MSVC one of the same name that the build environment has on
# PATH, and its deliberate out-of-bounds read is reported with the function and the line.
execute_process(COMMAND "${PROBE}" RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
message(STATUS "exit code ${code}\n${out}${err}")
if(code EQUAL 0 OR out MATCHES "no report")
  message(FATAL_ERROR "the out-of-bounds read was not stopped")
endif()
if(NOT err MATCHES "heap-buffer-overflow" OR NOT err MATCHES "in read_past_the_end[^\n]*probe\\.cpp:[0-9]+")
  message(FATAL_ERROR "the report does not name the error, the function and the line")
endif()
if(NOT out MATCHES "runtime: ([^\r\n]+)")
  message(FATAL_ERROR "the probe did not load an AddressSanitizer runtime")
endif()
file(SHA256 "${CMAKE_MATCH_1}" loaded)
file(SHA256 "${RUNTIME}" expected)
if(NOT loaded STREQUAL expected)
  message(FATAL_ERROR "the probe loaded ${CMAKE_MATCH_1}, which is not ${RUNTIME}")
endif()
