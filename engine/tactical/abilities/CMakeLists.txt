# S9 - hardpoints & abilities (legacy docs/re/ABILITIES_HARDPOINTS.md): unit-ability info table, records and
# XML parsers, countdowns, command 43/40/57/58 paths, special abilities (tractor, ion, lucky shot,
# concentrate fire, energy weapon, stealth, jamming, laser defense, blaster listeners). Built on
# the S8 CombatSystem (hooks); the XML parsers read engine/objects ability elements.
if(NOT TARGET alamo_tactical_combat OR NOT TARGET alamo_data)
  message(STATUS "alamo_tactical_abilities skipped: needs alamo_tactical_combat and alamo_data")
  return()
endif()

add_library(alamo_tactical_abilities STATIC
  src/ability_types.cpp
  src/ability_data.cpp
  src/unit_ability_desc.cpp  # #417: UnitAbilityDesc, Mod_Multiplier / Mod_Flag rules, the per-unit combat state
  src/countdown.cpp
  src/ability_system.cpp
  src/ability_activation.cpp
  src/ability_special.cpp
  src/ability_api.cpp
  src/ability_hooks.cpp
  src/ability_crc.cpp
  src/ability_behaviors.cpp
  src/ability_clips.cpp
  src/ability_handlers.cpp
  src/ability_deploy_and_lure.cpp
  src/ability_service_and_effects.cpp
  src/class_host.cpp
  src/class_parse.cpp
  src/class_rules.cpp
  src/classes/absorb_blaster.cpp
  src/classes/aimed_shot.cpp
  src/classes/arc_sweep.cpp
  src/classes/base_power.cpp
  src/classes/battlefield_modifier.cpp
  src/classes/berserker.cpp
  src/classes/blast.cpp
  src/classes/buzz_droids.cpp
  src/classes/cable.cpp
  src/classes/cancel_special.cpp
  src/classes/class_tools.cpp
  src/classes/cluster_bomb.cpp
  src/classes/combat_bonus.cpp
  src/classes/concentrate_fire.cpp
  src/classes/corrupt_systems.cpp
  src/classes/creations.cpp
  src/classes/delayed_creation.cpp
  src/classes/drain_life.cpp
  src/classes/earthquake.cpp
  src/classes/eat_attack.cpp
  src/classes/enable_ability.cpp
  src/classes/energy_weapon.cpp
  src/classes/enhance_defense.cpp
  src/classes/find_weakness.cpp
  src/classes/flame_thrower.cpp
  src/classes/force_cloak.cpp
  src/classes/force_confuse.cpp
  src/classes/force_healing.cpp
  src/classes/force_lightning.cpp
  src/classes/force_sight.cpp
  src/classes/force_whirlwind.cpp
  src/classes/garrison_upgrade.cpp
  src/classes/generic_attack.cpp
  src/classes/grenade_attack.cpp
  src/classes/grip.cpp
  src/classes/hack.cpp
  src/classes/infection.cpp
  src/classes/ion_cannon_shot.cpp
  src/classes/laser_defense.cpp
  src/classes/leech_shields.cpp
  src/classes/lucky_shot.cpp
  src/classes/maximum_firepower.cpp
  src/classes/melee.cpp
  src/classes/proximity_mines.cpp
  src/classes/radioactive.cpp
  src/classes/redirect_blaster.cpp
  src/classes/remote_bomb.cpp
  src/classes/repair.cpp
  src/classes/retreat_prevention.cpp
  src/classes/saber_throw.cpp
  src/classes/sensor_jamming.cpp
  src/classes/shield_flare.cpp
  src/classes/slowing_beam.cpp
  src/classes/spawn.cpp
  src/classes/starbase_upgrade.cpp
  src/classes/stealth.cpp
  src/classes/stun_wave.cpp
  src/classes/summon.cpp
  src/classes/super_laser.cpp
  src/classes/tactical_bribe.cpp
  src/classes/team_action.cpp
  src/classes/telekinesis.cpp
  src/classes/toss.cpp
  src/classes/tractor_beam.cpp
  src/classes/vehicle_thief.cpp
  src/classes/victim_group.cpp
  src/classes/waves.cpp
  src/classes/weapon_swap.cpp
  src/classes/weatherproof.cpp
  src/special_weapons.cpp  # L1 systems
  src/space_fields.cpp     # L1 systems
  src/gravity_field.cpp    # GRAVITY_CONTROL_FIELD
  src/ability_save.cpp     # N1 stage 2: AbilitySystem / SpecialWeaponSystem / SpaceFieldIndex write + read
)
add_library(alamo::tactical_abilities ALIAS alamo_tactical_abilities)
target_include_directories(alamo_tactical_abilities PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_tactical_abilities PUBLIC alamo_tactical_combat alamo_tactical alamo_objects alamo_core alamo_engine_flags
                      PRIVATE alamo_data)

# Tests: hand-computed rules (info table, countdown arithmetic, gates, Is_Active squad aggregation,
# Mod_Multiplier, hardpoint draws / Get_Hull / Die order / smoke events, tractor, ion stun, missile
# shield, energy pool, ignition, death projectile, converted decay, lucky shot, stealth, jamming,
# laser defense, opportunity fire), a scripted space battle with abilities and hardpoint kills whose
# CRC log is identical for 1/4/N threads and matches the golden on every compiler, a per-tick
# allocation count, FoC data checks (ALAMO_FOC_DATA). Regenerate: --write-golden <file>.
add_executable(alamo_tactical_abilities_tests tests/test_abilities.cpp
  tests/test_abilities_rules_and_effects.cpp
  tests/test_abilities_battle_and_save.cpp
  tests/test_tru1.cpp tests/test_r3h.cpp tests/test_mcx4.cpp
  tests/test_trl2.cpp  # trl2 t03
  tests/test_cmb3.cpp)  # cmb3
target_include_directories(alamo_tactical_abilities_tests PRIVATE src)  # the class modules' fields
target_link_libraries(alamo_tactical_abilities_tests PRIVATE alamo_tactical_abilities alamo_data alamo_test_support)
# FoC data through the VFS (Data\XML lives in Config.meg in the shipped game).
if(TARGET alamo_vfs)
  target_link_libraries(alamo_tactical_abilities_tests PRIVATE alamo_vfs)
  target_compile_definitions(alamo_tactical_abilities_tests PRIVATE ALAMO_ABILITIES_TESTS_HAVE_VFS=1)
endif()
add_test(NAME alamo_tactical_abilities_tests
         COMMAND alamo_tactical_abilities_tests)  # no stored reference across commits
set_tests_properties(alamo_tactical_abilities_tests PROPERTIES TIMEOUT 300)

# Consolidated unit tests for special-ability classes (on a fake host) and L1 special weapons.
# alamo_tactical_abilities_tests above stays standalone (custom operator new / delete).
add_executable(alamo_tactical_abilities_extra_unit_tests
  tests/test_ability_classes.cpp
  tests/test_automatic_classes.cpp
  tests/test_class_parse.cpp
  tests/test_combat_classes.cpp
  tests/test_created_classes.cpp
  tests/test_weapon_classes.cpp
  tests/test_force_and_melee_classes.cpp
  tests/test_special_weapons.cpp)
target_include_directories(alamo_tactical_abilities_extra_unit_tests PRIVATE src)
target_link_libraries(alamo_tactical_abilities_extra_unit_tests PRIVATE alamo_tactical_abilities alamo_test_runner)

# The special-ability classes, each on a fake host: no ability system.
alamo_add_test_case(alamo_tactical_abilities_extra_unit_tests alamo_tactical_ability_classes_tests)

# L1 systems: special weapons / lobbing superweapons / tactical superweapon (special_weapons.hpp) and the combat
# pieces they use (launch_projectile, the WEAPON_SPECIAL force-1 fog gate). Hand-computed frames.
alamo_add_test_case(alamo_tactical_abilities_extra_unit_tests alamo_tactical_special_weapons_tests)
set_tests_properties(alamo_tactical_special_weapons_tests PROPERTIES TIMEOUT 120)