// ai::PlayerAi save ledger. Read by check_battle_ledger.py only.
// Only the context participates in the player CRC. The save also carries the roster, VM,
// known objects, bonuses and path caches. A changed type or difficulty constructs a fresh player.
#pragma once

#define ALAMO_GALACTIC_PLAYER_AI_LEDGER(SAVED, REBUILT, DERIVED, CHECKED) \
    REBUILT(w, "owning world") \
    CHECKED(player, "free-store VM binding") \
    SAVED(type, unhashed) \
    SAVED(difficulty, unhashed) \
    DERIVED(contrast_mult, "difficulty adjustment") \
    SAVED(ctx, hashed) \
    SAVED(fs_vm, unhashed) \
    SAVED(known, unhashed) \
    SAVED(bonuses, unhashed) \
    SAVED(paths, unhashed) \
    SAVED(sources, unhashed) \
    SAVED(stage_lists, unhashed) \
    DERIVED(in_slice, "current proposal slice") \
    DERIVED(slice_view, "current proposal slice")
