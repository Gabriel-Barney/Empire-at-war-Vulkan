# S8 - combat & modifiers (legacy docs/re/TACTICAL_COMBAT.md sections 2-4): targeting, weapons, projectiles,
# damage, ModifierSet + Mod_Multiplier with a per-tick cache. Built on the S6 tree (alamo_tactical);
# the table loaders read engine/data (GameConstants, XML) and engine/objects (enum converters).
if(NOT TARGET alamo_objects OR NOT TARGET alamo_data)
  message(STATUS "alamo_tactical_combat skipped: needs the objects and data modules")
  return()
endif()

add_library(alamo_tactical_combat STATIC
  src/modifiers.cpp
  src/formulas.cpp
  src/tables.cpp
  src/combat_system.cpp
  src/combat_system_aim.cpp
  src/combat_system_targeting.cpp
  src/combat_system_weapons.cpp
  src/combat_system_hits.cpp
  src/combat_system_damage.cpp
  src/combat_system_projectiles.cpp
  src/combat_system_tick.cpp
  src/combat_system_accessors.cpp
  src/combat_system_hash.cpp
  src/weather.cpp  # L1 systems
  src/combat_save.cpp  # N1 stage 2: CombatSystem / ModifierSet / WeatherSystem write + read
  src/rocket.cpp  # ROCKET / MPTL_ROCKET spline flight
  src/hero_clash.cpp  # HEROCLASH.XML + the land hero-clash manager
  src/base_shield.cpp  # BASE_SHIELD / AFFECTED_BY_SHIELD, the dome, Take_Damage step 15a
  src/surface_fx.cpp  # terrain cover, SurfaceFX terrain modifiers
)
add_library(alamo::tactical_combat ALIAS alamo_tactical_combat)
target_include_directories(alamo_tactical_combat PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_tactical_combat PUBLIC alamo_tactical alamo_core alamo_engine_flags PRIVATE alamo_data alamo_objects)

# Tests: hand-computed formulas, modifier stacking, priority sets, a scripted 2-sided space battle
# (CRC log identical for 1/4/N threads; golden file written by MSVC), per-tick
# allocation count, modifier-aggregation micro-benchmark (printed). Data checks use ALAMO_FOC_DATA.
# Regenerate the golden: alamo_tactical_combat_tests --write-golden <file>.
add_executable(alamo_tactical_combat_tests tests/test_combat.cpp
  tests/test_combat_rules_and_targeting.cpp
  tests/test_combat_hardpoints_and_projectiles.cpp
  tests/test_combat_teams_and_hero_clash.cpp
  tests/test_combat_tru1.cpp  # tru1 lane A
  tests/test_combat_mcx4.cpp  # mcx4 honour gaps
  tests/test_combat_clash_actions.cpp  # the action-driven hero clash runner
  tests/test_combat_trn1.cpp  # trn1 t01 / t02
  tests/test_combat_r1b.cpp  # r1b t10
  tests/test_combat_cmb3.cpp)  # cmb3
target_link_libraries(alamo_tactical_combat_tests PRIVATE alamo_tactical_combat alamo_data alamo_objects alamo_test_support)
# #417: the Unit_Abilities_Data descriptor and the per-unit state builder are the abilities module's
target_link_libraries(alamo_tactical_combat_tests PRIVATE alamo_tactical_abilities)
# FoC data through the VFS (Data\XML lives in Config.meg in the shipped game).
if(TARGET alamo_vfs)
  target_link_libraries(alamo_tactical_combat_tests PRIVATE alamo_vfs)
  target_compile_definitions(alamo_tactical_combat_tests PRIVATE ALAMO_COMBAT_TESTS_HAVE_VFS=1)
endif()
# the LAND_OBSTACLE aim walk against a real PassabilityGrid stamp (movement/ is configured before combat/).
if(TARGET alamo_tactical_movement)
  target_link_libraries(alamo_tactical_combat_tests PRIVATE alamo_tactical_movement)
  target_compile_definitions(alamo_tactical_combat_tests PRIVATE ALAMO_COMBAT_TESTS_HAVE_MOVEMENT=1)
endif()
add_test(NAME alamo_tactical_combat_tests
         COMMAND alamo_tactical_combat_tests)  # no stored reference across commits
set_tests_properties(alamo_tactical_combat_tests PROPERTIES TIMEOUT 300)
