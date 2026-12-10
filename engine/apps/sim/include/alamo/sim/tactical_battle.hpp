// S10 "Battle transitions": the tactical battle of one galactic conflict (legacy docs/re/BATTLE_TRANSITIONS.md §2-§3)
// on a pushed Land/Space mode, driven by MovementSystem (S7) + CombatSystem (S8) wrapped by AbilitySystem (S9).
//
// SETUP (setup(), BT §2.1-2.6, REMAINING_GAPS §3 / §6.5). Map placements (bt_map_prepass / bt_map_load): the
// base-level filter (mini 0x0B vs the planet's base level), placements whose owner (mini 02 = player id) is not a
// battle player are discarded, branched-map discard; Map_Load_Spawn_Table rows draw (synced) their type and
// Affiliation owner; selectable / mobile placements are adopted as combat units of their map owner (Is_Neutral owners
// stay inert; map-placed companies are skipped [port]); MARKER objects feed bt_place_forces (station pick, structure
// markers, Defending / Attacker Entry facings). Persisted pad children are restored (§6.5). Land =
// passability grid + LAND_OBSTACLE stamps + terrain height, space = playable box + SPACE_OBSTACLE statics.
// Participants in BattleRequest order (defender start force, defender reserve, attacker start force,
// attacker reserve, then the starbase / ground structures): a galactic unit becomes one tactical object of
// its type, a squadron / company becomes its Squadron_Units / Company_Units members [M] followed by one team
// container object of the galactic type (S10-int: TEAM container for the abilities, no tree entry, dies with
// its last member), every member carries the galactic object id as parent-mode id. Positions [port]: the map's
// "Defending Forces Position" / "Attacker Entry Position" markers, else +-45% of the playable box on X; rows of
// 6 facing the enemy; land spawns snap to the nearest cell passable for the unit's MovementClass (ring
// search). The synced RNG is not reseeded (only the combat units' hardpoint / first-cooldown draws happen at
// spawn). Victory conditions registered (§2.5): all enemy units destroyed (0xb), all capable enemies
// retreated (0xc), space station destroyed (0xf, only with Space_Station_Destruction_Forces_Retreat).
//
// TICK (tick(), right after the tactical mode tick, BattleHost hook):
//   1. reinforcements [port stand-in for the reinforcement UI / AI]: every reinforce_interval frames, or at
//      once when a side has no unit on the map, reserve units (pool order) deploy while their population
//      fits under the faction's Space_Tactical_Unit_Cap (space; land: all at once); P host: with skip_human_units a
//      human player's reserves wait for Reinforce commands (order_reinforce), even when the side has no unit left (#1170);
//   2. stand-in orders [port, until the tactical AI (A1)]: every order_interval frames each movable unit
//      (ascending id) moves to 70% of its attack range from the nearest enemy unit (squared XY distance,
//      ties by id); CombatSystem targets and fires on its own;
//   3. retreat coordinator (§3.4): requests allowed after Space/Land_Retreat_Allowed_Countdown_Seconds;
//      countdown = faction Space/Land_Retreat_Countdown_Seconds; then the player's units leave the map
//      (preserved in the galaxy). Stand-in policy: a side retreats when its power < retreat_ratio x the
//      enemy's (0 = never);
//   4. S10-int speed factors (MOVEMENT 3.4): per movable unit Mod_Multiplier(Speed) x
//      Engines_Disabled_Speed_Modifier (after the last ENGINE hardpoint died) x (1 + modifier list 5),
//      0 while the ability system immobilises it; MovementSystem::tick + commit, tree refit + maintain;
//      with animation: the locomotor drives Move / Walk (switch_preserving_phase, set_speed) and idles;
//   5. combat through the ability system (positions / facings pushed first; ability commands 40/43/57/58
//      ran at the command phase), then in this order: damage events -> DAMAGE_TRACKING; projectile hits /
//      expiries -> PARTICLE objects (detonation particle, then the synced hit-particle pick); hardpoint
//      destructions -> Death_Explosion_Particles (PARTICLE) + Death_Breakoff_Prop objects; deaths ->
//      TacticalMode::destroy + movement removal, death clone object (its death plan - spin / variant
//      draws, removal frame - schedule_death_clone), one Death_Explosions entry (synced pick, Z lift: #358);
//      damaged-smoke events -> attached_effects() (render); ability events (EnginesOffline); clear_events;
//      death clones whose planned removal frame came are destroyed, each spawning its type's Death_Explosions_End
//      entry (#221: one synced pick when the list has more than one; also on a push kill and a remove-at-once clone,
//      not at the battle's end [port]); PARTICLE objects whose
//      Particle_Lifetime_Frames ran out are destroyed; dummy targets without a pending ability are removed;
//   6. victory monitor (BT §3.1a, tactical_battle_victory.cpp): event driven - a victory-relevant object leaving a player
//      (death / removal / owner change) tests 0xb (then 0xe land / 0xf space) for that player's enemies, a completed retreat
//      tests 0xc; the hold counter (ENABLE_VICTORY, TSW) queues tests; a declaration ends the battle after its record's
//      countdown (210 frames, story VICTORY 7 s / 1 s); max_frames [port time limit: the defender holds, the attacker
//      withdraws]. The tick that finishes the battle removes every death clone left (forever ones too) [port].
// RESULT: winner, victory type, retreated player, galactic objects whose every tactical counterpart died
// (never-deployed reserves and retreated units survive), starbase destroyed.
// Determinism: units and participants in vectors by id / request order; all draws on the synced RNG in
// serial code; movement / combat parallel phases are worker-count independent; spawned objects (particles,
// props, clones, containers, dummies) consume ids in the event order above.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/events.hpp"
#include "alamo/core/sim_crc_fwd.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/objects/type_tags.hpp"  // buildable_list_tag
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/battle_hangar_glue.hpp"  // #822
#include "alamo/sim/battle_hangar_works.hpp"  // #882
#include "alamo/sim/battle_records.hpp"  // #823: the outbound records
#include "alamo/sim/fleet_groups.hpp"  // [port] fleet groups
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/presentation_events.hpp"  // ref2 t02
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/combat/rocket.hpp"  // #357: the spin-away wreck's path (SplineClass)
#include "alamo/tactical/movement/fleet_placement.hpp"  // cu8l t03
#include "alamo/tactical/movement/formation_stack.hpp"  // #488: LandFormationRecord blocks
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/tactical/movement/turret.hpp"  // #1205: TURRET structures
#include "alamo/tactical/movement/space_avoid.hpp"  // SPACE_AVOIDANCE (fighter avoidance members)
#include "alamo/tactical/abilities/space_fields.hpp"     // L1 systems
#include "alamo/tactical/combat/weather.hpp"            // L1 systems
#include "alamo/tactical/combat/hero_clash.hpp"         // land hero clashes
#include "alamo/tactical/abilities/special_weapons.hpp"  // L1 systems
#include "alamo/tactical/movement/hyperspace.hpp"        // L1 systems
#include "alamo/tactical/hangar/engine_loops.hpp"         // hangars / engine loops (legacy docs/re/STATION_HANGARS_SOUND.md)
#include "alamo/tactical/hangar/hangar_system.hpp"
#include "alamo/tactical/hangar/contents.hpp"            // station contents / tactical production
#include "alamo/tactical/services/service_graph.hpp"  // the tick as a services phase graph
#include "alamo/tactical/spatial_tree.hpp"  // #365: the presence query context
#include "alamo/terrain/ted.hpp"
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
#include "alamo/ai/tactical/damage_tracking.hpp"
#endif
#include "alamo/sim/ai_order_issuer.hpp"  // #147 (no AI dependency)
#include "alamo/tactical/fog/fog_of_war.hpp"  // fog of war hookup (owner: fog agent)
#include "alamo/tactical/garrison/capture.hpp"   // S4 garrisons + structure capture (owner: S4 agent)
#include "alamo/tactical/garrison/cash_point.hpp"  // CASH_POINT markers
#include "alamo/tactical/garrison/garrison.hpp"

namespace alamo::anim {
struct IdleRecord;  // s78l t03 (alamo/anim/anim_behaviors.hpp)
class AnimWorld;    // r3h (alamo/anim/anim_state.hpp)
}  // namespace alamo::anim

namespace alamo::lua {
class ObjectBridge;     // bind_script_abilities (alamo/lua/object_bridge.hpp)
struct FogScriptHooks;  // bind_script_fog (alamo/lua/fog_bridge.hpp)
}  // namespace alamo::lua

namespace alamo::sim {

class SimAnimation;
class BattleHooks;  // tactical_battle.cpp: CombatHooks forwarder (abilities + animation)
class BattleAi;     // A1: battle_ai.hpp

struct BattleConfig {
    uint32_t order_interval = 60;      // [port] stand-in AI re-order cadence (frames)
    uint32_t reinforce_interval = 300; // [port] reserve deployment cadence (frames)
    uint32_t max_frames = 27000;       // [port] time limit (15 min)
    float retreat_ratio = 0.0f;        // [port] stand-in retreat threshold (0 = never retreat)
    // [port] Playtest QA D1: frames the battle keeps running at least between the victory declaration and the result (the mode
    // pop), so the last death's break-up can play. The monitor's own countdown (BT §3.1a: 210 frames, VICTORY 30 /
    // 210) now runs in every battle; this is a minimum on it (0 = the record's countdown only). The time limit never holds.
    uint32_t end_hold_frames = 0;
    float space_spacing = 250.0f;      // [port] formation spacing (world units)
    float land_spacing = 40.0f;
    // S10-int (sim PARTICLE objects are always spawned, R4 B.1 layer 1; the `particles` switch is gone)
    uint32_t particle_default_lifetime = 30;  // [port] frames when Particle_Lifetime_Frames is unset / <= 0
    uint32_t dummy_lifetime = 900;            // [port] a Dummy_Barrage_Target is removed after this many frames at most
    float min_move_anim_ratio = 0.1f;         // [port] move-clip speed floor (current / max speed)
    // s78l t03 (TACTICAL_GAPS 6.2): GameConstants Unit_Presence_Relaxation_Time (GC +0x117a8), seconds an IMPOSING_PRESENCE
    // idle record lasts (int(FPS x value) frames). #366: 5.0, the GameConstants constructor's default (0x2c91c0 writes
    // GC +0x117a8 = 0x40a00000 [H]); the shipped XML does not set it.
    float presence_relaxation_seconds = 5.0f;
    // Fog of war (legacy docs/re/FOG_OF_WAR.md; owner: fog agent). Not in the frame CRC, never draws RNG.
    bool fog = true;
    // The overrun reveal (FOG_OF_WAR §3.3) runs only in the multiplayer game types: not ported (CU7).
    // --- integration fixes (alamo_game): [port] true = the units of human players (GalacticSim::players()[p].human)
    // take orders only from commands (TacticalBattle::order_*): the stand-in orders (issue_orders, BattleAi's
    // stand-in) skip them. Default false: headless sims / goldens let the stand-in drive the "human" side too. ---
    bool skip_human_units = false;
    // legacy docs/re/HARDPOINT_DISABLED.md §4: a skirmish battle (the skirmish session's battle) - SpecialWeaponsAllowed (0x527620) then
    // ANDs the player's special-weapon hard-point flag (CombatSystem::special_weapon_hp_enabled).
    bool skirmish = false;
    // GALAXY_MAP_PRESENTATION §6: a map battle (CampaignBattles::start_map_battle, the attract demo's Load_Map): no
    // conflict behind it, so the branched-map discard (single player with a defender, bt_map_prepass) does not apply.
    bool map_battle = false;
    // a1i t04 (A1_READINGS §35.2 / §35.3): true (default since a1j t01) = the TransportLanding state machine: hidden until
    // its footprint is clear of the other landings, then one team / vehicle per 2 s x (1 + s) step on a locked exit move,
    // unlocked with the signal 0x19 record after the last (the tactical AI's TF.Reinforce waits for it, A1_READINGS §36);
    // false = [port] a landing object's company appears at the Reinforce order (every unload step at once).
    bool landing_unload_timed = true;
    // skai: a skirmish map battle with the skirmish setup (the headless skirmish host; with skirmish and map_battle):
    // both slots' team markers become their faction's objects, Income_Stream_Ability pays, the skirmish victory rules apply
    // (tactical_battle_skirmish.cpp). The attract demo's map battle leaves it off.
    bool skirmish_map = false;
    // the skirmish game options record (SKIRMISH_SETUP §0: GMM+0xbc, defaults GameConstants MP_Default_*). Read in
    // a skirmish battle (BattleConfig::skirmish) only when `set`; unset = the behaviour of the MP_Default_* values the port
    // used before (alamo_headless, tests).
    struct SkirmishOptions {
        bool set = false;
        int32_t credits = 6000;     // §2 step 3: every player's credits at the start of a skirmish map battle
        uint8_t win_condition = 0;  // §4: 0x12 / 0x13 / 0x14 (land), 0x12 / 0x16 (space); 0 or invalid = the kind's default
        // option flags +0x20: 0x1 heroes (named heroes buildable), 0x2 free starting units (the host places the start
        // forces), 0x4 super weapons (Is_Skirmish_Tactical_Super_Weapon buildable, bombing runs), 0x8 pre-built bases.
        bool heroes = true, starting_units = true, super_weapons = true, prebuilt_base = true;
        // mcx4 t14 (SKIRMISH_SETUP §0, 0x4acf00): GameConstants MP_Default_Land_ / _Space_Tactical_Win_Condition, the
        // condition a land / space game type takes when none is chosen (shipped 0x13 / 0x16); skirmish_win_condition
        // steps an invalid one into the type's set.
        uint8_t land_default_win = 0x13, space_default_win = 0x16;
        friend bool operator==(const SkirmishOptions&, const SkirmishOptions&) = default;
    };
    SkirmishOptions skirmish_options;
    // ccpgt t02 (SKIRMISH_SETUP §4.2): the Capture Control Points game type (4), land only: each player's win condition is 0x15
    // CONTROL_POINT_DOMINATION instead of the map kind's default. Off: unchanged rules.
    bool control_point_domination = false;
    // mcx8 t09 (AI_GALACTIC_TOKENS §4): the tactical AI's Game.InterventionsEnabled (the session's game-settings flags).
    bool interventions_enabled = true;
    // skm2 t02 (SKIRMISH_SETUP §1, §2.2, TACTICAL_COMBAT §2.10 "Skirmish with ... +0xb5"): the skirmish slots of a skirmish
    // map battle in slot order, each its player and team (IDC_PLAYER_TEAM_n, 0-based; -1 none). Set: the slots are these
    // players (up to kMaxSides; the first two must be the request's defender and attacker) and every slot gets its start
    // anchor, victory record, income, garrison and base. Empty: the two-slot rule of skirmish_slot_player (alamo_headless,
    // tests).
    struct SkirmishSlot {
        int32_t player = -1;
        int32_t team = -1;
        friend bool operator==(const SkirmishSlot&, const SkirmishSlot&) = default;
    };
    std::vector<SkirmishSlot> skirmish_slots;
    // skm2 t02 (SKIRMISH_SETUP §2 step 1, TACTICAL_COMBAT §2.10, TACTICAL_GAPS §4.2.2): the team game - the record byte +0xb5
    // (CU8F_T03_T05_RE §1.2: the map's mini 0x12 "has start positions", MapInfo::flag_12) picks the player setup 0x295cf0:
    // relations by slot team (allied = same team; Is_Neutral players 2; players without a slot have no team) and the slot's
    // TEAM_tt spawn marker. False (0x294fa0, or no slot list): relations by faction and PLAYER_<k> markers, k = the slot's
    // index among the slots of its faction, owned by its faction.
    bool skirmish_team_game = false;
    // --- S4 garrisons / structure capture (owner: S4 agent; tactical_battle_garrison.cpp) ---
    // GameConstants Garrisoned_Max_Attack_Distance_Multiplier / Land_ / Space_Capture_Allowed_Countdown_Seconds (vanilla
    // values; used only when the catalog's GameConstants lack them: BattleCatalog::capture_countdown).
    float garrisoned_range_multiplier = 1.5f;
    float land_capture_countdown = 30.0f, space_capture_countdown = 30.0f;
    // garrison holders / occupants / capture points are always registered (the `garrisons` switch is gone).
    // --- end S4 ---
    // the host's session seed (SimHost::session_seed), the first input of the services' counter-based streams.
    uint32_t session_seed = 0;
};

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

// #335 (map4 t04 / t05): the drawing state a map placement gives its object, read by render::apply_battle_state.
//   * tilt: the placement rotation's x / y (radians) on top of the store facing's yaw. Retail's object matrix 0x3ac530 is
//     Rz(+0x98) Ry(+0x94) Rx(+0x90) Rz(90 deg) [H]; the trailing Rz(90) is the model-side frame the port's yaw already
//     takes (object_transform of the yaw facing = Rz(yaw)), so the port draws Rz(yaw) Ry(tilt_y) Rx(tilt_x). +0x90 is
//     mini 05 (0x39ce40 copies +0x84 there), overwritten by mini 0x12 when the placement stores it. Only objects without
//     a LOCOMOTOR: retail hands the locomotor body yaw alone, so a mover's next matrix drops the tilt [M: when].
//   * alt: mini 0x2B, the value retail stores at obj +0x300 at load (0x39ce40 case 0x2b, a 4-byte int) [H]; -1 = no
//     mini. It is not drawn: +0x300 is the previous damage stage of 0x3ac290, which the map-load finish 0x3a0930 runs
//     on every object, and the drawn ALT (model +0xc4) comes from health [H] (docs/re/MAP_PLACEMENT_ROTATION_AND_ALT.md).
//     Kept as data, with spawn_health (the store health after the spawn), for the load-time Land_Damage_SFX follow-up.
struct MapPlacementPose {
    float tilt_x = 0.0f;  // radians
    float tilt_y = 0.0f;  // radians
    int32_t alt = -1;
    float spawn_health = 0.0f;
};

// A render-side attachment reported by the sim (Damaged_Smoke_Asset_Name at 75 % / 50 %).
struct AttachedEffect {
    objects::ObjectId id = kNoObjectId;
    std::string asset;
    uint8_t percent = 75;
    uint32_t frame = 0;
};

// ---- a1g t04 follow-up: land company drop layout and validity (TACTICAL_GAPS §4.2.1: 0x3b6170, 0x5abc00, 0x40f970) ----
// One layout serves the AI drop check (BattleAi::land_drop_ok) and the reserve deploy (order_reinforce), so they agree.
struct LandDropShape {
    std::vector<uint32_t> members;  // Company_Units member types in list order, one per spawned member; a member without a land
                                    // model that names a Unique_Ground_Unit (+0x1b60) is replaced by it (§4.2.2 item 2)
    std::vector<float> hx, hy;      // each member's half extents (0x371be0)
    bool create_team = false;       // the FIRST ORIGINAL member's Create_Team (+0x67): infantry teams, else one vehicle grid
    uint32_t squad = 10;            // the company's Max_Squad_Size (+0x1e44)
    bool container_locomotor = false;  // Create_Team_Type has LAND_TEAM_CONTAINER_LOCOMOTOR in its LandBehavior (+0x718)
    float formation_spacing = 0.0f;    // the first (substituted) member's FormationSpacing (+0x16d4)
};
struct LandDropSlot {
    uint32_t type = 0;
    float x = 0.0f, y = 0.0f;    // world position
    float hx = 0.0f, hy = 0.0f;  // the member's half extents
    float yaw_deg = 0.0f;        // the slot box's axis: yaw of the drop point -> slot (0x20acd0)
};
struct LandDropLayout {
    std::vector<LandDropSlot> slots;
    // the unload exit targets (0x643130, world): per team its grid offset (Create_Team companies), else per member
    // its slot. One entry per unload step.
    std::vector<float> group_x, group_y;
    float half_x = 0.0f, half_y = 0.0f;  // broad-phase formation box half extents (world, along the drop yaw)
    bool ok = false;                     // false: no member, or a degenerate grid (b = 0)
};
// The slots of `shape` dropped at (px, py) with the layout turned by `yaw_deg` (the player's entry facing): the member
// grid (0x40f970) for vehicles; for Create_Team companies teams of min(Max_Squad_Size, n) laid out by 0x5abc00 (or
// 0x40f970), the teams on a 0x40f970 grid from `team_factor` x the team bounds, each team turned to face its offset. All
// float. The drop validity (0x3b6170) uses 2.5; the landing object's unload offsets (0x643130, A1_READINGS §35.2) 3.0.
LandDropLayout land_drop_layout(const LandDropShape& shape, float px, float py, float yaw_deg, float team_factor = 2.5f);
// 2-D oriented boxes (centre, half extents, yaw in degrees); true when they overlap (separating-axis test, touching
// boxes do not overlap).
struct DropBox {
    float cx = 0.0f, cy = 0.0f, hx = 0.0f, hy = 0.0f, yaw_deg = 0.0f;
};
bool drop_boxes_overlap(const DropBox& a, const DropBox& b);
// The reinforcement radii of one slot (TACTICAL_GAPS §4.2.1 test 4, check-radius drops): with Use_Reinforcement_Points
// some allied object with Reinforcement_Enabling_Radius R > 0 lies within d <= R; no non-allied object with
// Reinforcement_Prevention_Radius P > 0 lies within d < P, except a POWERED one whose owner has no base power.
struct LandDropRadiusObject {
    float x = 0.0f, y = 0.0f;
    bool allied = false;
    float enabling = 0.0f, prevention = 0.0f;
    bool powered = false;           // the object has the POWERED behaviour
    bool owner_base_power = false;  // its owner's base-power list is non-empty (TACTICAL_GAPS §7.3)
};
bool land_drop_radius_ok(float x, float y, std::span<const LandDropRadiusObject> objects, bool use_reinforcement_points);
// The drop shape of a company type (its Company_Units in list order, or the type itself) and the half extents 0x371be0
// of a type with the land model (TACTICAL_COMBAT §5.4.6 item 1): Custom_Hard_X/YExtent x Scale_Factor when both
// are > 0; else no Land_Model_Name -> (0, 0); else per axis the hard extent when > 0, else the |collision-bound half x /
// y| of the land model, x Scale_Factor ([port] a named model that does not load: the hard extent, else 0).
LandDropShape land_drop_shape(const objects::GameObjectTypes& types, const BattleCatalog* catalog, const galactic::ConflictRules& rules,
                              uint32_t company_type);
void drop_half_extents(const objects::GameObjectTypes& types, const BattleCatalog* catalog, uint32_t type, float& hx, float& hy);
// a1i t05 (A1_READINGS §35.4 item 1): the deployed half extents 0x371d20: with Custom_Hard_XExtent_Deployed > 0, x = it x
// Scale_Factor and y = Custom_Hard_YExtent_Deployed x Scale_Factor (even when <= 0); else drop_half_extents.
void drop_deployed_extents(const objects::GameObjectTypes& types, const BattleCatalog* catalog, uint32_t type, float& hx, float& hy);
// a1i t05 (A1_READINGS §35.4 item 4): Find_Free_Placement 0x2a9670 in the plane. `local` = the placed type's model box
// (model space, no Scale_Factor [M]); step = 1.2 x its larger x / y span. Rings r = 0, step, 2 step, ... while r <
// `radius`, per ring the angles 0, 22.5, ..., 360 degrees inclusive (r = 0 tested once): the first Q = P + r (cos a, sin a)
// whose box Q + local overlaps no blocker in x and y (touching boxes do not overlap [M]) -> (out_x, out_y), true. None ->
// false (the caller 0x2bf2d0 then uses P). A zero step tests r = 0 only.
struct FreePlacementBox {
    float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
};
// q6 (OBJECT_SCRIPTS §10.4 step 5): `start_deg` turns the ring angles (start, start + 22.5, ..., start + 360); `accept`
// (land: the candidate's cell is pure Clear) must also pass for a candidate to be taken.
bool find_free_placement(float px, float py, const FreePlacementBox& local, std::span<const FreePlacementBox> blockers, float radius,
                         float& out_x, float& out_y, float start_deg = 0.0f,
                         const std::function<bool(float x, float y)>& accept = {});
// ---- end a1g t04 follow-up ----
// the space fighter locomotor's formation attack target (FIGHTER_FLYING §2 step 6 / §4.3 / §4.9,
// Formation_Attack_Target(F, &hp, -1) 0x41a2e0, TACTICAL_COMBAT §2.8) for a squadron leader or a fighter without a
// squadron, from its combat state and its formation record (rules: TacticalBattle::feed_fighter_target). Pure;
// kNoObjectId = no target. No fog test: a fogged goal is still the goal (§4.9 step 3, the Idle <-> Directed_Combat toggle).
struct FighterTargetInputs {
    objects::ObjectId ordered = kNoObjectId;  // live ordered combat target [port: the order's object block / team target]
    objects::ObjectId pushed = kNoObjectId;   // the newest live, hostile auto attack block of the formation (§4.9 step 2)
    objects::ObjectId goal = kNoObjectId;     // live attack goal (the order's object block: Attack_Move(object))
    bool goal_hostile = false;                // goal owner is an enemy of the fighter's owner
};
objects::ObjectId fighter_formation_target(const FighterTargetInputs& in);

// the formation response-range test 0x4160a0(F, u, c) (FIGHTER_FLYING §4.10 A, TACTICAL_COMBAT §2.8
// "Targets of opportunity") for an auto target c of a squadron u (or a fighter without one). Pure. Returns 0 (no chase),
// else 1 / 2 (chase).
//   1. 0 without a formation, or when c is the object of the formation's first or last block (the goal: path B);
//   2. Rr from the first block's flags: 0x02 Guard_Chase_Range, else 0x01 Attack_Move_Response_Range, else
//      Idle_Chase_Range (the squadron type's; FoC X-wing squadron 1000 / 300 / 200); Rr < 0 -> 0;
//   3. c attacks the guarded object or the squadron [port: its combat target is one of them; retail: c is in their
//      damage-tracking attacker lists]: Rr += Autonomous_Move_Extension_Vs_Attacker, base 1. While a guarded object is
//      moving, any other c -> 0 (a moving escort answers only the carrier's attackers);
//   4. the formation still moving on an attack-move block: 2 [M: within Rr of its own path point, always true here];
//   5. otherwise the last block must be a guard, or the formation arrived at the end of its only block, a position
//      (F +0x240): else 0 - a squadron on a plain position move, or one already chasing a pushed auto block, gets no
//      response (§4.10 A corrects §4.9's "Idle_Chase_Range from the destination while moving");
//   6. not arrived: u (the leader) must lie within Rr (XY) of the slot goal, else 0;
//   7. c within Rr of the slot goal -> 1; within Rr + the attack range -> base + 1 [M: 0x5672b0 "attackable from the point
//      Rr toward c"]; else 0.
// [port] not modelled: the deployed / order-locked / space-layer refusals (fighters and squadrons have no Space_Layer in
// FoC), the last-block flag 0x40 / byte +0x5e, the guarded block's flag 0x10.
struct FighterChaseInputs {
    bool formation = false;          // F (locomotor pack +0x1f0) exists
    uint8_t flags = 0;               // first block flags: 0x01 attack-move, 0x02 guard
    bool last_guard = false;         // the last block is a guard (no live pushed auto block after a guard order)
    bool single_position = false;    // arrived at the end of its only block, a position (F +0x240 = 1)
    bool moving = false;             // the formation's move is under way (not arrived)
    bool candidate_is_goal = false;  // c is the object of the first or last block
    bool candidate_attacker = false; // c attacks the guarded object or the squadron
    bool guarded_moving = false;     // the guard block's object is moving
    float guard_range = 0.0f, idle_range = 0.0f, attack_move_range = 0.0f;
    float extension = 0.0f;          // Autonomous_Move_Extension_Vs_Attacker of the squadron type
    float attack_range = 0.0f;       // Get_Max_Attack_Range of the squadron leader (or the fighter)
    Vec3 goal;                       // the formation's slot goal
    Vec3 unit;                       // u's position (the squadron leader)
    Vec3 candidate;                  // c's position
};
uint8_t fighter_chase_test(const FighterChaseInputs& in);

// a squadron's (or a fighter's without one) formation as the host keeps it (FIGHTER_FLYING §4.9) [port: the
// retail coordinator / formation objects are not modelled]. Created by every move / attack order of the squadron (all
// order paths: human, Lua / AI, hangar launch (a carrier escort is a guard of the carrier: flags 0x02, goal object
// = the carrier, followed by the movement layer's formation, mv::FighterFormation, whose guard
// block's recorded goal and object loss the record mirrors; a station launch a move to the flyout point), stand-in
// orders); replaced by the next
// order; removed by Stop and when the squadron is gone. [M, §11 open item "lifetime of a squadron's formation after its
// move ends"] It survives the end of the move and enter_idle (the retail formation goal survives enter_idle, §4.7, and Idle_Chase_Range is measured
// from an arrived formation's slot goal, TACTICAL_COMBAT §2.8 rule 5), so an idle squadron that was ever ordered still
// chases auto targets in its idle chase range; a squadron that never had an order (map start, reinforcement) has none and
// does not chase (its weapons fire at targets in range).
struct FighterFormationRecord {
    objects::ObjectId key = kNoObjectId;          // the squadron container's id, or the fighter's own
    uint8_t flags = 0;                            // the order's block flags (0x01 attack-move, 0x02 guard)
    Vec3 goal;                                    // slot goal: the order's destination (an object order: its position then)
    objects::ObjectId goal_object = kNoObjectId;  // object block (Attack / Attack_Move / Guard of an object): the goal follows it
    // the auto attack blocks (0x41cf70) live in the movement layer's block stack (MovementSystem::fighter_push,
    // FighterBlock::pushed); TacticalBattle::fighter_pushed reads them (the S7 t22 `pushed` list is gone).
    // s78f review: while the movement formation exists, flags / goal / goal_object follow its CURRENT block that is not an
    // auto block (TacticalBattle::fighter_order_view, refreshed by fighter_sync): the order's own block keeps the order's
    // values (a guard stays a guard of its object while it is on top), a queued waypoint (0x08) below it takes over once
    // the order's block is popped.
};

// s78f review (FIGHTER_FLYING §4.11 B, 0x4160a0): the order block the host's chase tests read. `first_flags` = blocks[0]'s
// flags (0x4160a0 rule 2 and 0x4165f0 pick Rr from the FIRST block: Guard_Chase_Range only when the bottom block is a
// guard, so a guard with a shift waypoint queued below it reads the waypoint's range, as the movement leash does); `flags`,
// `goal`, `goal_object` = the current order block (guard status, the guarded object, the slot goal). 0x01 / 0x02 bits only.
struct FighterOrderView {
    uint8_t first_flags = 0;
    uint8_t flags = 0;
    Vec3 goal;
    objects::ObjectId goal_object = kNoObjectId;
};

// cmb1 t01 / t03 (BKR1_RE_ANSWERS Q2 / Q8 [H], FIGHTER_FLYING §4.10 A / §4.11 B): a land mover's formation as the host keeps
// it (pack +0x1f0) [port: the retail coordinator / formation objects are not modelled on land]. One record per mover (a
// steering squad's container, else the unit), written by every land move / attack / guard order (the host's fighter_order
// call sites, TacticalBattle::land_order), replaced by the next order, removed by Stop and when the mover is gone. A
// mover that never had an order has none: it scans with R and never chases (Get_Scan_Range step 2, 0x42d0f0's F test).
// Like the fighter record it survives the end of the move, so an arrived formation answers Idle_Chase_Range around its
// slot goal. The order's block is blocks[0]; `pushed` is the auto attack block LocomotorCommon 0x42d0f0 pushed on top
// (0x41cf70 -> Push 0x41fd30: {kind 3, t, flags 0, +0x5d = 1}), at most one ([port] the pre-pop replaces an earlier auto
// block of the same class, a guard is never popped by it). Saved (battle state 18), hashed while any exists.
// #488: the record holds the formation's move-block stack (tactical::movement::FighterBlock, edited only through the shared
// rules of formation_stack.hpp: Set_Move 0x423c10 at the order, Push 0x41fd30, Pop 0x4105a0). Saved (battle state 26).
struct LandFormationRecord {
    objects::ObjectId mover = kNoObjectId;               // ascending
    std::vector<tactical::movement::FighterBlock> blocks;  // bottom first: blocks[0] the order's block, back() the top
    float goal_z = 0.0f;                                 // the order's goal height (the blocks keep x / y)
    uint32_t next = 0;                                   // the auto block's 30-frame check (F +0x1d8: 0x4192b0 / 0x410a60)
    // cmb1 t04 / t06 (BKR2 Q6 [H], 0x584750): blocks[0]'s last-observed point when it names an object (the guarded object
    // of a land guard): rewritten every formation step (land_engage_service) - seen: the object's position; hidden for the
    // lead's owner: frozen; stealthed against the lead's type: the lead's position
    Vec3 seen;
    bool locked = false;  // derived each tick by land_engage_service (0x39ad40 / 0x41fd30: a member order-locked)
    // #510 (0x4105a0 -> state 5 0x422e50, state 6 in the formation update 0x422b70 [H]): after the Pop of an object block
    // (an auto attack block) the formation re-plans at once only when every member has a target and no member's locomotor
    // moves. Else it waits (`wait`) until no member's locomotor moves and the frame is past `deadline` (the Pop frame + 2,
    // raised to every member's next target scan). Saved (battle state 28).
    bool wait = false;
    uint32_t deadline = 0;
    // blocks[0]'s flags (0x01 attack-move, 0x02 guard), goal point (an object block: the object's position at the order)
    // and object (Attack, Attack_Move / Guard of an object; none for a position block)
    // the order flags a land block keeps (0x01 attack-move, 0x02 guard), and the stack's own (0x04 player order, 0x08 queued)
    static constexpr uint8_t kOrderFlags = tactical::movement::kMoveFlagAttackMove | tactical::movement::kMoveFlagGuardMove;
    static constexpr uint8_t kStackFlags = tactical::movement::kMoveFlagPlayerOrder | tactical::movement::kMoveFlagQueue;
    uint8_t flags() const { return blocks.empty() ? uint8_t{0} : static_cast<uint8_t>(blocks.front().flags & kOrderFlags); }
    Vec3 goal() const { return blocks.empty() ? Vec3{0.0f, 0.0f, goal_z} : Vec3{blocks.front().point.x, blocks.front().point.y, goal_z}; }
    objects::ObjectId goal_object() const {
        return blocks.empty() || blocks.front().kind != tactical::movement::kFighterBlockObject ? kNoObjectId : blocks.front().object;
    }
    // the auto attack block on top (n >= 2, the push class), none
    objects::ObjectId pushed() const { return blocks.size() > 1 && blocks.back().pushed ? blocks.back().object : kNoObjectId; }
    // #489: the blocks up to the running one (the top below any auto block): blocks[running_end() - 1] runs; 0 none
    size_t running_end() const {
        size_t n = blocks.size();
        while (n > 0 && blocks[n - 1].pushed) --n;
        return n;
    }
};

// mcx4 tac2 (tactical_battle_skirmish.cpp; MCX4_T09_RE_ANSWERS Q10 [H]): one Income_Stream_Mod_Ability of a type - the
// target stream's source type (Target_Stream_Source; 0xFFFFFFFF unresolved), Income_Multiplier m, Income_Additive_Value a,
// Interval_Multiplier im (validator 0x704880: <= 0 -> 1.0), its Stacking_Category, Affects_All_Allied_Sources and
// Reverse_Application_Logic.
struct IncomeModDef {
    uint32_t target_type = 0xFFFFFFFFu;
    float multiplier = 1.0f, additive = 0.0f, interval = 1.0f;
    int32_t category = 0;
    bool all_allied = false, reverse = false;
};
// A type's Income_Stream_Ability (value / interval 0 = none; after the validator 0x703d00 and the create 0x703990: split =
// Split_Income_With_Allies, mode 0 equal / 1 Split_Favors_Owner / 2 Full_Amount_To_Everyone, owner_share =
// Owner_Income_Percentage) and its Income_Stream_Mod_Abilities (XML order).
struct IncomeStreamDef {
    float value = 0.0f, interval = 0.0f;
    bool split = false;
    uint8_t mode = 0;
    float owner_share = 0.0f;
    std::vector<IncomeModDef> mods;
};

// #574 (BountyOnFactionAbilityClass, vtable 0x8c5818 [H]): one Bounty_On_Faction_Ability of a type - Bounty_Percentage_Amount
// (+0x178), Stacking_Category (+0x17c), Target_Faction_Names (+0x180, kept lower-cased: 0x6f1bc0 keys the per-player bounty
// object by the hash of the lower-cased name, so an unknown name simply never matches) and Apply_To_All_Allies (+0x198).
struct BountyOnFactionDef {
    float percentage = 0.0f;
    int32_t category = 0;
    std::vector<std::string> factions;
    bool all_allies = false;
};

class TacticalBattle {
public:
    // `pf`: the model loads of the battle tables' build run on it (results do not depend on it).
    TacticalBattle(const BattleCatalog& catalog, const galactic::GalacticSim& galaxy, const galactic::ConflictRules& rules,
                   galactic::BattleRequest request, BattleConfig cfg = {}, const ParallelFor& pf = serial_for);
    ~TacticalBattle();
    // loads, through `pf`, the catalog's model data (bones, avoid models, land stamp extents) of the types a map
    // battle on `map` is likely to use: the forces' spawn types, the map's placement types and their pads' buildable /
    // constructed types. Called before the battle's first tick (CampaignBattles::start_map_battle, at session load), so the
    // setup finds them cached. The cache is a pure memo of the model files: nothing the battle computes depends on it.
    static void prepare_models(const BattleCatalog& catalog, const galactic::GalacticSim& galaxy, const galactic::ConflictRules& rules,
                               const galactic::BattleRequest& request, const terrain::MapData& map, const ParallelFor& pf);
    TacticalBattle(const TacticalBattle&) = delete;
    TacticalBattle& operator=(const TacticalBattle&) = delete;

    // S10-int: sim-owned animation (SimAnimation::world of the tactical mode). Call before setup; null = none.
    // also hands the catalog's GameConstants locomotor blends to the service (SimAnimation::set_tunables).
    void set_animation(SimAnimation* anim);
    // model / DeathBehavior source of the death-clone plans when no animation service is set (an unattached
    // SimAnimation, e.g. a session cache or a test's injected models; must outlive the battle). Null = the battle makes its
    // own from the catalog's files. With set_animation the service's own models are used (same files, same answer).
    void set_clone_models(SimAnimation* models) { clone_models_ = models; }
    // #109: starts one job off the sim thread and returns its wait (jobs::make_background_start; an empty wait: it ran
    // inline). Call before setup, which then builds a land map's passability grid, stamps and regions and loads the map's
    // animation models on jobs while its type tables build. Not set: the setup does that work in place.
    using BackgroundStart = std::function<std::function<void()>(std::function<void()>)>;
    void set_background(BackgroundStart start) { background_ = std::move(start); }
    // death clone objects still in the store (removal pending; forever ones until the battle ends).
    size_t death_clones_pending() const { return death_clones_.size(); }
    // Spawns the battle into `mode` (pushed, nothing in it yet). `players` = the host's player count.
    void setup(TacticalMode& mode, terrain::MapData map, SimRng& rng, uint32_t players, const ParallelFor& pf, uint64_t global_frame = 0);
    // One battle tick (after the tactical mode tick). Sets finished() when a victory condition holds.
    // `global_frame` = the host frame (animation time base).
    void tick(TacticalMode& mode, SimRng& rng, const ParallelFor& pf, double sim_time, uint64_t global_frame = 0);

    // S10-int command phase: ability commands 43 SetUnitAbilityMode, 40 TacticalSpecialAbility,
    // 57 TacticalSpecialAbilityWithDummyTarget (spawns a Dummy_Barrage_Target), 58 SetAbilityAutofire on the
    // issuing player's objects (missing / foreign ids skipped). Other events: Unhandled.
    commands::RejectReason handle_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev, SimRng& rng);
    // the one validate-and-apply order entry of the battle, for every issuer (the human order hook through
    // apps/game route_battle_order, the tactical AI through BattleAi::execute_order). #147: with an `ai` issuer the AI's
    // order rules run first (ai_order: its move / attack / Lua MoveTo, AttackMove, Guard, Stop rules, Reinforce with the
    // population cap, Production, TacticalBuild, Retreat); every other AI event takes the path below as a human's. Unit orders go
    // through the player order API below (MoveToPosition / MoveToPositionFacing / MoveToRay / MoveToRayFacing ->
    // fleet_order_move + order_move, Facing -> order_facing, MoveToObject / Escort -> order_move_to_object, Attack ->
    // order_attack, StopMovement -> order_stop, Reinforce -> order_reinforce, Retreat -> request_retreat); `selection` is the
    // issuer's selection for the events that act on it (empty for the AI). Every other event goes to handle_command
    // (garrisons, sell, build, abilities, special weapons, setup phase); Unhandled only when no battle system takes it.
    commands::RejectReason apply_order(TacticalMode& mode, uint8_t player, const commands::EventData& ev,
                                       std::span<const objects::ObjectId> selection, SimRng& rng, AiOrderIssuer* ai = nullptr);
    // #147: the tactical AI's order rules (tactical_battle_ai_orders.cpp; A1_READINGS §33, MOVEMENT §4.3 / §6.3,
    // TACTICAL_COMBAT §2.8 / §2.10, BKT1_ATTACK_RE §3): unit orders resolve through team_units (a unit, or a TEAM
    // container's live members). The AI's follow records, population cap and statistics are the issuer's.
    commands::RejectReason ai_order(TacticalMode& mode, uint8_t player, const commands::EventData& ev, AiOrderIssuer& ai,
                                    SimRng& rng);
    // battle host: `player`'s live unit with this wire id, or a TEAM container's live members of `player` (ascending id)
    std::vector<objects::ObjectId> team_units(const TacticalMode& mode, uint8_t player, uint32_t wire);
    // One AI move of a unit to (x, y) clamped to the mode bounds; false when it cannot move (dead, retreated, immobile).
    // A movement-locked unit keeps its order (OI follow-up t03, A1_READINGS §28.9) and counts as moved. `flags` the block
    // flags (0x01 attack-move / 0x02 guard), `goal_object` the object block; s78n t20 fix: `object_block` - the move stands
    // for an object-goal block (kind 3) although `goal_object` names none (an attack approach, the object follow's
    // re-path): no destination check (MOVEMENT 4.3.1 item 2).
    bool ai_move_unit(TacticalMode& mode, SimRng& rng, objects::ObjectId id, float x, float y,
                      float threat_threshold = ::alamo::tactical::movement::kThreatOff, uint8_t flags = 0,
                      objects::ObjectId goal_object = objects::kNoObjectId, bool object_block = false);
    bool ai_fighter(objects::ObjectId id) const;  // a space unit on the fighter locomotor
    // the AI's object follow re-path (A1_READINGS §33.4): the units to the object's position tp, no destination check
    void ai_follow_move(TacticalMode& mode, const std::vector<objects::ObjectId>& units, Vec3 tp, float threat, SimRng& rng);
    // a land guard follow that lost its object near the movers (FIGHTER_FLYING §4.11 C 3): a position guard of the
    // movers' units at `at_point`
    void ai_guard_drop(TacticalMode& mode, const std::vector<objects::ObjectId>& movers, ::alamo::tactical::movement::V2 at_point,
                       SimRng& rng);
    // S10-int Change_Owner of a battle object (Lua ObjectBridge::change_owner on tactical hosts): store owner,
    // TreeSet::set_owner, ability / combat owner, the unit's side. False when not a live battle object.
    bool change_owner(TacticalMode& mode, objects::ObjectHandle h, int32_t owner);
    // OI host (L1/S4 wave 1 integrator ask 2): ObjectBridge::change_owner of every tactical VM (story and AI): change_owner()
    // for a battle object, else (props, objects outside the battle tables) store owner + TreeSet::set_owner
    // (ObjectOwnerChanged) + the fog / garrison owner hooks. False when the object is dead or the owner negative.
    bool script_change_owner(TacticalMode& mode, objects::ObjectHandle h, int32_t owner);

    // --- STY1 t06 story rewards on the battle (tactical_battle_story_rewards.cpp, STORY_REWARDS_GALACTIC §4) ---
    // DISABLE_REINFORCEMENTS: a player whose switch is off cannot call reinforcements (order_reinforce / reinforce_block refuse
    // with NotAllowed; the stand-in auto deploy skips its reserves). The campaign host copies the story's switches each tick.
    void set_reinforcements_off(int32_t player, bool off);
    bool reinforcements_off(int32_t player) const;
    // ui2 t06 DISABLE_RETREAT: a player whose switch is off cannot retreat (retreat_prevented is true for it).
    void set_retreat_off(int32_t player, bool off);
    bool retreat_off(int32_t player) const;
    // CHANGE_OWNER / DESTROY_OBJECT on the battle's objects of `type`; return the objects changed / whether one was hit.
    uint32_t reward_change_owner(TacticalMode& mode, objects::TypeIndex type, int32_t owner, int32_t count);
    bool reward_destroy_object(TacticalMode& mode, objects::TypeIndex type);
    // BOMBARD_DELAY: seconds replacing the faction's Bombardment_Initial_Delay for strikes started from now on (<= 0 = none).
    void reward_bombard_delay(float seconds) { bombard_delay_override_ = seconds; }
    // mcx6 (legacy docs/re/STORY_REWARDS_GALACTIC.md §1.11 - §1.13, §1.20; tactical_battle_story_rewards.cpp):
    // FORCE_RETREAT: a retreat already under way -> false, nothing; else the retreat request with the local-request flag 0:
    // refused for `local_player` (the reward never retreats the human), otherwise request_retreat(player). True = the
    // request was made (the reward logs "Force retreat of player %s" then, whatever the outcome; *accepted = its result).
    bool reward_force_retreat(int32_t player, int32_t local_player, bool* accepted = nullptr);
    // SET_HEALTH: instances of `type` in creation order, any owner; count 0 = all, n > 0 the first n. Each combat unit's
    // health := clamp(max health x percent / 100, 0, max) (max = CombatSystem::max_health: Tactical_Health with the mode,
    // difficulty and ability factors); an object without a combat entry gets its store health from Tactical_Health; a team
    // container is skipped (its members keep theirs [M]). No damage, no death path. Returns the objects set.
    uint32_t reward_set_health(TacticalMode& mode, objects::TypeIndex type, int32_t percent, int32_t count);
    // SET_SPAWN: re-balances the indigenous spawners whose type name upper-cased equals `key` exactly (retail matches the CRC
    // of Reward_Param1 as written with the CRC of the upper-cased type name) to `chance` (< 0: the type's
    // Spawn_Indigenous_Units_Chance), synced draws as at a spawner's first service. Returns the spawners of that type.
    uint32_t reward_set_spawn(const TacticalMode& mode, SimRng& rng, std::string_view key, float chance);
    // DISABLE_SPECIAL_STRUCTURE: the first live instance of `type`; 0 = none (the reward logs "Invalid structure"), 1 = no
    // BASE_SHIELD behaviour (silent), 2 = its story shield bit (obj +0x3a1 bit 0x04) := off; the base-shield service turns
    // the shield off while it is set (CombatSystem kUnitShieldStoryOff).
    int32_t reward_disable_special_structure(TacticalMode& mode, objects::TypeIndex type, bool off);
    // --- end STY1 t06 ---
    // object signal 0xb "a new order replaces this unit's order" (AI_TACTICAL §7.3.3 item 2, A1_READINGS §33.3),
    // raised synchronously on each unit an order takes: the human / story orders (order_move / _facing / _attack /
    // _move_to_object / _stop, garrison enter / exit), ability commands 40 / 43 / 57 of the 0xb ability ids (before
    // executing; also on the TEAM members), the tactical AI's executed orders (BattleAi) and Lua Activate_Ability
    // (ObjectBridge::raise_order_replaced). Listeners (the tactical AI world, the story bridge) get the unit id and add its
    // TEAM container themselves. Not saved: nothing is pending between calls.
    using OrderReplacedListener = std::function<void(objects::ObjectId)>;
    uint32_t add_order_replaced_listener(OrderReplacedListener fn);
    void remove_order_replaced_listener(uint32_t token);
    void raise_order_replaced(std::span<const objects::ObjectId> ids);
    void raise_order_replaced(objects::ObjectId id) { raise_order_replaced(std::span<const objects::ObjectId>(&id, 1)); }
    // #539 (SKAI_T19_MDU_DEPLOY_BLOCK Q1 [H]): DEPLOY's leave - the unit leaves its formation (oi_stop_hold). The battle AI
    // drops it from its object follows (BattleAi::follow_drop, the port's stand-in for the formation's kind-3 re-path
    // 0x4192b0), so the follow's 30-frame re-path no longer moves - and undeploys - a unit DEPLOY just stopped. Null: none.
    void set_formation_leave(std::function<void(objects::ObjectId)> fn) { formation_leave_ = std::move(fn); }
    // True for the ability ids whose command raises 0xb on the unit before executing (0x570a50 list, §7.3.3 item 1).
    static bool ability_raises_order_replaced(uint8_t ability);
    // q6 t19 (SKIRMISH_SETUP §3 / §3.1): a finished land tactical build (not DUMMY_UPGRADE) never spawns: 0x27fad0 appends
    // the type to the player's reinforcement pool (a reserve participant with no galactic counterpart, built = true, key
    // kBuiltReserveKeyBase + its participant index) and signal 0x22 tells the build task it completed
    // (records().production_done()).
    static constexpr objects::ObjectId kBuiltReserveKeyBase = 0x01000000;
    // Appends `type` to `owner`'s pool (above). False (nothing added) when the battle finished or a type it spawns is not
    // in this battle's tables. Returns the key through `key`.
    bool add_built_reserve(int32_t owner, uint32_t type, objects::ObjectId& key);
    // a landing object still waiting for its footprint to clear (state 4: model hidden) [port: no renderer reads
    // it yet]; the landing objects of `player` that have not finished their unload (timed mode; untimed ones finish at the
    // order).
    bool landing_hidden(objects::ObjectId landing) const;
    // #754 (#710 slice 1; legacy MCX4_T11_T12_RE_ANSWERS B2 note step 3, FIGHTER_FLYING §7.4 [H]): the units that ride
    // inside a flagship (BattleRequest forces' flagship_contents, space). Retail creates each at the flagship and adds it
    // to its contents (0x379d30): hidden at the host, out of the player's list, the coordinators and the object grid.
    // [port] a contained unit has no battle object while it is inside - nothing can see, select, target or move it - so
    // it is a record: the galactic unit, its flagship's galactic id, the owner. contained_host(i) is the flagship's
    // battle unit (kNoObjectId when it is not, or no longer, in the battle).
    // #755 (0x37a060, FIGHTER_FLYING §7.4 [H]): the host's death releases its contents at the host's position and
    // orientation, active again. [port] the release is the participant's deploy there (the space reinforcement drop's
    // path without its arrival steps), after the deaths of the next consume_events pass (the host's own): the record turns
    // Pending at the death and Released at the deploy; the released unit is then an ordinary battle participant. Only a
    // death (Die) releases: a silent removal (Remove_From_World) and a retreat (#756) keep the record Inside. [port] a
    // host killed outside consume_events (a script kill: consume_kill_events) on a battle's last frame releases nothing.
    // #757 (the battle end): an Inside record survives with its host (or a retreated host) and the galaxy keeps the unit;
    // a Released one follows its participant (a dead hero is a battle loss). Lost: the host died after its side's
    // post-retreat (vf11 0x5335f0 [H] removes what is neither retreated nor inside a retreated flagship), so the
    // contents are not created and the unit is a battle loss (result_.destroyed).
    enum class ContainedState : uint8_t { Inside, Pending, Released, Lost };
    static constexpr uint32_t kNoParticipant = 0xFFFFFFFFu;
    struct ContainedUnit {
        objects::ObjectId galactic = objects::kNoObjectId;
        objects::ObjectId flagship = objects::kNoObjectId;  // galactic id
        int32_t owner = -1;
        uint32_t type = 0;
        ContainedState state = ContainedState::Inside;
        Vec3 at{}, face{};          // the host's position and facing at its death (Pending / Released)
        uint32_t participant = kNoParticipant;  // Released: the participant the deploy created (none: the unit was gone)
    };
    const std::vector<ContainedUnit>& contained() const { return contained_; }
    // #685 row 1 (0x2a00b0, the campaign land arrival [H]; MCX4_T10 §4, TRL2_A §2.2 via the #685 RE comments): a start
    // unit whose type has Stay_In_Transport_During_Ground_Battle and no Unique_Ground_Unit goes into the friendly structure
    // whose type has Can_Contain_Heroes_During_Ground_Battle with the highest health (a garrison contents add 0x379d30 with
    // no capacity test; the host's death releases it, 0x37a060), else into its transport. hero_holder is that pick: the
    // live, not dying object of `owner` in `mode` with the flag and the highest health ([port] the first in object order on
    // a tie; "friendly" read as the same owner), kNoObjectId when none. [port] Nothing places a unit there yet: the port
    // keeps the unit on the field (population_used), because which arrivals take the branch (a transport's contents, not a
    // lone galactic hero) and the transport fallback are [M] and the retail decompile is missing (2026-12-06). Read-only.
    objects::ObjectId hero_holder(const TacticalMode& mode, int32_t owner) const;
    objects::ObjectId contained_host(size_t i) const;
    uint32_t landings_in_flight(int32_t player) const;
    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §15 / §16a [H]): Apply_Elevated_Vulnerability (0x3a8550) on a combat unit - one
    // appended Defense entry "Elevated_Vulnerability" (category 0, value = the mode's factor, for its duration; source = the
    // unit). Called for the members of a land landing's team unload steps (unless reinforcement_vulnerability_disabled for
    // the landing owner), its single-object steps (not gated) and every unit of a space reinforcement drop (0x2bf2d0).
    void apply_elevated_vulnerability(objects::ObjectId id);
    // The gate 0x527f00 of the transport unload step: an applied Battlefield_Modifier with Disable_Reinforcement_Vulnerability
    // covers `player` (its owner, or with Apply_To_All_Allies any player allied with the owner). [port] Read from the applied
    // specials of the battle's ability objects; a Reverse_Application_Logic source is not counted.
    bool reinforcement_vulnerability_disabled(int32_t player) const;
    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §19, A1_READINGS §35.2 state 4, clearance 0x642ef0 [H]): in a skirmish a timed landing
    // waits hidden at least this many frames after its attach: Skirmish_Reinforcement_Delay_Frames scaled by the player's
    // Reinforcement_Time_Multiplier list (int(F x (1 + r)), r = the reduced m - 1 entries). 0 outside a skirmish.
    uint32_t landing_clearance_delay(int32_t player) const;
    // The Dummy_Barrage_Target of a position-targeted ability for `player` (command 57; Lua Activate_Ability with a
    // position through ObjectBridge::spawn_ability_target). Returns its id, kNoObjectId when the type is missing.
    objects::ObjectId spawn_dummy_target(TacticalMode& mode, int32_t player, Vec3 at, SimRng& rng);
    // --- end L1/S4 wave 2b ---

    // --- S4 garrisons, structure capture, story feeds (owner: S4 agent; tactical_battle_garrison.cpp) ---
    // legacy docs/re/L1_S4_REMAINING.md §3.5 / §4.1 / §4.2 (rules in engine/tactical/garrison garrison.hpp / capture.hpp).
    // Garrison hosts (GARRISON_VEHICLE / STRUCTURE / HOVER, CanContainGarrison) and occupants (GARRISON_UNIT) are
    // registered at deploy; map placements with CAPTURE_POINT or a garrison behaviour and no locomotor are spawned
    // (owner: the galaxy's neutral player [port]) and registered. Commands Garrison (52: unit + host = enter, unit +
    // 0x3FFFFF = leave, 0x3FFFFF unit + host = eject all) and MoveToGarrison (55: a = host, b / c = units [port field use])
    // reach handle_command. Each tick (after the combat events): dead / retreated hosts eject (or kill), approaches /
    // entering units advance (movement removed, kUnitGarrisoned, position = the host's, fire range x garrisoned
    // multiplier, or no fire without GarrisonCanFire [port: FireRange -1000]), exits re-enter movement at the exit point;
    // capture points change owner (store, trees, battle side). Story feeds: records() (story_garrisoned, story_captured,
    // story_vacated).
    // #474 (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Garrison respawn counter", 0x287e70 -> 0x311a60 [H]): the fill of
    // `player`'s start-force re-delivery timer, elapsed / Garrison_Reinforcement_Delay_Seconds (0 when it arms, towards 1
    // at expiry), or -1 while no timer runs (the counter is hidden).
    float garrison_respawn(int32_t player) const;
    // #475 (TACTICAL_COMMANDBAR_COMPONENTS.md "Overhead status record", 0x31de70 [H]): what the overhead status icons of
    // a hovered / selected unit read. All zero for an unknown id.
    struct UnitHudStatus {
        bool bribed = false;         // obj +0x3cc: converted by a Tactical_Bribe (AbilitySystem::bribed)
        int32_t bombs = 0;           // obj +0x328 over the team: live projectiles stuck to it with Friendly_Damage_Amount > 0
        bool garrison_flag = false;  // obj +0x3a2 & 2 (spawned), or [port] a skirmish start-force unit (SkGarrison ids)
        int32_t garrison_slots = 0;  // Num_Garrison_Slots of a garrison holder
        int32_t garrison_used = 0;   // slots taken: the occupants' summed Garrison_Value (capacity - free)
        // #296 lt_weather_icon (gate 0x2f9950 [H], docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "lt_weather_icon"): the current
        // weather's accuracy modifier for the unit's weapon (its Projectile_Types entry at the weapon index, category
        // ROCKET / MPTL_ROCKET / LASER; a TURRET object also ROCKET's) and its sight modifier (Weather_Category). 1.0
        // without weather (or below the 0.5 blend), for a Weatherproof owner and for other categories. The host compares
        // them with GameConstants Min_Accuracy_For_Icon / Min_Sight_Range_For_Icon.
        float weather_accuracy = 1.0f;
        float weather_sight = 1.0f;
        // #296 surface_mod_icon (CombatSystem::surface_icon_step): the surface under the unit (0: none / space / no
        // SURFACE_FX instance) and what entering it does to the icon string - `surface_icon_keep`: the previous one stays,
        // else `surface_icon` ("" = cleared). The host applies it when the surface changes (retail keeps the string per
        // object; the port's sim does not, so the host holds it).
        uint32_t surface = 0;
        bool surface_icon_keep = true;
        std::string surface_icon;
    };
    UnitHudStatus unit_hud_status(objects::ObjectId id) const;
    // #478 (presentation read; the skirmish_upgrade sidebar 0x317480 [H], docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md):
    // for `player` (the local player):
    // - completed: the live DUMMY_UPGRADE objects of the player and its allies (0x2823e0: relation 0) whose type has
    //   Show_In_Sidebar_When_Complete, in object order [M: retail's DUMMY_UPGRADE list is in insertion order];
    // - building: the head order of each production queue (Tactical_Units, Tactical_Upgrades) of the player and its
    //   allies, in player order, whose type has DUMMY_UPGRADE (generic set) and Show_In_Sidebar_While_Building, with its
    //   built fraction;
    // - weather_icon: land, weather intensity over 0.5: the current type's WeatherModifiers Icon_Name (0x468860 [M]);
    // - interdicted: a space battle outside a skirmish whose retreat refusal for the player is 3 (0x2ded90).
    struct SidebarFeed {
        std::vector<objects::TypeIndex> completed;
        std::vector<std::pair<objects::TypeIndex, float>> building;
        std::string weather_icon;
        bool interdicted = false;
    };
    void sidebar_feed(int32_t player, SidebarFeed& out) const;
    // Garrison API for the Lua bindings (Can_Garrison / Garrison / Leave_Garrison / Eject_Garrison / Can_Garrison_Fire /
    // Is_In_Garrison / Get_Garrisoned_Units). Orders: `player` = the units' owner (script orders pass the unit's owner);
    // units must be live battle units of that player. can_garrison = the Lua Can_Garrison rule (legacy docs/re/L1_S4_REMAINING.md §2.5:
    // free - reserved - value > 0). order_garrison (Lua Garrison / command 55 / 52): units with matching masks walk to
    // the host's approach point and enter after the entering fade; InvalidTarget (not a host / hostile) / InvalidUnit
    // (none can). order_leave_garrison: units inside leave now (an approach is cancelled). eject_garrison: every
    // occupant leaves (Eject_Garrison).
    bool can_garrison(objects::ObjectId unit, objects::ObjectId holder) const;
    bool can_garrison_fire(objects::ObjectId id) const;
    objects::ObjectId garrison_holder_of(objects::ObjectId unit) const;  // kNoObjectId when not inside
    // Read-only "contained by" query for the renderer snapshot (render sim_snapshot.hpp apply_contained): the garrison host
    // of a battle object, kNoObjectId when it is not contained (transports are not modelled in battles).
    objects::ObjectId contained_by(objects::ObjectId id) const { return garrison_holder_of(id); }
    std::vector<objects::ObjectId> garrisoned_units(objects::ObjectId holder) const;  // entry order
    commands::RejectReason order_garrison(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                          objects::ObjectId holder, SimRng& rng);
    commands::RejectReason order_leave_garrison(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units);
    uint32_t eject_garrison(TacticalMode& mode, objects::ObjectId holder);
    const tactical::garrison::GarrisonSystem& garrison() const { return garrison_; }
    const tactical::garrison::CapturePointSystem* captures() const { return captures_.get(); }
    // --- end S4 ---

    // --- integration fixes: human order API (alamo_game battle_orders.cpp) ---
    // Player commands on the battle's MovementSystem / CombatSystem with the rules BattleAi applies to the tactical
    // AI's orders (battle_ai.hpp). `units`: object ids in selection order; only live, non-retreated battle units
    // owned by `player` (store owner) count, others are skipped, a repeated id counts once. Returns None when at
    // least one unit was ordered; NotAllowed once finished(); InvalidPosition (non-finite point), InvalidTarget
    // (missing / dead / retreated / non-enemy target), InvalidUnit (no eligible unit). Call in the command phase
    // (between ticks) with the synced RNG; nothing is ordered on a reject.
    //  order_move: one MovementSystem::move of the movable units to (x, y) clamped to the mode bounds (formation
    //    move, optional facing in degrees); attack orders cleared unless `attack_move` (CombatSystem keeps
    //    targeting on its own, BattleAi's LuaOrder AttackMove).
    //  order_attack: CombatSystem::order_attack on each unit with a weapon (hardpoint_type >= 0: the target's first
    //    targetable hard point of that HardPointType, else the system's choice); a movable attacker further than
    //    80 % of max(attack range, 100) moves to 70 % of it on the line to the target.
    //  order_move_to_object: MoveToObject / Escort / Guard [port: MovementSystem has no follow / guard state]: an
    //    order_move to the target object's current position (the target itself is never moved).
    //  order_stop: MovementSystem::stop on the movable units, attack orders cleared, order queues cleared.
    // `queued` ([port: Gabriel] queueable unit actions, the command's EventData::queued()): false = the units'
    // order queues are cleared and the order runs at once (as before); true = appended after each unit's current
    // order. A unit that is idle with an empty queue starts a queued order at once. See "order queue" below.
    // `move_flags` (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §3.2): the move event's 8-bit flags, copied unchanged into MoveOrder::flags
    // (0x04 player order, 0x01 attack-move, 0x02 guard-move, 0x08 waypoint append, 0x80 double-click); AI / Lua moves 0.
    // `switch_locomotor` (MOVEMENT §3.1.1 / §6.2): the MoveToPosition 1-bit field. The units with
    // Uses_Multiple_Locomotors swap to their secondary (jetpack) locomotor first (MoveOrder::switch_locomotor; a queued
    // order swaps them at once and queues the move). Parity only: no FoC sender sets it.
    commands::RejectReason order_move(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float x, float y,
                                      SimRng& rng, float facing_deg = tactical::movement::kNoFacing, bool attack_move = false,
                                      bool queued = false, uint8_t move_flags = 0, bool switch_locomotor = false);
    // [port: Gabriel 2026-11-13] Fleet cohesion: a per-player setting, not in retail. Tight: the player's space move orders
    // (order_move and the queued moves it runs later) keep the fleet together - every ship that is not a fighter flies at
    // the slowest such ship's speed (mv::MoveOrder::cohesion_tight). Loose (the default): retail behaviour, each ship at
    // its own speed. Set by the port event kFleetCohesionSubtype (GameSession); saved in the battle state (version 13).
    // AI, Lua and script moves are never tight. Land ignores it (land group moves already share the slowest speed).
    void set_fleet_cohesion(uint8_t player, bool tight);
    // skm2 t01 (SKIRMISH_SETUP 1.1, Set_Difficulty): the galaxy's AI difficulty row of `player` changed; the combat takes its
    // damage / health / shield multipliers (live units rescaled, CombatSystem::set_player_difficulty). Serial (command
    // phase); nothing before setup.
    void refresh_ai_difficulty(int32_t player);
    bool fleet_cohesion(uint8_t player) const { return player < fleet_cohesion_.size() && fleet_cohesion_[player] != 0; }
    // Facing event (id 20, legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.2: a land drag that started on a selected unit; rotate only) [port:
    // MovementSystem has no turn-in-place order]: one single-unit move per eligible movable unit (selection order) to its
    // own position with final facing `facing_deg`; attack orders and order queues are kept.
    commands::RejectReason order_facing(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float facing_deg,
                                        SimRng& rng);
    // `hardpoint` = a hard point index of the target (CombatSystem::order_attack; -1 = the system's choice).
    commands::RejectReason order_attack(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                        objects::ObjectId target, SimRng& rng, int32_t hardpoint = -1, bool queued = false);
    commands::RejectReason order_move_to_object(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                                objects::ObjectId target, SimRng& rng, bool attack_move = false, bool queued = false);
    commands::RejectReason order_stop(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units);
    // ---- [port] Fleet groups, phase 1 (sim/fleet_groups.hpp; docs/DECISIONS.md "Fleet groups: exception to the
    // current focus"). Off by default: while off, fleet_group_command is NotAllowed, fleet_order_move passes every unit through
    // (`rest`) and nothing reaches the CRC or a save. The host enables it before the first tick (CampaignBattles).
    void enable_fleet_groups(bool on) { fleet_on_ = on; }
    bool fleet_groups_enabled() const { return fleet_on_; }
    const FleetGroups& fleet_groups() const { return fleet_; }
    // #645 (presentation read): the group `player`'s reserve `reserve` would join if it arrived now: its pick (a group id,
    // commands::kAssignNoGroup), else the galactic-fleet rule's result: the player's oldest group of the reserve's
    // galactic fleet with room, else kAssignDefault (a new group) while the player has room for one, else kAssignNoGroup
    // (also with no galactic fleet, or not the player's reserve). `picked` says which.
    uint16_t fleet_reserve_group(int32_t player, objects::ObjectId reserve, bool& picked) const;
    // A kFleetGroupSubtype payload for `player`, applied to the player's live movable battle units in `selection`.
    commands::RejectReason fleet_group_command(TacticalMode& mode, uint8_t player, std::span<const uint8_t> data,
                                               std::span<const objects::ObjectId> selection);
    // A human move order: the members of `player`'s locked groups among `units` get one order_move each to their slot (in
    // group order, ascending id); the other units are returned in `rest` (selection order) for the caller's normal move.
    // Queued moves are not expanded (all of `units` goes to `rest`). `moved` = how many locked groups were ordered.
    void fleet_order_move(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float x, float y, SimRng& rng,
                          float facing_deg, bool attack_move, bool queued, uint8_t move_flags, std::vector<objects::ObjectId>& rest,
                          uint32_t& moved);
    // [port: Gabriel, #179] The locked moves fleet_order_move would issue for these arguments (the same plan), changing
    // nothing: the host's move preview. Empty while fleet groups are off or the battle is over.
    std::vector<FleetGroups::LockedMove> fleet_move_preview(const TacticalMode& mode, uint8_t player,
                                                            std::span<const objects::ObjectId> units, float x, float y,
                                                            float facing_deg) const;
    // Any other order to these units stops their locked group's running move.
    void fleet_interrupt(std::span<const objects::ObjectId> units) {
        if (fleet_on_) fleet_.interrupt(units);
    }
    void write_fleet_groups(ByteWriter& w) const { fleet_.write(w); }
    bool read_fleet_groups(ByteReader& r) { return fleet_.read(r); }
    // The target's first targetable hard point of HardPointType `type` (Attack ref2 = 1 + type), -1 when none.
    int32_t first_hardpoint_of_type(objects::ObjectId target, int32_t type) const;
    // True when `player`'s units are left to commands (BattleConfig::skip_human_units and a human galactic player).
    bool commanded_by_player(int32_t player) const;
    // bkt1 t07 [port]: the stand-in orders (issue_orders, BattleAi::standin_orders: an attack on the nearest enemy
    // anywhere on the map, for the sides without a tactical AI - in vanilla the headless 'human' participant) drive only
    // the battle's attacker and defender. A third party (a story / hostile / native owner, Participant::third or a Lua
    // spawn) has no AI in retail either: its units idle and fire at what their own targeting acquires in range. aitac t08:
    // land and space; a skirmish map battle's slot players (slots 2.. too) count as sides.
    bool standin_owner(int32_t player) const;
    // OI follow-up t03 (A1_READINGS §28.9): movement locked (0x39ad40) = the abilities' share of the obj +0x3a8 counter,
    // or a share a Lua bridge reports (Lock_Current_Orders, a running Divert). The lock never changes speed: a group move
    // (player commands, AI orders, the stand-in) leaves locked units out and they keep their current order; ability
    // moves (CONFUSE, HUNT, JET_PACK) are not filtered.
    bool movement_locked(objects::ObjectId id) const;
    // Registered per bridge owner `key` (an empty fn removes it; the battle outlives its AI / story bridges).
    void set_script_movement_lock(const void* key, std::function<bool(objects::ObjectId)> fn);
    bool script_movement_locked(objects::ObjectId id) const;  // the bridges' shares only
    // the Lua object-state setters that change the sim (Prevent_All_Fire, Suspend_Locomotor, Set_Cannot_Be_Killed,
    // Override_Max_Speed). A bridge answers per object id (the unit and its team container are both asked; a flag of either
    // applies, the lowest non-negative max_speed wins). Registered per bridge owner `key`, like the movement lock.
    struct ScriptUnitControl {
        bool no_fire = false, loco_suspended = false, cannot_die = false;
        bool limbo = false, capture_disabled = false;  // Set_In_Limbo; Disable_Capture (read through the capture service)
        float max_speed = -1.0f;  // < 0 = none
    };
    void set_script_unit_control(const void* key, std::function<ScriptUnitControl(objects::ObjectId)> fn);
    ScriptUnitControl script_unit_control(objects::ObjectId id) const;
    // Lua Prevent_Opportunity_Fire (legacy docs/re/STY1_OBJECT_SETTERS_RE_ANSWERS.md §1): the incognito bit on the object and, first,
    // on every member of its TEAM container. An edge (damage clears it), so the bridge calls it when the setter runs.
    void script_opportunity_fire(objects::ObjectId id, bool on);
    // s78n t06 review: the hero clash's share of the lock (+0x3b4, HERO_CLASH §3.2) while it is held. release_hero_clash_lock
    // = a Lua Unlock_Current_Orders through the hero's land TEAM object (A1_READINGS §28.9 item 4: retail's decrement of
    // the member's counter): the hero's movement orders are free again while +0x3b4 stays set (until the clash release
    // clears both). False when the clash holds no share.
    bool hero_clash_locked(objects::ObjectId id) const;
    bool release_hero_clash_lock(objects::ObjectId id);
    // cu8l t02 (CU8K_T02_T06_RE §3 rule 6): a Lua Lock_Current_Orders that took the obj +0x3a8 counter 0 -> 1 (the bridge's
    // script share, lua::ScriptMovementHooks::movement_first_lock): the first lock's split / adopt (at most one draw of
    // the battle's synced RNG, at the call).
    void script_first_lock(TacticalMode& mode, objects::ObjectId id);
    // --- end human order API ---

    // --- P host (owner: game host agent): human reinforcements ---
    // The undeployed reserve participants of `player` (participant order): the tactical HUD's reinforcement pad.
    struct Reserve {
        objects::ObjectId galactic_id = objects::kNoObjectId;  // Reinforce event "unit"
        uint32_t type = 0;
        float population = 0.0f;
        uint32_t units = 0;  // tactical objects it spawns
    };
    std::vector<Reserve> reserves(int32_t player) const;
    // Tactical HUD population (ui ask 7, presentation reads): the population of `player`'s live, not retreated deployed
    // participants (the reinforcement cap rule's count) and the cap: space Space_Tactical_Unit_Cap; land (#1039) the
    // AI_GALACTIC_3 §3.3 rule below over the battle mode's objects (-1 before setup).
    // trl2 t02 (BKG1_RE_ANSWERS §7.1, used 0x2aba70 / registration 0x29bcd0 [H]): on land, used is the float32 sum, in
    // registration (object id) order, of the shares of `player`'s registered live objects: a company member holds
    // Population_Value / (its company's Company_Units count), a single object its whole Population_Value, a timed landing
    // object still landing or unloading the whole carried company's (its members out so far count only once the unload
    // finishes); skirmish start forces are never registered. The sum is (int)sum, plus 1 when its fraction exceeds
    // Allow_Reinforcement_Percentage_Normalized (FoC 0.0: any fraction rounds up).
    float population_used(int32_t player) const;
    float population_cap(int32_t player) const;
    // The land tactical cap (AI_GALACTIC_3 §3.3 [H]; BattleAi::population_cap and the HUD both read it): campaign = the
    // defender Max_Ground_Forces_On_Planet, any other player min(that, capacity), capacity = Base_Population_Capacity +
    // Σ Additional_Population_Capacity of the player's active objects in `st`; skirmish = min(capacity with the allies'
    // objects too, Land_Skirmish_Unit_Cap_By_Player_Count at the player count).
    float land_population_cap(int32_t player, const objects::ObjectStore& st, const objects::GameObjectTypes& types) const;
    // World unit icons (ui ask 4, presentation read; QA U7): every live, not retreated, movable unit with the id standing
    // for its marker - the first such unit (ascending id) of its team container, else of its participant. A hangar-launched
    // squadron's members are one participant each, so the container decides. Ascending unit id.
    struct IconLink {
        objects::ObjectId unit = objects::kNoObjectId, squad = objects::kNoObjectId;
    };
    std::vector<IconLink> icon_links() const;
    // Reinforce (legacy docs/re/COMMANDS.md id 12) from a human player or the tactical AI: reinforce_gate (owner, undeployed
    // reserve, the side not retreating, #1168 the room rule 0x2b03e0 on land and in space -> QueueFull). Space: the members by the free-placement ring search
    // (space_member_spots), else in rows of 6 around (x, y) clamped to the mode bounds [port]. Land (TACTICAL_GAPS §4.2.2 item 5: ReinforceEventClass Execute 0x403cb0): the drop
    // validity is re-run (land_drop_valid, movers block only for a human issuer); a refused drop is refused whole
    // (InvalidPosition: nothing moved or clamped, the unit stays in the pool); else the members spawn at the layout's
    // slots. a1i t04 (A1_READINGS §35): a company with a Company_Transport_Unit lands in a landing object (its
    // Landing_Transport_Variant, TRANSPORT_LANDING, carried type = the company) at (x, y); the members spawn at the unload
    // offsets (team grid 3.0 x the team bounds) and the landing object leaves after the unload steps' timers
    // (BattleConfig::landing_unload_timed: the company stays inside and landing_service unloads it step by step). a1i t05
    // (§35.4 item 3): a campaign battle refuses (NotAllowed) a type with Stay_In_Transport_During_Ground_Battle or one the
    // battle planet restricts; the "battle decided" gate stays [M]. Command phase, synced RNG. InvalidUnit when
    // `galactic_id` is not one of the player's reserves.
    // `script` (#1174, Lua Reinforce_Unit through script_reinforce): the drop spot was already chosen, so the gate, the drop
    // validity re-run and the campaign type refusals are skipped.
    commands::RejectReason order_reinforce(TacticalMode& mode, uint8_t player, objects::ObjectId galactic_id, float x, float y,
                                           SimRng& rng, bool script = false);
    // a1g t04 follow-up: land_drop_shape / drop_half_extents with this battle's data. The layout yaw of a side =
    // its entry-facing record (mode +0x288, TACTICAL_GAPS §4.2.2 item 1): the yaw of the defender's first Defending Forces
    // marker, of the chosen Attacker Entry marker (only with attacker start units), else 0.
    LandDropShape land_drop_shape(uint32_t company_type) const;
    void drop_half_extents(uint32_t type, float& hx, float& hy) const;
    float drop_yaw(uint8_t side) const;
    // a1g t04 follow-up / a1h t06 - land drop validity (TACTICAL_GAPS §4.2.1, §4.2.2; LandMode vf80 0x3b5f60 -> 0x3b6170,
    // force 0, check-radius): the reserve entry `key` of `player` (not deployed) laid out by land_drop_layout around (x, y),
    // turned by the side's drop yaw. True only when EVERY slot passes: inside the playable box [port] and passable for its
    // (substituted) member's MovementClass; not fogged for `player` (fog builds); its oriented box clear of every blocking
    // object's footprint box (after the formation-box broad phase); the reinforcement radii (land_drop_radius_ok;
    // `use_reinforcement_points` = GameConstants Use_Reinforcement_Points). Blocking objects = the object tree GOM +0xd8: live objects of any owner whose type has
    // Collidable_By_Projectile_Living (death clones: _Dead), minus PROXIMITY_MINE objects; an AI issuer (`human` false)
    // ignores movers (a locomotor and no LAND_OBSTACLE) and counts landing transports; a human issuer counts movers and
    // ignores TRANSPORT_LANDING objects except persistent ones (Create_Cinematic_Transport persist). Footprint =
    // position + R(yaw)(Custom_Hard_X/YExtent_Offset x Scale_Factor), half extents drop_half_extents, or the deployed
    // extents (drop_deployed_extents) while a Deploys type with a locomotor is deploying / deployed (0x396850
    // rule 2; Walk state 0x18 / 0x19).
    // Unknown entry -> false. Space battles -> true.
    bool land_drop_valid(const TacticalMode& mode, int32_t player, objects::ObjectId key, float x, float y, bool human,
                         bool use_reinforcement_points) const;
    // #1169 - space drop validity (TACTICAL_GAPS §4.2, SpaceMode vf80 0x4d6fd0 [H]), one test for the human command, the
    // HUD preview and the tactical AI: the reserve entry `key` of `player` (not deployed) at (x, y) is refused outside the
    // mode's playable box; inside the Reinforcement_Prevention_Radius of a live object whose owner is not allied (no owner,
    // or an enemy in the combat relation table; fog on or off); fogged for `player` (force 1, fog builds); or when the space
    // occupancy sweep (SpaceOccupancy::query_segment, statics included [M]) of the type's movement radius from
    // (x, y) - sweep x (cos, sin)(facing_deg) to (x, y) over frames [now, now + 115] on its Space_Layer (0 -> 4) | 8 hits a
    // reservation. Unknown entry or no movement -> false.
    bool space_drop_valid(const TacticalMode& mode, int32_t player, objects::ObjectId key, float x, float y, float facing_deg,
                          float sweep) const;
    // The yaw in degrees of `player`'s side entry facing (side_facing of its first participant's side; side 0 without one):
    // the facing a space drop is swept along.
    float space_drop_facing_deg(int32_t player) const;
    // The reinforcement-radius inputs land_drop_valid checks for `player` (TACTICAL_GAPS §4.2.1 test 4, GOM list +0x2f0):
    // every active object of `st` with a Reinforcement_Enabling_Radius or _Prevention_Radius, in GOM order. Read-only.
    std::vector<LandDropRadiusObject> land_drop_radius_objects(const objects::ObjectStore& st, int32_t player) const;
    // land_drop_valid test 3's blocker filter and footprint (0x3b6170 dc:656398-656492, 0x38de80 [H]): true when `h` is a
    // blocking object for a drop by a human (`human`) or AI issuer, with its footprint box in `out`.
    bool land_drop_blocker(const objects::ObjectStore& st, objects::ObjectHandle h, bool human, DropBox& out) const;
    // #1291 slice 2 (the #1291 RE comment, 0x3b6170 step 3 as the setup drag 0x3bd840 calls it [H]): the overlap test of a
    // setup-phase drop of `unit` at (x, y). The setup flags are those of a human issuer (movers count, landing transports
    // only when persistent, mines never); the dragged unit itself is skipped. The slot box = the unit's half extents
    // (drop_half_extents of its type) at (x, y) along yaw 0 ([port] the one-unit group: 0x20acd0 of the centre to its
    // own slot). No passability term (retail's 0x50e120 is a stub), no reinforcement radii (param_6 = 0); the fog term
    // is the app's (setup_drag_valid). Space, no movement, or an unknown unit -> true.
    bool setup_drop_clear(const TacticalMode& mode, objects::ObjectId unit, float x, float y) const;
    float player_drop_yaw(int32_t player) const {
        for (uint8_t s = 1; s < side_count(); ++s)  // a skirmish slot's own side; anyone else side 0's
            if (side_player(s) == player) return drop_yaw(s);
        return drop_yaw(0);
    }
    // ui3 t04 (presentation reads between ticks: the checks of order_reinforce, nothing changed). reinforce_block: None when
    // `player`'s reserve `galactic_id` could be called now - else InvalidUnit (not an undeployed reserve of the player),
    // NotAllowed (finished, its side retreating, a campaign type that stays in its transport / the
    // planet restricts), QueueFull (#1168: no room, land or space - reinforce_gate). reinforce_point_ok: the drop point test of a human Reinforce at (x, y)
    // (land: land_drop_valid with movers counted and Use_Reinforcement_Points; space: fog_reinforce_point_ok).
    commands::RejectReason reinforce_block(int32_t player, objects::ObjectId galactic_id) const;
    // #1168 (AI_GALACTIC_3 §3.3 [H], room test 0x2b03e0): room for a type of population `pop` = no cap (< 0) or
    // (int)(pop + 0.5) <= cap - max(used, 0), `used` the rounded count (population_used). The one room rule of the HUD
    // read, the Reinforce command, the stand-in deploy and BattleAi's Reinforce validation.
    static bool reinforce_room(float pop, float used, float cap);
    // #1168 (TACTICAL_GAPS §4.2.2 item 5, ReinforceEvent Execute 0x403cb0): may participant `part` (an undeployed reserve of
    // `player`) come in now? InvalidUnit (not one), NotAllowed (DISABLE_REINFORCEMENTS, finished, no movement, its side
    // retreating; #1176 not the hyperspace hold), QueueFull (no room: reinforce_room against population_used and the cap - on land
    // land_population_cap over `mode`'s objects, population_cap when `mode` is null), else None. Land and space, every issuer.
    commands::RejectReason reinforce_gate(int32_t player, uint32_t part, const TacticalMode* mode) const;
    bool reinforce_point_ok(const TacticalMode& mode, int32_t player, objects::ObjectId galactic_id, float x, float y) const;
    // s78i t02 (TACTICAL_COMBAT §3.1.1 "other spawns"): the facing the reinforcement creators give `player`'s new objects:
    // its side's entry-facing record (mode +0x288), +X when the record is zero or the player has no side.
    Vec3 player_drop_facing(int32_t player) const;
    // --- end P host ---

    // --- [port: Gabriel] queueable unit actions: the per-unit order queue (docs/DECISIONS.md "Camera and controls") ---
    // Each battle object (unit or ability team container) has a queue of pending orders behind its current one.
    // A queued command (order_* with queued = true; ability commands 40 / 43 / 57 / 58 with EventData::queued())
    // appends one entry per eligible unit (one `group` serial per command); a plain command clears the queues of
    // its units; order_stop clears them. Each tick, after the combat events (tick step 5b), every unit whose
    // current order completed pops its next entry: Move / MoveToObject complete on arrival (no movement goal),
    // Attack when the target is dead / gone or its ordered hard point destroyed, Ability when no ability is
    // pending; before the first popped entry the current order is the unit's live state (moving, an ordered
    // attack on a live target, a pending ability). Entries popped in the same pass with the same group and player
    // start together (one formation move / one ability command, ascending id); entries whose target died are
    // dropped and the next one is tried (at most 8 passes per tick). Dead / retreated units lose their queue.
    // Serial code, synced RNG only: identical for any worker count. In the frame CRC ("battle") once any order
    // was queued, so battles without queued orders keep their CRC stream.
    struct QueuedOrder {
        enum class Kind : uint8_t { Move, Attack, MoveToObject, Ability };
        Kind kind = Kind::Move;
        uint8_t player = 0;
        uint32_t group = 0;                             // issuing command serial
        objects::ObjectId target = objects::kNoObjectId; // Attack / MoveToObject / Ability 40 target
        int32_t hardpoint = -1;                          // Attack: hard point index (-1 any)
        float x = 0.0f, y = 0.0f;                        // Move: destination (clamped); Ability 57: ground point
        float facing = tactical::movement::kNoFacing;    // Move
        bool attack_move = false;                        // Move / MoveToObject: attack orders kept
        uint8_t flags = 0;                               // Move: the event's movement flags (MoveOrder::flags)
        commands::EventData ability;                     // Ability: the command (users / units replaced at start)
    };
    // The pending orders of `unit` behind its current one, in run order (HUD queue markers). Empty when none. #489: a land
    // unit's shift-queued waypoints in its formation's block stack come first (Move entries, the patrol loop listed once).
    std::vector<QueuedOrder> queued_orders(objects::ObjectId unit) const;
    // --- end queueable unit actions ---

    // --- L1 systems (owner: tactical-systems agent; tactical_battle_l1.cpp) ---
    // The systems behind lua::ScriptHooks (legacy docs/re/SCRIPT_GAPS.md §1-§3): special weapons, lobbing superweapons
    // and the tactical superweapon (tactical::abilities::SpecialWeaponSystem), hyperspace departures, timed engine
    // disables and teleport (tactical::movement::HyperspaceDepartures / EngineControl / MovementSystem::teleport).
    //  * Objects: battle units and objects spawned later (adopt_object, e.g. Spawn_Special_Weapon through the script
    //    spawn hook) whose type has SPECIAL_WEAPON / LOBBING_SUPERWEAPON / TACTICAL_SUPER_WEAPON in the mode's behaviour
    //    set get a pack; their weapon projectiles are in the battle tables (the constructor adds the mode's special-
    //    weapon types: space Is_Special_Weapon_In_Space + Special_Weapon_Index >= 0, land LOBBING_SUPERWEAPON).
    //  * Tick: hyperspace jumps + engine re-enables right after the movement commit (step 4), special-weapon volleys
    //    (CombatSystem::launch_projectile from the weapon's position) and the TSW state machine after the combat events.
    //  * CRC: in hash_abilities only once a pack / jump / engine entry exists (battles without them keep their bytes).
    // Ids are battle-store object ids; every call is serial (command phase / Lua service / tick).
    float sw_readiness(objects::ObjectId weapon) const;                     // < 0: no special-weapon pack
    bool sw_begin_targeting(objects::ObjectId weapon);
    bool sw_fire_at_object(const TacticalMode& mode, objects::ObjectId weapon, objects::ObjectId target);
    // #460 (0x491f80 / 0x386220 [H]): the special-weapon cursor and click test, with no readiness threshold. A
    // SPECIAL_WEAPON: SpecialWeaponSystem::can_target ("not allied": a neutral target passes); a space station with a
    // special-weapon hard point: CombatSystem::special_weapon_can_fire. False for anything else.
    bool sw_can_target(const TacticalMode& mode, objects::ObjectId weapon, objects::ObjectId target) const;
    bool sw_fire_lobbing_at(const TacticalMode& mode, objects::ObjectId weapon, Vec3 point);
    // SpecialWeaponsAllowed (0x527620): false once the battle planet is destroyed (in the galaxy, or by this battle's TSW).
    // then the player's Enable_Special_Weapons list (AbilitySystem PlayerGate::SpecialWeapons): empty -> allowed
    // in a campaign battle, refused in a skirmish (BattleConfig::skirmish); non-empty -> its AND and
    // CombatSystem::special_weapon_hp_enabled(player) (HARDPOINT_DISABLED §4).
    bool special_weapons_allowed(int32_t player) const;
    int32_t tsw_state(objects::ObjectId tsw) const;                         // < 0: not a TSW
    bool tsw_fire(objects::ObjectId tsw);                                   // 0x42a200 incl. the planet checks
    bool tsw_planet_ok() const;  // 0x42a720: the battle planet exists, is not destroyed, its type Planet_Is_Destroyable_By_TSW
    bool tsw_planet_destroyed() const { return l1_planet_destroyed_; }      // the TSW destroyed the battle planet
    // TSW planet destruction (legacy docs/re/TSW_PLANET_DESTROY.md): state 9 kills the target dummy (its Death_Explosions pick
    // for the neutral player) and latches the destroyed planet; the battle host then destroys the galactic planet in the
    // same tick (records().tsw_kill_owner() = the TSW owner on that tick, else -1; GalacticSim::tsw_destroy_planet) and, when the
    // leader test hit, calls set_tsw_story_victory(owner). State-10 end: every Death_By_TSW_Replacements entry at the
    // saved dummy transform (neutral). Victory hold (§2): while a TSW is in states 5..13 no victory check runs (retreat,
    // all destroyed, station / base, time limit); at the release the checks run once that frame, a pending story victory
    // first: (TSW owner, 0x10, the other side retreats).
    // adds the monitor record {0x10, player, 30 frames} and tests it (queued while held: it then fires at the
    // TSW's state-13 release). tsw_story_victory() = that player until the monitor declares (-1 none).
    void set_tsw_story_victory(int32_t player);
    int32_t tsw_story_victory() const { return l1_tsw_story_winner_; }
    bool victory_held() const { return victory_hold() > 0; }
    // --- tactical victory monitor (BT §3.1a; tactical_battle_victory.cpp) ---
    // Records (§2.5, registered at setup, countdown 210 frames): 0xb and 0xc for the attacker and the defender when their
    // faction is not Is_Neutral; 0xe for the attacker with Land_Base_Destruction_Forces_Retreat (land), 0xf for the attacker
    // with Space_Station_Destruction_Forces_Retreat (space); a skirmish map battle instead 0x13 (land) / 0x16 (space) per slot
    // player (SKIRMISH_SETUP §4). [port] 0xd and the AI 0x11 are not registered.
    // Tests (§3.1a item 2): 0xb only when a victory-relevant object (Victory_Relevant, else Land_ / Space_Victory_Relevant of
    // its own type) leaves player P - removal, death, owner change, a completed retreat - for every enemy E of P that is the
    // attacker or defender (ascending player id), then 0xe / 0xf; skirmish: 0x13 / 0x16 when the object is a base component.
    // E wins 0xb when no active victory-relevant object of an enemy of E is left (no behaviour, category or reserve test).
    // [port] losses are found at the end of each battle tick by comparing the relevant objects (id, owner) with the last
    // tick's: this tick's combat deaths first in death order, then the others by ascending id. A completed retreat releases
    // every hold (no replay) and tests 0xc at once. While held (count > 0) a test only queues {type, player} (no duplicates).
    // Declared: the record is copied, its countdown runs one per battle tick from the next tick; the battle finishes when
    // declared, the countdown <= 0 and the hold <= 0. Nothing is evaluated at frame 0 / 1, and a side that never had a
    // relevant object cannot lose by 0xb.
    // Story rewards (the host forwards them, BT §3.1a item 3): ENABLE_VICTORY (reward 0x1d): has_param && value == 0 -> hold
    // + 1; has_param && value != 0 -> release one level with replay, only while held; no Param1 -> nothing (value =
    // atoi(Reward_Param1)). VICTORY: player = the faction of Reward_Param1 (< 0: nothing; the host logs "Unable to find
    // faction %s to force victory"), short_silent = atoi(Reward_Param2) != 0; releases every hold without replay, adds {0x10,
    // player, 7 s (short: 1 s, silent)} and tests it (type 0x10 always passes). True when that test declared it.
    void reward_enable_victory(bool has_param, int32_t value);
    bool reward_victory(int32_t player, bool short_silent);
    // The hold counter (+0x5c; TSW fire / release included). Raise = max(0, h + 1); a TSW release = h - 1 (may go below 0).
    int32_t victory_hold() const;
    bool victory_declared() const { return vm_declared_; }
    uint8_t victory_declared_type() const { return vm_decl_.type; }     // monitor type (0x13 / 0x16 for skirmish)
    int32_t victory_declared_player() const { return vm_decl_.player; }
    bool victory_declared_silent() const { return vm_decl_.silent; }    // +0x15: no TEXT_WIN / LOSE_TACTICAL
    int32_t victory_countdown() const { return vm_countdown_; }
    size_t victory_queued() const { return vm_queue_.size(); }           // deferred {type, player} tests
    // ccpgt t02 (SKIRMISH_SETUP §4.2): BattleConfig::control_point_domination registers only {0x15, player} records (the slot
    // players on a skirmish map, else the attacker and the defender), so no other rule (elimination, retreat, base) can win.
    // 0x15 is tested only by the domination timer: a completed capture transition of a relevant point (CAPTURE_POINT with
    // Control_Point_Domination_Condition_Relevant) arms it for round(30 x Control_Point_Domination_Victory_Time_In_Secs) frames
    // (GameConstants, 30 s) when every other relevant point is allied (relation 0) with the new owner and its faction is
    // Is_Playable, else disarms it; each battle tick it counts down, at <= 0 it tests 0x15 for that player and disarms. E wins
    // 0x15 when its faction is playable, at least one relevant point exists and every one is allied with E (any owner, no
    // alive / Victory_Relevant test). The win then waits the record's 210-frame countdown. [port] the 30 / 15 / 5 s announcer
    // lines are the host's (presentation): control_point_timer() = frames left (-1 not armed), control_point_leader() = the
    // armed player (-1 none).
    int32_t control_point_timer() const { return vm_cp_armed_ ? vm_cp_timer_ : -1; }
    int32_t control_point_leader() const { return vm_cp_armed_ ? vm_cp_player_ : -1; }
    // --- end story t06 ---
    // Teleport (0x3a8f90): store, movement (stops the unit), combat, trees. False when the object is not alive.
    bool teleport(TacticalMode& mode, objects::ObjectId id, Vec3 position, Vec3 facing);
    // Locomotor vf +0x2a8(keep_parent_link, delay) (L1_S4_REMAINING §3.4): a live battle unit with a FIGHTER /
    // SIMPLE_SPACE locomotor stops at once and is killed delay + 90 frames later (STARSHIP_LOCOMOTOR: empty stub ->
    // false). keep_parent_link false (Start_Cinematic_Space_Retreat, Hyperspace_Away(false)): the galactic unit survives
    // (the battle counts it as retreated); true (Hyperspace_Away()): a death. False when not such a unit.
    bool hyperspace_out(objects::ObjectId id, int32_t delay_frames, bool keep_parent_link);
    // Are_Engines_Online: 1 / 0 for battle units with a locomotor (destroyed engines, timed disables), -1 otherwise.
    int32_t engines_online(objects::ObjectId id) const;
    // #76 t01: the type's active *_LOCOMOTOR behaviour token in this battle's mode (empty: none). Read-only.
    std::string_view locomotor_token(uint32_t type) const { return mv_locomotor_token(type); }
    // Locomotor_Set_Engines: disable for `seconds` (< 0 indefinitely); enable_engines = repair (not after destruction).
    bool disable_engines(objects::ObjectId id, float seconds);
    // cu8f t02 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.4): the energy-pool path (CombatHooks::engines_drained, inside Take_Damage). With
    // a locomotor: the timed disable (as disable_engines: expiry = max(old, now + int(30 t)), only while the engines are on
    // or a timed disable runs) and the current move stopped; then the moving, then the idle engine loop off (engine-loop
    // units). [port] the stop does not check the last waypoint's flag 0x10 [M]; signal 0x16 is not modelled.
    void energy_drain_engines(objects::ObjectId id, float seconds);
    bool enable_engines(objects::ObjectId id);
    // max(terrain height, water height) at (x, y) on land maps; space: -3e38 (no ground).
    float ground_height(float x, float y) const;
    // Frame count of clip `anim` (index 0) of the object's model in this mode (sim animation); 0 = unknown.
    uint32_t anim_clip_frames(const TacticalMode& mode, objects::ObjectId id, uint8_t anim) const;
    // sim frames a one-shot clip of `frames` at `fps` (speed 1) takes until it reports finished (anim::one_shot_frames;
    // 0 without the anim module).
    static uint32_t clip_finish_frames(uint32_t frames, float fps);
    // Frame count and fps of clip `anim` (a ModelAnimType id, index `variant`) of the object's model (OI t03 ability timings:
    // static clip data, never the playing clock). False without a sim animation, model or clip.
    bool anim_clip_info(const TacticalMode& mode, objects::ObjectId id, int32_t anim, uint32_t& frames, float& fps,
                        uint32_t variant = 0) const;
    // Plays clip `anim` (index `variant`, looping or one-shot) of the object from `start_fraction` at `speed`
    // (Create_Cinematic_Transport Land / Takeoff; sim animation only). False without a clip.
    bool play_clip(const TacticalMode& mode, objects::ObjectId id, uint8_t anim, float start_fraction, float speed, uint64_t global_frame,
                   bool loop = false, uint32_t variant = 0);
    // #57 t02: Play_Animation's index 0xFFFF (0x3a92f0, ANIM_PARTICLES A.4 item 3): a synced Get_Int(0, n - 1) from `rng`
    // when the object's model has n >= 2 variants of clip `anim`, else 0 with no draw (also with no `rng`). Counted on the
    // static clip data (anim_clip_info), so the draws are the same with and without the animation service.
    uint32_t clip_variant(const TacticalMode& mode, objects::ObjectId id, int32_t anim, SimRng* rng) const;
    // Space_Retreat_Unit_Increment_Wait_Frames per galactic faction index (load_retreat_increments below); 0 when unset.
    void set_retreat_increments(std::vector<int32_t> by_faction) { l1_retreat_increments_ = std::move(by_faction); }
    // Space_Retreat_Flight_Move_Increment per galactic faction index (the post-jump step); 500 [port] when unset.
    void set_retreat_flight_increments(std::vector<float> by_faction) { l1_flight_increments_ = std::move(by_faction); }
    float retreat_flight_increment(int32_t player) const;
    int32_t retreat_increment_frames(int32_t player) const;
    // A script-spawned object joins the L1 systems (special-weapon / TSW packs). Call after TacticalMode::spawn.
    void adopt_object(TacticalMode& mode, objects::ObjectHandle h);
    // q6 object scripts: Spawn_Unit of a game-object script (ObjectBridge::spawn_unit). TacticalMode::spawn (trees), then
    // like an ability spawn (oi_spawn_unit): a combat / ability / movement unit, then the L1 systems (adopt_object). q6
    // t12: a type outside the battle tables joins them first (script_add_types), so every script-spawned unit is a real
    // battle unit (movement, combat, AI control, the owner's unit lists). An object with a container / attach parent is
    // only TacticalMode::spawn'd.
    objects::ObjectHandle script_spawn(TacticalMode& mode, const objects::SpawnParams& p);
    // Spawn_Unit of a COMPANY type (ObjectBridge::spawn_company): the company comes down like a reinforcement the
    // battle knows (deploy(): its spawn_types members as battle units, then the REMAINING_GAPS §3.4 TEAM containers), as a
    // built participant (no galactic object) of p.owner. Members at the reinforcement drop layout around p.position
    // (land_drop_layout with the side's drop yaw, each slot snapped to a passable cell of its member) [port: Spawn_Unit's
    // tactical member placement is not in docs/re]. Returns the first TEAM container, else the first member (null when the
    // type is not a company or nothing spawned). The types join the tables first (script_add_types).
    objects::ObjectHandle script_spawn_company(TacticalMode& mode, const objects::SpawnParams& p);
    // Lua Despawn / Destroy_Contained_Objects of a battle VM (ObjectBridge::destroy_object): the removal step - a
    // battle unit leaves its systems with no death effects (bt_kill_silently: hangars, abilities / combat, movement, the
    // unit lists), any other object leaves the mode (TacticalMode::destroy: store and trees). False when `h` is not live.
    bool script_despawn(TacticalMode& mode, objects::ObjectHandle h);
    // ref2 t04 review: Lua Take_Damage(amount) on a live object of the mode that is no battle unit (a prop with health, e.g.
    // a power-up crate whose script damages itself away): its store health drops, capped at the type's Tactical_Health;
    // `cannot_die` stops it at min(current, 1); at 0 it leaves the mode (TacticalMode::destroy). False for a battle unit
    // (live or not: script_damage's) and for a dead object.
    bool script_object_damage(TacticalMode& mode, objects::ObjectHandle h, float amount, bool cannot_die);
    // ref2 t04 review: an effect / script object created for a script (attached effects such as Highlight's, Spawn_Special_Weapon
    // through ObjectBridge::spawn): TacticalMode::spawn, then adopt_spawned with unit = false (the L1 systems only;
    // never a battle unit).
    objects::ObjectHandle script_spawn_effect(TacticalMode& mode, const objects::SpawnParams& p);
    // Lua Take_Damage(amount) on a battle combat unit (ObjectBridge::take_damage): CombatSystem::take_damage with
    // damage kind 0 (Debug: passes invulnerability, TACTICAL_COMBAT §3.6 step 3; OBJECT_SCRIPTS §6.1 step 4), no source,
    // at the battle frame; `cannot_die` (the script's Set_Cannot_Be_Killed) sets kUnitCannotDie for that hit. A kill is
    // processed at once like a combat death (process_death: store removal, death clone, team container, victory monitor
    // order) [port: outside the battle tick; the original's Die runs inside Take_Damage]. False when `id` is not a live
    // combat unit of this battle (the caller keeps its store-only path).
    bool script_damage(TacticalMode& mode, objects::ObjectId id, float amount, bool cannot_die);
    // the same with a hardpoint type name: the unit's first hardpoint of that name takes the hit (step 17 routing);
    // false when the unit has no such combat hardpoint (nothing applied).
    bool script_hardpoint_damage(TacticalMode& mode, objects::ObjectId id, float amount, bool cannot_die, std::string_view name);
    // q6 (OBJECT_SCRIPTS §10.2): Lua Make_Invulnerable(on) (ObjectBridge::invulnerable_changed). The INVULNERABLE behaviour:
    // on = CombatSystem kUnitInvulnerable (permanent, only damage kinds 0 / 13 pass, targeting unchanged); off = detached,
    // which also ends an Invulnerability-ability duration. A TEAM container passes it to each member, not to itself. False
    // when `id` is neither a combat unit of this battle nor a TEAM container.
    bool script_invulnerable(objects::ObjectId id, bool on);
    // q6 (OBJECT_SCRIPTS §10.3): Lua Hide's model test (ObjectBridge::has_model): the type of `h` names a model for this
    // battle's mode (Space_ / Land_Model_Name). [port] by type data; the original reads the object's model pointer.
    bool script_has_model(const TacticalMode& mode, objects::ObjectHandle h) const;
    // q6 (COMMANDS §2.4.1 step 3 / 4): Select All's battle tests of an owned SELECTABLE object `id` (the store tests are the
    // caller's, SimHost): false = skipped (its owner's retreat is running [port: every unit of that player], a TEAM member,
    // a garrisoned unit); a TEAM container appends its live, not retreated members (member order) to `members`.
    bool select_all_entry(objects::ObjectId id, int32_t owner, std::vector<objects::ObjectId>& members) const;
    // q6 (OBJECT_SCRIPTS §10.4 step 2): Spawn_Unit's facing at `p`: toward the map origin (ObjectBridge::spawn_facing).
    Vec3 script_spawn_facing(Vec3 p) const;
    // #1175 - Lua Spawn_From_Reinforcement_Pool(type, position, player) (SpawnFromReinforcePoolClass::Lua_Call 0x6aa200;
    // ObjectBridge::spawn_from_pool): `player`'s first undeployed reserve of `type` (pool order) leaves the pool - it is
    // marked deployed, so the HUD pad, the Reinforce command and the AI can no longer bring it in - and its members spawn
    // around `position` (the row-of-6 slots of the stand-in deploy, clamped to the mode bounds) facing the map origin, as
    // Spawn_Unit. [M] the host side was not read: no drop test, cap, landing transport or space arrival; the call is a
    // script spawn. Returns the new top-level objects (a member's TEAM container once, else the unit); empty when the pool
    // holds no such type (no undeployed reserve of `player` with that type).
    std::vector<objects::ObjectHandle> script_spawn_from_pool(TacticalMode& mode, objects::TypeIndex type, int32_t player, Vec3 position,
                                                              SimRng& rng);
    // #1174 - Lua Reinforce_Unit(type, location | false, player [, ignore_rules [, obey_zones]]) (LuaReinforceCommandClass::
    // Reinforce 0x6a0400, docs/re/REINFORCE_UNIT.md; ObjectBridge::reinforce). True = a drop was ordered and `block` (the
    // BlockingStatus id) is recorded on the new reserve; false = Lua nil (retail returns nil on every refusal, and
    // PGSpawnUnits' Process_Reinforcements retries). `false` location (Add_Reinforcement): in a campaign battle the type
    // joins `player`'s pool, in skirmish nothing; nil either way. With a location the type joins the pool (0x27fad0, a
    // built reserve [port: retail makes a galactic object in a campaign battle]) and is dropped from it at once:
    // land - with obey_zones the room rule 0x2b03e0 first, then the drop spot search script_land_drop_spot, then the
    // Reinforce drop (landing transport); space - no room rule, no spot search, the Reinforce space drop (hyperspace
    // arrival) at the position. A refused drop takes the reserve back out of the pool.
    bool script_reinforce(TacticalMode& mode, objects::TypeIndex type, int32_t player, bool has_location, Vec3 position,
                          bool obey_zones, uint32_t block, SimRng& rng);
    // #1174 - the block's units once its drop has finished: the reserve deployed and its timed landing (if any) past its
    // unload (state 3, signal 0x19). `units` = the new top-level objects (a member's TEAM container once, else the unit),
    // spawn order. False while waiting or for an unknown block.
    bool script_reinforce_done(uint32_t block, std::vector<objects::ObjectId>& units) const;
    // #1174 - 0x69fc40, the land drop spot of a script reinforcement of reserve `key` near `at` (within 1000). obey_zones:
    // the reinforcement points (Reinforcement_Enabling_Radius > 0, owner allied to `player`, 0x39a2c0) within 1000, nearest
    // first, each tried at 8 points (every 45 degrees from +X) on the circle of half its enabling radius, drop validity
    // with the radius rule on. Otherwise rings of 0, 50, 100 .. < 1000 around `at`, 16 points each (22.5 degrees from +X;
    // the centre once), validity forced (no radius rule). AI issuer validity [M]. False: no spot.
    bool script_land_drop_spot(const TacticalMode& mode, int32_t player, objects::ObjectId key, Vec3 at, bool obey_zones,
                               Vec3& out) const;
    const tactical::abilities::SpecialWeaponSystem& special_weapons() const { return l1_sw_; }
    const tactical::movement::HyperspaceDepartures& hyperspace() const { return l1_jumps_; }
    const tactical::movement::EngineControl& engines() const { return l1_engines_; }
    // Space fields (space_fields.hpp; built at setup from the mode's field objects): kinds (kField* bits: asteroid 1,
    // ion storm 2, nebula 4) at a point, and the nearest field object of `mask` (kNoObjectId when none).
    uint32_t field_kinds_at(float x, float y) const { return l1_fields_.kinds_at(x, y); }
    objects::ObjectId nearest_field(float x, float y, uint32_t mask) const;
    // Is_In_* of one battle object (L1_S4_REMAINING §2.7; kind one kField* bit): 1 / 0, -1 when not alive. Team
    // containers: the bindings OR over the members (rule 1).
    int32_t object_in_field(objects::ObjectId id, uint32_t kind) const;
    const tactical::abilities::SpaceFieldIndex& space_fields() const { return l1_fields_; }
    // Field effects (L1_S4_REMAINING §3.3), serviced at the start of the combat object pass (phase D, ascending id):
    // NEBULA objects - entry cancels every active ability, lockout stamp (Nebula_Ability_Disable_Time); SHIELDED
    // objects - ion-storm stamp (shields down, DEFEND blocked for Ion_Storm_Shield_Disable_Time); ASTEROID_FIELD_DAMAGE
    // objects (Capital / Frigate / SuperCapital layers, moving) - per overlapping asteroid field one synced float(0, 1)
    // <= Asteroid_Field_Damage_Rate -> Take_Damage(Asteroid_Field_Damage) and one Asteroid_Damage_Hit_Particles pick.
    // GameConstants the L1 systems read (load_l1_constants; the defaults are the shipped FoC values [port]).
    struct L1Constants {
        float asteroid_field_damage = 20.0f, asteroid_field_damage_rate = 0.20f;
        float max_bombing_run_interval = 120.0f, min_bombing_run_interval = 120.0f;
        int32_t bombing_run_reduction_per_squadron = 0;
        float max_bombard_interval = 260.0f, min_bombard_interval = 260.0f;
        // the skirmish "special weapons" option (0x140b154bc & 4, HUD_GAPS §9.2) gates skirmish bombing runs. [port] no
        // lobby: GameConstants MP_Default_Allow_SuperWeapons (shipped yes).
        bool skirmish_superweapons = true;
        // cu8l t03 (CU8K_T03_T08_T09_RE §1.9): GameConstants In_Game_Cinematics (GC 0x140b16dd2; shipped True), one of the
        // three gates of the start fleet's hyperspace arrival.
        bool in_game_cinematics = true;
        Vec3 bombardment_offset{0.0f, 0.0f, 600.0f};
        std::vector<int32_t> bombardment_distribution{0, 3, 1, 2, 3, 2, 0, 1, 2, 1, 3, 0, 1, 2, 0, 3, 0, 2, 1, 3, 3, 2, 1, 0};
    };
    void set_l1_constants(L1Constants c) { l1_k_ = std::move(c); }
    // Tactical weather (land; tactical::combat::WeatherSystem, L1_S4_REMAINING §3.2): scenario = the active
    // environment's Weather effect name (TEE mini 29; the map-load pick), looked up in the data set here
    // (load_weather_data); started at the first battle tick (two synced draws, CU8G_T02_ENV_PICK_RE §4), serviced at the
    // start of each tick (before the fog decay); the accuracy row feeds CombatSystem::set_weather_accuracy.
    // Force_Weather = force_weather (one advance, one draw).
    void set_weather_data(std::shared_ptr<const tactical::combat::WeatherData> d) { l1_weather_data_ = std::move(d); }
    // s78n t06 (HERO_CLASH §2 / §6): HEROCLASH.XML for the land hero clashes (tactical::combat::HeroClashManager, ticked
    // after the weather service, land only). The First / Second hero type names resolve through the catalog here; none =
    // no clashes. The running clashes are saved with the Combat part and hashed with the battle (absent while none).
    void set_hero_clash_data(std::shared_ptr<const tactical::combat::HeroClashData> d);
    const tactical::combat::HeroClashManager& hero_clashes() const { return hero_clash_; }
    const tactical::combat::WeatherSystem& weather() const { return l1_weather_; }
    // the weather data set above (null: none), so the render host can name the running scenario's emitter
    // (the active environment's Weather effect name looked up here). Read-only; not hashed.
    const tactical::combat::WeatherData* weather_data() const { return l1_weather_data_.get(); }
    // #1347 (0x468940 [H]): the current weather record's Objective_Text - the current type's record above intensity 0.5,
    // else the first (clear) one; "" without weather data or in space.
    std::string weather_objective_text() const;
    bool force_weather(SimRng& rng);
    // Sight factor of a battle object (Weather_Category of its type; 1.0 without weather): the fog's Land_FOW_Reveal_Range
    // x weather factor (FOG_OF_WAR §3.1.1; owner: fog agent). Weather FowDirty events this tick: weather().events().
    float weather_sight_modifier(objects::ObjectId id) const;
    // cu8g t02 / t03 (CU8G_T02_ENV_PICK_RE): the mode's active environment (index into the map's EnvironmentSet;
    // RtsScene +0xa0). setup() picks it after the map objects (bt_map_load: chunk 0x102 and its spawn-table draws) and
    // before every post-load step (pick_environment: one synced int(0, n - 1) when n != 1, "Cinematic" -> the next
    // record). Not saved: a loaded battle takes the map's start index (mini 25, clamped) without a draw (§2).
    // set_environment = mode vf25 (Lua Set_New_Environment): index := clamp(index, 0, n - 1), no draw; false (nothing
    // changes) when the map has no environments [port]. Land: the weather's re-init on its next service
    // (l1_weather_tick) sees the changed index and restarts with the new environment's scenario (2 synced draws when it
    // has phases; none -> weather off); an unchanged index re-inits nothing. Space: the index only (no weather). The
    // render host reads environment_index() and re-applies lighting / fog / bloom / shadow colour and land clouds / wind
    // (render::MapScene; the skydomes stay). Not hashed: its only game-logic effect is the land weather restart, which
    // the weather state and the RNG show on the next land tick.
    uint32_t environment_index() const { return env_index_; }
    // aud1 t01 (legacy docs/re/AUDIO.md §9.1, Load_Map 0x56480 -> mode +0x08 via 0x364f00): the map's terrain / environment type, map-info
    // mini 06 (0 Temperate .. 6 Urban, 7 Space; a missing mini reads 0), forced to 7 on space maps. Presentation only (music /
    // map ambience key); not hashed.
    uint32_t terrain_type() const { return space_ ? 7u : map_.info.counts[4]; }
    // the battle's map after the prepass (the radar's passability picture reads its 0x10A bits and water).
    const terrain::MapData& map() const { return map_; }
    bool is_space_battle() const { return space_; }  // aud1 t08
    bool set_environment(int32_t index);
    // Set_Cinematic_Environment (0x2769a0): true switches to the first environment named "Cinematic" (exact name) and
    // remembers the index it replaced; false restores it. Nothing changes without such an environment, when it is already
    // active, or on false with nothing remembered. Like set_environment it takes effect through env_index_ (land weather
    // restarts on its next service; not saved).
    bool set_cinematic_environment(bool on);
    // Mode vf27 (0x2770e0, "random environment of a weather type"; no caller found in retail or the port): type <= 4 ->
    // the environments whose mini 13 (Environment::field_13) equals type, in index order; m = 1 -> that one, m >= 2 ->
    // one synced int(0, m - 1) (no "Cinematic" skip); m = 0 or type > 4 -> pick_environment over all n. False when the
    // map has no environments.
    bool set_environment_of_weather_type(uint32_t type, SimRng& rng);
    // 0x277030 (§1): n == 0 / 1 -> 0 without a draw; else i = synced int(0, n - 1), a record named exactly "Cinematic"
    // (case-sensitive) -> i + 1 wrapping to 0, no re-check.
    static uint32_t pick_environment(const terrain::EnvironmentSet& envs, SimRng& rng);
    // Damage statistics (L1_S4_REMAINING §2.4): DAMAGE_TRACKING objects accumulate the applied damage of the tick's
    // CombatSystem::damage_events (after multipliers [M]); every 30 frames (the behaviour interval, first service at
    // registration [port]) rate = FPS x accumulated / interval. TEAM containers sum their members. -1 = not alive.
    double rate_of_damage(objects::ObjectId id) const;     // damage per second (0 without a tracker)
    double time_till_dead(objects::ObjectId id) const;     // seconds; 1e18 without a tracker / rate 0
    // Final-blow player (obj +0x330): the last damaging attacker's owner, the killer's owner at death; copied to the
    // team container. -1 = none.
    int32_t final_blow_player(objects::ObjectId id) const;
    // Get_All_Projectile_Types (§2.1): the projectile type of every live hard point with a projectile (HardPoints
    // order), then the type's Projectile_Types. Get_Current_Projectile_Type: Projectile_Types[weapon index] (combat
    // weapon_index: SWAP_WEAPONS / Permanent_Weapon_Swap; no WEAPON behaviour needed), none when the index is outside the
    // list. TEAM containers answer for their first live member (none for an empty team).
    std::vector<objects::TypeIndex> projectile_types(objects::ObjectId id) const;
    objects::TypeIndex current_projectile(objects::ObjectId id) const;
    // aitac t06 (AI_TACTICAL §8.1): Lua Should_Switch_Weapons (lua::ScriptCombatHooks::should_switch_weapons): `self`
    // and `target` (kNoObjectId: the before-the-arguments answer) as CombatSystem::should_switch_weapons, each TEAM
    // container replaced by its first live member (an empty team: 0). [port] The current index is the member's (retail
    // reads the container's obj +0x324; open [M] whether they differ).
    int32_t should_switch_weapons(objects::ObjectId self, objects::ObjectId target) const;
    // Are_On_Opposite_Sides_Of_Shield (§1.2): an active BASE_SHIELD with Base_Shield_Radius > 0 that holds exactly one
    // of the points strictly inside (3-D); with `player` >= 0 only shields whose friendliness to it equals `friendly`.
    // "active" = combat's BASE_SHIELD state is on; a caller passing `shield_damage` false (a shot that does no
    // shield damage) counts only shields that are on and upgraded (pack +0xc, TRU1_A_RE_ANSWERS A5).
    bool opposite_sides_of_shield(Vec3 a, Vec3 b, int32_t player, bool friendly, bool shield_damage = true) const;
    // ---- land strikes: orbital bombardment (§3.8) and bombing runs (§3.7) - tactical_battle_l1_strikes.cpp ----
    // Faction data (load_l1_factions: Bombardment_* fields; by galactic faction index).
    struct L1Faction {
        std::vector<std::string> bombard_ships;        // Bombardment_Required_Orbital_Ships
        std::vector<std::string> bombard_projectiles;  // Bombardment_Projectile (one per salvo; the last repeats)
        std::vector<std::string> bombard_particles;    // Bombardment_Particle (one per salvo; the last repeats)
        int32_t salvos = 0, shots_per_salvo = 0;       // Bombardment_Number_Of_Salvos / _Shots_Per_Salvo
        float shot_delay = 0.0f, salvo_delay = 0.0f, initial_delay = 0.0f;  // seconds
        bool playable = false;                         // Is_Playable (+0x20a8)
        std::string skirmish_land_bomber;              // Skirmish_Land_Bomber (the skirmish bombing-run bomber type)
        // #314 Bombardment_Lighting_Color_List (3 numbers per entry) / _Intensity_List / _Seconds_List, by salvo index
        std::vector<Vec3> light_colors;
        std::vector<float> light_intensities, light_seconds;
    };
    void set_l1_factions(std::vector<L1Faction> f) { l1_factions_ = std::move(f); }
    // Campaign: only the battle attacker [M: battle-record slot 1] gets a record, enabled when one of its orbit fleets
    // holds a required ship (bombardment) / a Ship_Class 1 bomber with a Land_Bomber_Type (bombing run); land only.
    // start_*: the validity rules (fog force 1, active base shields, prevention radius for bombing runs) and
    // availability; false = refused (the Lua forms log their warnings). The strike runs from the next tick.
    bool start_bombardment(TacticalMode& mode, int32_t player, Vec3 target, SimRng& rng);
    bool bombardment_available(int32_t player) const;
    bool bombardment_target_valid(int32_t player, Vec3 target) const;
    // #717 the land HUD's orbital-bombardment switch (pb_switch, 0x314360 [H]; docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md
    // "Orbital bombardment switch"). Const, presentation only: the sim never reads them back. shown = 0x528a10: land, an
    // enabled record (in a skirmish only with the special-weapons option); recharge = 0x5294d0's bar fraction 0..1;
    // ship_type = the first of the faction's Bombardment_Required_Orbital_Ships that resolves (its SFXEvent_Bombard_Incoming;
    // objects::kNone = no enabled record) [M: retail reads the bombarding ship the record keeps].
    bool bombardment_shown(int32_t player) const;
    float bombardment_recharge(int32_t player) const;
    objects::TypeIndex bombardment_ship_type(int32_t player) const;
    void set_bombardment_disabled(int32_t player, bool disabled);  // Disable_Orbital_Bombardment (tactical list +0x250)
    void remove_bombardment(int32_t player, bool removed);        // Remove_Orbital_Bombardment: enabled := !removed
    bool start_bombing_run(TacticalMode& mode, int32_t player, Vec3 target);
    bool bombing_run_available(int32_t player) const;
    bool bombing_run_target_valid(int32_t player, Vec3 target) const;
    void set_bombing_run_disabled(int32_t player, bool disabled);  // Disable_Bombing_Run (tactical list +0x1c8)
    // cu8f t06 (CU8F_T04_T06_RE §3.3): a player's tactical bool list gate (bombing runs 0x527550, bombardment 0x5275a0):
    // the AND of the list (Battlefield_Modifier Enable_* entries, the Lua Disable_* entry); an empty list allows in a
    // campaign battle and refuses in a skirmish (BattleConfig::skirmish).
    bool player_gate_allows(int32_t player, tactical::abilities::PlayerGate g) const;
    // BombingBlockStatus: IsFinished = no bomber left; Result = undamaged / total ([port] bombers are not targets: 1).
    bool bombing_run_finished(int32_t player) const;
    float bombing_run_result(int32_t player) const;
    // UI queries (HUD_GAPS §9.3; const, presentation only - the sim never reads them back):
    // frames_until_available = 0x4950f0's frame minus now (0 = ready; a run in progress: interval + the longest remaining
    // flight); cooldown_fraction = 0x495250's dial fraction 0..1 (1 = ready, 0 = shown as a full dial by the caller).
    uint32_t bombing_run_frames_until_available(int32_t player) const;
    float bombing_run_cooldown_fraction(int32_t player) const;
    // The player's bomber type (Land_Bomber_Type of the first Ship_Class 1 bomber in orbit; objects::kNone = no record):
    // the HUD plays its SFXEvent_Bomb_Run_Select_Target / _Incoming (HUD_GAPS §9.4, §9.6).
    objects::TypeIndex bombing_run_bomber_type(int32_t player) const;
    // #563 (the battle cam's bombing-run shot 0x49f370; presentation only, the sim never reads it): `player`'s run in
    // progress (record +0x28) and its first live bomber (+0x30) with that bomber's marker (+0x48 [M]): positions, the
    // bomber's speed per frame and its attack range (behaviour 9 vf+0x140 = 0x566ca0: Targeting_Max_Attack_Distance
    // [H]; [port] without the range modifiers, as the run's own fire test). False: no run in progress, or no live bomber
    // with a live marker.
    struct BombingRunCamera {
        objects::ObjectId bomber = objects::kNoObjectId, marker = objects::kNoObjectId;
        Vec3 bomber_at{}, marker_at{};
        float speed = 0.0f, range = 0.0f;
    };
    bool bombing_run_in_progress(int32_t player) const;
    bool bombing_run_camera(int32_t player, BombingRunCamera& out) const;
    const L1Constants& l1_constants() const { return l1_k_; }
    // --- end L1 systems ---

    // --- Int-final: build pads (L1_S4_REMAINING §3.6; tactical_battle_pads.cpp) ---
    // Pads = live objects of the battle mode with TACTICAL_BUILD_OBJECTS (map placements arrive through the S4 capture
    // placements); their state is created on first use. pad_build = Lua Build (§2.2) / start build 0x42dbd0 without
    // charge or SFX: 1 started, 0 refused by the rules (check_rules: the type in the pad owner's faction row of
    // Tactical_Buildable_Objects_Campaign [S10 battles are campaign battles] and rule 0x42e400: no live non-allied
    // Influences_Capture_Point object within the pad type's Capture_Point_Radius, 3-D; no Neutral exemption, objects
    // with BASE_SHIELD / DUMMY_GROUND_STRUCTURE ignored), -1 start failed (pad not empty, cooldown running, type missing,
    // `builder` not allied with the pad owner - relation 0, so a skirmish Neutral pad never). The under-construction (UC)
    // object of `type` is spawned at the pad (position, facing; owner = `builder`, default the pad owner as Lua pad.Build;
    // the pad owner is unchanged, AI_TACTICAL §7.5.1). Each tick (after the S4 step): a UC reaching its end frame (Tactical_Build_Time_Seconds
    // of the UC type x 30 [port: per-mode player multiplier 1]) is replaced by its Tactical_Buildable_Constructed type at
    // the UC position (+0.1 z, same facing, builder's ownership); a UC / built object that died clears the pad (lock
    // cleared with the built object; Destroy_When_Child_Dies kills the pad; else Minimum_Time_Before_Pad_Can_Build_Again
    // cooldown). Battle host pass: UC / built objects are battle combat units with the UC health ramp (block below).
    // REMAINING_GAPS §6.5: the UC (and the finished object, +0.1 z) stands at the pad type's
    // Tactical_Build_Attachment_Bone_Name bone of the pad model (bind pose, Scale_Factor, pad yaw), else at the pad;
    // on completion every object of exactly the built (else UC) type's Previous_Upgrade_Level_Type owned by a player
    // allied with the pad owner is killed silently; when the child goes away a CAPTURE_POINT pad goes back to the
    // neutral player (owner + capture record). Galactic persistence: see set_pad_persistence. CRC: hash_abilities once a
    // pad was used.
    int32_t pad_build(TacticalMode& mode, objects::ObjectId pad, objects::TypeIndex type, bool check_rules, int32_t builder = -1);
    objects::ObjectId pad_contents(objects::ObjectId pad) const;  // built, else UC, else kNoObjectId
    // s78n t05 (HERO_CLASH §7.1 / §7.2, 0x395c10 step 6): the pad's UC or built slot is set AND that object is alive (a
    // combat unit: not dead in CombatSystem; else a battle unit: alive and not retreated; [port] else set counts).
    // Retail clears the slot in the frame its content dies; pads_tick clears it on the next poll, so the liveness test
    // stands for that. Read by the Bribe accept and the convert victim test through their host hooks.
    bool pad_occupied(objects::ObjectId pad) const;
    bool pad_locked(objects::ObjectId pad) const;
    void pad_lock(objects::ObjectId pad, bool lock);
    // --- end Int-final ---
    // --- battle host (BT pass): pad objects are battle combat units; player / AI TacticalBuild, TacticalSell ---
    // The UC object and the constructed object join the battle as combat units of the builder (targetable, they fight
    // with their own hard points / weapons, they die like any unit; side = the builder's side; they never reach the
    // galaxy: no galactic counterpart, pop 0). Their types are added to the battle tables at setup (every UC type in
    // the Tactical_Buildable_Objects_Campaign lists of the map's pads and its Tactical_Buildable_Constructed type).
    // UC health ramp (TacticalUnderConstructionBehavior vf9 / vf6): health starts at max / build frames [inferred:
    // one service's worth] and grows by max / build frames per frame; the constructed object carries the UC's health
    // fraction. tactical_build = TacticalBuildEvent 0x42edf0 (command 33) for `player`: refusals in order (UC present,
    // built present -> NotAllowed; pad fogged for the player or not allied-owned -> NotAllowed; cooldown -> NotAllowed;
    // type without TACTICAL_UNDER_CONSTRUCTION -> InvalidUnit). A human: cost = build_cost(type, player) > credits ->
    // CannotAfford, else charged (credit hooks, execute 0x5d78a0 charge 1) and started. `ai` (an AI player, every mode):
    // never charged (0x42edf0 -> 0x42dbd0 charge 0: the plan paid its net cost into an escrow at accept, tactical_ai.hpp).
    // The AI agent's TacticalBuild hook is ai_tactical_build = the TF Build / Build_All tail: tactical_build(..., ai = true),
    // then, b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 5), when no UC object exists afterwards (any refusal or
    // a failed start) the base price build_cost(type) (0x3743f0, no planet factor) is credited back to the player.
    // tactical_sell = TacticalSellBehavior 0x5248b0 (command 34): the built object of a pad owned by `player`; silently
    // refused (NotAllowed) while the pad is locked; refund = int(cost of the UC entry whose constructed type matches x
    // Tactical_Sell_Percentage), the pad is released without cooldown and the object killed.
    commands::RejectReason tactical_build(TacticalMode& mode, uint8_t player, objects::ObjectId pad, objects::TypeIndex type, SimRng& rng,
                                          bool ai);
    commands::RejectReason ai_tactical_build(TacticalMode& mode, uint8_t player, objects::ObjectId pad, objects::TypeIndex type,
                                             SimRng& rng);
    commands::RejectReason tactical_sell(TacticalMode& mode, uint8_t player, objects::ObjectId object);
    // #477 (TACTICAL_COMMANDBAR_COMPONENTS.md "Tactical sell"): the refund tactical_sell would credit `player` for `object`
    // (the same pad lookup and amount), or nullopt unless it is a live object owned by `player` with the TACTICAL_SELL
    // behaviour (hover action 10's +0x35d test) that is the built object of a pad (the only objects tactical_sell takes).
    // A locked pad still answers (retail's hover and button do not test the lock; the command is then refused). Const: the
    // HUD's sell cursor and button read it.
    std::optional<int32_t> sell_refund(const objects::ObjectStore& st, uint8_t player, objects::ObjectId object) const;
    // Pad price 0x3744e0 (campaign): Tactical_Build_Cost_Campaign, else Tactical_Build_Cost_Multiplayer when < 1 (int fields), then
    // for `player` (>= 0) at a corrupted battle planet (int)((float)cost x the faction's
    // Corruption_Tactical_Build_Pad_Price_Multipliers entry 1) (MCX4_RE_ANSWERS_GALACTIC Q7.2). Skirmish: no factor.
    float build_cost(objects::TypeIndex uc_type, int32_t player = -1) const;
    // #660 (0x496d80 -> 0x3743f0 [H]): a type's tactical price without the planet factor: Tactical_Build_Cost_Multiplayer in
    // a skirmish, else Tactical_Build_Cost_Campaign, Tactical_Build_Cost_Multiplayer when that is below 1 (int fields, >= 0).
    int32_t tactical_price(objects::TypeIndex type) const;
    // b0147: that factor alone (1 in skirmish, for player < 0 and on an uncorrupted planet): the tactical AI's
    // PerceptionPlayerInfo::pad_price_factor, so its Score / Commit price equals build_cost(type, player).
    float pad_price_factor(int32_t player) const;
    // t50: the land skirmish rules. A land skirmish (BattleConfig::skirmish, land map) prices pads from
    // Tactical_Build_Cost_Multiplayer and lists their buildable types from Tactical_Buildable_Objects_Multiplayer
    // (L1_S4_REMAINING §3.6: "skirmish ... Multiplayer", else Campaign), and gets the skirmish base (bt_skirmish_base).
    bool skirmish_land() const { return cfg_.skirmish && !space_; }
    // skai: a skirmish map battle with the skirmish setup (BattleConfig::skirmish_map), land or space.
    bool skirmish_map() const { return cfg_.skirmish && cfg_.map_battle && cfg_.skirmish_map; }
    // the type of `player`'s first victory-monitor record (0x12..0x16, campaign 0xb..; 0 = none). Tests / diagnostics.
    uint8_t victory_record_type(int32_t player) const;
    // skai t17 (L1_S4_REMAINING §3.6, SKIRMISH_SETUP 0x372c10: "skirmish (0x28afb0)"): every skirmish, land or space, lists
    // pad builds from _Multiplayer (a space skirmish read _Campaign, which the Mineral_Extractor_Pad does not have), any
    // other battle from _Campaign. #660: the production list is picked the same way (0x497140 reads type +0x9b8 =
    // _Campaign, +0x9d0 = _Multiplayer only in a skirmish, 0x28afb0 [H]).
    const objects::ListTag& buildable_list_tag() const {
        return cfg_.skirmish ? objects::tags::Tactical_Buildable_Objects_Multiplayer : objects::tags::Tactical_Buildable_Objects_Campaign;
    }
    // t50: the skirmish slot -> player map [M: slot N = the N-th battle participant by ascending player id]; -1 = none.
    // BattleConfig::skirmish_slots when set.
    int32_t skirmish_slot_player(int32_t slot) const;
    // the number of skirmish slots (BattleConfig::skirmish_slots, else the two-slot rule's), the slot of `player`
    // (-1 none) and its team (-1 none: no slot or no team).
    int32_t skirmish_slot_count() const;
    int32_t skirmish_slot_of(int32_t player) const;
    int32_t skirmish_team(int32_t player) const;
    // the slot list's team game (BattleConfig::skirmish_team_game with slots): team relations and TEAM_tt markers.
    bool skirmish_team_game() const { return cfg_.skirmish_team_game && !cfg_.skirmish_slots.empty(); }
    // the battle's sides. Side 0 is the defender, 1 the attacker; a skirmish map battle's slot k >= 2 is side k
    // (start anchor, facing records, formation slots). kMaxSides bounds the slots.
    // limit: retail MCX5_RE_ANSWERS Q4.1 (staging seats at most 8 slots, 0x1013f0 [M]; battle players are dynamic)
    static constexpr uint8_t kMaxSides = 8;  // BattleStats' per-side arrays are sized 8 (static_assert below the class)
    uint8_t side_count() const;
    // t50: Land_Skirmish_Unit_Cap_By_Player_Count of the player's faction at the battle's player count [M: linear
    // interpolation between the curve's keys, clamped to its ends]; -1 = no curve.
    float skirmish_land_unit_cap(int32_t player) const;
    // Galactic persistence (AI_GALACTIC_TOKENS §9.4, REMAINING_GAPS §6.5: gate 0x42f160, add 0x4b6c70, remove 0x4bb3a0,
    // lookup 0x4b7c00, recreate 0x42d8b0): `records` = the battle planet's GalacticSim::built_objects list, set by the host
    // before setup (null = off: no planet). Not in a skirmish (cfg.skirmish) at all.
    //   gate (add / remove)  campaign battle with a planet list, not the sandbox story battle (BattleRequest::sandbox, the
    //                        original's conflict state 9), the pad type's Tactically_Built_Child_Object_Persists (default yes).
    //   add                  at construction completion: {finished type, the finished object's position (build point +
    //                        0.1 z), the pad's base level (map mini 0x0B; refused outside 0..5), the pad's owner};
    //                        refused when a record has the same x and y (exact; z not compared).
    //   remove               the pad's finished child dies or is sold: the record at its x and y with the same type.
    //   recreate (`restore`) at setup, also in a sandbox battle, not while a save is loaded (restore = false: the saved
    //                        battle keeps its saved objects): each pad's own x and y, last match wins; the finished type
    //                        for the record's owner at the pad's build point with the pad's facing, full health, in the
    //                        pad's child slot (so a pre-placed type is not spawned). No match / unknown type / owner -1:
    //                        nothing, the record stays. [port] an owner that is not a battle player: nothing either.
    // galab t03 (GALAB_ABILITIES_RE §4.3, 0x2afc10): the planet-bonus upgrade objects of the battle players, {player, type}
    // in spawn order (attacker's list, then defender's: GalacticSim::player_upgrades of the battle mode, filtered by the
    // player's faction affiliation). Set before setup(); setup() adds the types to the tables and, after the start forces,
    // creates each one for its player (a DUMMY_UPGRADE object whose automatic abilities - the Combat_Bonus auras - apply
    // to the player's units), unless the player already owns that type or a later level of it. A battle rebuilt by a
    // save load passes none (the save holds the objects).
    void set_galactic_upgrades(std::vector<std::pair<int32_t, uint32_t>> upgrades, bool spawn = true) {
        ga_upgrades_ = std::move(upgrades);
        ga_spawn_ = spawn;
    }
    // #459 (docs/re/HOLOCRON_SUMMARY_SORT.md "Key 8 and the Upgrades icons" [H]): the battle planet's persistent upgrade
    // objects. In a campaign battle (not a skirmish, not the sandbox) a finished DUMMY_UPGRADE calls `track(true, owner,
    // type)` (0x498170 -> 0x4b7090), and an upgrade object removed silently - with its dead container (0x379df0), or out of
    // its station by a station upgrade (the kill-list path of 0x498170 [M]) - calls `track(false, owner, type)` (0x4bb690).
    // The remove is by owner and type, so the planet-bonus upgrades (ga_spawn_upgrades), which share the list but are never
    // added, also clear a matching record, as retail's same-owner-and-type remove would [M].
    // CampaignBattles installs GalacticSim::add_upgrade_object / remove_upgrade_object for the battle planet. Since #660 a
    // human's campaign-battle production reaches the add (#661 tests it).
    void set_upgrade_tracking(std::function<void(bool add, int32_t owner, uint32_t type)> track) { upgrade_track_ = std::move(track); }
    // #68 (0x2a1eb0 [H]): the per-planet tactical upgrade objects (corruption), {player, type} in spawn order, already
    // filtered (affiliated DUMMY_UPGRADE types: GalacticSim::planet_upgrades). Set before setup(); created after the
    // set_galactic_upgrades ones, each at the origin for its player, with no level or ownership test. The spawn flag of
    // set_galactic_upgrades applies (a battle rebuilt by a save load adds the types and spawns nothing).
    void set_corruption_upgrades(std::vector<std::pair<int32_t, uint32_t>> upgrades) { corruption_upgrades_ = std::move(upgrades); }
    // #542 (0x2a1eb0 [H] walks every galactic player): the per-planet corruption upgrades, {player, type}, of the galactic
    // players who are not fighting (the same filter as set_corruption_upgrades). Retail creates their objects too; [port]
    // the battle has no place for a third player's objects, so none is created: their Bounty_On_Faction abilities count in
    // the kill bounty (pay_kill_bounty) as those objects' would. Set before setup(), on a new battle and on a rebuild.
    void set_absent_upgrades(std::vector<std::pair<int32_t, uint32_t>> upgrades) { absent_upgrades_ = std::move(upgrades); }
    using PadRecord = galactic::PersistedBuiltObject;
    void set_pad_persistence(std::vector<PadRecord>* records, bool restore = true) {
        pad_records_ = records;
        pad_restore_ = restore;
    }
    // #916: the persisted record types setup() added to the tables (bt_add_pad_types, in the records' order, each once).
    // A new battle takes them from the planet's records at its start. A battle rebuilt by a save load must add the saved
    // battle's list instead (the records may have changed during that battle: a build or a sale), so the host sets it
    // before setup (CampaignBattles keeps it in the battles chunk).
    const std::vector<uint32_t>& pad_start_types() const { return pad_start_types_; }
    void set_pad_start_types(std::vector<uint32_t> types) { pad_start_types_ = std::move(types); }
    // Credits of the galactic player (campaign battles spend the galactic account). Unset: every player has 0 credits
    // and refunds are dropped. CampaignBattles installs GalacticSim::credits / add_credits. `add` is Add_Credits 0x27f370
    // with the AI notify off; `add_notify` with it on (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md Q3: the cancel refund
    // 0x498820 and the AI plan's escrow charge 0x6c2d60 / refund 0x5f6a50). Unset, `add` serves both.
    void set_credit_hooks(std::function<float(int32_t)> get, std::function<void(int32_t, float)> add,
                          std::function<void(int32_t, float)> add_notify = {}) {
        credits_get_ = std::move(get);
        credits_add_ = std::move(add);
        credits_add_notify_ = std::move(add_notify);
    }
    // skm1 t01 / t02 (SKIRMISH_SETUP §2 step 3): a skirmish map battle with BattleConfig::skirmish_options set sets every
    // galactic player's credits to the option credits through the credit hooks (tactical_battle_skirmish.cpp). The host calls
    // it once, before setup() of a new battle (never for a battle rebuilt by a load: the save holds the credits).
    void apply_skirmish_start_credits();
    // skm1 t04 (SKIRMISH_SETUP 0x496f00): the factor the tactical build queue applies to `player`'s Tactical_Build_Time_Seconds
    // (BattleAi sets each non-human AI player's Space_ / Land_Build_Time_Multiplier at its start; default 1.0; not saved: a
    // loaded battle's AI start sets it again, and BattleAi::read from the loaded difficulties, #911).
    void set_ai_build_time_multiplier(int32_t player, float m) {
        if (player < 0) return;
        if (ai_build_time_mult_.size() <= static_cast<size_t>(player)) ai_build_time_mult_.resize(static_cast<size_t>(player) + 1, 1.0f);
        ai_build_time_mult_[static_cast<size_t>(player)] = m;
    }
    // --- end battle host pads ---
    // --- the reinforcement hyperspace hold (L1_S4_REMAINING §3.4, flag 0x140b27d5f = LINK_TACTICAL P9 == 2,
    // cleared by Lua Resume_Hyperspace_In). The source is the host's (CampaignBattles::linked_presentation, saved and
    // hashed there). While it answers true in a SPACE battle, reinforcements do not arrive: #1176 a Reinforce order (human
    // or tactical AI) is accepted as retail does, and its ships wait hidden at their start point in hyperspace-in state 4
    // (the timer frozen, arrival_hidden) until the release. [port] the stand-in deploy (tick step 1) has no arrival, so it
    // waits instead. The start fleet's timers freeze after their draw. Land battles are not affected. Unset: never held. ---
    void set_arrival_hold(std::function<bool()> held) { arrival_hold_ = std::move(held); }
    bool arrival_held() const { return space_ && arrival_hold_ && arrival_hold_(); }
    // modc t32 (OBJECT_SCRIPTS §1.2): called once by setup after the battle's systems exist (combat, abilities, fog) and
    // just before the map objects spawn, so the host can bind what an object's script attach needs (the object bridge:
    // Base_Definitions runs inside the spawn). Cleared when called; unset: nothing.
    void set_before_map_load(std::function<void()> fn) { before_map_load_ = std::move(fn); }
    // storyb t14 (legacy docs/re/GAME_SCORING.md §3, death signal 0x25): called for every battle unit's death, before the object leaves
    // the store, with the killer's owner (-1 when the killer is unknown or gone) [M: retail reads the victim's
    // last-attacker player; the 0x2e type skip is not modelled, L meaning]. Unset: nothing.
    // storyb t11 (STORYB_T17_HIDDEN_UNITS §5 [H]): Lua Face_Immediate - the store facing, the combat facing and the movement
    // heading := `facing` (a squad container: the container only), orders and paths kept. False when `id` is not alive.
    bool face_immediate(TacticalMode& mode, objects::ObjectId id, Vec3 facing);
    void set_scoring_death(std::function<void(objects::ObjectHandle object, int32_t killer)> fn) { scoring_death_ = std::move(fn); }

    // --- battle host (BT pass): HIJACK reserve (AI_GALACTIC_3 §4.3 step 5 "tactical with parent") ---
    // Appends a galactic object (a unit the galactic sim just created at the battle planet, e.g. GalacticSim::magic_spawn
    // for a MagicPlan HIJACK_UNIT) to `owner`'s reinforcement pool of the running battle: a reserve participant keyed by
    // its galactic id (BattleAi::reinforcement_pool / TF.Reinforce / order_reinforce see it at once). Refused (false)
    // when the battle finished, the object is dead / already a participant, `owner` is not the attacker or defender, or
    // a type it spawns is not in this battle's tables (can_add_reserve false: tables are fixed at construction).
    bool add_reserve(objects::ObjectHandle galactic, int32_t owner);
    bool can_add_reserve(uint32_t galactic_type) const;
    // --- end HIJACK ---

    // --- battle host (BT pass): setup / transition results (legacy docs/re/TACTICAL_GAPS.md §4) ---
    // Land force split (§4.2, constructor): the defender's surface units all start; the attacker's start force is its lead
    // unit (0x29c0c0 rules (a) the first fleet lead (#515), (b) Preferred_Pathfinder_Types non-heroes then heroes, (c) first
    // non-hero, else first hero; [port] a linked battle's forced type is the ConflictManager's), the rest of its invading units go to the
    // reserve, unless the units pass the raid test 0x432e20 (all start). No population cap at land start.
    // Space rule 1 (§4.6): a TACTICAL_SUPER_WEAPON (space behaviour set) participant always starts.
    bool land_raid() const { return bt_raid_; }
    // Lead object (§4.8): the tactical id of a spawned super-weapon (a starting TACTICAL_SUPER_WEAPON participant placed at
    // the DEATH_STAR_POSITION marker [M: branch condition]), kNoObjectId when none. At the battle end, when it lives and
    // its owner is not the winner: the winner owns a live Is_Super_Weapon_Killer battle unit -> the super-weapon is
    // killed (its galactic object joins result().destroyed, super_weapon_killed() true); otherwise result().retreated :=
    // the winner. The galactic victory records 3 / 6 are the galactic side's (not posted here).
    objects::ObjectId lead_object() const { return bt_lead_; }
    bool super_weapon_killed() const { return bt_sw_killed_; }
    // Retreat attrition (§4.9): units killed when the retreat countdown ended (one synced draw per eligible unit even at
    // probability 0).
    uint32_t retreat_attrition_kills() const { return bt_attrition_kills_; }
    // Object removal records (0x3a8380: every object leaving the battle mode; the galactic AI's survival learning,
    // GalacticAiWorld::record_object_removal): battle units and team containers that died, in death-event order, then at
    // the battle end every unit / container still on the map or retreated (survived = true), ascending id. original_type
    // = the unit's team container type (0x3973b0), else its own type. Hosts filter (UNIT_AI, TRANSPORT, AI owners).
    struct RemovalRecord {
        int32_t owner = -1;
        uint32_t object_type = 0, original_type = 0;
        bool survived = false;
    };
    std::span<const RemovalRecord> removals() const { return bt_removals_; }
    // Playtest QA D1 / V1: this battle's dead units for the battle-end loss lists: the death records of removals(), without the
    // team containers (a squadron counts its ships). Includes deaths of the final tick, which no host sees through combat().deaths().
    std::vector<RemovalRecord> unit_losses() const;
    // Team containers (REMAINING_GAPS §3.4): in land a company needs Create_Team; its team object type is
    // Create_Team_Type (default "Team"), the container's behaviour type is the company type (or the team type when
    // Create_Team_Type names one). Members deploy in chunks of Max_Squad_Size (default 10, list order); each chunk gets one
    // team object at the chunk centroid with the first member's owner / facing. Land companies without Create_Team get no
    // container. Team containers follow their first live member (store position, each tick).
    // Landing reinforcement points (§3.3): the REINFORCEMENT_POINT placements the map gives to the attacker (mini 02
    // owner = player id); the old nearest-to-anchor inference is gone. Land cap (AI_GALACTIC_3 §3.3) =
    // Base_Population_Capacity + the held points' Additional_Population_Capacity.
    std::span<const objects::ObjectId> landing_points() const { return bt_landing_; }
    // --- end BT pass ---

    bool finished() const { return finished_; }
    bool retreat_completed() const { return retreat_complete_; }  // the post-retreat (vf11) has run
    // Playtest QA D1 / story t06: a victory is declared and its countdown is running out. Hosts start the fade to the summary
    // here; end_hold_frames_left() = ticks until finished() (at least 1 while the monitor is held).
    bool end_hold_active() const { return vm_declared_ && !finished_; }
    uint32_t end_hold_frames_left() const {
        if (!end_hold_active()) return 0;
        const int32_t left = vm_countdown_ > 0 ? vm_countdown_ : 0;
        return static_cast<uint32_t>(victory_hold() > 0 && left < 1 ? 1 : left);
    }
    const galactic::BattleResult& result() const { return result_; }
    const galactic::BattleRequest& request() const { return req_; }
    const BattleStats& stats() const { return stats_; }
    // the attacker's hyperspace arrivals still running (records; a squadron container counts until its members end).
    size_t arrivals_pending() const { return arrivals_.size(); }
    // s78n t20 stage A: the land attack blocks alive (AttackBlock records, one per mover).
    size_t attack_blocks() const { return attack_blocks_.size(); }
    // cmb2 t07 (BKR2_RE_ANSWERS Q3 [H]): one MovementSystem::formation_attacks() pair - the mover's land formation (its
    // record) gets the kind-3 attack block on a hostile target (Push 0x41fd30). False: no record, locked, already on it,
    // the target gone or not hostile. land_engage_service runs it for every pair of the tick; public for tests.
    bool land_step10_attack(TacticalMode& mode, objects::ObjectId mover, objects::ObjectId target, SimRng& rng);
    // cmb2 t04 (tests): the hard point the mover's land attack block names (-1 none or no block)
    int32_t attack_block_hp(objects::ObjectId mover) const {
        for (const AttackBlock& r : attack_blocks_)
            if (r.mover == mover) return r.hp;
        return -1;
    }
    // the land formation records (LandFormationRecord, ascending mover; tests and diagnostics)
    std::span<const LandFormationRecord> land_formations() const { return lformations_; }
    // --- hangars / station upgrade / engine loops (legacy docs/re/STATION_HANGARS_SOUND.md; tactical_battle_hangar.cpp) ---
    bool engine_moving(float speed) const { return engine_loops_.moving(speed); }  // EngineLoops' moving test
    const tactical::hangar::HangarSystem* hangars() const { return hangars_.get(); }
    uint32_t hangar_launches() const { return hg_.launches; }
    // Station upgrades done so far (battle order): the host copies selection / control groups old -> new and plays the
    // announcement (owner = the upgrade object's owner: own / ally / enemy SFXEvent_Starbase_*_Upgraded).
    using StationUpgrade = BattleHangarState::StationUpgrade;
    std::span<const StationUpgrade> station_upgrades() const { return hg_.upgrades; }
    int32_t battle_tech_level(int32_t player) const { return hangar_rules().tech(player); }  // galactic tech + upgrade bonus
    // #822: the hangar and production rules (the build check and its parts, the builders, the queue rules, the tech level)
    // over this battle (battle_hangar_glue.hpp; the BattleAi and the tests read them here).
    BattleHangarGlue hangar_rules() const { return BattleHangarGlue(*hg_host_); }
    // Station contents (DUMMY_UPGRADE objects in their station) and the tactical production queues (contents.hpp).
    // Production {type_index, location = the builder, cancel, index} buys the buildable_list_tag() types of an own builder
    // (the player's faction row: _Multiplayer in a skirmish, _Campaign in any other battle, #660) - prerequisites
    // (Tactical_Build_Prerequisites: every listed type owned alive by the player [port]), Build_Limit_Current_For_All_
    // Allies (live objects of the player and allies + their queued orders), tactical_price() charged
    // through the credit hooks, Tactical_Build_Time_Seconds [port: no difficulty / modifier multipliers]. A cancel
    // (index = the order's position among the player's orders at that builder) and a builder's removal refund the
    // charge. Hashed in "battle.abilities" once anything was queued.
    const tactical::hangar::ContentsSystem* contents() const { return contents_.get(); }
    const tactical::hangar::TacticalProduction* production() const { return production_.get(); }
    // Every battle, land or space (#660; legacy docs/re/SKIRMISH_SETUP.md §3: one build manager per player; 0x35cb10 -> 0x4d9df0 -> 0x285760 gives each player a production manager in a tactical mode [H]; the check
    // 0x497140 and the service 0x498170 have no mode test [H]).
    // #662: the tactical AI's facts (builders, can-build, prices) too; its Produce_Force buys in a skirmish only
    // (AI_GALACTIC_3 §1.11 [H branch], tactical_ai.cpp).
    bool production_enabled() const { return production_ != nullptr; }
    // ref2 t02 (presentation_events.hpp): emission of the presentation events (records().drain_presentation). Off until a
    // host turns it on; not hashed, not saved, never read by the sim.
    void set_emit_presentation(bool on) { emit_presentation_ = on; }
    // #823 (battle_records.hpp): the one outbound channel - every per-tick record the battle hands its host, and the
    // presentation events (drain_presentation, the only non-const use).
    const BattleRecords& records() const { return records_; }
    BattleRecords& records() { return records_; }
    // the record types, by their earlier names
    using StoryGeneric = BattleRecords::StoryGeneric;
    using LandingUnload = BattleRecords::LandingUnload;
    using ProductionDone = BattleRecords::ProductionDone;
    using StoryGarrisonEvent = BattleRecords::StoryGarrisonEvent;
    using StoryCaptureEvent = BattleRecords::StoryCaptureEvent;
    using PadEvent = BattleRecords::PadEvent;
    using AbilityToggleEvent = BattleRecords::AbilityToggleEvent;
    using StrikeEvent = BattleRecords::StrikeEvent;
    using BombardFlashEvent = BattleRecords::BombardFlashEvent;
    using BountyPaid = BattleRecords::BountyPaid;
    using SummonSpawn = BattleRecords::SummonSpawn;
    using GravityPowerEvent = BattleRecords::GravityPowerEvent;
    using HyperspaceSfx = BattleRecords::HyperspaceSfx;
    using RetreatCancel = BattleRecords::RetreatCancel;
    // Lua Set_Garrison_Spawn (obj +0x3CB) for a SPAWN_SQUADRON object: HangarSystem::set_spawn_enabled. Unknown ids are
    // ignored. Not called yet: the Lua object bridge has no hook for the setter (it only stores
    // ScriptObjectState::garrison_spawn).
    void set_garrison_spawn(objects::ObjectId id, bool on);
    // The tactical buy bar of `builder` for `player` (the HUD's Build_NN buttons): every type of the builder's faction
    // row in list order with its price, its open orders at this builder and why a Production would be refused now
    // (block: 0 buyable, 1 QueueFull (a human's queue holds Max_Build_Queue entries), 3 Funds, 4 Prerequisite,
    // 5 Limit = ui HudBuildOption::Block; [port] no population check, so 2 PopCap never occurs). Empty when the builder is
    // not an own production builder.
    struct BuildOptionInfo {
        int32_t type = -1;
        int32_t cost = 0;
        uint32_t queued = 0;
        uint8_t block = 0;
    };
    std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore& st, int32_t player, objects::ObjectId builder) const;
    // --- end hangars ---
    uint32_t frame() const { return frame_; }
    bool is_space() const { return space_; }  // the battle's mode (renderer snapshot)
    // Retreat coordinator request (§3.4 vf9): false when not a participant, not yet allowed, already retreating or
    // prevented by an interdict / Retreat_Prevention entry.
    bool request_retreat(int32_t player);
    // the ability check of the request (AbilitySystem::retreat_blocked, TACTICAL_GAPS §1.5); in space
    // also while the player owns a live TACTICAL_SUPER_WEAPON battle unit (legacy docs/re/CU8F_T01_T02_T07_RE.md §3.2).
    bool retreat_prevented(int32_t player) const;
    // ui3 t03 (BATTLE_TRANSITIONS §3.4 vf9 reasons, presentation read): 0 = request_retreat(player) would start a retreat;
    // 1 not a participant / battle over; 2 the retreat-allowed countdown still runs; 5 a retreat already runs; 6 [port]
    // prevented (retreat_prevented: interdict, Retreat_Prevention, a super weapon in space).
    int32_t retreat_block(int32_t player) const;
    // trl2 t04 (MCX4_PRES_RE_ANSWERS_2 Q4.2, coordinator slot 15: land 0x534f40, space 0x532ee0 [H]): cancel `player`'s
    // retreat. A player cancel (`by_player`: the Retreat command with request 0, the second b_retreat click) or the
    // automatic one (the slot 9 check turning non-zero during the countdown: retreat_prevented). It clears the
    // retreating side, the countdown and the retreating flag (the light pulses) and, in space, stops each unit the start
    // turned (locomotor stop). [port] Only in the countdown (coordinator state 1): the space jump-out flight (states 2 / 4)
    // is not cancelled. False when `player` has no cancellable retreat.
    bool cancel_retreat(int32_t player, bool by_player);
    bool retreat_cancellable(int32_t player) const;
    // mcx4 t13 (presentation read; MCX4_PRES_RE_ANSWERS_2 Q4, 0x340920): retail's refusal code for the HUD line: as
    // retreat_block, with its 6 split into 3 (an interdict entry), 4 (a Retreat_Prevention entry), 1 (the story's
    // DISABLE_RETREAT) and 6 (a super weapon in space).
    int32_t retreat_refusal(int32_t player) const;
    // 0..1 progress of the retreat-allowed countdown (1 = allowed) and of the running retreat countdown (-1 when
    // none runs), for the b_retreat Build_Texture_Name dial.
    float retreat_allowed_progress() const;
    float retreat_countdown_progress() const;
    // mcx4 t14 (presentation read; MCX4_PRES_RE_ANSWERS_2 Q1.3, 0x340030): seconds left on the running retreat countdown
    // (countdown frames / 30, 0 once it ran out); -1 when no retreat runs.
    float retreat_seconds_left() const;
    // --- OI host: the retreating player while a retreat countdown runs (-1 none / done). The mode's unit-response
    // "excluded set" (legacy docs/re/AUDIO.md §3.3, STRATEGIC_GAPS §7.4 [M]): that player's units give no unit responses. ---
    int32_t retreating_player() const {
        return retreat_side_ >= 0 && !retreat_complete_ ? side_player(static_cast<uint8_t>(retreat_side_)) : -1;
    }
    // TRU1 t06 (presentation / tests): the space retreat coordinator's flight state (0 none, 2 jump-out, 4 waiting for
    // the cinematic), its cinematic counter, the retreat list in flight order and the release cursor (units at or below it
    // fly at Space_Retreat_Flight_Move_Increment from the next update on; -1 before counter 30).
    uint8_t retreat_flight_state() const { return rt_.state; }
    int32_t retreat_flight_counter() const { return rt_.counter; }
    std::span<const objects::ObjectId> retreat_flight_list() const { return rt_.list; }
    int32_t retreat_flight_released() const { return rt_.state == 2 && rt_.counter >= 30 ? rt_.release : -1; }
    // TRU1 t05 / t07 (tests, presentation): the indigenous spawners (global list order) with their activation state and
    // live spawned objects; a debris piece's expiry frame (0 = never, -1 = not a tracked debris piece).
    size_t indigenous_spawner_count() const { return sp_spawners_.size(); }
    objects::ObjectId indigenous_spawner_id(size_t i) const { return sp_spawners_[i].id; }
    int32_t indigenous_spawner_state(size_t i) const { return sp_spawners_[i].state; }
    std::span<const objects::ObjectId> indigenous_spawned(size_t i) const { return sp_spawners_[i].spawned; }
    int64_t debris_expiry(objects::ObjectId id) const {
        for (const DebrisPiece& d : sp_debris_)
            if (d.id == id) return d.expiry;
        return -1;
    }
    // --- end OI host ---
    // --- P4 sim (owner: galactic agent): the retreat dialog's Autoresolve (BT §4.5, P4_SIM_SYSTEMS §9.3): gated like a
    // retreat request of `player` (a side, retreat allowed, none running, not finished); finishes the battle with
    // result().destroyed / starbase_destroyed = the deaths so far and winner -1 (the galaxy's auto-resolve decides it:
    // CampaignBattles::auto_resolve_battle). False when the gate refuses.
    bool stop_for_auto_resolve(int32_t player);
    // --- end P4 sim ---
    std::string summary() const;
    // ref2 t04 test seam (outside the CRC, const): the adoption invariant. Every live battle unit is a live store object,
    // a combat unit, and a movement unit when movable (not while inside a garrison); every live store object of a type in the battle tables, or with a
    // LOCOMOTOR, is a battle unit or a battle container, unless a neutral player owns it (the map load leaves neutral mobile
    // objects unadopted on purpose) - an object spawned around the adopt step breaks it. One line
    // per breach ("<id> <type name>: <what>"), ascending store order; empty = clean.
    std::vector<std::string> adoption_violations(const TacticalMode& mode) const;

    const tactical::movement::MovementSystem& movement() const { return *movement_; }
    // the formation record of a squadron container (or a fighter without one); null = no formation.
    // the auto attack blocks of `key`'s movement formation (FighterBlock::pushed), bottom to top.
    std::vector<objects::ObjectId> fighter_pushed(objects::ObjectId key) const;
    const FighterFormationRecord* fighter_formation(objects::ObjectId key) const;
    // s78f review: the order block of `r` as the chase tests read it (FighterOrderView). Const read only.
    FighterOrderView fighter_order_view(const FighterFormationRecord& r) const;
    // S7 render attitude (MovementSystem::attitude in radians, for render::object_transform): roll right-handed about
    // the forward axis (positive = right wing down; a left turn banks negative), pitch right-handed about the left axis
    // (positive = nose down), applied pitch then roll to the level yaw frame of the store facing. Space fighters, land
    // flyers (and the bike lean); other movers 0 / 0. #733: a hit particle turned to its hit normal (roll 0, its pitch).
    // False (both 0) for anything else. Const read only.
    bool unit_attitude(objects::ObjectId id, float& roll_rad, float& pitch_rad) const;
    // #335: the map placement's tilt and 0x2B ALT of `id` (MapPlacementPose); false when `id` has neither (not a map
    // placement, or one with no tilt and no mini 0x2B). Const read only.
    bool map_placement_pose(objects::ObjectId id, MapPlacementPose& out) const;
    // #728: the HOLSTER_WEAPON bone's draw (EngineLoops::holster_draw at this frame): 1 drawn, 0 holstered, -1 none.
    float holster_draw(objects::ObjectId id) const { return engine_loops_.holster_draw(id, frame_); }
    const tactical::combat::CombatSystem& combat() const { return *combat_; }
    // a TEAM container's record owner (Container::owner: loss records, replenish spawns); -1 when `id` is no
    // container of this battle.
    int32_t container_owner(objects::ObjectId id) const;
    // the test seams (attack idle, clip play, crush, squad joint box, fog footprint) and mutable access to the
    // inner systems for tests are private, reached through TacticalBattleTestAccess (engine/apps/sim/tests/
    // tactical_battle_test_access.hpp). Read-only views of the inner systems stay public.
    const tactical::abilities::AbilitySystem& abilities() const { return *abilities_; }
    // the battle's AbilitySystem for a Lua ObjectBridge (ObjectBridge::abilities, ability_frame = this battle's
    // frame); make_object_bridge calls it for every battle VM. Defined in battle_object_bridge.cpp.
    void bind_script_abilities(lua::ObjectBridge& out);
    // the space-station special weapon fire of the tactical story hooks (StoryHooks::station_fire):
    // CombatSystem::special_weapon_fire of `station` at `target`.
    bool station_special_weapon_fire(objects::ObjectId station, objects::ObjectId target);
    const BattleTables& tables() const { return *tables_; }
    std::span<const AttachedEffect> attached_effects() const { return effects_; }
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    // A1 DAMAGE_TRACKING (behaviour 0x3E) per battle: objects with the behaviour are enabled at spawn and
    // serviced on their behaviour cadence (interval 30, first service at once) with AI_SpaceThreatDecayStep.
    // Fed every tick from CombatSystem::damage_events, recorded inline in TacticalBattle (S10-int).
    const ai::tactical::DamageTrackingStore& damage_tracking() const { return damage_tracking_; }
#endif
    // --- fog of war (owner: fog agent; tactical_battle_fog.cpp) ---
    // One FogOfWar per battle (BattleConfig::fog): grids created in setup() (neutral player skipped, relations
    // from CombatSystem::is_enemy, humans from the galaxy, dense mask from the mode's nebula / asteroid / ion
    // storm SPACE_OBSTACLE objects), decay at the start of tick() (common-tick step 4), REVEAL units serviced
    // after the combat events (object-service step; dead / retreated / garrisoned units undone, every shot flashes
    // the shooter for the target's owner), battle scale (land: the defender by the attacker's Modifies_Reveal_Range
    // objects; space: the attacker by the defender's), no overrun reveal (multiplayer only, not ported),
    // land setup phase when SetupPhaseEnabled. Null when fog is off or the battle is not set up.
    const tactical::fog::FogOfWar* fog() const { return fog_on_ ? &fog_ : nullptr; }
    // #1294 (presentation): the clip type the animation world plays in `id`'s primary slot now, -1 when none / no world.
    int32_t world_clip_type(objects::ObjectId id) const;
    // the battle's fog for the tactical story VMs' FogOfWar.* bindings (FogScriptHooks::fog; null when fog is
    // off). Defined in tactical_battle_fog.cpp (with engine/lua's fog bindings; otherwise a no-op).
    void bind_script_fog(lua::FogScriptHooks& out);
    // Reward_Enable_FOW on the running battle's fog (FogOfWar::reward_enable_fow). False when fog is off (the
    // caller then applies the rule to its carried flags).
    bool fog_reward_enable(bool has_param, int32_t value);
    // Carried global FOW-active flag / render option (space keeps the previous battle's values). Before setup.
    void set_fog_globals(bool fow_active, bool render_option) {
        fog_global_active_ = fow_active;
        fog_global_render_ = render_option;
    }
    // Refog hook (AI threat grid slot 3): (player, FOW cell, cell centre x, y), cell order per grid.
    void set_fog_refog(std::function<void(int32_t player, uint32_t cell, float x, float y)> fn);
    // FOW_Point_Test / FOW_Object_Hidden (FOG_OF_WAR §5) on the battle's mode; false while fog is off.
    bool fog_point_fogged(int32_t player, float x, float y, bool force) const;
    bool fog_object_hidden(int32_t player, objects::ObjectId id, bool force) const;
    // #1240 (TacticalBuildObjectsBehaviorClass slot 20, 0x42e610 [H]): build pad `id` is hidden from `player` (the local
    // player) - see pad_hidden_from_local. False for an object that is not a pad.
    bool pad_hidden(int32_t player, objects::ObjectId id) const;
    // #327 t02: FOW_Object_Hidden for an object that is not in the store (the port's projectiles): the query from `type`'s
    // behaviours in the battle's mode (TEAM / HIDE_WHEN_FOGGED, REVEAL), `owner` and `position`. [port] no footprint
    // samples: Multisample_FOW_Check needs an object's bounds, so such a type is tested at its point.
    bool fog_type_hidden(int32_t player, objects::TypeIndex type, int32_t owner, const Vec3& position, bool force) const;
    // the representative type 0x3973b0 (legacy docs/re/LUA_API.md "Find_All_Objects_Of_Type and the sibling finders") for
    // the Lua finders (lua::ObjectBridge::representative_type): a TEAM container -> its Container::type (Create_Team_Type,
    // else the company type). The battle has no tactical transport or fleet objects; anything else -> objects::kNone (the
    // binding then uses the store type).
    objects::TypeIndex representative_type(objects::ObjectId id) const;
    // mcx8 t12 (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Game_Scoring_Type): a TEAM container's company / squadron type
    // (Container::squad_type, team data +0x58) for lua::ObjectBridge::team_company_type; objects::kNone otherwise.
    objects::TypeIndex team_company_type(objects::ObjectId id) const;
    // q6 t28 (TERRAIN_WATER_POST 1.6): the map hint name (.ted chunk 0x482) of an object the map load created for a
    // placement (lua::ObjectBridge::map_hint: Find_Hint / Get_Hint / Find_All_Objects_With_Hint); "" when it has none.
    std::string_view map_hint(objects::ObjectId id) const;
    // map1 t04 (Q6_T30 3): the map marker name (.ted chunk 0x46E, MarkerDataPack) of an object the map load created; "" when
    // it has none or an empty one. [port] No reader in the port yet.
    std::string_view map_marker_name(objects::ObjectId id) const;
    // AI_GALACTIC_TOKENS 9.4: a map-placed pad's base level byte (+0x39C, map mini 0x0B) that the galactic persistence
    // add records; 0 for other objects.
    int32_t pad_base_level(objects::ObjectId pad) const;
    // what the map load did (MapLoadStats).
    const MapLoadStats& map_load_stats() const { return map_stats_; }
    // map1 t07 (REMAINING_GAPS §3.2 step 1): the local camera focus of the battle start - the chosen Space Station marker when
    // `player` is the defender of a space battle that placed its starbase there; false otherwise. [port] Read by the host.
    bool start_camera_focus(int32_t player, Vec3& out) const;
    // #72 t01: where `player`'s camera looks at the battle start (z = 0): start_camera_focus when there is one
    // (legacy docs/re/REMAINING_GAPS.md §3.2 step 1 [H]: mode +0xC0), else the centroid of the player's movable battle
    // units, else the centre of the mode's playable box [port: retail's camera start without a focus is not traced;
    // presentation only, no sim state or CRC, so no parity tier is involved].
    Vec3 start_look_at(const TacticalMode& mode, int32_t player) const;
    // A battle rebuilt by a save load drops the start focus (CampaignBattles): its setup re-ran the station pick.
    void clear_start_camera_focus() { have_focus_ = false; }
    // map1 t06 (REMAINING_GAPS §3.2 step 4): the galaxy whose structure marker memory (GalacticSim::structure_slot) the
    // placement reads (pass 1) and, when `write`, updates after placing the planet's structures (null: none, the old
    // behaviour). A battle rebuilt by a save load passes write = false.
    void set_structure_memory(galactic::GalacticSim* galaxy, bool write = true) {
        slot_memory_ = galaxy;
        slot_memory_write_ = write;
    }
    // The fog's view of a live object (Lua Reveal / Temporary_Reveal input); false when not alive.
    bool fog_object(objects::ObjectId id, tactical::fog::FogObject& out) const;
    // OI fog: host-level FOW-active flag / render option (FOG_OF_WAR §1.3, §6.5: Lua Disable_Rendering, story
    // ENABLE_FOW). Set on the battle's fog while it runs, otherwise on the carried globals used by the next setup
    // (land forces both on at setup). fog_active() = the flag game logic reads (false without fog).
    void set_fog_active(bool fow_active, bool render_option);
    bool fog_active() const;
    bool fog_render_option() const;
    // OI fog: land setup phase (FOG_OF_WAR §3.4, TACTICAL_GAPS §5.4). setup() starts it on land when SetupPhaseEnabled
    // (False in FoC and TR); the setup manager ends it when every human player sent SetupPhaseTriggerEnd (32)
    // or SetupPhaseCountdownSeconds after the first one. No-ops in space, without fog, or when not in that state.
    void fog_begin_setup_phase();
    void fog_end_setup_phase();
    bool fog_setup_phase() const;
    // OI fog: player FOW reveal-range list (+0x1f8) for the Battlefield_Modifier writer (TACTICAL_GAPS §2.3.11:
    // FOW_Reveal_Range_Multiplier per affected player, category Stacking_Category, source = (ability, user)).
    void fog_add_reveal_multiplier(int32_t player, int32_t category, uint64_t source, float multiplier);
    void fog_remove_reveal_modifier(int32_t player, uint64_t source);
    // OI fog: space reinforcement FOW sampler (TACTICAL_GAPS §5.5) over the live objects with a
    // Reinforcement_Prevention_Radius. Overlay = 0 / 0xFF per cell of `player`'s grid (render-only palette 3; false
    // without a grid). Point test = the fog / prevention part of the space drop validity (SpaceMode vf80, force 1);
    // true while fog is off.
    bool fog_reinforce_overlay(int32_t player, std::vector<uint8_t>& out) const;
    bool fog_reinforce_point_ok(int32_t player, float x, float y) const;
    // --- end fog ---
    void hash(StateHasher& h) const;  // battle-host state (participants, units, retreat, result)
    // S10-int: abilities.objects + combat.ext (S9 state) and the integration state (speed factors, particles,
    // containers, dummies, engines-offline flags). Registered by CampaignBattles as "battle.abilities".
    void hash_abilities(StateHasher& h) const;

    // ---- N1 stage 2 save / load (owner: n2-host; tactical_battle_save.cpp) ----
    // A running battle saves as several chunks, one per part (CampaignBattles registers them as save participants at the
    // battle start, campaign_battles.hpp). Between ticks only. The loader first builds the battle exactly as at its start
    // (constructor from the saved request over the restored galaxy, the same setters, setup() on the same map) - that
    // rebuilds every definition (catalog, request, config, map, battle tables, types used, constants, behaviour ids,
    // hooks, pointers between systems) - then read_part() replaces the mutable state:
    //   State      this class: participants, units, containers, particles / dummies / effects, anchors, retreat, result,
    //              stats, order queues, fog flags + pings, L1 caches / trackers / strikes, pads, BT records, OI respawns,
    //              hangar records; checks types_used_ / descs_ against the rebuilt battle. Per-tick outputs read in the
    //              same tick (story feeds, special-weapon / engine-loop events, crush events) are not saved.
    //   Movement   MovementSystem, HyperspaceDepartures, EngineControl
    //   Combat     CombatSystem, WeatherSystem
    //   Abilities  AbilitySystem, SpecialWeaponSystem (incl. its lazily added descriptors), SpaceFieldIndex
    //   Garrison   GarrisonSystem, CapturePointSystem (nothing without the garrison lib)
    //   Hangar     HangarSystem, ContentsSystem, TacticalProduction, EngineLoops (absent ones: a flag)
    //   Fog        FogOfWar (nothing without engine/tactical/fog)
    //   Damage     DamageTrackingStore (nothing without engine/ai)
    // Every module system is written through write_system / read_system (save_session.hpp; a system without write /
    // read is a build error). read_part() returns false (State: unchanged) on bad data.
    enum class SavePart : uint8_t { State, Movement, Combat, Abilities, Garrison, Hangar, Fog, Damage, Count };
    static const char* save_part_name(SavePart p);  // "battle.state", "battle.movement", ...
    void write_part(SavePart p, ByteWriter& w) const;
    bool read_part(SavePart p, ByteReader& r);
    // #951: once after every part (and every other chunk) of a successful load is read (the "battle.state" participant's
    // SaveParticipant::finalize): syncs the host-fed state derived from more than one part - the squadron share groups,
    // the movement pair gates and the hero clash pairs (#952). No part read syncs them: a test that reads parts
    // directly calls this after the last one, as the load does.
    void finalize_load();
    // each data member is SAVED, REBUILT or DERIVED in the save ledger (src/tactical_battle_ledger.hpp; new
    // member: add it there, tools/lint/check_battle_ledger.py). This self-check runs state_io on a probe: true when it
    // walks every SAVED(.., state) member and nothing else; else *err names the first difference. For the save tests.
    bool check_save_ledger(std::string* err) const;
    // q6 t28 integration: "battle.types", read before the module parts. The rebuilt battle has only the setup's types; a
    // game-object script may have added more (script_add_types), and Combat / Abilities check their table sizes. Writes
    // types_used_; the read checks the rebuilt list is its prefix and adds the tail through script_add_types (same append
    // order -> the same descriptor indices and ability types as the saving run).
    void write_types(ByteWriter& w) const;
    bool read_types(ByteReader& r);

    // refix t03 (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.6 [L]): true when the death clone of a dying_type unit takes the infantry
    // corpse path (no clone object; the dying unit's corpse row plays the clone type) instead of a store object.
    bool death_clone_corpse_path(uint32_t dying_type, int32_t clone_type, int32_t key) const;
    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §18, 0x29f270 [H]): the dying type's CategoryMask has Infantry - its death clone's
    // persistence is then GC Override_Death_Persistence_Duration instead of the clone type's own.
    bool infantry_type(uint32_t type) const;

    // #817 (architecture roadmap #794, phase A3): the battle's participant, unit and container lists, read-only - what the
    // tactical AI host (BattleAi, battle_ai.hpp) iterates instead of the private vectors. The records are the battle's own
    // (no copy) in the vectors' order: participants and containers in creation order, units ascending object id;
    // Unit::participant indexes participants(), Unit::container containers(). A span is valid until the battle next adds
    // a participant, unit or container (a tick, a spawn, a reinforcement).
    struct Participant {
        objects::ObjectHandle galactic;
        objects::ObjectId galactic_id = objects::kNoObjectId;
        int32_t owner = -1;
        uint32_t type = 0;
        uint8_t side = 0;  // 0 defender, 1 attacker
        bool reserve = false, starbase = false, structure = false, deployed = false;
        bool built = false;  // battle host: a pad UC / constructed object (no galactic counterpart)
        uint32_t script_block = 0;  // #1174: the Reinforce_Unit block (ObjectBridge reinforcement id) that brought it in; 0 none
        float pop = 0.0f, power = 0.0f;
        uint32_t spawned = 0, alive = 0;
        // --- map placement (REMAINING_GAPS §3; tactical_battle_bt.cpp "map load" / "post-load placement") ---
        bool map = false;    // a map-placed object (no galactic counterpart)
        bool third = false;  // owned by neither the attacker nor the defender: not counted for victory / side power
        bool unplaced = false;  // §3.2 step 4: a structure with no free marker is not spawned
        int32_t other_type = -1;  // §3.2 step 3: Place_Other_Type_At_Every_Specific_Marker_Position (one per spot)
        bool escort = false;  // a Space_Escort_Unit_Types object of a start unit (built, deployed with its side) [not saved: setup only]
        std::vector<std::pair<Vec3, Vec3>> spots;  // marker positions / facings (starbase, structures, step 3 types)
    };
    // #1168 / a1i t05 (A1_READINGS §35.4 item 3): a campaign land battle refuses (silently) a reserve whose type stays in its
    // transport during ground battles or one the battle planet restricts; false in space and skirmish.
    bool reinforce_type_refused(const Participant& p) const;
    struct Unit {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        uint32_t participant = 0;
        uint32_t type = 0;
        uint8_t side = 0;
        bool movable = false, alive = true, retreated = false;
        bool tracked = false;     // DAMAGE_TRACKING
        bool engines_offline = false;  // S10-int: last ENGINE hardpoint destroyed (cleared by EnginesOnline)
        uint32_t dt_next = 0;     // next DAMAGE_TRACKING service frame
        uint32_t container = 0xFFFFFFFFu;  // index into containers_
        float power = 0.0f, range = 0.0f;
        // OI abilities §5.2: a DEPLOY_TROOPERS member attached at bone `attach_bone` of `attached_to` (0x38d320) and
        // obj +0x3a2 (`flags_3a2`, bit 2 set at the spawn) [port: recorded, the position is not pinned to the bone].
        objects::ObjectId attached_to = objects::kNoObjectId;
        int32_t attach_bone = -1;
        uint8_t flags_3a2 = 0;
        bool fighter_seen = false;  // S7 fighters: set_fighter_params done (fighter_sync)
        // #357: the store position at the start of this tick's movement and of the previous tick's (movable units; the
        // locomotor pack's +0x164 / +0x194 snapshots a death clone's V comes from, 0x29f270). `snapped`: snap0 is set.
        Vec3 snap0{}, snap1{};
        bool snapped = false;
    };
    struct Container {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        uint32_t alive = 0;
        bool removed = false;
        bool team = false;   // battle host: a Create_Team_Type TEAM object (follows its first live member)
        uint32_t type = 0;   // battle host: the container's type
        int32_t owner = -1;  // battle host
        uint32_t squad_type = 0xFFFFFFFFu;  // S7 fighters: the company / squadron type (Squadron_Formation_Error_Tolerance)
    };
    std::span<const Participant> participants() const { return parts_; }
    std::span<const Unit> units() const { return units_; }
    std::span<const Container> containers() const { return containers_; }

private:
    template <class Ar, class Self>
    static void state_io(Ar& a, Self& b);  // tactical_battle_save.cpp
    void resume_tick_context();            // tactical_battle.cpp (BattleHooks is defined there)
    void attach_rocket_terrain();          // land heightmap for spline rockets (setup and after a load)
    void share_groups_sync();              // squadron share groups (tick start and the load finalize step)
    friend class BattleHooks;
    friend struct TacticalBattleTestAccess;  // tests only (engine/apps/sim/tests/tactical_battle_test_access.hpp)
public:  // #817 BattleAi host interface
    tactical::fog::FogOfWar* fog_rw() { return fog_on_ ? &fog_ : nullptr; }  // mutable fog (the AI's lane writes; null: no fog)
private:
    // s78k t05 test seams (ALAMO_SIM_HAVE_ANIM; without it both return false): the combat hook of slot 47 (the attack-idle
    // pose, CombatHooks::attack_idle) on `id` with the caller's generator, and a clip play on the battle's animation world
    // (index 0, looping, hard cut). False when the battle has no animation world or `id` has no row in it.
    bool test_attack_idle(objects::ObjectId id, bool arg, SimRng& rng);
    bool test_play_clip(objects::ObjectId id, int32_t clip_type);
    // r3g t05 test seam (MOVEMENT §5.5): `crusher` (a battle unit) crushes `victim` now, as a movement crush event does.
    // False when either is not a live battle unit.
    bool test_crush(objects::ObjectId crusher, objects::ObjectId victim);
    // s78n t09 test seam (TACTICAL_COMBAT §5.4.4 item 1, 0x404450): the joint box half-extents (along / across the
    // facing) of movement-backed land squad container `id` - the AbilityHost::land_squad_slots input Bribe's E_T folds
    // (abilities::squad_joint_half_extents). False: not such a container. Const read only.
    bool squad_joint_box(const objects::ObjectStore& st, objects::ObjectId id, float& hx, float& hy) const;
    struct TimedObject {  // PARTICLE objects (death frame) and dummy targets (spawn frame)
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        uint32_t frame = 0;
    };
    // #357: a spin-away death clone's DeathDataPack spin state (docs/re/SPIN_AWAY_DEATH.md): V (+0x38), the path's control
    // points (+0x20, empty when V = 0), the travelled distance (+0x28), the roll accumulator (+0x2c, 0 until the first
    // service) and the clone's roll / pitch / yaw (obj +0x84..+0x8c, degrees). The spline is rebuilt from the points.
    struct SpinWreck {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        Vec3 v{};
        std::vector<Vec3> pts;
        float dist = 0.0f, acc = 0.0f, roll = 0.0f, pitch = 0.0f, yaw = 0.0f;
        uint32_t born = 0;                      // battle frame of the death: the first service is on a later tick
        tactical::combat::RocketSpline spline;  // not saved: rebuilt from pts (build_spin_spline)
    };
    // #357: what a death clone takes from the dying object (0x29f270): V and its roll / pitch (degrees).
    struct DeathMotion {
        Vec3 v{};
        float roll = 0.0f, pitch = 0.0f;
    };
    void service_damage_tracking();
    void add_participant(objects::ObjectHandle g, int32_t owner, uint8_t side, bool reserve, bool starbase, bool structure);
    // trl2 t02 (0x373500 pop(T, mode)): the mode's override (Space_ / Land_Override_Population_Value) when >= 0, else
    // Population_Value.
    float participant_pop(const galactic::ConflictTypeInfo& ti) const {
        const int32_t o = space_ ? ti.space_population_override : ti.land_population_override;
        return static_cast<float>(o >= 0 ? o : ti.population);
    }
    // `member_first` / `member_count` spawn a member range of an already deployed participant (one landing
    // unload step: one team chunk or one vehicle); the default spawns everything once.
    void deploy(TacticalMode& mode, uint32_t participant, SimRng& rng, uint32_t member_first = 0,
                uint32_t member_count = 0xFFFFFFFFu);
    void space_obstacles_sync(const TacticalMode& mode);  // SPACE_OBSTACLE units as space static entries
    // S8 t02 / S7 t13 (MOVEMENT §1.3 / §2.2): obstacle footprints of single objects under their object id (tactical_battle.cpp).
    bool land_obstacle_attach(const TacticalMode& mode, objects::ObjectHandle h, const ParallelFor& pf = serial_for);   // LAND_OBSTACLE stamp; false: none
    bool space_obstacle_attach(const TacticalMode& mode, objects::ObjectHandle h);  // SPACE_OBSTACLE static entry
    void land_obstacles_sync(const TacticalMode& mode, const ParallelFor& pf);  // stamp new LAND_OBSTACLE objects, unstamp the gone
    std::vector<uint8_t> land_obstacle_none_;  // per type, 1 = no footprint (no XML size, no model); derived, not saved
    Vec3 slot_position(uint8_t side, uint32_t passability_mask);
    Vec3 snap_passable(Vec3 p, uint32_t passability_mask, bool always) const;  // slot_position's box clamp + cell search
    std::vector<Vec3> drop_pos_;  // a1g t04 follow-up: order_reinforce's land layout slots for deploy (transient)
    bool deploy_unload_ = false;  // deploy places a landing object's company (keeps the side facing; transient)
    std::vector<Vec3> drop_face_;  // per member (deploy's member index), the landing unload facing (transient)
    // a1i t04 (A1_READINGS §35.2): one landing object (TransportDataPack fields in brackets).
public:  // #817 BattleAi host interface
    struct Landing {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        uint32_t participant = 0;
        uint8_t state = 4;               // [+0x50] 4 waiting (hidden), 1 landing, 2 unloading, 3 taking off
        bool timed = false;              // BattleConfig::landing_unload_timed at the order
        uint32_t timer_start = 0, timer_len = 0;  // [+0x60 / +0x64] frames
        uint32_t unloaded = 0;           // [+0x68] members spawned
        uint32_t next_offset = 0;        // [+0x90]
        uint32_t remove_frame = 0;       // untimed: the take-off frame
        // the Land (state 1) / Takeoff (state 3) clip at 1.15: the frame it started, its frame count (0: the
        // model has no such clip - [port] the state passes at once) and its sim rate (fps / 30 x 1.15).
        uint32_t anim_start = 0, anim_count = 0;
        float anim_rate = 0.0f;
        std::vector<Vec3> targets;       // [+0x78] exit targets (world), one per step
        std::vector<objects::ObjectId> units;  // [+0xa8] unloaded units (locked while unloading)
    };
private:
    // The land landing object of a Company_Transport_Unit company (id kNoObjectId: none).
    Landing spawn_landing(TacticalMode& mode, const Participant& p, float x, float y);
    uint32_t landing_step_frames(int32_t player) const;  // 2 s x (1 + Reinforcement_Deploy_Time_Multiplier list)
    void landing_service(TacticalMode& mode, SimRng& rng);  // timed state machine + take-off removal (each tick)
    bool landing_locked(objects::ObjectId id) const;       // an unloaded unit of an unloading landing (exit path lock)
    std::vector<Landing> landings_;                        // live landing objects
    // a1i t05 (A1_READINGS §35.4 item 4): the space Reinforce members' positions around (x, y), in spawn order (one member:
    // the point). False when a member's model box is not loaded (no model data) [port: the rows of 6 then].
    bool space_member_spots(TacticalMode& mode, const Participant& p, float x, float y, std::vector<Vec3>& out) const;
    // q6 (OBJECT_SCRIPTS §10.4 step 5): Spawn_Unit's member spots around `at`, in member order: per member the free
    // placement ring search (radius 2500, start angle yaw - 45), land candidates on a pure-Clear cell with z := terrain
    // height; each placed member blocks the later ones; no free spot -> `at`.
    void script_member_spots(const TacticalMode& mode, std::span<const uint32_t> members, Vec3 at, float yaw_deg,
                             std::vector<Vec3>& out) const;
    // #709: a land campaign defender's start entry at the next Defending Forces marker (then the anchor), its members at
    // the carrier's Exit_Door (0x2a00b0 [H]); fills parts_[pi].spots.
    void bt_door_layout(const TacticalMode& mode, uint32_t pi, std::span<const size_t> markers, size_t& next);
    BattleRecords records_;  // #823: the outbound records (records(); not saved, not hashed)
    bool emit_presentation_ = false;
    void present(PresentationEventKind kind, int32_t player, objects::ObjectId builder, int32_t type, uint32_t order) {
        if (emit_presentation_) records_.presentation_.push_back({kind, player, type, builder, order, frame_});
    }
    // #327 t06: PresentationEventKind::UnitDied (presentation_events.hpp).
    void present_unit_died(int32_t owner, objects::ObjectId id, uint32_t type, int32_t clone_type, objects::ObjectId clone,
                           const Vec3& at) {
        if (!emit_presentation_) return;
        PresentationEvent e{PresentationEventKind::UnitDied, owner, static_cast<int32_t>(type), id, 0, frame_};
        e.clone = clone;
        e.clone_type = clone_type;
        e.x = at.x;
        e.y = at.y;
        e.z = at.z;
        e.spin = clone != objects::kNoObjectId && spin_wreck(clone) != nullptr;  // #357: Start_Die at the wreck's end
        records_.presentation_.push_back(e);
    }
    // #357: PresentationEventKind::SpinAwayEnded - spin-away wreck `clone` (of `clone_type`, owned by `owner`) ended at `at`.
    void present_spin_end(int32_t owner, objects::ObjectId clone, int32_t clone_type, const Vec3& at) {
        if (!emit_presentation_) return;
        PresentationEvent e{PresentationEventKind::SpinAwayEnded, owner, clone_type, clone, 0, frame_};
        e.clone = clone;
        e.clone_type = clone_type;
        e.x = at.x;
        e.y = at.y;
        e.z = at.z;
        records_.presentation_.push_back(e);
    }
    void reinforce(TacticalMode& mode, SimRng& rng, bool force_empty_sides);
    // The S10 stand-in [port] (the one copy; BattleAi::standin_orders calls it): each movable unit not skipped
    // attacks its nearest enemy (land: the auto-attack block push; space: a move to 70 % of its range). `skip_owner`
    // leaves out the owners another orderer drives (BattleAi: the players its tactical AI controls); empty = none.
public:  // #817 BattleAi host interface
    void issue_orders(TacticalMode& mode, SimRng& rng, const std::function<bool(int32_t)>& skip_owner = {});
private:
    void retreat_policy();
    void complete_retreat(TacticalMode& mode, uint8_t side);
    // --- space retreat jump-out flight (TRU1_C_RE §2; tactical_battle_retreat.cpp) ---
    // Coordinator states 2 (jump-out) and 4 (waiting for the retreat cinematic) between the countdown end and
    // complete_retreat (state 3). The cinematic camera's frame counter times the flight; [port] it runs one step per
    // tactical frame from the countdown end, active whenever the battle is space and In_Game_Cinematics is set.
    struct RetreatFlight {
        uint8_t state = 0;            // 0 none (or done), 2 jump-out, 4 waiting
        int32_t counter = 0;          // cinematic frame counter (+0x154)
        int32_t release = 0;          // release cursor (+0x60): units at or below it fly at the flight increment
        int32_t sound = 0;            // sound cursor (+0x6c)
        int32_t wait = 0;             // frames until the next release (+0x68)
        Vec3 dir{-1.0f, 0.0f, 0.0f};  // flight direction: opposite the ATTACKER ENTRY POSITION marker's facing
        std::vector<objects::ObjectId> list;  // retreat list in flight order (dead units keep their slot)
    };
    RetreatFlight rt_;
    bool rt_begin_flight(TacticalMode& mode, uint8_t side);  // countdown end: false = no flight (complete at once)
    bool rt_flight_tick(TacticalMode& mode);                 // one coordinator update in state 2 / 4: true = done
    void rt_move(TacticalMode& mode, objects::ObjectId id, float step);
    bool rt_listed(objects::ObjectId id) const;
    bool bt_attacker_entry(Vec3& pos, Vec3& facing) const;  // first Attacker Entry Position marker (map order)
    // a unit of the space retreat list (vf8): a live mover of `side` that is no team member (and not
    // departing through Hyperspace_Away).
    bool retreat_listed(const Unit& u, uint8_t side) const;
    // the space retreat start marker (0x533220): the first Attacker Entry Position marker, else the last marker in
    // map order; false without markers.
    bool bt_retreat_marker_facing(Vec3& facing) const;
    // trl2 t01 (TRL2_A_RE_ANSWERS Q1, 0x2a1eb0 step 4 pass 0 [H]): campaign space battle - each live ground structure of the
    // battle planet whose type sets Is_Special_Weapon_In_Space (and is no orbital structure) puts its own type into the
    // battle for the planet owner at the first DUMMY_SPECIAL_WEAPON_SOURCE object, registered with the L1 systems; one per
    // (owner, Special_Weapon_Index). Returns the number spawned.
    uint32_t bt_ground_special_weapons(TacticalMode& mode);
    // #725 (0x293d60 from the skirmish start 0xeed80, Load_Map 0x56480 [H]): a skirmish space map gives each slot player
    // whose faction Is_Playable its faction's Standalone_Space_Maps_Special_Weapon_A, then _B, at the first
    // DUMMY_SPECIAL_WEAPON_SOURCE object (else the map origin), when the type's Special_Weapon_Index >= 0. Returns the count.
    uint32_t bt_standalone_space_weapons(TacticalMode& mode);
    void bt_ttm_stamp(const objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id, SimRng& rng);  // #498
public:
    // #734 one cell of the terrain-texture stamp 0x1341e0 [H]: n = Get_Int(1, Terrain_Resurface_Rand) from the synced
    // stream (0x1ffb40, SimRng::range_int: no draw when the bounds are equal, rejection steps when the range + 1 is not a
    // power of two). A step with n > 1 is a repaint candidate (ttm_stamp).
    static int32_t ttm_cell_draw(SimRng& rng, int32_t resurface_rand) { return rng.range_int(1, resurface_rand); }
    // #1344 the stamp's slope test (0x1341e0 [H]): a candidate cell is repainted only when its normal's z >= 1 - Tolerance
    // (FoC .03: within about 14 degrees of flat).
    static bool ttm_flat_enough(float normal_z, float tolerance) { return normal_z >= 1.0f - tolerance; }
    // #1344 the rectangle of one stamp call (0x624310 -> 0x1341e0 [H]). A step (i, j), i = 0, 10, .. <= x_extent (outer),
    // j = 0, 10, .. <= y_extent (inner), float accumulation, is the local point (i + x0, j + y0), rotated by the angle
    // and moved to the centre: x = (lx cos - ly sin) + cx, y = (ly cos + lx sin) + cy.
    //   own stamp: the object's x, y (+0x78 / +0x7c), its yaw (+0x8c, degrees x 0.017453292), extents (Obstacle_Width + 80,
    //     Obstacle_Height + 80) and start (Obstacle_X_Offset - 40, Obstacle_Y_Offset - 40); a zero offset is
    //     -|box half y| x Scale_Factor (X, 0x372e20) / -|box half x| x Scale_Factor (Y, 0x372ec0), the halves the zero
    //     width / height take (bt_ttm_stamp).
    //   join stamp: angle 0, centre the midpoint, extents max(|dx|, 60) x max(|dy|, 60), start -extent / 2.
    struct TtmRect {
        float cx = 0.0f, cy = 0.0f;
        float cos_a = 1.0f, sin_a = 0.0f;
        float x0 = 0.0f, y0 = 0.0f;
        float x_extent = 0.0f, y_extent = 0.0f;
    };
    // #1344 TERRAIN_TEXTURE_MODIFICATION's terrain repaint, 0x1341e0 [H]. Per step: n = ttm_cell_draw (always, keeping the
    // synced stream in step); when n > 1 and `enabled` (the type's Terrain_Texture_Modifier_Square, +0xda, default on):
    // the grid vertex (floor(x / 20), floor(y / 20)), each clamped to the grid (an out-of-int value clamps to 0, as
    // cvttss2si's 0x80000000 does), and when ttm_flat_enough(ttm_normal_z(vertex), tolerance) its texture byte
    // (terrain +0x20, 4 bytes per vertex, byte +2: Terrain::material) becomes `material`. Retail's byte is the one
    // 0x133b10 / Terrain::cell_surface_type reads, so the repaint is sim state (the cover test and SurfaceFX read it).
    // Without a terrain grid (`t` null or empty) only the draws are made. Returns the steps.
    static uint32_t ttm_stamp(terrain::Terrain* t, const TtmRect& r, SimRng& rng, int32_t resurface_rand, float tolerance,
                              uint8_t material, bool enabled);
    // #1344 the z of a grid vertex's quantised normal: the byte terrain +0x50 (0x137bf0: 0x135b80's normal, quantised by
    // 0x231de0 to the table entry with the largest dot product, first on ties) read back through the table 0x231da0
    // (0x231e70: entries 0..254 Halton base 2 / base 3 from index 0, (sqrt(1 - v) cos 2 pi u, sqrt(1 - v) sin 2 pi u,
    // sqrt v), entry 255 (0, 0, 1)) [H]. 0x135b80's gradients are retail's, including their mixed-up terms:
    //   gx = 2 (H(x+1, y) - H(x+1, y-1)) + (H(x+1, y-1) - H(x-1, y-1)) + (H(x+1, y+1) - H(x-1, y+1))
    //   gy = 2 (H(x, y+1) - H(x-1, y+1)) + (H(x-1, y+1) - H(x-1, y-1)) + (H(x+1, y+1) - H(x+1, y-1))
    //   n = (2s gy - 4s gx, 2s gx - 4s gy, 12 s^2) normalised, s = 20, H clamped to the grid.
    // [M] the table is built with dmath's sin / cos (retail: the CRT's), so a near tie can quantise differently.
    static float ttm_normal_z(const terrain::Terrain& t, int32_t x, int32_t y);
private:
    // --- SPAWN_INDIGENOUS_UNITS and DEBRIS (TRU1_C_RE §1 / §3; tactical_battle_spawners.cpp) ---
    struct IndigenousSpawner {
        objects::ObjectId id = objects::kNoObjectId;
        int8_t state = -1;     // chance activation: -1 undecided, 0 off, 1 on
        uint32_t next = 0;     // next spawn frame (mode frame)
        std::vector<objects::ObjectId> spawned;  // its live spawned objects, spawn order
    };
    struct DebrisPiece {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectId particle = objects::kNoObjectId;  // the Debris_Attached_Particle object (kNoObjectId: none)
        uint32_t expiry = 0;   // mode frame of the expiry, 0 = never
        float roll = 0.0f, pitch = 0.0f, yaw = 0.0f;  // orientation angles (degrees), obj +0x84 / +0x88 / +0x8c
    };
    std::vector<IndigenousSpawner> sp_spawners_;  // the global spawner list, attach order ([port] ascending id)
    std::vector<DebrisPiece> sp_debris_;          // ascending id
    // tru2 t01 (TRU1_C_RE §1.3 / §1.4, MCX4_T11_T12_RE_ANSWERS "Max_Distance_From_Spawner"): the INDIGENOUS_UNIT (0x20)
    // objects in ascending id and the home / leash a spawner wrote on the ones it made (pack +0x28..+0x34; the others keep
    // no home: (-1, -1, -1), leash 0, so they wander over the map rectangle).
    struct IndigenousHome {
        objects::ObjectId id = objects::kNoObjectId;
        Vec3 home{-1.0f, -1.0f, -1.0f};
        float leash = 0.0f;
    };
    std::vector<objects::ObjectId> sp_indigenous_;  // ascending id
    std::vector<IndigenousHome> sp_homes_;          // ascending id
    void sp_wander(TacticalMode& mode, SimRng& rng);  // the INDIGENOUS_UNIT services due this frame (0x621d80)
    void sp_wander_one(TacticalMode& mode, SimRng& rng, objects::ObjectHandle h);
    bool sp_idle_clip(objects::ObjectId id) const;  // the current clip is an idle type (0x27b5e0); no animation: true
    objects::ObjectId sp_scanned_ = 0;            // highest object id already looked at for the two behaviours
    bool sp_used_ = false;
    void sp_add_types();                          // setup: the spawned types of the map's spawners join the tables
    void sp_tick(TacticalMode& mode, SimRng& rng);  // per tick: register new objects, debris services, spawner services
    void sp_activate(const TacticalMode& mode, SimRng& rng, size_t index);
    // 0x5310b0 for one spawner type: every live spawner of `type` decided, T = int(N x chance) of them on (chance < 0 = the
    // type's Spawn_Indigenous_Units_Chance; > 1 = percent). Returns N. (sp_activate, SET_SPAWN, SET_PLANET_SPAWN.)
    // `include_off`: SET_SPAWN's re-balance (STORY_REWARDS_GALACTIC §1.13: N = on + off, every spawner of the type, the ones
    // already off join the off pool); false: the first-service activation (TRU1_C_RE §1.2: pool U = the undecided ones).
    uint32_t sp_rebalance(const TacticalMode& mode, SimRng& rng, objects::TypeIndex type, float chance, bool include_off);
    // mcx6 SET_PLANET_SPAWN reader 0x4b71c0 (§1.8): at the first spawner scan of the battle, each spawn-map entry of the
    // battle planet (ascending key CRC) re-balances the spawner type its key names, before any spawner's first service.
    void sp_planet_spawn(const TacticalMode& mode, SimRng& rng);
    void sp_service(TacticalMode& mode, SimRng& rng, size_t index);
    objects::ObjectHandle sp_spawn_one(TacticalMode& mode, SimRng& rng, objects::ObjectHandle spawner, const Vec3* centre);
    // the owner of a spawned indigenous unit - `owner` (the spawner's), or on a Corrupt_Militia planet the first
    // Benefits_From_Corruption player for an Is_Indigenous_Unit_Corruptible type (0x5314f0).
    int32_t sp_corrupt_owner(objects::TypeIndex unit_type, int32_t owner) const;
    int32_t sp_place(TacticalMode& mode, objects::ObjectHandle h, Vec3 p);  // 0 placed, 1 blocked, 2 no place
    void sp_debris_expire(TacticalMode& mode, SimRng& rng, const DebrisPiece& d);
    // --- victory monitor (tactical_battle_victory.cpp) ---
    struct VmRecord {
        uint8_t type = 0;
        int32_t player = -1;
        int32_t countdown = 0;  // +8: frames from the declaration to the end
        bool silent = false;    // +0x15
    };
    struct VmTracked {  // a victory-relevant object at the last scan
        objects::ObjectId id = objects::kNoObjectId;
        int32_t owner = -1;
        bool base = false;  // skirmish map: DUMMY_LAND_BASE_LEVEL_COMPONENT (land) / DUMMY_STAR_BASE (space)
    };
    void vm_setup(TacticalMode& mode);  // end of setup(): records + the first scan
    void vm_scan(const TacticalMode& mode, std::vector<VmTracked>& out);
    void vm_add_record(uint8_t type, int32_t player, int32_t countdown, bool silent);
    bool vm_test(uint8_t type, int32_t player);       // 0x344710 with its gates
    bool vm_evaluate(uint8_t type, int32_t player);   // the condition alone
    bool vm_blocker(int32_t player, bool base_only);  // an active relevant object of an enemy of `player`
    bool vm_hq_blocker(int32_t player) const;         // 0x14, an enemy HQ_Win_Condition_Relevant structure
    void vm_object_lost(const VmTracked& t);          // 0x2c0340
    void vm_retreat_complete(int32_t retreated);      // 0x340750
    void vm_raise();                                  // 0x341fe0
    void vm_release(bool replay);                     // 0x3440a0
    void vm_sync_tsw();                               // TSW fire / state-13 holds -> raise / release
    bool vm_base_object(const objects::ObjectStore& st, objects::ObjectHandle h) const;
    // ccpgt t02 (SKIRMISH_SETUP §4.2): the domination rule.
    bool vm_cp_relevant(const objects::ObjectStore& st, objects::ObjectHandle h) const;  // CAPTURE_POINT + the type flag
    // Every relevant point except `skip` allied with `player`; `any` = at least one relevant point (skip excluded).
    bool vm_cp_all_allied(int32_t player, objects::ObjectId skip, bool& any) const;
    bool vm_player_playable(int32_t player) const;
    void vm_cp_capture(objects::ObjectId point, int32_t new_owner);  // 0x360d90, before the new owner is written
    void vm_cp_disarm();
    void check_victory(TacticalMode& mode);
    // BT §3.1a item 1 (0x372230): Victory_Relevant, else Space_ / Land_Victory_Relevant of the type. Cached per type in
    // vr_cache_ (0 unknown, 1 no, 2 yes): a pure function of the type data and the mode, not saved.
    bool victory_relevant(uint32_t type);
    void finish(int32_t winner, uint8_t victory, int32_t retreated);
    float side_power(uint8_t side) const;
public:  // #817 BattleAi host interface
    int32_t side_player(uint8_t side) const {
        return side == 0 ? req_.info.defender : side == 1 ? req_.info.attacker : skirmish_slot_player(side);
    }
private:
    uint8_t owner_side(int32_t owner) const;  // 0 the defender, a skirmish slot k >= 2 -> k, else 1
    // #334 t01: a unit a retreat of `side` takes along (the flag, the list, the turn, the attrition, the end): one of the
    // side's own, not a third party's (a map unit of neither side, which owner_side also puts on side 1). Retail's retreat
    // is per player (SpaceRetreatCoordinatorClass vf11 0x5335f0 [H]: the retreating player's objects).
    bool retreat_side_unit(const Unit& u, int32_t side) const;
public:  // #817 BattleAi host interface
    Unit* unit_by_id(objects::ObjectId id);
private:
    // cu8j t02 (MOVEMENT §4.7.1): the adopt 0x39bcb0 of object h - the predicate (not a TEAM member; the mode's locomotor
    // kind, a TEAM_LOCOMOTOR container only when a member's locomotor admits; [port] builders and hyperspacing objects are
    // not tested), then for a movement unit MovementSystem::adopt (no draw while it has a coordinator; `leave` first leaves
    // every coordinator: stop_and_hold), for any other object one FormationClass ctor draw. True = one draw.
    bool mv_adopt(const TacticalMode& mode, objects::ObjectHandle h, SimRng& rng, bool leave = false);
    int8_t mv_adopt_kind(uint32_t type);  // per type and mode: 1 land, 2 space, 0 not admitted, -1 TEAM_LOCOMOTOR (cached)
    // cu8l t02 (CU8K_T02_T06_RE §3 rule 6): the first movement lock's split / adopt of a unit or TEAM container (no
    // draw for a squad member, or an object in a coordinator without a formation). True = one draw.
    bool mv_first_lock(const TacticalMode& mode, objects::ObjectId id, SimRng& rng);
    std::string_view mv_locomotor_token(uint32_t type) const;  // the mode's active *_LOCOMOTOR behaviour token (empty: none)
    bool mv_self_registers(uint32_t type) const;  // LandTeamContainer (land) / SimpleSpace (space) locomotor
    // cu8l t01 (CU8K_T02_T06_RE §1.2, §4 rules 1 / 4): a new land team container containers_[ci] (object type `object_type`)
    // whose LandTeamContainer locomotor registers it at creation - its own coordinator, no draw now, one composition at the
    // next step 10 (coordinator creation order). The container walks itself (mv_squad_add); else its `members` stand in.
    // Nothing for space, without movement or another locomotor. Starting companies and indigenous packs (#114).
    void mv_register_land_team(TacticalMode& mode, size_t ci, uint32_t object_type, std::span<const objects::ObjectId> members);
    // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2, MOVEMENT §3.7): makes land squad container containers_[ci] (object type
    // `object_type`, a LAND_TEAM_CONTAINER locomotor) a movement unit walking its own path, its members steering to their
    // slots (MovementSystem::set_land_team). False (nothing changed): a member is not a Default-locomotor walker without
    // Uses_Multiple_Locomotors [port: such squads keep bt_team_positions' re-centring].
    bool mv_squad_add(TacticalMode& mode, size_t ci, uint32_t object_type);
    // s78n t09 (TACTICAL_COMBAT §5.4.6 items 1, 2, 4): 0x371be0 - a type's half-extents (Custom_Hard_X/YExtent x
    // Scale_Factor when both > 0, else per axis the mode model's collision-bound half x / y x Scale_Factor, no model 0);
    // 0x396850 for a unit (0x371d20, the deployed pair, for a deploying / deployed Deploys walker).
    void type_half_extents(uint32_t type, float& hx, float& hy) const;
    void unit_half_extents(const Unit& u, float& hx, float& hy) const;
    // s78n t20 (MOVEMENT §5.3.1 item 5, §5.4.3, §5.4.4): the type's half extents 0x371be0 of a land mover, for its
    // movement unit (mv::UnitDesc::type_hx / type_hy: the early-arrival box and the StoppedVsStopped cost radius).
    void mv_type_extents(tactical::movement::UnitDesc& d, uint32_t type) const;
    // s78n t10 (§5.4.6 item 2, 0x371d20 as 0x396850 selects it): replaces (hx, hy) by the deployed pair when object `id`
    // of type `type` is a movement-backed Deploys walker in Walk state 0x18 / 0x19 with Custom_Hard_XExtent_Deployed > 0.
    // Const reads only (the fog footprint calls it from the parallel filter).
    void deployed_half_extents(uint32_t type, objects::ObjectId id, float& hx, float& hy) const;
    // s78n t09 (§5.4.4 item 1, 0x404450): a movement-backed land squad container's joint box input - its live members'
    // slots (team index order) with their half-extents, the container type's MaxJiggleDistance and the container's
    // facing. False: not such a container.
    bool squad_joint_slots(const objects::ObjectStore& st, objects::ObjectId container,
                           std::vector<tactical::abilities::SquadSlot>& slots, float& jiggle, Vec3& facing) const;
    void combat_team_positions(const objects::ObjectStore& store);  // CombatSystem::set_team_position per team
    void s4_rejoin_squad(TacticalMode& mode, const Unit& u, Vec3 at);  // s78n review: a member out of a garrison
    // s78n t14 (FIGHTER_FLYING §7.2 / §7.4): a squad member's layout shape (MovementSystem::set_team_member_shape); the
    // garrisoned squad container (the last member in takes it in; a squad leaves as one, see s4_squad_leave).
    void mv_team_shape(const Unit& u);
    struct SquadExit {
        objects::ObjectId container = objects::kNoObjectId;
        objects::ObjectId holder = objects::kNoObjectId;  // the host it leaves (the garrison-host gate)
        Vec3 at{};          // E: where the container was put (the host centre)
        Vec3 to{};          // X: the walk-out point (Exited)
        bool walk = false;  // Exited (walk out to X) / Ejected (everything at the host position)
    };
    void s4_squad_enter(TacticalMode& mode, const Unit& u, Vec3 host);
    // s78n t18 (FIGHTER_FLYING §7.4): the movement-backed land squad container a unit garrisons with (kNoObjectId: it
    // garrisons on its own), GarrisonSystem's group of a unit (the container type's Garrison_Value, default 1, and
    // Garrison_Category), the squad's live members of an order, and the range tests' radius 0x443ce0 of an approaching
    // key (s78n t20 batch 2: the 3-D length of the half-extent vector of its world box - a squad container's the members'
    // live union box 0x405320, a unit's its own TacticalMode::bounds_of box).
    objects::ObjectId s4_squad_of(objects::ObjectId unit) const;
    bool s4_group(objects::ObjectId unit, tactical::garrison::GarrisonGroup& g) const;
    float s4_reach_radius(TacticalMode& mode, objects::ObjectId key) const;
    // s78n t20 batch 2: a holder's entry bones (BattleCatalog::entry_bones) into its descriptor
    void s4_holder_bones(uint32_t type, tactical::garrison::HolderDesc& hd) const;
    // s78n t20 batch 2 (MOVEMENT §5.3 "Hover in full", death 0x391310): a GARRISON_HOVER host dying while not grounded
    // kills its occupants - called by the death paths before the host's mover is removed (the hover state goes with it).
    void s4_hover_death(objects::ObjectId id, Vec3 at, Vec3 facing);
    // s78n t20 batch 2 (0x3982b0): the 3-D length of the object's model-box half-extent vector (TacticalMode::bounds_of)
    float s4_extent_len(TacticalMode& mode, objects::ObjectHandle h) const;
    Vec3 s4_squad_leave(TacticalMode& mode, const tactical::garrison::GarrisonEvent& e, std::vector<SquadExit>& outs,
                        std::vector<tactical::garrison::GarrisonEvent>& events);
    std::vector<int8_t> adopt_kind_;      // mv_adopt_kind cache (+1; 0 = not computed); derived, not saved
    bool deploy_script_ = false;          // deploy() for a script spawn (no team helper adopt; transient)
    // FIGHTER_FLYING §6.3.1: FlyingHooks::clearance type data per object (ClearanceInfoFn), cached per type.
    bool clearance_info(objects::ObjectId id, tactical::movement::ClearanceInfo& out);
    // SPACE_AVOIDANCE: the avoidance tree members (space battles), rebuilt from the committed store before the movement
    // tick, ascending object id; FighterAvoidFn = tactical::movement::space_avoid over them.
    void avoid_snapshot(const objects::ObjectStore& store);
    void unit_gone(TacticalMode& mode, Unit& u);  // container bookkeeping after a death / retreat
    // #820: a battle unit leaves the battle through remove_unit. The cause picks, by removal_policy, which systems are
    // told; the order is fixed: the unit's flag (dead, or retreated), hangars, abilities, [before_destroy], an early store
    // removal, hover, movement (+ object_removed for a unit without a mover), damage tracking, [before_container], the
    // container bookkeeping (unit_gone), a late store removal. The per-cause table is pinned by alamo_sim_unit_removal_tests
    // (#819); a difference between causes is kept as it was (the drift questions are on #819).
    enum class RemovalCause : uint8_t {
        Death,              // process_death (Die, and Remove_From_World's silent form)
        Retreat,            // complete_retreat
        SilentKill,         // bt_kill_silently (Despawn, pad upgrade kill list, bomber despawn, hangar orphans)
        PadSale,            // tactical_sell
        GarrisonKill,       // s4_apply Killed, an occupant without a combat entry
        HyperspaceDeath,    // the L1 jump-out Killed event, parent link kept
        HyperspaceRetreat,  // the L1 jump-out Killed event, parent link cleared
        PadReplace,         // pads_tick: the under-construction object replaced by the finished one (the site destroys it later)
    };
    enum class RemovalDestroy : uint8_t { None, Early, Last, LastIfAlive };
    struct RemovalPolicy {
        bool retreat = false;  // the unit is marked retreated (else dead, one fewer alive in its participant)
        bool hangar = false, abilities = false, hover = false, movement = false, object_removed = false, damage_tracking = false;
        RemovalDestroy destroy = RemovalDestroy::None;
    };
    RemovalPolicy removal_policy(RemovalCause cause) const;
    void remove_unit(TacticalMode& mode, Unit& u, RemovalCause cause, const std::function<void()>& before_destroy,
                     const std::function<void()>& before_container);
    void remove_unit(TacticalMode& mode, Unit& u, RemovalCause cause) { remove_unit(mode, u, cause, nullptr, nullptr); }
    // S10-int steps
    void apply_speed_factors();
    std::vector<float> retreat_pursue_factors() const;  // per player (MOVEMENT §3.4 item 6)
    // s78n t18 review: the movement system's pair gates / "hidden" from the garrison state (tactical_battle.cpp): every
    // tick, after garrison events, at the tick end and after a load.
    void feed_pair_gates();
    // s78n t20 (MOVEMENT §5.4.3 - §5.4.5, MovementSystem::set_collision_info): every land mover's current target (a squad
    // member's target counts for its container; a target inside a squad is named by its container), attack range,
    // "short-range" and hero-clash state, before each movement tick (the tick is its only reader).
    void feed_collision_info(const objects::ObjectStore& store);
    void drop_locked(std::vector<objects::ObjectId>& ids) const;  // OI follow-up t03: group moves skip locked units
    // OI follow-up t03: per bridge owner, registration order (not saved: the bridges' own state)
    std::vector<std::pair<const void*, std::function<bool(objects::ObjectId)>>> script_locks_;
    // per bridge owner; script_ctl_ = the per-unit result of the current tick (index = units_), filled serially
    // by refresh_script_control() before the parallel readers (combat_sync, the speed service). Not saved.
    std::vector<std::pair<const void*, std::function<ScriptUnitControl(objects::ObjectId)>>> script_ctls_;
    std::vector<ScriptUnitControl> script_ctl_;
    void refresh_script_control();
    void feed_attack_targets(const objects::ObjectStore& store);
    // S7 fighters (legacy docs/re/FIGHTER_FLYING.md; tactical_battle.cpp "fighter host"): squadrons / params into the MovementSystem,
    // the combat target as the formation attack target, the locomotor's Provoke / Retarget orders back into combat.
    void fighter_sync();
    void feed_fighter_target(const Unit& u, const objects::ObjectStore& store);
    void forward_fighter_events();
    objects::ObjectId fighter_combat_unit(objects::ObjectId id) const;  // a squadron container -> its leader
    // S7 t22 (FIGHTER_FLYING §4.9): the formation records (FighterFormationRecord, sorted by key, saved in battle.state).
    // fighter_order: a move / attack order of `ids` (fighters only; members map to their squadron) replaces their
    // formation (flags 0x01 attack-move / 0x02 guard, slot goal, object block); fighter_order_clear: Stop.
public:  // #817 BattleAi host interface
    void fighter_order(std::span<const objects::ObjectId> ids, uint8_t flags, Vec3 goal, objects::ObjectId goal_object = kNoObjectId);
private:
    void fighter_order_clear(std::span<const objects::ObjectId> ids);
    objects::ObjectId fighter_key(const Unit& u) const;  // the squadron container's id (TEAM container), else the unit's
    FighterFormationRecord* fighter_formation_mut(objects::ObjectId key);
    // The push (§4.9 step 2): the squadron's unlocked auto target -> a new auto attack block when it is not the formation
    // goal already and the chase test (fighter_chase_test) passes. Returns the newest live, hostile pushed block.
    objects::ObjectId fighter_push(const Unit& leader, objects::ObjectId key, const objects::ObjectStore& store);
    objects::ObjectId fighter_goal_key(objects::ObjectId id) const;  // a squadron member -> its container, else id
    bool fighter_goal_live(objects::ObjectId key, const objects::ObjectStore& store) const;
    const tactical::movement::FighterSquad* fighter_squad_c(objects::ObjectId id) const;  // read-only squadron lookup (parallel scans)
    // ---- one chase-input builder (FIGHTER_FLYING §4.10 A, 0x4160a0) for land formations and fighters ----
    // ChaseOrder: the formation facts the test reads, gathered by the land adapter (land_chase) or the fighter adapter
    // (fighter_chase_order); chase_inputs turns them into FighterChaseInputs (ranges from the per-type cache); the caller adds
    // the candidate facts, and chase_answer runs the test and gives Rr. Land / space differences are the adapters' values:
    // `moving` (land: the mover has a goal; space: has a goal and has not arrived, the documented port difference), the
    // order goal (space only, `order_goal_live`), unit and goal positions (land: the mover's 2D view; space: the leader's
    // store position and the order block's goal).
    struct ChaseOrder {
        uint8_t first_flags = 0;    // the first block's flags (Rr, the attack-move branch)
        uint8_t flags = 0;          // the order block's flags (guard)
        bool moving = false;
        bool live_push = false;     // a live pushed auto block is the last block
        bool goal_object = false;   // the order block names an object
        bool order_goal_live = false;  // space: the combat order goal is live
        objects::ObjectId guarded_mover = kNoObjectId;  // the guard block's object as a movement unit (its moving test)
        Vec3 unit, goal;            // u's position; the slot goal (following a live goal object)
        uint32_t range_type = 0xFFFFFFFFu;  // the chase ranges' type
        float attack_range = 0.0f;
    };
    FighterChaseInputs chase_inputs(const ChaseOrder& o) const;
    static uint8_t chase_answer(const FighterChaseInputs& ci, float& rr);
    // Guard_Chase_Range, Idle_Chase_Range, Attack_Move_Response_Range, Autonomous_Move_Extension_Vs_Attacker of type `ty`:
    // the cache when filled, else read from the type data (same values; the parallel scans never write). fill: serial.
    std::array<float, 4> chase_ranges(uint32_t ty) const;
    void chase_ranges_fill(uint32_t ty);
    // The fighter adapter (fighter_scan_range and fighter_push): record `r` of squadron leader `leader` (members: the
    // squadron, else the leader). Also gives the facts the candidate test reads.
    struct FighterChaseFacts {
        ChaseOrder order;
        const Unit* guarded = nullptr;
        std::span<const objects::ObjectId> members;
        objects::ObjectId order_goal = kNoObjectId, goal_key = kNoObjectId, last_push = kNoObjectId;
    };
    FighterChaseFacts fighter_chase_order(const FighterFormationRecord& r, const Unit& leader, std::span<const objects::ObjectId> members,
                                          const objects::ObjectStore& store, float attack_range) const;
    // The candidate facts for target `cand` (its goal key `tk`, position `at`): candidate_is_goal and candidate_attacker.
    void fighter_chase_candidate(const FighterChaseFacts& f, objects::ObjectId cand, objects::ObjectId tk, Vec3 at,
                                 FighterChaseInputs& ci) const;
    uint32_t fighter_chase_type(const Unit& leader, bool squad) const;  // the squadron type, else the fighter's
    // S8 t17 (FIGHTER_FLYING §4.10 A): 0x4160a0(F, u, c, &Rr) for combat's scan (EngagementQueries::scan_range);
    // read-only (combat's parallel gather phase). c = kNoObjectId: the scan cube test.
    uint8_t fighter_scan_range(const objects::ObjectStore& store, objects::ObjectId member, objects::ObjectId candidate, float range,
                               float& rr) const;
    // enter_idle (§4.7 step 4): fighters that entered Idle during the movement tick drop their (team) combat target.
    void fighter_enter_idle();
    void fighter_formation_hooks();  // MovementSystem::set_fighter_formation_hooks (space setup)
    std::vector<FighterFormationRecord> fformations_;
    // ---- land formation records (LandFormationRecord; tactical_battle_land_engage.cpp) ----
    // land_order: a land order of `ids` (members map to their mover) replaces their record; land_order_clear: Stop.
    void land_order(std::span<const objects::ObjectId> ids, uint8_t flags, Vec3 goal, objects::ObjectId goal_object = kNoObjectId);
    void land_order_clear(std::span<const objects::ObjectId> ids);
public:  // #817 BattleAi host interface
    const LandFormationRecord* land_formation(objects::ObjectId mover) const;
private:
    // 0x4160a0(F, u, c, &Rr) on land (BKR1 Q8 [H]; FIGHTER_FLYING §4.10 A without the Space_Layer gate) for mover record `r`
    // and its TARGETING unit `unit`; c = kNoObjectId: the scan cube test. Read-only (combat's parallel gather calls it).
    uint8_t land_chase(const objects::ObjectStore& store, const LandFormationRecord& r, objects::ObjectId unit, objects::ObjectId cand,
                       float range, float& rr) const;
    // combat's scan-range query on land (Get_Scan_Range 0x566f50 steps 3 / 4, candidate acceptance): `unit`'s mover record
    uint8_t land_scan_range(const objects::ObjectStore& store, objects::ObjectId unit, objects::ObjectId cand, float range, float& rr) const;
    // Service_Land 0x634810's Auto_Engage (LocomotorCommon 0x42d0f0) per record, the auto block's checks (0x4192b0 step 4 /
    // 0x410a60 with n = 2) and pops, and the land kUnitScanQuery flags. Serial, ascending mover, before the attack blocks.
    void land_engage_service(TacticalMode& mode, SimRng& rng);
public:  // #817 BattleAi host interface
    bool land_auto_pushed(objects::ObjectId unit) const;  // the unit's mover record holds an auto block
private:
    std::vector<objects::ObjectId> land_mover_units(objects::ObjectId mover) const;  // a squad's members, else the mover
    objects::ObjectId land_mover_target_unit(objects::ObjectId mover);  // its TARGETING unit (the container, else the lead)
    // Push 0x41fd30 of an auto / step-10 attack block on object t (unit tu: the record's TARGETING unit)
    void land_push(TacticalMode& mode, LandFormationRecord& r, objects::ObjectId tu, const Unit& t, SimRng& rng);
    void land_pop(TacticalMode& mode, LandFormationRecord& r, SimRng& rng);  // 0x4105a0 of the auto block: the order resumes
    bool land_pop_enter_wait(LandFormationRecord& r);  // #510: state 5 (0x422e50): true = r waits (state 6), else re-plan now
    bool land_members_still(const LandFormationRecord& r) const;  // #510: no member's locomotor moves (vf +0x1a8 / +0x1c0)
    void land_replan(TacticalMode& mode, LandFormationRecord& r, SimRng& rng);  // the members move / attack to the top block
    LandFormationRecord* land_formation_mut(objects::ObjectId mover);
    // #489: the shift-queued land move into the movers' block stacks (0x420f70); returns the ids left to the host queue
    std::vector<objects::ObjectId> land_waypoint_append(TacticalMode& mode, std::span<const objects::ObjectId> ids, float x, float y,
                                                        float facing, uint8_t flags);
    void land_waypoint_service(TacticalMode& mode, SimRng& rng);  // #489: the arrival pops (0x423760) of the land stacks
    void land_waypoints_drop_locked();  // #489: a movement-locked mover loses its queued waypoints (as its host queue)
    void land_run_top(TacticalMode& mode, std::span<const objects::ObjectId> movers, SimRng& rng);  // plan the new top
    void land_pop_effects(const tactical::movement::FighterBlock& t, objects::ObjectId mover);  // #491: Pop's member loop
    // #490: the guard follow's 30-frame check drops a guard top with waypoints below it once the guarded object stops
public:  // #817 BattleAi host interface
    std::vector<objects::ObjectId> land_guard_pop(TacticalMode& mode, std::span<const objects::ObjectId> movers, objects::ObjectId target,
                                                  SimRng& rng);  // -> the movers whose guard was dropped
private:
    static constexpr float kLandPatrolRadius = 20.0f;  // 0x420f70: the land patrol-loop radius (space 80)
    uint32_t land_type_of(objects::ObjectId mover) const;
    // cmb1 review: a block's object as a live unit - the unit, or for a land TEAM container its first live member ([port],
    // as attack_lead); nullptr when gone. goal_member: `id` is the object or one of its container's members.
    const Unit* land_goal_unit(const objects::ObjectStore& st, objects::ObjectId id) const;
    bool land_goal_member(objects::ObjectId goal, objects::ObjectId id) const;  // the chase ranges' type: the unit's, a squad container's company
    std::vector<LandFormationRecord> lformations_;
    std::vector<std::array<float, 4>> fchase_cache_;  // per type: Guard / Idle_Chase_Range, Attack_Move_Response_Range,
                                                      // Autonomous_Move_Extension_Vs_Attacker (derived)
    std::vector<uint8_t> fchase_have_;
    void drive_animation(objects::ObjectStore& store, SimRng& rng, uint64_t global_frame);
    // s78l t03 (TACTICAL_COMBAT slot 47 "s78l t03", TACTICAL_GAPS 6.2): IMPOSING_PRESENCE (0x624ab0, interval 30 on the
    // store's behaviour schedule) - idle records for the IDLE units around each presence object. `gated` = per units_
    // index, the IDLE moving gate of this frame (drive_animation).
    void imposing_presence(objects::ObjectStore& store, const std::vector<uint8_t>& gated);
    // Presence_Induced_Animations (anim type + type list per entry, list order) and Presence_Range of a type; cached per
    // type (a pure function of the type data, not saved).
    struct PresenceTypeInfo {
        bool parsed = false;
        float range = 0.0f;
        std::vector<std::pair<int32_t, std::vector<uint32_t>>> anims;
    };
    const PresenceTypeInfo& presence_info(uint32_t type);
    // the default idle type's presence step for `unit` over its idle records (anim::IdleRecord, ascending
    // presence id): the anim type or -1 (none).
    int32_t presence_pick(const objects::ObjectStore& st, int32_t unit, const anim::IdleRecord* records, size_t count);
    // drains MovementSystem::take_turn_clip_events after the movement tick and plays them (synced draws).
    void play_turn_clip_events(SimRng& rng, uint64_t global_frame);
    std::vector<PresenceTypeInfo> presence_cache_;
    std::vector<uint8_t> idle_gate_;  // drive_animation scratch (per units_ index)
    tactical::QueryContext presence_query_;  // #365: imposing_presence scratch (one per query site)
    tactical::QueryContext explosion_query_;  // #362: explosion_flinch scratch
    void consume_events(TacticalMode& mode, SimRng& rng);
    // consume_events step d for one combat death (also script_damage's out-of-tick kills): a dead or unknown unit is skipped.
    // s78n t12 review: `silent` = a world removal without Die (CombatSystem::remove_from_world: the vehicle a thief's clone
    // replaces) - the object leaves as for a death, without the Death_Explosions particle and the death clip.
    void process_death(TacticalMode& mode, const tactical::combat::DeathEvent& d, SimRng& rng, bool silent = false);
    // #820: process_death's death count, clone / corpse, Death_Explosions, animation and presentation record (remove_unit's
    // before_container step of a death)
    void death_effects(TacticalMode& mode, Unit& unit, const tactical::combat::DeathEvent& d, SimRng& rng, bool silent, Vec3 at, Vec3 face,
                       int32_t owner, const DeathMotion& motion);
    // consume_events step c for one hardpoint destruction: Death_Explosion_Particles, then Death_Breakoff_Prop.
    void consume_hardpoint_event(TacticalMode& mode, const tactical::combat::HardpointEvent& e);
    // #360 / #382 / #402: the combat events no consumer has read yet - a kill made outside the tick's consumers (a garrison
    // host's Killed occupants, a script kill, a command-phase ability kill, which late_deaths takes up) - consumed in
    // consume_events' order: hardpoints (Die step 5), deaths, survivors (Die step 7), each list from consumed_ on. A list
    // that consume_events has still to read (kUnread, from the combat tick on) is left to it, so no event is consumed twice.
    void consume_kill_events(TacticalMode& mode, SimRng& rng);
    // #755: the host of contents died (process_death): its records turn Pending at its transform; release_contents
    // deploys the Pending records (consume_events, after its deaths, when no caller holds a Unit reference).
    void contents_host_died(objects::ObjectId host_galactic, Vec3 at, Vec3 face);
    void release_contents(TacticalMode& mode, SimRng& rng);
    bool contents_swept(const ContainedUnit& c) const;  // #757: the record's side finished its space retreat
    // #402: true when a combat list has events past consumed_ (and is not left to consume_events).
    bool has_unconsumed_kill_events() const;
    // #402: how far each combat list has been consumed (list sizes; u32 like the combat save's counts). kUnread from the
    // combat tick (abilities_combat), which clears the lists, until consume_events has read that list; then its size, and
    // moved on by consume_kill_events. Saved: a save between ticks can fall after a command-phase kill that late_deaths
    // has still to consume (never kUnread then: consume_events always follows the combat tick).
    static constexpr uint32_t kUnread = 0xFFFFFFFFu;
    struct CombatEventMarks {
        uint32_t hardpoints = 0, deaths = 0, survivors = 0;
    } consumed_;
    objects::ObjectHandle spawn_particle(TacticalMode& mode, int32_t type, Vec3 pos, int32_t owner);  // invalid: none
    // #733 (Apply_Direct_Damage 0x4c73d0, hit_particle_pose.hpp): a projectile hit's particle `ph` on `victim` at `at`.
    // `normal` (shield-absorbed hits): the particle is turned to it. Particle_Attach_To_Collision: it follows the victim.
    void place_hit_particle(objects::ObjectStore& store, objects::ObjectHandle ph, objects::ObjectHandle victim, Vec3 at, const Vec3* normal);
    void follow_hit_particles(objects::ObjectStore& store);  // the attached ones to their victims' frames (expire_objects)
    bool hit_particle_pitch(objects::ObjectId id, float& pitch_rad) const;  // a turned hit particle's (unit_attitude)
    void explosion_flinch(TacticalMode& mode, objects::ObjectHandle h);  // #362: an EXPLOSION object's area flinch
    objects::ObjectHandle spawn_prop(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner);
    // Die step 8's clone object (flags 0xc0), and the infantry corpse-path test (S9 §1.6).
    objects::ObjectHandle spawn_death_clone(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner);
    // a death's Death_Explosions object (the clone's owner; Is_Decoration -> objects::kFlagMapDecoration).
    // #358: one entry of `list` (synced pick, none for one entry) at `pos` lifted by the Ranged_Target_Z_Adjust of
    // `object_type` (the dying object's type: phase 0; the clone's: phase 2).
    void spawn_death_explosion(TacticalMode& mode, std::span<const int32_t> list, uint32_t object_type, Vec3 pos, int32_t clone_owner,
                               SimRng& rng);
    // #221: a death clone's deletion (0x58cf90 phase 2): one entry of its type's Death_Explosions_End, if any.
    void spawn_death_explosion_end(TacticalMode& mode, objects::ObjectHandle clone, SimRng& rng);
    // #358: 0x58cf90 phase 0 of the DeathBehavior holder `holder_type` (the clone's type; the dying type without a clone);
    // #357: phase 1 (Spin_Away_On_Death_Explosion) when `spin`.
    void spawn_death_explosion_start(TacticalMode& mode, uint32_t holder_type, Vec3 pos, int32_t owner, SimRng& rng, bool spin);
    // The type ids a list tag of `type` names, unresolved names dropped (data order).
    std::vector<int32_t> resolved_type_list(uint32_t type, const objects::ListTag& tag) const;
    mutable std::optional<uint64_t> infantry_category_;  // GameObjectCategoryType "Infantry" bit (lazy; ~0 = unknown)
    void expire_objects(TacticalMode& mode, SimRng& rng);
    std::vector<objects::ObjectId> owned_ids(const TacticalMode& mode, uint8_t player, const std::vector<uint32_t>& wire) const;
    // --- [port: Gabriel] queueable unit actions (tactical_battle.cpp "order queue") ---
    struct OrderQueue {
        objects::ObjectId id = objects::kNoObjectId;
        std::vector<QueuedOrder> orders;  // pending, run order
        bool has_current = false;         // the current order came from this queue (else: live state)
        QueuedOrder::Kind current = QueuedOrder::Kind::Move;
    };
    std::vector<OrderQueue> queues_;  // ascending id, never empty orders
    uint32_t queue_group_ = 0;        // command serial
    bool queue_used_ = false;         // some order was queued (CRC section on from then)
    // [port] fleet groups (fleet_groups.hpp): CRC section on once a group was made; never saved in state_io (own chunk).
    FleetGroups fleet_;
    bool fleet_on_ = false;
    FleetUnitInfo fleet_unit_info(const objects::ObjectStore& store, objects::ObjectId id) const;
    void fleet_tick(const TacticalMode& mode);  // prune + speed regulation, after apply_speed_factors
    // #173: units_[first..] just spawned for participant `pi` join its human owner's group of its galactic fleet (#645:
    // or its reserve pick; `last` = the participant's final unload step, which uses the pick up).
    void fleet_join_spawned(const TacticalMode& mode, uint32_t pi, size_t first, bool last);
    bool order_busy(objects::ObjectId id, const OrderQueue* q) const;
    void clear_queues(std::span<const objects::ObjectId> ids);
    std::vector<objects::ObjectId> enqueue(std::span<const objects::ObjectId> ids, const QueuedOrder& o);  // -> run now
    void advance_queues(TacticalMode& mode, SimRng& rng);
    void late_swap_back_signals();  // signal 0x29 for a jetpack swap back after the combat_pre loop
    void combat_sync(const objects::ObjectStore& store);  // SP5 / S10: positions, facings, movement flags into combat
    bool queue_object_live(const TacticalMode& mode, objects::ObjectId id) const;
    void exec_move(TacticalMode& mode, std::span<const objects::ObjectId> ids, float x, float y, SimRng& rng, float facing_deg,
                   bool attack_move, uint8_t flags = 0, bool switch_locomotor = false,
                   objects::ObjectId goal_object = kNoObjectId,  // an object goal (mv::MoveOrder::goal_object)
                   bool cohesion_tight = false);  // [port] fleet cohesion (mv::MoveOrder::cohesion_tight)
    bool cohesion_for(uint8_t player, uint8_t move_flags) const;  // [port] fleet cohesion of a player move
    uint32_t exec_attack(TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target, int32_t hp, SimRng& rng);
    // --- q6: an attack ordered on a TEAM container (A1_READINGS §33.2.1 row 1: a TEAM container passes 0x5680b0 on its
    // own; TACTICAL_COMBAT §2.8 B step 5 / FIGHTER_FLYING §4.10 B: the attacker's target is the container itself). The
    // container is not a combat unit in the port, so the host keeps the container order per attacker and gives combat the
    // member the next shot would take: the live member nearest the attacker (LOB_SOLVER §5.1, 0x404fc0; XY distance, ties
    // by the lower id [port]); a squadron (combat share group) shares its first attacker's pick (0x406370). The member is
    // re-picked after every combat tick (nearest changed, member dead); the order ends when the container is gone (its last
    // member died or left), the attacker's combat order was dropped or replaced, or a newer order (signal 0xb) arrives.
    struct TeamAttack {
        objects::ObjectId attacker = objects::kNoObjectId;   // ascending
        objects::ObjectId container = objects::kNoObjectId;  // the ordered target
        objects::ObjectId member = objects::kNoObjectId;     // combat's ordered target (the current pick)
        bool goal = false;  // the order also set the formation attack goal (AI host: Attack_Target block, §2.8)
    };
    std::vector<TeamAttack> team_attacks_;
    struct TeamPick {  // one pass's squadron pick (0x406370: the squadron shares its first attacker's pick)
        objects::ObjectId group = objects::kNoObjectId, container = objects::kNoObjectId, member = objects::kNoObjectId;
    };
    // A live TEAM container (not removed, at least one member alive), nullptr otherwise (also for a unit id).
    const Container* team_target(objects::ObjectId id) const;
    // The member of `c` an attacker at `from` aims at (see above; `group` = the attacker's combat share group, `picks` the
    // squadron picks already made in this pass); kNoObjectId when no member is alive.
    objects::ObjectId team_pick(const TacticalMode& mode, const Container& c, Vec3 from, objects::ObjectId group,
                                std::vector<TeamPick>& picks) const;
    void team_attack_set(objects::ObjectId attacker, objects::ObjectId container, objects::ObjectId member, bool goal);
public:  // #817 BattleAi host interface
    void team_attack_drop(std::span<const objects::ObjectId> ids);
private:
    void team_attack_service(TacticalMode& mode, SimRng& rng);  // after the combat tick's events
    // ---- s78n t20 stage A: land attack blocks (FIGHTER_FLYING §4.11 A / E [H], MOVEMENT §4.3.2 items 6 / 8) ----
    // One record per mover (a steering squad's container, else the unit) that was given an attack on an object: the
    // Attack order (human and AI) and the AI's Attack_Move on an attackable object (a non-hostile one too, with
    // kAttackBlockNoLock). Every 30 frames (serial, ascending
    // mover, before the collision feed and the movement tick), per attack formation (s78n t26 review round 2: the
    // blocks on one target whose movers share UnitView::atk_form; lead: bkt1 t03, the unlocked member nearest the
    // movers' centroid), with c = every member's
    // attack_can_hit (a mover's tested unit: the first unit of the mover whose combat order or attack goal still names
    // the target), D = |the lead's recorded goal - target position| and R = half the lead unit's attack range:
    //   - arrived (no member has a goal, none on a collision-owned top record) and not c -> plan again (0x410a60);
    //   - moving, c, not stopping (the lead in Walk End Move, or flag 0x01 and the lead without a path) and D <= R ->
    //     the land stop of every member (0x4192b0 / 0x40e7a0);
    //   - moving and (stopping and not c, or D > R) -> plan again.
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 C / E [H]): c is false when the target is hidden for the lead's owner
    // or stealthed without Target_Stealth_Units; a hidden target is never re-pathed to while moving (0x4165f0 false);
    // after arrival (on every formation step) an unseen target gives P = the block's last-observed point (ox..oz:
    // hidden: frozen; stealthed: the lead's own position) and d = |centroid - P|: d >= 40 plans again toward P (untrimmed),
    // d < 40 drops the block (a position block at the centroid with the plan to it, every unit's attack order and attack
    // goal cleared). Plans and re-paths read the last-observed point.
    // A plan (land_attack_order, replan) is the movement's attack block (MOVEMENT §4.3.2 items 6 - 8): no path when
    // every member can fire, else the path to the staged target point, cut back to where every member can fire.
    // the re-plan takes every block on the same target whose mover is in the same attack formation
    // (UnitView::atk_form), their timers reset together. Dropped by team_attack_drop (every new order and Stop), the
    // target's death or when the lead's order no longer names it (not for a kAttackBlockNoLock block). Saved (battle state 12), hashed while any exists.
    struct AttackBlock {
        objects::ObjectId mover = objects::kNoObjectId;   // ascending
        objects::ObjectId target = objects::kNoObjectId;  // the target unit, or a TEAM container (TeamAttack)
        uint8_t flags = 0;                                // block flags: mv::kMoveFlagAttackMove for an Attack_Move
        uint32_t next = 0;                                // next check frame (order frame + 30, then every 30)
        float gx = 0.0f, gy = 0.0f;                       // recorded goal: the target's position at the last plan
        // cmb1 t06 (BKR2 Q6 [H], 0x584750): the block's last-observed target point (+0x18), rewritten at every formation
        // step from 0x583150(block, lead): the target's position while seen, frozen while hidden for the lead's owner, the
        // lead's position while stealthed against its type. Every plan, re-path and C 3 test reads it. Saved (state 18).
        float ox = 0.0f, oy = 0.0f, oz = 0.0f;
        // cmb2 t03 (BKR2 Q7 item 6 [H]): after a failed plan (0x41c1a0: F +0x1dc := now, the block kept, state 0) the frame
        // at which the plan is tried again (the first step with 2 x FPS < now - F +0x1dc: failure frame + 61); 0 = none.
        // Until then the block's checks wait. Saved (state 19).
        uint32_t retry = 0;
        // cmb2 t04 (BKT1_ATTACK_RE §1.1 / §1.3 [H]): the hard point the block names (B +0x30; -1 none): Lua
        // Attack_Target(obj, hpType) and the auto attack Push of an object with hard points (0x394610). Its position is the
        // block's goal point C (0x396ce0) and the engagement range adds 0x397780(T) instead of min(hx, hy). Saved (state 19).
        int32_t hp = -1;
    };
    std::vector<AttackBlock> attack_blocks_;
    std::array<uint8_t, 8> fleet_cohesion_{};  // [port] fleet cohesion per player (1 = tight; state version 13)
    // AttackBlock::flags host-only bit (0x40) - a unit Attack_Move on a non-hostile attackable object (kind 3 with
    // flag 0x01, no Order_Attack, no lock: BKT1_ATTACK_RE §3 [H]); masked off the movement order's flags.
    static constexpr uint8_t kAttackBlockNoLock = 0x40;  // (0x40: no movement flag uses it in the port)
public:  // #817 BattleAi host interface
    objects::ObjectId attack_mover(objects::ObjectId unit) const;  // the squad container `unit` steers to, else `unit`
private:
    // Stage A's c (0x40edd0): CombatSystem::can_hit of `unit`, for a steering squad member from its container's position
    // (s78n t20 review: TeamTargeting's origin, TACTICAL_COMBAT §5.4.4 item 2.1; the combat system's team positions are
    // only set for the combat tick, so between ticks can_hit alone tests from the head member's own position).
public:  // #817 BattleAi host interface
    tactical::combat::CanHit attack_can_hit(objects::ObjectId unit, objects::ObjectId target) const;
private:
    // The stand-in loops' arrived re-check (land): `u`'s mover has no goal and no top record, and u cannot hit `enemy`.
    bool standin_recheck(const Unit& u, objects::ObjectId enemy) const;
    // cmb2 t06 (BKT1_ATTACK_RE §3.2 [H]): attack_can_hit, or for a target that is not a combat unit (a story marker) the
    // geometric slots 43 - 46 against `point` (CombatSystem::can_hit_point, extent 0 [M: marker types not checked])
    tactical::combat::CanHit attack_can_hit_at(objects::ObjectId unit, objects::ObjectId target, Vec3 point) const;
    void attack_block_set(objects::ObjectId unit, objects::ObjectId target, uint8_t flags, Vec3 goal,
                          int32_t hp = -1);  // land only; hp: cmb2 t04, the block's hard point
    void attack_block_drop(std::span<const objects::ObjectId> ids);
    void attack_block_service(TacticalMode& mode, SimRng& rng);
public:  // #817 BattleAi host interface
    enum class AttackPlan : uint8_t { None, Stopped, Moved, Failed };  // Failed: cmb2 t03, the plan failed (retry stamped)
private:
    // s78n t25.3 (MOVEMENT §4.3.2, FIGHTER_FLYING §4.11 A / E): every land attack order on an object - the human and AI
    // Attack (one call per resolved target), the AI's Attack_Move on an enemy object (flags 0x01), the stand-in loops'
    // auto-attack pushes (0x41fd30, one unit), the TEAM re-pick and the stage A re-plans (replan) - is one movement order
    // with the attack block (mv::MoveOrder::attack): locked / immovable units dropped; G = the staging 0x40e260
    // (attack_stage_goal); the target's footprint half extents (0x396850: its movement collision_half, else the type's
    // hard extents); per mover (a squad container is answered by its first live member, attack_lead) the engagement
    // range 0x4f6e40 = Get_Max_Attack_Range + min(hx, hy) (a pending targeted ability with an Activation_Max_Range
    // > 0 gives min(range, that range) instead), in range =
    // attack_can_hit in {Yes, LineBlocked} (slots 44 / 45) and the melee test; the fire trim gated by fog (the target
    // point not fogged for the first unit's owner) and stealth (a stealthed target and a first unit without
    // Target_Stealth_Units). Returns Moved when some mover got a goal, Stopped when the plan's "every member can fire"
    // stop took them, None otherwise. Land only.
    // `guard` = a guard block on the object (Lua Guard_Target, flags 0x02, MOVEMENT §4.3.2 items 1 / 2 / 7):
    // not staged (G = C), each engagement range capped at Land_Guard_Range, the guard L rule and guard trim in the movement.
    // s78n t26 review round 3: c's fog / stealth terms (attack_target_unseen for the first unit) gate the item-6 stop
    // (mv::LandAttack::unseen); `repath` = a re-path of a moving formation (FIGHTER_FLYING §4.11 G 5: in-range members
    // that stand keep their own path, mv::LandAttack::repath).
public:  // #817 BattleAi host interface
    AttackPlan land_attack_order(TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target, Vec3 tp,
                                 uint8_t flags, bool replan, SimRng& rng, bool guard = false, bool repath = false);
private:
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 C / E [H]): `target` hidden for `unit`'s owner (FOW_Object_Hidden
    // 0x35f470, force 1), or stealthed (0x39b140) while `unit`'s type lacks Target_Stealth_Units.
public:  // #817 BattleAi host interface
    void attack_target_unseen(const objects::ObjectStore& st, const Unit& unit, objects::ObjectId target, bool& hidden,
                              bool& stealthed);
private:
    // s78n t25.3 / bkt1 t01 (0x40e260, BKT1_ATTACK_RE §1.1 / §1.2.1 [H]): G = T's position, unless the unit M with the
    // largest min range (Targeting_Min_Attack_Distance, or a pending ability's Activation_Min_Range) is inside it: then
    // the free-position search 0x440f90 around M (rings from min - |M - T|, counter-clockwise from T -> M, inside the map
    // box and zone-connected for M's movement class) for the first point at least min + 0.2 x (base range - min) from T;
    // a lone crusher on a squashable target keeps T; no point found keeps T.
    Vec3 attack_stage_goal(const TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target, Vec3 tp,
                           size_t movers);  // movers: the formation's mover count (the crush case needs one)
    // the pending targeted ability's activation ranges of `unit` or its squad container, and its target
    bool pending_ability_ranges(objects::ObjectId unit, float& min_range, float& max_range, objects::ObjectId& on) const;
    // the unit that answers for mover `mover` (0x40edd0 tests a team container through its first member): a
    // land squad container's first live member in team slot order, else the mover; kNoObjectId when none.
public:  // #817 BattleAi host interface
    objects::ObjectId attack_lead(objects::ObjectId mover);
private:
    // exec_attack's approach (space): a movable, unlocked unit farther than 80 % of max(range, 100) from `tp` moves to
    // 70 %. With a `goal` (the order's object block), a fighter's move names it, and in range the fighter still gets a new
    // formation. On land with a `target` it is land_attack_order for the one unit (`replan` for the TEAM re-pick).
    void attack_approach(TacticalMode& mode, const Unit& u, Vec3 tp, SimRng& rng, objects::ObjectId goal = objects::kNoObjectId,
                         objects::ObjectId target = objects::kNoObjectId, bool replan = false);
    commands::RejectReason handle_ability(TacticalMode& mode, uint8_t player, const commands::EventData& ev, SimRng& rng);
    void hash_queues(StateHasher& h) const;
    // --- end queueable unit actions ---
    const BattleTables::UnitVisuals* visuals_of_type(uint32_t type) const;

    const BattleCatalog* catalog_;
    const galactic::GalacticSim* galaxy_;
    const galactic::ConflictRules* rules_;
    galactic::BattleRequest req_;
    BattleConfig cfg_;
    bool space_ = true;
    terrain::MapData map_;
    std::optional<tactical::Aabb> land_box_;  // #156: land_terrain_box(map_.terrain), set with map_ in setup()
    uint32_t desc_of(uint32_t type) const;
public:  // #817 BattleAi host interface
    std::vector<uint32_t> spawn_types(const Participant& p) const;
private:

    std::unique_ptr<BattleTables> tables_;
    std::vector<uint32_t> types_used_;  // every type spawned in this battle, first-use order
    std::vector<uint32_t> descs_;       // CombatData::units index per types_used_ entry
    // constructor / setup's table build (kept for script_add_types). Never null after the constructor.
    std::unique_ptr<BattleCatalog::BattleBuild> tables_build_;
    void tables_extend();  // tables_ / descs_ := the build of types_used_ (only the appended types are built)
    // the battle's one EngagementQueries (tactical_battle_engagement.cpp): hostility, attack ranges, the movement's
    // fire test, the turret aim point, the movement lock, combat's scan-range query and the land shield-sides test, handed
    // to movement (MovementSystem::set_engagement) and combat (CombatSystem::set_engagement) at setup. `mode` = the battle's
    // mode (the scan-range query reads its store). Declared before movement_ / combat_, so it outlives both.
    struct Engagement final : tactical::EngagementQueries {
        explicit Engagement(TacticalBattle& b) : b_(b) {}
        Engagement(const Engagement&) = delete;
        Engagement& operator=(const Engagement&) = delete;
        bool hostile(int32_t a, int32_t b) const override;
        float attack_range(int32_t id) const override;
        float min_attack_distance(int32_t id) const override;
        bool has_fire_test() const override;
        bool can_fire_from(int32_t mover, float px, float py, int32_t target, bool los_only, float gx, float gy, float gz) const override;
        bool turret_aim(int32_t id, tactical::Vec3& at) const override;
        bool movement_locked(int32_t key) const override;
        bool has_scan_range() const override { return true; }
        uint8_t scan_range(int32_t unit, int32_t candidate, float range, float& rr) const override;
        bool has_shield_sides() const override;
        bool opposite_shield_sides(tactical::Vec3 from, tactical::Vec3 to, bool shield_damage) const override;
        const TacticalMode* mode = nullptr;

    private:
        TacticalBattle& b_;
    };
    Engagement engagement_{*this};
    std::unique_ptr<tactical::movement::MovementSystem> movement_;
    std::vector<tactical::movement::ClearanceInfo> clr_types_;  // §6.3.1: per type (derived from type / model data)
    std::vector<uint8_t> clr_known_;                            // clr_types_[t] computed
    std::vector<tactical::movement::AvoidObstacle> avoid_members_;  // SPACE_AVOIDANCE: this tick's members (derived)
    tactical::movement::AvoidGrid avoid_grid_;  // their grid (derived with them)
    std::vector<int8_t> avoid_type_;  // per type: -1 unknown, 0 not a member, 1 member, 2 member with SHIELDED
    std::unique_ptr<tactical::combat::CombatSystem> combat_;
    std::unique_ptr<tactical::abilities::AbilitySystem> abilities_;
    std::unique_ptr<BattleHooks> hooks_;  // installed over the ability system's hooks; destroyed first
    SimAnimation* anim_ = nullptr;
    int32_t dummy_type_ = -1;           // Dummy_Barrage_Target
    std::vector<Participant> parts_;
    std::vector<ContainedUnit> contained_;  // #754: from the request; saved and hashed (#758)
    std::vector<Unit> units_;  // ascending object id
    bool despawning_ = false;  // ref2 t04 review: inside script_despawn (a TEAM container leaving with it is no loss)
    // #819: the unit-removal trace, for tests only (TacticalBattleTestAccess::set_removal_trace). Each of the seven sites a
    // unit leaves the battle through (death, retreat, silent kill, pad sale, garrison kill, hyperspace out, pad replace)
    // notes the systems it tells, in call order. Null in every engine run: nothing reads it, so it changes nothing hashed,
    // saved or shown.
    enum class RemovalStep : uint8_t { Hangar, Abilities, Hover, Movement, ObjectRemoved, DamageTracking, Presented, Destroy, Container };
    struct RemovalNote {
        objects::ObjectId id;
        RemovalStep step;
    };
    std::vector<RemovalNote>* removal_trace_ = nullptr;
    void rm_note(objects::ObjectId id, RemovalStep s) {
        if (removal_trace_) removal_trace_->push_back({id, s});
    }
    std::vector<Container> containers_;
    // bt_team_positions' scratch (derived, never saved or hashed)
    struct TeamBox {
        Vec3 lo{0.0f, 0.0f, 0.0f}, hi{0.0f, 0.0f, 0.0f};
        bool any = false;
    };
    std::vector<objects::ObjectId> team_pos_ids_;
    // containers_ index of the first container with each id in [0, kContainerIds); -1 none. Derived: noted at each
    // push_back (containers_ only grows) and rebuilt in finalize_load. A lookup checks the entry's id and scans on a miss.
    static constexpr objects::ObjectId kContainerIds = 1 << 22;  // limit: guard direct-table ids (larger ids are scanned)
    std::vector<int32_t> container_by_id_;
    size_t containers_noted_ = 0;  // containers_.size() the table covers (else lookups scan)
    void note_container(size_t i);
    void index_containers();
    const Container* container_of(objects::ObjectId id) const;  // the first container with `id`, or null
    std::vector<TeamBox> team_pos_boxes_;
    std::vector<TimedObject> particles_;  // spawn order; frame = death frame
    // #733: the hit particles turned to a hit normal or attached to their victim (hit_particle_pose.hpp), in spawn order
    // (ascending id). host: the victim followed (Particle_Attach_To_Collision), kNoObjectId when free or once the victim
    // left; offset / facing / normal_local: the particle's position, facing and normal in the host's frame (f, l, u);
    // normal: the world normal it is turned to, zero when not turned. A record goes with its particle.
    struct HitParticle {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        objects::ObjectId host = objects::kNoObjectId;
        Vec3 offset{}, facing{}, normal_local{}, normal{};
    };
    std::vector<HitParticle> hit_particles_;
    std::vector<TimedObject> dummies_;    // spawn order; frame = spawn frame
    // death clone objects (kFlagDeathClone) in spawn order; frame = battle frame of the removal from the
    // death plan (kForeverFrame: kept until the battle ends). The battle owns their removal (headless and with anim).
    std::vector<TimedObject> death_clones_;
    static constexpr uint32_t kForeverFrame = 0xFFFFFFFFu;
    SimAnimation* clone_models_ = nullptr;
    BackgroundStart background_;  // #109 (set_background)
#ifdef ALAMO_SIM_HAVE_ANIM
    mutable std::unique_ptr<SimAnimation> own_clone_models_;  // made on first use when neither anim_ nor clone_models_ is set
#endif
    // #359: `dying` - the object the clone replaces (the animation service copies its row's slot to the clone).
    void schedule_death_clone(TacticalMode& mode, objects::ObjectHandle clone, objects::ObjectId dying, int32_t clone_type, uint8_t kind,
                              SimRng& rng, const float* persistence_override = nullptr, const DeathMotion& motion = {});
    // #357 (tactical_battle_spin.cpp): spin-away wrecks in spawn order, each also in death_clones_ (kForeverFrame until its
    // service ends it); the movable units' position snapshots; the motion a dying unit's clone inherits.
    std::vector<SpinWreck> spin_wrecks_;
    // #1205 (tactical_battle_turrets.cpp): the TURRET of a unit without a movement unit (land turret structures, space
    // defense satellites). The TURRET behaviour 0x632270 is the object's, not its locomotor's, so it slews these as
    // MovementSystem::tick_turrets slews the movers (turret.hpp). One record per non-movable unit seen, ascending id;
    // `on` false: the type has no turret model (no TURRET, or Turret_Rotate_Speed <= 0: aimed at once).
    struct StructureTurret {
        objects::ObjectId id = objects::kNoObjectId;
        bool on = false;
        tactical::movement::TurretState s;
        float speed = 0.0f, extent = 180.0f, rest_delay = 2.0f;
        float rest[3] = {0.0f, 0.0f, 0.0f};
    };
    std::vector<StructureTurret> structure_turrets_;
    void structure_turret_service(const objects::ObjectStore& store);
    int8_t structure_turret_aim(objects::ObjectId id) const;  // -1: no record / no model / not aiming
    void structure_turret_hash(StateHasher& h) const;
    void snapshot_unit_motion(const objects::ObjectStore& store);
    DeathMotion death_motion(const Unit& u) const;
    const SpinWreck* spin_wreck(objects::ObjectId id) const;
    void spin_wreck_path(SpinWreck& w, Vec3 pos, float seconds, SimRng& rng) const;  // 0x58c7a0
    void service_spin_wrecks(TacticalMode& mode, SimRng& rng);  // 0x58d430, spin branch
    void rebuild_spin_paths();
    static void build_spin_spline(SpinWreck& w);  // Build(20) of w.pts
    void drop_gone_wrecks(const objects::ObjectStore& store);
    void spin_hash(StateHasher& h) const;
    // `due_rng` set: the due ones (expire_objects), each spawning its Death_Explosions_End entry with draws from it; null:
    // every clone left (the battle's end), no spawn.
    void remove_death_clones(TacticalMode& mode, SimRng* due_rng);
    // s78n t20 batch 1 (MOVEMENT §5.4.5 item 2): a land clone of a type with IsDeathCloneObstacle and a UnitCollisionClass
    // is a movement object without a locomotor (the obstacle b of the land collisions); the clones a collision push
    // killed this tick (MovementSystem::push_kills) are removed after the movement tick, in list order.
    void register_clone_obstacle(TacticalMode& mode, objects::ObjectHandle clone, int32_t clone_type);
    void kill_pushed_clones(TacticalMode& mode, SimRng& rng);
    std::vector<AttachedEffect> effects_;
    std::vector<uint8_t> retreat_off_;                // per player, 1 = retreat disabled by the story
    std::vector<uint8_t> reinf_off_;                  // per player, 1 = reinforcements disabled by the story
    float bombard_delay_override_ = 0.0f;             // BOMBARD_DELAY seconds
    std::vector<std::pair<uint32_t, OrderReplacedListener>> order_replaced_listeners_;  // token order
    std::function<void(objects::ObjectId)> formation_leave_;  // #539: set_formation_leave (the battle AI's follow drop)
    uint32_t next_listener_token_ = 1;
    // --- S4 garrisons / capture (owner: S4 agent; tactical_battle_garrison.cpp; no-ops without the garrison lib) ---
    bool pad_build_sfx_ = false;                     // set by tactical_build around its pad_build call
    void s4_owner_changed(TacticalMode& mode, objects::ObjectId id, int32_t old_owner, int32_t owner);  // change_owner()
    // one object's script owner change (change_owner(), else store + trees + fog / garrison hooks), and the
    // team spread of script_change_owner (TACTICAL_COMBAT §3.5 step 4): the container, then the other live members.
    bool owner_change_one(TacticalMode& mode, objects::ObjectHandle h, int32_t owner);
    void team_change_owner(TacticalMode& mode, objects::ObjectId id, int32_t owner);
    void s4_init();  // relations / neutral player of the garrison and capture systems (first registration)
    // setup; `spawned` (optional) receives the placed object (null when the spawn failed)
    bool s4_placement(TacticalMode& mode, objects::TypeIndex t, const objects::SpawnParams& sp, float health,
                      objects::ObjectHandle* spawned = nullptr);
    void s4_register(TacticalMode& mode, const Unit& u);  // deploy: holder / occupant registration
    void s4_positions(TacticalMode& mode);                // tick step 5: occupants on their holders
    void s4_tick(TacticalMode& mode, SimRng& rng);        // tick after the combat events
    void s4_cancel(std::span<const objects::ObjectId> ids);  // a new move order replaces a pending enter
    void s4_set_owner(TacticalMode& mode, objects::ObjectId id, int32_t owner);
    void s4_leave(TacticalMode& mode, objects::ObjectId unit, Vec3 at, objects::ObjectId holder = objects::kNoObjectId);
    void s4_hold(TacticalMode& mode, objects::ObjectId holder);  // a garrison host's stop-and-hold
    // s78n t26.1 (MOVEMENT §3.2.1 item 1, §5.3 "Hover in full"): a hover transport lowers and a Deploys type deploys
    // (0x635ee0 / 0x635fc0 -> 0x391260); a garrison vehicle / hover host's +0xf0 / +0xf8 hooks run the cap test with d = 0
    // (Deploy(false) for M = 0); the walk-out moves that finished this tick run +0xf8.
    void s4_hover_lower(objects::ObjectId holder);
    void s4_host_undeploy(objects::ObjectId holder);
    void s4_exit_arrivals();
    void s4_apply(TacticalMode& mode);  // garrison / capture events -> movement, combat, store, owners, story feeds
    // s78n t20 batch 2 (FIGHTER_FLYING §7.4 item 1): the approach order of `ids` (live units of one player, squads
    // expanded) to `holder` - per key (squad container or unit) the destination and bone, one checked group move per bone,
    // then GarrisonSystem::order_enter. `reissue`: the retry of a finished approach (no reservation hold). The units
    // ordered.
    uint32_t s4_approach(TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId holder, SimRng& rng,
                         bool reissue);
    // the units an approach event names: a squad member -> the squad's members approaching `holder`; else the unit
    std::vector<objects::ObjectId> s4_key_units(objects::ObjectId unit, objects::ObjectId holder) const;
    commands::RejectReason s4_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev, SimRng& rng);
    void s4_hash(StateHasher& h) const;
    tactical::garrison::GarrisonSystem garrison_;
    std::unique_ptr<tactical::garrison::CapturePointSystem> captures_;
    // mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §5): the CASH_POINT objects; made with captures_ (s4_init). Hashed and saved
    // only once a point exists (battle part version 3), so battles without cash points keep their CRCs.
    std::unique_ptr<tactical::garrison::CashPointSystem> cashes_;
    bool s4_used_ = false;  // some garrison / capture state exists (CRC section on from then)
    objects::ObjectStore* s4_store_ = nullptr;  // the battle mode's primary store (capture rule b)
    // Influences_Capture_Point per type (-1 not looked up yet), filled on first use by the serial capture pass;
    // type data does not change in a battle, so this is a pure cache (never saved or hashed)
    std::vector<int8_t> s4_capture_influence_;
    // Max_Speed per type for apply_speed_factors (kMaxSpeedUnread: not looked up yet, -1: no tag); a pure cache
    static constexpr float kMaxSpeedUnread = -2.0f;
    std::vector<float> sp_type_max_speed_;
    // --- end S4 ---
    // per side (kMaxSides; sides 2.. only in a skirmish map battle with more than two slots)
    Vec3 anchor_[kMaxSides]{}, facing_[kMaxSides]{};
    Vec3 drop_facing_[kMaxSides]{};  // the sides' entry-facing records (mode +0x288; zero = yaw 0), see drop_yaw
    uint32_t placed_[kMaxSides] = {};
    uint32_t frame_ = 0;
    uint32_t retreat_allowed_frame_ = 0;
    int32_t retreat_side_ = -1;        // side retreating (-1 none)
    uint32_t retreat_done_frame_ = 0;  // countdown end
    bool retreat_complete_ = false;
    // #84 (TRL2_A_RE_ANSWERS Q3, land vf8 0x534d90 [H]): the land retreat list, taken at the request (saved, state version
    // 24; hashed while non-empty). complete_retreat keeps only these units; a cancel or the completion clears it.
    std::vector<objects::ObjectId> land_retreat_list_;
    // victory monitor state (saved; hashed once declared, held or queued)
    bool vm_declared_ = false;
    VmRecord vm_decl_;
    int32_t vm_countdown_ = 0;
    int32_t vm_hold_ = 0;
    std::vector<std::pair<uint8_t, int32_t>> vm_queue_;  // +0x60 AwaitingVictoryTestType {type, player}
    std::vector<VmRecord> vm_records_;
    std::vector<VmTracked> vm_tracked_;                    // last scan, ascending id
    uint32_t vm_tsw_seen_ = 0;                             // l1_sw_.victory_holds() at the last sync
    uint32_t vm_declared_frame_ = 0;                       // frame_ of the declaration (the countdown runs from the next tick)
    bool vm_cp_armed_ = false;                             // mode +0x2b0..+0x2b8, the domination timer
    int32_t vm_cp_timer_ = -1;
    int32_t vm_cp_player_ = -1;
    std::vector<objects::ObjectId> vm_deaths_;             // transient: this tick's combat deaths in event order
    TacticalMode* vm_mode_ = nullptr;
    bool finished_ = false;
    galactic::BattleResult result_;
    BattleStats stats_;
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    ai::tactical::DamageTrackingStore damage_tracking_;
#endif
    // --- fog of war (owner: fog agent; tactical_battle_fog.cpp) ---
    void fog_begin(TacticalMode& mode, uint32_t players);  // setup(): before the start forces deploy
    // the mode's map extents (vf +0x1f8; FOG_OF_WAR §1.2 [H]): land = the whole terrain [0, 20 W] x [0, 20 H],
    // space = the playable box. `Traced`: that box (the staging search's map test). `Perception` is the
    // one source of the land fog box (fog_begin) and the BattleAi threat grid, which must use the same box
    // (AI_TACTICAL_PERCEPTION §4.1). #54: kPerceptionTracedExtents true, so it is the traced box too (false keeps the
    // playable-box stand-in; the foc-land Burn_Units_Land comparison of the two is on the issue).
public:  // #817 BattleAi host interface
    enum class ExtentsUse : uint8_t { Traced, Perception };
private:
    static constexpr bool kPerceptionTracedExtents = true;
public:  // #817 BattleAi host interface
    tactical::Aabb map_extents(const TacticalMode& mode, ExtentsUse use = ExtentsUse::Traced) const;
private:
    // #156: the land terrain box of map_extents (x / y the vertex grid, z over every vertex height with 0 inside), from the
    // terrain alone; nullopt without a terrain grid. setup() computes it once into land_box_ (the terrain never changes
    // during a battle; a loaded battle runs setup() first), so the staging search and the fog / threat-grid box do not
    // rescan the heights.
    static std::optional<tactical::Aabb> land_terrain_box(const terrain::Terrain& t);
    void fog_after_deploy(TacticalMode& mode);              // setup(): dense mask, battle scale
    void fog_decay();                                       // tick(): step 4, before movement
    void fog_service(TacticalMode& mode);                   // tick(): after consume_events
    void fog_setup_tick();                                  // tick(): after fog_service (FOWF t05 setup manager end test)
    // commands 31 SetupPhaseMove / 32 SetupPhaseTriggerEnd (handle_command).
    commands::RejectReason fog_setup_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev);
    void fog_owner_changed(TacticalMode& mode, objects::ObjectHandle h, int32_t old_owner);  // change_owner()
    // fog follow-up: a FOW_REVEAL_PING object spawned this tick (REVEAL source while it lives) and the S9
    // AbilityEventKind::SpawnObject handler that spawns it (Spawned_Object_Type at the target, gone next tick [M]).
    void fog_ping(objects::ObjectId id);
    void spawn_ability_object(TacticalMode& mode, const tactical::abilities::AbilityEvent& e);
    std::vector<objects::ObjectId> fog_pings_;  // fog follow-up: live ping objects, spawn order
    tactical::fog::FogObject fog_object_of(const objects::ObjectStore& store, objects::ObjectHandle h) const;
    std::vector<tactical::fog::FogSetupObject> fog_setup_objects() const;              // OI fog
    std::vector<tactical::fog::PreventionCircle> fog_prevention_circles() const;       // OI fog
    void fog_footprint_samples(const objects::ObjectStore& store, objects::ObjectHandle h, float* xy) const;  // FOWF t02
    void fog_service_sources(const objects::ObjectStore& store);                       // OI fog
    tactical::fog::FogOfWar fog_;
    TacticalMode* fog_mode_ = nullptr;
    bool fog_on_ = false;
    bool fog_global_active_ = true, fog_global_render_ = true;
    objects::BehaviorTypeId fog_reveal_beh_ = 0, fog_hide_beh_ = 0, fog_team_beh_ = 0;
    // --- end fog ---
    // --- L1 systems (owner: tactical-systems agent; tactical_battle_l1.cpp) ---
    void l1_add_types(std::vector<uint32_t>& use) const;    // constructor: the mode's special-weapon types
    // #57 t05: setup(), before the map load: the SpecialWeaponSystem the map objects' deploys register into (l1_register)
    void l1_create();
    void l1_setup(TacticalMode& mode);                       // setup(), after the map load: strikes, space fields
    void l1_register(TacticalMode& mode, objects::ObjectHandle h, int32_t type);  // deploy / adopt_object
    void l1_motion(TacticalMode& mode, SimRng& rng);         // tick step 4 (after the movement commit)
    // cu8 t02 / cu8f t07 (TACTICAL_GAPS §2.3.1a, legacy docs/re/CU8F_T01_T02_T07_RE.md §3.1): every object carrying DISABLE_FORCE_ABILITIES
    // (0x52, interval 1: every frame) with Disable_Force_Abilities_Range r > 0 stamps the Force-disable timer of every live
    // SELECTABLE battle unit of another owner within 3-D distance < r that owns an F-flag unit ability. After the movement
    // commit, before the combat tick.
    void l1_force_disable(const TacticalMode& mode);
    std::vector<float> force_disable_range_;  // per type (Disable_Force_Abilities_Range), filled on first use
    void l1_weapons(TacticalMode& mode, SimRng& rng);        // tick after consume_events
    void l1_engines_destroyed(objects::ObjectId id);         // EnginesOffline
    bool l1_engines_off(objects::ObjectId id) const { return !l1_engines_.online(id); }
    void l1_hash(StateHasher& h) const;
    uint32_t l1_desc_of(int32_t type);                       // SpecialWeaponDesc index (cache by type)
    tactical::abilities::SpecialWeaponWorld l1_world(const TacticalMode& mode);
    tactical::abilities::SpecialWeaponWorld l1_target_world(const TacticalMode& mode) const;  // the target-test hooks only
    tactical::abilities::SpecialWeaponSystem l1_sw_;
    std::vector<std::pair<int32_t, uint32_t>> l1_desc_cache_;  // (type, desc index), lookup only
    tactical::movement::HyperspaceDepartures l1_jumps_;
    tactical::movement::EngineControl l1_engines_;
    tactical::abilities::SpaceFieldIndex l1_fields_;
    L1Constants l1_k_;
    std::vector<objects::ObjectId> l1_in_asteroid_;  // ASTEROID_FIELD_DAMAGE stamps set (ascending id)
    void l1_fields(uint32_t frame, SimRng& rng);  // BattleHooks::before_units (combat phase D start)
    // --- OI tactical: crush (MOVEMENT.md 5.5): the movement tick's CrushEvents, applied as Take_Damage at combat phase
    //     D start (BattleHooks::before_units) so the deaths are reported by this tick's combat. ---
    std::vector<tactical::movement::CrushEvent> oi_crush_;
    void oi_apply_crush(uint32_t frame);
    // --- end OI tactical ---
    // the hero-clash manager step (land tick step 4, after the weather; tactical_battle_clash.cpp).
    friend class BattleClashHost;
    void hero_clash_tick(TacticalMode& mode, SimRng& rng, uint64_t global_frame);
    void hero_clash_sync();  // the running pairs -> CombatSystem::set_hero_clashes (after a change and after a load)
    void hero_clash_apply_hits(uint32_t frame);  // BattleHooks::before_units: this tick's exchange damage (transient)
    std::vector<tactical::combat::DamageRequest> hero_clash_hits_;
    tactical::combat::HeroClashManager hero_clash_;
    std::shared_ptr<const tactical::combat::HeroClashData> hero_clash_data_;
    void l1_weather_tick(SimRng& rng);            // tick start (land weather service)
    tactical::combat::WeatherSystem l1_weather_;
    std::shared_ptr<const tactical::combat::WeatherData> l1_weather_data_;
    bool l1_weather_started_ = false;
    uint32_t l1_weather_env_ = 0;  // the environment index the weather was (re)initialised for (not saved)
    uint32_t env_index_ = 0;       // the active environment (not saved; see environment_index)
    uint32_t env_saved_ = 0xFFFFFFFFu;  // the index Set_Cinematic_Environment(true) replaced (RtsScene +0xa4)
    bool fog_weather_dirty_ = false;  // Int-final: a weather FowDirty event not yet seen by fog_service
    void l1_weather_note_fow();       // Int-final: FowDirty in weather().events() -> fog_weather_dirty_
    struct L1Tracker {
        objects::ObjectId id = objects::kNoObjectId;
        float acc = 0.0f, rate = 0.0f;
        uint32_t next = 0;
    };
    std::vector<L1Tracker> l1_trackers_;                                // DAMAGE_TRACKING, ascending id
    std::vector<std::pair<objects::ObjectId, int32_t>> l1_final_blow_;  // ascending id
    void l1_damage_stats();                                             // after consume_events
    void l1_set_final_blow(objects::ObjectId id, int32_t player);
    std::vector<L1Faction> l1_factions_;
    struct L1Bombard {
        int32_t player = -1;
        uint32_t faction = 0xFFFFFFFFu;
        bool enabled = false, available = false, in_progress = false, timer_only = true, disabled = false;
        uint32_t ready = 0, interval = 0, start = 0, next_shot = 0, cursor = 0;
        int64_t deferred = -1;
        int32_t shot = 0, salvo = 0;
        Vec3 target;
    };
public:  // #817 BattleAi host interface
    struct L1Bomber {
        objects::ObjectId id = objects::kNoObjectId, marker = objects::kNoObjectId;
        Vec3 pos, dir, exit;
        float speed = 0.0f;
        uint32_t next_fire = 0;
        int32_t projectile = -1;
        float range = 0.0f, recharge = 0.0f;
    };
    struct L1BombingRun {
        int32_t player = -1;
        bool enabled = false, available = false, in_progress = false, disabled = false;
        uint32_t ready = 0, interval = 0, last_start = 0;
        int32_t bomber_type = -1;
        std::vector<L1Bomber> bombers;
        uint32_t total = 0;
    };
private:
    std::vector<L1Bombard> l1_bombard_;
    std::vector<L1BombingRun> l1_runs_;
    int64_t l1_bombing_run_ready_frame(const L1BombingRun& r) const;  // 0x4950f0 absolute frame, -1 = disabled
    const L1Bombard* l1_bombard_of(int32_t player) const;  // the player's record (one per player), nullptr = none
    bool l1_strike_skirmish_gate() const;  // 0x494410 / 0x528a10: not a skirmish, or the skirmish's special-weapons option
    std::vector<std::pair<int32_t, int32_t>> l1_extra_projectiles_;  // (type, CombatData projectile) appended for strikes
    void l1_strikes_setup(TacticalMode& mode);  // setup(): records
    void l1_strikes(TacticalMode& mode, SimRng& rng);  // tick after consume_events
    void l1_add_strike_projectiles();  // constructor: Bombardment_Projectile types appended to the tables
    int32_t l1_projectile_of_type(int32_t type) const;
public:  // #817 BattleAi host interface
    bool l1_base_shield_covers(Vec3 p) const;
private:
    std::vector<int32_t> l1_retreat_increments_;
    std::vector<float> l1_flight_increments_;
    TacticalMode* l1_mode_ = nullptr;
    bool l1_used_ = false;               // some pack / jump / engine entry existed (CRC section on from then)
    bool l1_planet_destroyed_ = false;
    // TSW planet destruction (TSW_PLANET_DESTROY): this tick's state-9 TSW owner (not saved: the host reads it in the
    // same tick), the story victory 0x10 pending at the hold release, the saved dummy transforms for the state-10 debris.
    struct L1TswDebris {
        objects::ObjectId tsw = objects::kNoObjectId;
        int32_t type = -1;  // the dead dummy's type (Death_By_TSW_Replacements)
        Vec3 pos{}, facing{};
    };
    int32_t l1_tsw_story_winner_ = -1;
    std::vector<L1TswDebris> l1_tsw_debris_;
    void l1_tsw_destruction(TacticalMode& mode, const tactical::abilities::SpecialWeaponEvent& e);
    void l1_tsw_debris(TacticalMode& mode, const tactical::abilities::SpecialWeaponEvent& e);
    // --- end L1 systems ---
    // --- Int-final: build pads (tactical_battle_pads.cpp) ---
public:  // #817 BattleAi host interface
    struct PadState {
        objects::ObjectId pad = objects::kNoObjectId;
        objects::ObjectId uc = objects::kNoObjectId, built = objects::kNoObjectId;
        int32_t builder = -1;
        uint32_t uc_end = 0, cooldown_start = 0, cooldown_end = 0;
        bool locked = false;
        objects::TypeIndex built_type = objects::kNone;  // §6.5: the built child's type (persistence removal)
    };
private:
    // §9.4 galactic persistence add (0x4b6c70, `pos` = the finished object's position) / remove (0x4bb3a0, `pos` = the
    // child's position) behind the gate 0x42f160 (set_pad_persistence).
    void pad_persist(const objects::ObjectStore& st, objects::ObjectHandle pad, objects::TypeIndex type, const Vec3& pos, bool add);
    // §9.4: the pad's base level byte (+0x39C, map mini 0x0B) of map-placed pads with a non-zero level, ascending pad id
    // (bt_map_load). Saved (state version 20, map3): a loaded battle is rebuilt with rebuild-era ids, so its map load's
    // table names other objects until the saved one replaces it. Other pads: 0.
    std::vector<std::pair<objects::ObjectId, int32_t>> pad_levels_;
    std::vector<PadState> pads_;  // ascending pad id
    // tactical_sell's refund for the built object (type `built`) of pad `s`: int(cost of the pad's UC entry that constructs
    // `built` x Tactical_Sell_Percentage) (0x374590).
    float pad_sell_refund(const objects::ObjectStore& st, const PadState& s, objects::TypeIndex built) const;
    bool pads_used_ = false;
    TacticalMode* pads_mode_ = nullptr;
    PadState* pad_state(objects::ObjectId pad, bool create);
public:  // #817 BattleAi host interface
    const PadState* pad_state(objects::ObjectId pad) const;
private:
    void pads_tick(TacticalMode& mode);
    void pads_hash(StateHasher& h) const;
    // --- end Int-final ---
    // --- battle host (BT pass) ---
    void bt_add_pad_types(const terrain::MapData& map);       // setup(): UC / constructed types of the map's pads -> tables
    void bt_force_split();                                     // constructor: land split, space super-weapon rule
    // `map`: a map-placed object (§3.1): movable when it has a locomotor; `third` when owned by neither side.
    // OI host: `container` (index into containers_) = a REPLENISH_WINGMEN member joining that team (movable, member of
    // the container in the ability system, the container's live count raised).
    uint32_t bt_adopt_built(TacticalMode& mode, objects::ObjectHandle h, int32_t owner, float health_fraction, SimRng* rng, bool map = false,
                            uint32_t container = 0xFFFFFFFFu);
    void bt_pad_health();                                      // UC health ramp (pads_tick)
    void bt_retreat_attrition(uint8_t side, SimRng& rng);      // countdown end, before complete_retreat
    void bt_apply_attrition(uint32_t frame);                   // BattleHooks::before_units (deaths reported this tick)
    void bt_battle_end();                                      // finish(): lead object step 4
    void bt_hash(StateHasher& h) const;
    bool bt_is_super_weapon(uint32_t type) const;
    std::vector<uint8_t> vr_cache_;  // victory_relevant() per type
    // Land: live BASE_SHIELD objects (Base_Shield_Radius > 0) are secondary occupants of the cells in their radius
    // (PassabilityGrid::stamp_secondary_circle, kPassShield [inferred]); unstamped when they die / leave. Setup + per tick.
    void bt_shield_stamps(const TacticalMode& mode);
    // §3.4 team helper: the TEAM object type (Create_Team_Type, else "Team"; 0xFFFFFFFF none), the TEAM behaviour type
    // (the team type, or the company type when Create_Team_Type is empty) and the chunk size (company Max_Squad_Size,
    // default 10). False when the helper does not run (land and the first member's type has no Create_Team).
    bool bt_team(uint32_t company_type, uint32_t first_member, uint32_t& object_type, uint32_t& behavior_type, uint32_t& squad) const;
    void bt_landing_points(TacticalMode& mode);  // setup, after the deploys: the attacker's map-owned reinforcement points
    // --- map load / post-load placement (REMAINING_GAPS §3.1 / §3.2; tactical_battle_bt.cpp) ---
    struct MapMarker {
        objects::ObjectId id = objects::kNoObjectId;
        objects::TypeIndex type = objects::kNone;
        uint8_t kind = 0;  // MarkerKind (tactical_battle_bt.cpp)
        int32_t owner = -1;
        Vec3 pos{}, facing{1.0f, 0.0f, 0.0f};
        std::vector<objects::TypeIndex> specific;  // Marker_For_Specific_Object_Type
        bool used = false;
        int32_t map_id = -1;  // the placement's .ted object id (0x4B0 mini 00), the remembered marker id
    };
    // map hint names by object id (ascending), set by bt_map_load. Saved with the marker names (state version 20,
    // map3): a loaded battle is rebuilt after the id counter is restored, so the rebuild's map load hands out other ids
    // than the original run; the saved tables replace the rebuild's.
    std::vector<std::pair<objects::ObjectId, std::string>> map_hints_;
    std::vector<std::pair<objects::ObjectId, std::string>> map_marker_names_;  // 0x46E names (non-empty), id order
    // #335: map placements with a tilt or a mini 0x2B (ascending id; MapPlacementPose). Saved like the hints (state 31).
    struct MapPose {
        objects::ObjectId id = objects::kNoObjectId;
        float tilt_x = 0.0f, tilt_y = 0.0f;  // radians (0 for a mover)
        int32_t alt = -1;                    // mini 0x2B, -1 none
        float spawn_health = 0.0f;           // the store health after the spawn
    };
    std::vector<MapPose> map_poses_;
    MapLoadStats map_stats_;
    galactic::GalacticSim* slot_memory_ = nullptr;  // map1 t06
    bool slot_memory_write_ = false;
    bool have_focus_ = false;  // start_camera_focus
    Vec3 focus_{};
    int32_t focus_player_ = -1;
    // one map company's expansion (0x2ab060 -> 0x29e960); `record` = the placement's own record data (hint) applies
    void bt_expand_company(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::TypeIndex t, int32_t owner, bool record);
    // a map object's record data - the 0x4B7 extra behaviours and the 0x46E marker name
    void bt_note_record(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::ObjectHandle h);
    void bt_company_types(uint32_t company, std::vector<uint32_t>& out) const;  // a company's table types
    void bt_space_escorts(uint8_t side);  // Space_Escort_Unit_Types of the side's start units
    void bt_pick_starbase();              // DUMMY_STAR_BASE with Base_Level (0x407b60)
    std::vector<MapMarker> bt_markers_;  // MARKER objects with an owner, map (GOM list) order
    // S10 land outcome: the start markers for the AI's IsFriendly / IsEnemyStartLocation (AI_TACTICAL_PERCEPTION §3):
    // (true = Defending Forces Position, false = Attacker Entry Position, position), map order.
public:  // #817 BattleAi host interface
    std::vector<std::pair<bool, Vec3>> bt_start_markers() const;
    // #1239: the map's secondary structure, retail DAT_140b30570 (map load 0x2b0a20 [H]): the type of the last
    // Map_Load_Spawn_Table pick (FoC: the Random_Secondary_Structure_* markers, or Bonus_Spawn_Point); kNone = none.
    objects::TypeIndex map_secondary_type() const { return bt_secondary_type_; }
    // #414: consumes UnitAI data-pack stamps drawn at vf7 Attach during bt_map_load so BattleAi::fill reuses them
    // without drawing a second time.
    struct MapUnitAiStamps {
        objects::ObjectId id = objects::kNoObjectId;
        int32_t reprojection_check = 0;
        int32_t second = 0;
    };
    std::optional<MapUnitAiStamps> take_unit_ai_stamps(objects::ObjectId id);
private:
    uint32_t bt_players_ = 0;            // the host's player count (valid map owner ids)
    std::vector<MapUnitAiStamps> map_unit_ai_stamps_;       // #414 transient: drawn in bt_map_load, consumed by BattleAi::fill
    void bt_map_prepass();                                  // setup: base-level filter + discard rule, map types -> tables
    void bt_map_load(TacticalMode& mode, SimRng& rng);      // setup: spawn the kept placements (spawn-table draws)
    void bt_spawn_team_swaps(TacticalMode& mode, SimRng& rng);  // #414: skirmish team-marker pads after pick_environment / mv_adopt (vf9, no TTM stamps)
    void bt_spawn_map_placements(TacticalMode& mode, SimRng& rng, bool team_swaps);
    // #109: the animation models the map load's start-frame draws read (the service, the clone source, else the battle's
    // own, made here) and the types they are drawn for (the placements' and their spawn tables' picks); null without files.
    SimAnimation* bt_map_models();
    std::vector<objects::TypeIndex> bt_map_model_types() const;
    void bt_place_forces(TacticalMode& mode, SimRng& rng, const ParallelFor& pf);  // setup: §3.2 steps 1-7 + the start-force deploys
    bool bt_owner_valid(int32_t owner) const;
    bool bt_owner_neutral(int32_t owner) const;  // owner's faction Is_Neutral
    // S7 t30 (TACTICAL_COMBAT §2.10): the start value of the relation table entry (row p, column q): 0 friendly, 1 enemy,
    // 2 neutral. Skirmish (cfg_.skirmish) or campaign rules; the combat matrix's enemy flag = (value == 1).
public:  // #817 BattleAi host interface
    int32_t bt_relation(int32_t p, int32_t q) const;
    bool bt_allied(int32_t p, int32_t q) const { return bt_relation(p, q) == 0; }  // 0x39a230 / 0x39a2c0 (AI_TACTICAL §7.5.1)
private:
    // q6 t19 rule 0x42e400 per object (alive + Influences_Capture_Point tested by the caller): no BASE_SHIELD, no
    // DUMMY_GROUND_STRUCTURE, owner not allied with `pad_owner`.
public:  // #817 BattleAi host interface
    bool pad_rule_blocker(const objects::ObjectStore& st, objects::ObjectHandle h, int32_t pad_owner) const;
private:
    int32_t bt_map_owner(uint32_t raw) const;    // .ted owner (faction index) -> player [probe 2026-10-29]; -1 = unknown
    void s4_capture_grant(TacticalMode& mode, objects::ObjectId point, int32_t owner);  // landing point -> attacker
    void bt_kill_silently(TacticalMode& mode, objects::ObjectHandle h);  // 0x391310 flag 1 (no death events)
    void s4_capture_reset(TacticalMode& mode, objects::ObjectId pad);   // §6.5: the pad's capture point -> neutral
    Vec3 bt_pad_attach_point(const TacticalMode& mode, objects::ObjectHandle pad) const;  // §6.5 UC attachment bone
    std::vector<PadRecord>* pad_records_ = nullptr;  // §9.4 galactic persistence (GalacticSim::built_objects of the planet)
    std::function<void(bool, int32_t, uint32_t)> upgrade_track_;  // #459 (set_upgrade_tracking); not saved, re-installed
    void track_upgrade(bool add, objects::ObjectHandle h, const objects::ObjectStore& store);
    bool pad_restore_ = true;                         // §9.4 recreate at setup (false while a save is loaded)
    std::vector<uint32_t> pad_start_types_;           // #916: the record types setup added to the tables (pad_start_types)
    void bt_pad_restore(TacticalMode& mode);          // setup: persistent pad children back on their pads
    // #334 t03: the map load's pads with a pre-placed type (pad data 0x476/1 mini 2), {pad, type}, ascending pad; consumed
    // by bt_pad_restore (the campaign pre-build) and cleared there
    struct PreplacedPad {
        objects::ObjectId pad = objects::kNoObjectId;
        objects::TypeIndex type = objects::kNone;
    };
    std::vector<PreplacedPad> map_preplaced_;
    // a pad's pre-build (0x42df80's create, shared by the campaign and the skirmish base): `type` (an under-construction
    // type -> its Tactical_Buildable_Constructed) for `owner` at the pad's build point with the pad's facing; the pad's
    // child. kNone when it is not created.
    objects::TypeIndex bt_pad_prebuild(TacticalMode& mode, objects::ObjectHandle pad, objects::TypeIndex type, int32_t owner);
    // the pad's map-saved pre-placed (under-construction) type in the port's stand-in reading (an owned slot pad
    // whose type respects the pre-build option, empty, with an under-construction type in its owner's faction row), else
    // kNone. Shared by the pre-build and the Pad_Sell a non-pre-built start plays.
    objects::TypeIndex bt_skirmish_preplaced(const objects::ObjectStore& st, objects::ObjectHandle pad) const;
    void bt_skirmish_pad_sell(const objects::ObjectStore& st);  // Pad_Sell at a start without pre-build
    void bt_skirmish_base(TacticalMode& mode);        // t50 / skai t08 setup: the land skirmish's pre-built base (every slot pad
                                                      // whose type respects the pre-build option)
    // t50 setup: skirmish start positions from the slot's map markers (on land the last matching marker); s78n t20:
    // returns bit `side` set for each side whose spawn-point marker was found (that side's anchor and facing then come from
    // the marker only).
    uint8_t bt_skirmish_anchors();
    // skai: skirmish map battles (tactical_battle_skirmish.cpp). Per-type Income_Stream data (parsed on first use, by type).
    struct SkIncome {
        bool parsed = false;
        IncomeStreamDef def;  // parse_income_stream (mcx4 t10 / tac2, MCX4_T09_RE_ANSWERS Q10 [H])
    };
    std::vector<SkIncome> sk_income_;
    std::vector<float> sk_frame_income_;  // #725 this frame's income-stream pay per player (retail player +0x7c)
    void sk_losing_team_bonus(const TacticalMode& mode);
    const IncomeStreamDef& sk_income_of(uint32_t type);
    // #574: per-type Bounty_On_Faction_Ability data (parsed on first use, by type), and the kill bounty
    // (tactical_battle_bounty.cpp; 0x392600's tactical branch [H]) of a dying battle unit `victim` whose killer is
    // `killer`'s (-1: none), called by process_death while the victim is still in the store.
    struct BountyDefs {
        bool parsed = false;
        std::vector<BountyOnFactionDef> defs;
    };
    std::vector<BountyDefs> bounty_defs_;
    const std::vector<BountyOnFactionDef>& bounty_defs_of(uint32_t type);
    void pay_kill_bounty(const TacticalMode& mode, const Unit& victim, int32_t killer);
    void sk_income(const TacticalMode& mode);           // tick: the Income_Stream credit trickle
    void bt_team_positions(TacticalMode& mode);                            // tick, after the movement commit
    std::vector<RemovalRecord> bt_removals_;
    std::vector<objects::ObjectId> bt_landing_;
    std::vector<objects::ObjectId> bt_shields_;  // stamped shield objects, ascending id
    std::function<float(int32_t)> credits_get_;
    std::function<void(int32_t, float)> credits_add_;
    std::function<void(int32_t, float)> credits_add_notify_;  // #222: Add_Credits with the AI notify on (set_credit_hooks)
public:  // #817 BattleAi host interface
    void credits_add_notified(int32_t player, float amount) {
        if (credits_add_notify_) credits_add_notify_(player, amount);
        else if (credits_add_) credits_add_(player, amount);
    }
private:
    std::function<bool()> arrival_hold_;  // story t12
    std::function<void(objects::ObjectHandle, int32_t)> scoring_death_;  // storyb t14
    std::function<void()> before_map_load_;  // modc t32
    SimRng* bt_rng_ = nullptr;                 // the host's synced RNG (setup / commands): pad objects' add_unit draws
    std::vector<objects::ObjectId> bt_attrition_ids_;
    uint32_t bt_attrition_kills_ = 0;
    objects::ObjectId bt_lead_ = objects::kNoObjectId;
    uint32_t bt_lead_participant_ = 0xFFFFFFFFu;
    bool bt_raid_ = false, bt_sw_killed_ = false, bt_used_ = false;
    bool bt_have_ds_ = false;  // DEATH_STAR_POSITION marker found (space maps)
    objects::TypeIndex bt_secondary_type_ = objects::kNone;  // #1239 map_secondary_type()
    // bkg3 b0028 (BKG3 RE b0028 [H]): the garrison / hangar spawn byte (retail obj +0x3CB). hg_adopt adds a SPAWN_SQUADRON
    // carrier with spawning off while hg_spawn_off_ is set: the skirmish team-marker structures (0x295cf0 clears +0x3CB
    // after the create), map placements of a skirmish whose placement byte (mini 0x29) is 0 (every _MP_ map object), and
    // structures built on a skirmish pad (the pad's byte is copied; every skirmish pad holds 0). bt_team_swap_ marks the
    // map_.objects entries made by the team-marker swap (index parallel to map_.objects after bt_filter).
    bool hg_spawn_off_ = false;
    std::vector<uint8_t> bt_team_swap_;
    Vec3 bt_ds_pos_{};
    struct UcRamp {
        objects::ObjectId id = objects::kNoObjectId;
        float rate = 0.0f;  // health per frame
    };
    std::vector<UcRamp> bt_ramps_;  // ascending id
    // --- end BT pass ---
    // --- OI abilities (owner: tactical abilities agent; tactical_battle_oi_abilities.cpp): the host side of
    // legacy docs/re/TACTICAL_GAPS.md §1-§2 / §7 - ability host hooks, ability-spawned objects, Destruction_Survivors /
    // Tactical_Respawn, ability move / stop / owner actions ---
    void oi_add_ability_types();                       // setup(): spawn / survivor types the abilities name -> tables
    void oi_install(TacticalMode& mode, SimRng& rng);  // setup(): AbilityHost, RNG, credit hooks (after the combat hooks)
    void oi_events(TacticalMode& mode);                // consume_events(): ability actions, spawn requests, survivors
    void oi_survivor(TacticalMode& mode, const tactical::combat::SurvivorEvent& s);  // oi_events step c: one Die step 7 event
    void oi_respawn_due(TacticalMode& mode);           // tick(): due Tactical_Respawn creations
    // S8 t11 / t12 (MOVEMENT §3.2): drains MovementSystem::take_deploy_events() - each Walk deploy-state change sets DEPLOY
    // Is_Active / kUnitDeploying / kUnitDeployTransition (AbilitySystem::set_deploy_state), and each change with `finished`
    // (a deploy / undeploy clip end, a blocked reverse) is "unit ability finished" (signal 0x29) in ability_finished_.
    // Called after the movement tick (clip ends, before the combat flags are read) and after oi_events (requests).
    void oi_deploy_sync(TacticalMode& mode);
    void oi_deployed_behaviors(TacticalMode& mode, objects::ObjectId id, bool deployed);  // DeployedBehavior add / remove
    // The stop-and-hold of a movable unit (kStopHold: drop its land attack blocks, leave every coordinator, adopt); false
    // when `id` is not a live movable unit. DEPLOY calls it inside the activation (AbilityHost::stop_hold_now).
    bool oi_stop_hold(TacticalMode& mode, objects::ObjectId id);
    bool oi_stop_leave(TacticalMode& mode, objects::ObjectId id);  // 0x4261f0 on one unit (+ #699 MoveAttackWhileStopped)
    // the one adopt step for a single object spawned after setup (ability spawns, Lua Spawn_Unit, hangar
    // launches). `unit` false (an object with a container or attach parent): the L1 systems only (l1_register). `unit`
    // true: a type in the battle tables becomes a battle unit (bt_adopt_built: combat, abilities, hangars, S4, L1), a
    // movable LOCOMOTOR type also a movement unit starting at `pos` / `facing` (a SimpleSpace self-registering ship
    // holds from birth), any other land type a death-clone obstacle candidate; a type outside the tables joins the L1
    // systems only with `l1_props`. Returns whether the object became a battle unit.
    struct SpawnAdopt {
        int32_t owner = -1;
        Vec3 pos{}, facing{1.0f, 0.0f, 0.0f};
        bool unit = true;
        bool l1_props = false;
    };
    bool adopt_spawned(TacticalMode& mode, objects::ObjectHandle h, const SpawnAdopt& how);
    // TacticalMode::spawn at pos / facing (health fraction 1), then adopt_spawned. kNoObjectId: bad type or no spawn.
    objects::ObjectId oi_spawn_unit(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner, bool l1_props = false);
    // script-spawned types (and, for a company, its members and TEAM types) join the battle tables mid-battle:
    // appended to types_used_ and built onto the live tables (tables_extend on the kept setup build), then the ability /
    // survivor types they name (oi_add_ability_types). [port] Their hangar descriptors (hg_add_types) are not added.
    void script_add_types(std::span<const uint32_t> types);
    // script_add_types for a galactic type a script brings in whole (Spawn_Unit of a company, Reinforce_Unit): its spawn
    // members, the type itself and, for a company, its TEAM object / behaviour types (as the constructor adds them).
    void script_add_company_types(uint32_t type);
    void oi_hash(StateHasher& h) const;
    bool oi_company_members(int32_t type, std::vector<int32_t>& members) const;  // §5.2 Company_Units / Squadron_Units
    // r3h t01 (ABILITIES_HARDPOINTS §4.15): the clips the ability system started this tick, played on the battle's animation
    // world in play order (variants already drawn: no draw here); the default-idle entries through SimAnimation. Called
    // right after the combat tick (and at the start of the next tick for plays made between ticks).
    void oi_ability_anims(uint64_t global_frame);
    // the battle's animation world and its mode (BattleHooks; null without the animation service).
    anim::AnimWorld* anim_world_now() const;
    const GameMode* anim_mode_now() const;
    // a clip the battle plays for an ability it runs itself (Saber_Throw's 0x6c / 0x6d / 0x6e): index 0 (Luke's
    // clips have one variant, so 0xFFFF draws nothing), at the current host frame. No animation world: nothing.
    void play_battle_clip(objects::ObjectId id, int32_t type, bool loop, float speed, float blend);
    // r3h t06 (TRU1_A_RE_ANSWERS Set_State 0x56b540 item 6): after the combat tick, each base-shield Set_State of the tick
    // plays the type's Shield_On_Anim / Shield_Off_Anim (both must resolve): 0xFFFF on the synced RNG, loop, blend 0,
    // speed 1, from the opposite clip's frame (rounded) when that one plays.
    void bt_base_shield_anims(uint64_t global_frame, SimRng& rng);
    void bt_capture_anims(SimRng& rng, uint64_t global_frame);  // capture point Idle / Transition_Ownership
    std::vector<tactical::abilities::AbilityAnimPlay> oi_anim_plays_;  // scratch
    struct OiRespawn {
        uint32_t due = 0;
        int32_t type = -1, owner = -1;
        Vec3 pos{}, facing{1.0f, 0.0f, 0.0f};
    };
    std::vector<OiRespawn> oi_respawns_;  // event order
    uint64_t oi_global_frame_ = 0;  // the host frame of the current tick (animation time base for ability spawns)
    // World position of bone `bone` (any case) of `h`'s model: bind pose x Scale_Factor, rotated by the yaw [M: static
    // pose]. > 0 found, 0 the model lacks the bone, < 0 no model.
    int model_bone_point(const objects::ObjectStore& st, objects::ObjectHandle h, std::string_view bone, Vec3& out) const;
    bool s4_board(TacticalMode& mode, objects::ObjectId unit, objects::ObjectId holder);  // Vehicle_Thief: board at once
    // --- end OI abilities ---
    // --- hangars / station upgrade / engine loops (tactical_battle_hangar.cpp) ---
    bool hg_is_spawner(uint32_t type) const;
    void hg_add_types();                         // setup(): spawn lists, members, team types, Next_Level_Base -> tables
    void ga_add_types();                         // galab: the planet-bonus upgrade types (set_galactic_upgrades) -> tables
    void ga_spawn_upgrades(TacticalMode& mode);  // galab: after the start forces (0x2afc10 per battle player)
    void bt_sky_domes(TacticalMode& mode);       // storyb t16 (STORYB_T16_SKY_DOME): the environment's sky dome objects
    void hg_setup(TacticalMode& mode);           // setup(): HangarSystem (after combat / abilities)
    void hg_ability_host(tactical::abilities::AbilityHost& h);  // oi_install(): DEPLOY_SQUAD hooks
    // #90: AbilityHost::face_direction (Redirect_Blaster's Turn_To_Face_Unblockable_Shots): the locomotor's facing order
    // (vf +0x218, MovementSystem::turn_in_place) toward the level `dir` while `id`'s primary clip is idle-like; on land
    // only for WALK_LOCOMOTOR (Bike, Flying, JetPack, LandBomber and LandTeamInfantry: the empty stub 0x13b7d0; the
    // land team container 0x5ad3f0 runs the order too - [port] not given, the victim is a unit, never a container).
    void ab_face_direction(objects::ObjectId id, tactical::Vec3 dir);
    // #822: the live host of hangar_rules() (tactical_battle_hangar.cpp), made by the constructor. #882: the same adapter
    // is the BattleHangarWriteHost of the hangar glue (hg_works; made per call with the mode its writes need).
    friend class TacticalBattleHangarHost;
    std::unique_ptr<BattleHangarHost> hg_host_;
    void hg_make_host();
    BattleHangarWorks hg_works(BattleHangarWriteHost& host);
    void hg_production_done(int32_t player, uint32_t type, bool to_pool);  // BattleHangarWriteHost::production_done
    bool hg_engine_unit(const Unit& u) const;    // SimpleSpace engine-loop unit
    bool hg_walk_engine_unit(const Unit& u) const;  // land Walk-locomotor engine-loop unit
    void hg_adopt(const Unit& u, SimRng& rng);   // after add_unit: holster attach, engine mode enter, add_carrier
    void hg_unit_removed(objects::ObjectId id);  // death / silent kill / retreat / container removal
    void hg_engine_service();                    // tick(): after the movement commit
    // cu8g t01 HOLSTER_WEAPON (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.3; EngineLoops holds the state): the attach at adopt and
    // the per-frame service (tick(): after the hangar services) - BattleHangarWorks (#882).
    void hg_holster_service();
    // cu8k t01: Saber_Throw's thrower machines (BattleHangarState::sabers, #882; serviced by BattleHangarWorks after the
    // combat tick - the saber steps before the thrower's update, as retail's service order: epsilon 0 - and before
    // hg_holster_service, which runs the EngineLoops throw / catch snaps).
    using SaberThrowState = BattleHangarState::SaberThrow;
    // --- the campaign space fleet placement 0x4fbb10 and the start fleet's hyperspace arrival
    // (CU8K_T03_T08_T09_RE §1, §4; tactical_battle_bt.cpp) ---
    struct FleetEntry {      // a registration (object, group) of the campaign spawn 0x2a00b0 (0x4fc7e0)
        uint32_t unit = 0xFFFFFFFFu;       // index into units_ (a unit registered as itself), else
        uint32_t container = 0xFFFFFFFFu;  // index into containers_ (the first chunk's TEAM container)
        uint32_t group = 0;                // group k: anchor k mod (marker count)
    };
    void bt_fleet_placement(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg, const std::vector<size_t>& markers);
    void bt_fleet_arrival(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg);
    tactical::movement::fleet::HalfBox fleet_box(uint32_t type) const;            // cull-box half extents [M: model bounds]
    std::vector<tactical::movement::V2> fleet_offsets(uint32_t type) const;       // Squadron_Offsets (x, y)
    // The start fleet's hyperspace arrival (§1.9, L1_S4_REMAINING §3.4 "Hyperspace in"; #1171 docs/re/HYPERSPACE_IN.md
    // [H]). Unit record (container = none): timer kArrivalState5 (the vf82 call; the first service 0x627590 sets the start
    // and turns it to state 4), kArrivalState4 (state 4's first frame: timer := clamp(int(1, 4) + 5 trunc(4 f), 0, 24), one
    // synced draw, then the frame's + 1), then += 1 per frame unless the hyperspace hold is on; > 149: the finish. The start
    // puts the ship at target - D dir (D = hyperspace_in_distance(), dir its facing in xy); each frame from 25 adds
    // dir x hyperspace_in_speed(timer); the finish puts it on the target. arrival_hidden: the model hide switch. `composes`: a ship outside a team (its finish
    // 0x624dc0: lock released, a new coordinator holding its position - one space composition at the next step 10).
    // Container record: the TEAM container's lock (taken by the placement's vf82 0x62f800), released once none of its
    // members' records is left (0x630390: a new coordinator - one composition). Ascending id per kind.
public:  // #817 BattleAi host interface
    struct ArrivalRec {
        objects::ObjectId id = objects::kNoObjectId;
        uint32_t container = 0xFFFFFFFFu;  // containers_ index of a container record
        int32_t timer = 0;
        bool composes = false;
        // aitac t05 (AI_TACTICAL §7.4.1): a space reinforcement's arrival (0x2bf2d0 -> vf82(1): state 4 from timer 0, no
        // draw); at its end the participant's units are reported as one LandingUnload (the AI's signal 0x19). -1: the start
        // fleet's arrival.
        int32_t reinforce = -1;  // participants_ index
        // #1171 (0x6251d0 / 0x627590): the spot the ship arrives at (+0x2c) and its unit direction (+0x14); `started`
        // once the ship was moved to its start point. Saved (battle state version 33).
        Vec3 target{};
        Vec3 dir{};
        bool started = false;
        bool hide35 = false;  // a reinforcing ship (vf82(1), +0x2b2): hidden to frame 35, not by the 7000 test
    };
    // #1171 (docs/re/HYPERSPACE_IN.md, 0x49b680 [H]): the state-4 speed per frame (0 below 25 and past 149) and its sum D,
    // the distance a ship starts behind its spot (10803.76).
    static float hyperspace_in_speed(int32_t timer);
    static float hyperspace_in_distance();
    // #1171 (0x626c80 / 0x6269f0 [H]): `id` is hidden by its hyperspace arrival (the model hide switch 0x264c80, as Lua
    // Hide): before frame 25, held, a reinforcing ship before 35, any other while 7000 or more from its spot.
    bool arrival_hidden(objects::ObjectId id) const;
    // #1171 (0x626c80 / 0x6269f0, vf 0x10(0x18) vf 0xc0 / 0xb8; the object service loop 0x3a6b80 [H]): state 4 suspends the
    // ship's REVEAL behaviour on its first frame below 25 and resumes it at 120; a suspended behaviour is not serviced, so
    // the ship's fog source stays as it was. [port] with f = 0.5 the first state-4 timer is 11 to 14, so this is
    // 1 <= timer < 120 (a held reinforcement at 0 has not suspended yet).
    bool arrival_reveal_suspended(objects::ObjectId id) const;
private:
    static constexpr int32_t kArrivalState5 = -2, kArrivalState4 = -1;
    std::vector<ArrivalRec> arrivals_;  // saved (battle state version 11)
    void arrival_service(TacticalMode& mode, SimRng& rng);  // tick: after the L1 motion services, before step 10
    void space_reinforce_arrivals(TacticalMode& mode, size_t first, uint32_t participant);  // units_[first..] start the arrival
    void arrival_start(TacticalMode& mode, ArrivalRec& r);  // #1171: target, dir, the ship moved to its start point
    void space_reinforce_arrived(uint32_t participant);                 // the 0x19 record when none is left
    bool arrival_locked(objects::ObjectId key) const;        // EngagementQueries::movement_locked
    uint32_t state_io_version_ = 0;  // the battle state version state_io reads (0: the current one)
    void saber_throw_service(TacticalMode& mode);
    bool anim_engaged_clip(objects::ObjectId id) const;  // tactical_battle.cpp: current clip ATTACK (5) / SPINMOVE (0x68)
    std::vector<BattleHolsterType> hg_holster_types_;  // the HOLSTER_WEAPON per-type cache (lazy, not saved)
    const TacticalMode* hg_mode_ = nullptr;  // set by hg_setup (before the map load)
    void hg_tick(TacticalMode& mode, SimRng& rng);  // tick(): after the combat tick and its events
    void hg_station_upgrade(TacticalMode& mode, const tactical::abilities::SpawnRequest& q);
    void hg_publish_engine_requests();           // tick() end
    void hg_hash(StateHasher& h) const;
    // station contents / tactical production (#882: BattleHangarWorks, battle_hangar_works.hpp, over this battle)
    void hg_production(TacticalMode& mode, SimRng& rng);  // tick(): before the object services
    // ai: the tactical AI's Produce_Force order (BattleAi): no credit test, no charge (b0147, the plan's escrow pays).
    commands::RejectReason hg_production_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev, bool ai = false);
    // #882: a squadron's spawn and adoption for BattleHangarWorks::spawn (BattleHangarWriteHost::spawn_squadron): the
    // members at the bay origin with its facing (ids ascending), then the team container.
    objects::ObjectId hg_spawn_squadron(TacticalMode& mode, int32_t type, std::span<const int32_t> members, int32_t owner, Vec3 origin,
                                        Vec3 facing, bool launched, SimRng& rng, std::vector<objects::ObjectId>& ordered);
    void hg_remove_silently(objects::ObjectId id, const objects::ObjectStore& store);  // RemoveSilently: contents / abilities bookkeeping of a non-unit
    std::unique_ptr<tactical::hangar::ContentsSystem> contents_;
    std::unique_ptr<tactical::hangar::TacticalProduction> production_;
    BattleHangarState hg_;  // #882: the hangar glue's state (order prices, upgrade objects, orphans, tech bonus, upgrades, launches)
    // skm1 t04 (SKIRMISH_SETUP 0x496f00): per player, the tactical AI's difficulty build-time multiplier (Space_ / Land_
    // Build_Time_Multiplier) for non-human AI players, set by BattleAi::start (a load's start sets it again; not saved).
    // Missing entry = 1.0.
    std::vector<float> ai_build_time_mult_;
    // skm1 t07 (SKIRMISH_SETUP §2.4, BKG3 Q3.3): start-force re-delivery of each skirmish slot (skirmish_map only). The start
    // forces placed at setup are the slot's garrison list (GOM+0x550); when the last of them is gone, after the faction's
    // Garrison_Reinforcement_Delay_Seconds (+0x2ee4, 20 s), the start-force list (+0x2a8) is delivered once more: land into
    // the reinforcement pool (add_built_reserve), space as the pending list (+0x2d8) the slot's (or an ally's) skirmish
    // station hangar launches one type at a time. Re-delivered units are not garrison objects, so it happens once. Saved.
    struct SkGarrison {
        int32_t player = -1;
        std::vector<uint32_t> types;          // the start-force list, participant order
        std::vector<objects::ObjectId> ids;   // the garrison objects (start-force units); cleared when the timer arms
        int32_t timer = -1;                   // re-delivery frame, -1 = not armed
        std::vector<uint32_t> pending;        // space: types not launched yet
    };
    std::vector<SkGarrison> sk_garrisons_;
    void sk_garrison_setup();                 // setup, after the start forces are placed
    // tru3 t05 (Garrison_Upgrade_Ability, AbilityHost::garrison_types): append to / erase the first occurrence from
    // `player`'s garrison type list. [port] A player without a garrison entry (no start-force member) is skipped: retail's
    // list exists for every player, but its re-delivery needs a garrison member that dies, so nothing reads it.
    void sk_garrison_upgrade(int32_t player, const std::vector<int32_t>& types, bool add);
    void sk_garrison_tick();                  // tick
    int32_t sk_garrison_delay_frames(int32_t player) const;  // Garrison_Reinforcement_Delay_Seconds in frames (20 s default)
    int32_t sk_pending_delivery(int32_t player, bool pop);  // HangarHost::pending_delivery
    std::vector<std::pair<int32_t, uint32_t>> ga_upgrades_;   // galab: {player, upgrade type} to spawn at setup (not saved)
    bool ga_spawn_ = true;                                    // galab: false for a battle rebuilt by a save load (types only)
    std::vector<std::pair<int32_t, uint32_t>> corruption_upgrades_;   // #68: {player, corruption upgrade type} to spawn (not saved)
    std::vector<std::pair<int32_t, uint32_t>> absent_upgrades_;       // #542: {player, type} of non-fighting players (not saved)
    std::unique_ptr<tactical::hangar::HangarSystem> hangars_;
    std::vector<int32_t> hangar_desc_;           // TypeIndex -> HangarDesc index (-1 none)
    std::vector<std::vector<std::string>> hg_land_bones_;  // per HangarDesc, Spawned_Squadron_Location_Bones
    bool hg_move_done(objects::ObjectId id) const;  // the "move finished" (signal 10) test of a land launch
    tactical::hangar::EngineLoops engine_loops_;
    // --- end hangars ---

    // ---- SP5: the tick as a services phase graph (tactical_battle_services.cpp; docs/SIMULATION.md "Services chain") ----
    // Every step of tick() is a service with declared read / write components; tick() runs the graph. The run mode and the
    // debug write check never change results when the declarations are right (the checks prove them), so they are
    // process-wide defaults read when a battle is built (headless --svc-mode / --svc-check, tests).
public:
    struct ServiceRunDefaults {
        tactical::services::RunMode mode = tactical::services::RunMode::Parallel;
        // Debug write check (serial; a violation is counted and printed). On by default in debug builds (NDEBUG unset),
        // where a violation also asserts.
#ifdef NDEBUG
        bool check = false;
#else
        bool check = true;
#endif
        // A per-unit service loop forks through the tick's ParallelFor only with at least this many units (below it the
        // fork costs more than the loop). Wall clock only: results do not depend on it (tests set 1 to force the forks).
        uint32_t parallel_min = 256;
        // SP5 t03 (docs/SIMULATION.md "Counter-based random streams"): bit (1 << StreamId) set = that service draws from counter-based
        // streams (stream_rng(BattleConfig::session_seed, frame, id, entity)) instead of the synced RNG. Unlike the fields
        // above this CHANGES per-seed outcomes (draw order, tier 3): set it per run, the same for a save and its load
        // (headless --svc-streams). 0 = every service on the synced RNG (retail order; the goldens). A default is switched
        // only after the Q4 harness A/B (DECISIONS "Parallel sim redesign").
        uint32_t streams = 0;
        // MovementConfig::space_plan_spread for new battles (DECISIONS "Space re-plan bursts spread over 8 ticks"): 8; 0 = off
        // (retail: every request in its tick). Only a tick with more than 256 space path requests is affected, which no
        // golden or parity scenario reaches. Changes per-seed outcomes of such battles.
        uint32_t space_plan_spread = 8;
        bool space_steering = false;  // MovementConfig::space_steering (--space-steering): 2D navgrid + ORCA/RVO
        bool parallel_combat = false; // CombatConfig::parallel_units (--parallel-combat): parallel weapons + per-unit RNG
        bool amortize_ai = false;     // TacticalAiConfig::amortize_ai (--ai-amortize): time-slice FreeStore/plan bursts
    };
    static void set_service_run_defaults(const ServiceRunDefaults& d);
    static ServiceRunDefaults service_run_defaults();
    void set_service_mode(tactical::services::RunMode m) { svc_mode_ = m; }
    void set_service_check(bool on);
    uint64_t service_violations() const;
    static uint64_t service_violations_total();  // every battle of the process (tests)
    const tactical::services::ServiceGraph* service_graph() const { return svc_graph_.get(); }

private:
    static constexpr uint32_t kSvcParallelGrain = 64;  // units per chunk of a per-unit service loop (wall clock only)
    void build_service_graph();
    uint64_t service_digest(uint32_t component) const;
    struct TickContext {
        TacticalMode* mode = nullptr;
        SimRng* rng = nullptr;
        const ParallelFor* pf = nullptr;
        double sim_time = 0.0;
        uint64_t global_frame = 0;
    };
    TickContext tick_{};
    std::unique_ptr<tactical::services::ServiceGraph> svc_graph_;
    const TacticalBattle* svc_owner_ = nullptr;  // the graph's lambdas capture this; rebuilt if the object moved
    tactical::services::RunMode svc_mode_ = service_run_defaults().mode;
    uint32_t svc_parallel_min_ = service_run_defaults().parallel_min;
    uint32_t svc_streams_ = service_run_defaults().streams;  // services on counter-based streams (bit per StreamId)
    // #128: the draws of service `stream` for `entity` this tick: its counter-based stream (stream_rng(session_seed, frame,
    // stream, entity)) in `own` when that service's bit is on, else the synced `rng`. `stream` is a StreamId value.
    SimRng& svc_rng(uint32_t stream, uint64_t entity, SimRng& rng, SimRng& own) const;
    std::unique_ptr<tactical::services::Checker> svc_check_;
    // --- end SP5 ---
public:
    // ---- #817 (architecture roadmap #794, phase A3): the tactical AI host's interface ----
    // BattleAi (battle_ai.hpp) reads and drives a battle only through public members: the reads below, the lists
    // participants() / units() / containers(), and the declarations marked "#817 BattleAi host interface" above (the AI
    // order rules, pads, production, relations and their record types). The subsystem pointers are null until setup
    // builds them; the non-const ones are the AI's movement / combat / ability writes (threat function, script locks,
    // priority overrides, lane writes).
    const BattleConfig& config() const { return cfg_; }
    const galactic::GalacticSim* galaxy() const { return galaxy_; }
    const BattleCatalog* catalog() const { return catalog_; }
    const galactic::ConflictRules* conflict_rules() const { return rules_; }
    const TacticalMode* l1_mode() const { return l1_mode_; }  // the strikes' mode (null before setup)
    const std::vector<uint32_t>& types_used() const { return types_used_; }
    Vec3 side_anchor(uint8_t side) const { return anchor_[side]; }
    Vec3 side_facing(uint8_t side) const { return facing_[side]; }
    int32_t retreat_side() const { return retreat_side_; }
    uint32_t retreat_allowed_frame() const { return retreat_allowed_frame_; }
    const std::vector<Landing>& landings() const { return landings_; }
    const std::vector<ArrivalRec>& arrivals() const { return arrivals_; }
    const std::vector<PadState>& pads() const { return pads_; }
    const std::vector<std::pair<objects::ObjectId, std::string>>& map_hints() const { return map_hints_; }
    const std::vector<std::pair<objects::ObjectId, int32_t>>& final_blows() const { return l1_final_blow_; }
    const std::vector<L1BombingRun>& bombing_runs() const { return l1_runs_; }
    tactical::movement::MovementSystem* movement_system() { return movement_.get(); }
    const tactical::movement::MovementSystem* movement_system() const { return movement_.get(); }
    tactical::combat::CombatSystem* combat_system() { return combat_.get(); }
    const tactical::combat::CombatSystem* combat_system() const { return combat_.get(); }
    tactical::abilities::AbilitySystem* ability_system() { return abilities_.get(); }
    const tactical::abilities::AbilitySystem* ability_system() const { return abilities_.get(); }
    BattleStats& stats_rw() { return stats_; }  // the AI's guard-follow counters
};

// --- P4 tactical: campaign Black Market gate (ABILITIES_HARDPOINTS 2.4, P4_SIM_SYSTEMS 1.5) ---
// The ability names of `data` that are blocked for galactic player `player`: every unit-ability record
// (GUI_Activated_Ability_Name) and special ability (Name) with Must_Be_Bought_On_Black_Market for which
// GalacticSim::bm_allows_unit_ability / bm_allows_special_ability (special_name_crc of the name as written) is false.
// Returned as tactical name_crc values (AbilitySystem::set_black_market_blocked), sorted and unique. TacticalBattle
// (always a campaign battle: skirmish = false) sets every battle player's list at setup, before the deploys.
std::vector<uint32_t> black_market_blocked_abilities(const tactical::abilities::AbilityData& data,
                                                     const galactic::GalacticSim& galaxy, int32_t player);
// --- end P4 tactical ---

// --- skirmish income streams (tactical_battle_skirmish.cpp; MCX4_T09_RE_ANSWERS Q10 [H]); IncomeStreamDef: above ---
IncomeStreamDef parse_income_stream(const objects::GameObjectTypes& types, uint32_t type);
// One mod entry on a stream (apply 0x703fe0): the mod's category and its m - 1 / a / im - 1 values (0 = no entry).
struct IncomeModEntry {
    int32_t category = 0;
    float multiplier = 0.0f, additive = 0.0f, interval = 0.0f;
};
// The fold 0x33fb70 of one of a stream's maps: per stacking category the largest value, the category maxima summed in
// ascending category order. `pick` 0 multiplier, 1 additive, 2 interval. Entries with value 0 are not in the map.
float income_fold(std::span<const IncomeModEntry> entries, int pick);
// Per-frame pay 0x6951a0: ((M + 1) x base + A) / I / FPS, I = max(1.0, (1 + fold(interval)) x base interval) (0x694b30).
float income_stream_pay(float base_value, float base_interval, std::span<const IncomeModEntry> entries);
// The share of one recipient (ascending id order of `recipients`) of a stream of `owner` paying `pay` this frame: mode 2
// the whole pay; mode 1 the owner s = clamp(pay x owner_share, 0, pay), every other (pay - s) / N (N counts the owner);
// mode 0 pay / N. Shares <= 0 are not paid in mode 1 (returned as 0).
float income_share(uint8_t mode, float owner_share, int32_t owner, int32_t recipient, size_t recipients, float pay);
// #725 (0x3615d0 [H], every skirmish frame from 0x3639d0): GameConstants Multiplayer_Losing_Team_Bonus_Credit_Percentage.
// `players` are the playable players in index order with this frame's income-stream pay. They form groups: the first
// seeds A, a player allied with A[0] joins A, else B (seeded by the first such player, then its allies), else C. Nothing
// is paid unless A, B and C are all non-empty and every C member is allied with C[0] (two teams, or four or more
// alliances: no bonus), or when every group's sum S is 0. The top group (largest S) gets nothing; each other group G gets
// X = (S_top - S_G) x pct when `group_paid(G's first player)` (space: an ally of it owns a DUMMY_STAR_BASE object):
// all of X to a one-member group, else each member (S_G > 0 ? 1 - income / S_G : 1 / n) x X (these weights sum to n - 1,
// so a group of 3+ is paid more than X - retail's rule, kept). Returns (player, credits) in payment order, amounts > 0.
struct LosingTeamPlayer {
    int32_t player = -1;
    float income = 0.0f;
};
std::vector<std::pair<int32_t, float>> losing_team_bonus(std::span<const LosingTeamPlayer> players,
                                                         const std::function<bool(int32_t, int32_t)>& allied, float pct,
                                                         const std::function<bool(int32_t)>& group_paid);
// #1240 (0x42e610 [H]): a build pad as the local player sees it. With something built or under construction on it
// (`occupied`) it is hidden when its type has Hides_When_Built_On; empty, it is hidden from an enemy of its owner
// (relation 1, 0x39a450) when its type has Visible_To_Enemies_When_Empty No - the type default (ctor 0x367100 zeroes
// +0x97 / +0x98 [H]; FoC sets it True on 57 pad types).
bool pad_hidden_from_local(bool occupied, bool hides_when_built_on, bool visible_to_enemies_when_empty, bool enemy);
// Apply 0x703fe0 / remove 0x7046e0: a mod of `mod_owner` modifies a stream of `stream_type` owned by `stream_owner` with
// recipients `recipients` when it targets that source type, the mod owner is one of the recipients, and either
// Affects_All_Allied_Sources is set or the two owners are the same.
bool income_mod_applies(const IncomeModDef& mod, uint32_t stream_type, int32_t stream_owner, int32_t mod_owner,
                        std::span<const int32_t> recipients);

// #574: a type's Bounty_On_Faction_Ability entries, <Abilities> order.
std::vector<BountyOnFactionDef> parse_bounty_on_faction(const objects::GameObjectTypes& types, uint32_t type);
// One entry of a per-player bounty object for one faction (0x6f1bc0: the holder ability's percentage in its category).
struct BountyEntry {
    int32_t category = 0;
    float value = 0.0f;
};
// 0x527260 [H]: per stacking category the largest value, the category maxima summed (0 without entries). [H] Its optional
// minimum / maximum (+0x38 / +0x3c, flags +0x40 / +0x41) are not modelled: 0x526f60 creates the node with both flags clear
// and nothing in the bounty path (0x6f1bc0 / 0x6f20b0) sets them.
float bounty_fold(std::span<const BountyEntry> entries);
// The credits of one payment: max(1, round(fold x bounty)) (0x22f9c0, half away from zero).
int32_t bounty_credits(float fold, float bounty);

}  // namespace alamo::sim
