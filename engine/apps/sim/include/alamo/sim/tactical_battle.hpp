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
#include "alamo/sim/reinforcement.hpp"
#include "alamo/sim/retreat.hpp"
#include "alamo/sim/battle_map_state.hpp"
#include "alamo/sim/battle_deployment.hpp"
#include "alamo/sim/battle_callbacks.hpp"
#include "alamo/sim/battle_story_state.hpp"
#include "alamo/sim/battle_queries.hpp"
#include "alamo/sim/battle_teams.hpp"
#include "alamo/sim/battle_visuals_state.hpp"
#include "alamo/sim/battle_events.hpp"
#include "alamo/sim/battle_production_state.hpp"
#include "alamo/sim/battle_tables_state.hpp"
#include "alamo/sim/battle_hangar_runtime.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/battle_presentation.hpp"
#include "alamo/sim/battle_hangar_glue.hpp"  // #822
#include "alamo/sim/battle_hangar_works.hpp"  // #882
#include "alamo/sim/battle_records.hpp"  // #823: the outbound records
#include "alamo/sim/battle_fleet.hpp"
#include "alamo/sim/battle_host.hpp"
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
#include "alamo/sim/battle_spawners.hpp"
#include "alamo/sim/battle_capture.hpp"
#include "alamo/sim/battle_clash.hpp"
#include "alamo/sim/battle_avoidance.hpp"
#include "alamo/sim/battle_services.hpp"
#include "alamo/sim/battle_economy.hpp"
#include "alamo/sim/battle_config.hpp"
#include "alamo/sim/battle_fog.hpp"
#include "alamo/sim/battle_victory.hpp"
#include "alamo/sim/battle_fighters.hpp"
#include "alamo/sim/battle_land_formations.hpp"
#include "alamo/sim/battle_income.hpp"
#include "alamo/sim/battle_l1.hpp"
#include "alamo/sim/battle_weather.hpp"
#include "alamo/sim/battle_pads.hpp"
#include "alamo/sim/battle_placement.hpp"
#include "alamo/sim/battle_stats.hpp"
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
class BattleHooks;  // tactical_battle_internal.hpp: CombatHooks forwarder (abilities + animation)
class BattleAi;     // A1: battle_ai.hpp

// #357: what a death clone takes from the dying object (0x29f270): V and its roll / pitch (degrees).
// Outside TacticalBattle: clang rejects a nested type with member initialisers as a default argument of its own class.
struct DeathMotion {
    Vec3 v{};
    float roll = 0.0f, pitch = 0.0f;
};

// The topic files keep the order and simulation contracts beside the corresponding methods.
// All data members stay here in construction order. The save ledger checks the expanded declaration.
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
    void set_clone_models(SimAnimation* models) { visuals_.clone_models = models; }
    // #109: starts one job off the sim thread and returns its wait (jobs::make_background_start; an empty wait: it ran
    // inline). Call before setup, which then builds a land map's passability grid, stamps and regions and loads the map's
    // animation models on jobs while its type tables build. Not set: the setup does that work in place.
    using BackgroundStart = BattleVisuals::BackgroundStart;
    void set_background(BackgroundStart start) { visuals_.background = std::move(start); }
    // death clone objects still in the store (removal pending; forever ones until the battle ends).
    size_t death_clones_pending() const { return visuals_.death_clones.size(); }
    // Spawns the battle into `mode` (pushed, nothing in it yet). `players` = the host's player count.
    void setup(TacticalMode& mode, terrain::MapData map, SimRng& rng, uint32_t players, const ParallelFor& pf, uint64_t global_frame = 0);
    // One battle tick (after the tactical mode tick). Sets finished() when a victory condition holds.
    // `global_frame` = the host frame (animation time base).
    void tick(TacticalMode& mode, SimRng& rng, const ParallelFor& pf, double sim_time, uint64_t global_frame = 0);

#include "alamo/sim/battle/commands.inl"
#include "alamo/sim/battle/story_signals.inl"
#include "alamo/sim/battle/reserves_and_contents.inl"
#include "alamo/sim/battle/garrisons.inl"
#include "alamo/sim/battle/orders.inl"
#include "alamo/sim/battle/reinforcement.inl"
#include "alamo/sim/battle/victory_and_story.inl"
#include "alamo/sim/battle/script_units.inl"
#include "alamo/sim/battle/environment_and_strikes.inl"
#include "alamo/sim/battle/construction.inl"
#include "alamo/sim/battle/transition.inl"

    bool finished() const { return finished_; }
    bool retreat_completed() const { return retreat_.complete; }  // the post-retreat (vf11) has run
    // Playtest QA D1 / story t06: a victory is declared and its countdown is running out. Hosts start the fade to the summary
    // here; end_hold_frames_left() = ticks until finished() (at least 1 while the monitor is held).
    bool end_hold_active() const { return victory_.declared && !finished_; }
    uint32_t end_hold_frames_left() const {
        if (!end_hold_active()) return 0;
        const int32_t left = victory_.countdown > 0 ? victory_.countdown : 0;
        return static_cast<uint32_t>(victory_hold() > 0 && left < 1 ? 1 : left);
    }
    const galactic::BattleResult& result() const { return result_; }
    const galactic::BattleRequest& request() const { return req_; }
    const BattleStats& stats() const { return stats_; }
    // the attacker's hyperspace arrivals still running (records; a squadron container counts until its members end).
    size_t arrivals_pending() const { return deployment_.arrivals.size(); }
    // s78n t20 stage A: the land attack blocks alive (AttackBlock records, one per mover).
    size_t attack_blocks() const { return teams_.attack_blocks.size(); }
    // cmb2 t07 (BKR2_RE_ANSWERS Q3 [H]): one MovementSystem::formation_attacks() pair - the mover's land formation (its
    // record) gets the kind-3 attack block on a hostile target (Push 0x41fd30). False: no record, locked, already on it,
    // the target gone or not hostile. land_engage_service runs it for every pair of the tick; public for tests.
    bool land_step10_attack(TacticalMode& mode, objects::ObjectId mover, objects::ObjectId target, SimRng& rng);
    // cmb2 t04 (tests): the hard point the mover's land attack block names (-1 none or no block)
    int32_t attack_block_hp(objects::ObjectId mover) const {
        for (const AttackBlock& r : teams_.attack_blocks)
            if (r.mover == mover) return r.hp;
        return -1;
    }
    // the land formation records (LandFormationRecord, ascending mover; tests and diagnostics)
    std::span<const LandFormationRecord> land_formations() const { return land_formations_.all(); }
#include "alamo/sim/battle/hangars.inl"
    uint32_t frame() const { return frame_; }
    bool is_space() const { return space_; }  // the battle's mode (renderer snapshot)
#include "alamo/sim/battle/retreat.inl"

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
    const BattleTables& tables() const { return *tables_state_.data; }
    std::span<const AttachedEffect> attached_effects() const { return visuals_.effects; }
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    // A1 DAMAGE_TRACKING (behaviour 0x3E) per battle: objects with the behaviour are enabled at spawn and
    // serviced on their behaviour cadence (interval 30, first service at once) with AI_SpaceThreatDecayStep.
    // Fed every tick from CombatSystem::damage_events, recorded inline in TacticalBattle (S10-int).
    const ai::tactical::DamageTrackingStore& damage_tracking() const { return damage_tracking_; }
#endif
#include "alamo/sim/battle/fog_and_map.inl"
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
    //              hangar records; checks tables_state_.types_used / tables_state_.descs against the rebuilt battle. Per-tick outputs read in the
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
    // tables_state_.types_used; the read checks the rebuilt list is its prefix and adds the tail through script_add_types (same append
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
    using Participant = BattleParticipant;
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
        uint32_t container = 0xFFFFFFFFu;  // index into teams_.containers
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
    using Container = BattleTeams::Container;
    std::span<const Participant> participants() const { return parts_; }
    std::span<const Unit> units() const { return units_; }
    std::span<const Container> containers() const { return teams_.containers; }

private:
    template <class Ar, class Self>
    static void state_io(Ar& a, Self& b);  // tactical_battle_save.cpp
    void resume_tick_context();            // tactical_battle.cpp (BattleHooks in tactical_battle_internal.hpp)
    void attach_rocket_terrain();          // land heightmap for spline rockets (setup and after a load)
    void share_groups_sync();              // squadron share groups (tick start and the load finalize step)
    friend class BattleHooks;
    friend struct TacticalBattleTestAccess;  // tests only (engine/apps/sim/tests/tactical_battle_test_access.hpp)
public:  // #817 BattleAi host interface
    tactical::fog::FogOfWar* fog_rw() { return fog_state_.enabled ? &fog_state_.system : nullptr; }  // mutable fog (the AI's lane writes; null: no fog)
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
    using TimedObject = BattleVisuals::TimedObject;
    // #357: a spin-away death clone's DeathDataPack spin state (docs/re/SPIN_AWAY_DEATH.md): V (+0x38), the path's control
    // points (+0x20, empty when V = 0), the travelled distance (+0x28), the roll accumulator (+0x2c, 0 until the first
    // service) and the clone's roll / pitch / yaw (obj +0x84..+0x8c, degrees). The spline is rebuilt from the points.
    using SpinWreck = BattleVisuals::SpinWreck;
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
    // S8 t02 / S7 t13 (MOVEMENT §1.3 / §2.2): obstacle footprints of single objects under their object id (tactical_battle_movement_setup.cpp).
    bool land_obstacle_attach(const TacticalMode& mode, objects::ObjectHandle h, const ParallelFor& pf = serial_for);   // LAND_OBSTACLE stamp; false: none
    bool space_obstacle_attach(const TacticalMode& mode, objects::ObjectHandle h);  // SPACE_OBSTACLE static entry
    void land_obstacles_sync(const TacticalMode& mode, const ParallelFor& pf);  // stamp new LAND_OBSTACLE objects, unstamp the gone
    BattleDeployment deployment_;
    Vec3 slot_position(uint8_t side, uint32_t passability_mask);
    Vec3 snap_passable(Vec3 p, uint32_t passability_mask, bool always) const;  // slot_position's box clamp + cell search
    // a1i t04 (A1_READINGS §35.2): one landing object (TransportDataPack fields in brackets).
public:  // #817 BattleAi host interface
    using Landing = ReinforcementLanding;
private:
    // The land landing object of a Company_Transport_Unit company (id kNoObjectId: none).
    Landing spawn_landing(TacticalMode& mode, const Participant& p, float x, float y);
    uint32_t landing_step_frames(int32_t player) const;  // 2 s x (1 + Reinforcement_Deploy_Time_Multiplier list)
    void landing_service(TacticalMode& mode, SimRng& rng);  // timed state machine + take-off removal (each tick)
    bool landing_locked(objects::ObjectId id) const;       // an unloaded unit of an unloading landing (exit path lock)
    // a1i t05 (A1_READINGS §35.4 item 4): the space Reinforce members' positions around (x, y), in spawn order (one member:
    // the point). False when a member's model box is not loaded (no model data) [port: the rows of 6 then].
    bool space_member_spots(TacticalMode& mode, const Participant& p, float x, float y, std::vector<Vec3>& out) const;
    // q6 (OBJECT_SCRIPTS §10.4 step 5): Spawn_Unit's member spots around `at`, in member order: per member the free
    // placement ring search (radius 2500, start angle yaw - 45), land candidates on a pure-Clear cell with z := terrain
    // height; each placed member blocks the later ones; no free spot -> `at`.
    void script_member_spots(const TacticalMode& mode, std::span<const uint32_t> members, Vec3 at, float yaw_deg,
                             std::vector<Vec3>& out, const tactical::movement::AvoidModel* placed_model = nullptr) const;
    // #709: a land campaign defender's start entry at the next Defending Forces marker (then the anchor), its members at
    // the carrier's Exit_Door (0x2a00b0 [H]); fills parts_[pi].spots.
    void bt_door_layout(const TacticalMode& mode, uint32_t pi, std::span<const size_t> markers, size_t& next);
    BattleRecords records_;  // #823: the outbound records (records(); not saved, not hashed)
    BattleVisuals visuals_;
    void present(PresentationEventKind kind, int32_t player, objects::ObjectId builder, int32_t type, uint32_t order) {
        if (visuals_.emit_presentation) records_.presentation_.push_back({kind, player, type, builder, order, frame_});
    }
    // #327 t06: PresentationEventKind::UnitDied (presentation_events.hpp).
    void present_unit_died(int32_t owner, objects::ObjectId id, uint32_t type, int32_t clone_type, objects::ObjectId clone,
                           const Vec3& at) {
        if (!visuals_.emit_presentation) return;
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
        if (!visuals_.emit_presentation) return;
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
    friend struct RetreatRules;
    friend struct RetreatCountdown;
    RetreatRules retreat_rules() const;
    RetreatObstacle retreat_obstacle(int32_t player) const;
    float retreat_duration(int32_t player) const;
    bool retreat_flight(uint8_t side, bool starting);
    void remove_retreating(uint8_t side) { remove_retreating(*services_.tick.mode, side); }
    void remove_retreating(TacticalMode& mode, uint8_t side);
    RetreatCountdown retreat_;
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
#include "alamo/sim/battle/terrain.inl"
    // --- SPAWN_INDIGENOUS_UNITS and DEBRIS (TRU1_C_RE §1 / §3; tactical_battle_spawners.cpp) ---
    using IndigenousSpawner = BattleSpawners::IndigenousSpawner;
    using DebrisPiece = BattleSpawners::DebrisPiece;
    using IndigenousHome = BattleSpawners::IndigenousHome;
    BattleSpawners spawners_;
    void sp_wander(TacticalMode& mode, SimRng& rng);  // the INDIGENOUS_UNIT services due this frame (0x621d80)
    void sp_wander_one(TacticalMode& mode, SimRng& rng, objects::ObjectHandle h);
    bool sp_idle_clip(objects::ObjectId id) const;  // the current clip is an idle type (0x27b5e0); no animation: true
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
#include "alamo/sim/battle/victory_monitor.inl"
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
    const Unit* unit_by_id(objects::ObjectId id) const;
private:
#include "alamo/sim/battle/movement.inl"
    BattleQueries queries_;
    // FIGHTER_FLYING §6.3.1: FlyingHooks::clearance type data per object (ClearanceInfoFn), cached per type.
    bool clearance_info(objects::ObjectId id, tactical::movement::ClearanceInfo& out);
    // SPACE_AVOIDANCE: the avoidance tree members (space battles), rebuilt from the committed store before the movement
    // tick, ascending object id; FighterAvoidFn = tactical::movement::space_avoid over them.
    void avoid_snapshot(const objects::ObjectStore& store);
#include "alamo/sim/battle/removal.inl"
    BattleStoryState story_state_;
    void refresh_script_control();
    void feed_attack_targets(const objects::ObjectStore& store);
#include "alamo/sim/battle/fighters.inl"
    BattleFighters fighters_;
#include "alamo/sim/battle/land_formations.inl"
    BattleLandFormations land_formations_;
#include "alamo/sim/battle/animation_events.inl"
    // #402: how far each combat list has been consumed (list sizes; u32 like the combat save's counts). kUnread from the
    // combat tick (abilities_combat), which clears the lists, until consume_events has read that list; then its size, and
    // moved on by consume_kill_events. Saved: a save between ticks can fall after a command-phase kill that late_deaths
    // has still to consume (never kUnread then: consume_events always follows the combat tick).
    static constexpr uint32_t kUnread = 0xFFFFFFFFu;
    using CombatEventMarks = BattleEvents::CombatEventMarks;
    BattleEvents events_;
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
    void expire_objects(TacticalMode& mode, SimRng& rng);
    std::vector<objects::ObjectId> owned_ids(const TacticalMode& mode, uint8_t player, const std::vector<uint32_t>& wire) const;
    // --- [port: Gabriel] queueable unit actions (tactical_battle_orders.cpp) ---
    using OrderQueue = BattleFleet::OrderQueue;
    BattleFleet fleet_state_;
    FleetUnitInfo fleet_unit_info(const objects::ObjectStore& store, objects::ObjectId id) const;
    void fleet_tick(const TacticalMode& mode);  // prune + speed regulation, after apply_speed_factors
    // #173: units_[first..] just spawned for participant `pi` join its human owner's group of its galactic fleet (#645:
    // or its reserve pick; `last` = the participant's final unload step, which uses the pick up).
    void fleet_join_spawned(const TacticalMode& mode, uint32_t pi, size_t first, bool last);
    bool order_busy(objects::ObjectId id, const OrderQueue* q) const;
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
    using TeamAttack = BattleTeams::TeamAttack;
    BattleTeams teams_;
#include "alamo/sim/battle/attack_orders.inl"
    const BattleTables::UnitVisuals* visuals_of_type(uint32_t type) const;

    const BattleCatalog* catalog_;
    const galactic::GalacticSim* galaxy_;
    const galactic::ConflictRules* rules_;
    galactic::BattleRequest req_;
    BattleConfig cfg_;
    bool space_ = true;
    BattleMapState map_state_;
    uint32_t desc_of(uint32_t type) const;
public:  // #817 BattleAi host interface
    std::vector<uint32_t> spawn_types(const Participant& p) const;  // a company in space: its ships (#2147)
private:
    bool flies_as_transport(const Participant& p) const {
        return space_ && !p.released && rules_->type(p.type).space_transport != galactic::kNoIndex;
    }
    std::vector<uint32_t> participant_members(const Participant& p) const;
    // The type a unit's removal is recorded under: a squadron, the company of a transport (0x57d0c0 [H]), or its own.
    uint32_t recorded_type(const Unit& u) const;

    BattleTypeTables tables_state_;
    void tables_extend();  // tables_state_.data / tables_state_.descs := the build of tables_state_.types_used (only the appended types are built)
    void collect_preload_types(size_t first_used, size_t first_proj, std::vector<uint32_t>& out,
                               std::vector<uint32_t>* survivor_members = nullptr) const;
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
        bool takes_asteroid_damage(int32_t id) const override;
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
    BattleAvoidance avoidance_;
    std::unique_ptr<tactical::combat::CombatSystem> combat_;
    std::unique_ptr<tactical::abilities::AbilitySystem> abilities_;
    std::unique_ptr<BattleHooks> hooks_;  // installed over the ability system's hooks; destroyed first
    SimAnimation* anim_ = nullptr;
    std::vector<Participant> parts_;
    std::vector<ContainedUnit> contained_;  // #754: from the request; saved and hashed (#758)
    std::vector<Unit> units_;  // ascending object id
    // #2307: registration order and owners (TacticalBattleTestAccess::set_arrival_trace).
    enum class ArrivalStep : uint8_t { Movement, Abilities, Range, Hangar, Garrison, SpecialWeapons, DamageTracking };
    struct ArrivalNote {
        objects::ObjectId id;
        ArrivalStep step;
        int32_t owner;
    };
    // #819: the unit-removal trace, for tests only (TacticalBattleTestAccess::set_removal_trace). Each of the seven sites a
    // unit leaves the battle through (death, retreat, silent kill, pad sale, garrison kill, hyperspace out, pad replace)
    // notes the systems it tells, in call order. Null in every engine run: nothing reads it, so it changes nothing hashed,
    // saved or shown.
    enum class RemovalStep : uint8_t { Hangar, Abilities, Hover, Movement, ObjectRemoved, DamageTracking, Presented, Destroy, Container };
    struct RemovalNote {
        objects::ObjectId id;
        RemovalStep step;
    };
    struct UnitTrace {
        std::vector<ArrivalNote>* arrivals = nullptr;
        std::vector<RemovalNote>* removals = nullptr;
    };
    UnitTrace unit_trace_;
    void arrival_note(objects::ObjectId id, ArrivalStep step, int32_t owner = -1) {
        if (unit_trace_.arrivals) unit_trace_.arrivals->push_back({id, step, owner});
    }
    void rm_note(objects::ObjectId id, RemovalStep s) {
        if (unit_trace_.removals) unit_trace_.removals->push_back({id, s});
    }
    // bt_team_positions' scratch (derived, never saved or hashed)
    using TeamBox = BattleTeams::TeamBox;
    // #733: the hit particles turned to a hit normal or attached to their victim (hit_particle_pose.hpp), in spawn order
    // (ascending id). host: the victim followed (Particle_Attach_To_Collision), kNoObjectId when free or once the victim
    // left; offset / facing / normal_local: the particle's position, facing and normal in the host's frame (f, l, u);
    // normal: the world normal it is turned to, zero when not turned. A record goes with its particle.
    using HitParticle = BattleVisuals::HitParticle;
    static constexpr uint32_t kForeverFrame = 0xFFFFFFFFu;
#ifdef ALAMO_SIM_HAVE_ANIM
    mutable std::unique_ptr<SimAnimation> own_clone_models_;  // made on first use when neither anim_ nor visuals_.clone_models is set
#endif
    // #359: `dying` - the object the clone replaces (the animation service copies its row's slot to the clone).
    void schedule_death_clone(TacticalMode& mode, objects::ObjectHandle clone, objects::ObjectId dying, int32_t clone_type, uint8_t kind,
                              SimRng& rng, const float* persistence_override = nullptr, const DeathMotion& motion = {});
    // #1205 (tactical_battle_turrets.cpp): the TURRET of a unit without a movement unit (land turret structures, space
    // defense satellites). The TURRET behaviour 0x632270 is the object's, not its locomotor's, so it slews these as
    // MovementSystem::tick_turrets slews the movers (turret.hpp). One record per non-movable unit seen, ascending id;
    // `on` false: the type has no turret model (no TURRET, or Turret_Rotate_Speed <= 0: aimed at once).
    using StructureTurret = BattleVisuals::StructureTurret;
    void structure_turret_service(const objects::ObjectStore& store);
    int8_t structure_turret_aim(objects::ObjectId id) const;  // -1: no record / no model / not aiming
    float structure_turret_yaw(objects::ObjectId id) const;   // degrees; 0: no record / no model
    const StructureTurret* structure_turret(objects::ObjectId id) const;  // null: no record / no model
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
    BattleCallbacks callbacks_;
#include "alamo/sim/battle/capture.inl"
    tactical::garrison::GarrisonSystem garrison_;
    BattleCapture capture_;
    // --- end S4 ---
    uint32_t frame_ = 0;
    // victory monitor state (saved; hashed once declared, held or queued)
    BattleVictoryState victory_;
    bool finished_ = false;
    galactic::BattleResult result_;
    BattleStats stats_;
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    ai::tactical::DamageTrackingStore damage_tracking_;
#endif
#include "alamo/sim/battle/fog_service.inl"
    BattleFogState fog_state_;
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
    void l1_weapons(TacticalMode& mode, SimRng& rng);        // tick after consume_events
    void l1_engines_destroyed(objects::ObjectId id);         // EnginesOffline
    bool l1_engines_off(objects::ObjectId id) const { return !l1_.engines.online(id); }
    void l1_hash(StateHasher& h) const;
    uint32_t l1_desc_of(int32_t type);                       // SpecialWeaponDesc index (cache by type)
    tactical::abilities::SpecialWeaponWorld l1_world(const TacticalMode& mode);
    tactical::abilities::SpecialWeaponWorld l1_target_world(const TacticalMode& mode) const;  // the target-test hooks only
    BattleL1 l1_;
    void l1_fields(uint32_t frame, SimRng& rng);  // BattleHooks::before_units (combat phase D start)
    void oi_apply_crush(uint32_t frame);
    // the hero-clash manager step (land tick step 4, after the weather; tactical_battle_clash.cpp).
    friend class BattleClashHost;
    void hero_clash_tick(TacticalMode& mode, SimRng& rng, uint64_t global_frame);
    void hero_clash_sync();  // the running pairs -> CombatSystem::set_hero_clashes (after a change and after a load)
    void hero_clash_apply_hits(uint32_t frame);  // BattleHooks::before_units: this tick's exchange damage (transient)
    BattleHeroClash clash_;
    void l1_weather_tick(SimRng& rng);            // tick start (land weather service)
    BattleWeather weather_;
    void l1_weather_note_fow();       // Int-final: FowDirty in weather().events() -> fog_state_.weather_dirty
    using L1Tracker = BattleL1::L1Tracker;
    void l1_damage_stats();                                             // after consume_events
    void l1_set_final_blow(objects::ObjectId id, int32_t player);
    using L1Bombard = BattleL1::L1Bombard;
public:  // #817 BattleAi host interface
    using L1Bomber = BattleL1::L1Bomber;
    using L1BombingRun = BattleL1::L1BombingRun;
private:
    int64_t l1_bombing_run_ready_frame(const L1BombingRun& r) const;  // 0x4950f0 absolute frame, -1 = disabled
    bool l1_strike_skirmish_gate() const;  // 0x494410 / 0x528a10: not a skirmish, or the skirmish's special-weapons option
    void l1_strikes_setup(TacticalMode& mode);  // setup(): records
    void l1_strikes(TacticalMode& mode, SimRng& rng);  // tick after consume_events
    void l1_add_strike_projectiles();  // constructor: Bombardment_Projectile types appended to the tables
    int32_t l1_projectile_of_type(int32_t type) const;
public:  // #817 BattleAi host interface
    bool l1_base_shield_covers(Vec3 p) const;
private:
    using L1TswDebris = BattleL1::L1TswDebris;
    void l1_tsw_destruction(TacticalMode& mode, const tactical::abilities::SpecialWeaponEvent& e);
    void l1_tsw_debris(TacticalMode& mode, const tactical::abilities::SpecialWeaponEvent& e);
    // --- end L1 systems ---
    // --- Int-final: build pads (tactical_battle_pads.cpp) ---
public:  // #817 BattleAi host interface
    using PadState = BattlePads::PadState;
private:
    // §9.4 galactic persistence add (0x4b6c70, `pos` = the finished object's position) / remove (0x4bb3a0, `pos` = the
    // child's position) behind the gate 0x42f160 (set_pad_persistence).
    void pad_persist(const objects::ObjectStore& st, objects::ObjectHandle pad, objects::TypeIndex type, const Vec3& pos, bool add);
    BattlePads pads_;
    // tactical_sell's refund for the built object (type `built`) of pad `s`: int(cost of the pad's UC entry that constructs
    // `built` x Tactical_Sell_Percentage) (0x374590).
    float pad_sell_refund(const objects::ObjectStore& st, const PadState& s, objects::TypeIndex built) const;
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
    // OI host: `container` (index into teams_.containers) = a REPLENISH_WINGMEN member joining that team (movable, member of
    // the container in the ability system, the container's live count raised).
    uint32_t bt_adopt_built(TacticalMode& mode, objects::ObjectHandle h, int32_t owner, float health_fraction, SimRng* rng, bool map = false,
                            uint32_t container = 0xFFFFFFFFu);
    void bt_pad_health();                                      // UC health ramp (pads_tick)
    void bt_retreat_attrition(uint8_t side, SimRng& rng);      // countdown end, before remove_retreating
    void bt_apply_attrition(uint32_t frame);                   // BattleHooks::before_units (deaths reported this tick)
    void bt_battle_end();                                      // finish(): lead object step 4
    void bt_hash(StateHasher& h) const;
    bool bt_is_super_weapon(uint32_t type) const;
    // Land: live BASE_SHIELD objects (Base_Shield_Radius > 0) are secondary occupants of the cells in their radius
    // (PassabilityGrid::stamp_secondary_circle, kPassShield [inferred]); unstamped when they die / leave. Setup + per tick.
    void bt_shield_stamps(const TacticalMode& mode);
    // §3.4 team helper: the TEAM object type (Create_Team_Type, else "Team"; 0xFFFFFFFF none), the TEAM behaviour type
    // (the team type, or the company type when Create_Team_Type is empty) and the chunk size (company Max_Squad_Size,
    // default 10). False when the helper does not run (land and the first member's type has no Create_Team).
    bool bt_team(uint32_t company_type, uint32_t first_member, uint32_t& object_type, uint32_t& behavior_type, uint32_t& squad) const;
    void bt_landing_points(TacticalMode& mode);  // setup, after the deploys: the attacker's map-owned reinforcement points
    // --- map load / post-load placement (REMAINING_GAPS §3.1 / §3.2; tactical_battle_map_load.cpp) ---
    using MapMarker = BattleHostState::MapMarker;
    // #335: map placements with a tilt or a mini 0x2B (ascending id; MapPlacementPose). Saved like the hints (state 31).
    using MapPose = BattleMapState::MapPose;
    // one map company's expansion (0x2ab060 -> 0x29e960); `record` = the placement's own record data (hint) applies
    void bt_expand_company(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::TypeIndex t, int32_t owner, bool record);
    // a map object's record data - the 0x4B7 extra behaviours and the 0x46E marker name
    void bt_note_record(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::ObjectHandle h);
    void bt_company_types(uint32_t company, std::vector<uint32_t>& out) const;  // a company's table types
    void bt_space_escorts(uint8_t side);  // Space_Escort_Unit_Types of the side's start units
    void bt_pick_starbase();              // DUMMY_STAR_BASE with Base_Level (0x407b60)
    BattleHostState bt_;
#include "alamo/sim/battle/map_placement.inl"
    // skai: skirmish map battles (tactical_battle_skirmish.cpp). Per-type Income_Stream data (parsed on first use, by type).
    using SkIncome = BattleEconomy::SkIncome;
    using BountyDefs = BattleEconomy::BountyDefs;
    BattleEconomy economy_;
    void sk_losing_team_bonus(const TacticalMode& mode);
    const IncomeStreamDef& sk_income_of(uint32_t type);
    // #574: per-type Bounty_On_Faction_Ability data (parsed on first use, by type), and the kill bounty
    // (tactical_battle_bounty.cpp; 0x392600's tactical branch [H]) of a dying battle unit `victim` whose killer is
    // `killer`'s (-1: none), called by process_death while the victim is still in the store.
    const std::vector<BountyOnFactionDef>& bounty_defs_of(uint32_t type);
    void pay_kill_bounty(const TacticalMode& mode, const Unit& victim, int32_t killer);
    void sk_income(const TacticalMode& mode);           // tick: the Income_Stream credit trickle
    void bt_team_positions(TacticalMode& mode);                            // tick, after the movement commit
public:  // #817 BattleAi host interface
    void credits_add_notified(int32_t player, float amount) {
        if (callbacks_.credits_add_notify) callbacks_.credits_add_notify(player, amount);
        else if (callbacks_.credits_add) callbacks_.credits_add(player, amount);
    }
private:
    BattleHangarRuntime hangar_runtime_;
    using UcRamp = BattleHostState::UcRamp;
    // --- end BT pass ---
#include "alamo/sim/battle/abilities.inl"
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
#include "alamo/sim/battle/fleet_arrivals.inl"
    uint32_t state_io_version_ = 0;  // the battle state version state_io reads (0: the current one)
    void saber_throw_service(TacticalMode& mode);
    bool anim_engaged_clip(objects::ObjectId id) const;  // tactical_battle_animation.cpp: current clip ATTACK (5) / SPINMOVE (0x68)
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
    BattleProduction production_state_;
    // skm1 t07 (SKIRMISH_SETUP §2.4, BKG3 Q3.3): start-force re-delivery of each skirmish slot (skirmish_map only). The start
    // forces placed at setup are the slot's garrison list (GOM+0x550); when the last of them is gone, after the faction's
    // Garrison_Reinforcement_Delay_Seconds (+0x2ee4, 20 s), the start-force list (+0x2a8) is delivered once more: land into
    // the reinforcement pool (add_built_reserve), space as the pending list (+0x2d8) the slot's (or an ally's) skirmish
    // station hangar launches one type at a time. Re-delivered units are not garrison objects, so it happens once. Saved.
    using SkGarrison = BattleProduction::SkGarrison;
    void sk_garrison_setup();                 // setup, after the start forces are placed
    // tru3 t05 (Garrison_Upgrade_Ability, AbilityHost::garrison_types): append to / erase the first occurrence from
    // `player`'s garrison type list. [port] A player without a garrison entry (no start-force member) is skipped: retail's
    // list exists for every player, but its re-delivery needs a garrison member that dies, so nothing reads it.
    void sk_garrison_upgrade(int32_t player, const std::vector<int32_t>& types, bool add);
    void sk_garrison_tick();                  // tick
    int32_t sk_garrison_delay_frames(int32_t player) const;  // Garrison_Reinforcement_Delay_Seconds in frames (20 s default)
    int32_t sk_pending_delivery(int32_t player, bool pop);  // HangarHost::pending_delivery
    std::unique_ptr<tactical::hangar::HangarSystem> hangars_;
    bool hg_move_done(objects::ObjectId id) const;  // the "move finished" (signal 10) test of a land launch
    tactical::hangar::EngineLoops engine_loops_;
    // --- end hangars ---

    // ---- SP5: the tick as a services phase graph (tactical_battle_services.cpp; docs/SIMULATION.md "Services chain") ----
    // Every step of tick() is a service with declared read / write components; tick() runs the graph. The run mode and the
    // debug write check never change results when the declarations are right (the checks prove them); both come from
    // BattleConfig::settings (BattleSettings), the run mode can be changed later (tests).
public:
    void set_service_mode(tactical::services::RunMode m) { services_.mode = m; }
    void set_service_check(uint32_t every);  // BattleSettings::check
    static uint64_t service_violations_total();  // every battle of the process (tests)
    const tactical::services::ServiceGraph* service_graph() const { return services_.graph.get(); }

private:
    static constexpr uint32_t kSvcParallelGrain = 64;  // units per chunk of a per-unit service loop (wall clock only)
    void build_service_graph();
    uint64_t service_digest(uint32_t component) const;
    using TickContext = BattleServices::TickContext;
    BattleServices services_{cfg_.settings};
    // #128: the draws of service `stream` for `entity` this tick: its counter-based stream (stream_rng(session_seed, frame,
    // stream, entity)) in `own` when that service's bit is on, else the synced `rng`. `stream` is a StreamId value.
    SimRng& svc_rng(uint32_t stream, uint64_t entity, SimRng& rng, SimRng& own) const;
    // --- end SP5 ---
public:
#include "alamo/sim/battle/ai_host.inl"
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

// #1240 (0x42e610 [H]): a build pad as the local player sees it. With something built or under construction on it
// (`occupied`) it is hidden when its type has Hides_When_Built_On; empty, it is hidden from an enemy of its owner
// (relation 1, 0x39a450) when its type has Visible_To_Enemies_When_Empty No - the type default (ctor 0x367100 zeroes
// +0x97 / +0x98 [H]; FoC sets it True on 57 pad types).
bool pad_hidden_from_local(bool occupied, bool hides_when_built_on, bool visible_to_enemies_when_empty, bool enemy);

}  // namespace alamo::sim
