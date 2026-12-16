// GalacticAiWorld::Impl save ledger. Read by check_battle_ledger.py only.
// The CRC visits players, active records, globals, orders and resolver state. Snapshot inputs,
// VM pools, market caches, counters and potential plans stay save-only. The lost queues are saved
// between ticks and asserted empty at CRC time. cfg.players is rebuilt from the saved player set.
#pragma once

#define ALAMO_GALACTIC_AI_LEDGER(SAVED, REBUILT, DERIVED, CHECKED) \
    CHECKED(sim, "planet count and graph") \
    CHECKED(store, "handle lookup") \
    REBUILT(types, "session bindings") \
    CHECKED(files, "player types and evaluator scripts") \
    REBUILT(rng, "session bindings") \
    CHECKED(defs, "player types and evaluator scripts") \
    REBUILT(eqs, "session bindings") \
    REBUILT(tinfo, "session bindings") \
    REBUILT(sink, "session bindings") \
    REBUILT(cfg, "session settings with players reconstructed from the saved roster") \
    REBUILT(cat_enum, "session bindings") \
    REBUILT(conflicts, "session bindings") \
    SAVED(snap, unhashed) \
    SAVED(perc, unhashed) \
    SAVED(res, hashed) \
    SAVED(perception_frame, unhashed) \
    SAVED(scripts, unhashed) \
    SAVED(markup, hashed) \
    REBUILT(player_hints, "campaign markup") \
    SAVED(world, unhashed) \
    REBUILT(story_table, "attached session state") \
    REBUILT(story_model, "attached session state") \
    REBUILT(story_world, "attached session state") \
    CHECKED(library, "plan count and indices") \
    SAVED(runtime, unhashed) \
    SAVED(globals, hashed) \
    REBUILT(gv_store, "attached session state") \
    SAVED(gate, unhashed) \
    SAVED(ai, hashed) \
    SAVED(plans, hashed) \
    SAVED(tfs, hashed) \
    SAVED(statuses, hashed) \
    SAVED(pps, unhashed) \
    SAVED(builds, hashed) \
    SAVED(pending_builds, hashed) \
    SAVED(planet_queues, hashed) \
    SAVED(delivery_frame, unhashed) \
    SAVED(delivery_reach, unhashed) \
    SAVED(unit_reserved, hashed) \
    SAVED(fs_moves, hashed) \
    DERIVED(fs_unit_batches, "transient free-store unit batch drain queue") \
    SAVED(next_plan, unhashed) \
    SAVED(next_tf, unhashed) \
    SAVED(next_status, unhashed) \
    SAVED(next_pp, unhashed) \
    SAVED(next_build, unhashed) \
    SAVED(next_queue_id, unhashed) \
    SAVED(current_plan, unhashed) \
    SAVED(now, unhashed) \
    SAVED(market_sim_frame, unhashed) \
    REBUILT(type_mask, "loaded categories") \
    DERIVED(log, "diagnostics") \
    DERIVED(errors, "diagnostics") \
    DERIVED(stats, "diagnostics") \
    DERIVED(script_exits_galactic, "script and type caches") \
    DERIVED(team_types, "script and type caches") \
    DERIVED(eval_count, "diagnostics") \
    DERIVED(eval_batched, "diagnostics") \
    DERIVED(eq_concurrent, "equation properties") \
    DERIVED(eq_random_free, "equation properties") \
    DERIVED(eval_stat_slots, "diagnostics") \
    SAVED(orders, hashed) \
    SAVED(rejected, unhashed) \
    REBUILT(income_hook, "simulation listeners and lifetime token") \
    REBUILT(credit_hook, "simulation listeners and lifetime token") \
    REBUILT(alive, "simulation listeners and lifetime token") \
    CHECKED(lua_state, "VM image policy") \
    DERIVED(target_memo, "perception caches") \
    DERIVED(find_target_memo, "perception caches") \
    DERIVED(unit_loc_memo, "unit location cache") \
    DERIVED(pp_scratch, "potential-plan scratch and query scan") \
    DERIVED(node_rank, "map and path caches") \
    DERIVED(stage_adj, "map and path caches") \
    SAVED(reclaim, unhashed) \
    SAVED(lost_tfs, unhashed) \
    SAVED(lost_members, unhashed) \
    DERIVED(planet_zoff, "map and path caches") \
    DERIVED(activate_filter, "current activation filter")
