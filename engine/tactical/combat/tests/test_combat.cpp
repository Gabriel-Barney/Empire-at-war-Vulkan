// test_combat: main() (tests live in the topic files, shared code in test_combat_common.hpp).
#include "test_combat_common.hpp"

void* operator new(std::size_t n) {
    if (g_count.load(std::memory_order_relaxed)) g_allocs.fetch_add(1, std::memory_order_relaxed);
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main(int argc, char** argv) {
    const char* golden = nullptr;
    const char* write_golden = nullptr;
    bool bench = true;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--golden") && i + 1 < argc) golden = argv[++i];
        else if (!std::strcmp(argv[i], "--write-golden") && i + 1 < argc) write_golden = argv[++i];
        else if (!std::strcmp(argv[i], "--no-bench")) bench = false;
    }
    if (::alamo::test::run_synthetic_part()) {
        test_scan_cadence();
        test_recharge();
        test_inaccuracy_formula();
        test_range_lead_area();
        test_modifier_stacking();
        test_modifier_expiry();
        test_reduce_all_matches();
        test_mod_multiplier();
        test_ability_state_after_load();
        test_priority_sets();
        test_choose_target_hardpoint_by_type();
        test_damage_table();
        test_inaccuracy_system();
        test_straight_ground_test();
        test_targeting_rules();
        test_circular_lead();  // OI tactical
        test_lob_solver();
        test_lob_targeting();
        test_saber_projectile();  // cu8k t01
        test_projectile_coverage();
        test_lob_weapon_flight();
        test_lob_ground_and_expiry();
        test_lob_sticky();
        test_ground_segment();
        test_lob_object_ground_tie();
        test_lob_fuse_rounding();
        test_lob_hardpoint();
        test_lob_save();
        test_turn_toward();  // S9 t05
        test_team_targeting();
        test_gaps_constants();
        test_land_obstacle_and_weapon_index();
        test_s78n_min_range_slot46();  // s78n t02
        test_s78n_can_hit();  // s78n t20 stage A
        test_min_range_hardpoint_of_team_member();
        test_fog_filter();
        test_attack_move_object();
        test_hardpoint_fire_routing();
        test_precise_hit_hook();
        test_take_damage();
        test_shielded_only_when_deployed();  // s78n t26.1
        test_shield_regen_system();
        test_hull_hardpoint_coupling();
        test_corvette_fire_ranges();
        test_approach_to_target_without_hardpoints();
        test_offset_fire_range();
        test_hardpoint_disabled();
        test_station_upgrade_copy();
        test_modifier_cache();
        test_battle(golden, write_golden);
        test_allocations();
        test_save_load();  // N1 stage 2
        test_save_rejects();
        test_stickiness_override();  // cu8f t04a
        test_weather_save();
        test_rocket_spline();  // refixf t01
        test_rocket_leg();
        test_rocket_plans();
        test_rocket_replan();
        test_rocket_flight_system();
        test_weapon_sources();  // S8 t08
        test_hardpoint_state_gate();
        test_weapon_suspend_elapse();  // S7 t15 A2
        test_muzzle_bones();  // S8 t06 B4
        test_own_weapon_targeting_state();  // t12
        test_own_weapon_gate_steps();
        test_hardpoints_fire_while_suspended();
        test_first_service();
        test_own_player_sweep();
        test_garrison_fire_bones();
        test_hardpoint_mode_default();
        test_hardpoint_difficulty_health();  // #434
        test_own_weapon_aim_point();
        test_own_weapon_target_bones();  // S8 t27
        test_fire_at_position();         // S8 t26
        test_targeting_states();         // s78f t03
        test_targeting_t08();            // s78f t08
        test_team_targeting_copy();      // s78f t03
        test_team_handover_and_damage();  // s78g t06
        test_squad_value();               // s78h t03
        test_convert_team();              // s78h t04
        test_convert_victim_test();       // s78n t05
        test_s78n_review_combat();
        test_incognito_targeting();       // s78n t05
        test_hover_raised_melee();        // s78n t20 batch 2
        test_energy_drain_engines();      // cu8f t02
        test_team_container_slot();       // s78h t06
        test_team_head_alone();           // s78i t03
        test_convert_container_unit();    // s78i t04
        test_scan_player_order();         // s78g t04
        test_charge_up_slew();            // s78f t04
        test_space_auto_rotate();        // #1248
        test_space_broadside_offset();   // #1205
        test_hardpoint_aim_target_bones();  // S8 t27
        test_cone_turns_with_unit_turret();  // #1871, #2016
        test_hardpoint_only_unit_turns_to_target();  // #2173
        test_scan_range_query();
        test_current_target_kept();  // #1823
        test_shared_team_target();
        test_hero_clash_parse_and_rules();  // s78n t06
        test_hero_clash_start_rule();
        test_hero_clash_fight();
        test_hero_clash_end_and_save();
        test_hero_clash_pairing();
        test_hero_clash_fire_refused();
        test_hero_clash_conversation();
        test_clash_action_parse();  // mcx4 (lane mcx4-tac2)
        test_clash_action_pick();
        test_clash_attack_action();
        test_clash_move_action();
        test_clash_special_ability_action();
        test_clash_action_end_and_save();
        test_area_immune_faction();  // tru1 t04
        test_area_damage_timing();
        test_fires_forward();         // mcx4 t03
        test_mode_weapon_delay();     // mcx4 t10
        test_deployed_attack_distance();
        test_depleted_shield_increment();
        test_out_of_combat_defense();
        test_projectile_appearance_delay();
        test_out_of_range_mod_values();  // mcx8 t11
        test_weapon_delay_order();       // mcx4 (lane mcx4-tac2)
        test_crouch_move_fire_cone();    // mcx4 (lane mcx4-tac2)
        test_hit_event_travel();         // #367
        test_clip_holds_fire();          // #263
        test_lost_target_no_rescan(); // mcx4 t03
        test_projectile_turn_multiplier();
        test_blast_dropoff();         // mcx4 t03
        test_bomb_fall();             // mcx4 t18
        test_base_shield_state();    // tru1 t02
        test_base_shield_straddle();
        test_base_shield_dome();
        test_base_shield_upgrade_keys();             // tru3 t03
        test_base_shield_straddle_until_removal();  // tru3 t04
        test_ground_detonation_particle();  // tru1 t08
        test_terrain_cover();  // trn1 t01
        test_surface_fx_terrain_modifiers();  // trn1 t02
        test_surface_fx_converted_and_save();
        test_surface_status_icon();
        test_surface_fx_two_instances();
        test_surface_fx_fifth_instance();  // mcx4 t17
        test_ion_stun_water_kill();  // trn1 t04
        test_ion_stun_area_gate();   // trl2 t04
        test_shield_regen_gate();    // cmb3 t07
        test_ion_stun_needs_effect();  // #92
        test_stun_visuals();         // vis1 t08
        test_base_shield_contact();  // vis1 t08
        test_burning_speed_factor();  // trn1 t05
        test_turret_slew();           // r1b t10
        if (bench) bench_modifiers();
    }
    if (::alamo::test::run_retail_part()) {
        test_foc_data();
        test_hero_clash_foc_data();
    }
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("all combat tests passed\n");
    return 0;
}
