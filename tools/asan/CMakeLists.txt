# The asan preset checks itself: LLVM's runtime is the one loaded, and an error is reported with its function and line.
add_executable(alamo_asan_probe probe.cpp)
target_link_libraries(alamo_asan_probe PRIVATE alamo_engine_flags)
add_test(NAME alamo_asan_probe COMMAND ${CMAKE_COMMAND} -DPROBE=$<TARGET_FILE:alamo_asan_probe>
  "-DRUNTIME=${ALAMO_LLVM_RUNTIME_DIR}/clang_rt.asan_dynamic-x86_64.dll"
  -P ${CMAKE_CURRENT_SOURCE_DIR}/check.cmake)
set_tests_properties(alamo_asan_probe PROPERTIES TIMEOUT 120)
