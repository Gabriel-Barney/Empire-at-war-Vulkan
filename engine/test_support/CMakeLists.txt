# Support for the engine test exes, never linked by engine libraries.
#   alamo/test/support.hpp             CHECK / g_fail / section / report, env_or_empty / env_or, the FoC / EaW data
#                                      roots, write_file / read_file, kSkipReturnCode (77)
#   alamo/test/thread_parallel_for.hpp the one std::thread ParallelFor pool the 1 / 4 / N-thread CRC tests use
#   alamo/test/stub_battle_view.hpp    #810 the hand-built battle read view (sim::BattleReadView; the user links sim)
add_library(alamo_test_support INTERFACE)
add_library(alamo::test_support ALIAS alamo_test_support)
target_include_directories(alamo_test_support INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
# thread_parallel_for.hpp includes alamo/core/parallel.hpp, which every user already gets from its module (core links
# Threads). alamo_core is deliberately not linked here, so adding this target never moves core on a link line (the
# render / headless exes keep core first, see engine/render/CMakeLists.txt).
target_link_libraries(alamo_test_support INTERFACE alamo_engine_flags)

# Keep Debug CRT reports in CTest's output and let abort() exit without a modal dialog.
add_library(alamo_test_debug_crt OBJECT EXCLUDE_FROM_ALL debug_crt.cpp)
target_link_libraries(alamo_test_debug_crt PRIVATE alamo_engine_flags)
set_target_properties(alamo_test_debug_crt PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
target_sources(alamo_test_support INTERFACE "$<$<CONFIG:Debug>:$<TARGET_OBJECTS:alamo_test_debug_crt>>")

# alamo/test/heap_leak.hpp (#2074): a test links alamo_test_heap_count to use it. An object, not a library, so that the
# operator new and delete it defines are the exe's.
add_library(alamo_test_heap_count_objects OBJECT EXCLUDE_FROM_ALL heap_count.cpp)
target_include_directories(alamo_test_heap_count_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_test_heap_count_objects PRIVATE alamo_engine_flags)
set_target_properties(alamo_test_heap_count_objects PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
add_library(alamo_test_heap_count INTERFACE)
target_sources(alamo_test_heap_count INTERFACE $<TARGET_OBJECTS:alamo_test_heap_count_objects>)

# Shared main() for consolidated per-module unit-test runners (--case <name> [extra args...], --list).
# Compiled once as an object library (DISABLE_PRECOMPILE_HEADERS ON) so both /O2 and /Od test runners can link it.
add_library(alamo_test_runner_objects OBJECT EXCLUDE_FROM_ALL runner_main.cpp)
target_include_directories(alamo_test_runner_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_test_runner_objects PRIVATE alamo_engine_flags)
set_target_properties(alamo_test_runner_objects PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
add_library(alamo_test_runner INTERFACE)
target_link_libraries(alamo_test_runner INTERFACE alamo_test_support)
target_sources(alamo_test_runner INTERFACE $<TARGET_OBJECTS:alamo_test_runner_objects>)

# alamo_test_gate: runs a retail / vulkan / traces / validation CTest entry only when its prerequisites are present; exit 77 (the
# entries' SKIP_RETURN_CODE) with a SKIP-PREREQ reason otherwise, or a failure when ALAMO_TEST_REQUIRE names the suite.
# cmake/AlamoTestSuites.cmake puts it in front of every optional-suite entry. Win32 + Vulkan headers only.
add_executable(alamo_test_gate gate/test_gate.cpp)
target_link_libraries(alamo_test_gate PRIVATE alamo_engine_flags)
if(TARGET alamo_vulkan_headers)
  target_link_libraries(alamo_test_gate PRIVATE alamo_vulkan_headers)
  target_compile_definitions(alamo_test_gate PRIVATE ALAMO_GATE_HAS_VULKAN)
endif()
set_target_properties(alamo_test_gate PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
