// tactical::PlayerAi save ledger. Read by check_battle_ledger.py only.
// The CRC counts bonuses and gates path data on paths_built. Only active service snapshots contribute.
// The save also carries the target list, free-store VM, difficulty, flood cache and inputs or results
// needed to resume jobs. The reader stages these before replacing live player state.
#pragma once

#define ALAMO_TACTICAL_PLAYER_AI_LEDGER(SAVED, REBUILT, DERIVED, CHECKED) \
    REBUILT(w, "owning world") \
    CHECKED(player, "free-store VM binding") \
    CHECKED(type, "free-store VM binding") \
    SAVED(difficulty, unhashed) \
    SAVED(ctx, hashed) \
    SAVED(list, unhashed) \
    SAVED(slots, hashed) \
    SAVED(fs, hashed) \
    SAVED(sched, hashed) \
    SAVED(fs_vm, unhashed) \
    SAVED(bonuses, hashed) \
    SAVED(floods, unhashed) \
    DERIVED(contrast_mult, "difficulty adjustment") \
    DERIVED(build_time_mult, "difficulty adjustment") \
    SAVED(pending_units, hashed) \
    SAVED(pending_plans, hashed) \
    SAVED(paths, hashed) \
    SAVED(paths_built, hashed) \
    SAVED(next_recompute, hashed) \
    SAVED(path_job, hashed) \
    SAVED(path_pend, unhashed) \
    DERIVED(pp_cand, "current plan selection") \
    DERIVED(pp_solves, "the save waits for solves and stores results") \
    SAVED(pp_plans, unhashed) \
    SAVED(pp_out, unhashed) \
    DERIVED(pp_out_ready, "restored from the pending flag") \
    DERIVED(pp_job, "the save waits for solves and stores results")
