# S2 - AI perception: perception-equation language (parser, linker, evaluator, coverage over the
# shipped Data\XML\AI\PerceptualEquations files) and galactic perception (the four galactic token
# paths, Node_Weight inputs for the all-pairs, PlayerView fill, CRC). docs/re/GALACTIC_ECONOMY.md section 6.
add_library(alamo_ai STATIC
  src/perception_equations.cpp
  src/galactic_perception.cpp
  src/galactic_seed.cpp
  src/ai_path_finder.cpp  # per-AI all-pairs path finder (legacy docs/re/GALACTIC.md §4, Lua Find_Path)
  src/ai_free_store_path.cpp  # free-store Get_Next_Hop, AI request flags, reachability flood (FIXPASS_GALACTIC §1)
  # A2 AI framework (shared with the tactical AI, A1): ai_*.hpp
  src/ai_definitions.cpp
  src/ai_learning.cpp
  src/ai_budget.cpp
  src/ai_plans.cpp
  src/ai_templates.cpp
  src/ai_goals.cpp
  src/ai_context.cpp
  src/ai_save.cpp  # N1 save / load of the framework, path finders and perception
)
add_library(alamo::ai ALIAS alamo_ai)
target_include_directories(alamo_ai PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_ai PUBLIC alamo_galactic alamo_data alamo_core alamo_engine_flags
                               PRIVATE alamo_objects)
# The AI save codec and record archives (src/ai_save_io.hpp, not installed) for the tactical AI's save code
# (engine/ai/tactical): an internal include directory, so its tactical_save_io.hpp shares them with the galactic AI.
add_library(alamo_ai_save_io INTERFACE)
target_include_directories(alamo_ai_save_io INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(alamo_ai_save_io INTERFACE alamo_galactic alamo_objects alamo_core)
# q6 / mcx1 t05: the galactic seed's force roles use galactic::galactic_dummy (galactic_rules.cpp, in alamo_galactic_sim,
# which exists when data, objects and commands are configured, as in every full build); without it no type is a valid
# starting force (there is no element-tag rule any more, D4).
if(TARGET alamo_galactic_sim)
  target_link_libraries(alamo_ai PRIVATE alamo_galactic_sim)
  target_compile_definitions(alamo_ai PUBLIC ALAMO_AI_HAVE_GALACTIC_SIM=1)  # PUBLIC: the tests guard on it too
endif()

add_executable(alamo_ai_unit_tests tests/test_ai.cpp)
target_link_libraries(alamo_ai_unit_tests PRIVATE alamo_ai alamo_objects Threads::Threads alamo_test_runner)
# Coverage reports for the shipped equations go to the entry's artifact folder (alamo::test::artifact_dir()).
target_compile_definitions(alamo_ai_unit_tests PRIVATE "ALAMO_AI_GOLDEN_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/golden\"")
# Real data (ALAMO_FOC_DATA / ALAMO_EAW_DATA) is read through the VFS (loose folders or MEG installs).
if(TARGET alamo_vfs)
  target_link_libraries(alamo_ai_unit_tests PRIVATE alamo_vfs)
  target_compile_definitions(alamo_ai_unit_tests PRIVATE ALAMO_AI_HAVE_VFS=1)
endif()
if(TARGET alamo_jobs)
  target_link_libraries(alamo_ai_unit_tests PRIVATE alamo_jobs)
  target_compile_definitions(alamo_ai_unit_tests PRIVATE ALAMO_AI_HAVE_JOBS=1)
endif()
# the seed options come from galactic::load_factions (alamo_galactic_sim).
if(TARGET alamo_galactic_sim)
  target_link_libraries(alamo_ai_unit_tests PRIVATE alamo_galactic_sim)
  target_compile_definitions(alamo_ai_unit_tests PRIVATE ALAMO_AI_HAVE_GALACTIC_SIM=1)
endif()
alamo_add_test_case(alamo_ai_unit_tests alamo_ai_tests)
set_tests_properties(alamo_ai_tests PROPERTIES TIMEOUT 120 COST 10)
# q6: galactic seed roles over Thrawn's Revenge (skips without the mod next to the Steam FoC install / ALAMO_TR_DATA).
alamo_add_test_case(alamo_ai_unit_tests alamo_ai_tests_tr_seed_roles CASE alamo_ai_tests ARGS --tr-seed-roles)
set_tests_properties(alamo_ai_tests_tr_seed_roles PROPERTIES TIMEOUT 300 COST 20)
alamo_label_slow(alamo_ai_tests_tr_seed_roles)

# --- A2 (owner: A2 agent) -------------------------------------------------------------------------------
# alamo_ai_lua: plan-script loading + script pool on the Lua bridge (shared with A1).
# alamo_ai_galactic: the galactic AI (perception tokens on the S3 GalacticSim, contexts, plans, task forces,
# free stores). engine/lua is configured before engine/ai, so TARGET tests work here.
if(TARGET alamo_lua AND TARGET alamo_lua_vm AND TARGET alamo_galactic_sim)
  add_library(alamo_ai_lua STATIC src/ai_lua_runtime.cpp)
  target_link_libraries(alamo_ai_lua PUBLIC alamo_ai alamo_lua alamo_engine_flags PRIVATE alamo_lua_vm)
  add_library(alamo_ai_galactic STATIC
    src/galactic_ai_tokens.cpp
    src/galactic_ai_token_registry.cpp
    src/galactic_ai_token_params.cpp
    src/galactic_ai_token_facts.cpp
    src/galactic_ai_token_snapshot.cpp
    src/galactic_ai_token_cache.cpp
    src/galactic_ai_token_force.cpp
    src/galactic_ai_token_target.cpp
    src/galactic_ai_token_player.cpp
    src/galactic_ai.cpp
    src/galactic_ai_context.cpp
    src/galactic_ai_task_forces.cpp
    src/galactic_ai_markup.cpp
    src/galactic_ai_player.cpp
    src/galactic_ai_plans.cpp
    src/galactic_ai_execution.cpp
    src/galactic_ai_free_store.cpp
    src/galactic_ai_paths.cpp
    src/galactic_ai_data.cpp
    src/galactic_pp.cpp
    src/galactic_build.cpp
    src/galactic_ai_save.cpp)
  target_link_libraries(alamo_ai_galactic PUBLIC alamo_ai_lua alamo_ai alamo_galactic_sim alamo_lua alamo_objects
                                                 alamo_commands alamo_data alamo_engine_flags PRIVATE alamo_lua_vm)
  target_sources(alamo_ai_unit_tests PRIVATE
    tests/test_ai_galactic.cpp
    tests/test_ai_galactic_goals_and_plans.cpp
    tests/test_ai_galactic_production_and_free_store.cpp
    tests/test_ai_galactic_tokens_and_save.cpp
    tests/test_ai_galactic_records.cpp
  )
  target_include_directories(alamo_ai_unit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)  # galactic_ai_impl.hpp (#119), galactic_ai_records.hpp (#145)
  # alamo_ai_tests' perception coverage also checks the in-game resolver's token registry.
  target_link_libraries(alamo_ai_unit_tests PRIVATE alamo_ai_galactic alamo_lua_vm alamo_ai_save_io)
  target_compile_definitions(alamo_ai_unit_tests PRIVATE ALAMO_AI_HAVE_GALACTIC_AI=1)
  alamo_add_test_case(alamo_ai_unit_tests alamo_ai_galactic_tests)
  set_tests_properties(alamo_ai_galactic_tests PROPERTIES TIMEOUT 900 COST 14)
  # Grouped retail batch: runs alamo_ai_tests and alamo_ai_galactic_tests in one process, sharing one FoC AI data load
  # (tests/shared_ai_data.hpp) instead of loading FoC 3x across the two suites. Slow tr_seed_roles stays separate.
  add_test(NAME alamo_ai_retail_batch
           COMMAND alamo_ai_unit_tests --cases alamo_ai_tests,alamo_ai_galactic_tests)
  set_tests_properties(alamo_ai_retail_batch PROPERTIES TIMEOUT 900 COST 25)
  # #145: the world's state records and their one field list each (src/galactic_ai_records.hpp, not installed): round
  # trip, save and CRC byte pins, older save versions, per-field coverage of the save and the CRC.
  alamo_add_test_case(alamo_ai_unit_tests alamo_ai_galactic_records_tests)
  # N1 save size guard: the whole FoC story campaign save, about twice the 2026-10-30 sizes (50 KB file, 334 KB of chunks).
  # The same guard holds late in the game (below); mid-battle story saves: alamo_game_save_tests "Story battle".
  # alamo_headless is configured after this folder (engine/apps), so the check is on the module list.
  set(_ai_story_guard_needs apps vfs objects commands tactical terrain)
  set(_ai_story_guard ON)
  foreach(_m IN LISTS _ai_story_guard_needs)
    if(NOT _m IN_LIST ALAMO_ENGINE_MODULES)
      set(_ai_story_guard OFF)
    endif()
  endforeach()
  if(_ai_story_guard)
    add_test(NAME alamo_ai_story_save_size
             COMMAND ${CMAKE_COMMAND} -DHEADLESS=$<TARGET_FILE:alamo_headless> -DOUT=${CMAKE_CURRENT_BINARY_DIR}/n1_story_size.alsv
                     -DMAX_FILE=120000 -DMAX_RAW=800000 -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/story_save_size.cmake)
    set_tests_properties(alamo_ai_story_save_size PROPERTIES TIMEOUT 300 COST 20 SKIP_REGULAR_EXPRESSION "SKIP: ")
    # late game, 2 h of game time (2026-10-31: 53775 bytes in the file, 356692 bytes of chunks; 4 h: 57848 / 384324).
    add_test(NAME alamo_ai_story_save_size_late
             COMMAND ${CMAKE_COMMAND} -DHEADLESS=$<TARGET_FILE:alamo_headless> -DOUT=${CMAKE_CURRENT_BINARY_DIR}/n1_story_size_late.alsv
                     -DSAVE_AT=216000 -DMAX_FILE=120000 -DMAX_RAW=800000 -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/story_save_size.cmake)
    set_tests_properties(alamo_ai_story_save_size_late PROPERTIES TIMEOUT 600 COST 60 SKIP_REGULAR_EXPRESSION "SKIP: ")
    alamo_asan_test_limits(alamo_ai_story_save_size_late TIMEOUT 4800)  # #2127: 1406 s beside other work
    alamo_label_slow(alamo_ai_story_save_size_late)
  endif()
else()
  add_test(NAME alamo_ai_retail_batch
           COMMAND alamo_ai_unit_tests --cases alamo_ai_tests)
  set_tests_properties(alamo_ai_retail_batch PROPERTIES TIMEOUT 300 COST 10)
endif()
# --- end A2 ----------------------------------------------------------------------------------------------

# --- A1 tactical AI (engine/ai/tactical, lib alamo_ai_tactical; owned by the A1 agent) ---
add_subdirectory(tactical)
