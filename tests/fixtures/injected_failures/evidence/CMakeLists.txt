# Injected failures that leave evidence (tools/injected_failures.py evidence). A separate project: never part of a suite.
# It uses the engine's own suite file, so the folders the entries write to are the ones real entries get.
cmake_minimum_required(VERSION 3.28)
project(alamo_injected_evidence NONE)
enable_testing()
cmake_path(SET PROJECT_SOURCE_DIR NORMALIZE "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
include("${PROJECT_SOURCE_DIR}/cmake/AlamoTestSuites.cmake")

# PASS_FROM: the run of the entry that passes first. A third argument makes each run leave a crash report.
function(add_injected name pass_from)
  add_test(NAME alamo_injected_evidence_${name}
           COMMAND ${CMAKE_COMMAND} -DPASS_FROM=${pass_from} "-DCRASH=${ARGN}" "-DRUNS=${CMAKE_CURRENT_BINARY_DIR}/${name}.runs"
                   -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/process.cmake")
endfunction()
foreach(i RANGE 1 5)
  add_injected(pass${i} 1)
endforeach()
add_subdirectory(subfolder)  # pass6
add_injected(crash 1 ON)
add_injected(fail 99)
add_injected(flaky 2)
add_injected(fail_w4 99)  # a worker-count entry, which is never retried
