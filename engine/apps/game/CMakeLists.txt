# P host (owner: game host agent): alamo_game, the playable game exe - window + input, menus / load screens, the
# galactic HUD over the galactic sim, the tactical HUD over the battles, the Vulkan renderer and audio, per frame.
#   alamo_game_core   render-free session library (game data, GameSession = SimHost + campaign + CampaignBattles +
#                     SimAnimation + human order routing, audio host); used by the exe, its tests and replays.
#   alamo_game        the exe (created by a deferred call: it needs alamo_render_sim / alamo_render_galactic / alamo_ui_draw,
#                     which engine/render creates at the end of the top-level configure).
if(NOT TARGET alamo_sim OR NOT TARGET alamo_tactical_movement OR NOT TARGET alamo_tactical_combat OR NOT TARGET alamo_tactical_abilities)
  message(STATUS "alamo_game: alamo_sim with battles not configured; game host skipped")
  return()
endif()

# the stack resolver and the submod hint (mod_resolve.hpp): only the VFS and the XML list reader, so alamo_play
# (Play.exe) links it without alamo_game_core.
add_library(alamo_mod_resolve STATIC src/mod_resolve.cpp include/alamo/game/mod_resolve.hpp)
target_include_directories(alamo_mod_resolve PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_mod_resolve PUBLIC alamo_vfs alamo_data alamo_core alamo_engine_flags)

add_library(alamo_game_core STATIC
  src/game_data.cpp
  src/game_session.cpp
  src/game_session_save.cpp
  src/session_entry.cpp
  src/session_spec.cpp
  src/battle_orders.cpp
  src/game_audio_host.cpp
  src/game_audio_host_battle.cpp
  src/battle_audio_batch.cpp
  src/battle_audio_capture.cpp
  src/battle_audio_lines.cpp
  src/battle_notice_batch.cpp
  src/game_audio_host_objects.cpp
  src/game_audio_host_intro.cpp
  src/game_audio_host_orders.cpp   # #805: respond, a local order's unit response
  src/order_feedback.cpp           # #1914 (05c): copied tactical order-feedback facts
  src/battle_scene_facts.cpp       # #2069 / #2071: the battle cam's and the probes' per-tick facts
  src/battle_fx.cpp
  src/galactic_ability_fx.cpp  # #331 the galactic ability activation's lights and particles
  src/external_hologram.cpp    # #331 the corruption talking head (the galactic mode's External Hologram)
  src/battle_cam.cpp          # #462: the battle-cam controller (Movie Mode, Cinematic View)
  src/story_script.cpp
  src/game_controls.cpp
  src/attract_mode.cpp
  src/battle_transition.cpp
  src/hud_feeds.cpp
  src/galactic_feedback.cpp
  src/setup_drag.cpp
  src/planet_map.cpp
  src/battle_summary.cpp
  src/story_ui.cpp
  src/story_present.cpp
  src/story_capture.cpp
  src/story_playback.cpp
  src/story_camera.cpp
  src/story_overlay.cpp
  src/script_cinematics.cpp
  src/save_games.cpp
  src/host_text.cpp           # #137: UTF-8 host strings (env, paths)
  src/mod_check.cpp           # check_mod_data; one file per check family (mod_check_detail.hpp)
  src/mod_check_files.cpp
  src/mod_check_content.cpp
  src/mod_check_xml_tags.cpp
  src/mod_check_shaders.cpp
  src/mod_check_lua.cpp
  src/mod_check_honour_gaps.cpp
  src/mod_check_story.cpp
  src/mod_check_tokens.cpp
  src/mod_check_quirks.cpp
  src/mod_check_values.cpp
  src/mod_check_call_shapes.cpp
  src/mod_check_inventory.cpp
  src/mod_check_grade.cpp
  src/mod_report_text.cpp
  src/mod_report_json.cpp     # every JSON document alamo_mod_check writes, one writer
  src/asset_audit.cpp
  src/mod_picker.cpp
  src/mod_conflicts.cpp
  src/presentation_driver.cpp
  src/benchmark.cpp
  src/bench_menu.cpp  # #160 the benchmark screen (bench_menu.hpp)
  src/benchmark_scenario.cpp
  src/benchmark_save.cpp
  src/save_export.cpp
  src/screen_flow.cpp
  src/sim_gate.cpp            # #806 the sim-tick gate and the retreat routing
  src/campaign_poll.cpp       # #1937 (19a.1): bounded generation-tagged campaign poll signal channel
  src/story_feedback.cpp      # #1926 (13a): story/media callback inventory and gameplay feedback router
  src/media_gate.cpp          # #1927 (13b): tick-gating media fence with reserved feedback channel
  src/running_game.cpp
  src/command_admission.cpp   # #1915 (06): correlated command/control admission and selection reconciliation
  src/sim_owner.cpp           # #1909/#1910 dedicated simulation owner and bounded exchange
  src/recovery_save.cpp       # #1963 the save written when the GPU device is lost
  src/save_checkpoint.cpp     # #1929 owner-thread save checkpoint capture and v5 presentation patching
  src/session_swap.cpp        # #1928/#1929/#1930 async save coordinator and candidate-first session swap
  src/live_session_host.cpp   # #1931/#1932: dedicated live space skirmish host
)
target_include_directories(alamo_game_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_game_core PUBLIC alamo_sim alamo_vfs alamo_data alamo_core alamo_engine_flags
                                      PRIVATE alamo_lua_vm)  # Q5 mod check: compiles the data's Lua scripts (mod_check.cpp)
target_link_libraries(alamo_game_core PUBLIC alamo_sim_session)  # #826: the session assembly (#818: galactic AI wiring)
target_link_libraries(alamo_game_core PUBLIC alamo_mod_resolve)  # the picker and alamo_mod_check resolve through it
target_link_libraries(alamo_game_core PUBLIC alamo_game_open)  # open_game_data (game/open)
target_link_libraries(alamo_game_core PUBLIC alamo_game_rules)  # skirmish rules shared with alamo_headless (rules/)
if(TARGET alamo_render_galactic_panels)
  target_link_libraries(alamo_game_core PUBLIC alamo_render_galactic_panels)
else()
  target_sources(alamo_game_core PRIVATE ${PROJECT_SOURCE_DIR}/engine/render/galactic/src/galactic_panel_snapshot.cpp)
  target_include_directories(alamo_game_core PUBLIC ${PROJECT_SOURCE_DIR}/engine/render/galactic/include)
endif()
if(TARGET alamo_ui)  # pause_event (orders.hpp)
  target_link_libraries(alamo_game_core PUBLIC alamo_ui)
  target_compile_definitions(alamo_game_core PUBLIC ALAMO_GAME_HAVE_UI=1)
  target_sources(alamo_game_core PRIVATE src/world_pick.cpp)  # tactical world pick tests (world_pick.hpp)
  target_sources(alamo_game_core PRIVATE src/galactic_pick.cpp)  # #926 the galactic click / drag routing (galactic_pick.hpp)
endif()
if(TARGET alamo_ui_hud)  # OI host: hotkey table + menus (game_controls.hpp)
  target_link_libraries(alamo_game_core PUBLIC alamo_ui_hud)
  target_compile_definitions(alamo_game_core PUBLIC ALAMO_GAME_HAVE_CONTROLS=1)
  target_sources(alamo_game_core PRIVATE
    src/app_script.cpp src/script_dialogs.cpp src/script_battle.cpp src/script_galactic.cpp
    src/app_script_camera.cpp src/app_script_saveload.cpp src/app_script_dedicated.cpp)
  target_sources(alamo_game_core PRIVATE src/info_state.cpp src/game_info.cpp)
  target_sources(alamo_game_core PRIVATE src/radar_feed.cpp)  # radar feeds (radar_feed.hpp)
  target_sources(alamo_game_core PRIVATE src/galactic_hud_feed.cpp src/galactic_panels.cpp src/galactic_panel_capture.cpp src/galactic_admission.cpp)
  target_sources(alamo_game_core PRIVATE src/tactical_hud_copy.cpp src/tactical_hud_feed.cpp src/tactical_hud_state.cpp src/battle_observers.cpp)  # #802 the tactical HUD's battle feed
  target_sources(alamo_game_core PRIVATE src/pick_mode.cpp)  # #804 the tactical world picks (pick_mode.hpp)
  target_sources(alamo_game_core PRIVATE src/tactical_targeting.cpp src/battle_input.cpp src/game_input.cpp)  # #1511 the tactical targeting module
  target_sources(alamo_game_core PRIVATE src/hud_actions.cpp)  # #803 the HUD actions' one consumer
endif()
if(TARGET alamo_materials AND TARGET alamo_assets)  # modc t21 mod check: effect audit + model materials (mod_check.cpp)
  target_link_libraries(alamo_game_core PRIVATE alamo_materials alamo_assets)
  target_compile_definitions(alamo_game_core PRIVATE ALAMO_GAME_HAVE_MATERIALS=1)
  # the .fx prebuild when a mod is mounted (prebuild_mod_effects: alamo_game before the renderer loads effects,
  # alamo_mod_check before the audit); runs fxc.exe ($ALAMO_FXC, a test build's fxcxc.exe, else the toolchain SDK's).
  target_link_libraries(alamo_game_core PRIVATE alamo_fxbuild)
endif()
if(TARGET alamo_audio)
  target_link_libraries(alamo_game_core PUBLIC alamo_audio)
  target_compile_definitions(alamo_game_core PUBLIC ALAMO_GAME_HAVE_AUDIO=1)
  # #814: the Lua presentation log -> audio player bridge (lua_audio.hpp), here so engine/audio does not link engine/lua.
  target_sources(alamo_game_core PRIVATE src/lua_audio.cpp)
endif()
# mcx2 t01 asset audit (asset_audit.hpp): ALO / ALA parse through tools/formats; Bink header probe for movies.
target_link_libraries(alamo_game_core PRIVATE alamo_formats alamo_build_identity)
if(TARGET alamo_video)
  target_link_libraries(alamo_game_core PRIVATE alamo_video)
  target_compile_definitions(alamo_game_core PRIVATE ALAMO_GAME_HAVE_VIDEO=1)
endif()

# Data-free: synthetic skirmish through GameSession (human orders routed into the battle, battle end, record/replay CRC).
add_executable(alamo_game_session_tests tests/test_game_session.cpp)
target_link_libraries(alamo_game_session_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_session_tests COMMAND alamo_game_session_tests)
set_tests_properties(alamo_game_session_tests PROPERTIES TIMEOUT 600)

# #1909 (10s · lifecycle): Lua VM ownership, failed startup/restore, immutable story text, profiler guard, zero-worker CRC.
add_executable(alamo_game_sim_owner_lifecycle_tests tests/test_sim_owner_lifecycle.cpp)
target_link_libraries(alamo_game_sim_owner_lifecycle_tests PRIVATE alamo_core alamo_game_core alamo_lua_vm alamo_test_support)
add_test(NAME alamo_game_sim_owner_lifecycle_tests COMMAND alamo_game_sim_owner_lifecycle_tests)
set_tests_properties(alamo_game_sim_owner_lifecycle_tests PROPERTIES TIMEOUT 120)

# #1928/#1929/#1930: async save eligibility, owner-thread save checkpoint capture, and candidate-first session swap.
add_executable(alamo_game_save_checkpoint_tests tests/test_save_checkpoint.cpp)
target_link_libraries(alamo_game_save_checkpoint_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_save_checkpoint_tests COMMAND alamo_game_save_checkpoint_tests)
set_tests_properties(alamo_game_save_checkpoint_tests PROPERTIES TIMEOUT 120)

# #1933: standalone VK_KHR_present_wait2 display latency tracker (no Vulkan/UI deps).
add_executable(alamo_game_present_latency_tests tests/test_present_latency.cpp app/present_latency.cpp)
target_link_libraries(alamo_game_present_latency_tests PRIVATE alamo_test_support)
target_include_directories(alamo_game_present_latency_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/app)
add_test(NAME alamo_game_present_latency_tests COMMAND alamo_game_present_latency_tests)
set_tests_properties(alamo_game_present_latency_tests PROPERTIES TIMEOUT 60)

# #1931/#1932: LiveSessionHost startup, autosave, controls, battle-end snapshot, cancel, and repeated reloads.
add_executable(alamo_game_live_skirmish_lifecycle_tests tests/test_live_skirmish_lifecycle.cpp)
target_link_libraries(alamo_game_live_skirmish_lifecycle_tests PRIVATE alamo_core alamo_game_core alamo_lua_vm alamo_test_support alamo_test_heap_count)
add_test(NAME alamo_game_live_skirmish_lifecycle_tests COMMAND alamo_game_live_skirmish_lifecycle_tests)
set_tests_properties(alamo_game_live_skirmish_lifecycle_tests PROPERTIES TIMEOUT 120)
add_test(NAME alamo_game_session_leak_tests COMMAND alamo_game_live_skirmish_lifecycle_tests --leak-gate)
set_tests_properties(alamo_game_session_leak_tests PROPERTIES TIMEOUT 120)

add_executable(alamo_game_campaign_lifecycle_tests tests/test_campaign_lifecycle.cpp)
target_link_libraries(alamo_game_campaign_lifecycle_tests PRIVATE alamo_core alamo_game_core alamo_lua_vm alamo_test_support)
if(TARGET alamo_ui)
  target_link_libraries(alamo_game_campaign_lifecycle_tests PRIVATE alamo_ui_lua)
endif()
add_test(NAME alamo_game_campaign_lifecycle_tests COMMAND alamo_game_campaign_lifecycle_tests)
set_tests_properties(alamo_game_campaign_lifecycle_tests PROPERTIES TIMEOUT 180)

# N1 / t09: save / load on the FoC data (ALAMO_FOC_DATA, skipped without): a campaign saved through the menus' save path
# at tick T, loaded by a fresh process (this exe --child) through the menus' load path: per-tick CRC == the uninterrupted
# run from T on; load + replay in process; another seed refused; animation-on saves load or are refused at the check.
add_executable(alamo_game_save_tests tests/test_game_save.cpp)
target_link_libraries(alamo_game_save_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_save_tests COMMAND alamo_game_save_tests)
set_tests_properties(alamo_game_save_tests PROPERTIES TIMEOUT 1200)
alamo_asan_test_limits(alamo_game_save_tests TIMEOUT 1200 RUN_SERIAL)  # #2127: 317 s alone
alamo_label_slow(alamo_game_save_tests)

# Launcher support (save_export.hpp): a campaign saved and exported to JSON through the load path on the FoC data
# (ALAMO_FOC_DATA, skipped without): every planet row, routes, live fleets, players, well-formed and deterministic; junk refused.
add_executable(alamo_game_save_export_tests tests/test_save_export.cpp)
target_link_libraries(alamo_game_save_export_tests PRIVATE alamo_core alamo_game_core)
add_test(NAME alamo_game_save_export_tests COMMAND alamo_game_save_export_tests)
set_tests_properties(alamo_game_save_export_tests PROPERTIES TIMEOUT 600)
alamo_label_slow(alamo_game_save_export_tests)

# p4ui t06 (legacy docs/re/UI.md section 9): the skirmish map catalog (official / custom / mod-folder maps) on a fake install in its own temp
# folder; with ALAMO_FOC_DATA also the shipped data (24 land + 24 space official rows, no custom).
add_executable(alamo_game_skirmish_maps_tests tests/test_skirmish_maps.cpp)
target_link_libraries(alamo_game_skirmish_maps_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_skirmish_maps_tests COMMAND alamo_game_skirmish_maps_tests)
set_tests_properties(alamo_game_skirmish_maps_tests PROPERTIES TIMEOUT 120)

# the one SessionSpec builder (session_spec.hpp), one check per game kind; data-free.
add_executable(alamo_game_session_spec_tests tests/test_session_spec.cpp)
target_link_libraries(alamo_game_session_spec_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_session_spec_tests COMMAND alamo_game_session_spec_tests)

# #137: alamo_game's UTF-8 host strings (host_text.hpp): the wide command line, paths, the environment; data-free.
add_executable(alamo_game_host_text_tests tests/test_host_text.cpp)
target_link_libraries(alamo_game_host_text_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_host_text_tests COMMAND alamo_game_host_text_tests)

# Playtest 2 t13: auto-resolve results screen figures (battle time, bounty, efficiency): pure rules data-free, bounty data
# on the FoC data (ALAMO_FOC_DATA, skipped without).
add_executable(alamo_game_battle_summary_tests tests/test_battle_summary.cpp)
target_link_libraries(alamo_game_battle_summary_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_battle_summary_tests COMMAND alamo_game_battle_summary_tests)
set_tests_properties(alamo_game_battle_summary_tests PROPERTIES TIMEOUT 600)

# BM2a: the benchmark mode's options / flags, presets, fixed-frames clock, frame-time statistics and JSON report
# (benchmark.hpp), plus benchmark save failures with FoC data. The exe side is checked by alamo_game_bench_* below.
add_executable(alamo_game_benchmark_tests tests/test_benchmark.cpp)
target_link_libraries(alamo_game_benchmark_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_benchmark_tests COMMAND alamo_game_benchmark_tests)
set_tests_properties(alamo_game_benchmark_tests PROPERTIES TIMEOUT 60)
alamo_asan_test_limits(alamo_game_benchmark_tests TIMEOUT 240)  # #2127: 101 s with the game data

# ui2 data-free: StoryPresenter (story_present.hpp) - the story presentation rewards' dispatch (text lines, pointers, locks,
# camera commands, advisor hints) and the host models of the Lua fade / cinematic camera.
add_executable(alamo_game_story_present_tests tests/test_story_present.cpp)
target_link_libraries(alamo_game_story_present_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_story_present_tests COMMAND alamo_game_story_present_tests)
set_tests_properties(alamo_game_story_present_tests PROPERTIES TIMEOUT 60)
# ui2 data-free: the story script's cinematic camera keys, fade and letterbox models (story_camera.hpp).
add_executable(alamo_game_story_camera_tests tests/test_story_camera.cpp)
target_link_libraries(alamo_game_story_camera_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_story_camera_tests COMMAND alamo_game_story_camera_tests)
set_tests_properties(alamo_game_story_camera_tests PROPERTIES TIMEOUT 60)
# mcx6 t05 data-free: the story script's cinematic object calls, host side (script_cinematics.hpp): arrival timing, the
# end-cinematic cleanup set, Show_Emitter's emitter names.
add_executable(alamo_game_script_cinematics_tests tests/test_script_cinematics.cpp)
target_link_libraries(alamo_game_script_cinematics_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_script_cinematics_tests COMMAND alamo_game_script_cinematics_tests)
set_tests_properties(alamo_game_script_cinematics_tests PROPERTIES TIMEOUT 60)

# Data-free: GameAudioHost movie music (modes 14 / 17, Halt_Game_Music) on a synthetic audio tree and the null backend.
add_executable(alamo_game_audio_host_tests tests/test_game_audio_host.cpp)
target_link_libraries(alamo_game_audio_host_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_audio_host_tests COMMAND alamo_game_audio_host_tests)
set_tests_properties(alamo_game_audio_host_tests PROPERTIES TIMEOUT 120)

# Data-free (#2212, #2213): a synthetic space battle's logs through BattleAudioCapture and BattleAudioPlayer to the null
# audio backend (shots, hyperspace, abilities, shields). Uses the sim's battle fixture.
if(TARGET alamo_audio AND TARGET alamo_sim_battle)
  add_executable(alamo_game_battle_audio_tests tests/test_battle_audio.cpp)
  target_link_libraries(alamo_game_battle_audio_tests PRIVATE alamo_core alamo_game_core alamo_sim alamo_vfs alamo_test_support)
  target_compile_definitions(alamo_game_battle_audio_tests PRIVATE "ALAMO_SIM_TESTDATA=\"${CMAKE_CURRENT_SOURCE_DIR}/../sim/testdata\"")
  add_test(NAME alamo_game_battle_audio_tests COMMAND alamo_game_battle_audio_tests)
  set_tests_properties(alamo_game_battle_audio_tests PROPERTIES TIMEOUT 120)
endif()

# Data-free (#814, moved from engine/audio): the Lua presentation log -> audio bridge on synthetic audio trees and the
# null backend, through AudioSystem and through GameAudio.
if(TARGET alamo_audio)
  add_executable(alamo_game_lua_audio_tests tests/test_lua_audio.cpp)
  target_link_libraries(alamo_game_lua_audio_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_lua_audio_tests COMMAND alamo_game_lua_audio_tests)
  set_tests_properties(alamo_game_lua_audio_tests PROPERTIES TIMEOUT 120)
endif()

# Data-free: the tactical world pick (HUD_GAPS §2.2; world_pick.hpp + engine/ui pick_world) on a SpaceMode
# with hand-built model collision data: mesh hit, box-but-not-mesh miss, Mouse_Collide_Override_Sphere_Radius, nearest hit.
if(TARGET alamo_ui)
  add_executable(alamo_game_world_pick_tests tests/test_world_pick.cpp)
  target_link_libraries(alamo_game_world_pick_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_world_pick_tests COMMAND alamo_game_world_pick_tests)
  set_tests_properties(alamo_game_world_pick_tests PROPERTIES TIMEOUT 120)
endif()

# Data-free (#926): the galactic click / drag routing (galactic_pick.hpp): a left click on a fleet inside its planet's
# sphere, right-click move targets (revealed planets, orbiting fleets as their planet), drag-to-move.
if(TARGET alamo_ui)
  add_executable(alamo_game_galactic_pick_tests tests/test_galactic_pick.cpp)
  target_link_libraries(alamo_game_galactic_pick_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_galactic_pick_tests COMMAND alamo_game_galactic_pick_tests)
  set_tests_properties(alamo_game_galactic_pick_tests PROPERTIES TIMEOUT 60)
endif()

# Data-free (#806): the sim-tick gate (one check per hold reason, the schedules) and the retreat routing (sim_gate.hpp).
add_executable(alamo_game_sim_gate_tests tests/test_sim_gate.cpp)
target_link_libraries(alamo_game_sim_gate_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_sim_gate_tests COMMAND alamo_game_sim_gate_tests)
set_tests_properties(alamo_game_sim_gate_tests PROPERTIES TIMEOUT 60)

# Data-free (#810): the tactical HUD feed on a hand-built battle read view (alamo/test/stub_battle_view.hpp).
if(TARGET alamo_ui_hud)
  add_executable(alamo_game_galactic_hud_feed_tests tests/test_galactic_hud_feed.cpp)
  target_link_libraries(alamo_game_galactic_hud_feed_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_galactic_hud_feed_tests COMMAND alamo_game_galactic_hud_feed_tests)

  add_executable(alamo_game_tactical_hud_feed_tests tests/test_tactical_hud_feed.cpp tests/test_battle_view_queries.cpp)
  set_source_files_properties(tests/test_battle_view_queries.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
  target_link_libraries(alamo_game_tactical_hud_feed_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_tactical_hud_feed_tests COMMAND alamo_game_tactical_hud_feed_tests)
  set_tests_properties(alamo_game_tactical_hud_feed_tests PROPERTIES TIMEOUT 60)
endif()

# Data-free (#1243): the galactic fleet / planet pop-up emblem index (0x3d18f0) in hud_feeds.
if(TARGET alamo_ui_hud)
  add_executable(alamo_game_galactic_emblem_tests tests/test_galactic_emblem.cpp)
  target_link_libraries(alamo_game_galactic_emblem_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_galactic_emblem_tests COMMAND alamo_game_galactic_emblem_tests)
  set_tests_properties(alamo_game_galactic_emblem_tests PROPERTIES TIMEOUT 60)
endif()

# #811: the game host reads a battle's subsystems only through the battle read view (tools/lint/check_game_host_reads.py).
find_program(ALAMO_LINT_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
find_program(ALAMO_LINT_PYTHON NAMES python python3)
if(ALAMO_LINT_PYTHON)
  add_test(NAME alamo_game_host_reads_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_game_host_reads.py --root ${PROJECT_SOURCE_DIR})
  add_test(NAME alamo_game_host_reads_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_game_host_reads.py --selftest)
  set_tests_properties(alamo_game_host_reads_lint alamo_game_host_reads_lint_selftest PROPERTIES TIMEOUT 60)
endif()

# Data-free (#804): the tactical world picks (pick_mode.hpp): one pick at a time, each pick's left / right click and
# cancel, Esc, the pause menu and the order hold.
if(TARGET alamo_ui_hud)
  add_executable(alamo_game_pick_mode_tests tests/test_pick_mode.cpp)
  target_link_libraries(alamo_game_pick_mode_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_pick_mode_tests COMMAND alamo_game_pick_mode_tests)
  set_tests_properties(alamo_game_pick_mode_tests PROPERTIES TIMEOUT 60)
endif()

# Data-free (#1511): the tactical targeting module (tactical_targeting.hpp) driven by clicks on a hand-built battle read
# view: each pick's begin, confirm, refuse, cancel and silent end, its command, cues and overlay.
if(TARGET alamo_ui_hud)
  add_executable(alamo_game_tactical_targeting_tests tests/test_tactical_targeting.cpp)
  target_link_libraries(alamo_game_tactical_targeting_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  add_test(NAME alamo_game_tactical_targeting_tests COMMAND alamo_game_tactical_targeting_tests)
  set_tests_properties(alamo_game_tactical_targeting_tests PROPERTIES TIMEOUT 60)
endif()

# Data-free: the tactical super weapon's presentation cues (battle_fx.hpp), the cinematic camera
# (TSW firing shot, explosion shake, letterbox; legacy docs/re/TSW_PLANET_DESTROY.md §11) and GameAudioHost::tsw_audio on a synthetic type set / audio tree with the null backend.
add_executable(alamo_game_battle_fx_tests tests/test_battle_fx.cpp)
target_link_libraries(alamo_game_battle_fx_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_battle_fx_tests COMMAND alamo_game_battle_fx_tests)
set_tests_properties(alamo_game_battle_fx_tests PROPERTIES TIMEOUT 120)

# Data-free: the battle-cam controller (#462, battle_cam.hpp): the orbit evaluator, the hero clash and Cinematic View
# shots, and the Movie Mode / Cinematic View / b_camera_t state machine.
add_executable(alamo_game_battle_cam_tests tests/test_battle_cam.cpp)
target_link_libraries(alamo_game_battle_cam_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_battle_cam_tests COMMAND alamo_game_battle_cam_tests)
set_tests_properties(alamo_game_battle_cam_tests PROPERTIES TIMEOUT 600)  # #572: its retail part loads the game data

# the screen rule table (screen_flow.hpp) without a window or a GPU.
add_executable(alamo_game_screen_flow_tests tests/test_screen_flow.cpp)
target_link_libraries(alamo_game_screen_flow_tests PRIVATE alamo_core alamo_game_core alamo_engine_flags alamo_test_support)
add_test(NAME alamo_game_screen_flow_tests COMMAND alamo_game_screen_flow_tests)

# Q5 mod diagnostics (mod_check.hpp): alamo_mod_check --game DIR [MODPATH=..] reports what the port makes of a mod's data.
# The test runs it on a fake install with a mod folder (new / replaced files, a broken script, a campaign without planets)
# in its own temp folder; with ALAMO_FOC_DATA also the shipped data (no errors).
add_executable(alamo_mod_check tools/mod_check_main.cpp)
alamo_use_cpu_check(alamo_mod_check)
target_link_libraries(alamo_mod_check PRIVATE alamo_core alamo_game_core)
if(WIN32)
  target_link_libraries(alamo_mod_check PRIVATE shell32)  # ums3: CommandLineToArgvW (UTF-8 arguments)
endif()
if(COMMAND alamo_shaderxlat_copy_dxc)  # the runtime DXC compiles the audited shader passes
  alamo_shaderxlat_copy_dxc(alamo_mod_check)
endif()
# alamo_session_run starts a GameSession (campaign or skirmish) on any data set (MODPATH=..) and ticks it, no window.
add_executable(alamo_session_run tools/session_run_main.cpp)
target_link_libraries(alamo_session_run PRIVATE alamo_core alamo_game_core)
add_executable(alamo_game_mod_check_tests tests/test_mod_check.cpp)
target_link_libraries(alamo_game_mod_check_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_mod_check_tests COMMAND alamo_game_mod_check_tests)
set_tests_properties(alamo_game_mod_check_tests PROPERTIES TIMEOUT 300)
# the mod asset audit (asset_audit.hpp) on a fake install with a mod folder in its own temp folder; data-free.
add_executable(alamo_game_asset_audit_tests tests/test_asset_audit.cpp)
target_link_libraries(alamo_game_asset_audit_tests PRIVATE alamo_core alamo_game_core alamo_vfs alamo_test_support)
add_test(NAME alamo_game_asset_audit_tests COMMAND alamo_game_asset_audit_tests)
# the synthetic mod of testdata/mod_fixture (a new faction, unit, planet, campaign and a Lua override) through
# the real MODPATH= route, no game data; read only (no fixture path shared with any other test). The second entry runs the
# exe itself and checks its JSON summary (docs/MODS.md "Load report (alamo.mod_report)").
# every shared GameConstants tag read once (GameConstants::shared); a temp mod over the fixture reaches each user.
add_executable(alamo_game_shared_constants_tests tests/test_shared_constants.cpp)
target_link_libraries(alamo_game_shared_constants_tests PRIVATE alamo_core alamo_game_core alamo_ai_tactical alamo_test_support)
add_test(NAME alamo_game_shared_constants_tests COMMAND alamo_game_shared_constants_tests ${CMAKE_CURRENT_SOURCE_DIR}/testdata/mod_fixture)
set_tests_properties(alamo_game_shared_constants_tests PROPERTIES TIMEOUT 120)
# open_game_data on the synthetic mod fixture (accepted, refused, no data, VFS error).
add_executable(alamo_game_open_tests tests/test_open_game_data.cpp)
target_link_libraries(alamo_game_open_tests PRIVATE alamo_game_open alamo_test_support)
add_test(NAME alamo_game_open_tests COMMAND alamo_game_open_tests ${CMAKE_CURRENT_SOURCE_DIR}/testdata/mod_fixture)
set_tests_properties(alamo_game_open_tests PROPERTIES TIMEOUT 60)
add_executable(alamo_game_mod_fixture_tests tests/test_mod_fixture.cpp)
target_link_libraries(alamo_game_mod_fixture_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_mod_fixture_tests COMMAND alamo_game_mod_fixture_tests ${CMAKE_CURRENT_SOURCE_DIR}/testdata/mod_fixture)
set_tests_properties(alamo_game_mod_fixture_tests PROPERTIES TIMEOUT 120)
add_test(NAME alamo_mod_check_fixture
         COMMAND alamo_mod_check --game ${CMAKE_CURRENT_SOURCE_DIR}/testdata/mod_fixture/corruption MODPATH=Mods/FixtureMod --json -)
set_tests_properties(alamo_mod_check_fixture PROPERTIES TIMEOUT 120
                     PASS_REGULAR_EXPRESSION "\"result\": \"ok\",[^{]*\"errors\": 0,"
                     FAIL_REGULAR_EXPRESSION "\"run_errors\": \\[[^]]")

# the conformance mod `values` (testdata/conformance/values: retail value kinds, repeated tags per class, element-tag
# independence, several roots, UTF-16) through the real MODPATH= route, no game data; read only (its own fixture folder).
add_executable(alamo_game_conformance_values_tests tests/test_conformance_values.cpp)
target_link_libraries(alamo_game_conformance_values_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_conformance_values_tests
         COMMAND alamo_game_conformance_values_tests ${CMAKE_CURRENT_SOURCE_DIR}/testdata/conformance/values)
set_tests_properties(alamo_game_conformance_values_tests PROPERTIES TIMEOUT 120)

# the conformance mods stack_dep, stack_cycle and eaw_only (testdata/conformance/stacks: declared and hinted
# parents, a cycle, two total conversions, a base-EaW tag and the base-EaW heuristic); read only (its own fixture folder).
# also the launch-argument table across the picker, alamo_play's resolver and the alamo_mod_check exe (its JSON
# in its own binary-dir folder).
add_executable(alamo_game_conformance_stacks_tests tests/test_conformance_stacks.cpp)
target_link_libraries(alamo_game_conformance_stacks_tests PRIVATE alamo_core alamo_game_core alamo_play_launch alamo_test_support)
add_test(NAME alamo_game_conformance_stacks_tests
         COMMAND alamo_game_conformance_stacks_tests ${CMAKE_CURRENT_SOURCE_DIR}/testdata/conformance/stacks
                 $<TARGET_FILE:alamo_mod_check> ${CMAKE_CURRENT_BINARY_DIR}/conformance_stacks_tests)
set_tests_properties(alamo_game_conformance_stacks_tests PROPERTIES TIMEOUT 120)

# the corpus runner (tools/modcorpus) without game data: grade.py's rules, check-stage sweeps of the
# conformance mods `stacks` and of mod_fixture (alamo_mod_check --list-mods / --resolve), and a deliberately broken copy
# of FixtureMod that must drop a grade and make the runner exit 1. Writes only below its own binary-dir folder.
if(ALAMO_GOLDEN_PYTHON)
  add_test(NAME alamo_modcorpus_tests
           COMMAND ${ALAMO_GOLDEN_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/modcorpus/test_corpus.py
                   --bin $<TARGET_FILE_DIR:alamo_mod_check> --work ${CMAKE_CURRENT_BINARY_DIR}/modcorpus_tests)
  set_tests_properties(alamo_modcorpus_tests PROPERTIES TIMEOUT 300)
  # the mod audit (tools/modaudit, docs/MODS.md "Audit"): its ranking on a canned report, then mod_fixture end to end.
  add_test(NAME alamo_modaudit_tests
           COMMAND ${ALAMO_GOLDEN_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/modaudit/run_audit.py --selftest
                   --mod-check $<TARGET_FILE:alamo_mod_check> --fixture ${CMAKE_CURRENT_SOURCE_DIR}/testdata/mod_fixture
                   --out ${CMAKE_CURRENT_BINARY_DIR}/modaudit_tests)
  set_tests_properties(alamo_modaudit_tests PROPERTIES TIMEOUT 120)
  # the directed sweep's audit family (tools/modaudit/sweep.py) on canned documents, then sweep.py driving the synthetic
  # sweep through a crash (alamo_headless --sweep-exit-at) and its resume, and the synthetic scripted-object sweep (#1858).
  if(TARGET alamo_headless)
    add_test(NAME alamo_modaudit_sweep_tests
             COMMAND ${ALAMO_GOLDEN_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/modaudit/sweep.py --selftest
                     --exe $<TARGET_FILE:alamo_headless> --out ${CMAKE_CURRENT_BINARY_DIR}/modaudit_sweep_tests)
    set_tests_properties(alamo_modaudit_sweep_tests PROPERTIES TIMEOUT 300 COST 10)
  endif()
endif()

# the mod picker's data side (mod_picker.hpp) on the same read-only fixture (the rows are catalog rows).
add_executable(alamo_game_mod_picker_tests tests/test_mod_picker.cpp)
target_link_libraries(alamo_game_mod_picker_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_mod_picker_tests COMMAND alamo_game_mod_picker_tests ${CMAKE_CURRENT_SOURCE_DIR}/testdata/mod_fixture)
set_tests_properties(alamo_game_mod_picker_tests PROPERTIES TIMEOUT 120)

# Play.exe (alamo_play): the test build's double-click launcher, Play.cmd without a console window (launcher/). Finds the
# game (game_path.txt, ALAMO_FOC_DATA, Steam, else a folder dialog), starts alamo_game.exe next to it, log to a file.
# The test drives the game search and command line on a fake install in its own temp folder (%TEMP%\alamo_play_tests).
if(WIN32)
  add_library(alamo_play_launch STATIC launcher/play_launch.cpp)
  target_include_directories(alamo_play_launch PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/launcher)
  target_link_libraries(alamo_play_launch PUBLIC alamo_engine_flags PRIVATE alamo_vfs)
  add_executable(alamo_play WIN32 launcher/play_main.cpp)
  alamo_use_cpu_check(alamo_play WINDOWED)
  target_link_libraries(alamo_play PRIVATE alamo_play_launch alamo_mod_resolve alamo_vfs alamo_core shell32 ole32 user32)  # the resolver only
  set_target_properties(alamo_play PROPERTIES OUTPUT_NAME Play)
  add_executable(alamo_play_tests tests/test_play_launch.cpp)
  target_link_libraries(alamo_play_tests PRIVATE alamo_play_launch alamo_test_support)
  add_test(NAME alamo_play_tests COMMAND alamo_play_tests)
  set_tests_properties(alamo_play_tests PROPERTIES TIMEOUT 60)
endif()

# AI player types (Basic_AI / AI_Player_Control) and default skirmish forces for mod factions on synthetic data in its
# own temp folder; with ALAMO_FOC_DATA also the shipped factions (they resolve as the port's hard-coded tables).
add_executable(alamo_game_mod_faction_tests tests/test_mod_factions.cpp)
target_link_libraries(alamo_game_mod_faction_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
add_test(NAME alamo_game_mod_faction_tests COMMAND alamo_game_mod_faction_tests)
set_tests_properties(alamo_game_mod_faction_tests PROPERTIES TIMEOUT 600)  # 160 s alone with the game data
alamo_asan_test_limits(alamo_game_mod_faction_tests TIMEOUT 1800)  # #2127: 536 s with the game data

function(alamo_game_add_exe)
  foreach(_dep alamo_render_sim alamo_render_galactic alamo_ui_draw alamo_ui_hud alamo_ui_rhi)
    if(NOT TARGET ${_dep})
      message(STATUS "alamo_game: ${_dep} not configured; alamo_game exe skipped")
      return()
    endif()
  endforeach()
  set(_dir ${CMAKE_CURRENT_FUNCTION_LIST_DIR})
  # Production snapshot producers and dedicated owner hooks, usable without creating a render device.
  add_library(alamo_game_dedicated STATIC
              ${_dir}/app/session_start.cpp ${_dir}/app/battle_capture.cpp ${_dir}/app/battle_overlays.cpp
              ${_dir}/app/dedicated_session.cpp ${_dir}/app/dedicated_replay.cpp)
  target_link_libraries(alamo_game_dedicated PUBLIC alamo_game_core alamo_render_sim alamo_render_galactic
                                                   alamo_ui_hud alamo_engine_flags)
  target_link_libraries(alamo_game_dedicated PRIVATE alamo_ui_lua alamo_render_anim)

  if(TARGET alamo_game_live_skirmish_lifecycle_tests)
    target_link_libraries(alamo_game_live_skirmish_lifecycle_tests PRIVATE alamo_game_dedicated)
    target_compile_definitions(alamo_game_live_skirmish_lifecycle_tests PRIVATE ALAMO_TEST_DEDICATED=1)
    add_test(NAME alamo_game_dedicated_session_tests COMMAND alamo_game_live_skirmish_lifecycle_tests --dedicated)
  endif()
  add_executable(alamo_game ${_dir}/app/console.cpp ${_dir}/app/app_feedback.cpp ${_dir}/app/app_encyclopedia.cpp
                           ${_dir}/app/game_main.cpp ${_dir}/app/app_session.cpp ${_dir}/app/app_input.cpp ${_dir}/app/app_tactical_keys.cpp ${_dir}/app/app_screens.cpp
                           ${_dir}/app/app_hud.cpp ${_dir}/app/app_frame.cpp ${_dir}/app/app_cinematic.cpp ${_dir}/app/app_benchmark.cpp ${_dir}/app/app_bench_scenario.cpp ${_dir}/app/bench_threaded.cpp ${_dir}/app/present_latency.cpp ${_dir}/app/game_render.cpp ${_dir}/app/game_ui.cpp ${_dir}/app/game_movies.cpp ${_dir}/app/frame_overlay.cpp ${_dir}/app/app_story_present.cpp ${_dir}/app/app_story_camera.cpp ${_dir}/app/app_text_crawl.cpp
                           ${_dir}/app/game_display.cpp ${_dir}/app/video_options.cpp ${_dir}/app/app_mods.cpp ${_dir}/app/app_bench_menu.cpp ${_dir}/app/app_options.cpp
                           ${_dir}/app/options_pages.cpp ${_dir}/app/app_play.cpp ${_dir}/app/app_probe.cpp ${_dir}/app/frame_stats.cpp ${_dir}/app/overlay_anchor.cpp)
  alamo_use_cpu_check(alamo_game WINDOWED)
  add_test(NAME alamo_cpu_check_tests
           COMMAND alamo_cpu_check_tests $<TARGET_FILE:alamo_cpu_check_probe> $<TARGET_FILE:alamo_headless> $<TARGET_FILE:alamo_mod_check>
                   --windowed $<TARGET_FILE:alamo_game> $<TARGET_FILE:alamo_play>)
  set_tests_properties(alamo_cpu_check_tests PROPERTIES TIMEOUT 120)
  add_dependencies(alamo_cpu_check_tests alamo_cpu_check_probe alamo_headless alamo_mod_check alamo_game alamo_play)
  target_link_libraries(alamo_game PRIVATE alamo_game_dedicated alamo_core alamo_game_core alamo_render_galactic alamo_render_sim alamo_ui_draw alamo_ui_hud
                                           alamo_ui_rhi alamo_engine_flags alamo_crash)
  target_compile_definitions(alamo_game PRIVATE "ALAMO_RENDER_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
  if(TARGET alamo_render_particles_sim)
    target_link_libraries(alamo_game PRIVATE alamo_render_particles_sim)
    target_compile_definitions(alamo_game PRIVATE ALAMO_PARTICLES_HAVE_SIM=1)
  endif()
  target_link_libraries(alamo_game PRIVATE alamo_ui_lua)  # ui::hud_objectives (the story's objectives for the tactical objectives box)
  target_link_libraries(alamo_game PRIVATE alamo_render_anim)
  if(TARGET alamo_video AND TARGET alamo_audio)  # Bink movies (--movie); FFmpeg DLLs loaded at run time, skipped cleanly when missing
    target_link_libraries(alamo_game PRIVATE alamo_video)
    target_compile_definitions(alamo_game PRIVATE ALAMO_GAME_HAVE_VIDEO=1)
    if(COMMAND alamo_video_copy_ffmpeg_dlls)
      alamo_video_copy_ffmpeg_dlls(alamo_game)
    endif()
  endif()
  if(WIN32)
    target_link_libraries(alamo_game PRIVATE user32)
  endif()
  alamo_shaderxlat_copy_dxc(alamo_game)
  if(COMMAND alamo_render_copy_ffx)
    alamo_render_copy_ffx(alamo_game)  # [port] FSR upscaling runtime (amd_fidelityfx_*_vk.dll)
  endif()
  if(COMMAND alamo_render_copy_xess)
    alamo_render_copy_xess(alamo_game)  # [port] XeSS upscaling runtime (libxess.dll)
  endif()
  # Keep the launcher's recorded documents in sync with the executable.
  function(alamo_game_document test option file)
    add_test(NAME ${test}
             COMMAND ${CMAKE_COMMAND} -DGAME=$<TARGET_FILE:alamo_game> -DOPTION=${option}
                     -DEXPECTED=${PROJECT_SOURCE_DIR}/launcher/src/testdata/${file}.json
                     -DOUT=${CMAKE_CURRENT_BINARY_DIR}/${file}.json -P ${_dir}/list_check.cmake)
    set_tests_properties(${test} PROPERTIES TIMEOUT 60)
  endfunction()
  alamo_game_document(alamo_game_list_flags --list-flags game_flags)
  alamo_game_document(alamo_game_list_video_options --list-video-options video_options)
  # a scenario whose save does not load is "scenario changed, not comparable", exit 3 (needs a window and a GPU, data-free).
  add_test(NAME alamo_game_bench_stale_scene COMMAND alamo_game_benchmark_tests --stale-exe $<TARGET_FILE:alamo_game>)
  set_tests_properties(alamo_game_bench_stale_scene PROPERTIES TIMEOUT 120)
  # #137 t02: alamo_game --export-save on a save in a folder named outside the ANSI code page (FoC data; skipped without).
  add_test(NAME alamo_game_export_unicode_paths COMMAND alamo_game_save_export_tests --exe $<TARGET_FILE:alamo_game>)
  set_tests_properties(alamo_game_export_unicode_paths PROPERTIES TIMEOUT 900)
  alamo_label_slow(alamo_game_export_unicode_paths)
  # Battle overlay state from a stub view, without a GPU or game data.
  add_executable(alamo_game_battle_overlay_tests ${_dir}/tests/test_battle_overlays.cpp)
  target_link_libraries(alamo_game_battle_overlay_tests PRIVATE alamo_game_dedicated alamo_test_support)
  add_test(NAME alamo_game_battle_overlay_tests COMMAND alamo_game_battle_overlay_tests)

  # #1909 (10s · streaming): pinned replay inputs, concurrent VFS reads, scene/GPU retirement, slot isolation (09a-09c).
  add_executable(alamo_game_sim_owner_streaming_tests ${_dir}/tests/test_sim_owner_streaming.cpp)
  target_link_libraries(alamo_game_sim_owner_streaming_tests PRIVATE alamo_core alamo_game_core alamo_render_sim alamo_vfs alamo_jobs alamo_meg alamo_test_support)
  add_test(NAME alamo_game_sim_owner_streaming_tests COMMAND alamo_game_sim_owner_streaming_tests)
  set_tests_properties(alamo_game_sim_owner_streaming_tests PROPERTIES TIMEOUT 120)

  # What each reader of ability XML makes of unnamed, empty, repeated and unknown-style elements (#2319).
  add_executable(alamo_game_ability_readers_tests ${_dir}/tests/test_ability_readers.cpp)
  target_link_libraries(alamo_game_ability_readers_tests PRIVATE alamo_core alamo_game_core alamo_render_sim alamo_test_support)
  add_test(NAME alamo_game_ability_readers_tests COMMAND alamo_game_ability_readers_tests)
  set_tests_properties(alamo_game_ability_readers_tests PROPERTIES TIMEOUT 120)

  # #1909 (10s · exchange): bounded handoff, capture failure, out-of-band cancellation (pacing/full-queue/held-tick), responsive pumping.
  add_executable(alamo_game_sim_owner_exchange_tests ${_dir}/tests/test_sim_owner_exchange.cpp)
  target_link_libraries(alamo_game_sim_owner_exchange_tests PRIVATE alamo_core alamo_game_core alamo_render_sim alamo_test_support)
  add_test(NAME alamo_game_sim_owner_exchange_tests COMMAND alamo_game_sim_owner_exchange_tests)
  set_tests_properties(alamo_game_sim_owner_exchange_tests PROPERTIES TIMEOUT 120)
  foreach(_tool debug_draw unit_inspector)
    if(ALAMO_DEV_TOOLS)
      target_sources(alamo_game_dedicated PRIVATE ${_dir}/app/${_tool}.cpp)
    endif()
    add_executable(alamo_game_${_tool}_tests ${_dir}/tests/test_${_tool}.cpp ${_dir}/app/${_tool}.cpp)
    target_link_libraries(alamo_game_${_tool}_tests PRIVATE alamo_core alamo_game_core alamo_render_sim alamo_ui_hud alamo_engine_flags alamo_test_support)
    add_test(NAME alamo_game_${_tool}_tests COMMAND alamo_game_${_tool}_tests)
  endforeach()

  if(ALAMO_DEV_TOOLS)
    target_sources(alamo_game PRIVATE ${_dir}/app/visual_timeline.cpp)
    add_executable(alamo_game_visual_timeline_tests ${_dir}/app/visual_timeline.cpp ${_dir}/tests/test_visual_timeline.cpp)
    target_link_libraries(alamo_game_visual_timeline_tests PRIVATE alamo_core alamo_ui_hud alamo_engine_flags alamo_test_support)
    add_test(NAME alamo_game_visual_timeline_tests COMMAND alamo_game_visual_timeline_tests)
  endif()

  add_executable(alamo_game_console_tests ${_dir}/app/console.cpp ${_dir}/tests/test_console.cpp)
  target_link_libraries(alamo_game_console_tests PRIVATE alamo_core alamo_ui_hud alamo_engine_flags alamo_test_support)
  add_test(NAME alamo_game_console_tests COMMAND alamo_game_console_tests)

  # Frame-time overlay, per-mode frame/GPU reporting, hitch analysis, live capture, and Perfetto trace export (headless).
  add_executable(alamo_game_frame_overlay_tests ${_dir}/tests/test_frame_overlay.cpp ${_dir}/app/frame_overlay.cpp ${_dir}/app/frame_stats.cpp ${_dir}/app/overlay_anchor.cpp)
  target_link_libraries(alamo_game_frame_overlay_tests PRIVATE alamo_core alamo_ui_hud alamo_engine_flags alamo_test_support)
  add_test(NAME alamo_game_frame_overlay_tests COMMAND alamo_game_frame_overlay_tests)
  set_tests_properties(alamo_game_frame_overlay_tests PROPERTIES TIMEOUT 60)
  # [port] video options helpers (game_display.cpp): mode list text, selection, options file, detail options mapping.
  add_executable(alamo_game_display_tests ${_dir}/tests/test_game_display.cpp ${_dir}/app/game_display.cpp ${_dir}/app/video_options.cpp ${_dir}/app/options_pages.cpp ${_dir}/app/overlay_anchor.cpp)
  target_link_libraries(alamo_game_display_tests PRIVATE alamo_core alamo_game_core alamo_render_sim alamo_ui_hud alamo_engine_flags alamo_test_support)
  if(WIN32)
    target_link_libraries(alamo_game_display_tests PRIVATE user32)
  endif()
  add_test(NAME alamo_game_display_tests COMMAND alamo_game_display_tests)
  # Smoke tests (need ALAMO_FOC_DATA; exit 0 "skipped" without it): scripted input through the real menus, PNGs to
  # <build>/smoke_out (Int-final: one folder per build, so the three compilers' runs never overwrite each other), per-tick
  # CRC of the run == a fresh presentation-off replay of its command stream, 0 validation messages.
  # the run's CRC log, command recording and screenshots are not compared across commits (game data; no stored .crc /
  # .rec / baseline PNGs). compare_smoke.cmake still compares
  # two logs of one build (the screens run against the campaign run; -DHEADLESS for checkpoint logs).
  set(_smoke_headless "")
  if(TARGET alamo_headless)
    set(_smoke_headless -DHEADLESS=$<TARGET_FILE:alamo_headless>)
  endif()
  set(_smoke_out ${CMAKE_BINARY_DIR}/smoke_out)
  file(MAKE_DIRECTORY ${_smoke_out})
  # cu8g t02 (2026-11-08): the land smoke runs seed 2. With the map-load environment pick (one synced draw on its 2-environment
  # map, legacy docs/re/CU8G_T02_ENV_PICK_RE.md) seed 1's AI retreats before the forces meet; seeds 2-5 all reach combat.
  # cu8i t02 (2026-11-08): seed 3. With the FormationClass ctor draws (one per land formation and the Load_Map-tail pass)
  # seeds 1, 2 and 6 retreat before the forces meet; seeds 3-5 reach combat.
  # s78n t20 batch A (2026-11-10): seed 2. With the destination check, Path Around detours and the walked StoppedVsStopped
  # resolution (MOVEMENT 4.3.1 / 1.5.1 / 5.4.3) the enemy squads' moves differ: on seeds 1, 3, 5 and 6 the scripted attackers
  # chase them and the first death comes after the "land forces engage" step has timed out (the battle ends by retreat
  # first); seeds 2 and 4 reach combat in time (first deaths before tick 1400).
  foreach(_k skirmish campaign land)
    set(_seed_args "")
    if(_k STREQUAL "land")
      set(_seed_args --seed 2)
    endif()
    add_test(NAME alamo_game_smoke_${_k} COMMAND alamo_game --smoke ${_k} --hidden --audio null ${_seed_args} --png-dir ${_smoke_out})
    set_tests_properties(alamo_game_smoke_${_k} PROPERTIES TIMEOUT 1800 FIXTURES_SETUP alamo_game_smoke_${_k}_run)
    # #2199: the same run under the slow validation checks (dev.cmd suite validation).
    foreach(_variant sync gpu)
      set(_validation_out ${_smoke_out}/validation_${_variant})
      file(MAKE_DIRECTORY ${_validation_out})
      set(_name alamo_game_validation_${_variant}_${_k})
      add_test(NAME ${_name} COMMAND alamo_game --smoke ${_k} --hidden --audio null ${_seed_args} --png-dir ${_validation_out})
      alamo_set_validation_env(${_name} ${_variant})
      set_tests_properties(${_name} PROPERTIES TIMEOUT 3600 FAIL_REGULAR_EXPRESSION "validation: off")
      alamo_label_slow(${_name})
    endforeach()
  endforeach()
  if(ALAMO_DEV_TOOLS)
    set(_tools_out ${_smoke_out}/tools)
    file(MAKE_DIRECTORY ${_tools_out})
    add_test(NAME alamo_game_smoke_tools COMMAND alamo_game --smoke skirmish --hidden --audio null --png-dir ${_tools_out}
             --developer --console-command "log ai debug" --console-command "overlay on" --console-command "inspect on"
             --console-command "draw_paths on" --console-command "draw_targets on" --console-command "draw_ranges on"
             --console-command "draw_slots on" --console-command "draw_fog on")
    set_tests_properties(alamo_game_smoke_tools PROPERTIES TIMEOUT 1800 FIXTURES_SETUP alamo_game_smoke_tools_run)
    add_test(NAME alamo_game_smoke_tools_golden
             COMMAND ${CMAKE_COMMAND} -DACTUAL=${_tools_out}/game_smoke_skirmish
                     -DGOLDEN=${_smoke_out}/game_smoke_skirmish ${_smoke_headless}
                     -P ${PROJECT_SOURCE_DIR}/engine/apps/game/compare_smoke.cmake)
    set_tests_properties(alamo_game_smoke_tools_golden PROPERTIES TIMEOUT 120
                         FIXTURES_REQUIRED "alamo_game_smoke_tools_run;alamo_game_smoke_skirmish_run")
    alamo_label_slow(alamo_game_smoke_tools alamo_game_smoke_tools_golden)
  endif()
  # the space skirmish smoke as the Empire (faction row 1): its buy list has no corvette the smoke names, so it buys the
  # list's first unlocked row, the Executor, whose hull fills the view; the ground move must still find open space.
  set(_empire_out ${_smoke_out}/empire)
  file(MAKE_DIRECTORY ${_empire_out})
  add_test(NAME alamo_game_smoke_skirmish_empire COMMAND alamo_game --smoke skirmish --hidden --audio null --png-dir ${_empire_out})
  set_tests_properties(alamo_game_smoke_skirmish_empire PROPERTIES TIMEOUT 1800 ENVIRONMENT "ALAMO_SMOKE_SKIRMISH_FACTION=1")
  # the campaign smoke with the per-screen shots (victory, unit tooltip, video dialog: game_campaign_screen_*.png in
  # smoke_out/screens) and pseudo-localized text. Nothing reads the PNGs: look at them for overflow. Its CRC log and command
  # recording must equal the normal campaign run's (the text and the screens never reach the sim).
  set(_screens_out ${_smoke_out}/screens)
  file(MAKE_DIRECTORY ${_screens_out})
  add_test(NAME alamo_game_smoke_screens COMMAND alamo_game --smoke campaign --hidden --audio null --png-dir ${_screens_out})
  set_tests_properties(alamo_game_smoke_screens PROPERTIES TIMEOUT 1800 FIXTURES_SETUP alamo_game_smoke_screens_run
                       ENVIRONMENT "ALAMO_SMOKE_SCREENS=1;ALAMO_PSEUDO_LOC=1")
  add_test(NAME alamo_game_smoke_screens_golden
           COMMAND ${CMAKE_COMMAND} -DACTUAL=${_screens_out}/game_smoke_campaign
                   -DGOLDEN=${_smoke_out}/game_smoke_campaign ${_smoke_headless}
                   -P ${PROJECT_SOURCE_DIR}/engine/apps/game/compare_smoke.cmake)
  set_tests_properties(alamo_game_smoke_screens_golden PROPERTIES TIMEOUT 120
                       FIXTURES_REQUIRED "alamo_game_smoke_screens_run;alamo_game_smoke_campaign_run")
  # N1 follow-up t01: the save / load menus driven like a player (app_script_saveload.cpp): Save with a typed name, the
  # overwrite and delete questions (No / Yes), Load from the in-game menu and from the main menu (tick + state CRC == the
  # save's), a save during a battle loaded back into it. PNGs game_smoke_saveload_*.png; its own saves folder (the run
  # replaces only its own three save names there). No golden: the .rec holds the loaded save's digest, which covers the
  # save's wall-clock time (the .crc matched across MSVC / clang); the checks are the smoke's own plus presentation on/off.
  add_test(NAME alamo_game_smoke_saveload COMMAND alamo_game --smoke saveload --hidden --audio null --png-dir ${_smoke_out}
                                                 --saves-dir ${_smoke_out}/saveload_saves)
  set_tests_properties(alamo_game_smoke_saveload PROPERTIES TIMEOUT 1800 FIXTURES_SETUP alamo_game_smoke_saveload_run)
  # #2046: a Galactic Conquest on the dedicated sim thread driven through the App (app_script_dedicated.cpp): start, the
  # galaxy ticking on the owner, pause / resume, the holocron, Save and Load on a dedicated host, a Load from the main menu, a fought space skirmish and a shutdown
  # with the session live. PNGs game_smoke_dedicated_*.png; its own saves folder.
  add_test(NAME alamo_game_smoke_dedicated COMMAND alamo_game --smoke dedicated --hidden --audio null --png-dir ${_smoke_out}
                                                  --saves-dir ${_smoke_out}/dedicated_saves)
  set_tests_properties(alamo_game_smoke_dedicated PROPERTIES TIMEOUT 1800)
  # #2286: the saveload smoke's battle saves (one taken in the battle, [AutoSave]) loaded on the dedicated sim thread.
  add_test(NAME alamo_game_smoke_battle_saves COMMAND alamo_game --smoke dedicated --hidden --audio null --png-dir ${_smoke_out}
                                                     --saves-dir ${_smoke_out}/saveload_saves)
  set_tests_properties(alamo_game_smoke_battle_saves PROPERTIES TIMEOUT 1800 ENVIRONMENT "ALAMO_SMOKE_BATTLE_SAVES=1"
                       FIXTURES_REQUIRED alamo_game_smoke_saveload_run)
  # #1961 / #1963: the GPU device lost (--inject-device-lost) on the main menu, the galactic map (inline and on the
  # dedicated sim thread) and in a space battle: exit code, report, and a recovery save that loads and ticks on.
  add_executable(alamo_game_device_loss_tests ${_dir}/tests/test_device_loss.cpp)
  target_link_libraries(alamo_game_device_loss_tests PRIVATE alamo_core alamo_game_core alamo_test_support)
  foreach(_case menu galactic battle dedicated)
    add_test(NAME alamo_game_smoke_device_lost_${_case}
             COMMAND alamo_game_device_loss_tests $<TARGET_FILE:alamo_game> ${_smoke_out}/device_lost ${_case})
    set_tests_properties(alamo_game_smoke_device_lost_${_case} PROPERTIES TIMEOUT 600)
  endforeach()
  # BM2a: the benchmark mode on the saveload smoke's saves (bench_check.cmake; skipped without them): fixed frames from the
  # battle save and from the galactic save, each twice (same CRC log, identical PNGs); real time from the galactic save
  # twice (frame times reported, same CRC log). BM2b: fixed frames with TAA (bm-high at 640x360) from the battle save, the
  # second run forcing every 3rd settled frame to be redrawn: still identical PNGs (the redraws leave the TAA history).
  set(_bench_out ${_smoke_out}/bench)
  file(MAKE_DIRECTORY ${_bench_out})
  if(ALAMO_BENCH_PYTHON)
    add_test(NAME alamo_game_bench_live_space
             COMMAND ${ALAMO_BENCH_PYTHON} -B -I ${PROJECT_SOURCE_DIR}/tools/benchmark/test_space_reference.py
                     --replay $<TARGET_FILE:alamo_game> ${_bench_out}/live_space)
    set_tests_properties(alamo_game_bench_live_space PROPERTIES TIMEOUT 600)
    alamo_label_slow(alamo_game_bench_live_space)
  endif()
  foreach(_case fixed:smoke_battle:fixed:0 fixed_galactic:smoke_main:fixed:0 realtime:smoke_main:realtime:0
                fixed_taa:smoke_battle:fixed:1)
    string(REPLACE ":" ";" _parts ${_case})
    list(GET _parts 0 _name)
    list(GET _parts 1 _save)
    list(GET _parts 2 _m)
    list(GET _parts 3 _taa)
    add_test(NAME alamo_game_bench_${_name}
             COMMAND ${CMAKE_COMMAND} -DGAME=$<TARGET_FILE:alamo_game> -DSAVE=${_smoke_out}/saveload_saves/${_save}.alsv
                     -DOUT=${_bench_out}/${_name} -DMODE=${_m} -DTAA=${_taa} -P ${PROJECT_SOURCE_DIR}/engine/apps/game/bench_check.cmake)
    set_tests_properties(alamo_game_bench_${_name} PROPERTIES TIMEOUT 1200 FIXTURES_REQUIRED alamo_game_smoke_saveload_run)
  endforeach()
  alamo_label_slow(alamo_game_smoke_skirmish alamo_game_smoke_skirmish_empire alamo_game_smoke_campaign alamo_game_smoke_land alamo_game_smoke_screens
                   alamo_game_smoke_screens_golden alamo_game_smoke_saveload alamo_game_bench_fixed alamo_game_bench_fixed_galactic
                   alamo_game_bench_realtime alamo_game_bench_fixed_taa)
  # bm2: a scenario made with --bench-make from the battle save and the test recipe (testdata/bench_orbit.abench: fixed
  # frames, a camera path anchored on the start view), then run twice with --bench-scenario: the fingerprint matches, GPU
  # timer scopes are reported, the two runs' PNGs are identical and the camera moved; a changed pinned file is refused
  # (bench_scenario_check.cmake; skipped without the save).
  add_test(NAME alamo_game_bench_scenario
           COMMAND ${CMAKE_COMMAND} -DGAME=$<TARGET_FILE:alamo_game> -DSAVE=${_smoke_out}/saveload_saves/smoke_battle.alsv
                   -DRECIPE=${_dir}/testdata/bench_orbit.abench -DOUT=${_bench_out}/scenario
                   -P ${PROJECT_SOURCE_DIR}/engine/apps/game/bench_scenario_check.cmake)
  set_tests_properties(alamo_game_bench_scenario PROPERTIES TIMEOUT 1800 FIXTURES_REQUIRED alamo_game_smoke_saveload_run)
  alamo_label_slow(alamo_game_bench_scenario)
  # the same on a TAA recipe (testdata/bench_orbit_taa.abench: bm-high, run at 640x360; run b redraws every 3rd
  # settled frame): a fixed-frames scenario with TAA gives identical PNGs in both runs (bench_scenario_check.cmake -DTAA=1).
  add_test(NAME alamo_game_bench_scenario_taa
           COMMAND ${CMAKE_COMMAND} -DGAME=$<TARGET_FILE:alamo_game> -DSAVE=${_smoke_out}/saveload_saves/smoke_battle.alsv
                   -DRECIPE=${_dir}/testdata/bench_orbit_taa.abench -DOUT=${_bench_out}/scenario_taa -DTAA=1
                   -P ${PROJECT_SOURCE_DIR}/engine/apps/game/bench_scenario_check.cmake)
  set_tests_properties(alamo_game_bench_scenario_taa PROPERTIES TIMEOUT 1800 FIXTURES_REQUIRED alamo_game_smoke_saveload_run)
  alamo_label_slow(alamo_game_bench_scenario_taa)
  # bm3: the committed rendered scenes (tests/benchmark/*.abench with `host game`): each runs 120 ticks hidden and its fingerprint
  # matches (bench_scene_check.cmake; skipped without ALAMO_FOC_DATA). One entry per scene, each with its own output folder.
  # the scene is the one made from its recipe for this build (fixture alamo_bench_scenario_<scene>, engine/apps).
  foreach(_scene space_battle_game nebula_battle water_battle)
    if(EXISTS ${PROJECT_SOURCE_DIR}/tests/benchmark/${_scene}.abench)
      add_test(NAME alamo_game_bench_scene_${_scene}
               COMMAND ${CMAKE_COMMAND} -DGAME=$<TARGET_FILE:alamo_game> -DSCENE=${CMAKE_BINARY_DIR}/bench_scenarios/${_scene}.abench
                       -DOUT=${CMAKE_BINARY_DIR}/smoke_out/bench/scene_${_scene} -P ${PROJECT_SOURCE_DIR}/engine/apps/game/bench_scene_check.cmake)
      set_tests_properties(alamo_game_bench_scene_${_scene} PROPERTIES TIMEOUT 600 FIXTURES_REQUIRED alamo_bench_scenario_${_scene})
      alamo_label_slow(alamo_game_bench_scene_${_scene})
    endif()
  endforeach()
  # bm2 (no data, no window): BM1's headless scenario is refused with the reason (its save is an alamo_headless harness
  # session, not an alamo_game session) before anything loads.
  add_test(NAME alamo_game_bench_scenario_headless
           COMMAND alamo_game --hidden --bench-scenario ${PROJECT_SOURCE_DIR}/tests/benchmark/space_battle.abench)
  set_tests_properties(alamo_game_bench_scenario_headless PROPERTIES TIMEOUT 60
                       PASS_REGULAR_EXPRESSION "space_battle.abench is an alamo_headless scenario \\(host headless\\)")
  # #2366: concurrent game swapchains can exhaust the driver at startup. Keep CPU tests parallel.
  get_property(_tests DIRECTORY PROPERTY TESTS)
  foreach(_test IN LISTS _tests)
    if(_test MATCHES "^alamo_game_(smoke|bench|validation)_" AND NOT _test MATCHES "(_golden|_headless)$")
      set_property(TEST ${_test} PROPERTY RESOURCE_GROUPS "game:1")
    endif()
  endforeach()
  alamo_register_deferred_pch_targets(alamo_game alamo_game_display_tests)
endfunction()
cmake_language(DEFER DIRECTORY ${PROJECT_SOURCE_DIR} CALL alamo_game_add_exe)
