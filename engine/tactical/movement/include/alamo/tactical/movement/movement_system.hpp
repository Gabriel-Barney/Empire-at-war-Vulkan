// S7 MovementSystem - the per-tick entry point the sim host calls (docs/re/MOVEMENT.md).
//
// Host contract (engine/apps SimHost):
//   setup   - land: set_grid(grid_from_map(map)) (+ stamp_map_obstacles), optional set_height_fn;
//             space: space() box / static obstacles (space_from_map). add_unit() per mover
//             (unit_desc_from_type + id / position / yaw), remove_unit() on death / flush.
//   orders  - move() when a MoveToPosition-like command executes (positions already dequantised;
//             flags = the move parameter flags, 0x08 queue = synced random start delay), stop().
//   tick    - tick(frame, synced rng, pf) once per logic frame, then commit(store) writes position
//             and the yaw as the store facing direction (cos yaw, sin yaw, 0) of every unit by
//             ascending object id.
//   CRC     - the battle host (engine/apps/sim campaign_battles.cpp) hashes hash_units into "battle.movement" and
//             hash_speed into "battle.abilities" (TacticalBattle::hash_abilities); the grid, the space occupancy and
//             the fighter cell grids are not in its CRC. register_crc / register_speed_crc register the same hashes
//             (register_crc adds "<name>", "<name>.grid" and "<name>.space") for the tests and stand-alone runs.
//
// Tick order (land):
//   1. region map rebuild when the grid changed ("regions dirty");
//   2. path requests due this frame, planned IN PARALLEL through `pf` (per-request outputs,
//      per-range scratch), committed in ascending unit id;
//   3. collision checks, serial in ascending id (§5.2; ascending id replaces the retail registration
//      list and object-grid order): every unit is checked every FramesPerCollisionCheck frames
//      against the 160 x 160 square of candidates (SpatialTree query, ascending id); a qualifying
//      pair without a collision object gets one (CollisionLayer, collision.hpp: MovingVsMoving /
//      MovingVsStopped / StoppedVsStopped, creation frame recorded);
//      (MOVEMENT §5.2: "Moving" = not suspended and (speed > 0, or a path record on its stack - a planned order
//      path or a collision-owned record on top of it - or turning in place); no order test, so a unit on a pushed path,
//      a StoppedVsStopped path or a detour is a checker and the moving side);
//   3b. collision driver (TACTICAL_GAPS §6.7; MOVEMENT §5.4.1 / §5.4.2; §5.4.1 "Per-frame driver"):
//      records whose participants are gone or left the layer are dropped; the records that do not take the quota pass
//      (a decided MovingVsMoving, every StoppedVsStopped) are serviced in creation order; the others are sorted ascending
//      by crowd - age ([port] stable by insertion order) and serviced in that order, a record that is not decided yet
//      (state None) only while the DynamicLandComplexityQuota (100 per 5 frames) allows. MovingVsStopped = the decision
//      0x684f90 (Repulsion - also for a short-range unit closing on its target -, the early-arrival cut 0x685e10 with the
//      spare point and the attack-range clause, Path Around 0x5c80e0, a push of the blocker onto a walked path - never
//      of a unit in a hero clash -, the crusher driving on, Try Again Later with a re-decide every 30 frames; no instant
//      displacement) and its per-state service; a record ends by its state only. Path Around (MOVEMENT §1.5.1,
//      path_around.hpp) = a visibility-graph detour from the unit to a rejoin point on its own path - the obstacles are
//      the layer objects' swept rectangles chosen by the relation code, the search runs twice (crossing an obstacle at x
//      DynamicObstacleOverlapPenalty only when the first pass finds no way) - pushed as a record on top of the unit's
//      path stack; the ordered path stays underneath and resumes at the first waypoint line not yet crossed.
//      StoppedVsStopped (§5.4.3) = one of the two walks a path to the first free spot of the ring search around itself
//      (who: 0x687010; Resolving while it holds that path, Try Again Later every 30 frames). MovingVsMoving (s78n t23,
//      §5.4.2 / §5.4.6, every pair) = the chooser 0x67f7b0 (same formation, forced path, Repulse / Speed Slave Only for
//      two Infantry / Bike movers; else overtake -> Pass or Moving With Speed Only, Giant, then by the relation code:
//      Path Around with hold lines, the crusher pair, Moving With Speed Only) and its states, with the synced retry
//      draws of Try Again Later / a failed pass. Each record answers its participants a speed and an "at once" flag,
//      folded per unit before the walk (finished records leave the fold).
//      The layer is hashed (land only);
//   4. walk locomotor step of every unit IN PARALLEL (each unit writes only itself);
//   5. serial commit in ascending id: terrain height, arrivals, candidate tree refit; a failed (blocked) step makes a
//      TerrainCollision record (MOVEMENT §5.4.7: speed 0, decided by the next tick's driver - Path Around
//      kind 3 with the turn in place onto its first leg, else the unit is stopped; no blocked-frame count, no re-plan).
// Tick order (space): 1. space paths planned in parallel against the occupancy snapshot, tracks
//   committed in ascending id; 2. Hermite playback in parallel; 3. serial commit (arrivals become
//   stationary tracks, turn-to-face when a facing was ordered).
// RNG (synced, sim thread): move() - queued orders (0x08): one start delay per unit in the order's unit
// order (no new formation: no ctor draw [M]). cu8j t01 (MOVEMENT §4.6, correcting cu8i): every other move creates its
// formations at the next coordinator update (coordinator_update, retail common tick step 10), not at the order: land
// (§1.6 / §4.2) - one r' = int(0, PathFrameDelay_seed) per staggered seed, then one FormationClass ctor draw int(1, FPS)
// per formation, both in formation order; space (§4.6.4) - one ctor draw per formation of the space composition. The
// ctor's r only sets the next-check timer (+0x1d8 := now + FPS + r: the fighter formations' first check), never a start
// frame. cu8j t02 (§4.7): adopt / stop_and_hold draw one ctor int(1, FPS) at once; a swap to the secondary locomotor
// composes at the next update. The Load_Map-tail pass and the other adopt sites are the host's. tick() (land, OI tactical, §3.5 step 6):
// formation jiggle, two Get_Float(-1, 1) per moving formation member with FormationRaggedness > 0 and
// MaxJiggleDistance > 0, ascending id, before the parallel walk: offset += draw x speed fraction x
// FormationRaggedness, clamped to +-MaxJiggleDistance per axis ([inferred]: k = 1, per axis).
// OI tactical (land): side-error steering for formation members (locomotor WalkExtras); crush (§5.5)
// after the commit - every moving SQUASH unit (ascending id) crushes hostile squashable movers whose
// box overlaps its crusher box (players ascending, then ids): the victim turns to face away and a
// CrushEvent is reported for the host to apply 1,000,000 damage of Squash_Damage_Type ([port]: the
// crusher box is the square of the unit's radius - no CRUSHER bones in the sim; the per-state
// permission 0x397f60 [L] is not modelled); the Path Around obstacle set leaves out the units the mover can crush
// (MOVEMENT §1.5.1 item 3); a crusher takes a MovingVsStopped record with a standing unit it crushes (§5.4.5).
// REMAINING_GAPS §4.2: threat-aware planning. MoveOrder::threat_threshold (Lua Move_To(target, T); 1e18 = off) is kept
// per unit; with set_threat_fn() the space planner runs threat mode (ops 25-32, only for units whose raw Space_Layer
// is 0) and the land region search multiplies its edge costs (§4.2 cost rule). Without a threat fn the threat factor
// is 1 (space: compass moves still replace the normal operator set).
// REMAINING_GAPS §4.3-4.7: special locomotors by UnitDesc::locomotor (special_locomotors.hpp):
//   land  - Bike: the walk step (parallel) plus the 0x20-0x25 states and the lean; Jetpack / Flying / LandBomber: timed
//           paths from the kinematic planner with the land constants (XYExpansionDistanceLand, LandWaitOperatorSpeed-
//           Coefficient, MinObstacleCostLand) against air() (box only: flyers ignore ground passability [M]), followed by
//           the Hermite playback (the timed follower vf +0x1d8 [M]); their state machines run SERIALLY in ascending id
//           after the parallel walk (the jetpack landing test reads other units, the flying loiter draws). Air units
//           (jetpack while airborne / in flight states, flying, bomber) take no part in land collision or crush.
//           A land bomber reaching its path end is removed and reported by despawned() (the host kills it silently,
//           0x391310 flag 1).
//   space - Fighter (legacy docs/re/FIGHTER_FLYING.md §2-§5, fighter.hpp): reactive steering, SERIAL in ascending id after the parallel
//           playback of the other ships (the states read other fighters, lock them and edit the cell grids): pitch fold,
//           squadron grid bookkeeping, then Moving 0x1B (waypoint pass test + follow; the planned path gives only
//           waypoint positions), Idle 0x1C (solo: brake and level; squadron: leader orbit radius 60 around the parking
//           point, members on their slot), Directed_Combat 0x1E (target resolution / retarget, approach, attack run
//           pass / break-off, dogfight with cell travel, provocation and the 300-frame lock), Dead_Stop 0x1F
//           (fighter_dead_stop). Each fighter's occupancy track is its current position (stationary), re-set every
//           frame [port]. Squadrons (set_fighter_squad), targets (set_fighter_target; set_attack_target does not drive
//           fighters), XML values (set_fighter_params) and the avoidance hook (set_fighter_avoid_fn) come from
//           the host. The fighter cell grids are built from the playable box at the first space tick with a fighter;
//           their membership is hashed into "<name>.space", the fighter state into "<name>" (both only once fighters
//           exist). No draws.
//   multi - S7 t06 / t14, Uses_Multiple_Locomotors (MOVEMENT §3.1.1, 0x3a9910; land only): UnitDesc::locomotor is the
//           ACTIVE locomotor. use_secondary_locomotor(id, true) (the JET_PACK ability's call, 0x3a38d0) or a move with
//           MoveOrder::switch_locomotor (the MoveToPosition 1-bit, §6.2; no FoC sender sets it) swaps a unit whose type
//           has a JETPACK_LOCOMOTOR Secondary_Locomotor_Name to it. Before the swap the unit's current order is
//           re-issued to it alone (goal / facing / threat kept, formation dropped, re-planned; [port] no stagger draw)
//           or, without an order, it holds its position; the jetpack starts in pack state 0 (None), so with no order it
//           reverts one service later. The swap back runs in the jetpack's state 0x16 (every service in it): in the
//           same service when 0x16 is reached from 0x13 with no current path or from the landing (0x14), one service
//           later from None or from a 0x13 frame that left position and yaw unchanged ([port] not while a re-plan is
//           pending, need_path). It keeps the order (goal, facing, formation; the walk re-plans a land path to a kept
//           goal [port]) and starts the primary stopped (Walk 0x16) on the terrain. Alternate_Max_Speed / _Rate_Of_Turn
//           apply only to the jetpack in its airborne kind (0 / 0x0F..0x13): the timed path request and the formation
//           speed (loco_max_speed / loco_turn_rate; UnitView::max_speed); the take-off turn 0x10, the landing 0x14 and
//           0x16 use Max_Speed / Max_Rate_Of_Turn. In the same kind the unit is in the Corvette tracking layer
//           (object_tracking_layer), so the flying clearance query (clearance_query) lifts flyers over it. The host
//           suspends TARGETING / WEAPON / SPECIAL_WEAPON while UnitView::secondary_locomotor is set (§3.1.1 step 6).
//           No draws.
// RNG: FLYING loiter re-issue - one synced range_float(-90, 90) per re-issue without an attack target (serial,
// ascending id, after the parallel walk). The MovingVsMoving retry draws - one synced range_int(0, 15) when a
// record goes to Try Again Later (0x680c00) and each time the retry frame of state 10 / 12 passes, in the collision
// driver's service order (serial). No other new draws.
// Orders (MOVEMENT §4.3.1): a land move order without flag 0x20 and without an object goal runs the destination
// check 0x439360 once, at the order - each formation's goal is moved to the first centre whose rectangle is passable, clear
// of the order's other formations and not blocked by units that stand there or are heading there (more than 15 % of its
// area); the order is never refused. A single unit ordered onto its own footprint does not move (the plan's shortcut).
// PROVISIONAL: corridor squeeze
// (corridor.hpp) is a stand-alone pass: the port's formation members path individually (no shared formation path).
// The jiggle draws skip special air units.
#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "alamo/tactical/engagement.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/core/sim_crc_fwd.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/movement/collision.hpp"
#include "alamo/tactical/movement/fighter.hpp"
#include "alamo/tactical/movement/formation.hpp"
#include "alamo/tactical/movement/land_path.hpp"
#include "alamo/tactical/movement/locomotor.hpp"
#include "alamo/tactical/movement/movement_types.hpp"
#include "alamo/tactical/movement/path_around.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/tactical/movement/space_path.hpp"
#include "alamo/tactical/movement/stable_rows.hpp"
#include "alamo/tactical/movement/unit_params.hpp"
#include "alamo/tactical/movement/unit_view.hpp"
#include "alamo/tactical/spatial_tree.hpp"

namespace alamo::objects {
class ObjectStore;
}

namespace alamo::tactical::movement {

// s78n t14 (FIGHTER_FLYING §7.2 Dartboard step 3, 0x241820 / 0x241830): the radical inverse of `index` in `base` (f = 0,
// b_k = (float)b; while i != 0 { f += (float)(i % b) / b_k; i /= b; b_k *= (float)b }). 0 for index 0.
float team_radical_inverse(uint32_t index, uint32_t base);

class MovementSystem {
public:
    explicit MovementSystem(MovementConfig cfg = {});

    MoveMode mode() const { return cfg_.mode; }
    const MovementConstants& constants() const { return cfg_.constants; }
    // Object_Max_Speed_Multiplier_Land / _Space of the configured mode (read-only: the directed sweep's expected speed).
    float speed_multiplier() const { return mode_mult(); }
    const MovementClassTable& classes() const { return cfg_.classes; }

    // ---- land world
    void set_grid(PassabilityGrid grid, const ParallelFor& pf = serial_for);  // pf: the region build
    // #109: the grid with its region map built elsewhere (RegionMap::build(grid, masks)). Adopted when `masks` are this
    // world's classes().distinct_masks() and the map is of this grid version; otherwise built here as set_grid does.
    void set_grid(PassabilityGrid grid, RegionMap regions, std::span<const uint32_t> masks, const ParallelFor& pf = serial_for);
    PassabilityGrid& grid() { return grid_; }  // stamping / unstamping; regions rebuild next tick
    const PassabilityGrid& grid() const { return grid_; }
    const RegionMap& regions() const { return regions_; }
    void rebuild_regions_if_dirty(const ParallelFor& pf = serial_for);
    using HeightFn = std::function<float(float x, float y)>;  // const and thread-safe
    void set_height_fn(HeightFn fn) { height_ = std::move(fn); }
    // trn1 t03 (MOVEMENT §3.6): the map's water plane for the land conform (a Water-class unit stands on it where it lies
    // above the ground). Unset / has = false: no water. Not saved (setup, like the height function).
    void set_water_plane(bool has, float height) {
        water_ = has;
        water_height_ = height;
    }

    // ---- space world
    SpaceOccupancy& space() { return space_; }
    const SpaceOccupancy& space() const { return space_; }

    // ---- units
    bool add_unit(const UnitDesc& d);
    bool remove_unit(ObjectId id);
    bool has_unit(ObjectId id) const { return find(id) >= 0; }
    std::vector<ObjectId> unit_ids() const;
    UnitView view(ObjectId id) const;
    float speed_of(ObjectId id) const;  // view(id).speed (0 for an unknown id)
    LocomotorKind locomotor_of(ObjectId id) const {  // view(id).locomotor
        const int32_t i = find(id);
        return i < 0 ? LocomotorKind::Default : columns_.locomotor[static_cast<size_t>(i)];
    }
    bool has_goal_of(ObjectId id) const;  // view(id).has_goal (false for an unknown id)
    // Drawn attitude (read-only; FIGHTER_FLYING §1.1 O = (roll, pitch, yaw), degrees): space fighters - the fighter
    // orientation's roll and pitch (wrap180; may exceed +-90 between pitch folds); land flyers - the roll (lean) and
    // pitch of the flying locomotor; bikes - the lean as roll (pitch 0); every other unit 0 / 0. Roll is right-handed
    // about the forward axis (a left turn banks negative), positive pitch is nose down; both apply to the level frame
    // of the yaw (the store facing), pitch first. False (both 0) when the unit is unknown.
    bool attitude(ObjectId id, float& roll_deg, float& pitch_deg) const;
    std::span<const V2> land_path(ObjectId id) const;            // remaining + travelled points
    // mov3 t03 (test accessor): the rejoin goals rejoin_search offers for unit `id` with clearance D (the generator of
    // a kind-3 Path Around, on around_base's path) - each goal's point and its source (0 = (a) along the path, 1 = (b) past
    // the end, 2 = (c) the ring), in order. Every goal is answered kRejoinNext, except the `fail_at`-th (1-based; 0 never),
    // which is answered kRejoinFail and ends the call. `forced` (0 none): the forced object of a flag-1 Path Around (mov3
    // t06, an obstacle to every goal spot, before the relation test). Not hashed, changes nothing.
    struct RejoinGoal {
        V2 q;
        uint8_t src = 0;
    };
    std::vector<RejoinGoal> rejoin_goals(ObjectId id, float d, uint32_t fail_at = 0, ObjectId forced = 0) const;
    // mov3 t06 (test accessor): squad container `id`, moving, coasts in End Move from its next walk (0x14 with no
    // top path, as brake_to_stop leaves it); with spent_push a push record walked to its end is left on its stack
    // (pushed, a 2-point kind-1 push path ending where it stands, push_next past its end, no owner) - the state a push
    // that ran out during the coast leaves, which public orders cannot set up. False (nothing changed) when `id` is not a
    // moving squad container. Test only.
    bool debug_coast(ObjectId id, bool spent_push);
    std::span<const SpaceWaypoint> space_path(ObjectId id) const;
    uint32_t mask_of(ObjectId id) const;

#include "alamo/tactical/movement/movement_system/orders.inl"
#include "alamo/tactical/movement/movement_system/deploy.inl"
#include "alamo/tactical/movement/movement_system/special_motion.inl"
#include "alamo/tactical/movement/movement_system/fighters.inl"
    // ---- tick
    void tick(uint32_t frame, SimRng& rng, const ParallelFor& pf = serial_for);
    // the land tick's stages after the walk, as named stages run in list order (tick_land walks
    // land_tail_stages(); each pass serial, ascending id). The order is the table in docs/re/MOVEMENT.md §3.3 ("Port land
    // tick: the stages after the walk"), which alamo_tactical_movement_tests checks against this list: a reorder changes
    // both. anm1 t03 (0x61fc30 [H]): the arrival pop's 0x16 ends the frame, so deploy before commit gives retail's
    // deploy-at-stop tick (the frame after the arrival).
    enum class LandStage : uint8_t { Special, Deploy, Turrets, Commit, Crush, Despawn, Count };
    struct LandStageInfo {
        LandStage stage;
        const char* name;      // the docs/re table's `stage` column
        const char* function;  // the docs/re table's `port function` column
    };
    static std::span<const LandStageInfo> land_tail_stages();
    void commit(objects::ObjectStore& store) const;
    const MovementStats& stats() const { return stats_; }
    // cmb2 t03 (BKR2 Q7 item 6 [H]): the movers whose land attack plan failed (0x41c1a0 returned 0) in the move() calls since
    // the host last cleared the list. Transient (not saved): the host clears it before an attack order and reads it after.
    void clear_attack_plan_failures() { attack_failed_.clear(); }
    bool attack_plan_failed(ObjectId id) const {
        return std::find(attack_failed_.begin(), attack_failed_.end(), id) != attack_failed_.end();
    }
    const CollisionLayer& collisions() const { return coll_; }  // land: live collision objects, last driver order

    // ---- S10-int: effective-speed factor from the host (MOVEMENT.md 3.4: Mod_Multiplier Speed x
    // Engines_Disabled_Speed_Modifier x (1 + modifier list 5); 0 while immobilised). Scales max speed and
    // acceleration / deceleration (land) and the space path playback rate ([port]: a slowed ship lags its
    // reserved occupancy track). Default 1 = unchanged behaviour (bit-identical). Not part of hash_units (so
    // existing goldens keep their bytes): hash_speed holds it (the battle host's "battle.abilities"; register_speed_crc
    // for the tests and stand-alone runs).
    bool set_speed_factor(ObjectId id, float factor);
    float speed_factor(ObjectId id) const;
    // OI abilities (TACTICAL_GAPS 2.3.2 Berserker): locomotor speed override +0x2a0 with its flag +0x29c. While set
    // (`speed` >= 0) it replaces UnitDesc::max_speed as the base max speed; [port] the mode multiplier and the speed
    // factor still apply. `speed` < 0 clears it. Hashed by hash_speed only while set (format unchanged otherwise).
    bool set_speed_override(ObjectId id, float speed);
    float speed_override(ObjectId id) const;  // -1 = none
    // s78k t03 (MOVEMENT §3.4 / §3.7, FIGHTER_FLYING §4.11 item 4, TACTICAL_COMBAT §4.4): the unit's TEAM container `team`
    // (-1 = none) and that container's speed factor (its Mod_Multiplier SPEED, the squad value). A team's locomotor runs
    // at the container's effective max speed: the minimum raw Max_Speed of the team's units x the mode multiplier x
    // `container_factor` (0x370f00 with the 0x4049e0 cap). [port] There is no container mover, so on land every Walk
    // member (not a jetpack in its airborne kind: 0x371060 has no team cap) walks at most at that speed, formation move
    // or not; in space a squadron's formation speed (0x41b2a0) is that value. Transient: the host sets it every tick
    // before tick() (not saved, not hashed); default -1 / 1 = no team.
    // s78l t01 (MOVEMENT §3.4 "Team cap, exact" / "Full team formula", TACTICAL_COMBAT §4.4 "Team move speed"): the team
    // speed is min(container Max_Speed, min over the members of their raw Max_Speed) x the mode multiplier x
    // `container_factor` (the host's product of the container's chain: team_mod_multiplier SPEED, fleeing, ...).
    // `container_max_speed` = the container type's raw Max_Speed (< 0: unknown, the members' minimum alone). A land team
    // member walks AT that speed: its own speed factor / Mod_Multiplier does not enter (no double count); only a member
    // with speed factor 0 (stunned: its locomotor is suspended) stays put.
    // s78n review: the team link, factor, raw container Max_Speed and the team cap of the last land tick are saved
    // (version 14), so a move ordered before the first tick after a load (host commands run before the host's set_team
    // calls) reads the same team speed as in the saving run. Still not hashed.
    bool set_team(ObjectId id, ObjectId team, float container_factor, float container_max_speed = -1.0f);
#include "alamo/tactical/movement/movement_system/land_teams.inl"
#include "alamo/tactical/movement/movement_system/collision.inl"
    // ---- CRC (see "CRC" in the host contract at the top)
    void hash_units(StateHasher& h) const;
    void register_crc(CrcRegistry& registry, const std::string& name) const;  // tests / stand-alone runs

    // ---- N1 stage 2 save / load (contract: alamo/core/save_file.hpp; src/movement_save.cpp) ----
    // The loader builds the battle the same way first: MovementSystem(same MovementConfig), set_grid(grid_from_map) +
    // the same map stamps, the same space / air boxes and static entries, every hook (set_height_fn, set_engagement,
    // set_threat_fn, set_anim_length_fn, set_flying_hooks, set_fighter_avoid_fn, set_fighter_formation_hooks,
    // set_scatters_fn); then read() replaces ALL mutable state, so no host call is needed after it (no relink:
    // cross-references are object ids, hooks are not touched). One host input is not saved: set_pair_gate (a unit's
    // garrison host while it walks in, and "hidden") is unset by read(). The host sets it again right after read() (s78n
    // t18 review: move() drops orders for hidden units, so it must hold before the first command, not only before the
    // next tick()), from the same state it sets it from on every tick.
    // Units added by the rebuild are replaced by the saved ones (read() is not additive).
    // Layout: u32 version, u8 mode (must equal mode()), then sections (u32 length + bytes):
    //   grid    PassabilityGrid::write (stamps + version; the map-derived part is checked by digest, not restored)
    //   bool regions built; the RegionMap and the unit mask slots are REBUILT from the restored grid (a pure function
    //           of the effective values; every reader calls rebuild_regions_if_dirty() first, so the loaded map equals
    //           the one the saving run reads next)
    //   space / air   SpaceOccupancy::write (statics, tracks, box, window)
    //   tree    the land collision SpatialTree as its entry set (SpatialTree::write: rebuilt on load; its queries are
    //           shape-independent)
    //   u32 quota, f32 map floor, MovementStats, units (ascending id, every Unit field: UnitDesc incl. the type name,
    //   locomotor params, land motion + path, goal / order state, collision timers, space waypoints / playback / turn,
    //   speed factor / override / lag, jiggle, threat, special motion + params, the multi-locomotor primary kind and
    //   active flag (version 2), fighter state + params), the collision
    //   layer, this tick's crush / despawn / fighter events (the host may read them after a load; crush and despawn
    //   are hashed), the squadrons (ascending id), the fighter cell grids, this tick's fighter events and the fighter
    //   formations (version 10: ascending key, each block stack bottom first), the pending compositions and
    //   the last serial (version 13).
    // Not saved: MovementConfig (definitions), the hooks, the query scratch. read() returns false and leaves the system
    // unchanged on a version / mode / map mismatch, an invalid value (enum, order, count) or truncated data.
    // HyperspaceDepartures / EngineControl (hyperspace.hpp) have their own write / read for the battle host.
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);

private:
#include "alamo/tactical/movement/movement_system/unit.inl"
    // a container's state at the start of the land tick, read by its steering members (tick_land).
    struct TeamSnap {
        V2 pos;
        float z = 0.0f;  // the recovery brake distance is 3-D with the slot point at the container's height (§7.3)
        float yaw = 0.0f;
        float speed = 0.0f;
        LocoState state = LocoState::WalkStopped;
        bool has_goal = false;
        bool laid_out = false;  // the recovery decision needs the laid-out flag and no target
        bool has_target = false;
        bool fleeing = false;  // s78n t14 part B: the container's current path is a crush-flee push (0x39a5b0)
        uint32_t rec_begin = 0, rec_end = 0;  // s78n t14 part B: its collision objects in the tick's SteerRec list
    };
    // s78n t14 part B (FIGHTER_FLYING §7.5): one collision object of a participant (key: a squad container for its
    // members, a Walk unit for itself), as the steering vector 0x509810 reads it: weight (vf +0x30), whether it gives a
    // vector on that side (vf +0x38) and the other participant (units_ index).
    struct SteerRec {
        ObjectId container = -1;
        float w = 0.0f;
        bool vec = false;
        uint32_t other = 0;
    };
    void team_steer_recs(std::vector<SteerRec>& out) const;  // every participant's objects, by key, list order kept
    // s78n t18 review: a unit's position and height as the steering vector reads the OTHER units - the land tick's
    // start-of-tick snapshot (the parallel walk moves them), by units_ index.
    struct SteerPos {
        V2 pos;
        float z = 0.0f;
        float yaw = 0.0f;  // s78n t26 closing review: the start-of-tick yaw (a formation mate's footprint, 0x5c71a0)
    };
    // 0x509810 for member `a` at `pa` (speed / max speed for the 0x5c6d40 ratio), `pos` = the snapshot by units_ index.
    V2 member_avoid(const Unit& a, V2 pa, float speed, float vmax, V2 dir, std::span<const SteerRec> recs,
                    std::span<const SteerPos> pos) const;
    V2 member_side_steps(const Unit& a, V2 pa, V2 dir, uint32_t other, std::span<const SteerPos> pos) const;  // 0x5c6d40 sum
    // 0x397780: sqrt(HX^2 + HY^2) of the joint slot box for a squad container, the soft footprint radius for any other unit
    float steer_radius(const Unit& u) const;
    // s78n t14 (FIGHTER_FLYING §7.2): Rows 0x5ac970 / Dartboard 0x5ac2a0 on the container's steering members (no flag test).
    bool lay_out_rows(const Unit& k, V2 dir, std::vector<std::pair<Unit*, V2>>& out);
    bool lay_out_dartboard(const Unit& k, V2 dir, uint32_t frame, std::vector<std::pair<Unit*, V2>>& out);
    void team_relay_pass(uint32_t frame);  // the re-lays of this tick (serial, ascending id)
    WalkResult team_walk(Unit& u, uint32_t frame) const;  // one frame of a squad container's walk (land_team.cpp)
    float team_rate(const Unit& k) const;  // the container's rate 0x5ab540 (0 = none; land_team.cpp)
    ObjectId order_id(ObjectId id) const;  // a steering member's container, else id
    // one member frame (writes only u); s78n t14 part B: + the tick's steering records and start positions
    void steer_member(Unit& u, const TeamSnap& k, std::span<const SteerRec> recs, std::span<const SteerPos> pos0) const;
    // cu8j t01 (MOVEMENT §4.6): an order's formations waiting for the coordinator update (creation order). Land: `forms`
    // = the split's formations, seed first; space: forms[0] = the order's units in order and `offsets` their start
    // offsets. `moves` false: fighter_new_order (nobody moves: draws and fighter timers only).
    struct PendingComposition {
        uint32_t serial = 0;
        bool space = false;
        bool moves = true;
        V2 goal;
        std::vector<std::vector<ObjectId>> forms;
        std::vector<uint32_t> offsets;
    };
    uint32_t compose_register(bool space, bool moves, V2 goal);  // a new PendingComposition (pending_.back()); its serial
    void compose_land(const PendingComposition& pc, uint32_t frame, uint64_t global_frame, SimRng& rng);
    bool compose_space(const PendingComposition& pc, uint32_t frame, SimRng& rng);  // false: stopped, retry next update
    bool is_air(const Unit& u) const;           // land Jetpack / Flying / LandBomber
    float air_plan_speed(const Unit& u) const;  // an air plan's speed: the formation speed capped by the max speed
    void fill_air_request(const Unit& u, uint32_t frame, SpaceRequest& q) const;  // plan_land's request (no threat)
    static void special_idle(Unit& u);          // §4.3-4.7: the idle state of the active special locomotor
    bool swap_locomotor(Unit& u, bool secondary);  // S7 t06 / t14 (0x3a9910)
    // S8 t11 (deploy_system.cpp): clip data, clip position, clip start, the per-tick deploy pass, the state change.
    struct DeployClip {
        float count = 0.0f;  // frame count (0: no clip data)
        float step = 1.0f;   // clip frames per sim frame (fps / 30 x Deployment_Anim_Rate)
    };
    DeployClip deploy_clip(const Unit& u, int32_t anim) const;
    float deploy_clip_pos(const Unit& u, uint32_t frame) const;
    bool turret_at_rest(const Unit& u) const;  // 0x386170 (or the test override)
    // S8 t24 (deploy_system.cpp): the rest angle R, the forced recentre 0x6319d0, the per-frame TURRET pass.
    const float* turret_rest_angle(const Unit& u) const;
    static void turret_recentre(Unit& u, const float* rest);
    void tick_turrets(uint32_t frame);
    void deploy_start_clip(Unit& u, int32_t anim, float pos0, uint32_t frame);
    void deploy_begin_clip(Unit& u, int32_t anim, uint32_t frame);  // start `anim`, reversing the current clip
    void deploy_set(Unit& u, LocoState to, bool finished);
    // s78n t26.1 (deploy_system.cpp): D(x) = 0x39a390, the auto-deployer test 0x39a320(x, 1), the cap test 0x3ac100, the
    // path start 0x61e570, the idle 0x16 rules and the 3-D length of a land path (the stored waypoint heights -
    // z0 on the first point, z1 on the last, 0 on every other; MOVEMENT §3.5.2 "waypoint z").
    static bool deployed_d(const Unit& u) { return u.d.deploys && (u.walk_deployed || u.deploy == LocoState::WalkDeployed); }
    static bool auto_deployer(const Unit& u) { return u.d.auto_deploys && u.d.deploys; }
    void deploy_cap_unit(Unit& u, float d, uint32_t frame);
    void deploy_path_start(Unit& u, float remaining, uint32_t frame);
    static float path_length_3d(std::span<const V2> path, float z0 = 0.0f, float z1 = 0.0f);
    bool deploy_walks(const Unit& u) const;  // a 0x19 unit with M > 0 walks a path it holds (the 0x19 branch)
    void walk_out_done(Unit& u);  // the move finished - the garrison-host gate ends (reported when set)
    static bool deploy_immobile(const Unit& x);  // deployed / deploying with M <= 0 (push, StoppedVsStopped)
    static bool deploy_branch(Unit& u);          // Walk 0x19 with a path: start walking deployed (true = the frame ends)
    bool deploy_gate_holds(const Unit& u) const;  // the plan's gate (every member a deployed / deploying manual deployer)
    void plan_deploy_cap(Unit& u, uint32_t frame, float d = -1.0f);  // the plan's cap test for an auto-deployer (d < 0: own path)
    // s78n t26.3 (MOVEMENT §3.5.2 D): the corner-speed pass 0x5070b0 on a new land order path (u.m.frac); serial.
    void corner_pass(Unit& u);
    void tick_deploy(uint32_t frame);
    void hash_deploy(StateHasher& h) const;
    void hash_turrets(StateHasher& h) const;  // S8 t24
    // S7 t14 (§3.1.1): JetPack vf74 / vf75 - Alternate_Max_Speed / _Rate_Of_Turn (mode multiplier, speed factor /
    // override as for Max_Speed) while the active jetpack is in its airborne kind, else lp.max_speed / lp.turn_rate.
    bool jet_alternates(const Unit& u) const;
    float loco_max_speed(const Unit& u) const;
    // Object_Max_Speed_Multiplier_Land / _Space by the configured mode.
    float mode_mult() const {
        return cfg_.mode == MoveMode::Land ? cfg_.constants.land_speed_multiplier : cfg_.constants.space_speed_multiplier;
    }
    // raw Max_Speed x the mode multiplier (0x4049e0 operand), capped by the container's Max_Speed x
    // the mode multiplier when set_team gave one.
    float team_base_speed(const Unit& u) const;
    void team_caps();                            // Unit::team_cap of every land unit (serial, units_ order)
    void team_speed_steps();  // Unit::team_accel / straggle of every squad container (serial, after team_caps)
    void land_arrival_turn(Unit& u) const;       // MOVEMENT §3.5.1 state 0x15 test on arrival
    // the arrival turn states 0x0F / 0x10 / 0x11 / 0x15 of one frame (serial), the clip helpers, the reset.
    void arrival_turn_frame(Unit& u, uint32_t frame) const;
    bool turn_clip_data(const Unit& u, int32_t anim, DeployClip& c) const;
    bool turn_clip_near_end(const Unit& u, uint32_t frame) const;  // 0x39a180 on the turn's current clip
    bool turn_clip_play(Unit& u, int32_t anim, float speed, float blend, uint32_t frame) const;
    float turn_clip_speed(const Unit& u) const;  // 0x3736a0
    float stopped_rate(const Unit& u) const;     // 0x374310 at speed 0: Stopped_Rate_Of_Turn, else R
    static void arrival_reset(Unit& u);
    static void arrival_turn_rest(Unit& u);  // bkm3 review: an early arrival turns from rest (speed 0)
    // s78n t26.2 / t26.4 (MOVEMENT §3.5.2 A, §5.4.1 "How Walk combines"): the wanted yaw of a start turn in place - the
    // wanted direction 0x61d570 of the top path (segment direction + lane term + collision vector, walk_wanted_dir with
    // the walk's extras `x`); false: nothing left to walk.
    bool start_turn_want(const Unit& u, uint32_t frame, const WalkExtras& x, float& want) const;
    // s78n t26.4 (MOVEMENT §3.5.2 G): the path set's "started" byte - a Walk unit moving in 0x12 - 0x14 keeps its state and
    // speed and starts the new path (0x410170 "aligned") when waypoint 0's speed fraction is > 0 and the first leg's
    // heading is within R or Close_Enough_Angle_For_Move_Start of its facing; else the path is not started (a moving unit
    // coasts to a stop in End Move, a standing one starts it at its walk's 0x16).
    void set_path_started(Unit& u) const;
    // s78n t26.2 (MOVEMENT §3.5.1 "Arrival turn, details" item 2): the arrival threshold's "current waypoint cap 0" - the
    // speed fraction of the top path's waypoint behind the unit (path +0x60).
    static bool cap_zero(const Unit& u);
    // s78n t26.2 (MOVEMENT §3.5.2 A): a walk whose start rule failed (WalkResult::turn) starts the turn in place 0xF
    // (serial pass, with the arrival turn's states); [port] a non-Walk locomotor (Bike) keeps the plain turn by its rate.
    static void start_turn_mark(Unit& u, const WalkResult& r);
    // s78n t26.2 (MOVEMENT §5.3 "What Moving is", vf +0x1b0 0x42cd30): turning in place (Walk states 0xF / 0x10 / 0x11 -
    // a start turn, an arrival turn - or a container's turn in place).
    static bool locomotor_moving(const Unit& u);  // #510: vf +0x1a8 0x42cc60 (unit_moving without the in-place turn)
    static bool in_place_turn(const Unit& u) {
        return u.aturn != LocoState::None || u.fturn || u.m.state == LocoState::WalkStartTurn ||
               u.m.state == LocoState::WalkTurning || u.m.state == LocoState::WalkEndTurn;
    }
    // s78l t02 c (MOVEMENT §6.1 "Forced-path destination check and fallback"): the 0x440f90 ring search around `d`.
    bool forced_spot(const Unit& u, V2 d, V2& out) const;
    float land_wanted_yaw(const Unit& u) const;  // the final facing through Movement_Directions_Count
    float loco_turn_rate(const Unit& u) const;
    bool ground_collider(const Unit& u) const;  // takes part in land collision / crush
    // s78n t18 (MOVEMENT §5.3.2, FIGHTER_FLYING §7.8 item 1): an object of tracking layer 0x10 - a registered mover on the
    // Land layer that is not hidden: squad containers yes, their members never. Every collision candidate, crowd count,
    // occupancy and dynamic-repath query reads this.
    bool land_layer_object(const Unit& u) const;
    // The footprint rectangle 0x38de80 (MOVEMENT §5.3.1): half extents 0x396850 (a squad container: its joint slot box;
    // the deployed pair while deploying / deployed when the deployed X is set; else the hard extents, [port] a
    // circle of the soft radius when the type has none: FootRect::round), its bounding radius 0x3969f0 and the rectangle
    // at the unit's position and yaw ([port] no hard-extent offsets).
    bool deployed_extents(const Unit& u) const {  // the switch of 0x396850 / 0x396b70: Walk state 0x18 or 0x19
        return u.deploy == LocoState::WalkDeploying || u.deploy == LocoState::WalkDeployed;
    }
    V2 foot_half(const Unit& u) const;
    bool foot_boxed(const Unit& u) const;  // a rectangle (else the [port] circle of the soft radius)
    float foot_radius(const Unit& u) const;
    FootRect foot_of(const Unit& u) const;
    FootRect foot_at(const Unit& u, V2 p) const;  // the same rectangle placed at `p`
    FootRect foot_at(const Unit& u, V2 p, float yaw) const;  // ... and turned to `yaw`
    float tree_half(const Unit& u) const;  // the collision tree's half box: covers the footprint and the soft radius
    // Box query 0x5d7a00 on layer 0x10: the layer objects whose record box (centre +- its footprint radius) overlaps the
    // box centre +- half (strict), ascending id (units_ index).
    void layer_box_query(V2 centre, float half, std::vector<uint32_t>& out) const;
    void team_box_refresh(Unit& k);  // the joint box of one container from its team entries
    void tick_special(uint32_t frame, SimRng& rng);
    void step_jetpack(Unit& u, uint32_t frame);
    void step_flying(Unit& u, uint32_t frame, SimRng& rng);
    void step_bomber(Unit& u);
    void bike_frame(Unit& u, float yaw0, float v0, bool walked) const;  // v0: the speed before this frame's walk
    SpacePose air_follow(Unit& u, uint32_t frame) const;
    float air_altitude(const Unit& u, uint32_t frame) const;
    float terrain(V2 p) const { return height_ ? height_(p.x, p.y) : 0.0f; }
    void anim_play(Unit& u, int32_t anim, bool loop) const;
    bool land_spot_free(const Unit& u, V2 p) const;
    void on_air_path(Unit& u, uint32_t frame);
    ThreatFn owner_threat(const Unit& u) const;
    void hash_special(StateHasher& h) const;
    // space fighters (movement_system.cpp)
    bool is_fighter(const Unit& u) const { return u.d.locomotor == LocomotorKind::Fighter && cfg_.mode == MoveMode::Space; }
    Unit* unit_ptr(ObjectId id);
    const Unit* unit_ptr(ObjectId id) const;
    std::vector<uint32_t> order_indices(const MoveOrder& order) const;  // the order's units_ indices, deduplicated
    FighterSquad* squad_ptr(ObjectId id);
    FighterSquad* fsquad(const Unit& u) { return u.fs.squad >= 0 ? squad_ptr(u.fs.squad) : nullptr; }
    Unit& fleader(Unit& u);
    FighterKin fkin(const Unit& u) const;
    static F3 fslot(const FighterSquad* c, ObjectId id);
    bool fallied(int32_t a, int32_t b) const { return !hostile(a, b); }
    FighterTarget* ftarget_slot(Unit& u);
    bool ftarget_get(Unit& u, FighterTarget& out);
    struct FTgt {
        ObjectId id = -1;
        bool team = false;
        F3 p;
        float radius = 0.0f;
        bool dying = false, hidden = false;
    };
    FTgt fresolve(const FighterTarget& t);
    FighterCell fcell_of_target(const FTgt& t);
    bool fpath_open(Unit& u);  // F (the container = the leader, else own) has a current path that is not complete
    void freset_path(Unit& u);
    void fleave(FighterCellGrid& g, Unit& u, bool dogfight);
    void tick_fighters(uint32_t frame, const ParallelFor& pf);
    void fighter_squad_estimates();
    void fighter_step(Unit& u, uint32_t frame);
    void f_moving(Unit& u);
    void f_idle(Unit& u);
    void f_combat(Unit& u, uint32_t frame);
    void f_attack_run(Unit& u, const FTgt& t);
    void f_dogfight(Unit& u, const FTgt& t, uint32_t frame);
    void f_dead_stop(Unit& u);
    void f_enter_idle(Unit& u);
    void f_follow(Unit& u, float v_req, float z_goal);
    float f_station_speed(Unit& u, float v, float lo, float hi);
    bool f_avoid(Unit& u, F3& aim, float& tb, float& thb, float& lb);
    void f_avoid_args(Unit& u, F3 p, F3& centre, F3& half, F3& e);  // f_avoid's query from p (box, segment p -> e)
    void f_steer(Unit& u, F3 aim, float v, float& tb, float& thb, float& lb);
    void f_chase(Unit& u, const Unit& x, RelAngles rel, float& tb, float& thb, float& lb);
    static void f_commit(Unit& u) { u.fs.b.p = f3_add(u.fs.b.p, u.fs.b.v); }
    void fighter_removed(ObjectId id);
    void circled_removed(ObjectId id);  // #266: Stop_Circling for every flyer circling `id` (signal 0x28, 0x63b900 [H])
    void fighter_order(Unit& u);
    // fighter formations (fighter_formation.cpp)
    ObjectId fkey(const Unit& u) const { return u.fs.squad >= 0 ? u.fs.squad : u.d.id; }
    FighterFormation* fform_ptr(ObjectId key);
    std::vector<ObjectId> fform_members(ObjectId key);  // fighter units of the formation (team index order)
    bool fform_block_ok(const FighterBlock& b);          // D 1: no fighter inside a squadron; a kind-3 block has an object
    bool fobject_pos(ObjectId id, F3& p);                // a block object's position (mover, squadron box centre, hook)
    bool fblock_goal(const FighterBlock& b, V2& out);    // goal point 0x583680 / 0x583150 (clamped to the playable box)
    bool fform_hidden(ObjectId key, ObjectId object);    // FOW_Object_Hidden for the lead's owner, force 1
    float fform_unit_speed(ObjectId key);                // 0x41b2a0 (min member max speed)
    void fform_waypoint(const MoveOrder& order, std::vector<uint32_t>& idx);  // removes the appended fighters from idx
    // `serial` != 0 - the order composes at the next update, which sets the first check (frame + FPS + r)
    void fform_order(const MoveOrder& order, const std::vector<uint32_t>& idx, uint32_t frame, uint32_t serial);
    void fform_replace(ObjectId key, const FighterBlock& b, uint8_t state, uint32_t next);
    F3 fform_centre(const std::vector<ObjectId>& members);  // L (G 3 / I 9)
    bool fobject_moving(ObjectId id);                       // "G moving" (a current path, not complete)
    FighterCell fobject_cell(ObjectId id);                  // the object's dogfight cell (pack +0x1c4 / +0x1c8)
    float favoid_speed(Unit& u);                            // avoid_speed 0x5ca430
    float fformation_speed(Unit& u);                        // formation_speed_or_max 0x5ca390
    void fform_append(FighterFormation& f, FighterBlock b);  // 0x420f70
    void fform_pop(FighterFormation& f);                     // 0x4105a0
    void fform_stop(std::span<const ObjectId> ids);
    void fform_removed(ObjectId id);
    void fform_lost(FighterFormation& f, size_t block);
    void fform_tick(uint32_t frame, SimRng& rng);
    void fform_plan(FighterFormation& f, uint32_t frame, SimRng& rng);
    void fform_repath(FighterFormation& f, V2 dest, uint32_t frame, SimRng& rng, bool keep_in_range);
    void fform_update(FighterFormation& f, uint32_t frame, SimRng& rng);   // 0x4192b0
    void fform_recheck(FighterFormation& f, uint32_t frame, SimRng& rng);  // 0x410a60
    bool fform_leash(FighterFormation& f);                                  // 0x4165f0
    bool fform_can_hit(FighterFormation& f);                                // 0x40edd0
    float fform_speed_read(Unit& u, bool need_path);  // 0x5ca390 / 0x5ca430: F +0x21c under a guard top, else -1
    void fighter_stop(Unit& u);
    void hash_fighters(StateHasher& h) const;
    // N1 stage 2 (movement_save.cpp)
    static void write_unit(ByteWriter& w, const Unit& u);
    static bool read_unit(ByteReader& r, Unit& u);

    int32_t find(ObjectId id) const;
    void configure(Unit& u) const;
    void tick_land(uint32_t frame, SimRng& rng, const ParallelFor& pf);
    void crush_pass(const std::vector<WalkResult>& res);
    // the land commit stage - the walk results applied (pushed-path pops, the 0x15 arrival, TerrainCollision
    // reports, the walk counters), then conform and the tree update; serial, ascending index
    void land_commit(uint32_t frame, const std::vector<WalkResult>& res);
    bool hostile(int32_t a, int32_t b) const { return eng_->hostile(a, b); }
    // §5.5 victim rule: hostile, and (squashable by a supercrusher and the crusher is one) or squashable.
    // s78n t23 step 0 (t21 review item 7): an object without a locomotor (a death-clone obstacle) neither crushes nor is
    // crushed (a crusher's push kills it instead, §5.4.5 item 2).
    bool crushes(const Unit& c, const Unit& v) const {
        return c.d.crusher && !c.d.no_locomotor && !v.d.no_locomotor && hostile(c.d.owner, v.d.owner) &&
               ((v.d.squashable_by_supercrusher && c.d.supercrusher) || v.d.squashable);
    }
#include "alamo/tactical/movement/movement_system/space_flight.inl"
    void idle_drift_pass(uint32_t frame, SimRng& rng);  // #714: after tick_space, serial, ascending index
    void plan_land(uint32_t frame, const ParallelFor& pf);
    // S7 collision layer (TACTICAL_GAPS §6.7)
    void detect_collisions(uint32_t frame);
    void drive_collisions(uint32_t frame, SimRng& rng);
    void fold_collision_answers();  // 0x509ea0's fold, right before the walk
    void land_candidates(size_t ai, std::vector<uint32_t>& out) const;
    bool mvm_contact(const Unit& a, const Unit& b) const;
    float mvs_contact(const Unit& a, const Unit& b) const;
    float mvs_look_distance(const Unit& a, const Unit& b) const;
    void resolve_collision(CollisionObject& c, bool full, uint32_t frame, SimRng& rng);
    // s78n t14 part B: flee = the path is crush-flee (kind 7); `frame` stamps the blocker's path change; s78n
    // t20: `c` = the record that owns the pushed path
    bool push_aside(const CollisionObject& c, const Unit& a, Unit& b, bool flee, uint32_t frame);
    // s78n t18 (MOVEMENT §5.4.1 / §5.4.2; movement_system.cpp)
    static constexpr uint32_t kNoDetour = 0xFFFFFFFFu;
    static constexpr uint8_t kFormupRecord = 4;  // #715: push_kind of a form-up lead-in (no collision owner, weight 0)
    bool collision_valid(const CollisionObject& c) const;
    // s78n t23 (vf +0x40): the speed a record answers participant a (else b) - a MovingVsMoving record in state 0
    // answers max speed (kInf) whatever it stores
    static float record_answer(const CollisionObject& c, bool for_a);
    // s78n t20 (MOVEMENT §5.2 "What Moving is", vf +0x1a8 / +0x1b0): not suspended and (speed > 0, or a path record on
    // its stack - a collision-owned one or a planned order path - or turning in place). No order test: an order-less
    // unit on a pushed path is Moving. [port] an order whose path is not planned yet (start delay, composition pending)
    // has no path record: not Moving.
    bool unit_moving(const Unit& u) const;
    // s78n t20 (MOVEMENT §1.5.1 item 5, §5.4.3): the collision-owned record on top of the path stack.
    //   claim (vf +0x178 = 0x42cdd0 with the test 0x42c7d0): accepted when the unit has no owner, the same owner, or an
    //     owner of lower weight; `force` (the push, Path Around) releases any owner. A claim by a new owner removes the
    //     unit's collision-owned record (0x559410) and stamps its path change.
    //   push_top (vf +0x190 -> 0x554310): the path becomes the top record, started, owned by `c`.
    //   pop_top (the Walk step 0x620820): the record is dropped; `walked` (its last waypoint was passed): the order path
    //     below resumes past every waypoint line the unit has already crossed, and true is returned when that leaves no
    //     waypoint (the unit has arrived where it stands).
    bool claim(Unit& u, const CollisionObject& c, bool force, uint32_t frame);
    void push_top(Unit& u, std::vector<V2> path, uint8_t kind, bool flee, const CollisionObject& c, uint32_t frame);
    void push_formup(Unit& u, V2 point, uint32_t frame);  // #715
    // s78n t23 (MOVEMENT §5.4.1 "The stamp in full" items 2 - 4, 0x50a020 -> 0x5c7cb0 -> vf +0x78 0x680ef0): a path lands
    // on u - every MovingVsMoving record of u in which u is the held unit (state 1 with u = M, state 4 with u = S) is
    // stamped NOW + 2 (overwritten by a later stamp).
    void stamp_held(const Unit& u, uint32_t frame);
    bool pop_top(Unit& u, bool walked, uint32_t frame);
    bool holds_path(const Unit& u, const CollisionObject& c) const { return u.pushed && u.push_owner == c.seq; }  // vf +0x1c0(id)
    // [port] the path stack as one polyline (stands for "the approximation runs along the path stack"): the top record's
    // remaining points, then the order path from the waypoint it resumes at. pts[next..] remain to be walked.
    struct StackPoly {
        std::span<const V2> pts;
        uint32_t next = 0;
    };
    StackPoly stack_poly(const Unit& u, std::vector<V2>& scratch) const;
    void stack_points(const Unit& u, std::vector<V2>& out) const;  // the unit's position, then the remaining points
    V2 order_goal(const Unit& u) const {
        return cfg_.mode == MoveMode::Space && u.d.locomotor == LocomotorKind::Default ? u.space_plan.asked : u.goal;
    }
    uint32_t space_avoid_mask(const Unit& u, V2 goal) const;  // the SpaceCollisionType bits its path avoids
    V2 type_half(const Unit& u) const;         // 0x371be0: the type's half extents (UnitDesc::type_hx / type_hy)
    SpaceHull path_hull(const Unit& u) const;  // the same for the space path search
    float half_width(const Unit& u) const;     // 0x396b70: the half width across (the deployed Y switch)
    float walk_max_speed(const Unit& u) const;
    V2 wanted_dir(const Unit& u) const;
    float record_cap(const Unit& u) const;
    bool mvs_behind(const Unit& a, const Unit& b) const;
    bool mvm_passed(const Unit& a, const Unit& b) const;
    float slave_speed(const Unit& x, const Unit& y, bool& touch) const;  // 0x67f590: the lane test, then 0x67f130
    float closing_speed(const Unit& x, const Unit& y, bool& touch) const;  // 0x67f130 (touch: the footprints touch)
    // s78n t20 (MOVEMENT §5.4.6 "State 1 slave speed 0x5c69f0"): the formation-follow speed of a unit `s` walking the
    // detour of record `c` - max speed (kInf: no cap), lowered to min(max speed, Vf x L / D) only while s holds c's path,
    // is in a formation of speed Vf > 0 and the path has >= 2 points (L = its length, D = the straight distance from its
    // first to its last point): the formation speed raised by the detour's extra length.
    float follow_speed(const Unit& s, const CollisionObject& c) const;
    // s78n t20 (MOVEMENT §5.4.1 "The impassable-cell rule in full" items 1 - 3, 0x684450): the unit has a locomotor, its
    // top path is not forced and its position fails 0x50e280 for its own class. "Forced" (path +0x5c; no path record:
    // false) = the flag-0x20 order path on top, or [port] the planner's escape leg off a blocked start (the order path's
    // first leg while next < escape_until) and an order still waiting for its plan.
    bool on_blocked_cell(const Unit& u) const;
    // vf +0x140(record id) = 0x5ad320 for Walk and the land team container: the whole path stack is cleared (order /
    // formation path included); the order ends as arrived ([port] the formation's signal 10: the member counts as done).
    // When the path owner is none or `c` (vf +0x170): state 0x16 and speed 0 at once; else brake_to_stop.
    void collision_stop(Unit& u, const CollisionObject& c, uint32_t frame);
    // End Move with no path record left (MOVEMENT §4.3.2 item 6, §5.4.1 impassable-cell item 3, §5.4.4 item 5): a squad
    // container coasts (team_walk's End Move); s78n t26.4 (MOVEMENT §3.5.2 C.1 / C.4): a Walk unit keeps its speed and
    // state - its walk finds no started path, goes to End Move at T = a and coasts along its last frame's displacement
    // to 0x15 (replaces the t20 [port] braking stub record); without a speed or a deceleration it stops at once.
    void brake_to_stop(Unit& u, uint32_t frame);
    // s78n t24 (MOVEMENT §5.4.7): TerrainCollision. terrain_report = the failed-step report 0x509090 (the commit of the land
    // tick, serial, ascending index): speed 0 and a new one-participant record; terrain_service = its decision 0x687ff0
    // (quota pass, state None) and service 0x687ea0.
    void terrain_report(Unit& u, uint32_t frame);
    void terrain_service(CollisionObject& c, bool full, uint32_t frame);
    bool near_path_end(const Unit& a) const { return a.near_end; }  // pack +0x28c
    void refresh_near_end(Unit& u) const;                            // 0x505fe0's +0x28c write
    bool destination_blocked(const Unit& a, const Unit& b) const;
    bool side_step_ok(const Unit& a, const Unit& b, const CollisionObject& self) const;
    // s78n t20 (MOVEMENT §5.4.4): the early-arrival cut 0x685e10(a, b, v); `have_v` / `v` = the spare point of 0x5c6ba0.
    // True: b is at or ahead of the stop point (the record resolves with the "at once" flag). False: nothing changed, or
    // the path was cut and b lies behind the stop point (the decision goes on with the shortened path).
    bool early_arrival(Unit& a, const Unit& b, bool have_v, V2 v, uint32_t frame);
    // s78n t20 batch 1 (MOVEMENT §5.4.4 item 5): 0x684100 - the order path (kind-1 record; false: none) or the top record
    // cut by c with 0x54e780 (cut_points), the index untouched; cut_finished then ends a record left on its last waypoint
    bool cut_order_path(Unit& u, float c, uint32_t frame);
    void cut_top_path(Unit& u, float c, uint32_t frame);
    void cut_finished(Unit& u, uint32_t frame);
    // s78n t20 (MOVEMENT §1.5.1): the Path Around call 0x5c80e0(record, u, o, flag, kind, flags) - a visibility-graph
    // detour from u (a point) to a rejoin point on its own current path, pushed as a record on top of its path stack
    // (kind 4; 7 = a crush-flee path). `o` = the obstacle of the record (null: none), forced into the obstacle set when
    // `flag`; `flags` bit 1 / 2 / 4 as in item 1. False: nothing changed (stack, owner, state).
    // `probe` (0x685490's search): the path found is written there instead of being pushed (no claim, no stamp, no
    // id list, not counted as a dynamic re-path) and `probe_d` replaces the rejoin distance D
    bool path_around(const CollisionObject& c, Unit& u, const Unit* o, bool flag, uint8_t kind, uint8_t flags, uint32_t frame,
                     std::vector<V2>* probe = nullptr, float probe_d = 0.0f);
    bool mvs_path_around(const CollisionObject& c, Unit& a, const Unit& b, uint8_t p, uint32_t frame);  // 0x685920: flags p, then p | 4
    // 0x685490 - a probe Path Around (not pushed) and the first hostile layer object on it, nearest first; true
    // when a's formation was given an attack block on it (formation_attacks_)
    bool mvs_hostile_in_way(const CollisionObject& c, Unit& a, const Unit& b, uint32_t frame);
    // 0x5c6ba0: the first accepted rejoin candidate with D = |a - b| (3-D) + r_a + r_b; no search, no complexity.
    bool spare_point(const Unit& a, const Unit& b, V2& v) const;
    // 0x676c10: the base path of a Path Around / spare point call - the unit's top path record from its current waypoint
    // (`cur`: the start of the segment it walks); a collision-owned top record gets one point 1 unit past its end along
    // the order path's current segment. False: no order path, or no segment left.
    bool around_base(const Unit& u, std::vector<V2>& scratch, std::span<const V2>& base, uint32_t& cur) const;
    // 0x67ad20 / 0x679aa0 / 0x675ed0 (MOVEMENT §5.4.7 "Rejoin candidates of a kind-3 Path Around"): the
    // resumable goal generator - (a) every base path point from progress + D + 2 in steps of 10 to the path end, (b)
    // steps of 10 past the end (a failed path-length test ends (b)), (c) the ring around the end (occupancy and the
    // path-length test only); (a) / (b) candidates pass 0x679aa0. `fn` gets each accepted goal (at most 11) with the
    // order path index to resume at and returns kRejoinNext (the next goal), kRejoinTaken or kRejoinFail (the call
    // fails). True: taken.
    struct Rejoin {
        V2 q;
        uint32_t resume = 0;
        bool on_path = false;
        uint8_t src = 0;  // 0 (a) along the path, 1 (b) past the end, 2 (c) the ring
    };
    static constexpr int kRejoinNext = 0, kRejoinTaken = 1, kRejoinFail = -1;
    // mov2 t08 (legacy docs/re/MOV2_T05_TERRAIN_STOPS.md [H]): the goal loop 0x675ed0's tracker - the tracker rectangles (shape
    // + the request's tracker growth) and unit indices of the window the last failed goal built (0x677340). Unset before
    // the first goal: 0x679aa0 then queries the layer; set, it queries these instead.
    struct RejoinTracker {
        bool set = false;
        std::vector<FootRect> rects;
        std::vector<uint32_t> units;
    };
    // s78o: `forced` = 0x67d580's object argument (a flag-1 Path Around's obstacle): an obstacle for every goal.
    // `trk`: the caller's goal-loop tracker (Path Around), read at each (a) / (b) acceptance; null: the layer every time
    bool rejoin_search(const Unit& u, std::span<const V2> base, uint32_t cur, float d, const std::function<int(const Rejoin&)>& fn,
                       const Unit* forced = nullptr, const RejoinTracker* trk = nullptr) const;
    bool rejoin_accept(const Unit& u, V2 cand, V2 path_end, V2& q, const Unit* forced = nullptr,
                       const RejoinTracker* trk = nullptr) const;
    // mov1 t01 (BKR1_RE_ANSWERS Q1 [H]): 0x505630 - the number of MovingVsMoving records in state 15 (Starved) whose
    // master is u; master_list_partner: o is the slave of one of u's MovingVsMoving records in state 4 (Pass, 0x505e10)
    // or state 15 (0x505630) where u is the master - an obstacle of every Path Around of u (0x67d580's "always" lists)
    uint32_t starved_partner_count(const Unit& u) const;
    bool master_list_partner(const Unit& u, const Unit& o) const;
    // 0x67d580(request, object, 1): the goal-spot obstacle filter of 0x679aa0 (relation mask 0x10)
    bool goal_obstacle(const Unit& u, const Unit& o, const Unit* forced = nullptr) const;
    // 0x67d580 + 0x677650: the obstacle set of a Path Around call among the layer objects around u, ascending id, with
    // their swept boxes; `ids` = their units_ indices.
    void around_obstacles(const Unit& u, const Unit* forced, uint8_t flags, float half, std::vector<AroundObstacle>& out,
                          std::vector<uint32_t>& ids) const;
    // 0x679750(p0, p1); `own_clause` false: the "own record in state 0 / 1 / 4" clause is not taken (the chooser re-runs
    // of MovingVsMoving states 2 and 6)
    uint8_t unit_relation(const Unit& p0, const Unit& p1, bool own_clause = true) const;
    FootRect unit_swept_box(const Unit& o, const Unit& u, uint8_t rel) const;  // 0x677650 of o for the pathing unit u
    bool shares_open_record(const Unit& u, const Unit& o) const;        // an undecided / detouring record of the pair (vf +0x58)
    void mvs_decide(CollisionObject& c, Unit& a, Unit& b, uint32_t frame);
    void mvs_service(CollisionObject& c, Unit& a, Unit& b, bool full, uint32_t frame);
    // s78n t23 (MOVEMENT §5.4.2 / §5.4.6): MovingVsMoving for every pair. The chooser 0x67f7b0 gives the state, the
    // master (0 = a, 1 = b), the set-up mode (0 none, 1 Pass 0x682e80, 2 Path Around 0x683140) and swap_ok; `rerun`: the
    // re-runs of states 2 / 6 (the relation code's own-record clause is false).
    struct MvmChoice {
        CollisionState state = CollisionState::Active;
        uint8_t master = 0;
        uint8_t mode = 0;
        bool swap_ok = true;
    };
    MvmChoice mvm_choose(const CollisionObject& c, const Unit& p0, const Unit& p1, bool rerun) const;
    void mvm_service(CollisionObject& c, Unit& a, Unit& b, bool full, uint32_t frame, SimRng& rng);
    bool mvm_decide(CollisionObject& c, Unit& a, Unit& b, uint32_t frame, SimRng& rng);  // false: no service this frame
    bool mvm_valid(CollisionObject& c, Unit& a, Unit& b, uint32_t frame);              // validity 0x680650
    float form_extent(uint32_t form_id) const;  // 0x41a5c0: the head-on tie-break size
    bool mvm_overtake(const Unit& a, const Unit& b) const;                              // 0x683260(rear a, front b)
    void mvm_fail(CollisionObject& c, uint32_t frame, SimRng& rng);                     // 0x680c00
    bool mvm_pass_setup(CollisionObject& c, Unit& m, const Unit& s, uint32_t frame);  // 0x682e80
    bool mvm_detour(CollisionObject& c, Unit& m, Unit& s, bool flag, uint32_t frame); // 0x683140, one attempt
    bool mvm_early_pop(CollisionObject& c, const Unit& m, Unit& s, uint32_t frame);    // 0x6807e0
    bool mvm_starve(CollisionObject& c, const Unit& m, const Unit& s) const;           // 0x681d30 (true: starved)
    void mvm_swap_slots(Unit& f, Unit& b, uint32_t frame);                             // 0x554660 (state 13)
    V2 mvm_facing(const Unit& u) const;  // the facing, or the wanted facing while turning in place (vf +0x1f8)
    // the last hold tag of u's top path naming `obstacle` that u has not passed yet (index >= its waypoint index)
    const HoldTag* pending_tag(const Unit& u, ObjectId obstacle) const;
    float accel_per_frame(const Unit& u) const;  // 0x372fe0 (<= 0: 0.05)
    void walk_transition_fill(Unit& u) const;     // s78n t26 closing review: Unit::wt from the clip hook
    float walk_decel(const Unit& u, float vmax) const;  // vf +0x2e0 (Walk_Transition: MOVE_ENDONE)
    // s78n t14 part B (0x5c8890): b's owner's faction has Scatters_From_Crushers and b's SPREAD_OUT is off.
    bool scatters(const Unit& b) const { return (!scatters_ || scatters_(b.d.owner)) && !b.spread; }
    // s78n t18 (MOVEMENT §5.3): the garrison-host gate of all three contact tests - either one's garrison host (walking
    // in, entering, or just left) is the other.
    bool pair_gated(const Unit& a, const Unit& b) const {
        return a.gar_host == b.d.id || b.gar_host == a.d.id || a.exit_host == b.d.id || b.exit_host == a.d.id;
    }
    static bool raised(const Unit& u) { return u.hover == 1; }  // the hover gate's "raised" (rising / lowering are not)
    bool svs_overlap(const Unit& a, const Unit& b) const;  // StoppedVsStopped contact 0x686500 (gate + coefficient)
    // The free-position search 0x440f90 around unit b itself (A1_READINGS §40.2): the push's set-up (cone pi / 4, outside
    // radius 0.33) and StoppedVsStopped's (Infantry class pi / 1.0, others 3 pi / 4 / 0.75; MOVEMENT §5.4.3)
    bool push_spot(const Unit& b, V2 dir, float cone, float outside, V2& out) const;
    // s78n t20 (MOVEMENT §5.4.3): StoppedVsStopped 0x687570 / 0x687720 - the service, who moves 0x687010 (0 = a, 1 = b, 2 =
    // nobody), the cost 0x686b20 and the escape direction 0x5c74b0
    void svs_service(CollisionObject& c, Unit& a, Unit& b, uint32_t frame);
    uint8_t svs_pick_mover(const CollisionObject& c, const Unit& p0, const Unit& p1) const;
    float svs_cost(const Unit& x, const Unit& y, V2 d) const;
    V2 svs_escape_dir(const Unit& x, const Unit& o) const;
    static void end_push(Unit& u);
    void update_tree(const Unit& u);
    // trn1 t03 (MOVEMENT §3.6, 0x42bb40): the land terrain conform - returns the ground z (water plane for a Water class)
    // plus the length tilt's lift, and sets u.conform_pitch / conform_roll. Needs height_.
    float conform(Unit& u) const;
    V2 pick_land_slot(const Unit& u, V2 slot, std::vector<uint64_t>& taken) const;
    // s78n t20 (MOVEMENT §4.3.1 items 2 - 4, 0x439360 / 0x43d6a0): the destination check of a land move order, run once
    // at the order ([port] the split and the layout are made at the order, with the positions of the order frame; retail
    // runs it at the coordinator update that follows). One formation of the order: its members (indices into the
    // order's unit list, seed first), centroid, speed, layout forward axis and slots, and the centre its slots are laid
    // around - the ordered destination until the check moves it.
    struct LandForm {
        std::vector<uint32_t> members;
        V2 centroid;
        float speed = 0.0f;
        V2 fwd;
        std::vector<Slot> slots;
        V2 centre;
        bool checked = false;  // s78n t20 F5: the destination check accepted `centre` (its slots take no cell snap)
        // s78n t20 batch 2 (MOVEMENT §4.2 step 2): `centre` is the seed's zone-validated point V != the ordered point -
        // a fresh block carrying only the order's flags (no formation facing, no final facing)
        bool fresh = false;
        uint32_t keep_id = 0;  // an attack re-plan's formation (its units' atk_form; 0 = a new formation id)
        // s78n t26 review round 2 (MOVEMENT §4.3.1 item 7 (c), §4.3.2 item 5: 0x4779e0): the formation's movement class
        // mask - the class with the most mask bits among those inside the intersection of the members' masks
        uint32_t mask = kPassClear;
        // the members' mask intersection and 0x4779e0's class; `mask` is the plan class 0x414720 derives
        // from them for `centre` (shield_free_mask)
        uint32_t inter = ~0u;
        uint32_t best = kPassClear;
        int32_t rank = 0;  // +0x22c / +0x23c from the destination check (0x439360)
    };
    // s78n t26 review round 2 / bkm1 t03: the members' intersection, 0x4779e0's class and 0x414720's plan class for `goal`
    void set_form_mask(const std::vector<uint32_t>& idx, LandForm& lf, V2 goal) const;
    // 0x414720's plan class - `best` (0x4779e0's pick) or, when the goal is zone-connected to the lead
    // for it (or validates) and also for the best class inside `inter` without the Shield bit (0x477b00), that class
    uint32_t shield_free_mask(uint32_t inter, uint32_t best, V2 lead, V2 goal) const;
    uint32_t best_class_within(uint32_t inter, bool& found) const;
    uint32_t plan_mask(const Unit& u) const;  // a single plan: the unit's own class through shield_free_mask
    void destination_check(const MoveOrder& order, const std::vector<uint32_t>& idx, std::vector<LandForm>& forms, V2 group_c);
    // s78n t20 batch 2: `forced` = the forced pass after n = 40 (no try accepted: the last try that reached the object
    // test, or Dn, is taken and true returned)
    bool place_formation(const std::vector<uint32_t>& idx, const LandForm& f, V2 dn, V2 v, V2 axis, bool first, bool several,
                         bool forced, std::vector<FootRect>& taken, V2& centre) const;
    void move_land(const MoveOrder& order, const std::vector<uint32_t>& idx, uint32_t frame,
                   const std::vector<uint32_t>& delays, uint32_t serial, SimRng& rng);
    // ---- s78n t25.2 (attack_approach.cpp; MOVEMENT §4.3.2)
    // The extent of a formation's slot rectangles (slot +- the member's footprint half extents 0x396850) in the frame of
    // `axis` (x along it, y along formation_right(axis)) - the box loop of place_formation; false with no slot.
    bool formation_box(const std::vector<uint32_t>& idx, const LandForm& f, V2 axis, float& x0, float& x1, float& y0,
                       float& y1) const;
    const LandAttackUnit* attack_entry(const MoveOrder& order, ObjectId id) const;
    // The plan's goal and first path (item 6): G zone-validated for the lead (0x50f480; false when that fails), the start
    // (the members' centroid when reachable from the lead by a straight line or a path <= 1.9 x the distance, else the
    // lead's position) and the path start -> G (false: no path).
    bool attack_path(const Unit& lead, uint32_t mask, V2 centroid, V2& g, std::vector<V2>& path) const;
    void attack_slots(const MoveOrder& order, const std::vector<uint32_t>& idx, const std::vector<LandForm>& forms);
    bool arc_slot_test(const MoveOrder& order, const std::vector<uint32_t>& idx, const LandForm& f, float hx, float hy, V2 p) const;
    // #648: the type-2 (air-led) formation's goal at a re-plan, behind MovementConfig::air_formation_approach
    void air_formation_goal(const MoveOrder& order, const std::vector<uint32_t>& idx, const LandForm& f,
                            const std::vector<uint8_t>& kept);
    // `kept` (indexed like idx): the members a re-path leaves on their own path (LandAttack::repath, G 5). `snap`
    // (indexed like idx) = each member as it was before this order's set-up; a failed plan restores it. True: failed.
    bool attack_plan(const MoveOrder& order, const std::vector<uint32_t>& idx, const LandForm& f, uint32_t frame,
                     const std::vector<uint8_t>& kept, std::span<const FormationMember> mem, std::span<const Unit> snap);
    // s78p: each member's copy of the formation path `fpath` (Unit::lane, + Unit::mslot) and its goal :=
    // its stop point lane_end
    // - not for air, forced or `kept` members (indexed like idx) or a member without a goal
    // fz = the stored height of fpath's last point (a slot-leg G; 0 for any other formation path)
    // facing_deg = the order block's facing (kNoFacing: none) - the final-facing rotation (final_formation_facing)
    void set_lanes(const std::vector<uint32_t>& idx, const LandForm& f, std::span<const V2> fpath, const std::vector<uint8_t>& kept,
                   std::span<const FormationMember> mem, float fz = 0.0f, float facing_deg = kNoFacing);
    // u's order path (the top record m.path) is the formation path's copy its plan took (slot_on: every other
    // plan path set clears it). An early-arrival cut (0x54e780) shortens that record and keeps it, so its slot shape and
    // end shift stay (review: a path-end test dropped them after a cut and stacked the members on the cut end).
    static bool slot_walk(const Unit& u) { return u.slot_on && u.m.path.size() >= 2; }
    void move_space(const MoveOrder& order, const std::vector<uint32_t>& idx, uint32_t frame,
                    const std::vector<uint32_t>& delays, uint32_t serial);
    void park_space(Unit& u, uint32_t frame);

    MovementConfig cfg_;
    PassabilityGrid grid_;
    RegionMap regions_;
    bool regions_built_ = false;
    HeightFn height_;
    bool water_ = false;         // set_water_plane
    float water_height_ = 0.0f;
    SpaceOccupancy space_;
    StableRows<Unit> units_;  // ascending id
    // Copies of two fields beside units_ (row i = units_[i]), for a lookup or a pass that skips most units without reading
    // their records. Every change to units_ or to one of these fields updates them.
    struct UnitColumns {
        std::vector<ObjectId> id;              // d.id; find() searches these
        std::vector<LocomotorKind> locomotor;  // d.locomotor (locomotor_of, set_locomotor)
    } columns_;
    // find()'s direct table: units_ index by id for ids in [0, kDirectIds) (-1: none); other ids use columns_.id
    static constexpr ObjectId kDirectIds = 1 << 22;  // limit: guard direct-table ids (16 MiB at most; larger ids still found)
    std::vector<int32_t> slot_by_id_;
    void set_locomotor(Unit& u, LocomotorKind kind);
    void reindex_from(size_t first);  // the direct table's entries of units_[first..] (after an insert or erase there)
    SpatialTree tree_;
    mutable QueryContext qctx_;
    uint32_t quota_used_ = 0;
    CollisionLayer coll_;  // S7: persistent land collision objects (hashed)
    MovementStats stats_;
    std::vector<ObjectId> attack_failed_;  // transient, see attack_plan_failed
    const tactical::EngagementQueries* eng_ = &tactical::no_engagement();  // ref6 t02 (host)
    ScattersFn scatters_;            // s78n t14 part B: Scatters_From_Crushers by owner (host; not saved)
    ModelBoundFn model_bound_;       // the space composition's world boxes (host; not saved)
    std::vector<CrushEvent> crush_;  // OI tactical: this tick
    std::vector<ObjectId> push_kills_;  // s78n t20 batch 1: this tick (saved, hashed while any)
    std::vector<FormationAttack> formation_attacks_;  // this tick (saved, version 34; hashed while any)
    std::vector<ObjectId> deploy_pose_;  // s78n t26.1 review: this tick (not saved, not hashed)
    OwnerThreatFn threat_;           // REMAINING_GAPS §4.2
    AnimLengthFn anim_len_;          // §4.3-4.7
    SpaceOccupancy air_;
    float map_floor_ = -3.0e38f;
    std::vector<ObjectId> despawned_;
    // space fighters
    std::vector<FighterSquad> squads_;  // ascending container id
    // squads_ row by squad id for ids in [0, size) (-1: none); rebuilt wherever squads_ gains, loses or reorders rows
    std::vector<int32_t> squad_row_;
    void reindex_squads();
    FighterCellGrids fgrids_;
    FighterAvoidFn favoid_;
    // tick_fighters: each fighter's avoid query on its state at the pass start, answered in parallel before the serial
    // pass; f_avoid takes an answer only for the bit-identical query (favoid_ is a pure read of the tick's snapshot).
    struct FAvoidMemo {
        F3 c, h, a, b, hit;
        uint8_t ret = 0, valid = 0;
    };
    std::vector<FAvoidMemo> favoid_memo_;  // by units_ index, inside tick_fighters only
    std::vector<FighterEvent> fevents_;  // this tick
    std::vector<FighterFormation> fforms_;  // ascending key
    bool fform_internal_ = false;           // a plan / re-path of the formation tick (keeps the formation)
    std::vector<PendingComposition> pending_;  // creation order (saved, version 13)
    uint32_t pend_serial_ = 0;                 // the last PendingComposition serial (saved)
    // s78n review: steering members parked while outside the system (garrison), ascending member id (saved, version 14;
    // hashed while any exists) - LandTeamSlot reused: (container, team index, member, slot).
    std::vector<LandTeamSlot> parked_;
    // s78n t26.1 review: the Walk deploy state of units inside a garrison (garrison_remove), ascending id
    struct DeployKeep {
        ObjectId id = 0;
        LocoState deploy = LocoState::None;
        bool walk_deployed = false;
        int32_t dclip = -1;
        float dclip_pos = 0.0f;
    };
    std::vector<DeployKeep> deploy_kept_;
    // s78n review: the steering members by (container, team index, member) - derived from units_ (team_ix_rebuild).
    std::vector<LandTeamSlot> team_ix_;
    // every TEAM entry (steering, suspended, absent) by (container, team index, member) - derived from units_
    // and parked_ (team_ix_rebuild).
    std::vector<LandTeamSlot> team_all_;
    void team_ix_rebuild();
    bool remove_impl(ObjectId id);  // remove_unit without dropping a parked record
    void attach_member(Unit& u, ObjectId container, V2 slot, uint32_t tindex);  // set_land_team's per-member part
    void park_record(const Unit& u);  // park_team_member / suspend_team_member: the (member, container, slot, index) record
    bool deferred_compose_ = false;           // the host runs coordinator_update (not saved: host setup)
    uint32_t form_serial_ = 0;                // the last Unit::form_id given (saved, version 18)
    uint32_t coord_serial_ = 0;               // the last Unit::coord_id given (saved, version 34)
    uint32_t cohesion_serial_ = 0;            // [port] #157: the last Unit::cohesion_group given (saved, version 41)
    // [port] #157: this tick's playback advance (frames) of every space unit, before either model flies
    void cohesion_pace(std::vector<float>& advance) const;
    FighterFormationHooks fhooks_;          // s78f t02 (not saved: the loader re-sets them)
    FlyingHooks fly_hooks_;  // FIGHTER_FLYING §6
    // S8 t11
    DeployClipFn deploy_clip_;
    DeployBlockFn deploy_block_;  // TRU1 t03
    TurretRestFn turret_rest_;
    std::vector<DeployEvent> devents_;  // since the last take_deploy_events()
    std::vector<std::pair<ObjectId, ObjectId>> exit_arrivals_;  // since the last take_exit_arrivals()
    std::vector<TurnClipEvent> tevents_;  // since the last take_turn_clip_events()
};

}  // namespace alamo::tactical::movement
