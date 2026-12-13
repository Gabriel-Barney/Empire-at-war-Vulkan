// TacticalAiWorld::Impl save ledger. Read by check_battle_ledger.py only.
// Save order includes the snapshot, script state, counters and versioned tail blocks. The CRC visits
// player state first and includes the private RNG and k_ai only in lane mode. Impl::w keeps the saved
// perception snapshot. Its types and callbacks come from the host during relink.
#pragma once

#define ALAMO_TACTICAL_AI_LEDGER(SAVED, REBUILT, DERIVED, CHECKED) \
    REBUILT(snap_store, "session object stores for lane capture") \
    REBUILT(live_store, "session object stores for lane capture") \
    CHECKED(store, "record handle lookup") \
    REBUILT(types, "session data") \
    REBUILT(files, "session data") \
    SAVED(own_rng, hashed) \
    REBUILT(rng, "bound to the session or lane stream") \
    CHECKED(defs, "session goal and script definitions") \
    REBUILT(eqs, "session data") \
    REBUILT(host, "session callbacks and relink source") \
    SAVED(cfg, hashed) \
    REBUILT(space_categories, "loaded category enum") \
    SAVED(w, unhashed) \
    SAVED(facts, unhashed) \
    DERIVED(lane_in, "events from the current publication") \
    SAVED(prev, unhashed) \
    SAVED(unadmit_pending, unhashed) \
    SAVED(perc, hashed) \
    CHECKED(zones, "static graph for restoring player paths") \
    DERIVED(eq_script_free, "equation lookup cache") \
    SAVED(world, unhashed) \
    REBUILT(story_world, "attached session state") \
    SAVED(bridge, hashed) \
    REBUILT(pipeline, "command dispatch") \
    CHECKED(library, "session plan count and plan indices") \
    SAVED(runtime, unhashed) \
    SAVED(globals, hashed) \
    SAVED(scripts, unhashed) \
    REBUILT(gv_store, "attached session state") \
    DERIVED(gv_view, "global-value snapshot and per-job writes") \
    DERIVED(gv_overlay, "global-value snapshot and per-job writes") \
    DERIVED(gv_out, "global-value snapshot and per-job writes") \
    SAVED(gate, unhashed) \
    SAVED(ai, hashed) \
    SAVED(plans, hashed) \
    SAVED(tfs, hashed) \
    SAVED(statuses, hashed) \
    SAVED(next_plan, unhashed) \
    SAVED(next_tf, unhashed) \
    SAVED(next_status, unhashed) \
    SAVED(current_plan, unhashed) \
    DERIVED(fs_servicing, "current order diagnostics") \
    DERIVED(in_world_order, "current order diagnostics") \
    SAVED(now, unhashed) \
    SAVED(mode_frame, unhashed) \
    DERIVED(log, "diagnostics") \
    DERIVED(errors, "diagnostics") \
    DERIVED(stats, "diagnostics") \
    SAVED(orders, hashed) \
    SAVED(rejected, hashed) \
    DERIVED(eval_count, "diagnostics") \
    DERIVED(guard_diag, "diagnostics") \
    SAVED(pps, hashed) \
    SAVED(next_pp, unhashed) \
    SAVED(pool_reserved, hashed) \
    SAVED(pad_reserved, hashed) \
    SAVED(attack_pos, hashed) \
    SAVED(handle_name_crc, unhashed) \
    DERIVED(relink_types, "read validation state consumed by relink") \
    DERIVED(saved_type_count, "read validation state consumed by relink") \
    DERIVED(saved_types_digest, "read validation state consumed by relink") \
    DERIVED(saved_types_remapped, "read validation state consumed by relink") \
    DERIVED(pp_slice, "current potential plan slice") \
    DERIVED(find_eval_memo, "per-frame evaluation cache") \
    DERIVED(find_eval_memo_frame, "per-frame evaluation cache") \
    DERIVED(type_by_name, "type lookup cache") \
    DERIVED(type_by_name_size, "type lookup cache") \
    DERIVED(team_types, "type lookup cache") \
    DERIVED(etl_eqs, "evaluation text cache") \
    DERIVED(etl_index, "evaluation text cache")
