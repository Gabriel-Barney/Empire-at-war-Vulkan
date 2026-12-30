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
# Strip CMake's default MSVC vs_link_exe wrapper from CMAKE_CXX_LINK_EXECUTABLE so test executables invoke
# lld-link.exe directly with /MANIFEST:NO; alamo_skip_test_exe_manifests() re-attaches vs_link_exe via
# CXX_LINKER_LAUNCHER on non-test executables so shipped binaries keep manifest embedding unchanged.
set(_ALAMO_STRIPPED_VS_LINK_EXE OFF)
if(CMAKE_CXX_LINK_EXECUTABLE MATCHES "^<CMAKE_COMMAND> -E vs_link_exe .* -- (<CMAKE_LINKER> .*)$")
  set(CMAKE_CXX_LINK_EXECUTABLE "${CMAKE_MATCH_1}")
  set(_ALAMO_STRIPPED_VS_LINK_EXE ON)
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

option(ALAMO_FAST_TEST_COMPILE "Compile test executables at /Od in Release builds (via alamo_pch_test when ALAMO_PCH=ON) to cut CI compile time" ON)

set(ALAMO_FAST_TEST_OD_ACTIVE OFF)
if(ALAMO_FAST_TEST_COMPILE
   AND "${CMAKE_BUILD_TYPE}" STREQUAL "Release"
   AND NOT ALAMO_ASAN
   AND NOT ALAMO_THINLTO
   AND NOT ALAMO_STACK_USAGE
   AND (NOT DEFINED ALAMO_PROFILE OR "${ALAMO_PROFILE}" STREQUAL "none"))
  set(ALAMO_FAST_TEST_OD_ACTIVE ON)
endif()

# Compute-heavy test executables kept at /O2 (reusing alamo_pch) so CTest wall-clock stays fast.
set(ALAMO_O2_TEST_TARGETS
  alamo_render_core_unit_tests
  alamo_commands_tests
  alamo_crash_tests
  alamo_tactical_tests
  alamo_galactic_unit_tests
  alamo_jobs_unit_tests
  alamo_shaderxlat_tests
  alamo_render_anim_tests
  alamo_ai_tactical_unit_tests
  alamo_ai_unit_tests
  alamo_tactical_movement_unit_tests
  alamo_sim_unit_tests
)

add_subdirectory(engine)
add_subdirectory(tools/parity)
add_subdirectory(tools/fuzz)
add_subdirectory(tools/video)
if(ALAMO_ASAN)
  add_subdirectory(tools/asan)
endif()

function(alamo_apply_fast_test_compile)
  if(NOT ALAMO_FAST_TEST_OD_ACTIVE)
    return()
  endif()
  _alamo_collect_targets("${PROJECT_SOURCE_DIR}" _all_targets)
  foreach(_t IN LISTS _all_targets)
    if(NOT TARGET "${_t}")
      continue()
    endif()
    get_target_property(_type "${_t}" TYPE)
    if(NOT _type STREQUAL "EXECUTABLE" OR NOT _t MATCHES "(_tests|_selftest)$")
      continue()
    endif()
    if(_t IN_LIST ALAMO_O2_TEST_TARGETS)
      continue()
    endif()
    get_target_property(_pch_reuse "${_t}" PRECOMPILE_HEADERS_REUSE_FROM)
    get_target_property(_pch_own "${_t}" PRECOMPILE_HEADERS)
    # Never apply /Od to a target reusing the /O2 alamo_pch (or its own PCH), and skip targets already
    # configured with /Od + alamo_pch_test by _alamo_apply_shared_pch().
    if(_pch_reuse OR _pch_own)
      continue()
    endif()
    target_compile_options("${_t}" PRIVATE /Od)
  endforeach()
endfunction()

function(alamo_skip_test_exe_manifests)
  _alamo_collect_targets("${PROJECT_SOURCE_DIR}" _all_targets)
  foreach(_t IN LISTS _all_targets)
    if(NOT TARGET "${_t}")
      continue()
    endif()
    get_target_property(_type "${_t}" TYPE)
    if(NOT _type STREQUAL "EXECUTABLE")
      continue()
    endif()
    if(_t MATCHES "(_tests|_selftest)$")
      target_link_options("${_t}" PRIVATE /MANIFEST:NO)
    elseif(_ALAMO_STRIPPED_VS_LINK_EXE)
      get_target_property(_t_sources "${_t}" SOURCES)
      foreach(_src IN LISTS _t_sources)
        if(_src MATCHES "\\.manifest$")
          message(FATAL_ERROR "alamo_skip_test_exe_manifests: target '${_t}' has manifest source '${_src}'; forward it to vs_link_exe --manifests")
        endif()
      endforeach()
      get_target_property(_t_bin_dir "${_t}" BINARY_DIR)
      set(_vs_link_launcher
        "${CMAKE_COMMAND}" -E vs_link_exe
        "--msvc-ver=${MSVC_VERSION}"
        "--intdir=${_t_bin_dir}/CMakeFiles/${_t}.dir"
        "--rc=${CMAKE_RC_COMPILER}"
        "--mt=${CMAKE_MT}"
        --manifests --)
      set_property(TARGET "${_t}" PROPERTY CXX_LINKER_LAUNCHER "${_vs_link_launcher}")
    endif()
  endforeach()
endfunction()

# Apply the shared engine PCH to engine targets created in deferred calls of this directory.
cmake_language(DEFER CALL alamo_apply_deferred_pch_targets)

# Compile non-PCH / non-engine test-only executables at /Od in Release builds (skipping ALAMO_O2_TEST_TARGETS, ASan,
# ThinLTO, stack-usage, PGO, fuzzers, benchmarks, and packaged binaries).
cmake_language(DEFER CALL alamo_apply_fast_test_compile)

# Skip manifest embedding on test executables so Ninja invokes lld-link.exe directly without vs_link_exe.
cmake_language(DEFER CALL alamo_skip_test_exe_manifests)

# A tests/test_suites.txt rule that matches no configured test is stale (renamed test, or module not configured).
# Deferred: engine/render and engine/apps/game add some tests in deferred calls of this directory.
cmake_language(DEFER CALL alamo_test_suites_check)
