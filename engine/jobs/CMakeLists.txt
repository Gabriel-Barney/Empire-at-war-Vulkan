# B4 - job system, deterministic helpers, fixed-step tick. No third-party deps.
add_library(alamo_jobs STATIC
  src/job_system.cpp
  src/scratch.cpp
  src/tick.cpp
  src/topology.cpp
)
add_library(alamo::jobs ALIAS alamo_jobs)
target_include_directories(alamo_jobs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_jobs PUBLIC alamo_core)

add_executable(alamo_jobs_unit_tests
  tests/test_jobs.cpp
  tests/test_crc_harness.cpp
)
target_link_libraries(alamo_jobs_unit_tests PRIVATE alamo_jobs alamo_test_runner)

alamo_add_test_case(alamo_jobs_unit_tests alamo_jobs_tests)
set_tests_properties(alamo_jobs_tests PROPERTIES TIMEOUT 900 COST 12)

# Benchmark (not a test): alamo_jobs_bench [max_workers]
add_executable(alamo_jobs_bench bench/bench_jobs.cpp)
target_link_libraries(alamo_jobs_bench PRIVATE alamo_jobs)

# Q1: per-tick CRC harness on the job system - identical CRC sequences for 0/1/4/N workers.
alamo_add_test_case(alamo_jobs_unit_tests alamo_jobs_crc_tests)
set_tests_properties(alamo_jobs_crc_tests PROPERTIES TIMEOUT 300)
