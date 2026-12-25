# Profile-guided optimisation (docs/DECISIONS.md "Packages use a recorded gameplay profile"). ALAMO_PROFILE is one of
#   none      a plain build
#   generate  count what runs, for dev.cmd train-profile (the "profile" preset)
#   use       optimise with cmake/package.profdata, which that command writes (the "package" preset)
# Sets ALAMO_PROFILE_IDENTITY for AlamoBuildIdentity.cmake.
set(ALAMO_PROFILE none CACHE STRING "Profile-guided optimisation: none, generate or use")
set_property(CACHE ALAMO_PROFILE PROPERTY STRINGS none generate use)

if(ALAMO_PROFILE STREQUAL "none")
  set(ALAMO_PROFILE_IDENTITY none)
  return()
elseif(ALAMO_PROFILE STREQUAL "generate")
  set(ALAMO_PROFILE_IDENTITY training)
  add_compile_options(-fprofile-generate)
elseif(ALAMO_PROFILE STREQUAL "use")
  set(_alamo_profile "${CMAKE_CURRENT_LIST_DIR}/package.profdata")
  if(NOT EXISTS "${_alamo_profile}")
    message(FATAL_ERROR "${_alamo_profile} not found. Run dev.cmd train-profile, or configure with -DALAMO_PROFILE=none.")
  endif()
  file(SHA256 "${_alamo_profile}" ALAMO_PROFILE_IDENTITY)
  string(SUBSTRING "${ALAMO_PROFILE_IDENTITY}" 0 16 ALAMO_PROFILE_IDENTITY)
  # The compiler reads a copy named after its content, so a new profile changes every command line and rebuilds everything.
  configure_file("${_alamo_profile}" "${CMAKE_BINARY_DIR}/profile-${ALAMO_PROFILE_IDENTITY}.profdata" COPYONLY)
  # A function edited since the training only warns, and is optimised as if there were no profile. The empty trace pattern
  # prints the name and hash of every function, which the launcher below keeps for dev.cmd package.
  add_compile_options("-fprofile-use=${CMAKE_BINARY_DIR}/profile-${ALAMO_PROFILE_IDENTITY}.profdata"
    -Wno-error=backend-plugin "SHELL:-mllvm -pgo-trace-func-hash=")
else()
  message(FATAL_ERROR "ALAMO_PROFILE is \"${ALAMO_PROFILE}\"; expected none, generate or use")
endif()
message(STATUS "Profile: ${ALAMO_PROFILE_IDENTITY}")

# Makes function names independent of the source folder, so a profile fits a build of another checkout.
set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_SOURCE_DIR}/toolchain/venv/Scripts/python.exe" -I -S
  "${CMAKE_SOURCE_DIR}/tools/profile_compile.py")
