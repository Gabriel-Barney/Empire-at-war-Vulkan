add_executable(alamo_fuzz_smoke smoke/fuzz_smoke.cpp smoke/fuzz_targets.cpp smoke/asset_targets.cpp)
target_link_libraries(alamo_fuzz_smoke PRIVATE alamo_core alamo_engine_flags)
foreach(_pair "TERRAIN=alamo_terrain" "UI=alamo_ui_hud" "ANIM=alamo_anim" "PARTICLES=alamo_render_particles"
              "LUA=alamo_lua_vm" "AUDIO=alamo_audio" "VIDEO=alamo_video" "VFS=alamo_vfs" "ASSETS=alamo_assets"
              "MEG=alamo_meg" "DATA=alamo_data")
  string(REPLACE "=" ";" _kv "${_pair}")
  list(GET _kv 0 _flag)
  list(GET _kv 1 _lib)
  if(TARGET ${_lib})
    target_link_libraries(alamo_fuzz_smoke PRIVATE ${_lib})
    target_compile_definitions(alamo_fuzz_smoke PRIVATE ALAMO_FUZZ_HAVE_${_flag}=1)
  endif()
endforeach()
if(TARGET alamo_assets)
  target_link_libraries(alamo_fuzz_smoke PRIVATE alamo_formats)  # the alo target's strict reader
endif()
if(TARGET alamo_terrain)
  target_include_directories(alamo_fuzz_smoke PRIVATE ${PROJECT_SOURCE_DIR}/engine/terrain/tests)  # synthetic_map.hpp
endif()
# Fixed input counts, so every machine runs the same inputs; --seconds is only a backstop. Measured 2026-12-24 on the
# 8-core development machine: 1.0 to 1.5 s per target (bink, a header probe, 0.6 s), meant as 2-3 s on a 4-core CI
# runner. The AddressSanitizer build has its own counts, 3 to 45 s per target
# there: it slows each target differently, lc the most (a damaged chunk claims huge blocks, which ASan maps and poisons).
if(ALAMO_ASAN)
  set(_fuzz_seconds 300)
  set(_fuzz_iterations ted=60000 dat=1000000 mtd=1000000 rc=100000 clip=100000 particle=200000 lc=6000 wav=100000
      bink=1000000 alo=100000 meg=1000000 texture=3000000 xml=500000 save=200000)
else()
  set(_fuzz_seconds 30)
  set(_fuzz_iterations ted=70000 dat=2000000 mtd=3000000 rc=200000 clip=150000 particle=350000 lc=180000 wav=90000
      bink=3000000 alo=80000 meg=1000000 texture=2000000 xml=420000 save=52000)
endif()
list(JOIN _fuzz_iterations "," _fuzz_iterations_csv)
# Partition all 14 fuzz targets across 4 balanced CTest entries (~4s each on CI; #2436).
set(_fuzz_shards
    "save,particle,rc"
    "lc,alo,ted,bink"
    "meg,texture,clip"
    "wav,xml,dat,mtd")
# Verify at configure time that the shard partition covers every target in _fuzz_iterations exactly once.
set(_fuzz_expected_targets "")
foreach(_entry IN LISTS _fuzz_iterations)
  string(REGEX REPLACE "=.*$" "" _tname "${_entry}")
  list(APPEND _fuzz_expected_targets "${_tname}")
endforeach()
set(_fuzz_covered_targets "")
foreach(_shard_only IN LISTS _fuzz_shards)
  string(REPLACE "," ";" _shard_list "${_shard_only}")
  list(APPEND _fuzz_covered_targets ${_shard_list})
endforeach()
list(LENGTH _fuzz_covered_targets _fuzz_covered_raw_len)
list(REMOVE_DUPLICATES _fuzz_covered_targets)
list(LENGTH _fuzz_covered_targets _fuzz_covered_uniq_len)
if(NOT _fuzz_covered_raw_len EQUAL _fuzz_covered_uniq_len)
  message(FATAL_ERROR "tools/fuzz/CMakeLists.txt: duplicate target across _fuzz_shards")
endif()
list(SORT _fuzz_expected_targets)
list(SORT _fuzz_covered_targets)
if(NOT _fuzz_expected_targets STREQUAL _fuzz_covered_targets)
  message(FATAL_ERROR "tools/fuzz/CMakeLists.txt: _fuzz_shards (${_fuzz_covered_targets}) must match _fuzz_iterations targets (${_fuzz_expected_targets})")
endif()
set(_fuzz_idx 0)
foreach(_shard_only IN LISTS _fuzz_shards)
  add_test(NAME alamo_fuzz_smoke_${_fuzz_idx}
           COMMAND alamo_fuzz_smoke --iterations ${_fuzz_iterations_csv} --seconds ${_fuzz_seconds}
                   --only ${_shard_only} --out ${CMAKE_CURRENT_BINARY_DIR}/fuzz_smoke_${_fuzz_idx})
  set_tests_properties(alamo_fuzz_smoke_${_fuzz_idx} PROPERTIES LABELS slow TIMEOUT 600 COST 8
                       PASS_REGULAR_EXPRESSION "FUZZ_SMOKE PASS")
  alamo_asan_test_limits(alamo_fuzz_smoke_${_fuzz_idx} TIMEOUT 1800)
  math(EXPR _fuzz_idx "${_fuzz_idx} + 1")
endforeach()
