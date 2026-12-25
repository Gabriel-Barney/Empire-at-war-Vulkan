# What built this tree, recorded in every benchmark result and in the package manifest, so two results from different
# compilers or settings are never compared unnoticed. clang-cl defines _MSC_VER, so the source cannot tell by itself.
#   alamo/core/build_identity.hpp  the values as constants (link alamo_build_identity)
#   <build>/build_identity.json    the same for tools/dev.py
set(ALAMO_BUILD_COMPILER "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
set(ALAMO_BUILD_LTO "none")
if(ALAMO_THINLTO)
  set(ALAMO_BUILD_LTO "thin")
endif()
set(ALAMO_BUILD_PROFILE "${ALAMO_PROFILE_IDENTITY}")
set(ALAMO_BUILD_INSTRUCTION_SET "sse2")

configure_file(${CMAKE_CURRENT_LIST_DIR}/build_identity.hpp.in
               ${CMAKE_BINARY_DIR}/generated/alamo/core/build_identity.hpp @ONLY)
configure_file(${CMAKE_CURRENT_LIST_DIR}/build_identity.json.in ${CMAKE_BINARY_DIR}/build_identity.json @ONLY)
add_library(alamo_build_identity INTERFACE)
target_include_directories(alamo_build_identity INTERFACE ${CMAKE_BINARY_DIR}/generated)
