# The unsupported-CPU check (src/cpu_check.cpp). alamo_use_cpu_check(<exe> [WINDOWED]) makes a program run it before its
# C++ static initialisers: it prints the reason, and with WINDOWED also shows it in a message box, then exits.
set(ALAMO_REQUIRE_AVX2 0)
foreach(_window 0 1)
  add_library(alamo_cpu_check_${_window} STATIC src/cpu_check.cpp)
  target_include_directories(alamo_cpu_check_${_window} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_definitions(alamo_cpu_check_${_window} PRIVATE ALAMO_REQUIRE_AVX2=${ALAMO_REQUIRE_AVX2}
                                                                ALAMO_CPU_CHECK_WINDOW=${_window})
  target_link_libraries(alamo_cpu_check_${_window} PRIVATE alamo_engine_flags)
  target_link_options(alamo_cpu_check_${_window} INTERFACE /INCLUDE:alamo_cpu_check_entry)
  set_target_properties(alamo_cpu_check_${_window} PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(ALAMO_THINLTO)  # nothing of the rest of the program may be inlined into the check
    target_compile_options(alamo_cpu_check_${_window} PRIVATE -fno-lto)
  endif()
  if(ALAMO_PROFILE STREQUAL "generate")  # the check runs before the profile runtime has started
    target_compile_options(alamo_cpu_check_${_window} PRIVATE -fno-profile-generate)
  endif()
  if(ALAMO_ASAN)  # the check runs before the AddressSanitizer runtime has started
    target_compile_options(alamo_cpu_check_${_window} PRIVATE -fno-sanitize=address)
  endif()
endforeach()
target_link_libraries(alamo_cpu_check_1 PRIVATE user32)

function(alamo_use_cpu_check exe)
  cmake_parse_arguments(PARSE_ARGV 1 _cc "WINDOWED" "" "")
  target_link_libraries(${exe} PRIVATE alamo_cpu_check_$<BOOL:${_cc_WINDOWED}>)
endfunction()

# Prints from a C++ static initialiser: the check must have ended the program before that.
add_executable(alamo_cpu_check_probe tests/probe.cpp)
target_link_libraries(alamo_cpu_check_probe PRIVATE alamo_engine_flags)
alamo_use_cpu_check(alamo_cpu_check_probe)
add_executable(alamo_cpu_check_tests tests/test_cpu_check.cpp)
target_link_libraries(alamo_cpu_check_tests PRIVATE alamo_cpu_check_0 alamo_test_support user32)
