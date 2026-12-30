# Top-level build for the Alamo rewrite: Phase 1 tools + Phase 2 engine (engine/).
cmake_minimum_required(VERSION 3.20)
project(alamo_rewrite LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_CXX_COMPILER STREQUAL "${ALAMO_LLVM_DIR}/bin/clang-cl.exe")
  message(FATAL_ERROR "The engine builds only with the pinned clang-cl (cmake/clang-cl.cmake). Run dev.cmd configure.")
endif()
# ccache 4.x rejects clang-cl's -clang:-MD/-MT/-MF depfile flags; use /showIncludes when a compiler launcher is active
# so ccache direct+depend mode achieves 100% cacheability while keeping full Ninja dependency tracking.
if(CMAKE_C_COMPILER_LAUNCHER OR CMAKE_CXX_COMPILER_LAUNCHER
   OR NOT "$ENV{CMAKE_C_COMPILER_LAUNCHER}" STREQUAL "" OR NOT "$ENV{CMAKE_CXX_COMPILER_LAUNCHER}" STREQUAL "")
  set(CMAKE_DEPFILE_FLAGS_C "/showIncludes")
  set(CMAKE_C_DEPFILE_FORMAT msvc)
  set(CMAKE_DEPFILE_FLAGS_CXX "/showIncludes")
  set(CMAKE_CXX_DEPFILE_FORMAT msvc)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options(/utf-8 /permissive- /Zc:__cplusplus /EHsc)
# Floating point is the same in every target, vendored ones included, because per-tick CRCs depend on it (docs/SIMULATION.md
# "Floating point and compilers"). /fp:precise alone lets clang fuse a multiply and an add where the CPU can, so -Xclang
# -ffp-contract=off forbids it without disabling ccache direct mode; -Wno-overriding-option silences option-override warnings.
add_compile_options(/fp:precise -Xclang -ffp-contract=off -Wno-overriding-option)

option(ALAMO_DEV_TOOLS "Include development-only debugging tools" ON)
if(ALAMO_DEV_TOOLS)
  add_compile_definitions(ALAMO_DEV_TOOLS=1)
endif()

option(ALAMO_RELEASE_PDB "Release: write PDBs (/Z7 + /DEBUG) so crash dumps show function names" OFF)
if(ALAMO_RELEASE_PDB OR "$ENV{ALAMO_RELEASE_PDB}" STREQUAL "1")
  message(STATUS "Release PDBs: on")
  add_compile_options($<$<CONFIG:Release>:/Z7>)
  add_link_options($<$<CONFIG:Release>:/DEBUG> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF> $<$<CONFIG:Release>:/INCREMENTAL:NO>)
endif()

# ThinLTO, the package preset only: it optimises across the whole program at link time, so every link is slow. The cache
# keeps what an incremental build does not change.
option(ALAMO_THINLTO "Optimise across the whole program at link time" OFF)
if(ALAMO_THINLTO)
  message(STATUS "ThinLTO: on")
  add_compile_options(-flto=thin)
  add_link_options("/LLDLTOCACHE:${CMAKE_BINARY_DIR}/lto-cache")
endif()

include(cmake/AlamoProfile.cmake)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# AddressSanitizer, the nightly "asan" preset (dev.cmd check --preset asan; docs/DECISIONS.md "clang-cl is the only
# compiler"). Every C++ target is instrumented: the annotations of std::string and std::vector must agree between the
# code that writes a container and the code that reads it, so mixing instrumented and plain code reports false
# container overflows. CMake links with lld-link directly, so the runtime clang-cl would add is named here: LLVM's own,
# never the MSVC one of the same name. Its DLL is copied beside the programs, where Windows looks before PATH.
# /Z7 and the linker's /DEBUG (ALAMO_RELEASE_PDB, which the preset sets) let the reports name functions and lines.
option(ALAMO_ASAN "Compile everything with -fsanitize=address" OFF)
if(ALAMO_ASAN)
  message(STATUS "AddressSanitizer: on")
  add_compile_options(-fsanitize=address /Z7)
  add_compile_definitions(ALAMO_ASAN)  # for the sources: clang-cl does not define __SANITIZE_ADDRESS__
  # /OPT:NOICF: folding puts two equal constants at one address, which AddressSanitizer reports as an ODR violation.
  # /STACK: its stack frames are several times larger, too large for the default 1 MB in tests that hold whole campaigns.
  add_link_options(/OPT:NOICF /STACK:8388608 /INFERASANLIBS:NO "${ALAMO_LLVM_RUNTIME_DIR}/clang_rt.asan_dynamic-x86_64.lib"
    "/WHOLEARCHIVE:${ALAMO_LLVM_RUNTIME_DIR}/clang_rt.asan_static_runtime_thunk-x86_64.lib")
  file(COPY "${ALAMO_LLVM_RUNTIME_DIR}/clang_rt.asan_dynamic-x86_64.dll" DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
endif()

# The nightly "analyze" preset (dev.cmd check --preset analyze): the compiler writes the stack frame size of every function
# to <object>.su, which tools/analyze.py reads. -fstack-usage would name the file after the source alone, so two sources
# of one name would overwrite each other's.
option(ALAMO_STACK_USAGE "Write <object>.su with the stack frame sizes" OFF)
if(ALAMO_STACK_USAGE)
  string(REPLACE "/Fo<OBJECT>" "/Fo<OBJECT> -Xclang -stack-usage-file -Xclang <OBJECT>.su"
    CMAKE_CXX_COMPILE_OBJECT "${CMAKE_CXX_COMPILE_OBJECT}")
endif()

include(cmake/AlamoBuildIdentity.cmake)

enable_testing()
# Suite labels (synthetic / retail / vulkan / traces / validation), the prerequisite gate and companion entries for mixed tests.
# Included before any test is added: it overrides add_test.
include(cmake/AlamoTestSuites.cmake)
add_subdirectory(tools/meg)
add_subdirectory(tools/formats)
add_subdirectory(tools/shaders/cpp)

add_subdirectory(engine)
add_subdirectory(tools/parity)
add_subdirectory(tools/fuzz)
add_subdirectory(tools/video)
if(ALAMO_ASAN)
  add_subdirectory(tools/asan)
endif()

option(ALAMO_FAST_TEST_COMPILE "Compile test executables at /Od in non-PCH Release builds to cut CI compile time" ON)

function(alamo_apply_fast_test_compile)
  if(NOT ALAMO_FAST_TEST_COMPILE OR NOT "${CMAKE_BUILD_TYPE}" STREQUAL "Release"
     OR ALAMO_PCH OR ALAMO_ASAN OR ALAMO_THINLTO OR ALAMO_STACK_USAGE
     OR (DEFINED ALAMO_PROFILE AND NOT "${ALAMO_PROFILE}" STREQUAL "none"))
    return()
  endif()
  _alamo_collect_targets("${PROJECT_SOURCE_DIR}" _all_targets)
  foreach(_t IN LISTS _all_targets)
    if(NOT TARGET "${_t}")
      continue()
    endif()
    get_target_property(_type "${_t}" TYPE)
    if(_type STREQUAL "EXECUTABLE" AND _t MATCHES "(_tests|_selftest)$")
      target_compile_options("${_t}" PRIVATE /Od)
    endif()
  endforeach()
endfunction()

# Apply the shared engine PCH to engine targets created in deferred calls of this directory.
cmake_language(DEFER CALL alamo_apply_deferred_pch_targets)

# Compile test-only executables at /Od in non-PCH Release builds (excluding ASan, fuzzers, benchmarks, and packaged binaries).
cmake_language(DEFER CALL alamo_apply_fast_test_compile)

# A tests/test_suites.txt rule that matches no configured test is stale (renamed test, or module not configured).
# Deferred: engine/render and engine/apps/game add some tests in deferred calls of this directory.
cmake_language(DEFER CALL alamo_test_suites_check)
