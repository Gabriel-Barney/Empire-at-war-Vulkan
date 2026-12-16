# Phase 2 engine (headless simulation core). Clean-room: written from docs/, never from re_reference/.
#
# Modules (each a static library under engine/<module>):
#   core      - hashing, logging, file-provider interface, galaxy DOD tables, parallel_for hook
#   vfs       - virtual file system implementing the verified Data\ resolution order (needs tools/meg)
#   data      - XML reader + game-database loaders (GameConstants, Planets, TradeRoutes, Campaigns)
#   jobs      - job system / thread pool + deterministic fixed-step tick
#   galactic  - planet graph, re-entrant A* fleet pathing, AI all-pairs (FW reference + parallel)
#   apps      - alamo_headless host (+ Phase 3 viewer)
#   test_support - header-only CHECK harness, env / data-root / file helpers and ParallelFor pool for the test exes
# Phase 3 (Vulkan 1.3 renderer):
#   assets    - ALO/ALA/texture loading into GPU-ready CPU data (no Vulkan)
#   rhi       - Vulkan 1.3 backend: runtime vulkan-1 loader, device, swapchain, memory, sync
#   materials - FXO -> PSO keys, constant layouts, SM6 HLSL hot-set + FF ubershader compiled by DXC
#   shaderxlat - track B: D3D9 SM1-2 bytecode -> HLSL -> SPIR-V (DXC at build time and, via dxcompiler.dll, at load time)
#   terrain   - .ted maps: terrain patches + per-material blend textures, water plane, environments, objects (CPU, no Vulkan)
#   render    - scene renderer joining assets + materials + rhi; alamo_render test app
# Phase 4 (game):
#   objects   - GameObjectType model (all XML fields, Variant_Of_Existing_Type), entity ids, SoA object store
#   anim      - sim-side animation state (clip/frame/blend, deterministic bone poses read by gameplay; R3)
#   commands  - command/event pipeline: player/AI/network orders queued and applied at a scheduled sim tick
#   lua       - vendored Lua 5.0.2 VM (approved 2026-10-27) + the engine's Lua bindings (one VM owner thread)
#   ai        - perception evaluation (Node_Weight, threat/value), later galactic and tactical AI
#   tactical  - land/space battle simulation: spatial tree (TreeCull); movement/ (S7) and combat/ (S8) subfolders
#   ui        - input, camera control, selection picking, later HUD and GUI (P1, P2, P4)
#   audio     - SFX/music/speech events on miniaudio (approved 2026-10-27), Bink video via FFmpeg later (P3)
#   video     - Bink movie playback through FFmpeg's Bink decoder (approved 2026-10-27, P3)
#
# ALAMO_ENGINE_MODULES limits which modules are configured (handy while one module is mid-edit).

set(ALAMO_ENGINE_MODULES "core;vfs;data;jobs;galactic;objects;anim;commands;tactical;lua;ai;assets;rhi;shaderxlat;materials;terrain;render;ui;audio;video;apps" CACHE STRING "Engine modules to configure")

# Phase 3 deps, project-local (toolchain\3_renderer_deps.cmd). Header-only Vulkan; vulkan-1 is loaded at runtime.
set(ALAMO_VULKAN_HEADERS "${PROJECT_SOURCE_DIR}/toolchain/vulkan-headers/include" CACHE PATH "Vulkan-Headers include dir")
if(WIN32)
  set(_alamo_dxc_default "${PROJECT_SOURCE_DIR}/toolchain/dxc/bin/x64/dxc.exe")
else()
  set(_alamo_dxc_default "dxc")
endif()
set(ALAMO_DXC "${_alamo_dxc_default}" CACHE FILEPATH "DXC executable (HLSL -> SPIR-V)")
# Runtime DXC (approved by Gabriel 2026-10-26): shaderxlat loads dxcompiler.dll dynamically to translate mod FXOs
# at load time. Apps copy it (and dxil.dll) next to the exe; nothing links against it.
if(WIN32)
  set(ALAMO_DXC_RUNTIME_DIR "${PROJECT_SOURCE_DIR}/toolchain/dxc/bin/x64" CACHE PATH "Folder with dxcompiler.dll/dxil.dll")
endif()
if(EXISTS "${ALAMO_VULKAN_HEADERS}/vulkan/vulkan.h")
  add_library(alamo_vulkan_headers INTERFACE)
  target_include_directories(alamo_vulkan_headers SYSTEM INTERFACE "${ALAMO_VULKAN_HEADERS}")
  target_compile_definitions(alamo_vulkan_headers INTERFACE VK_NO_PROTOTYPES)
endif()
# VMA v3.3.0 (header-only, MIT; approved by Gabriel 2026-10-26). Functions are fed at runtime
# (VMA_STATIC_VULKAN_FUNCTIONS=0, VMA_DYNAMIC_VULKAN_FUNCTIONS=1) since vulkan-1 is loaded dynamically.
set(ALAMO_VMA_INCLUDE "${PROJECT_SOURCE_DIR}/toolchain/vma/include" CACHE PATH "VMA include dir")
if(TARGET alamo_vulkan_headers AND EXISTS "${ALAMO_VMA_INCLUDE}/vk_mem_alloc.h")
  add_library(alamo_vma INTERFACE)
  target_include_directories(alamo_vma SYSTEM INTERFACE "${ALAMO_VMA_INCLUDE}")
  target_compile_definitions(alamo_vma INTERFACE VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
  target_link_libraries(alamo_vma INTERFACE alamo_vulkan_headers)
endif()

# Common warning/determinism flags for every engine target.
add_library(alamo_engine_flags INTERFACE)
if(MSVC)
  # /fp:precise + no FMA contraction keeps float results identical between builds (lockstep CRC).
  target_compile_options(alamo_engine_flags INTERFACE /W4 /fp:precise /utf-8 /permissive-)
  # Off-by-default MSVC warnings for the conversion family (docs/DECISIONS.md "MSVC is the only compiler"):
  # signed/unsigned conversion (C4365) and
  # comparison (C4388), int to float (C5219), narrowing to smaller ints and bit fields (C4242, C4254), sign extension
  # (C4826), int to bool (C4800), constant-range checks (C4287, C4296), non-virtual destructors (C4265) and unhandled
  # enum cases (C4062). C++ only (the vendored C sources keep /W4); angle-bracket includes (the STL, the SDK) are
  # external and stay quiet, the engine's own headers are all quoted.
  target_compile_options(alamo_engine_flags INTERFACE
    "$<$<COMPILE_LANGUAGE:CXX>:/w44365;/w44388;/w45219;/w44242;/w44254;/w44826;/w44800;/w44287;/w44296;/w44265;/w44062>"
    "$<$<COMPILE_LANGUAGE:CXX>:/external:anglebrackets;/external:W0>")
  # Warnings are errors in project code (docs/GROUND_UP_WORKFLOW_DESIGN.md "MSVC build and verification"). Vendored
  # code is exempt where it is built: Lua with /W0, miniaudio / VMA / FFmpeg behind #pragma warning(push, 0), SDK and
  # STL headers through /external:W0. -DALAMO_WARNINGS_AS_ERRORS=OFF to look at a backlog without stopping.
  option(ALAMO_WARNINGS_AS_ERRORS "Compile project code with /WX" ON)
  if(ALAMO_WARNINGS_AS_ERRORS)
    target_compile_options(alamo_engine_flags INTERFACE /WX)
  endif()
  # MSVC code analysis (C6xxx/C26xxx) on project code, the nightly "analyze" preset (dev.cmd check --preset analyze;
  # docs/DECISIONS.md "MSVC is the only compiler"). /analyze:external- skips the external (angle-bracket) headers.
  # /analyze:WX- keeps its findings from stopping the build (compiler warnings stay errors under /WX):
  # tools/analyze_report.py compares the per-file *.nativecodeanalysis.xml with tests/analyze_baseline.txt instead.
  option(ALAMO_ANALYZE "Compile project code with MSVC /analyze" OFF)
  if(ALAMO_ANALYZE)
    target_compile_options(alamo_engine_flags INTERFACE /analyze /analyze:external- /analyze:WX-)
  endif()
endif()
target_compile_features(alamo_engine_flags INTERFACE cxx_std_20)

find_package(Threads REQUIRED)

# Shared precompiled header. alamo_pch is a tiny static library that owns the PCH; every engine target
# created below reuses it (CMAKE_PRECOMPILE_HEADERS_REUSE_FROM), so the standard headers are parsed once per tree instead of
# once per target (the loop at the end of this file points every target at it). -DALAMO_PCH=OFF builds without it. A target whose flags differ (vendored Lua) opts out in its own file.
# Default: ON only when no compiler cache is active. sccache cannot cache a compile that uses /Fp (measured 2026-11-13:
# 519 of ~880 compiles uncacheable), so with the cache on the PCH costs more in cross-tree cache hits than it saves.
if(CMAKE_CXX_COMPILER_LAUNCHER)
  set(_alamo_pch_default OFF)
else()
  set(_alamo_pch_default ON)
endif()
option(ALAMO_PCH "Use the shared precompiled header (engine/pch)" ${_alamo_pch_default})
if(ALAMO_PCH)
  add_library(alamo_pch STATIC pch/pch_host.cpp)
  target_include_directories(alamo_pch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/core/include)
  target_link_libraries(alamo_pch PRIVATE alamo_engine_flags Threads::Threads)
  target_precompile_headers(alamo_pch PRIVATE pch/pch.hpp)
  set(CMAKE_PRECOMPILE_HEADERS_REUSE_FROM alamo_pch)
endif()

# Test tiers: tests that take more than a few seconds carry the ctest label "slow". The inner loop runs the fast tier
# (dev.cmd suite synthetic --fast, or dev.cmd test -LE slow); dev.cmd suite all runs everything. Call from the
# directory that created the tests (set_property(TEST) only sees tests of the current directory). Labels a test that
# does not exist as a no-op, so a list can name tests that are only built with some modules.
function(alamo_label_slow)
  foreach(_t IN LISTS ARGN)
    if(TEST ${_t})
      set_property(TEST ${_t} APPEND PROPERTY LABELS slow)
    endif()
  endforeach()
endfunction()

# Worker-count check (docs/SIMULATION.md "Worker-count check"): one scenario at 0 / 1 / 4 / 16 workers and the
# machine default (hardware threads - 1), per-tick CRCs compared. One ctest entry per count so a long run's counts go side
# by side under ctest -j: <name> runs `--workers 0 --crc-out <bin>/<name>_w0.crc` (FIXTURES_SETUP <name>_w0) and
# <name>_w<N> runs `--workers N --golden <that file>` (FIXTURES_REQUIRED <name>_w0). The command must accept
# --workers N, --crc-out FILE and --golden FILE (alamo_headless does) and fail when the golden differs.
#   alamo_add_worker_count_check(<name> COMMAND <exe> [arg...]
#       [SETUP_ARGS arg...]   extra args for the 0-worker entry only (e.g. --golden <checked-in file>, an --expect check)
#       [CHECK_ARGS arg...]   extra args for the other entries only
#       [WORKERS n...]        counts besides 0 (default 1 4 16, plus <name>_wmax at the machine default; duplicates and 0 dropped)
#       [TIMEOUT s] [SLOW]    TIMEOUT for every entry; SLOW labels them all "slow" (do it for runs over ~5 s)
#       [PROPERTIES p v...]   more test properties for every entry (e.g. SKIP_RETURN_CODE 77)
#       [REFERENCE])          the behaviour check (docs/SIMULATION.md "Behaviour check"): <name>_reference compares the
#                             0-worker log with tests/goldens/behaviour/<name>.crc (tools/goldens/behaviour_check.py;
#                             label behaviour). Synthetic scenarios only: the reference is the same on every machine.
# More entries can compare against the same log: FIXTURES_REQUIRED <name>_w0 and --golden <bin>/<name>_w0.crc
# (the path is also in <name>_CRC in the caller's scope). For short scenarios the in-process form is
# alamo::jobs::check_worker_counts() (engine/jobs crc_recorder.hpp).
function(alamo_add_worker_count_check name)
  cmake_parse_arguments(PARSE_ARGV 1 _wc "SLOW;REFERENCE" "TIMEOUT" "COMMAND;SETUP_ARGS;CHECK_ARGS;WORKERS;PROPERTIES")
  if(NOT _wc_COMMAND)
    message(FATAL_ERROR "alamo_add_worker_count_check(${name}): COMMAND is required")
  endif()
  # The machine default gets a fixed name, <name>_wmax, so the entry list (tests/required_synthetic.txt) is the same on
  # every machine whatever its core count.
  set(_max "")
  if(NOT _wc_WORKERS)
    cmake_host_system_information(RESULT _cores QUERY NUMBER_OF_LOGICAL_CORES)
    math(EXPR _max "${_cores} - 1")
    if(_max LESS 1)
      set(_max 1)
    endif()
    set(_wc_WORKERS 1 4 16)
  endif()
  list(REMOVE_DUPLICATES _wc_WORKERS)
  list(REMOVE_ITEM _wc_WORKERS 0)
  set(_crc ${CMAKE_CURRENT_BINARY_DIR}/${name}_w0.crc)
  set(_props ${_wc_PROPERTIES})
  if(_wc_TIMEOUT)
    list(APPEND _props TIMEOUT ${_wc_TIMEOUT})
  endif()
  if(_wc_SLOW)
    list(APPEND _props LABELS slow)
  endif()
  add_test(NAME ${name} COMMAND ${_wc_COMMAND} --workers 0 --crc-out ${_crc} ${_wc_SETUP_ARGS})
  set_tests_properties(${name} PROPERTIES FIXTURES_SETUP ${name}_w0 ${_props})
  set(_entries "")
  foreach(_w IN LISTS _wc_WORKERS)
    list(APPEND _entries "${_w}:${_w}")
  endforeach()
  if(_max)
    list(APPEND _entries "max:${_max}")
  endif()
  foreach(_e IN LISTS _entries)
    string(REPLACE ":" ";" _e "${_e}")
    list(GET _e 0 _suffix)
    list(GET _e 1 _w)
    add_test(NAME ${name}_w${_suffix} COMMAND ${_wc_COMMAND} --workers ${_w} --golden ${_crc} ${_wc_CHECK_ARGS})
    set_tests_properties(${name}_w${_suffix} PROPERTIES FIXTURES_REQUIRED ${name}_w0 ${_props})
    set_property(TEST ${name}_w${_suffix} APPEND PROPERTY LABELS determinism)
  endforeach()
  # tools/test_suite.py never retries a determinism check: a second run of one proves nothing
  set_property(TEST ${name} APPEND PROPERTY LABELS determinism)
  if(_wc_REFERENCE)
    find_program(ALAMO_BEHAVIOUR_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
    find_program(ALAMO_BEHAVIOUR_PYTHON NAMES python python3)
    if(NOT ALAMO_BEHAVIOUR_PYTHON)
      message(FATAL_ERROR "alamo_add_worker_count_check(${name} REFERENCE): no python for the behaviour check")
    endif()
    add_test(NAME ${name}_reference
             COMMAND ${ALAMO_BEHAVIOUR_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/goldens/behaviour_check.py compare ${name} ${_crc})
    set_tests_properties(${name}_reference PROPERTIES FIXTURES_REQUIRED ${name}_w0 TIMEOUT 60 LABELS "behaviour;determinism")
  endif()
  set(${name}_CRC ${_crc} PARENT_SCOPE)
endfunction()

# A test's limits in the AddressSanitizer build only (the nightly asan preset, ALAMO_ASAN): for the few tests ASan slows
# far past its usual 2-3x (a brute-force reference loop, whole battles), so the plain build keeps its own limit (#1834).
# RUN_SERIAL is for a long test that runs its own worker threads: the nightly runs four tests at once on a four-core
# runner, where such a test and its neighbours each took about twice as long as alone. State the measured times at the
# call.
#   alamo_asan_test_limits(<test> TIMEOUT <seconds> [RUN_SERIAL])
function(alamo_asan_test_limits test)
  cmake_parse_arguments(PARSE_ARGV 1 _al "RUN_SERIAL" "TIMEOUT" "")
  if(NOT _al_TIMEOUT)
    message(FATAL_ERROR "alamo_asan_test_limits(${test}): TIMEOUT is required")
  endif()
  if(ALAMO_ASAN)
    set_tests_properties(${test} PROPERTIES TIMEOUT ${_al_TIMEOUT})
    if(_al_RUN_SERIAL)
      set_tests_properties(${test} PROPERTIES RUN_SERIAL ON)
    endif()
  endif()
endfunction()

# Test support (CU4). Not in ALAMO_ENGINE_MODULES (a cached list), so existing build trees get it too.
add_subdirectory(test_support)

function(_alamo_collect_targets dir out)
  get_property(_t DIRECTORY ${dir} PROPERTY BUILDSYSTEM_TARGETS)
  get_property(_s DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
  foreach(_d IN LISTS _s)
    _alamo_collect_targets(${_d} _sub)
    list(APPEND _t ${_sub})
  endforeach()
  set(${out} ${_t} PARENT_SCOPE)
endfunction()

# Module list and its dependencies (2026-11-21). Every "Cannot open include file" failure of 2026-11-14 to 21
# (54 records) came from a module list that left out a module another one links (core, ai for apps, assets for terrain)
# or held a name that is not a module (game, tactical_combat, a PowerShell --%), which used to be dropped silently; a
# link to a missing alamo_* target then counts as a plain library file and the include directories are just absent.
# Now an unknown name stops the configure, and the modules that configured targets link (unconditional links only; an
# if(TARGET ...) link stays off as before) are added until nothing is missing.
set(_alamo_modules core vfs data jobs galactic objects anim commands tactical lua ai assets rhi shaderxlat materials terrain render ui audio video apps)
foreach(m IN LISTS ALAMO_ENGINE_MODULES)
  if(NOT m IN_LIST _alamo_modules)
    set(_hint "")
    foreach(k IN LISTS _alamo_modules)
      string(FIND "${m}" "${k}" _pos)
      if(_pos EQUAL 0)
        set(_hint " (did you mean ${k}? sub-libraries such as ${m} are part of their module)")
      endif()
    endforeach()
    if(m STREQUAL "game" OR m STREQUAL "headless")
      set(_hint " (alamo_${m} is built by the apps module)")
    endif()
    message(FATAL_ERROR "ALAMO_ENGINE_MODULES: '${m}' is not an engine module${_hint}. Modules: ${_alamo_modules}")
  endif()
endforeach()
# Targets whose name does not start with their module's name.
set(_alamo_target_module_vma rhi)
set(_alamo_target_module_vulkan_headers rhi)
set(_alamo_target_module_miniaudio audio)
set(_alamo_wanted ${ALAMO_ENGINE_MODULES})
set(_alamo_added "")
set(_alamo_dep_added "")
foreach(_round RANGE 30)
  set(ALAMO_ENGINE_MODULES ${_alamo_added} ${_alamo_wanted})  # what later-added modules see in IN_LIST checks
  foreach(m IN LISTS _alamo_modules)
    if(m IN_LIST _alamo_wanted AND NOT m IN_LIST _alamo_added AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${m}/CMakeLists.txt)
      list(APPEND _alamo_added ${m})
      add_subdirectory(${m})
    endif()
  endforeach()
  _alamo_collect_targets(${CMAKE_CURRENT_SOURCE_DIR} _alamo_have)
  set(_alamo_wanted "")
  set(_alamo_unknown "")
  foreach(_t IN LISTS _alamo_have)
    get_target_property(_l1 ${_t} LINK_LIBRARIES)
    get_target_property(_l2 ${_t} INTERFACE_LINK_LIBRARIES)
    foreach(_lib IN LISTS _l1 _l2)
      if(_lib MATCHES "^alamo_([a-z0-9_]+)$" AND NOT TARGET ${_lib})
        set(_name ${CMAKE_MATCH_1})
        set(_mod "${_alamo_target_module_${_name}}")
        if(NOT _mod)
          foreach(k IN LISTS _alamo_modules)
            if(_name STREQUAL k OR _name MATCHES "^${k}_")
              set(_mod ${k})
            endif()
          endforeach()
        endif()
        if(_mod AND NOT _mod IN_LIST _alamo_added)
          list(APPEND _alamo_wanted ${_mod})
        else()
          list(APPEND _alamo_unknown "${_t} links ${_lib}")
        endif()
      endif()
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES _alamo_wanted)
  if(NOT _alamo_wanted)
    break()
  endif()
  list(APPEND _alamo_dep_added ${_alamo_wanted})
endforeach()
set(ALAMO_ENGINE_MODULES ${_alamo_added})
if(_alamo_dep_added)
  message(STATUS "ALAMO_ENGINE_MODULES: added for links: ${_alamo_dep_added}")
endif()
if(_alamo_unknown)
  list(REMOVE_DUPLICATES _alamo_unknown)
  message(FATAL_ERROR "Links to alamo_* targets that no configured module defines: ${_alamo_unknown}. The module that defines it was configured without what that target needs: add those modules to the list, or use all.")
endif()

function(_alamo_apply_shared_pch)
  if(NOT ALAMO_PCH OR NOT TARGET alamo_pch)
    return()
  endif()
  foreach(_t IN LISTS ARGN)
    if(NOT TARGET ${_t})
      continue()
    endif()
    get_target_property(_type ${_t} TYPE)
    get_target_property(_off ${_t} DISABLE_PRECOMPILE_HEADERS)
    get_target_property(_own ${_t} PRECOMPILE_HEADERS)
    if(NOT _t STREQUAL alamo_pch AND NOT _off AND NOT _own AND _type MATCHES "^(STATIC_LIBRARY|EXECUTABLE|OBJECT_LIBRARY)$")
      set_property(TARGET ${_t} PROPERTY PRECOMPILE_HEADERS_REUSE_FROM alamo_pch)
    endif()
  endforeach()
endfunction()

# Engine targets created in root-level deferred calls (cmake_language(DEFER DIRECTORY ${PROJECT_SOURCE_DIR} ...))
# exist only after this file finishes; register them at their creation sites and apply the shared PCH in a final
# deferred call from the top-level CMakeLists.txt.
function(alamo_register_deferred_pch_targets)
  set_property(GLOBAL APPEND PROPERTY ALAMO_DEFERRED_PCH_TARGETS ${ARGN})
endfunction()

function(alamo_apply_deferred_pch_targets)
  get_property(_deferred GLOBAL PROPERTY ALAMO_DEFERRED_PCH_TARGETS)
  if(_deferred)
    list(REMOVE_DUPLICATES _deferred)
    _alamo_apply_shared_pch(${_deferred})
  endif()
endfunction()

# Point every engine library / executable created during add_subdirectory above at the shared PCH (deferred engine
# targets register via alamo_register_deferred_pch_targets). Targets that opted out (DISABLE_PRECOMPILE_HEADERS) or
# already have their own PCH stay.
if(ALAMO_PCH)
  _alamo_collect_targets(${CMAKE_CURRENT_SOURCE_DIR} _alamo_all_targets)
  _alamo_apply_shared_pch(${_alamo_all_targets})
endif()
