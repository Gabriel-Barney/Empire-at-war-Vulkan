execute_process(COMMAND git rev-parse --verify HEAD
                OUTPUT_VARIABLE sha OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT sha MATCHES "^[a-f0-9]+$")
  set(sha unknown)
endif()
file(CONFIGURE OUTPUT "${OUT}" CONTENT "#define ALAMO_AB_GIT_SHA \"@sha@\"\n" @ONLY)
