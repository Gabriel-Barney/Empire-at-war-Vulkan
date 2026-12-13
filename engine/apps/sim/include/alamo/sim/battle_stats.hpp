#pragma once

#include <cstdint>
#include <vector>

#include "alamo/core/galaxy.hpp"

namespace alamo::sim {

struct BattleStats {
    uint32_t frames = 0, spawned = 0, reinforcements = 0, deaths = 0, orders = 0;
    uint64_t shots = 0, hits = 0;
    // S10-int
    uint32_t containers = 0, ability_events = 0, activations = 0, ability_commands = 0, hardpoints_destroyed = 0;
    uint32_t particles = 0, props = 0, death_clones = 0, smoke = 0, dummies = 0, anim_plays = 0;
    uint32_t death_clones_removed = 0;  // clone objects removed by their death plan (at once included)
    // t50 (land skirmish): pads of the two slots, pads that started built, structures started on a pad during the battle.
    uint32_t skirmish_pads = 0, skirmish_prebuilt = 0, pad_builds = 0;
    uint32_t pad_restored = 0;  // §9.4 persisted pad children recreated at setup
    uint32_t pad_preplaced = 0;  // #334 t03: campaign pads that built their map's pre-placed type at setup (not saved)
    // s78n t20 (skirmish, SKIRMISH_SETUP §2.2; not saved): per side, its spawn-point marker (when one was found) and where its
    // first start-force unit was placed.
    // per side, 8 = TacticalBattle::kMaxSides.
    bool skirmish_marked[8] = {}, start_placed[8] = {};
    Vec3 skirmish_marker[8] = {}, first_start[8] = {};
    // the campaign space fleet placement (objects placed, their adopt draws), the vf82 pass's TEAM-container lock
    // adopt draws, the arrivals started and the arrival ends that registered a new coordinator.
    uint32_t fleet_placed = 0, fleet_adopts = 0, fleet_lock_adopts = 0, fleet_arrivals = 0, fleet_arrival_ends = 0;
    // s78n t20 stage A (land attack blocks; not saved): approaches re-issued by the 30-frame checks, land stops, and
    // re-approaches skipped because their goal was where the mover stood (not retail, dropped - always 0).
    uint32_t attack_reissues = 0, attack_land_stops = 0, attack_reissue_skips = 0;
    uint32_t attack_plan_retries = 0;  // land attack plans that failed and were stamped for the 60-frame retry
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 C 3): blocks dropped after arrival on a hidden / stealthed target
    uint32_t attack_unseen_drops = 0;
    // cmb1 t01 (land Auto_Engage, LandFormationRecord; not saved): auto attack blocks pushed and popped (the order resumed)
    uint32_t land_auto_pushes = 0, land_auto_pops = 0, land_waypoint_pops = 0, land_guard_pops = 0;
    uint32_t land_pop_waits = 0;  // #510: object-block Pops that waited (state 6) before the re-plan
    // #574 (0x392600's tactical branch [H]; not saved): Bounty_On_Faction payments on kills and the credits they paid
    uint32_t bounties = 0;
    int64_t bounty_credits = 0;
    // #1150 (player +0x454 [H]: zeroed at the land / space battle start, added to by 0x392600's tactical payout): the
    // credits paid to each player (index = player id) in this battle, the battle-end dialog's "Salvage collected"
    std::vector<int64_t> bounty_by_player;
    uint32_t land_pop_signals = 0;  // #491: signal 0x2a raised by a Pop of a block with 0x40 (per member; not saved)
    uint32_t land_pop_facings = 0;  // #491: members whose orientation a Pop set from locomotor vf +0x1e8 (not saved)
    uint32_t land_step10_pushes = 0;  // MovingVsStopped step 10 attack blocks issued (not saved)
    // cmb1 t04 (land guard follow; not saved): re-plans while moving (D > R), arrived re-checks that re-planned (0x410a60),
    // re-plans toward the last-observed point and position guards made (C 3)
    uint32_t guard_repaths = 0, guard_rechecks = 0, guard_unseen_plans = 0, guard_unseen_drops = 0;
};

// map1 (REMAINING_GAPS §3.1 - §3.2, Q6_T30): what the battle's map load did with the .ted placements, for the every-map
// test and diagnostics. Presentation of the setup only: not saved, not hashed.
struct MapLoadStats {
    uint32_t placements = 0;        // .ted placements before the prepass
    uint32_t base_level_drops = 0;  // §3.1 item 3: mini 0x0B above the battle's base level
    uint32_t owner_drops = 0;       // §3.1 item 2: an owner id without a player
    uint32_t discards = 0;          // §3.1 item 4: the branched-map discard
    uint32_t unknown_types = 0;     // kept placements whose type is not in the data (and not a start marker by name)
    uint32_t spawn_tables = 0, spawn_table_picks = 0;  // §3.1 item 5: Map_Load_Spawn_Table placeholders, picks spawned
    uint32_t companies = 0, company_members = 0;        // company placements expanded, members created
    uint32_t hangar_off = 0;        // SPAWN_SQUADRON placements with mini 0x29 = 0 (no Starting_Spawned_Units)
    uint32_t extra_behaviors = 0;   // 0x4B7 behaviours attached
    uint32_t marker_names = 0;      // placements with a non-empty 0x46E marker name kept (the object has MARKER)
    uint32_t marker_names_skipped = 0;  // #70 t08: 0x46E names on objects without MARKER (retail reads none)
    uint32_t hints_skipped = 0;
    uint32_t decorations = 0;
    uint32_t neutral_teams = 0;
    uint32_t ttm_draws = 0;  // #498: TERRAIN_TEXTURE_MODIFICATION stamp draws at the map load (0x624310 -> 0x1341e0)
    uint32_t sky_domes = 0;  // environment sky dome objects (STORYB_T16_SKY_DOME)  // TEAM containers of inert (Is_Neutral) map companies  // Is_Decoration map objects (objects::kFlagMapDecoration)     // 0x482 hints on objects without HINT (retail reads none)
    uint32_t remembered_markers = 0;  // structures placed on their remembered marker (pass 1)
    uint32_t escorts = 0;           // Space_Escort_Unit_Types participants added
    bool starbase_picked = false;   // the starbase type came from the DUMMY_STAR_BASE pick (0x407b60)
};

}  // namespace alamo::sim
