// test_ai_galactic: main() (tests live in the topic files, shared code in test_ai_galactic_common.hpp).
#include "alamo/test/runner.hpp"
#include "test_ai_galactic_common.hpp"


ALAMO_TEST_MAIN_ARGS("alamo_ai_galactic_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // keep the progress lines when a test crashes
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--write-golden") == 0) g_write_golden = true;
        if (std::strcmp(argv[i], "--golden-out") == 0 && i + 1 < argc) {  // wr1 t05
            g_write_golden = true;
            g_golden_out = argv[++i];
        }
    }
    if (g_write_golden && g_golden_out.empty()) {
        std::printf("%s: --regen / --write-golden needs --golden-out DIR (wr1 t07: no stored goldens in the source tree)\n", "alamo_ai_galactic_tests");
        return 2;
    }
    if (::alamo::test::run_synthetic_part()) {
        test_cadence();
        test_goal_pass_cadence();  // a2m r2
        test_goal_quota_players();  // bkx1 t01
        test_goal_target_walk_order();  // gai3 t06
        test_goal_like_sets();          // aitac t04
        test_desire_and_hysteresis();
        test_goal_reservations();
        test_queue_slot_lifetime();
        test_queue_slots_positional();  // #196
        test_queue_slot_hole_save();    // #196
        test_goal_batched_values();
        test_goal_resolved_functions();  // sp4a (S7)
        test_goal_batched_accept();  // OPT2 t10
        test_plan_pick_and_solver();
        test_definitions_and_templates();
        test_budget_membership();  // q6 contrast/budget (§9.5)
        test_contrast_rules();     // q6 contrast/budget (§9.8)
        test_plan_load_parallel();
        test_plan_load_parallel_host_calls();       // #2037
        test_plan_load_sees_session_global_values();  // #2037
        test_galaxy_meta_gen_unique_per_campaign();   // #2038
        test_plan_prebuild();
        test_free_store_lc();
        test_synthetic_campaign();
        test_script_evaluator_ai_target();
        test_path_finder_world();
        test_galactic_clock_phase();  // a2m r4
        test_sim_hooks();
        test_starbase_force_split();
        test_leaf_cache();
        test_force_members();
        test_home_planet();
        test_token_registry();  // mcx0 t05
        test_escort_flag();
        test_category_masks_from_enum_files();  // A2k t06
        test_type_info_mod_categories();        // A2k t06
        test_parity_rules();
        test_free_store_supply();
        test_ai_clock_precision();
        test_stage_and_setup_a();
        test_null_stage_and_plain_produce();
        test_plan_target_wrapper();  // gai1 t05
        test_collect_all_free_units_galactic();  // #81
        test_plain_produce_hands_back();
        test_move_to_fleet_object();
        test_move_to_space_conflict();
        test_move_to_fleet_save();  // #432
        test_fleet_object_reelection();
        test_produce_force_stage_launch();
        test_land_units_owner_rule();
        test_no_units_remaining_counted_entries();
        test_ended_production_cancel();  // a2m r2
        test_find_all_objects_empty_types();  // tst2 t01
        test_structure_eta_queue_wait();  // a2m r2
        test_production_disabled_and_delivery();
        test_magic_spawn_hero_veto();         // gai1 t01
        test_magic_spawn_required_veto();     // gai1 t01
        test_magic_spawn_hyperspace_veto();   // gai1 t01
        test_magic_spawn_space_model_info();  // gai1 t01
        test_ground_structure_slots();
        test_fleet_distance_tokens();
        test_has_tech_to_produce();
        test_distance_to_nearest_friendly();
        test_explicit_base_teams();
        test_average_base_and_is_building_tokens();  // #692
        test_isconnectedto_trade_route_attenuation();  // #436
        test_anti_stealth_effectiveness();  // #245
        test_connectivity_tokens();
        test_budget_fraction_before_init();
        test_production_unbuildable();
        test_goal_time_drop();
        test_goal_allowed_time_base();  // A2f t09
        test_btime_none_speed_factor();    // a2g t03
        test_goal_nominal_time_resolve();  // a2g t05 (a)
        test_goal_resolve_time_ok();       // a2g t05 (b)
        test_goal_old_candidate_reaccept();  // skai t17
        test_galactic_old_candidate_reaccept();  // #200 (a)
        test_galactic_task_force_creation();     // #200 (b)
        test_active_goals_category();      // a2g F1
        test_maintenance_tokens();         // a2h t03
        test_force_maintenance_tokens();   // a2i t04
        test_budget_fraction_to_build();   // a2h t07
        test_budget_fraction_in_progress();  // a2i t06
        test_budget_reset_on_template_switch();  // a2g F2
        test_free_store_path_rules();
        test_free_store_world();
        test_target_applies_owner_bits();    // gai1 t02
        test_target_applies_allied_owner();  // gai1 t02
        test_target_search_after_perception();
        test_target_applies_revealed();      // gai1 t02
        test_target_applies_contested();     // gai1 t02
        test_prefer_ground_auto_land();  // cu8f t04b
        test_underworld_special();
        test_save_synthetic();
        test_planet_type_is_type();
        test_player_conflict_tokens();   // q6 t03
        test_budget_allocation_token();  // q6 t03
        test_story_trigger_token();      // storyb t10
        test_campaign_hint_tokens();     // #244
        test_mcx8_t07_tokens();          // mcx8 t07
        test_game_timeline_token();      // #243
        test_loaded_category_enum();     // q6 t03
        test_ai_type_switch();
        test_status_hash_covers_move_to();  // #119
        test_lua_clock_float_multiply();     // #242
        test_lost_members_survive_save();  // #122
        test_token_resolver_multiple_equation_sets();  // #2269
        test_plan_runtime_staged_cap();                // #2269
    }
#ifdef ALAMO_AI_HAVE_VFS
    if (::alamo::test::run_retail_part()) {
        test_foc_data();
        test_save_foc();
    }
#endif
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
