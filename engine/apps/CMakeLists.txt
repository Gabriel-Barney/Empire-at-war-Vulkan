# S5 / G0 game host library: mode stack (galactic / land / space), main loop + pacing, command
# handlers, map spawning, per-tick CRC. Integrates objects, commands, tactical, terrain, jobs, and always the story,
# animation, Lua and AI (engine/CMakeLists.txt adds their modules when it is built).
# three static libraries along the header layers (legacy docs/status/apps-sim-split-plan.md), so lanes own a target:
#   alamo_sim_base     game modes, pacing, SimHost (+ save), session, map spawn, scenario, object scripts, bench, story, anim
#   alamo_sim_battle   battle catalog, TacticalBattle (tactical_battle*.cpp, the L1 loaders), BattleAi   -> base
#   alamo_sim_campaign CampaignBattles (+ its tactical AI hookup)                                        -> battle
# alamo_sim (alias alamo::sim) is the INTERFACE aggregate of all of them: consumers link it unchanged. alamo_sim_config
# carries the include directory and the ALAMO_SIM_HAVE_BATTLES definition, PUBLIC as before, so every sim source and consumer
# sees the same set.
# The module list that builds alamo_sim is repeated in engine/CMakeLists.txt (_alamo_sim_selected): keep them the same.
set(_alamo_sim OFF)
if(TARGET alamo_objects AND TARGET alamo_commands AND TARGET alamo_tactical AND TARGET alamo_terrain AND TARGET alamo_jobs
   AND TARGET alamo_galactic_sim)
  if(NOT TARGET alamo_lua)
    message(FATAL_ERROR "engine/apps: the simulation needs Lua 5.0.2 (run toolchain\\7_lua.cmd)")
  endif()
  set(_alamo_sim ON)
  add_library(alamo_sim_config INTERFACE)
  target_include_directories(alamo_sim_config INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/sim/include)
  add_library(alamo_sim_base STATIC
    sim/src/pacing.cpp
    sim/src/game_modes.cpp
    sim/src/sim_host.cpp
    sim/src/ship_names.cpp
    sim/src/sim_host_save.cpp   # N1 save / load (owner: n1-host)
    sim/src/save_session.cpp    # N1 session descriptor + data fingerprints
    sim/src/map_spawn.cpp
    sim/src/scenario.cpp
    sim/src/object_scripts.cpp  # q6: game-object Lua scripts (SimConfig::object_scripts)
    sim/src/bench_scenario.cpp  # benchmark scenario manifest (alamo_headless --bench; alamo_game in BM2)
    sim/src/bench_stats.cpp     # tick statistics, result comparison, result JSON (shared with BM2)
    # S4 story & campaign events: engine/lua's StoryModel + one LuaVm per plot script (lua.h for ServiceRate / LastService).
    sim/src/story_session.cpp
    sim/src/story_session_data.cpp
    sim/src/story_session_rewards.cpp
    sim/src/story_session_events.cpp
    sim/src/story_session_save.cpp
    sim/src/story_rewards.cpp
    sim/src/story_rewards_apply.cpp
    sim/src/story_random_story.cpp
    sim/src/sim_anim.cpp        # S10-int / R3: sim-owned animation (SimAnimation, T5.anim)
  )
  target_link_libraries(alamo_sim_base PUBLIC alamo_sim_config alamo_objects alamo_commands alamo_tactical alamo_terrain alamo_jobs
                                              alamo_galactic_sim alamo_lua alamo_anim alamo_core alamo_engine_flags)
  if(TARGET alamo_tactical_movement)  # TacticalMode::obstacle_of (game_modes.cpp: space avoidance obstacles)
    target_link_libraries(alamo_sim_base PUBLIC alamo_tactical_movement)
  endif()
  set(_alamo_sim_libs alamo_sim_base)
  add_library(alamo_sim INTERFACE)
  add_library(alamo::sim ALIAS alamo_sim)
  target_link_libraries(alamo_sim INTERFACE alamo_sim_base)

  # S10 battle transitions (legacy docs/re/BATTLE_TRANSITIONS.md): tactical battles of galactic conflicts on
  # MovementSystem (S7) + CombatSystem (S8): battle_catalog / tactical_battle / campaign_battles.
  # S10-int: the battles run combat through the S9 AbilitySystem (abilities required).
  if(TARGET alamo_tactical_movement AND TARGET alamo_tactical_combat AND TARGET alamo_tactical_abilities)
    add_library(alamo_sim_battle STATIC
      sim/src/battle_catalog.cpp
      sim/src/battle_catalog_bounds.cpp
      sim/src/tactical_battle.cpp
      sim/src/tactical_battle_movement_setup.cpp
      sim/src/tactical_battle_deployment.cpp
      sim/src/tactical_battle_arrival.cpp
      sim/src/tactical_battle_execute_orders.cpp
      sim/src/tactical_battle_attack_blocks.cpp
      sim/src/tactical_battle_orders.cpp
      sim/src/tactical_battle_order_ends.cpp
      sim/src/tactical_battle_reinforcement.cpp
      sim/src/tactical_battle_drop_layout.cpp
      sim/src/tactical_battle_landing.cpp
      sim/src/tactical_battle_removal.cpp
      sim/src/tactical_battle_unit_facts.cpp  # #2315: the unit facts movement, combat and abilities copy from each other
      sim/src/tactical_battle_movement_tick.cpp
      sim/src/tactical_battle_fighters.cpp
      sim/src/tactical_battle_fighter_targets.cpp
      sim/src/tactical_battle_presence.cpp
      sim/src/tactical_battle_animation.cpp
      sim/src/tactical_battle_effects.cpp
      sim/src/tactical_battle_combat_events.cpp
      sim/src/tactical_battle_death_clones.cpp
      sim/src/tactical_battle_combat_sync.cpp
      sim/src/tactical_battle_commands.cpp
      sim/src/tactical_battle_ownership.cpp
      sim/src/tactical_battle_diagnostics.cpp
      sim/src/tactical_battle_hash.cpp
      sim/src/tactical_battle_services.cpp  # the tick as a services phase graph
      # Fog of war (tactical_battle_fog.cpp) and S4 garrisons + structure capture (tactical_battle_garrison.cpp).
      sim/src/tactical_battle_fog.cpp
      sim/src/tactical_battle_garrison.cpp
      sim/src/tactical_battle_l1.cpp sim/src/tactical_battle_l1_strikes.cpp  # L1 systems (owner: tactical-systems agent)
      sim/src/tactical_battle_pads.cpp       # Int-final: build pads (L1_S4_REMAINING §3.6)
      sim/src/tactical_battle_transition.cpp
      sim/src/tactical_battle_construction.cpp
      sim/src/tactical_battle_teams.cpp
      sim/src/tactical_battle_terrain.cpp
      sim/src/tactical_battle_map_load.cpp
      sim/src/tactical_battle_placement.cpp
      sim/src/tactical_battle_fleet_arrivals.cpp
      sim/src/tactical_battle_skirmish_setup.cpp
      sim/src/tactical_battle_skirmish.cpp   # skai: skirmish map battles (income)
      sim/src/tactical_battle_bounty.cpp     # #574: the tactical kill bounty (Bounty_On_Faction_Ability)
      sim/src/tactical_battle_victory.cpp    # the tactical victory monitor (BT §3.1a)
      sim/src/tactical_battle_story_rewards.cpp  # DISABLE_REINFORCEMENTS / CHANGE_OWNER / DESTROY_OBJECT / BOMBARD_DELAY
      sim/src/tactical_battle_oi_abilities.cpp  # OI abilities: ability host side (owner: abilities agent)
      sim/src/tactical_battle_save.cpp       # N1 stage 2 (owner: n2-host): battle save / load
      sim/src/tactical_battle_clash.cpp      # land hero clashes (legacy docs/re/HERO_CLASH.md)
      sim/src/tactical_battle_retreat.cpp    # space retreat jump-out flight (TRU1_C_RE §2)
      sim/src/tactical_battle_land_engage.cpp  # land formation records, Auto_Engage, scan range (BKR1 Q2 / Q8)
      sim/src/tactical_battle_chase.cpp  # one chase-input builder (land formations and fighters)
      sim/src/tactical_battle_engagement.cpp  # the battle's WorldQueries and EngagementQueries (one answer per question)
      sim/src/tactical_battle_spawners.cpp   # indigenous spawners, debris (TRU1_C_RE §1 / §3)
      sim/src/tactical_battle_spin.cpp       # #357 spin-away death wrecks (docs/re/SPIN_AWAY_DEATH.md)
      sim/src/tactical_battle_turrets.cpp    # #1205 TURRET structures (no movement unit)
      sim/src/fleet_groups.cpp               # [port] fleet groups, phase 1 (docs/DECISIONS.md "Fleet groups")
      sim/src/battle_object_bridge.cpp       # the battle lifecycle hooks of every battle VM's ObjectBridge
      sim/src/battle_visuals.cpp
      sim/src/battle_read_view.cpp           # #810 the battle read view's live adapter (presentation reads)
      # Hangars / station upgrade / engine-loop requests (legacy docs/re/STATION_HANGARS_SOUND.md): engine/tactical/hangar.
      sim/src/tactical_battle_hangar.cpp
      sim/src/battle_hangar_glue.cpp         # #822 the hangar and production rules behind BattleHangarHost
      sim/src/battle_hangar_works.cpp        # #882 the hangar glue that writes battle state (BattleHangarWriteHost)
      sim/src/battle_script_hooks.cpp        # #815: one wiring of the battle script hooks (story, object-script, AI VMs)
      # A1 stage 2: opt-in tactical AI in battles (battle_ai.hpp; campaign_battles_ai.cpp below)
      sim/src/battle_ai.cpp
      sim/src/battle_ai_lane.cpp
      sim/src/battle_ai_save.cpp
      sim/src/battle_ai_perception.cpp
      sim/src/battle_ai_answers.cpp
      sim/src/battle_ai_orders.cpp
      sim/src/battle_ai_batch.cpp
      sim/src/tactical_battle_ai_orders.cpp  # #147: the AI order rules
    )
    target_link_libraries(alamo_sim_battle PUBLIC alamo_sim_base alamo_tactical_movement alamo_tactical_combat
                                                  alamo_tactical_abilities alamo_tactical_fog alamo_tactical_garrison
                                                  alamo_tactical_hangar alamo_tactical_services
                                                  alamo_ai_tactical alamo_ai_tactical_world)
    target_compile_definitions(alamo_sim_config INTERFACE ALAMO_SIM_HAVE_BATTLES=1)
    add_library(alamo_sim_campaign STATIC sim/src/campaign_battles.cpp sim/src/campaign_battles_ai.cpp sim/src/battle_handoff.cpp
      sim/src/campaign_missions.cpp     # #2330 linked battles and corruption missions
      sim/src/battle_sweep.cpp          # #1668 one step of alamo_headless --sweep
      sim/src/battle_script_sweep.cpp)  # #1858 one step of alamo_headless --sweep KIND --sweep-scripts
    target_link_libraries(alamo_sim_campaign PUBLIC alamo_sim_battle)
    if(ALAMO_DEV_TOOLS)
      target_sources(alamo_sim_campaign PRIVATE sim/src/unit_diagnostics.cpp)
    endif()
    list(APPEND _alamo_sim_libs alamo_sim_battle alamo_sim_campaign)
    target_link_libraries(alamo_sim INTERFACE alamo_sim_campaign)
  endif()
  # Private dependencies: every sim library gets the whole set the single alamo_sim had, so the split changes no include
  # path or definition a source sees. battle host: model data (bounds for the LAND_OBSTACLE stamps, hard-point bones)
  # from the ALO files when engine/assets is configured; without it (or without the model files) the catalog keeps its
  # data-only fallbacks.
  foreach(_lib IN LISTS _alamo_sim_libs)
    target_link_libraries(${_lib} PRIVATE alamo_lua_vm)
    if(TARGET alamo_sim_battle)
      target_link_libraries(${_lib} PRIVATE alamo_data)
      if(TARGET alamo_assets)
        target_link_libraries(${_lib} PRIVATE alamo_assets)
        target_compile_definitions(${_lib} PRIVATE ALAMO_SIM_HAVE_ASSETS=1)
      endif()
    endif()
  endforeach()

  # Consolidated simulation unit-test runner: all 6 base sim/headless tests plus (when alamo_sim_battle is built)
  # all 21 battle test suites in one executable, dispatched via --case <name> (alamo_test_runner).
  add_executable(alamo_sim_unit_tests
    sim/tests/test_sim.cpp
    sim/tests/test_story_rewards.cpp
    sim/tests/test_story_audience.cpp
    sim/tests/test_ship_names.cpp
    sim/tests/test_bench.cpp
    headless/test_skirmish_verdict.cpp
  )
  target_link_libraries(alamo_sim_unit_tests PRIVATE alamo_sim alamo_vfs alamo_test_runner)
  target_include_directories(alamo_sim_unit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/sim/src)  # #144 save_io.hpp, #151 story_session_records.hpp
  target_compile_definitions(alamo_sim_unit_tests PRIVATE "ALAMO_SIM_TESTDATA=\"${CMAKE_CURRENT_SOURCE_DIR}/sim/testdata\"")

  if(TARGET alamo_sim_battle)
    target_sources(alamo_sim_unit_tests PRIVATE
      sim/tests/test_battles.cpp
      sim/tests/test_battles_story.cpp
      sim/tests/test_battles_ai.cpp
      sim/tests/test_battles_ai_orders_and_hooks.cpp
      sim/tests/test_battles_ai_thief_and_hero_clash.cpp
      sim/tests/test_battles_ai_land_auto_engage.cpp
      sim/tests/test_battles_fighters.cpp
      sim/tests/test_fleet_groups.cpp
      sim/tests/test_hangar_glue.cpp
      sim/tests/test_battle_l1.cpp
      sim/tests/test_battle_tru1.cpp
      sim/tests/test_battle_components.cpp
      sim/tests/test_campaign_missions.cpp
      sim/tests/test_battle_trl2.cpp
      sim/tests/test_battle_r3g.cpp
      sim/tests/test_battle_r3h.cpp
      sim/tests/test_battle_unit_removal.cpp
      sim/tests/test_battle_unit_arrival.cpp
      sim/tests/test_battle_order_ends.cpp
      sim/tests/test_battle_world_queries.cpp
      sim/tests/test_battle_unit_facts.cpp
      sim/tests/test_battle_bkt1.cpp
      sim/tests/test_map1.cpp
      sim/tests/test_save_continue.cpp
    )
    # Battle tests (test_battles.cpp split by theme; shared fixture sim/tests/battle_test_fixture.hpp).
    foreach(_case alamo_sim_battle_tests alamo_sim_battle_story_tests alamo_sim_battle_ai_tests alamo_sim_battle_fighter_tests)
      alamo_add_test_case(alamo_sim_unit_tests ${_case})
      set_tests_properties(${_case} PROPERTIES TIMEOUT 900)
    endforeach()
    # Seed CTest's scheduling estimates on fresh runners so long battle suites start early.
    set_tests_properties(alamo_sim_battle_fighter_tests PROPERTIES COST 25)
    set_tests_properties(alamo_sim_battle_ai_tests PROPERTIES COST 12)
    set_tests_properties(alamo_sim_battle_tests PROPERTIES COST 11)
    # The SP5 services-graph check (serial / reverse / parallel / debug write check of one 1500-tick battle) runs as its own
    # entry per battle: about 13 s each, which kept alamo_sim_battle_tests over the landing tier's 30 s per-test limit.
    foreach(_b space land)
      alamo_add_test_case(alamo_sim_unit_tests alamo_sim_battle_service_modes_${_b}
          CASE alamo_sim_battle_tests ARGS --service-modes ${_b})
      # Seed CTest's scheduling estimate on fresh runners (about 41 s each on Windows CI).
      set_tests_properties(alamo_sim_battle_service_modes_${_b} PROPERTIES TIMEOUT 600 COST 41)
    endforeach()
    # s78n t06 review: the hero-clash land battle per worker count (alamo_add_worker_count_check; the --hero-clash
    # mode writes / compares its per-tick battle digests; each count has its own fixture folder).
    alamo_add_worker_count_check(alamo_sim_battle_ai_hero_clash REFERENCE
        COMMAND alamo_sim_unit_tests --case alamo_sim_battle_ai_tests --hero-clash
        TIMEOUT 600)
    # [port] fleet groups, phase 1 (docs/DECISIONS.md "Fleet groups"): commands, the group
    # logic and a locked group's block move in a space battle; the --fleet mode is the worker-count check of that battle.
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_fleet_groups_tests)
    set_tests_properties(alamo_sim_fleet_groups_tests PROPERTIES TIMEOUT 600)
    alamo_add_worker_count_check(alamo_sim_fleet_groups_battle REFERENCE
        COMMAND alamo_sim_unit_tests --case alamo_sim_fleet_groups_tests --fleet
        TIMEOUT 600)
    # #822: the hangar and production rules (BattleHangarGlue) against a fake BattleHangarHost: no battle, no campaign.
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_hangar_glue_tests)
    set_tests_properties(alamo_sim_hangar_glue_tests PROPERTIES TIMEOUT 300)
    # --- L1 systems (owner: tactical-systems agent): special weapons / TSW / hyperspace / engines in a campaign battle ---
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_l1_tests)
    set_tests_properties(alamo_sim_l1_tests PROPERTIES TIMEOUT 600)
    # indigenous spawners, space retreat jump-out flight, breakoff debris (TRU1_C_RE).
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_tru1_tests)
    set_tests_properties(alamo_sim_tru1_tests PROPERTIES TIMEOUT 600)
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_battle_component_tests)
    set_tests_properties(alamo_sim_battle_component_tests PROPERTIES TIMEOUT 60)
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_campaign_missions_tests)  # #2330
    set_tests_properties(alamo_sim_campaign_missions_tests PROPERTIES TIMEOUT 60)

    # trl2 / tru2 (lane trl2-a): land population shares, retreat cancel / end, space retreat heading.
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_trl2_tests)
    set_tests_properties(alamo_sim_trl2_tests PROPERTIES TIMEOUT 600)
    # landing Land / Takeoff clip timing, crush kind and clones, crouch under SPREAD_OUT.
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_r3g_tests)
    set_tests_properties(alamo_sim_r3g_tests PROPERTIES TIMEOUT 600)
    # the ability system's clips on the battle's animation world (Force_Sight rows per frame).
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_r3h_tests)
    set_tests_properties(alamo_sim_r3h_tests PROPERTIES TIMEOUT 600 COST 10)
    # #819: a unit leaving a battle - which systems each of the seven removal sites tells, in order (characterisation).
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_unit_removal_tests)
    set_tests_properties(alamo_sim_unit_removal_tests PROPERTIES TIMEOUT 600)
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_unit_arrival_tests)
    # #2308: every order against every activity it can end.
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_order_ends_tests)
    # #2328: which questions the tactical systems ask are the same question.
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_world_queries_tests)
    # #2315: the unit facts movement, combat and abilities copy from each other, after a tick and after a load.
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_unit_facts_tests)
    set_tests_properties(alamo_sim_unit_facts_tests PROPERTIES TIMEOUT 600)
    # bkt1 coverage - land attack staging, the pending-ability engage clause, the attack formation lead
    # with locked members, the land guard follow's R cap and hidden-object rule, third parties idle (synthetic data).
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_bkt1_tests)
    set_tests_properties(alamo_sim_bkt1_tests PROPERTIES TIMEOUT 600)
    # the battle's map load and start placement (synthetic, fast) and --every-map, every retail .ted map through the
    # TacticalBattle map load (real data, slow; skipped without ALAMO_FOC_DATA / ALAMO_EAW_DATA).
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_map1_tests)
    set_tests_properties(alamo_sim_map1_tests PROPERTIES TIMEOUT 600)
    alamo_add_test_case(alamo_sim_unit_tests alamo_sim_tests_every_map
        CASE alamo_sim_map1_tests ARGS --every-map)
    set_tests_properties(alamo_sim_tests_every_map PROPERTIES TIMEOUT 3600 PROCESSORS 8 COST 25 LABELS slow)
    # save and continue on every battle fixture (save / rebuild / load at every 64-tick checkpoint, checkpoint
    # CRCs and lookup answers against a run that never stopped; #943 each loaded session re-saved before a tick against
    # its file, chunk by chunk, alamo/core/save_compare.hpp), one entry per worker count; and the battle save ledger
    # lint (tools/lint/check_battle_ledger.py, ctest alamo_sim_battle_ledger_lint).
    add_custom_target(alamo_sim_save_continue DEPENDS alamo_sim_unit_tests)
    add_custom_target(alamo_sim_save_continue_tests DEPENDS alamo_sim_unit_tests)
    # Split across 2 fixture halves (~7.6s chain each; #2436) while keeping alamo_sim_save_continue_reference
    # comparing the concatenated 0-worker output against tests/goldens/behaviour/alamo_sim_save_continue.crc.
    foreach(_sc_shard RANGE 0 1)
      alamo_add_worker_count_check(alamo_sim_save_continue_${_sc_shard}
          COMMAND alamo_sim_unit_tests --case alamo_sim_save_continue_tests --shard ${_sc_shard}/2
          WORKERS 1 4
          TIMEOUT 900)
      set_tests_properties(alamo_sim_save_continue_${_sc_shard} PROPERTIES COST 22)
      set_tests_properties(alamo_sim_save_continue_${_sc_shard}_w1 PROPERTIES COST 8)
      set_tests_properties(alamo_sim_save_continue_${_sc_shard}_w4 PROPERTIES COST 20 PROCESSORS 2)
    endforeach()
    find_program(ALAMO_BEHAVIOUR_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
    find_program(ALAMO_BEHAVIOUR_PYTHON NAMES python python3)
    if(NOT ALAMO_BEHAVIOUR_PYTHON)
      message(FATAL_ERROR "alamo_sim_save_continue_reference: no python for the behaviour check")
    endif()
    # Independent per-half golden reference checks keep the two fixture chains decoupled so CTest sharding
    # places half 0 (fixtures 0..11) and half 1 (fixtures 12..16) on separate runners against the untouched golden.
    add_test(NAME alamo_sim_save_continue_0_reference
             COMMAND ${ALAMO_BEHAVIOUR_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/goldens/behaviour_check.py
                     compare --sections 0:12/17 alamo_sim_save_continue ${alamo_sim_save_continue_0_CRC})
    set_tests_properties(alamo_sim_save_continue_0_reference PROPERTIES
                         FIXTURES_REQUIRED alamo_sim_save_continue_0_w0
                         RESOURCE_LOCK alamo_sim_save_continue_regen
                         TIMEOUT 60 LABELS "behaviour;determinism")
    add_test(NAME alamo_sim_save_continue_1_reference
             COMMAND ${ALAMO_BEHAVIOUR_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/goldens/behaviour_check.py
                     compare --sections 12:17/17 alamo_sim_save_continue ${alamo_sim_save_continue_1_CRC})
    set_tests_properties(alamo_sim_save_continue_1_reference PROPERTIES
                         FIXTURES_REQUIRED alamo_sim_save_continue_1_w0
                         RESOURCE_LOCK alamo_sim_save_continue_regen
                         TIMEOUT 60 LABELS "behaviour;determinism")
    find_program(ALAMO_LINT_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
    find_program(ALAMO_LINT_PYTHON NAMES python python3)
    if(ALAMO_LINT_PYTHON)
      add_test(NAME alamo_sim_battle_ledger_lint
               COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_battle_ledger.py)
      add_test(NAME alamo_sim_battle_ledger_lint_selftest
               COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_battle_ledger.py --selftest)
      set_tests_properties(alamo_sim_battle_ledger_lint alamo_sim_battle_ledger_lint_selftest PROPERTIES TIMEOUT 60)
      # #147: the tactical AI issues no combat / movement order itself (tools/lint/check_ai_orders.py)
      add_test(NAME alamo_sim_ai_orders_lint COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_ai_orders.py)
      add_test(NAME alamo_sim_ai_orders_lint_selftest
               COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_ai_orders.py --selftest)
      set_tests_properties(alamo_sim_ai_orders_lint alamo_sim_ai_orders_lint_selftest PROPERTIES TIMEOUT 60)
      add_test(NAME alamo_sim_lane_hooks_lint COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_lane_hooks.py)
      add_test(NAME alamo_sim_lane_hooks_lint_selftest
               COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_lane_hooks.py --selftest)
      set_tests_properties(alamo_sim_lane_hooks_lint alamo_sim_lane_hooks_lint_selftest PROPERTIES TIMEOUT 60)
    endif()
    # --- end L1 systems ---
  endif()

  # Tests: pacing, mode stack (only the top mode ticks), per-tick step order, synthetic map with a
  # live-recorded command stream replayed at 0/1/4/N workers (no game data needed), and the real FoC space / land maps when
  # ALAMO_FOC_DATA is set (skipped otherwise). No stored golden and not compared across commits: --golden-out DIR
  # writes the results to a folder; ALAMO_SIM_TESTDATA is only the --regen default folder.
  alamo_add_test_case(alamo_sim_unit_tests alamo_sim_tests)
  set_tests_properties(alamo_sim_tests PROPERTIES TIMEOUT 600 COST 8)
  # STY1 lane B: story rewards (galactic / tutorial / Underworld / tactical) and the shipped-XML coverage table.
  alamo_add_test_case(alamo_sim_unit_tests alamo_sim_story_rewards_tests)
  set_tests_properties(alamo_sim_story_rewards_tests PROPERTIES TIMEOUT 600)
  if(TARGET alamo_sim_battle)
    add_test(NAME alamo_sim_retail_batch
             COMMAND alamo_sim_unit_tests --cases
                     alamo_sim_battle_tests,alamo_sim_l1_tests,alamo_sim_tests,alamo_sim_story_rewards_tests)
    set_tests_properties(alamo_sim_retail_batch PROPERTIES TIMEOUT 900 COST 20)
  else()
    add_test(NAME alamo_sim_retail_batch
             COMMAND alamo_sim_unit_tests --cases alamo_sim_tests,alamo_sim_story_rewards_tests)
    set_tests_properties(alamo_sim_retail_batch PROPERTIES TIMEOUT 600 COST 10)
  endif()
  # Which plots hear each story event type (no game data).
  alamo_add_test_case(alamo_sim_unit_tests alamo_sim_story_audience_tests)
  # ship names (sim/include/alamo/sim/ship_names.hpp), no game data.
  alamo_add_test_case(alamo_sim_unit_tests alamo_sim_ship_names_tests)
  # the benchmark scenario manifest, tick statistics, comparison rule and result JSON (no game data).
  alamo_add_test_case(alamo_sim_unit_tests alamo_sim_bench_tests)
  set_tests_properties(alamo_sim_bench_tests PROPERTIES TIMEOUT 120)
endif()

# #826: the session assembly (sim/include/alamo/sim/session_assembly.hpp): the data chain and the session (host, story,
# animation, battles glue, galactic AI) for alamo_game's GameSession and alamo_headless's runners, and #818's wiring
# (galactic_ai_wiring.hpp); its own library because alamo_sim does not link the galactic AI.
if(_alamo_sim AND TARGET alamo_sim_campaign)
  add_library(alamo_sim_session STATIC sim/src/battle_recipe.cpp sim/src/session_assembly.cpp sim/src/galactic_ai_wiring.cpp)
  target_link_libraries(alamo_sim_session PUBLIC alamo_sim alamo_ai_galactic alamo_data PRIVATE alamo_vfs)
endif()

# alamo_game_rules (game/rules), the skirmish rules alamo_headless's skirmish host and alamo_game share.
if(_alamo_sim)
  add_subdirectory(game/rules)
endif()

# Headless host: load game data through the VFS, build a campaign's galaxy, and run the
# deterministic tick with per-AI all-pairs recomputes on the job system. Also the Phase 2 smoke test.
# With alamo_sim: --map NAME --ticks N runs a tactical map through the G0 host.
add_subdirectory(game/open)  # open_game_data (alamo_game_open), linked by alamo_headless and alamo_game_core
add_subdirectory(crash)  # [port] crash minidumps (alamo_crash), linked by alamo_headless and alamo_game
add_subdirectory(cpu_check)  # alamo_use_cpu_check, for each shipped program
add_executable(alamo_headless headless/main.cpp headless/sweep_run.cpp headless/sweep_strategy.cpp headless/sweep_story.cpp
                              headless/sweep_progress.cpp)  # sweep_run: #1668 --sweep
alamo_use_cpu_check(alamo_headless)
target_link_libraries(alamo_headless PRIVATE alamo_core alamo_vfs alamo_data alamo_jobs alamo_galactic alamo_commands
                                             alamo_ai alamo_objects)
target_link_libraries(alamo_headless PRIVATE alamo_crash)
# #2633: the log of a headless run that crashes.
add_test(NAME alamo_crash_headless_log COMMAND alamo_crash_tests --headless-log $<TARGET_FILE:alamo_headless>)
set_tests_properties(alamo_crash_headless_log PROPERTIES TIMEOUT 120 LABELS no_asan)
if(ALAMO_RELEASE_PDB)  # the package preset: a crash dump of the shipped configuration names its function through the PDB
  add_test(NAME alamo_crash_symbols COMMAND alamo_crash_tests --symbols $<TARGET_FILE:alamo_headless>)
  set_tests_properties(alamo_crash_symbols PROPERTIES TIMEOUT 120 LABELS no_asan)
endif()
target_link_libraries(alamo_headless PRIVATE alamo_game_open)  # ref4 t05
if(_alamo_sim)
  target_sources(alamo_headless PRIVATE headless/map_run.cpp headless/battle_run.cpp)
  target_link_libraries(alamo_headless PRIVATE alamo_sim)
  if(TARGET alamo_sim_session)  # #826: the session assembly (ai_run, battle_run, save_run, skirmish_run)
    target_link_libraries(alamo_headless PRIVATE alamo_sim_session)
  endif()
  target_compile_definitions(alamo_headless PRIVATE ALAMO_HEADLESS_HAVE_SIM=1)
  # --- A2: --economy --galactic-ai (AI-vs-AI galactic campaign, headless/ai_run.cpp) ---
  target_sources(alamo_headless PRIVATE headless/ai_run.cpp headless/port_trace.cpp)
  if(TARGET alamo_audio)  # --story runs end the human's story speech at the line's length (headless/story_speech.hpp)
    target_sources(alamo_headless PRIVATE headless/story_speech.cpp)
    target_link_libraries(alamo_headless PRIVATE alamo_audio)
    target_compile_definitions(alamo_headless PRIVATE ALAMO_HEADLESS_HAVE_SPEECH=1)
  endif()
  target_link_libraries(alamo_headless PRIVATE alamo_ai_galactic)
  # FoC Heart of the Maw, 10 min of galactic time, every faction an AI; skipped (exit 0) without
  # ALAMO_FOC_DATA. Its AI log and CRC are not compared across commits (game data; no stored reference).
  add_test(NAME alamo_headless_galactic_ai
           COMMAND alamo_headless --economy --galactic-ai --ticks 18000 --workers 4 --quiet)
  set_tests_properties(alamo_headless_galactic_ai PROPERTIES TIMEOUT 1200 COST 30)
  alamo_label_slow(alamo_headless_galactic_ai)
  # A2 galactic: the same campaign with the Rebel player a scripted human (fixed recorded command stream
  # headless/testdata/galactic_human_hotm.txt), so the Human-rooted conquest desires run; CRC compared across worker
  # counts (OPT3 t07 worker-count check, one entry per count) and every count's AI log against the 0-worker entry's
  # (no stored AI log; the scenario galactic_ai_hotm_human diffs it against the parent commit).
  alamo_add_worker_count_check(alamo_headless_galactic_ai_human
      COMMAND alamo_headless --economy --galactic-ai --ticks 36000 --quiet --human Rebel
              --human-script ${CMAKE_CURRENT_SOURCE_DIR}/headless/testdata/galactic_human_hotm.txt
      SETUP_ARGS --ai-log ${CMAKE_CURRENT_BINARY_DIR}/alamo_headless_galactic_ai_human_w0_ai.txt
      CHECK_ARGS --ai-golden ${CMAKE_CURRENT_BINARY_DIR}/alamo_headless_galactic_ai_human_w0_ai.txt
      TIMEOUT 1800 SLOW)
  # #141: --human takes a faction whose campaign type is ScriptableHuman, not an AIPlayerType (the Underworld story
  # campaign's player 6), as the scripted human instead of refusing it as unknown. 300 story ticks; passes on the
  # header's "human 6" and the run's OK (a pass regex replaces the exit-code check).
  add_test(NAME alamo_headless_galactic_ai_scriptable_human
           COMMAND alamo_headless --economy --galactic-ai --story --campaign Full_Story_Campaign_Underworld
                   --human Underworld --ticks 300 --quiet)
  set_tests_properties(alamo_headless_galactic_ai_scriptable_human PROPERTIES TIMEOUT 600
                       PASS_REGULAR_EXPRESSION "AI players, human 6 \\(.*galactic-ai run: OK")
  # --trace-out (headless/port_trace.hpp), the Q2TRACE 1 state trace read by tools/probe_mod/q2_traces/q2trace.py.
  # 300 HotM ticks across worker counts (the trace changes nothing), then q2trace.py validate (headless/check_port_trace.cmake).
  find_program(ALAMO_PYTHON NAMES python PATHS ${CMAKE_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
  find_program(ALAMO_PYTHON NAMES python python3)
  if(NOT ALAMO_PYTHON)
    set(ALAMO_PYTHON "")
  endif()
  add_test(NAME alamo_headless_galactic_trace
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless>
                   -DTRACE=${CMAKE_CURRENT_BINARY_DIR}/q2f_port_trace/hotm_300.q2t -DPY=${ALAMO_PYTHON}
                   -DQ2TRACE=${CMAKE_SOURCE_DIR}/tools/probe_mod/q2_traces/q2trace.py
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_port_trace.cmake)
  set_tests_properties(alamo_headless_galactic_trace PROPERTIES TIMEOUT 600)
  # --story-esc-at, the UM01 Esc run of retail (20261108-234224) replayed: the Kessel mission's
  # Story_Handle_Esc runs IntroCineCleanup within one story service of the Esc (headless/check_story_esc.cmake). 200 ticks.
  add_test(NAME alamo_headless_story_esc
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless>
                   -DTRACE=${CMAKE_CURRENT_BINARY_DIR}/tst2_story_esc/kessel_esc.q2t -DPY=${ALAMO_PYTHON}
                   -DREADER=${CMAKE_SOURCE_DIR}/tools/parity/story_battle.py
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_story_esc.cmake)
  set_tests_properties(alamo_headless_story_esc PROPERTIES TIMEOUT 600)
  # --eval-equations, the five Underworld infrastructure equations on HotM seed 0 (human Empire) equal
  # retail's frame-0 row of legacy docs/re/A2M_R3_RE_A.md §7.2 (headless/check_uw_infra.cmake). One tick.
  add_test(NAME alamo_headless_eval_uw_infra
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_uw_infra.cmake)
  set_tests_properties(alamo_headless_eval_uw_infra PROPERTIES TIMEOUT 300)
  # --- end A2 ---
  # --- A1 stage 2 (owner: A1 agent): --skirmish-ai synthetic|foc (headless/skirmish_run.cpp). Across commits: the
  # synthetic battles' behaviour check (alamo_headless_skirmish_ai_synthetic_ai_lane REFERENCE); foc has no stored
  # reference. ---
  target_sources(alamo_headless PRIVATE headless/skirmish_run.cpp headless/tactical_trace.cpp)
  alamo_add_test_case(alamo_sim_unit_tests alamo_headless_skirmish_verdict_tests)
  # #1668 --sweep (headless/sweep_run.hpp): the synthetic sweep at 0 / 4 workers, its planted type whose weapon never
  # fires, a crash attributed to the group being fielded, (#1858) the scripted-object sweep's planted script errors and
  # (#1869) the synthetic story sweep (headless/check_sweep.cmake); then a FoC space and land sweep of a few types and a
  # story sweep of the first campaign's first events, skipped (exit 0) without ALAMO_FOC_DATA.
  add_test(NAME alamo_headless_sweep
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -DOUT=${CMAKE_CURRENT_BINARY_DIR}/sweep
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_sweep.cmake)
  add_test(NAME alamo_headless_sweep_foc_space COMMAND alamo_headless --sweep space --sweep-limit 8 --workers 4 --quiet)
  add_test(NAME alamo_headless_sweep_foc_land COMMAND alamo_headless --sweep land --sweep-limit 8 --workers 4 --quiet)
  add_test(NAME alamo_headless_sweep_foc_story COMMAND alamo_headless --sweep story --sweep-limit 40 --workers 4 --quiet)
  set_tests_properties(alamo_headless_sweep alamo_headless_sweep_foc_space alamo_headless_sweep_foc_land alamo_headless_sweep_foc_story
                       PROPERTIES TIMEOUT 600)
  target_link_libraries(alamo_headless PRIVATE alamo_game_rules)  # AI types, default forces, map planet type
  add_test(NAME alamo_headless_skirmish_ai_synthetic
           COMMAND alamo_headless --skirmish-ai synthetic --check-workers --quiet)
  # FoC _MP_SPACE_KUAT, Empire vs Rebel; skipped (exit 0) without ALAMO_FOC_DATA.
  add_test(NAME alamo_headless_skirmish_ai_foc
           COMMAND alamo_headless --skirmish-ai foc --workers 4 --quiet)
  set_tests_properties(alamo_headless_skirmish_ai_synthetic PROPERTIES TIMEOUT 1200 COST 8)
  set_tests_properties(alamo_headless_skirmish_ai_foc PROPERTIES TIMEOUT 1200 COST 25)
  # --ai-amortize (default on in live alamo_game play): the AI still plans, orders and fights. Its clock stagger once
  # stepped planning and execution off the every-tick goal clock on every tick, so the AI never acted.
  add_test(NAME alamo_headless_skirmish_ai_synthetic_amortize
           COMMAND alamo_headless --skirmish-ai synthetic --ai-amortize --expect-combat --quiet)
  set_tests_properties(alamo_headless_skirmish_ai_synthetic_amortize PROPERTIES TIMEOUT 600)
  # #636: the synthetic battles with the AI lane on: think() on the job system's AI priority at 1 / 4 / 16 / max workers,
  # inline at 0, per-tick CRCs compared. Synthetic, so the ASan nightly runs the threaded lane.
  alamo_add_worker_count_check(alamo_headless_skirmish_ai_synthetic_ai_lane REFERENCE
      COMMAND alamo_headless --skirmish-ai synthetic --quiet --ai-lane
      TIMEOUT 600)
  # #1666 --audit-out: the same runs with the run coverage document at 0 and 4 workers match the 0-worker CRC log above
  # and give the same document, which holds a known script line, binding, type, weapon and projectile
  # (headless/check_audit_out.cmake).
  add_test(NAME alamo_headless_audit_out
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -DGOLDEN=${alamo_headless_skirmish_ai_synthetic_ai_lane_CRC}
                   -DOUT=${CMAKE_CURRENT_BINARY_DIR}/audit_out -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_audit_out.cmake)
  set_tests_properties(alamo_headless_audit_out PROPERTIES TIMEOUT 600
                       FIXTURES_REQUIRED alamo_headless_skirmish_ai_synthetic_ai_lane_w0)
  # skai: the skirmish host on _MP_SPACE_GEONOSIS with an idle human Empire (the retail Geonosis trace's setup): stations
  # from the team markers, both slots' default squadrons, MP_Default_Credits, the per-frame station income; skipped without ALAMO_FOC_DATA.
  add_test(NAME alamo_headless_skirmish_ai_geonosis
           COMMAND alamo_headless --skirmish-ai skirmish --map _MP_SPACE_GEONOSIS --human Empire --seed 1103945700 --ticks 900 --workers 4 --quiet)
  set_tests_properties(alamo_headless_skirmish_ai_geonosis PROPERTIES TIMEOUT 1200)
  alamo_label_slow(alamo_headless_skirmish_ai_geonosis)
  # the limits conformance mods factions_80 (80 factions / players, the stock ones at 72..79) and levels_10
  # (GameConstants maxima 10) at G2 (engine/apps/game/testdata/conformance/limits/README.md), and ref4 t03's huge_delay
  # (GameConstants delays of 99999999999 s, far outside int32 frames; converted with x86 range behaviour): space and land skirmish
  # 3000 ticks, galactic 9000 ticks, one ctest entry per worker count (0 writes the CRC log, 4 compares). The mods are
  # written at configure time (levels_10's GameConstants comes from extracted/foc_data_text.zip); the runs skip without
  # ALAMO_FOC_DATA. By hand: tools/conformance/limit_mods.py run --exe <alamo_headless>.
  set(_lim_out ${CMAKE_CURRENT_BINARY_DIR}/conformance_limits)
  if(ALAMO_LINT_PYTHON AND EXISTS ${PROJECT_SOURCE_DIR}/extracted/foc_data_text.zip)
    execute_process(COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/conformance/limit_mods.py build --out ${_lim_out}
                    RESULT_VARIABLE _lim_rc OUTPUT_QUIET)
    if(_lim_rc EQUAL 0)
      set(_lim_runs
          "space|--skirmish-ai^skirmish^--map^_MP_SPACE_GEONOSIS^--ai^Empire,Rebel^--fail-on-lua-errors^--ticks^3000"
          "land|--skirmish-ai^skirmish^--map^_MP_LAND_UTAPAU^--ai^Empire,Rebel^--fail-on-lua-errors^--ticks^3000"
          "galactic|--economy^--galactic-ai^--story^--scoring^--object-scripts^--ticks^9000")
      foreach(_lim_mod factions_80 levels_10 huge_delay)
        set(_lim_dir ${_lim_out}/Mods/Factions80)
        set(_lim_mod_runs ${_lim_runs})
        if(_lim_mod STREQUAL "levels_10")
          set(_lim_dir ${_lim_out}/Mods/Levels10)
        elseif(_lim_mod STREQUAL "huge_delay")  # delays of 99999999999 s (alamo/core/frames.hpp range rule)
          set(_lim_dir ${_lim_out}/Mods/HugeDelay)
          # Control points: the domination countdown arms near frame 3900 on Utapau and starts at INT32_MIN here.
          list(APPEND _lim_mod_runs
               "land_cp|--skirmish-ai^skirmish^--map^_MP_LAND_UTAPAU^--ai^Empire,Rebel^--control-points^--fail-on-lua-errors^--ticks^6000")
        endif()
        foreach(_lim_run IN LISTS _lim_mod_runs)
          string(REPLACE "|" ";" _lim_kv "${_lim_run}")
          list(GET _lim_kv 0 _lim_kind)
          list(GET _lim_kv 1 _lim_args)
          string(REPLACE "^" ";" _lim_parts "${_lim_args}")
          alamo_add_worker_count_check(alamo_headless_limits_${_lim_mod}_${_lim_kind}
              COMMAND alamo_headless MODPATH=${_lim_dir} ${_lim_parts} --quiet
              WORKERS 4 TIMEOUT 1800 SLOW)
        endforeach()
      endforeach()
    else()
      message(WARNING "tools/conformance/limit_mods.py build failed (${_lim_rc}): the limits conformance runs are not registered")
    endif()
  else()
    # Without the zip (or python) the limits runs do not exist; this entry keeps them visible as a retail skip whose
    # reason names the zip (the gate checks it first; tests/test_suites.txt). With the zip added after configure it
    # fails, asking for a reconfigure.
    add_test(NAME alamo_headless_limits_conformance
             COMMAND ${CMAKE_COMMAND} "-DMSG=extracted/foc_data_text.zip exists but was not there at configure time: run dev.cmd configure"
                     -P ${PROJECT_SOURCE_DIR}/cmake/fail.cmake
             WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
  endif()
  # --trace-out on the skirmish host (headless/tactical_trace.hpp), the tactical Q2TRACE 1 trace the Q4 parity harness
  # reads for combat.damage_taken / combat.first_shot_frame. The synthetic battle with --check-workers against its golden (the
  # trace changes no CRC), then q2trace.py validate and the first-shot / damage records (headless/check_tactical_trace.cmake).
  find_program(ALAMO_PYTHON NAMES python PATHS ${CMAKE_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
  find_program(ALAMO_PYTHON NAMES python python3)
  if(NOT ALAMO_PYTHON)
    set(ALAMO_PYTHON "")
  endif()
  add_test(NAME alamo_headless_skirmish_trace
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless>
                   -DTRACE=${CMAKE_CURRENT_BINARY_DIR}/q4hf_tactical_trace/synthetic.q2t -DPY=${ALAMO_PYTHON}
                   -DQ2TRACE=${CMAKE_SOURCE_DIR}/tools/probe_mod/q2_traces/q2trace.py
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_tactical_trace.cmake)
  set_tests_properties(alamo_headless_skirmish_trace PROPERTIES TIMEOUT 1200)
  add_test(NAME alamo_headless_skirmish_outcome_crc
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless>
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_outcome_crc.cmake)
  set_tests_properties(alamo_headless_skirmish_outcome_crc PROPERTIES TIMEOUT 120 COST 6)
  # the running-plan re-test (TacticalAiConfig::plan_retest, on by default since skai t18) ends a running plan in the synthetic skirmish
  # (headless/check_plan_retest.cmake).
  add_test(NAME alamo_headless_skirmish_plan_retest
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless>
                   -DLOG=${CMAKE_CURRENT_BINARY_DIR}/skai_t15_plan_retest/ai.log
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_plan_retest.cmake)
  set_tests_properties(alamo_headless_skirmish_plan_retest PROPERTIES TIMEOUT 1200)
  # the skirmish host's slots from the data (--ai FACTION[,FACTION]): Underworld (AI_Player_Underworld, its Space_ /
  # Land_Skirmish_AI_Default_Forces) in slot 0 of a space skirmish, and as the AI beside an idle human Empire on land; no Lua errors.
  # Skipped (exit 0) without ALAMO_FOC_DATA.
  add_test(NAME alamo_headless_skirmish_ai_slots_space
           COMMAND alamo_headless --skirmish-ai skirmish --map _MP_SPACE_GEONOSIS --ai Underworld,Rebel --ticks 900 --workers 4 --quiet
                   --fail-on-lua-errors)
  add_test(NAME alamo_headless_skirmish_ai_slots_land
           COMMAND alamo_headless --skirmish-ai foc-land --human Empire --ai Underworld --ticks 900 --workers 4 --quiet --fail-on-lua-errors)
  set_tests_properties(alamo_headless_skirmish_ai_slots_space alamo_headless_skirmish_ai_slots_land PROPERTIES TIMEOUT 600)
  # skai: foc-land is the skirmish host (the battle started on the map, the land default forces, income, skirmish victory, land
  # production) since 2026-11-02; before that a galactic invasion with campaign companies (t50).
  # t50: FoC land SKIRMISH (_MP_LAND_UTAPAU: the explicit Empire / Rebel pads, Player_N_Spawn_Point_Marker, MP_Default_Credits, the
  # pre-built Command Center + Barracks, the skirmish pad lists / prices / pop-cap curve, the shipped skirmish equations), 2 min of battle;
  # skipped (exit 0) without ALAMO_FOC_DATA.
  add_test(NAME alamo_headless_skirmish_ai_foc_land
           COMMAND alamo_headless --skirmish-ai foc-land --ticks 3600 --workers 4 --quiet)
  # The old land invasion (Utapau, _Land_Planet_Utapau_01, a campaign map) under the campaign rules.
  add_test(NAME alamo_headless_skirmish_ai_foc_land_campaign
           COMMAND alamo_headless --skirmish-ai foc-land-campaign --ticks 3600 --workers 4 --quiet)
  set_tests_properties(alamo_headless_skirmish_ai_foc_land alamo_headless_skirmish_ai_foc_land_campaign PROPERTIES TIMEOUT 1200 COST 35)
  # S10 land outcome, t50: the land skirmish played on (0/1/4/16/N workers identical); skipped (exit 0) without ALAMO_FOC_DATA. What it asserts
  # is structure, not a seed's luck (--expect-skirmish-base): both sides start with their pre-built base (the 10 base
  # structures of each slot), the shipped skirmish AI issues orders, shots are fired, 0 Lua errors. The long runs are the outcome sweeps below.
  # the worker-count check (alamo_add_worker_count_check, docs/SIMULATION.md "Worker-count check"): the 0-worker entry writes
  # the CRC log and checks the base (--expect-skirmish-base), _w1 / _w4 / _w16 / _w<N> compare against it.
  alamo_add_worker_count_check(alamo_headless_skirmish_ai_foc_land_outcome
      COMMAND alamo_headless --skirmish-ai foc-land --ticks 7000 --quiet
      SETUP_ARGS --expect-skirmish-base
      TIMEOUT 1800 SLOW)
  # the tick profiler is wall-clock and write-only; a run with --profile must give the same CRCs as the 0-worker run.
  add_test(NAME alamo_headless_skirmish_ai_foc_land_outcome_profiled
           COMMAND alamo_headless --skirmish-ai foc-land --ticks 7000 --workers 4 --quiet --profile
                   --profile-out ${CMAKE_CURRENT_BINARY_DIR}/land_outcome_profile.txt
                   --golden ${alamo_headless_skirmish_ai_foc_land_outcome_CRC})
  set_tests_properties(alamo_headless_skirmish_ai_foc_land_outcome_profiled PROPERTIES TIMEOUT 1800
                       FIXTURES_REQUIRED alamo_headless_skirmish_ai_foc_land_outcome_w0)
  # ref4 t04 (2026-11-19): the AI-vs-AI outcome runs are one slow ctest per scenario over seeds 1..N, judged by the share
  # of seeds (tools/parity/parity_harness.py outcome; scenarios, thresholds and their reasons in tools/parity/outcomes.json):
  # the share of seeds that end, their end frames, no Lua error outside retail's documented ones and alamo_headless's own
  # checks (the station defender, the campaign land goals). A random-driven outcome is parity tier 2 (docs/SIMULATION.md
  # "Parity tiers", "Outcome tests over seeds"), so one seed's battle moving is not a failure and no seed is pinned here;
  # determinism is the job of the CRC golden runs above (one fixed seed each). Skips (77) without ALAMO_FOC_DATA.
  # foc_land_empire_underworld also checks, with --report-fielded, that Empire walkers and Destroyer droids
  # are fielded and walk in enough seeds (the pinned seed2 / seed4 tests of bkm2 checked only the end).
  if(ALAMO_PYTHON)
    # The two longest land sweeps (10 + 6 = 16 seeds) can run all their seeds together on a 16-thread host.
    # Keep shorter sweeps at 4 so CTest can pack them alongside.
    set(_retail_jobs "$ENV{ALAMO_RETAIL_JOBS}")
    if(_retail_jobs STREQUAL "")
      set(_retail_jobs 4)
    elseif(NOT _retail_jobs MATCHES "^[1-9][0-9]*$")
      message(FATAL_ERROR "ALAMO_RETAIL_JOBS must be a positive integer")
    endif()
    set(_scenarios "${CMAKE_SOURCE_DIR}/tools/parity/outcomes.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_scenarios}")
    file(READ "${_scenarios}" _outcomes)
    foreach(_oc foc_space foc_station foc_land_campaign foc_land_full foc_land_empire_underworld)
      string(JSON _jobs GET "${_outcomes}" ${_oc} seeds)
      if(NOT _oc STREQUAL "foc_land_empire_underworld" AND NOT _oc STREQUAL "foc_land_full" AND _jobs GREATER 4)
        set(_jobs 4)
      endif()
      if(_jobs GREATER _retail_jobs)
        set(_jobs ${_retail_jobs})
      endif()
      add_test(NAME alamo_headless_outcome_${_oc}
               COMMAND ${ALAMO_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/parity/parity_harness.py outcome --scenario ${_oc}
                       --port-exe $<TARGET_FILE:alamo_headless> --jobs ${_jobs} --out ${CMAKE_CURRENT_BINARY_DIR}/outcome)
      set_tests_properties(alamo_headless_outcome_${_oc} PROPERTIES TIMEOUT 2400 SKIP_RETURN_CODE 77 PROCESSORS ${_jobs})
      alamo_label_slow(alamo_headless_outcome_${_oc})
    endforeach()
    set_tests_properties(alamo_headless_outcome_foc_land_empire_underworld PROPERTIES COST 540)
    set_tests_properties(alamo_headless_outcome_foc_land_full PROPERTIES COST 160)
    set_tests_properties(alamo_headless_outcome_foc_land_campaign PROPERTIES COST 65)
    set_tests_properties(alamo_headless_outcome_foc_space PROPERTIES COST 50)
    set_tests_properties(alamo_headless_outcome_foc_station PROPERTIES COST 45)
  endif()
  # --- end A1 ---
  # --- N1 save / load (owner: n1-host): --save-session / --load / --save-check (headless/save_run.cpp) ---
  # The N1 done-check: save at T, continue to T+K; loading the save in this process, in a fresh process and with
  # replay-from-save must give the original's per-tick CRCs. Every chunk must load.
  target_sources(alamo_headless PRIVATE headless/save_run.cpp)
  if(ALAMO_DEV_TOOLS)
    target_sources(alamo_headless PRIVATE headless/replay_diagnostics.cpp)
    add_test(NAME alamo_headless_divergence
             COMMAND ${CMAKE_COMMAND} -DHOST=$<TARGET_FILE:alamo_headless> -DOUT=${CMAKE_CURRENT_BINARY_DIR}/divergence
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_divergence.cmake)
    if(TARGET alamo_sim_battle)
      add_test(NAME alamo_headless_visual_log
               COMMAND ${CMAKE_COMMAND} -DHOST=$<TARGET_FILE:alamo_headless> -DOUT=${CMAKE_CURRENT_BINARY_DIR}/visual_log
                       -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_visual_log.cmake)
      set_tests_properties(alamo_headless_visual_log PROPERTIES COST 8)
      # #2210, #2211: a replay stopped and stepped in Lua scripts has the CRC log of one that is not (headless/check_lua_debug.py).
      # The retail one stops in scripts of a FoC space battle.
      find_program(ALAMO_LINT_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
      find_program(ALAMO_LINT_PYTHON NAMES python python3)
      if(ALAMO_LINT_PYTHON)
        set(_lua_debug ${ALAMO_LINT_PYTHON} -I ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_lua_debug.py
                       --host $<TARGET_FILE:alamo_headless> --out ${CMAKE_CURRENT_BINARY_DIR}/lua_debug)
        add_test(NAME alamo_headless_lua_debug COMMAND ${_lua_debug})
        add_test(NAME alamo_headless_lua_debug_foc COMMAND ${_lua_debug} --session foc)
        set_tests_properties(alamo_headless_lua_debug alamo_headless_lua_debug_foc PROPERTIES TIMEOUT 600)
      endif()
    endif()
  endif()
  add_test(NAME alamo_headless_save_synthetic
           COMMAND alamo_headless --save-session synthetic --save-check
                   --save-at 450 ${CMAKE_CURRENT_BINARY_DIR}/n1_save_synthetic.alsv --ticks 750 --workers 4)
  # The same session without the story (no Lua).
  add_test(NAME alamo_headless_save_synthetic_nostory
           COMMAND alamo_headless --save-session synthetic-nostory --save-check
                   --save-at 450 ${CMAKE_CURRENT_BINARY_DIR}/n1_save_synthetic_nostory.alsv --ticks 750 --workers 4)
  set_tests_properties(alamo_headless_save_synthetic_nostory PROPERTIES TIMEOUT 300)
  # FoC Heart of the Maw, every faction a galactic AI (as alamo_headless_galactic_ai), save after 1 min of galactic time,
  # 2 min compared; skipped (exit 0) without ALAMO_FOC_DATA.
  add_test(NAME alamo_headless_save_hotm
           COMMAND alamo_headless --save-session hotm --save-check-fast
                   --save-at 1800 ${CMAKE_CURRENT_BINARY_DIR}/n1_save_hotm.alsv --ticks 3600 --workers 4 --quiet)
  set_tests_properties(alamo_headless_save_synthetic PROPERTIES TIMEOUT 300)
  set_tests_properties(alamo_headless_save_hotm PROPERTIES TIMEOUT 1200)
  # saved mid-schedule - at the first tick >= T with a galactic AI path recompute in flight (kicked, applied 15
  # frames later) and the AI players on their staggered planning phases; the loaded runs must match the uninterrupted CRCs.
  add_test(NAME alamo_headless_save_hotm_scheduled
           COMMAND alamo_headless --save-session hotm --save-when scheduled --save-check-fast
                   --save-at 1800 ${CMAKE_CURRENT_BINARY_DIR}/n1_save_hotm_scheduled.alsv --ticks 1800 --workers 4 --quiet)
  set_tests_properties(alamo_headless_save_hotm_scheduled PROPERTIES TIMEOUT 1200)
  # N1 stage 2 (owner: n2-host): saves during a tactical battle (headless/save_run.hpp "Stage 2 options"). Each saves at
  # the first tick >= T matching --save-when and runs the save check (flagships run full 5-way A+B+C+D+E; secondary variants
  # run fast A+B chunk/resave/delayed-save/RNG/CRC checks, #2447). All need ALAMO_FOC_DATA (skipped, exit 0, without it).
  # hotm with the sim-owned animation ("anim" chunk), conflicts auto-resolved.
  add_test(NAME alamo_headless_save_hotm_anim
           COMMAND alamo_headless --save-session hotm --battles auto+anim --save-check-fast
                   --save-at 1800 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_hotm_anim.alsv --ticks 3600 --workers 4 --quiet)
  set_tests_properties(alamo_headless_save_hotm_anim PROPERTIES TIMEOUT 1200)
  # Save on entry to the space battle, before the first tactical tick consumes synced RNG.
  add_test(NAME alamo_headless_save_skirmish_foc_entry
           COMMAND alamo_headless --save-session skirmish --campaign foc --seed 7 --save-when battle --save-check-fast
                   --save-at 1 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_skirmish_foc_entry.alsv --ticks 60 --workers 4 --quiet)
  set_tests_properties(alamo_headless_save_skirmish_foc_entry PROPERTIES TIMEOUT 300)
  # The --skirmish-ai FoC battles (both sides a tactical AI), saved while the battle runs; 1.5 min of AI battle after the load.
  add_test(NAME alamo_headless_save_skirmish_foc
           COMMAND alamo_headless --save-session skirmish --campaign foc --save-when battle --save-check
                   --save-at 600 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_skirmish_foc.alsv --ticks 2400 --workers 4 --quiet)
  add_test(NAME alamo_headless_save_skirmish_foc_land
           COMMAND alamo_headless --save-session skirmish --campaign foc-land --save-when battle --save-check
                   --save-at 900 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_skirmish_foc_land.alsv --ticks 2700 --workers 4 --quiet)
  # A campaign with the story on, every conflict fought (tactical AI on all sides): saved during a running battle,
  # and a galactic save taken before the battles start (they start after the load).
  # A2k integration (2026-11-06): the battle save moved from hotm to Rim Worlds. Since a2k t08 (lane G, retail-like
  # arrival: a fleet no longer merges without a requested slot) the all-AI hotm session fights no tactical battle in
  # 54000 ticks for seeds 2-7 (its only one was the saboteur-merged fleet's Kashyyyk attack at 376), nor do HotM
  # Rebel / Empire, Gateways, Equal Footing or Clusters; Sandbox_Rim_Worlds_Underworld (seed 7) has one running at 757.
  # a2l (2026-11-08): t03 Q5 (a goal without a target has no stage, Produce_Force() has no destination) removed the
  # Build_Space_Forces stage move that made the Rim Worlds battle; no Underworld sandbox fights one in 20000 ticks now.
  # Both tests moved to Sandbox_Origin_Empire (seed 7): the battle save lands at 1580, the before-battle save at 600
  # runs that battle after the load.
  add_test(NAME alamo_headless_save_galactic_battle
           COMMAND alamo_headless --save-session galactic --campaign Sandbox_Origin_Empire --battles fight-all --story
                   --save-when battle --save-check --save-at 600 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_galactic_battle.alsv
                   --ticks 900 --workers 4 --quiet)
  # a2k t13 (2026-11-07): the before-battle save moved from hotm (no battle after its load any more) to the same Rim Worlds
  # session: saved at galactic frame 600, the battle starts at 757 after the load (the galactic frame stops there while
  # it runs), and the in-process load stays identical through it to tick 2400.
  add_test(NAME alamo_headless_save_galactic_before_battle
           COMMAND alamo_headless --save-session galactic --campaign Sandbox_Origin_Empire --battles fight-all --story
                   --save-when galactic --save-check-fast --save-at 600 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_galactic_before_battle.alsv
                   --ticks 1800 --workers 4 --quiet)
  # the land skirmish saved with a land path recompute in flight (tactical AI, 15-frame latency).
  add_test(NAME alamo_headless_save_skirmish_foc_land_scheduled
           COMMAND alamo_headless --save-session skirmish --campaign foc-land --save-when scheduled --save-check-fast
                   --save-at 900 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_skirmish_foc_land_scheduled.alsv --ticks 1200 --workers 4 --quiet)
  set_tests_properties(alamo_headless_save_skirmish_foc alamo_headless_save_skirmish_foc_land alamo_headless_save_galactic_battle
                       alamo_headless_save_galactic_before_battle alamo_headless_save_skirmish_foc_land_scheduled
                       PROPERTIES TIMEOUT 1800)
  # sp3 (docs/SIMULATION.md "AI lane cycle"): the same battles with the AI lane on (--ai-lane: the AI's own stream, unit orders
  # queued for N + 2): the save / load round trip (queued orders and the AI stream in the save) and the worker-count check.
  add_test(NAME alamo_headless_save_skirmish_foc_ai_lane
           COMMAND alamo_headless --save-session skirmish --campaign foc --save-when battle --save-check-fast --ai-lane
                   --save-at 600 ${CMAKE_CURRENT_BINARY_DIR}/sp3_save_skirmish_foc_ai_lane.alsv --ticks 2400 --workers 4 --quiet)
  add_test(NAME alamo_headless_save_skirmish_foc_land_ai_lane
           COMMAND alamo_headless --save-session skirmish --campaign foc-land --save-when battle --save-check-fast --ai-lane
                   --save-at 900 ${CMAKE_CURRENT_BINARY_DIR}/sp3_save_skirmish_foc_land_ai_lane.alsv --ticks 2700 --workers 4 --quiet)
  set_tests_properties(alamo_headless_save_skirmish_foc_ai_lane alamo_headless_save_skirmish_foc_land_ai_lane PROPERTIES TIMEOUT 1800)
  alamo_add_worker_count_check(alamo_headless_skirmish_ai_foc_land_ai_lane
      COMMAND alamo_headless --skirmish-ai foc-land --ticks 3000 --quiet --ai-lane
      WORKERS 4 16 TIMEOUT 1800 SLOW)
  # the space battle too (skirmish production, the space drop search); alamo_headless exits 3 when AI lane code
  # read the live battle (BattleAi::lane_live_read), so every --ai-lane test also checks that.
  alamo_add_worker_count_check(alamo_headless_skirmish_ai_foc_ai_lane
      COMMAND alamo_headless --skirmish-ai foc --ticks 3000 --quiet --ai-lane
      WORKERS 4 16 TIMEOUT 1800 SLOW)
  # #752: a skirmish battle has no parent galaxy, so with workers its AI jobs run on the lane's own thread (foc: the
  # skirmish invasion of the port's skirmish galaxy, inline before #752; foc-land / map skirmishes: no conflict planet);
  # a campaign battle keeps its parent galaxy (Evaluate_In_Galactic_Context evaluates), so its lane stays inline (#636).
  # The worker-count checks above compare the threaded runs against the 0-worker inline one; a live read fails these too.
  add_test(NAME alamo_headless_skirmish_ai_foc_ai_lane_thread
           COMMAND alamo_headless --skirmish-ai foc --ticks 600 --quiet --ai-lane --workers 4)
  add_test(NAME alamo_headless_skirmish_ai_foc_land_campaign_ai_lane_inline
           COMMAND alamo_headless --skirmish-ai foc-land-campaign --ticks 600 --quiet --ai-lane --workers 4)
  set_tests_properties(alamo_headless_skirmish_ai_foc_ai_lane_thread PROPERTIES TIMEOUT 900
                       PASS_REGULAR_EXPRESSION "AI lane: [0-9]+ battle\\(s\\).* [1-9][0-9]* job\\(s\\) on the lane thread, 0 inline"
                       FAIL_REGULAR_EXPRESSION "read the live battle")
  set_tests_properties(alamo_headless_skirmish_ai_foc_land_campaign_ai_lane_inline PROPERTIES TIMEOUT 900
                       PASS_REGULAR_EXPRESSION "AI lane: [0-9]+ battle\\(s\\).* 0 job\\(s\\) on the lane thread, [1-9][0-9]* inline"
                       FAIL_REGULAR_EXPRESSION "read the live battle")
  # A battle with the animation on (anim worlds of the galaxy and the battle mode).
  add_test(NAME alamo_headless_save_skirmish_anim
           COMMAND alamo_headless --save-session skirmish --campaign foc --battles +anim --save-when battle --save-check-fast
                   --save-at 600 ${CMAKE_CURRENT_BINARY_DIR}/n2_save_skirmish_anim.alsv --ticks 600 --workers 4 --quiet)
  set_tests_properties(alamo_headless_save_skirmish_anim PROPERTIES TIMEOUT 1800)
  # Full 5-way flagships run 3 concurrent post-save lanes (A+E, B+D, C; #2439); fast A+B variants run 2 lanes (#2447).
  set_tests_properties(alamo_headless_save_synthetic alamo_headless_save_synthetic_nostory alamo_headless_save_skirmish_foc_entry
                       alamo_headless_save_hotm alamo_headless_save_hotm_scheduled alamo_headless_save_hotm_anim
                       alamo_headless_save_galactic_before_battle alamo_headless_save_skirmish_foc_land_scheduled
                       alamo_headless_save_skirmish_foc_ai_lane alamo_headless_save_skirmish_foc_land_ai_lane
                       alamo_headless_save_skirmish_anim
                       PROPERTIES PROCESSORS 2)
  set_tests_properties(alamo_headless_save_skirmish_foc alamo_headless_save_skirmish_foc_land
                       alamo_headless_save_galactic_battle
                       PROPERTIES PROCESSORS 3)
  set_tests_properties(alamo_headless_save_skirmish_foc_land PROPERTIES COST 45)
  set_tests_properties(alamo_headless_save_skirmish_foc alamo_headless_save_skirmish_foc_land_ai_lane PROPERTIES COST 30)
  set_tests_properties(alamo_headless_save_galactic_battle alamo_headless_save_skirmish_foc_ai_lane
                       alamo_headless_save_galactic_before_battle PROPERTIES COST 20)
  set_tests_properties(alamo_headless_save_skirmish_foc_land_scheduled alamo_headless_save_hotm
                       alamo_headless_save_hotm_anim alamo_headless_save_hotm_scheduled
                       alamo_headless_save_skirmish_anim PROPERTIES COST 15)
  # Seed retail COST on heavy worker-count runs so fresh worktrees schedule long retail tails early (#2438).
  foreach(_heavy_w
          alamo_headless_skirmish_ai_foc_land_outcome alamo_headless_skirmish_ai_foc_land_outcome_profiled
          alamo_headless_galactic_ai_human alamo_headless_skirmish_ai_foc_land_ai_lane
          alamo_headless_skirmish_ai_foc_ai_lane)
    if(TEST ${_heavy_w})
      set_tests_properties(${_heavy_w} PROPERTIES COST 60)
    endif()
  endforeach()
  # --- end N1 ---
  # --- BM1 benchmark (owner: lane-bm1): --bench / --bench-make / --bench-regen (headless/bench_run.cpp) ---
  target_sources(alamo_headless PRIVATE headless/bench_run.cpp)
  target_link_libraries(alamo_headless PRIVATE alamo_build_identity)
  if(WIN32)
    target_link_libraries(alamo_headless PRIVATE dxgi dxguid)  # the machine probe: GPU name and driver of the result JSON
  endif()
  # The result JSON names the build: git commit at configure time (the build scripts configure on every build) and config.
  execute_process(COMMAND git describe --always --dirty --abbrev=10 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                  OUTPUT_VARIABLE _alamo_git OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(NOT _alamo_git)
    set(_alamo_git unknown)
  endif()
  set_property(SOURCE headless/bench_run.cpp APPEND PROPERTY COMPILE_DEFINITIONS
               "ALAMO_BUILD_GIT=\"${_alamo_git}\"" "ALAMO_BUILD_CONFIG=\"$<CONFIG>\"")
  # t07: make a short synthetic scenario, bench it, regenerate it unchanged, compare with a baseline, and refuse a changed
  # scenario as "not comparable" (headless/check_bench.cmake; no game data needed).
  add_test(NAME alamo_headless_bench_synthetic
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -DWORK=${CMAKE_CURRENT_BINARY_DIR}/bench_synthetic
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_bench.cmake)
  set_tests_properties(alamo_headless_bench_synthetic PROPERTIES TIMEOUT 300)
  # #338: the same synthetic scenario made and run in a folder named outside the ANSI code page (headless/check_unicode_paths.cmake).
  add_test(NAME alamo_headless_unicode_paths
           COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -DWORK=${CMAKE_CURRENT_BINARY_DIR}/unicode_paths
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_unicode_paths.cmake)
  set_tests_properties(alamo_headless_unicode_paths PROPERTIES TIMEOUT 300)
  # t05: the OPT3 t07 worker-count check on the benchmark scenario (tests/benchmark/space_battle.abench, FoC data) from its save:
  # one timed run per worker count, CRCs compared with the 0-worker run. A scenario whose fingerprint no longer matches
  # (a stale build copy) only prints "scenario changed, not comparable" here (--bench-allow-changed). Skipped (exit 0)
  # without ALAMO_FOC_DATA.
  # Materialize each recipe with this build in a temporary directory below bench_scenarios.
  # Publish the completed manifest and its three data files together for the dependent tests.
  find_program(ALAMO_BENCH_PYTHON NAMES python PATHS ${CMAKE_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
  find_program(ALAMO_BENCH_PYTHON NAMES python python3)
  set(ALAMO_BENCH_SCENARIOS ${CMAKE_BINARY_DIR}/bench_scenarios)
  function(alamo_bench_scenario_fixture scen)
    if(NOT ALAMO_BENCH_PYTHON OR TEST alamo_bench_scenario_${scen})
      return()
    endif()
    add_test(NAME alamo_bench_scenario_${scen}
             COMMAND ${ALAMO_BENCH_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/goldens/bench_scenarios.py materialize ${scen}
                     --build ${CMAKE_BINARY_DIR} --out ${ALAMO_BENCH_SCENARIOS})
    set(_scen_cost 25)
    if(scen STREQUAL "galactic_late")
      set(_scen_cost 135)
    elseif(scen MATCHES "^(land_battle|land_battle_lane|water_battle)$")
      set(_scen_cost 70)
    endif()
    set_tests_properties(alamo_bench_scenario_${scen} PROPERTIES FIXTURES_SETUP alamo_bench_scenario_${scen} SKIP_RETURN_CODE 77 TIMEOUT 1800
                         COST ${_scen_cost} LABELS slow RESOURCE_LOCK alamo_bench_scenario_${scen})
  endfunction()
  # the scenario's setup test (and through it every per-worker check) needs the made scenario
  function(alamo_bench_needs test scen)
    alamo_bench_scenario_fixture(${scen})
    if(TEST alamo_bench_scenario_${scen})
      set_property(TEST ${test} APPEND PROPERTY FIXTURES_REQUIRED alamo_bench_scenario_${scen})
    endif()
  endfunction()
  set(_bm_scenario ${ALAMO_BENCH_SCENARIOS}/space_battle.abench)
  if(EXISTS ${CMAKE_SOURCE_DIR}/tests/benchmark/space_battle.abench)
    alamo_add_worker_count_check(alamo_headless_bench_space_battle
        COMMAND alamo_headless --bench ${_bm_scenario} --runs 1 --warmup 0 --quiet --bench-allow-changed
        TIMEOUT 1800 SLOW)
    alamo_bench_needs(alamo_headless_bench_space_battle space_battle)
  endif()
  # --- BM3 (owner: lane-bm3): the stress scenes' worker-count checks (same rule as above: the CRCs of 1/4/N workers match the
  # 0-worker run; a stale fingerprint only prints "not comparable"; skipped without ALAMO_FOC_DATA) and the result comparison
  # tool's self-test on synthetic files (tools/benchmark/compare_results.py; no game data). The rendered scenes (host game) are
  # checked by alamo_game_bench_scene_* in apps/game/CMakeLists.txt. ---
  # #629: land_battle_lane / space_battle_lane are land_battle / space_battle with the AI lane on (--ai-lane in its recipe, its own fingerprint): the lane-on
  # worker-count check from a save made mid-battle with an AI job in flight.
  if(EXISTS ${CMAKE_SOURCE_DIR}/tests/benchmark/land_battle.abench)
    alamo_add_worker_count_check(alamo_headless_bench_land_battle
        COMMAND alamo_headless --bench ${ALAMO_BENCH_SCENARIOS}/land_battle.abench --runs 1 --warmup 0 --quiet --bench-allow-changed
        TIMEOUT 1800 SLOW)
    alamo_bench_needs(alamo_headless_bench_land_battle land_battle)
  endif()
  foreach(_bm_name galactic_late land_battle_lane space_battle_lane)
    if(EXISTS ${CMAKE_SOURCE_DIR}/tests/benchmark/${_bm_name}.abench)
      alamo_add_worker_count_check(alamo_headless_bench_${_bm_name}
          COMMAND alamo_headless --bench ${ALAMO_BENCH_SCENARIOS}/${_bm_name}.abench --runs 1 --warmup 0 --quiet --bench-allow-changed
          WORKERS 4 TIMEOUT 1800 SLOW)
      alamo_bench_needs(alamo_headless_bench_${_bm_name} ${_bm_name})
    endif()
  endforeach()
  # SP5 (docs/SIMULATION.md "Services chain"): the same check with the services' per-unit loops forced wide (--svc-parallel-min 1;
  # land_battle has ~200 units, below the 256-unit default) and, on the space scene, with the hangar services on counter-based
  # services' streams too (--svc-streams hangar,reinforce (#128): moves draws, so its fingerprint only prints "not
  # comparable"; no landings happen on that scene). Slow, FoC data.
  if(EXISTS ${CMAKE_SOURCE_DIR}/tests/benchmark/land_battle.abench)
    alamo_add_worker_count_check(alamo_headless_bench_land_battle_svc
        COMMAND alamo_headless --bench ${ALAMO_BENCH_SCENARIOS}/land_battle.abench --runs 1 --warmup 0 --quiet --bench-allow-changed
                --svc-parallel-min 1
        WORKERS 4 TIMEOUT 1800 SLOW)
    alamo_bench_needs(alamo_headless_bench_land_battle_svc land_battle)
  endif()
  if(EXISTS ${CMAKE_SOURCE_DIR}/tests/benchmark/space_battle.abench)
    alamo_add_worker_count_check(alamo_headless_bench_space_battle_svc_streams
        COMMAND alamo_headless --bench ${_bm_scenario} --runs 1 --warmup 0 --quiet --bench-allow-changed --svc-parallel-min 1
                --svc-streams hangar,reinforce
        WORKERS 4 TIMEOUT 1800 SLOW)
    alamo_bench_needs(alamo_headless_bench_space_battle_svc_streams space_battle)
  endif()
  if(ALAMO_BENCH_PYTHON)
    add_test(NAME alamo_bench_compare_tool
             COMMAND ${ALAMO_BENCH_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/benchmark/test_compare_results.py ${CMAKE_CURRENT_BINARY_DIR}/bench_compare)
    set_tests_properties(alamo_bench_compare_tool PROPERTIES TIMEOUT 120)
    # #629: the worker-count sweep (tools/benchmark/worker_sweep.py) on a fake alamo_headless: run order, arguments, tables.
    add_test(NAME alamo_bench_worker_sweep_tool
             COMMAND ${ALAMO_BENCH_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/benchmark/test_worker_sweep.py ${CMAKE_CURRENT_BINARY_DIR}/bench_worker_sweep)
    set_tests_properties(alamo_bench_worker_sweep_tool PROPERTIES TIMEOUT 120)
    add_test(NAME alamo_bench_space_reference_tool
             COMMAND ${ALAMO_BENCH_PYTHON} -B -I ${CMAKE_SOURCE_DIR}/tools/benchmark/test_space_reference.py)
    add_test(NAME alamo_bench_measure_latency_e_tool
             COMMAND ${ALAMO_BENCH_PYTHON} -B -I ${CMAKE_SOURCE_DIR}/tools/benchmark/test_measure_latency_e.py)
    set_tests_properties(alamo_bench_measure_latency_e_tool PROPERTIES TIMEOUT 60)
  endif()
  # --- end BM1 ---
endif()

# Self-check on synthetic data (no game files needed): determinism across worker counts
# (final checksum + every tick's CRC record, 0/1/4/N workers).
add_test(NAME alamo_headless_selfcheck COMMAND alamo_headless --selfcheck)
set_tests_properties(alamo_headless_selfcheck PROPERTIES COST 6)

# Q1 replay: a fixed recorded command stream must give identical per-tick CRC sequences for 0/1/4/N workers.
# alamo_headless_replay_workers* is the OPT3 t07 worker-count check (one process per count); alamo_headless_replay_golden
# runs the in-process form (--check-workers, jobs::check_worker_counts). Across commits: the behaviour check
# (REFERENCE: alamo_headless_replay_workers_reference, tests/goldens/behaviour/).
set(_q1_data ${CMAKE_CURRENT_SOURCE_DIR}/headless/testdata)
alamo_add_worker_count_check(alamo_headless_replay_workers REFERENCE
    COMMAND alamo_headless --replay ${_q1_data}/replay_stream.acmd
    TIMEOUT 300)
add_test(NAME alamo_headless_replay_golden
         COMMAND alamo_headless --replay ${_q1_data}/replay_stream.acmd --check-workers
                 --crc-out ${CMAKE_CURRENT_BINARY_DIR}/replay_actual.crc)
set_tests_properties(alamo_headless_replay_golden PROPERTIES TIMEOUT 300)
# #2633: the engine log of a run, its options, and ten runs at once beside the game's logs.
add_test(NAME alamo_headless_log
         COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -DSTREAM=${_q1_data}/replay_stream.acmd
                 -DWORK=${CMAKE_CURRENT_BINARY_DIR}/headless_log -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_log.cmake)
set_tests_properties(alamo_headless_log PROPERTIES TIMEOUT 300)

# Golden checkpoints (ALAMO_CRC 2; docs/SIMULATION.md "CRC log formats"): --crc-checkpoint / --crc-convert / --compare on a v2 log,
# the C++ and the Python (tools/goldens/convert_goldens.py) writers byte for byte, and the game smoke golden check
# (game/compare_smoke.cmake) on a checkpoint golden; plus the converter's own selftest. The unit tests of the format
# (round trip, mismatch message, v1 against v2) are alamo_core_sim_tests.
find_program(ALAMO_GOLDEN_PYTHON NAMES python PATHS ${CMAKE_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
find_program(ALAMO_GOLDEN_PYTHON NAMES python python3)
if(NOT ALAMO_GOLDEN_PYTHON)
  set(ALAMO_GOLDEN_PYTHON "")
endif()
add_test(NAME alamo_headless_crc_checkpoint
         COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -DSTREAM=${_q1_data}/replay_stream.acmd
                 -DCOMPARE_SMOKE=${CMAKE_CURRENT_SOURCE_DIR}/game/compare_smoke.cmake
                 -DWORK=${CMAKE_CURRENT_BINARY_DIR}/crc_checkpoint -DPY=${ALAMO_GOLDEN_PYTHON}
                 -DCONVERT=${CMAKE_SOURCE_DIR}/tools/goldens/convert_goldens.py
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_crc_checkpoint.cmake)
set_tests_properties(alamo_headless_crc_checkpoint PROPERTIES TIMEOUT 300 COST 8)
if(ALAMO_GOLDEN_PYTHON)
  add_test(NAME alamo_goldens_bench_scenarios_selftest
           COMMAND ${ALAMO_GOLDEN_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/goldens/bench_scenarios.py --selftest)
  set_tests_properties(alamo_goldens_bench_scenarios_selftest PROPERTIES TIMEOUT 60)
  add_test(NAME alamo_goldens_convert_selftest
           COMMAND ${ALAMO_GOLDEN_PYTHON} ${CMAKE_SOURCE_DIR}/tools/goldens/convert_goldens.py --selftest)
  set_tests_properties(alamo_goldens_convert_selftest PROPERTIES TIMEOUT 60)
  # The behaviour check's own tests: compare / regen on canned logs, and an injected one-record change to every stored
  # reference in tests/goldens/behaviour must be caught (docs/SIMULATION.md "Behaviour check").
  add_test(NAME alamo_behaviour_check_selftest
           COMMAND ${ALAMO_GOLDEN_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/goldens/behaviour_check.py selftest)
  set_tests_properties(alamo_behaviour_check_selftest PROPERTIES TIMEOUT 60)
  # #349: the mod golden fingerprint lookup (alamo_mod_check --list-mods content_hash) on a canned mod list
  add_test(NAME alamo_goldens_mod_golden_selftest
           COMMAND ${ALAMO_GOLDEN_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/goldens/mod_golden.py --selftest)
  set_tests_properties(alamo_goldens_mod_golden_selftest PROPERTIES TIMEOUT 60)
endif()

# mod scenarios (docs/MODS.md "Determinism with mods"): one short headless skirmish per reference mod, the run in
# tests/goldens/mods/<name>.json. The ctest entry checks the mod loads and runs; its CRC log is not compared across
# commits (game data; no stored .crc). tools/goldens/mod_golden.py skips when
# ALAMO_FOC_DATA is unset or the workshop item is not installed.
if(ALAMO_GOLDEN_PYTHON AND _alamo_sim)
  file(GLOB _alamo_mod_goldens CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/goldens/mods/*.json)
  foreach(_spec ${_alamo_mod_goldens})
    get_filename_component(_mg ${_spec} NAME_WE)
    add_test(NAME alamo_headless_mod_golden_${_mg}
             COMMAND ${ALAMO_GOLDEN_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/goldens/mod_golden.py --spec ${_spec}
                     --exe $<TARGET_FILE:alamo_headless>)
    set_tests_properties(alamo_headless_mod_golden_${_mg} PROPERTIES TIMEOUT 1200)
    alamo_label_slow(alamo_headless_mod_golden_${_mg})
  endforeach()
endif()

# Slow tier (label "slow", see engine/CMakeLists.txt): the long headless runs; ctest -LE slow skips them. The land-outcome
# worker-count tests and the golden checks stay labelled together with the run whose CRC log they need (fixtures).
get_directory_property(_alamo_apps_tests TESTS)
list(FILTER _alamo_apps_tests INCLUDE REGEX "^alamo_headless_(skirmish_ai_foc|galactic_ai_human|save_galactic|save_skirmish)")
alamo_label_slow(${_alamo_apps_tests})

# --- P host (owner: game host agent): alamo_game, the playable game exe (menus/HUD/renderer/sim/audio per frame) ---
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/game/CMakeLists.txt)
  add_subdirectory(game)
endif()
# --- end P host ---
# --- bm2c t02 (owner: lane-bm2c): alamo_headless --bench times `host game` scenarios sim-only through the render-free
# alamo_game_core (headless/bench_game.cpp; here because alamo_game_core is created by the add_subdirectory above).
# alamo_headless_bench_game_<scene>: each committed rendered scene once, full length (check_bench_game.cmake: the run matches the
# fingerprint made by the rendered run, BM1's result JSON, final CRC = the manifest's); alamo_headless_bench_space_battle_game*:
# the worker-count check on the space scene (a stale fingerprint only prints "not comparable" there, as the headless scenes).
# Skipped without ALAMO_FOC_DATA. ---
if(TARGET alamo_headless AND TARGET alamo_game_core)
  target_sources(alamo_headless PRIVATE headless/bench_game.cpp)
  target_link_libraries(alamo_headless PRIVATE alamo_game_core)
  target_compile_definitions(alamo_headless PRIVATE ALAMO_HEADLESS_HAVE_GAME_CORE=1)
  foreach(_bm_scene space_battle_game nebula_battle water_battle)
    if(EXISTS ${CMAKE_SOURCE_DIR}/tests/benchmark/${_bm_scene}.abench)
      add_test(NAME alamo_headless_bench_game_${_bm_scene}
               COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:alamo_headless> -DSCENE=${ALAMO_BENCH_SCENARIOS}/${_bm_scene}.abench
                       -DOUT=${CMAKE_CURRENT_BINARY_DIR}/bench_game/${_bm_scene} -P ${CMAKE_CURRENT_SOURCE_DIR}/headless/check_bench_game.cmake)
      set_tests_properties(alamo_headless_bench_game_${_bm_scene} PROPERTIES TIMEOUT 900)
      alamo_label_slow(alamo_headless_bench_game_${_bm_scene})
      if(COMMAND alamo_bench_needs)
        alamo_bench_needs(alamo_headless_bench_game_${_bm_scene} ${_bm_scene})
      endif()
    endif()
  endforeach()
  if(EXISTS ${CMAKE_SOURCE_DIR}/tests/benchmark/space_battle_game.abench)
    alamo_add_worker_count_check(alamo_headless_bench_space_battle_game
        COMMAND alamo_headless --bench ${ALAMO_BENCH_SCENARIOS}/space_battle_game.abench --runs 1 --warmup 0 --quiet --bench-allow-changed
        WORKERS 4 TIMEOUT 1800 SLOW)
    if(COMMAND alamo_bench_needs)
      alamo_bench_needs(alamo_headless_bench_space_battle_game space_battle_game)
    endif()
  endif()
endif()
# --- end bm2c t02 ---
# #1670 vanilla as a mod (docs/MODS.md "Vanilla as a mod"): the base data exported by alamo_mod_check --export-base and
# mounted as a mod, loose and as a mod MEG, must give the base game's CRC log. The synthetic space skirmish always; with
# ALAMO_FOC_DATA also FoC's space and land skirmish and galactic campaign (tests/test_suites.txt retail companion). The
# synthetic run writes the %TEMP% folder of the other synthetic skirmish runs: never at the same time.
find_program(ALAMO_LINT_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
find_program(ALAMO_LINT_PYTHON NAMES python python3)
if(TARGET alamo_headless AND TARGET alamo_mod_check AND ALAMO_LINT_PYTHON)
  add_test(NAME alamo_modaudit_vanilla_as_mod
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/modaudit/vanilla_as_mod.py
                   --headless $<TARGET_FILE:alamo_headless> --mod-check $<TARGET_FILE:alamo_mod_check>
                   --out ${CMAKE_CURRENT_BINARY_DIR}/vanilla_as_mod --parts synthetic
                   --skirmish-ticks 3000 --jobs 4)
  set_tests_properties(alamo_modaudit_vanilla_as_mod PROPERTIES TIMEOUT 3600 PROCESSORS 2)

  set(_vam_retail_out ${CMAKE_CURRENT_BINARY_DIR}/vanilla_as_mod_retail)
  add_test(NAME alamo_modaudit_vanilla_as_mod_retail_export
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/modaudit/vanilla_as_mod.py
                   --mod-check $<TARGET_FILE:alamo_mod_check>
                   --out ${_vam_retail_out}/mods --parts retail --export-only)
  set_tests_properties(alamo_modaudit_vanilla_as_mod_retail_export PROPERTIES TIMEOUT 900 COST 25
                       FIXTURES_SETUP alamo_modaudit_vanilla_as_mod_retail_mods)
  alamo_label_slow(alamo_modaudit_vanilla_as_mod_retail_export)

  foreach(_vam_run space land galactic)
    add_test(NAME alamo_modaudit_vanilla_as_mod_retail_${_vam_run}
             COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/modaudit/vanilla_as_mod.py
                     --headless $<TARGET_FILE:alamo_headless>
                     --out ${_vam_retail_out}/${_vam_run} --parts retail --runs ${_vam_run}
                     --mods-dir ${_vam_retail_out}/mods --skirmish-ticks 3000 --galactic-ticks 9000 --jobs 4)
    set_tests_properties(alamo_modaudit_vanilla_as_mod_retail_${_vam_run} PROPERTIES TIMEOUT 3600
                         PROCESSORS 4 COST 45 FIXTURES_REQUIRED alamo_modaudit_vanilla_as_mod_retail_mods)
    alamo_label_slow(alamo_modaudit_vanilla_as_mod_retail_${_vam_run})
  endforeach()
endif()
