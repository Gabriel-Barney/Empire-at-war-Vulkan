// S8 - CombatSystem: targeting, weapons, projectiles, damage and both modifier systems for one
// tactical battle (legacy docs/re/TACTICAL_COMBAT.md sections 2-4; section 5 only as far as damage routing
// needs it - S9 owns hardpoint systems and abilities).
//
// DATA MODEL
//   * CombatData: read-only type tables the host fills once (unit, hardpoint, projectile, ability
//     descriptors, damage/armor matrix, priority sets). Indices are dense; no strings at run time.
//   * Units: one flat record per combatant, kept sorted by gameplay object id (lookup = binary
//     search, no hash map). The host adds units in id order (ids are never reused) and pushes
//     positions/facings before each tick. Hardpoints are flat sub-records of their unit (HardPoints
//     list order), not separate objects.
//   * Projectiles: a FLAT TABLE, not ObjectStore objects (decision for S8). A projectile is never a
//     target, never in a spatial tree and never collides with other projectiles, so a table with a
//     monotonic serial (the deterministic order key) is enough and avoids the object-store and
//     id-counter cost per shot. Deviation from the original: retail projectiles are GameObjects and
//     consume object ids, which shifts the ids of later-created objects ([M] matters only for
//     bit-parity with retail saves/ids, not for our own determinism).
//   * Modifiers: system A (ModifierSet per unit and per player, modifiers.hpp) with a per-unit cache
//     of the 11 reduced values; system B (Mod_Multiplier) cached per unit per tick.
//
// TICK (tick(frame, trees, rng, pf)) - phase order of this port. Parallel phases write per-index
// outputs only and never draw from the RNG; every synced draw happens in a serial phase, in a fixed
// order, so results are identical for any worker count:
//   A  modifiers   [parallel per unit] purge expired object entries (player sets serially first),
//                  refresh the reduced-value cache and the Mod_Multiplier products (every unit keeps its own;
//                  the squad value is team_mod_multiplier); [serial] team heads and team slots.
//   B  upkeep      [serial] delayed-damage countdowns (queue order); [parallel per unit] shield
//                  regeneration, hull <-> hardpoint 0.2 coupling.
//   C  gather      [parallel per unit due a target scan] tree queries per enemy player (cube of
//                  half-extent R), candidate filters 2.3, priority score, health fraction, XY distance,
//                  aim test -> per-unit candidate list (player, then object id order).
//   D  decide+fire [serial, newest unit first (descending id = the store's service order)]: scan
//                  reschedule draw, start-player draw, per-candidate aim-point draws, selection rule
//                  2.4; then each weapon hardpoint in HardPoints order (Update_Weapon / Fire_At:
//                  muzzle, lead, inaccuracy, spawn, recharge draws), then the non-hardpoint weapon.
//                  a land team's TeamTargeting (its head's decide + team_targeting_service)
//                  runs once per tick at the team's container slot, just before the team's highest
//                  phase-A index in this walk (even if that unit died earlier in the walk), on the
//                  team's current live head (the heir after an in-tick hand-over); the head's own
//                  slot runs no targeting.
//   E  sweep       [parallel per projectile] segment ray queries against every hostile player tree;
//                  first hit by (t, object id) among units alive at the start of the phase.
//   F  commit      [serial, projectile serial order] re-sweep if the victim died this phase, hit
//                  processing (random-hardpoint, delay and particle draws, Take_Damage, area damage),
//                  otherwise move and expire (area damage on expiry).
//   G  flush       deaths of this tick reported in deaths(); dead units and projectiles compacted.
// Projectiles spawned in D are first stepped on the next tick (objects created during the service
// loop are serviced next frame, OBJECT_RUNTIME 5.3).
//
// S9 additions (legacy docs/re/ABILITIES_HARDPOINTS.md): CombatHooks (installed by the ability system) are
// called from the serial parts only: begin_tick after A; in D per unit countdown -> burning ->
// targeting -> pending ability / special abilities -> weapons (opportunity fire, ion / lucky
// projectile override, shot hooks) -> converted-unit decay; in F missile-shield deflection (emitters
// in ascending id), jammed missiles fly straight, ion stun on detonation; Take_Damage steps 11
// (lucky shot) and 13 (listeners), energy absorption, fire ignition, smoke events; the full Die
// sequence (hardpoints in list order, death clone, death projectile draw). Energy pools regenerate
// in B2. Outputs per tick: deaths(), hardpoint_events(), smoke_events(), damage_events().
//
// OI tactical (PHASE4 open items, S8): circular lead over a three-position history (formulas.hpp circular_lead,
// replaces linear lead in Fire_At / WeaponBehavior / host launches; straight tracks keep linear lead bit-for-bit),
// team targeting (members score with their squad head's priority set, filter 7 accepts the head's weapon, filter 9
// accepts the head's current target out of range).
// S8 t04 (legacy docs/re/LOB_SOLVER.md): category-3 (grenade) shots - slot 44 = the lob solver finds an arc; the launch solves
// from the launch point to the un-led target point (lead / inaccuracy turn the yaw only), no solution = no shot;
// hardpoint grenades leave straight at the aim point; the flight is the closed-form parabola, detonating on the land
// ground test (On_Detonate at the hit) or an object hit; sticky grenades attach / rest; lifetime-only expiry.
//
// DETERMINISM: no pointer-keyed or hashed containers are iterated; candidate lists, ray hits and
// radius queries come sorted by object id from the S6 tree; float math is IEEE single, no FMA, sqrt
// and atan2 from dmath. Steady state allocates nothing per tick once reserve() covers the peak.
#pragma once
#include <memory>
#include <mutex>
#include <span>

#include "alamo/tactical/engagement.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/tactical/combat/combat_events.hpp"
#include "alamo/tactical/tree_set.hpp"

namespace alamo {
class StateHasher;
class CrcRegistry;
class ByteWriter;
class ByteReader;
}  // namespace alamo

namespace alamo::tactical::combat {

class CombatSystem {
public:
    CombatSystem(const CombatData& data, CombatConfig config, std::vector<PlayerInfo> players);
    CombatSystem(const CombatSystem&) = delete;
    CombatSystem& operator=(const CombatSystem&) = delete;

    const CombatConfig& config() const { return cfg_; }
    uint32_t player_count() const { return static_cast<uint32_t>(players_.size()); }
    // Relation matrix (attacker player +0x370[id]); default: different players are enemies.
    void set_enemy(int32_t a, int32_t b, bool enemy);
    bool is_enemy(int32_t a, int32_t b) const;
    // skm2 t01 (SKIRMISH_SETUP 1.1, AI_GALACTIC §1.2 Set_Difficulty 0x4b0dc0): the AI player's new DifficultyAdjustments
    // multipliers. PlayerInfo takes the new values, then every live unit of `player` has its hull and shield scaled by new /
    // old Health_ / Shield_Multiplier (in unit id order) and each destroyable hard point with health > 0 by new / old
    // Health_Multiplier, clamped to its new maximum (#434: the hard-point maximum carries the multiplier). Serial (command phase); an invalid
    // player does nothing.
    void set_player_difficulty(int32_t player, float damage_multiplier, float health_multiplier, float shield_multiplier);

    // Pre-sizes per-tick scratch so steady-state ticks never allocate.
    void reserve(uint32_t units, uint32_t projectiles, uint32_t candidates_per_unit, uint32_t delayed = 256);

    // ---- units (host) ----
    // Ids must be strictly increasing. Draws: one synced Get_Int per weapon hardpoint (first
    // cooldown, HardPoints order) [H], then one for a non-hardpoint weapon's initial delay (Get_Int(0, int(FPS x
    // Projectile_Fire_Recharge_Seconds)), attach vf9 0x54c210 [H]).
    bool add_unit(const UnitSpawn& s, uint32_t frame, SimRng& rng);
    bool remove_unit(ObjectId id);  // host removal (e.g. retreat); deaths are removed by tick()
    void set_position(ObjectId id, Vec3 p);
    void set_facing(ObjectId id, Vec3 f);
    // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2.1, §2.2): the position of land team `team`'s container, P_U of its
    // TeamTargeting (0x62eeb0): the scan box centre, the candidates' distances and range tests (slots 44 / 45), the keep
    // test and the ordered / goal pre-check. The host sets it every tick before tick() (clear_team_positions first); a
    // land team head without one (no container position) uses its own. Transient: not saved, not hashed.
    void set_team_position(uint32_t team, Vec3 p);
    void clear_team_positions() { team_pos_.clear(); }
    void set_flag(ObjectId id, uint32_t flag, bool on);
    bool set_owner(ObjectId id, int32_t owner);  // S10-int: Change_Owner (host keeps trees / store in step)
    // #417: the unit's ability state from the abilities module (abilities::unit_ability_state) after an activity change:
    // the slots' activity becomes state.active, then the modifier caches refresh. restore_ability_state (after a load):
    // the state of the saved activity, caches untouched (they were saved).
    void set_ability_state(ObjectId id, const UnitAbilityState& state);
    void restore_ability_state(ObjectId id, const UnitAbilityState& state);
    bool ability_active(ObjectId id, int slot) const;
    // Attack order (engine/commands Attack): the ordered target slot; drops the auto target.
    // `hardpoint` >= 0 targets one hardpoint of the target (command 40/45 hardpoint index): the
    // weapons aim at and route damage to it while it is alive (S9).
    void order_attack(ObjectId attacker, ObjectId target, int32_t hardpoint = -1);
    void clear_order(ObjectId attacker);
    ObjectId ordered_target(ObjectId id) const;
    int32_t ordered_hardpoint(ObjectId id) const;
    // ---- Attack_Move on an object (TACTICAL_COMBAT §2.8) ----
    // The unit formation's attack goal (Formation_Attack_Target(F, &hp, 0) 0x41a2e0: the current movement block's object
    // when the block is not a guard). The host sets it with every move order of the unit (kNoObject: a position, guard or
    // stop). Path B (decide, before the scan): while the unit holds no ordered target, a goal that is an enemy, passes
    // 0x5680b0 (valid target, not dead / garrisoned / skip-targeting) and lies inside weapon range (XY distance <= max
    // attack range + footprint extent, outside Targeting_Min_Attack_Distance) becomes the LOCKED ordered target - no
    // priority score, exclusions, category restrictions or fog test. Attack_Move_Response_Range is not used. A dead goal
    // is cleared (the formation goal became a position).
    void set_attack_goal(ObjectId unit, ObjectId target, int32_t hardpoint = -1);
    ObjectId attack_goal(ObjectId unit) const;
    int32_t attack_goal_hardpoint(ObjectId unit) const;  // the goal's hard point index (-1 none)
    // mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning", attack position 0x4f5390): the object's 2-D extent
    // (0x3982b0) as the length of its XY footprint half-extents (footprint_extents) [M]; 0 for an unknown id.
    float extent_2d(ObjectId id) const;
    // Order_Attack (0x38d730, §2.8 C) with ordered = 1, as a task-force movement block issues it at order time (path A).
    // False = refused (C step 1: target not an enemy of the unit's owner; stealthed and the unit lacks
    // Target_Stealth_Units; garrisoned or dead) - the caller drops the unit from the move. A unit without any weapon has
    // no TARGETING behaviour: nothing is issued, true. Otherwise the weapon path (space unless BARRAGE (5) is active; land
    // always, ordered = 1): the lock is released (a locked ordered target becomes the auto target) and the weapon
    // hardpoints aim at the target (weapon_aim) until the next scan pick, path B or another order replaces it; the unit's
    // own target is untouched. Team members, LUCKY_SHOT (34) units and space BARRAGE units take the set path: the target
    // becomes their locked ordered target at once. [port: the melee-vs-airborne refusal is modelled for a raised hover
    // target (kUnitHoverRaised, s78n t20 batch 2) only; the autofire fallback is not modelled.]
    bool order_attack_issue(ObjectId attacker, ObjectId target, int32_t hardpoint = -1);
    ObjectId weapon_aim(ObjectId id) const;  // path-A hardpoint aim (kNoObject: none)
    bool order_locked(ObjectId id) const;    // the ordered target carries the lock (TD +0xf4: path B / set path)
    // Get_Base_Attack_Range and Targeting_Min_Attack_Distance of a unit (staging, §2.8; 0 for an unknown id).
    float base_attack_range_of(ObjectId id) const;
    float min_attack_distance(ObjectId id) const;
    // Slot 45 "inside min range" (TACTICAL_GAPS §3.1): types with a min distance only; false for unknown ids. s78n t02:
    // slot 46 in full (TACTICAL_COMBAT §5.4.4 item 1, min_range_hit).
    bool inside_min_range(ObjectId attacker, ObjectId target) const;
    bool inside_min_range_of(ObjectId attacker, ObjectId target, float r) const;  // slot 46 with min range r
    // s78n t20 (FIGHTER_FLYING §4.11 E "c" per member, 0x40edd0; the same three tests as the fire trim 0x410e90,
    // MOVEMENT §4.3.2 item 7): can `attacker` hit `target` from where it stands / from `from`? Outside max range (slot
    // 43), inside min range (slot 46), then on land a blocked line of fire (0x3b5ad0: the two points on opposite sides
    // of an active base shield, both raised by their type's Ranged_Target_Z_Adjust; TACTICAL_COMBAT §2.7: there is no
    // terrain test). The range tests are the targeting service's own (range_test: what sets targeting state 2), from
    // the same position with the same weapon - a land team member answers for its team (the container's position, the
    // head's weapon, else the first member's with one; 0x40edd0 tests a team container through its first member).
    CanHit can_hit(ObjectId attacker, ObjectId target) const;
    // bkt1 t06 (MOVEMENT §4.3.2 item 7): `to` (when given) is the line of fire's end point before T's
    // Ranged_Target_Z_Adjust (the fire trim's goal G); else T's position. The range tests always measure to T.
    CanHit can_hit_from(ObjectId attacker, Vec3 from, ObjectId target, const Vec3* to = nullptr) const;
    // cmb2 t06 (BKT1_ATTACK_RE §3.2 [H]): TARGETING slots 43 - 46 against a point that is not a combat unit (a story marker,
    // an object without TARGETING data): pure geometry - no TARGETING (no weapon range, no grenade arc) -> NoTarget; the XY
    // distance from `from` to `point` > max range + extent -> OutOfMaxRange (a grenade weapon: the lob solver to the point);
    // <= Targeting_Min_Attack_Distance + extent (a min range > 0) -> InsideMinRange; else the land line of fire (the shield sides, as
    // can_hit_from; the point takes no Ranged_Target_Z_Adjust).
    CanHit can_hit_point(ObjectId attacker, Vec3 from, Vec3 point, float extent) const;
    // s78n t25.4 (MOVEMENT §4.3.2 item 7, a guard block's trim): only the land line-of-fire term of can_hit_from (0x3b5ad0,
    // from `from` with the same weapon source): LineBlocked or Yes; NoTarget for an unknown / dead attacker or target.
    CanHit line_of_fire_from(ObjectId attacker, Vec3 from, ObjectId target, const Vec3* to = nullptr) const;  // (no TARGETING: NoTarget)
    // The position can_hit measures from (the unit's, or its land team container's).
    Vec3 can_hit_origin(ObjectId attacker) const;
    // the land shield-sides test is EngagementQueries::opposite_shield_sides (set_engagement).
    // s78n t02 (TACTICAL_COMBAT §5.4.4 item 1, slot 46 steps 6 / 7): the centre distance D (XY) from `from` to the target
    // and the min-range target term E: 0 for a LAND_OBSTACLE target (no aim walk, no sqrt(200)); else the X footprint
    // half-extent, or the Y half-extent when U's offset along X's facing (unnormalised, |f . (from - X)|) is <= 0.7071.
    // False (D = E = 0) for an unknown id.
    bool min_range_geometry_of(ObjectId target, Vec3 from, float& D, float& E) const;
    // s78m t08 (TACTICAL_COMBAT §5.4.2 slot 43 steps 2 / 5, the ability range): the XY distance `d` from `from` to the
    // target's aim point and the target term `E` of the weapon range test (footprint half-extent along the line of sight,
    // or the LAND_OBSTACLE aim walk with sqrt(200)). False (d = E = 0) for an unknown id.
    bool range_geometry_of(ObjectId target, Vec3 from, float& d, float& E) const;
    // s78n t01 (TACTICAL_COMBAT §5.4.2 slot 44, LOB_SOLVER §3.1): the unit's current weapon projectile (slot 42) is a
    // grenade (Projectile_Category 3); then `weapon_lob_reaches` is its slot 44: Lob_Solve at the projectile's Max_Speed
    // from `from` to `to` finds an arc (false for an unknown id or a non-grenade weapon).
    bool has_grenade_weapon(ObjectId id) const;
    bool weapon_lob_reaches(ObjectId id, Vec3 from, Vec3 to) const;
    // s78n t01 (TACTICAL_COMBAT §5.4.2 step 1): Targeting_Max_Attack_Distance <= Melee_Cutoff_Range (0x372210), the
    // melee redirect's attacker test. False for an unknown id.
    bool melee_attacker(ObjectId id) const;

    // ---- S9: hooks and ability-facing API ----
    void set_hooks(CombatHooks* hooks) { hooks_ = hooks; }
    // RNG used by Take_Damage listeners called outside tick() (tick() binds its own for the tick).
    void bind_rng(SimRng* rng) { bound_rng_ = rng; }
    const CombatData& data() const { return *data_; }
    uint32_t desc_index(ObjectId id) const;  // UnitDesc index (0 if unknown)
    int32_t owner(ObjectId id) const;
    Vec3 position(ObjectId id) const;
    Vec3 facing(ObjectId id) const;
    uint32_t flags(ObjectId id) const;
    uint32_t team(ObjectId id) const;
    ObjectId unit_id_at(size_t index) const;  // ascending id order (index < unit_count())
    uint32_t hardpoint_count(ObjectId id) const;
    // the index of the unit's first hardpoint (HardPoints order) whose type name equals `name` ASCII
    // case-insensitively (Lua Take_Damage(n, name), R1_T01_HARDPOINT_RUN); -1 for none / an unknown unit.
    int32_t hardpoint_by_name(ObjectId id, std::string_view name) const;
    HardpointKind hardpoint_kind(ObjectId id, uint32_t hp) const;
    float hardpoint_max(ObjectId id, uint32_t hp) const;  // HP_Get_Max_Health
    bool hardpoint_targetable(ObjectId id, uint32_t hp) const;  // live and Is_Targetable
    // cmb2 t04 (FIGHTER_FLYING §4.11 D 7, 0x396ce0): the world position of the unit's hard point `hp` (its attach offset);
    // false for an unknown unit or index
    bool hardpoint_world(ObjectId id, int32_t hp, Vec3& out) const;
    uint32_t live_hardpoints(ObjectId id, HardpointKind kind) const;  // functioning: not destroyed, not disabled
    ObjectId hardpoint_opportunity_target(ObjectId id, uint32_t hp) const;
    // #571 (the battle cam's hardpoint shot, 0x3856a0 [M]): the hard point's current target, its own (HP_Set_Target,
    // +0x40) when set, else its opportunity target (+0x50); kNoObject for none or an unknown unit or index.
    ObjectId hardpoint_target(ObjectId id, uint32_t hp) const;
    int32_t choose_target_hardpoint(ObjectId attacker, ObjectId target) const;  // 0x394610
    int32_t closest_hardpoint(ObjectId target, Vec3 from, bool targetable_only) const;  // 0x394a80
    bool can_attack(ObjectId id) const;  // has a live weapon
    // ---- fog follow-up: space-station special weapon (legacy docs/re/SCRIPT_GAPS.md §1.1 step 5; Lua Fire_Special_Weapon on a
    // DUMMY_STAR_BASE through lua::ScriptWeaponHooks::station_readiness / station_fire) ----
    // The special-weapon hard point: the first WEAPON_SPECIAL hardpoint in HardPoints order (0x394e60), -1 none.
    int32_t special_weapon_hardpoint(ObjectId station) const;
    // Readiness (0x385c00 [port]: the recharge formula is not reproduced): < 0 no such hard point, 0 destroyed /
    // disabled, 1 when its cooldown has run out, else 1 - cooldown / (Fire_Max_Recharge_Seconds x fps), >= 0.
    float special_weapon_readiness(ObjectId station) const;
    // Can-fire test (0x386220): live station and target, target an enemy of the station's owner and a valid
    // target, NOT FOW-hidden for the owner with force 1 (CombatHooks::target_hidden), inside the hard point's fire
    // cone, 2D distance from its fire bone (A, or the A-B midpoint) <= fire range + target radius and >= the
    // minimum range. Protection (0x540140) is not modelled [port].
    bool special_weapon_can_fire(ObjectId station, ObjectId target) const;
    // Target assignment (0x3822e0 [port]): an attack order on `target` (CombatSystem::order_attack). False when
    // special_weapon_can_fire fails.
    bool special_weapon_fire(ObjectId station, ObjectId target);
    // ---- S8 t26 (TACTICAL_COMBAT §3.1.1 "Fire-at-position order") ----
    // Fire_Lobbing_At_Position's combat half (0x4ea3f0: TD +0x30..+0x38 := point, +0x3c := 1; a second order before the
    // shot overwrites the point). The caller checks readiness / base power and restarts the special-weapon pack (the
    // battle host: SpecialWeaponSystem::fire_lobbing_at). False unless `id` is a live LOBBING_SUPERWEAPON unit with an own
    // weapon. The lobbing service (after the WEAPON service, every tick) waits for the turret aim (TURRET + a lob
    // solution from the next fire bone; the turret slews Turret_Rotate_Speed degrees per service from its
    // current angles, within the undeployed extents), stamps the frame on the service the aim is reached, and
    // Lobbing_Superweapon_Chargeup_Frames later sets "charged" (+0x3d). The WEAPON service then skips its recharge wait,
    // fires at the point with no target object and clears the order after a successful spawn (a failed one retries).
    bool order_fire_at_position(ObjectId id, Vec3 point);
    // The order state: 0 none, 1 pending (charging), 2 charged; `point` = the ordered point while one is pending.
    uint8_t fire_at_position_state(ObjectId id, Vec3* point = nullptr) const;
    // True for a live LOBBING_SUPERWEAPON unit with an own weapon (the units order_fire_at_position accepts).
    bool fires_at_position(ObjectId id) const;
    std::span<const LobEvent> lob_events() const { return lob_events_; }  // this tick's (cleared at tick start)
    // this tick's signal 0x1E raises (AttackStateEvent), in service order (cleared at tick start).
    std::span<const AttackStateEvent> attack_state_events() const { return attack_events_; }
    // ---- L1 systems ----
    // A host-launched projectile (ProjectileLaunch). Max travel = the 3-D distance to the aim point (+ the target's
    // radius for a unit target), so a point shot detonates at the point (expiry: area damage / ion stun). It is
    // first stepped on the next tick, as weapon shots. False for an unknown projectile or a dead / missing target.
    // a category-3 projectile (LOB_SOLVER §5.1 / §5.2) leaves from `from` toward the un-led target point (the
    // target's position + its Ranged_Target_Z_Adjust, or `point`) on the solver's arc and speed, the yaw from the led aim;
    // no solution -> nothing is spawned, false.
    bool launch_projectile(const ProjectileLaunch& l, uint32_t frame);
    // spawn a thrown saber (SaberLaunch); returns its serial, 0 when the projectile index is invalid.
    uint32_t launch_saber(const SaberLaunch& l, uint32_t frame);
    // the saber's position while it flies (alive); false once it expired / detonated or for an unknown serial.
    bool saber_position(uint32_t serial, Vec3& out) const;
    // S8 t04 (LOB_SOLVER §2, §3): the lob solver for ProjectileDesc `projectile` (category 3 only; G = gravity x lob
    // mod, Can_Lob_Slower) from `from` to `to`; false = no arc (or not a grenade). `out` may be null.
    bool lob_solution(uint32_t projectile, Vec3 from, Vec3 to, LobSolution* out = nullptr) const;
    // 0x398440: the unit's position + its type's Ranged_Target_Z_Adjust (z); the origin for an unknown id.
    Vec3 target_point(ObjectId id) const;
    // the unit's target radius (UnitDesc::radius, as the projectile max travel reads it); 0 for an unknown id.
    float target_radius(ObjectId id) const;
    // land rocket terrain (heightmap h(x, y) and its extent box, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.4.4 mode 1,
    // §2.4.6 ground points). Read in the serial commit phase only; also the land grenade ground test (LOB_SOLVER
    // §6.2). Unset [port]: flat ground at z 0, no box.
    void set_rocket_terrain(RocketTerrain t) { rocket_terrain_ = std::move(t); }
    // the terrain surface queries (land; not saved: the host re-attaches them, like the rocket terrain).
    void set_surface_queries(SurfaceQueries q) { surface_ = std::move(q); }
    // the surface type under a live unit (the SurfaceFX reading: water types under water); 0 in space / unset.
    uint32_t surface_type(ObjectId id) const;
    // #296 surface_mod_icon (presentation, surface_status_icon in surface_fx.hpp): what the unit's SurfaceFX instances do to
    // the status icon string on entering its current surface, folded in instance order: `keep` true when every instance
    // leaves the previous string, else `icon` is the new one ("" = cleared). Returns the surface type (0: none / space /
    // no SURFACE_FX instance).
    uint32_t surface_icon_step(ObjectId id, bool& keep, std::string& icon) const;
    // trn1 t05 (MOVEMENT §3.4 item 9, 0x376990): On_Fire_Speed_Modifier while the unit burns, else 1.
    float burn_speed_factor(ObjectId id) const;
    // the host's tree set for detonations it triggers between ticks (DETONATE_REMOTE_BOMB). Set at setup so a
    // detonation before the first tick after a load queries the same trees as an uninterrupted run; tick() also sets it.
    void set_trees(const TreeSet* trees) { last_trees_ = trees; }
    // Spline-rocket state of projectile i (serial order); false when it is not a spline rocket.
    bool rocket(size_t i, RocketView& out) const;
    // Tactical weather (weather.hpp, L1_S4_REMAINING §3.2): accuracy modifier m per Projectile_Category; land shots'
    // inaccuracy radius / spread x (2 - m) (the ability inaccuracy override stays unscaled [M]). All 1 = no effect
    // (the default; bit-identical). [M: every owner is weather-affected.]
    void set_weather_accuracy(const std::array<float, 10>& m) { weather_acc_ = m; }
    // WEAPON_SPECIAL hard points never fire at a target FOW-hidden for their owner with force 1 (FOG_OF_WAR §5.3,
    // the special-weapon consumers): auto-targeted and opportunity shots of such a hard point are skipped while the
    // target is hidden (CombatHooks::target_hidden, force 1; no hooks = nothing hidden, unchanged behaviour).
    // Fog query used by the targeting filter (CombatHooks::target_hidden; false without hooks).
    bool target_hidden(int32_t player, ObjectId target, bool force) const {
        return hooks_ && hooks_->target_hidden(player, target, force);
    }
    // Get_Min_Health_Fraction (0x396470, Lua Get_Hull): hull fraction, or min(hull, hardpoint
    // fraction) for Should_Be_Destroyed_When_All_Hardpoints_Destroyed types, clamped to [0, 1].
    float script_hull(ObjectId id) const;
    float shield_fraction(ObjectId id) const;  // Lua Get_Shield: current / max, [0, 1]; 0 without shields
    bool shield_lockout(ObjectId id, uint32_t frame) const;  // depleted-shield lockout (0x380ad0)
    // Shield regen block (CD +0x131): set when the last functioning generator went offline, cleared when a generator
    // is repaired to max (legacy docs/re/HARDPOINT_DISABLED.md §9.2). DEFEND's shield gate (0x549460) reads it.
    bool shield_regen_blocked(ObjectId id) const;
    void force_regen_service(ObjectId id);  // DEFEND: shield and energy behaviours service next frame
    // Stealth (0x592ae0 target drop): clears the auto/ordered target and every hardpoint target.
    void clear_targets(ObjectId id);
    // s78n t06 (HERO_CLASH §5.2, TACTICAL_COMBAT §5.4.3 item 3): the running hero clashes' hero pairs in start order (the
    // host's HeroClashManager::pairs(), set after every change and after a load; derived, not saved). The in-clash byte
    // +0x3b4 is the unit flag kUnitHeroClash.
    void set_hero_clashes(std::vector<std::pair<ObjectId, ObjectId>> pairs) { clash_pairs_ = std::move(pairs); }
    const std::vector<std::pair<ObjectId, ObjectId>>& hero_clashes() const { return clash_pairs_; }
    // The pairing rule as its callers use 0x39a540: true when neither U nor X is in a hero clash; else only when both are
    // (+0x3b4 set on both) and the first running clash involving U also involves X. A unit left with the flag and no clash
    // (retail's snap quirk) can act on nothing and nothing can act on it. Ids that are not combat units count as not in a
    // clash (a team container: its +0x3b4 stays 0 in a melee clash).
    bool clash_allows(ObjectId u, ObjectId x) const;
    // WeaponBehavior burst reset (ion / lucky shot apply): cooldown 0, pulses = int(Fire_Pulse_Count
    // x FIRE_RATE x (1 + list 6)) [M].
    void reset_weapon_burst(ObjectId id);
    // Missile-shield emitter radius (0 = not an emitter); set by the ability system (4.3).
    void set_emitter_radius(ObjectId id, float radius);
    float emitter_radius(ObjectId id) const;
    // Sensor jamming (0x719620): every live non-allied unit with a locomotor and every non-allied
    // projectile within 3D distance <= radius gets its jammed frame := frame.
    void apply_jamming(int32_t jammer_owner, Vec3 center, float radius, uint32_t frame);
    bool is_jammed(ObjectId id, uint32_t frame) const;  // Is_Jammed (0x39b2f0)
    // Ion stun (0x62b920) with the projectile type's parameters; false if nothing applied.
    bool apply_ion_stun(ObjectId victim, uint32_t projectile_desc, uint32_t frame);
    bool ion_stunned(ObjectId id, uint32_t frame) const;
    uint32_t ion_stun_end(ObjectId id) const;
    float energy(ObjectId id) const;
    bool burning(ObjectId id) const;
    // INFECTION behaviour (0x54, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.5). infection_attached: the unit has the
    // behaviour (active or suspended); infection_suspend_count: its suspend counter (+0x3c; 0 = active = kUnitInfected).
    // suspend_infection = vfunc +0xc0 (counter + 1), resume_infection = vfunc +0xb8 (counter - 1, floored at 0); both
    // are no-ops without the behaviour (the Lua behaviour switch 0x393570 ignores a missing behaviour).
    bool infection_attached(ObjectId id) const;
    uint32_t infection_suspend_count(ObjectId id) const;
    // the pack's frames left (0 without the behaviour) and a unit's spread counter as a candidate (-1 = never
    // counted).
    int32_t infection_frames_left(ObjectId id) const;
    int32_t infection_spread_count(ObjectId id) const;
    void suspend_infection(ObjectId id);
    void resume_infection(ObjectId id, uint32_t frame);
    // Laser defense (0x716230): detonate projectile i (serial order index) at its position (area
    // damage, ion stun) and remove it. False if it was not alive.
    bool detonate_projectile(size_t index, uint32_t frame);
    // Die (0x39bdb0) for scripts / self-destruct: full death sequence (no-op on dead units). `sub_key` = the killing
    // projectile's Damage_Type index (DamageArmorTable damage index, GameConstants Damage_Types order), -1 none.
    void kill_unit(ObjectId id, ObjectId killer, uint8_t kind, uint32_t frame, int32_t sub_key = -1);
    // s78n t12 review (HERO_CLASH §8.1 / §8.4.3): world removal 0x391310 WITHOUT Die 0x39bdb0 - the vehicle a thief's
    // capture clone replaces ("kill the vehicle silently"). The unit goes dead (kUnitDead, killer recorded, the
    // unit_dying hook) and raises its DeathEvent with kind kKindNoDeathClone, and 0x391310's Tactical_Respawn /
    // Destruction_Survivors run; but no hardpoint dies (no HardpointEvent), and there is no death clone, no death
    // projectile and no DeathBehavior draw.
    // (named apart from remove_unit(id), the host's removal of a unit from the combat system.)
    void remove_from_world(ObjectId id, ObjectId killer, uint32_t frame);
    std::span<const HardpointEvent> hardpoint_events() const { return hp_events_; }  // this tick
    // the stun visuals of the last kStunVisualKeepFrames frames (presentation only; record order).
    static constexpr uint32_t kStunVisualKeepFrames = 64;
    std::span<const StunVisualEvent> stun_visual_events() const { return stun_visuals_; }
    // vis1 t08 (TRU1_A A2 step 3, presentation only, const): where the unit's straddle segment crosses the dome of the
    // shield it straddles (base_shield_straddled), with the dome's outward normal there; false when it straddles none.
    bool base_shield_contact(ObjectId id, Vec3& point, Vec3& normal) const;
    std::span<const SmokeEvent> smoke_events() const { return smoke_events_; }      // this tick
    // #688 (presentation; 0x636e80 [H]): the infected units whose coughing sound plays this tick (the INFECTION
    // service's frame % 60 Get_Int(0, 4) came up 0). Not saved; cleared at each tick start and by a load.
    std::span<const ObjectId> cough_events() const { return cough_events_; }
    std::span<const DamageEvent> damage_events() const { return damage_events_; }   // this tick (A1 AI)
    std::span<const HitEvent> hit_events() const { return hit_events_; }            // this tick (S10-int, R4)
    std::span<const ShotEvent> shot_events() const { return shot_events_; }         // this tick (OI fog)
    std::span<const SurvivorEvent> survivor_events() const { return survivor_events_; }  // this tick (OI abilities)

    // ---- OI abilities ----
    // Base power (TACTICAL_GAPS §7.3 [H]): per player a list of entries keyed by the source object; "has base
    // power" = the list is non-empty (every entry is true) - an EMPTY list is no power. Readers here: energy pools
    // (energy 0), units with Requires_Base_Power do not target or fire (turrets 0x632270 "do not act"), shields of
    // Shield_Requires_Base_Power types do not regenerate [M]. Writer: Base_Power_Ability (abilities).
    void add_base_power(int32_t player, ObjectId source);
    void remove_base_power(int32_t player, ObjectId source);  // every entry of `source` for the player
    bool has_base_power(int32_t player) const;
    // ---- base shields (legacy docs/re/TRU1_A_RE_ANSWERS.md) ----
    // Base_Shield_Upgrade (A1 step 6): per player a list of entries keyed by the source object and the ability's name
    // CRC (Battlefield_Modifier_Ability with Base_Shield_Upgrade); "upgraded" = the list is non-empty. tru3 t03 (A1 step 6,
    // apply 0x6f02c0 / remove 0x6f13b0 [H]): the add appends without a duplicate test, the remove deletes every entry
    // with that key. An upgraded active shield stops every hostile projectile, not only Projectile_Does_Shield_Damage
    // ones (A5).
    void add_base_shield_upgrade(int32_t player, ObjectId source, uint32_t ability_crc = 0);
    void remove_base_shield_upgrade(int32_t player, ObjectId source, uint32_t ability_crc = 0);
    bool base_shield_upgraded(int32_t player) const;  // the player's list is non-empty
    // A base-shield generator whose shield is on (state 1). False for other objects.
    bool base_shield_active(ObjectId id) const;
    bool base_shield_active_upgraded(ObjectId id) const;  // active, and the pack's upgraded byte is set (A1 step 6)
    // #733 a live generator's pack as Set_State 0x56b540 left it (presentation read): state 0 never evaluated, 1 on,
    // 2 off, and the upgraded byte (+0xc), which picks Shield_Upgraded_Color over Shield_Normal_Color. {0, false} for
    // other objects.
    struct BaseShieldLook {
        uint8_t state = 0;
        bool upgraded = false;
    };
    BaseShieldLook base_shield_look(ObjectId id) const;
    // The shield an AFFECTED_BY_SHIELD unit straddles (kNoObject none) and its speed factor: Base_Shield_Speed_Modifier
    // while it straddles one, else 1 (A2 "Speed": a plain factor after the SPEED multiplier, not a modifier entry).
    ObjectId base_shield_straddled(ObjectId id) const;
    float base_shield_speed_factor(ObjectId id) const;
    // r3h t06 (TRU1_A_RE_ANSWERS Set_State 0x56b540 item 6): the generators whose Set_State got past its early outs in the
    // last tick (unit order), with the new state (on) - the host plays SHIELD_ON / SHIELD_OFF. Presentation input, not saved.
    struct BaseShieldSetState {
        ObjectId id = kNoObject;
        bool on = false;
    };
    std::span<const BaseShieldSetState> base_shield_set_states() const { return bshield_sets_; }
    // Hardpoint repair (command 45, RepairHardpointEvent 0x4308b0 -> 0x387d40; TACTICAL_GAPS §1.12): adds `player`
    // to the hardpoint's repairer list (no duplicates, no cancel, no ownership / credit check here). Serviced per
    // frame in the unit's phase-D update before its weapons: each repairer in list order pays Repair_Cost_Per_Frame
    // (credits hook) and adds Repair_Amount_Per_Frame; one who cannot pay is dropped; a destroyed destroyable
    // hardpoint clears the list; at full health the list clears and the system comes back online. False for an
    // unknown unit / index.
    bool add_hardpoint_repairer(ObjectId id, uint32_t hp, int32_t player);
    uint32_t hardpoint_repairers(ObjectId id, uint32_t hp) const;
    // `player` is in the hardpoint's repairer list (hp +0x78; HUD "being repaired by the local player" blink).
    bool hardpoint_repaired_by(ObjectId id, uint32_t hp, int32_t player) const;
    // Hardpoint disabled flag (hp +0x6e, legacy docs/re/HARDPOINT_DISABLED.md), independent of destroyed. A hardpoint is "out"
    // (non-functional) when (Is_Destroyable && health <= 0) || disabled: its weapon does not count down or fire
    // (Update_Weapon 0x387400), it fails targeting filter 7 (Does_Weapon_State_Allow_Firing_At 0x384850), the aim
    // dry-run and unit_can_attack, it is not counted by live_hardpoints (Count_Functioning_Hardpoints 0x397c10) nor
    // by the offline "last of kind" test, and a special-weapon hard point reads readiness 0. It keeps its health,
    // stays targetable / damageable / repairable. Set only by copy_upgrade_hardpoints; cleared only by a repair
    // reaching max health (TACTICAL_GAPS §1.12 step 4). No timer. Hashed in "<p>.units". HUD (HUD_GAPS §1.2/§1.3):
    // grey reticle, Friendly_Disabled texture, no reticle for a disabled hardpoint of an enemy ship.
    // False for an unknown unit / index.
    bool hardpoint_disabled(ObjectId id, uint32_t hp) const;
    // HP_Set_Disabled (0x387d10): +0x6e := on, then Set_System_Online(hp, online = !on, destroyed = 0) (per-type
    // offline effects, CombatHooks::hardpoint_offline, special-weapon flag). Internal setter; the game's only
    // caller is the station-upgrade copy (always on = true). No-op for an unknown unit / index.
    void set_hardpoint_disabled(ObjectId id, uint32_t hp, bool on);
    // Station upgrade hardpoint copy (Starbase_Upgrade_Copy_Hardpoints 0x70ec70, legacy docs/re/HARDPOINT_DISABLED.md §3), by index
    // i < min(old count, new count), in list order:
    //   old has repairers -> new disabled; new health := old health (Is_Destroyable types; clamped); the old
    //                        repairers re-added to the new hardpoint in list order;
    //   else old destroyed (Is_Destroyable && health <= 0) or disabled -> new disabled, health := 0.1 (destroyable);
    //   else nothing (fresh, enabled);
    //   then, for an Allows_Special_Weapon_Use new hardpoint: every player allied to the new station's owner gets
    //   special_weapon_hp_enabled := !new.disabled.
    // The host (Starbase_Upgrade_Ability, not in the port yet) spawns `new_station` (Next_Level_Base) first and removes
    // the old station after. False when either unit is unknown.
    bool copy_upgrade_hardpoints(ObjectId old_station, ObjectId new_station);
    // Player tactical data +0x2f0 (legacy docs/re/HARDPOINT_DISABLED.md §4): starts 1; written by every Set_System_Online of an
    // Allows_Special_Weapon_Use hardpoint (:= online, for every player allied to the owner) and by the upgrade copy.
    // Skirmish SpecialWeaponsAllowed (0x527620) ANDs it (host). [port] allied = the player itself or not an enemy
    // (is_enemy). True for an unknown player. Hashed in "<p>.ext" only once some player's flag is 0.
    bool special_weapon_hp_enabled(int32_t player) const;
    // The hardpoint type's Special_Ability_Name crc (ENABLE_SPECIAL_ABILITY), 0 for none / unknown.
    uint32_t hardpoint_special_ability(ObjectId id, uint32_t hp) const;
    // HUD repair-capable test (HUD_GAPS §1.4, obj slot +0x38e): the unit's type has DUMMY_STAR_BASE
    // (UnitDesc::repairs_hardpoints). The HUD ORs this over the local player's selection before showing the repair
    // cursor; command 45 itself does no such check (TACTICAL_GAPS §1.12). False for an unknown unit.
    bool can_repair_hardpoints(ObjectId id) const;
    // OI tactical / S8 t01 (TACTICAL_GAPS 3.1 slot 43, LAND_OBSTACLE targets): the per-object passability cell query
    // (ObstacleCellFn; the battle host answers from PassabilityGrid::occupies). Used by every slot 43 / 46 range test
    // (targeting scan, inside_min_range, formation goal promotion). Unset, or NoFootprint for the target: the
    // half-extent rule. Not saved (the host installs it at setup).
    void set_obstacle_cell_query(ObstacleCellFn query) { obstacle_cell_ = std::move(query); }
    // ---- garrison fire (LOB_SOLVER §5.1 "Garrison fire bones in detail") ----
    // The garrison host of a garrisoned unit (obj +0x2b0: the parent, the grandparent for a team member), kNoObject when
    // not inside. Read in the serial unit phase only. Unset: no garrison fire bones (the shooter's own muzzle bone).
    // Not saved (the host installs it at setup).
    void set_garrison_host_query(std::function<ObjectId(ObjectId unit)> fn) { garrison_host_ = std::move(fn); }
    // The model ALT the unit shows (Land_Damage_Thresholds / _Alternates over its hull fraction); 0 for an unknown id.
    int32_t model_alt(ObjectId id) const;
    // The gun bones of `host`'s current ALT entry in the host's current pose (world position and x-axis yaw,
    // LOB_SOLVER §5.1 "Garrison pick inputs"; valid bones only, gun order) and the host's position; false when the host
    // has no table, its ALT is outside 0..M-1 or the entry is empty (AbilityHost garrison_fire_bones, the Remote_Bomb
    // toss). A bone is a candidate when |wrap(yaw_deg - yaw(host -> target))| <= 60.
    bool garrison_fire_bones(ObjectId host, Vec3& host_pos, std::vector<GarrisonFireBone>& bones) const;
    // ---- targeting states (TACTICAL_COMBAT §3.1.1 "Targeting states, slots 47 / 48") ----
    // TD +0x18 of the unit: 0 no target, 1 target just set, 2 out of range / moving with Attack clips, 3 in range but
    // the turret or the facing is not on the target yet, 4 attacking. Written by the targeting service of phase D (the
    // TeamTargeting copy for a land team member); the own weapon fires only in state 4. attacking() = state 4 for the
    // live current target.
    bool attacking(ObjectId id) const;
    uint8_t targeting_state(ObjectId id) const;
    // Slot 48 (0x568230, "needs to turn"): the land facing is off the yaw toward the current target by more than half a
    // frame of turn. False without a live target, a turn rate or a locomotor ([port]).
    bool needs_turn(ObjectId id) const;
    // the projectile segment query's per-entry test (precise model test, then the Collision_Box_Modifier
    // sphere). Unset: every tree-box hit is a hit (synthetic data without models).
    void set_precise_hit(PreciseHitFn fn) { precise_hit_ = std::move(fn); }
    // ---- squadron targeting (FIGHTER_FLYING §4.10 A / B, TACTICAL_COMBAT §2.1 / §2.2) ----
    // Scan cube Get_Scan_Range 0x566f50: a unit flagged kUnitScanQuery whose formation answers fn(unit, none) != 0 scans
    // the cube R + Rr, and accepts a candidate beyond R (filter 9) when fn(unit, candidate) != 0. cmb1 t03 (BKR1 Q8 [H]):
    // a land kUnitScanQuery unit whose formation answers 0 scans R with a TURRET slot (UnitDesc::turret), else nothing (a
    // cube of 0: a valid current target is kept). Every other unit: R. Unset: R. Not saved (the host installs it at setup).
    // the scan-range query and the shield-sides test come from the battle host's EngagementQueries (one object,
    // also handed to movement); null = the defaults of a world without a host (no_engagement: R for every unit, no
    // shield). The object must outlive the system. Not saved (the host installs it at setup).
    void set_engagement(const tactical::EngagementQueries* q) { eng_ = q ? q : &tactical::no_engagement(); }
    const tactical::EngagementQueries& engagement() const { return *eng_; }
    // Shared team target 0x406370: the squadron (container id) a member belongs to, kNoObject for none. Set by the host
    // before every tick (derived state: not saved, not hashed). A member whose due scan picks a target while its own
    // target is empty sets that target on every member (index order) that holds no live ordered target; Order_Attack on
    // a member orders every member. A member's rescan switch changes only its own target. TeamTargeting (the container's
    // own scan) runs for land team containers only, so squadrons get targets only from their members [port: no
    // container units in combat, nothing to skip].
    void set_share_group(ObjectId id, ObjectId group);
    ObjectId share_group(ObjectId id) const;
    // Credit hooks for the repair (CampaignBattles: the galactic account). Unset: repairs are free [port].
    void set_credit_hooks(std::function<float(int32_t)> get, std::function<void(int32_t, float)> add) {
        credits_get_ = std::move(get);
        credits_add_ = std::move(add);
    }
    // Lua Set_Targeting_Priorities (TACTICAL_COMBAT 2.4: data pack +0x160 override of the type's
    // Targeting_Priority_Set): set index into data().priority_sets, -1 clears. Team members score with their head's
    // set (so overriding the head drives the squad). False for an unknown unit or index.
    bool set_priority_override(ObjectId id, int32_t set);
    int32_t priority_override(ObjectId id) const;
    // cu8f t04a (CU8F_T04_T06_RE §1): the targeting stickiness threshold TD +0x158 (seconds). Spawn value 0.0 (not the
    // type's value: in practice nothing is sticky until something writes it); a negative value means "the type's
    // Targeting_Stickiness_Time_Threshold, read at every test". Writers: Lua Set_Targeting_Stickiness_Time_Threshold
    // (set_stickiness_override, any value, no rescan) and a task-force release (reset_stickiness := the type's value:
    // the first team member's type for a team owner, else the unit's own). False for an unknown unit. Saved, hashed in
    // hash_extended when non-zero.
    bool set_stickiness_override(ObjectId id, float seconds);
    float stickiness_override(ObjectId id) const;  // 0 for an unknown unit
    bool reset_stickiness(ObjectId id);
    // The scan's keep test Is_Target_Sticky (§1.2) of `unit` against `target` at the current frame, and its time to kill
    // of `target` (a TEAM container: the sum of its members'). False / 1e18 for unknown ids. Queries only.
    bool target_sticky(ObjectId unit_id, ObjectId target) const;
    float time_to_kill(ObjectId target) const;
    // OI abilities: the weapon index obj +0x324 (SWAP_WEAPONS flip, Permanent_Weapon_Swap := Weapon_Index). The
    // non-hardpoint weapon fires UnitDesc::weapon_projectiles[index]; [port] an index outside the list (or an empty
    // list) fires `weapon_projectile`. False for an unknown unit or a negative index.
    bool set_weapon_index(ObjectId id, int32_t index);
    int32_t weapon_index(ObjectId id) const;
    size_t weapon_set_count(ObjectId id) const;            // UnitDesc::weapon_projectiles size
    int32_t current_weapon_projectile(ObjectId id) const;  // Lua Get_Current_Projectile_Type: list entry, -1 outside
    // aitac t06 (AI_TACTICAL §8.1, 0x580c50 steps 3 / 7-10): Lua Should_Switch_Weapons of unit `self` against `target`
    // (both combat units; TEAM containers are resolved by the host). 0 false, 1 true, -1 no value (the current index is
    // outside the list). With `target` kNoObject: 0 when self has fewer than two Projectile_Types entries (the answer
    // before any argument test), else 2.
    int32_t should_switch_weapons(ObjectId self, ObjectId target) const;
    int32_t priority_set_index(std::string_view name) const;  // case-insensitive, -1 unknown
    // Land stun (0x647290, TACTICAL_GAPS §1.10): weapons disabled, targeting / locomotor suspended, STUNNABLE end
    // frame := now + frames (assignment, not extended). Only STUNNABLE units; false otherwise. The release at the end
    // frame is [inferred] (STUNNABLE service not traced).
    bool stun_unit(ObjectId id, int32_t frames, uint32_t frame);
    bool stunned(ObjectId id, uint32_t frame) const;  // movement host: speed 0 while stunned
    // INVULNERABLE (0x4b) behaviour for `frames` (attached when missing, 0x630d60): Take_Damage passes only kinds 0 / 13.
    void make_invulnerable(ObjectId id, int32_t frames, uint32_t frame);
    bool timed_invulnerable(ObjectId id, uint32_t frame) const;
    // q6 (OBJECT_SCRIPTS §10.2): Lua Make_Invulnerable(false) detaches the behaviour, which also ends a timed (ability)
    // invulnerability. The script's own (permanent) form is the kUnitInvulnerable flag (set_flag).
    void end_invulnerable(ObjectId id);
    // Missile-shield emitter registration (TACTICAL_GAPS §1.7): Add_Emitter count (multiset; Die removes one). The
    // per-projectile test needs a registration AND a radius (set_emitter_radius, the ability system's "qualifies").
    void add_emitter_entry(ObjectId id);
    uint32_t emitter_entries(ObjectId id) const;
    // Targeting acquisition this tick (Issue_Auto_Target for a targeting-acquired target; the autofire driver).
    bool acquired_target(ObjectId id) const;
    // Position changed since the previous tick (the host pushed a new position) - the ability system's "moving" test
    // when the host gives no locomotor state [port].
    bool moved(ObjectId id) const;
    bool ai_player(int32_t p) const { return player(p).ai; }
    // Mark a unit as converted to the enemy (obj +0x3a2 bit 4, converted decay) and give it to `owner`.
    void convert_unit(ObjectId id, int32_t owner);
    void set_hardpoint_health(ObjectId id, uint32_t hp, float h);  // clamp(h, 0, max); destroyed hardpoints stay

    ModifierSet* unit_modifiers(ObjectId id);  // nullptr if unknown
    ModifierSet& player_modifiers(int32_t player);
    // named modifier entries, the calls AbilitySystem changes modifiers through (it holds no ModifierSet of
    // combat's). An entry is named by its source: the source object id and the source CRC. Each call is the ModifierSet
    // operation of the same meaning (modifiers.hpp: insert, set_by_source, remove_source, remove_source_in_list) on the
    // unit's or player's set, so the entries end up in the order a direct call gives. A unit call on an unknown unit
    // does nothing (false / 0).
    const ModifierSet* modifiers_of(ObjectId id) const;  // nullptr if unknown
    void insert_player_modifier(int32_t player, ModList list, int32_t category, float value, uint32_t expiry,
                                uint32_t source_crc, int32_t source_id);
    bool insert_unit_modifier(ObjectId unit, ModList list, int32_t category, float value, uint32_t expiry,
                              uint32_t source_crc, int32_t source_id);
    bool set_unit_modifier(ObjectId unit, ModList list, int32_t category, float value, uint32_t expiry,
                           uint32_t source_crc, int32_t source_id);
    uint32_t remove_unit_modifiers(ObjectId unit, int32_t source_id, uint32_t source_crc);
    uint32_t remove_unit_modifiers_in_list(ObjectId unit, ModList list, int32_t source_id, uint32_t source_crc);

    // ---- simulation ----
    void tick(uint32_t frame, const TreeSet& trees, SimRng& rng, const ParallelFor& pf = serial_for);
    // Take_Damage (0x3a9e30) - section 3.6 order. Public for abilities/host and the formula tests.
    DamageResult take_damage(const DamageRequest& r, uint32_t frame);

    // ---- outputs / inspection ----
    std::span<const DeathEvent> deaths() const { return deaths_; }  // this tick
    const CombatStats& stats() const { return stats_; }
    size_t unit_count() const { return units_.size(); }
    size_t projectile_count() const { return projectiles_.size(); }
    // a hardpoint's turret pose in degrees (pitch, yaw; yaw 0 = the turret frame's centre); false for an unknown
    // unit or index. Presentation may turn the turret bone with it.
    bool hardpoint_turret_pose(ObjectId id, uint32_t hp, float& pitch, float& yaw) const;
    ProjectileView projectile(size_t i) const;  // serial order
    // #475 (TACTICAL_COMMANDBAR_COMPONENTS.md "Overhead status record", remote_bomb_icon): obj +0x328, counted up when an
    // object whose type has Friendly_Damage_Amount > 0 attaches to `id` (0x38d320) [H] - the live sticky projectiles
    // stuck to `id` with that field > 0 (Proj_Remote_Bomb in FoC data).
    int32_t stuck_bombs(ObjectId id) const;
    bool has_unit(ObjectId id) const { return find(id) >= 0; }
    bool alive(ObjectId id) const;
    float health(ObjectId id) const;
    float shield(ObjectId id) const;
    float max_health(ObjectId id) const;
    float max_shield_of(ObjectId id) const;
    float hardpoint_health(ObjectId id, uint32_t hp) const;
    bool hardpoint_destroyed(ObjectId id, uint32_t hp) const;
    int32_t hardpoint_cooldown(ObjectId id, uint32_t hp) const;
    ObjectId auto_target(ObjectId id) const;
    ObjectId current_target(ObjectId id) const;  // ordered if set, else auto
    uint32_t next_scan(ObjectId id) const;
    // Cached modifier value r of `list` for a unit (owner player set + own set), refreshed at the
    // start of each tick and on demand when stale.
    float modifier(ObjectId id, ModList list);
    float mod_multiplier(ObjectId id, ModKind kind);
    // s78h t03 (TACTICAL_COMBAT §4.4 "Who the squad leader is"): the value 0x398010 returns for a TEAM container, keyed
    // by the container id (`damage_team`: `team` on land, the squadron id in space). The container's own product when
    // that is != 1 (only when the container is a combat unit; the port's containers have no abilities, so 1.0), else
    // the minimum over ALL live members' own products (the team_leader stand-in and 1.0-valued members included), 1.0
    // when the team has no live member. Only container-level readers use it (a team locomotor's SPEED [M]); every
    // per-unit reader (mod_multiplier, weapons, shields, damage) reads the unit's own product. Caller: the
    // host's speed factors pass this SPEED value as the container's factor of the movement layer's team locomotor cap
    // (land teams and space squadrons; MovementSystem::set_team). Pure function of the current state.
    float team_mod_multiplier(uint32_t team, ModKind kind) const;
    float attack_range(ObjectId id);  // Get_Max_Attack_Range
    // mcx4 (MCX4_T10_RE_ANSWERS §10): the recharge factor W Fire_At uses for hardpoint `hardpoint` of `id` (the unit's
    // own weapon when out of range); 1 for an unknown unit. Read-only (tests, diagnostics).
    float weapon_delay_factor(ObjectId id, uint32_t hardpoint) const;
    void set_health(ObjectId id, float h);
    void set_shield(ObjectId id, float s);
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §6 / §18): the fighter locomotor's per-frame write of the out-of-combat defence entry
    // (ModifierList_Set_By_Source 0x3fe810, the object as source, duration -1 = permanent): the type's
    // Out_Of_Combat_Defense_Adjustment in the states Moving 0x1B, Idle 0x1C and Dead_Stop 0x1F (out_of_combat), 0.0 in
    // Idle_Combat 0x1D / Directed_Combat 0x1E. [port] Types with adjustment 0 keep no entry (a 0 entry changes no sum).
    // The host calls it once per tick per fighter, before the combat tick; safe in parallel over distinct ids.
    void set_out_of_combat(ObjectId id, bool out_of_combat);

    // Q1: ordered digests (units by id, projectiles by serial). register_crc adds "<p>.units",
    // "<p>.projectiles", "<p>.modifiers", "<p>.delayed".
    void hash_units(StateHasher& h) const;
    void hash_projectiles(StateHasher& h) const;
    void hash_modifiers(StateHasher& h) const;
    void hash_delayed(StateHasher& h) const;
    void register_crc(CrcRegistry& registry, const std::string& prefix = "combat") const;
    // S9 state (energy, burning, ion stun, jamming, ordered hardpoint, emitters, opportunity fire,
    // projectile categories). Kept out of hash_units so the S8 golden stays valid; register with
    // register_extended_crc ("<p>.ext") - AbilitySystem::register_crc does it.
    void hash_extended(StateHasher& h) const;
    void register_extended_crc(CrcRegistry& registry, const std::string& prefix = "combat") const;

    // ---- N1 stage 2: save / load during a battle (contract: alamo/core/save_file.hpp; layout: combat_save.cpp) ----
    // Between ticks only. Writes every mutable field: units (incl. hardpoints, modifier sets and the modifier /
    // Mod_Multiplier caches, which are restored verbatim), projectiles, delayed damage, relations, special-weapon flags,
    // base power, repair lists, weather accuracy, the serial / frame counters and this tick's output events. read()
    // checks the definition counts (players, unit / hardpoint / projectile / ability descriptors, priority sets)
    // against the CombatData the system was built with, validates every index, requires r.done(), and leaves the
    // system unchanged on failure. Not saved (the host re-attaches them): hooks, bound RNG, obstacle / credit
    // callbacks, config, players, data. No host call is needed after read.
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);

private:
    struct Hardpoint {
        uint32_t desc = 0;
        float health = 0.0f;
        int32_t cooldown = 0;
        int32_t pulses = 0;
        uint8_t destroyed = 0, disabled = 0;
        ObjectId target = kNoObject;
        int32_t target_hp = -1;
        // S9 opportunity fire (+0x50), hashed in hash_extended
        ObjectId opp_target = kNoObject;
        int32_t opp_hp = -1;
        uint32_t opp_next_scan = 0;
        // the turret pose (+0xa0 pitch / +0xa4 yaw, degrees, yaw 0 = the turret frame's centre) and the last aim
        // (+0xb4 / +0xb8, held by a Requires_Manual_Target_Assignment turret). Saved; the pose is hashed in
        // hash_extended for turret hardpoints.
        float turret_pitch = 0.0f, turret_yaw = 0.0f;
        float aim_pitch = 0.0f, aim_yaw = 0.0f;
    };
    struct Unit {
        ObjectId id = kNoObject;
        uint32_t desc = 0;
        int32_t owner = -1;
        uint32_t team = 0;
        uint8_t team_leader = 0;
        uint32_t damage_team = 0;  // Take_Damage step 2's team (= team, or UnitSpawn::damage_team); not hashed
        ObjectId damage_parent = kNoObject;
        uint32_t flags = 0;
        Vec3 pos, last_pos, facing;
        Vec3 prev_pos;  // OI tactical: position two ticks ago (circular lead's three-point fit; derived, not hashed)
        float health = 0.0f, shield = 0.0f;
        uint8_t shield_depleted = 0;
        uint32_t shield_depleted_frame = 0;
        int32_t shield_regen_countdown = 0;
        uint32_t next_scan = 0;
        ObjectId auto_target = kNoObject, ordered_target = kNoObject;
        float target_score = 0.0f;
        int32_t weapon_cooldown = 0, weapon_pulses = 0;
        // S7 t15 A2 (MOVEMENT §3.1.1, pack +0x2c): the frame of the last WeaponBehavior service. S8 t12 (TACTICAL_COMBAT
        // §3.1.1 "First service after spawn"): the pack ctor zeroes it, so the first service subtracts the whole current
        // frame number (a late spawn's random initial delay is wiped) [M: the frame base]. Saved; not hashed (its effect
        // shows in weapon_cooldown). 0xFFFFFFFF (older saves: never serviced) reads as 0.
        uint32_t weapon_last = 0;
        // S8 t06 B4 (LOB_SOLVER §5.1, pack +0xf0): the fire-bone cycle index (round robin per shot). Hashed in
        // hash_extended when non-zero.
        uint32_t weapon_bone = 0;
        // S8 t26 (TACTICAL_COMBAT §3.1.1 "Fire-at-position order"): TD +0x30..+0x38 the ordered ground point, +0x3c
        // pending, +0x3d charged; lob_stamp = the charge-up start (special-weapon pack +0x24, 0 = not aimed yet). Saved;
        // hashed in hash_extended while pending / charged / stamped.
        Vec3 lob_point;
        uint8_t lob_pending = 0, lob_charged = 0;
        uint32_t lob_stamp = 0;
        // s78f t04 (LOB_SOLVER §3.6 "Charge-up aim"): the lobbing TURRET's current elevation / yaw (TD +0x4c / +0x50,
        // degrees, relative to the body; spawned at Turret_Rest_Angle, holds the last aim). Saved; hashed in
        // hash_extended for LOBBING_SUPERWEAPON units with a TURRET.
        float lob_tpitch = 0.0f, lob_tyaw = 0.0f;
        // s78f t03 (TACTICAL_COMBAT §3.1.1 "Targeting states"): TD +0x18 and the target it was computed for (another
        // current target reads as state 1, Set_Target's write). Saved; hashed in hash_extended when non-zero.
        uint8_t tstate = 0;
        ObjectId ttarget = kNoObject;
        std::array<uint8_t, 2> ability_active{0, 0};
        uint32_t hp_begin = 0, hp_count = 0;
        uint8_t ever_hit = 0;
        uint32_t last_hit_frame = 0;
        std::array<float, 5> dmg_bucket{};     // DamageTracking [L]: damage per second, 5 s window
        std::array<uint32_t, 5> dmg_second{};
        ObjectId killer = kNoObject;
        // ---- S9 (hash_extended) ----
        int32_t ordered_hp = -1;
        float energy = 0.0f;
        int32_t energy_countdown = 0;
        uint8_t burning = 0;
        int32_t burn_countdown = 0;
        uint32_t ion_stun_end = 0;      // IonStunEffect end frame (behaviour +0x30); active while > frame
        uint32_t jammed_frame = 0;      // CD +0x194
        uint8_t ever_jammed = 0;
        uint8_t regen_blocked = 0;      // CD +0x130/+0x131: last shield generator destroyed
        float emitter_radius = 0.0f;    // missile-shield emitter (0 = none)
        // ---- INFECTION behaviour (hash_extended only while attached) ----
        uint8_t infect_attached = 0;
        uint32_t infect_suspend = 0;           // suspend counter (+0x3c)
        int32_t infect_desc = -1;              // UnitDesc whose InfectionDesc drives it (-1 none: flag only)
        int32_t infect_player = -1;            // the infecting player
        ObjectId infect_source = kNoObject;    // the infecting unit (damage source)
        int32_t infect_left = 0;               // infection pack +8, frames left (int(FPS x Duration) at infect)
        // cu8f t06 (CU8F_T04_T06_RE §3.5): the spread's per-candidate consecutive-frame counter on the candidate's TD
        // (+0x114 last counted frame, 0xFFFFFFFF = never; +0x118 count). Hashed once set.
        uint32_t infect_seen = 0xFFFFFFFFu;
        int32_t infect_count = 0;
        // ---- OI abilities (hash_extended) ----
        int32_t priority_override = -1;  // Lua Set_Targeting_Priorities (data pack +0x160)
        float stickiness = 0.0f;         // TD +0x158 stickiness threshold (< 0: the type's value)
        uint32_t stun_end = 0;           // STUNNABLE end frame (stunned while > frame)
        uint32_t invuln_end = 0;         // INVULNERABLE behaviour end frame
        uint32_t emitter_entries = 0;    // Add_Emitter registrations (multiset count)
        int32_t weapon_index = 0;        // obj +0x324 (hashed only when != 0)
        uint8_t acquired = 0;            // scan picked a target this tick (not hashed: transient)
        // ---- refixf t06 (TACTICAL_COMBAT §2.8; hash_extended only when set) ----
        ObjectId goal_target = kNoObject;  // formation attack goal (path B)
        int32_t goal_hp = -1;
        ObjectId aim_target = kNoObject;   // path-A weapon-hardpoint aim (Order_Attack weapon path)
        int32_t aim_hp = -1;
        uint8_t locked = 0;                // the ordered target carries the lock (dropped on garrison / stealth / fog)
        // refixf t06 (TACTICAL_COMBAT §2.9 Q3): TD +0x10 for the scan target, fixed when the scan sets a new target
        // (Choose_Target_Hardpoint) and re-chosen only by the space formation step; -1 none.
        int32_t auto_hp = -1;
        // ---- tru1 t02 (TRU1_A_RE_ANSWERS A1 / A2; saved and hashed, tags 0x56 / 0x57) ----
        uint8_t bshield_state = 0;        // BASE_SHIELD pack +8: 0 never evaluated, 1 on, 2 off
        uint8_t bshield_upgraded = 0;     // pack +0xc
        uint32_t bshield_off_stamp = 0;   // pack +0x10: frame of the last service that found the shield off
        uint32_t bshield_next = 0;        // next service frame (15-frame cadence, attach phase draw)
        ObjectId bshield_in = kNoObject;  // AFFECTED_BY_SHIELD pack +0x18: the straddled shield
        // ---- trn1 t02 (SurfaceFX terrain modifiers; saved, hashed under tag 0x5B when not at the spawn values) ----
        uint8_t sfx_ready = 0;  // the instances exist (first update done); evaluated from the next update
        std::array<uint8_t, kSurfaceFxFixedSlots> sfx_prev{};  // per instance the surface of its last update (+0xc)
        std::vector<uint8_t> sfx_prev_more;  // instances kSurfaceFxFixedSlots.. (saved / hashed only when present)
        float terrain_damage = 0.0f;  // data pack +0x188: Terrain_Damage of the surface being stood on
        uint32_t terrain_next = 0;    // +0x18c: frame of the next terrain damage
        float terrain_delay = 0.0f;   // +0x190: Terrain_Damage_Delay (seconds)
        ModifierSet mods;
        // ---- caches (never hashed) ----
        std::array<float, kModListCount> mod_r{};
        uint32_t mod_ver = 0, player_ver = 0;
        uint8_t mod_valid = 0;
        std::array<float, kModKindCount> own_mult{};
        std::array<float, kModKindCount> mult{};  // = own_mult (a member never takes the squad value)
        UnitAbilityState ability_state;  // #416 / #417: the abilities module's state of this unit's slots (not saved)
        uint8_t needs_scan = 0;  // phase C output
        uint8_t scan_due = 0;
        ObjectId share_group = kNoObject;  // squadron of the shared team target (host, per tick)
    };
    struct Candidate {
        ObjectId id;
        int32_t player;
        float score;
        float fraction;
        float dist2;
        uint16_t aim_points;  // live targetable hardpoints (HP_Choose_Aim_Point draw span)
        uint8_t aimable;
    };
    struct Projectile {
        uint32_t serial = 0;
        uint32_t desc = 0;
        ObjectId shooter = kNoObject;
        int32_t owner = -1;
        ObjectId target = kNoObject;
        int32_t target_hp = -1;
        Vec3 pos, dir;
        float speed = 0.0f, travelled = 0.0f, max_travel = 0.0f;
        uint32_t spawn_frame = 0;
        float damage = 0.0f;
        uint16_t damage_type = kNoTypeId;
        uint8_t kind = kKindNormal;
        uint8_t alive = 1;
        uint32_t jammed_frame = 0;  // S9 (hash_extended)
        uint8_t ever_jammed = 0;
        // S8 t04 (LOB_SOLVER §5.3 / §6): grenade flight (category 3). `lob` set: N(t) = launch + speed t lob_dir -
        // 1/2 gravity t^2 z with t = frame - spawn_frame (the pack's launch point, InitialFacing forward and G). A sticky
        // grenade that hit something stops: `stuck`, attached to `stuck_to` at `stuck_offset` (in the parent's
        // frame, turned with its facing) or resting (kNoObject). Hashed in hash_extended for grenades only.
        uint8_t lob = 0;
        uint8_t stuck = 0;
        float gravity = 0.0f;
        Vec3 launch, lob_dir, stuck_offset;
        ObjectId stuck_to = kNoObject;
        // OI abilities: BOMB timer (seconds; < 0 none), hashed when set. Without `lob` the shot sits where it was placed
        // (armed bomb); a tossed grenade (ProjectileLaunch::toss) flies with it running.
        float fuse = -1.0f;
        uint8_t rocket = 0;  // spline rocket (state in rockets_, same serial); hashed in hash_extended. 2 = thrown saber
    };
    // spline-rocket flight state, one per Projectile with rocket != 0, serial order (S9 §2.4.1 pack fields).
    struct Rocket {
        uint32_t serial = 0;
        uint8_t planned = 0;  // +0x30 non-null
        float s = 0.0f;       // +0x38
        float budget = 0.0f;  // +0x54
        Vec3 fire_at;         // +0x3c
        Vec3 launch;          // +0x80
        Vec3 last_vel;        // +0x98
        RocketSpline path;
        ObjectId thrower = kNoObject;  // a thrown saber's thrower (the return leg's end)
    };
    struct RocketNext {  // phase E output per projectile: the next spline point N (sample at s + speed)
        Vec3 n;
        uint8_t ok = 0;
    };
    struct Repairer {  // OI abilities: hardpoint repair lists (insertion order per hardpoint)
        ObjectId unit;
        uint32_t hp;
        int32_t player;
    };
    struct Delayed {
        ObjectId victim;
        int32_t frames;
        float amount;
        uint16_t damage_type;
        uint8_t kind;
        uint8_t source_is_projectile;
        ObjectId source;
        int32_t projectile_desc;
        int32_t hardpoint;
        ObjectId projectile_target;  // s78n t12 (combat save 15)
    };
    // mesh_hp: the hardpoint the struck mesh names (§2.9 Q1 step 4), -1 none (hull), kMeshUnknown when
    // the hit came without a precise test (the mesh_hardpoint stand-in decides).
    static constexpr int32_t kMeshUnknown = -2;
    struct SweepHit {
        ObjectId id;
        float t;
        int32_t mesh_hp = kMeshUnknown;
        bool ground = false;  // a straight shot's land ground test (0x4d0630) hit the terrain / water at gh
        GroundHit gh = {};
    };

    int32_t find(ObjectId id) const;  // unit index or -1
    const PlayerInfo& player(int32_t p) const;
    Unit* unit(ObjectId id);
    const Unit* unit(ObjectId id) const;
    const UnitDesc& desc_of(const Unit& u) const { return data_->units[u.desc]; }
    bool live(const Unit* u) const { return u && !(u->flags & kUnitDead); }

    // modifiers
    void refresh_unit_cache(Unit& u);
    void ensure_cache(Unit& u);
    float mod_r(const Unit& u, ModList l) const { return u.mod_r[static_cast<uint32_t>(l)]; }
    float mult(const Unit& u, ModKind k) const { return u.mult[static_cast<uint32_t>(k) - 1u]; }

    // derived stats
    float unit_max_hull(const Unit& u) const;
    float unit_max_shield(const Unit& u) const;
    float hp_max(const Unit& u, const Hardpoint& h) const;
    float hp_fraction(const Unit& u) const;  // destroyable hardpoints: sum cur / sum max (0 if all dead)
    bool hp_out(const Hardpoint& h) const;  // (Is_Destroyable && health <= 0) || destroyed || disabled
    bool hp_dead(const Hardpoint& h) const;  // Is_Destroyable && (destroyed || health <= 0)
    // refixf t06 (TACTICAL_COMBAT §2.9 Q1 port difference 1) [port]: the hardpoint standing in for the struck mesh.
    int32_t mesh_hardpoint(const Unit& v, Vec3 impact) const;
    // refixf t06 (§2.9 Q2 step 3, 0x383f70): the aim point without a target hardpoint; false = no shot.
    bool pick_aim_point(const Unit& u, const Hardpoint& h, const Unit& t, Vec3 ref, float range, SimRng& rng, Vec3& out) const;
    // refixf t06 (§2.9 Q3): Service_Space re-chooses a null / dead target hardpoint for formation units.
    void service_space_hardpoint(Unit& u);
    void set_system_online(Unit& u, uint32_t index, bool online, bool destroyed, uint32_t frame);  // 0x384d00
    float min_health_fraction(const Unit& u) const;
    float base_attack_range(const Unit& u) const;
    Vec3 local_to_world(const Unit& u, Vec3 local) const;
    Vec3 hp_world(const Unit& u, const HardpointDesc& hd) const;
    Vec3 velocity(const Unit& u) const;
    // OI tactical: Compute_Lead_Point (0x399450): circular lead over the three-position history (formulas.hpp).
    Vec3 lead_point(const Unit& t, Vec3 muzzle, Vec3 aim0, float projectile_speed) const;
    // category 3 (Projectile_Category 3 / `lobbed`) and its G = gravity x lob mod (may be <= 0 from XML).
    static bool grenade(const ProjectileDesc& pd) { return pd.lobbed || pd.category == ProjectileCategory::Grenade; }
    static float lob_g(const ProjectileDesc& pd) { return pd.grenade_gravity * pd.lob_mod; }
    // Slot 44 for a grenade weapon (LOB_SOLVER §3.1): an arc from the attacker to the target point exists.
    bool lob_in_range(const Unit& a, const ProjectileDesc& pd, const Unit& t) const;
    // The current weapon's projectile when it is a grenade (slot 42 -> category 3), else nullptr.
    const ProjectileDesc* grenade_weapon(const Unit& u) const;
    // §5.1 target point Q: a team container (a unit other live units name as their team) -> its live member nearest
    // `from` (0x404fc0; XY distance, ties by id [port]); then position + Ranged_Target_Z_Adjust.
    const Unit& lob_member(const Unit& t, Vec3 from) const;
    Vec3 lob_target_point(const Unit& t) const;
    // §6 grenade flight: the step's end point N (from the closed form) and the land ground test of P -> N.
    Vec3 lob_next(const Projectile& p, uint32_t frame) const;
    bool ground_hit(Vec3 a, Vec3 b, GroundHit& out) const;  // 0x135840 (rocket.hpp ground_segment)
    bool straight_ground_test(const Projectile& p, Vec3 delta) const;  // 0x4d0630's mode / category / target gate
    // The straight step's move P -> P + delta for a move made on `frame` (a falling bomb's drop included).
    Vec3 straight_delta(const Projectile& p, uint32_t frame) const;
    float bomb_drop(const Projectile& p, uint32_t frame) const;  // that move's fall (0 = none)
    Vec3 stuck_local(const Unit& v, Vec3 world) const;     // world point -> v's frame (inverse local_to_world)
    uint32_t bomb_frame(float seconds, uint32_t armed_frame) const;  // BOMB arm 0x58f030 detonation frame
    void lob_step(uint32_t i, uint32_t frame, SimRng& rng);
    // OI tactical (team targeting, TACTICAL_COMBAT 2.3 / 2.4): the unit's squad "container" - the unit whose id is
    // its team id when that is a combat unit, else the team's team_leader member; nullptr when none / itself.
    const Unit* team_head(const Unit& u) const;
    // a dying team_leader hands the head role (and the team's targeting record) to its team's first live
    // member at once, so the team is never without a head while a member lives (the original's head is the container).
    void hand_over_team(const Unit& dead);
    float target_extent(const Unit& t, Vec3 from) const;  // OI tactical: TACTICAL_GAPS 3.1 footprint half-extent E
    // TACTICAL_GAPS 3.1 slot 43 range geometry: XY distance from `from` to the aim point and the slack E.
    void range_geometry(const Unit& t, Vec3 from, float& d, float& E) const;
    // the footprint half-extents (Custom_Hard_X/YExtent, model collision bound, radius fallback)
    // shared by slots 43 and 46;
    // false when the unit has neither hard extents nor model data (both are then the radius). a deploying /
    // deployed Deploys unit takes its _Deployed extent on each axis that sets one (0x371f30 / 0x372100).
    bool footprint_extents(const Unit& t, float& ex, float& ey) const;
    // s78n t02 (TACTICAL_COMBAT §5.4.4 item 1): slot 46 steps 6 / 7 (min_range_geometry_of) and the whole weapon min
    // range test from `from` with min distance r (steps 4 - 7): a team-member target is retested against its team's live
    // member nearest `from` (nearest_team_member), r <= 0 -> false, else D <= r + E.
    void min_range_geometry(const Unit& t, Vec3 from, float& D, float& E) const;
    bool min_range_hit(const Unit& t, Vec3 from, float r) const;
    // s78n t02 (0x404fc0): the team's live member nearest `p` by 3-D squared distance, strict < (ties: the first in
    // team_members_ order, ascending id); nullptr when none.
    const Unit* nearest_team_member(uint32_t team, Vec3 p) const;
    int32_t fired_weapon_projectile(const Unit& u) const;  // OI abilities: Projectile_Types[obj +0x324]
    bool sticky(const Unit& u, const Unit& target, uint32_t frame) const;
    // time-to-dead 0x58ba40 of one unit (destroyable hard points' health when it has any, else the hull; +
    // shield; / damage rate; 1e18 at rate 0) and the unit whose type gives an owner's type values (itself, or a TEAM
    // owner's first live member; nullptr: a TEAM owner without one).
    float time_to_dead(const Unit& t, uint32_t frame) const;
    float time_to_kill(const Unit& t, uint32_t frame) const;  // a TEAM container: its live members' sum (none: 0)
    const Unit* stickiness_type_unit(const Unit& u) const;
    const Unit* first_team_member(uint32_t team) const;  // live, team_members_ order (ascending id); nullptr none
    void rebuild_team_members();  // team_members_ from units_ (phase A, read)
    float damage_rate(const Unit& u, uint32_t frame) const;

    // targeting
    bool unit_can_attack(const Unit& u) const;
    bool candidate_ok(const Unit& a, const Unit& t, float range) const;  // filters 2.3 (without score)
    float score(const Unit& a, const Unit& t) const;
    bool aimable(const Unit& a, const Unit& t) const;
    bool in_cone(const Unit& a, const Hardpoint& h, Vec3 aim) const;
    float broadside_offset(const Unit& u, float d) const;  // #1205: UNIT_AI 0x4f5800 / 0x4f4c60
    void gather(uint32_t unit_index, QueryContext& ctx);
    void decide(Unit& u, std::vector<Candidate>& cands, uint32_t frame, SimRng& rng);  // decide_target + space hp step
    void decide_target(Unit& u, std::vector<Candidate>& cands, uint32_t frame, SimRng& rng);
    bool lock_holds(const Unit& u, const Unit& t) const;  // §2.8 B "while locked" drop rules
    bool hover_refused(const Unit& a, const Unit& t) const;  // s78n t20 batch 2: melee attacker vs a raised hover unit
    bool promote_goal(Unit& u);                           // §2.8 B promotion
    void share_target(const Unit& u, ObjectId t, float score);  // team target 0x406370 (scan writer)
    bool ability_type_active(const Unit& u, int32_t type) const;
    int32_t choose_target_hardpoint(const Unit& a, const Unit& t) const;
    int32_t closest_hardpoint(const Unit& t, Vec3 from, bool targetable_only) const;
    uint16_t aim_point_count(const Unit& t) const;

    // weapons
    // `suspended` (MOVEMENT §3.2 "A locomotor swap undeploys"): TARGETING and WEAPON are suspended (jetpack
    // flight), the hardpoints are not - they keep their last target (nothing new is pushed) and still count down / fire.
    void update_weapons(Unit& u, uint32_t frame, SimRng& rng, bool suspended = false);
    void update_weapons_own(Unit& u, uint32_t frame, SimRng& rng, bool suspended);
    void update_weapons_hp_parallel(Unit& u, uint32_t unit_index, uint32_t frame, bool suspended, uint32_t tick_seed,
                                    QueryContext& ctx);
    bool opportunity_scan_parallel(Unit& u, Hardpoint& h, uint32_t frame, SimRng& rng, QueryContext& ctx);
    // slot 44 && !slot 45 for target `t` measured from `from` (the targeting object's position; a team's from its
    // head), with `u`'s weapon and range.
    bool in_attack_range(const Unit& u, Vec3 from, const Unit& t) const;
    // the same test with its reason (Yes / OutOfMaxRange / InsideMinRange), max range first.
    CanHit range_test(const Unit& u, Vec3 from, const Unit& t) const;
    CanHit fire_line(const Unit& src, Vec3 from, const Unit& t, const Vec3* to = nullptr) const;  // can_hit_from's line-of-fire term
    CanHit fire_line_to(const Unit& src, Vec3 from, Vec3 b) const;  // fire_line to a point (b's z adjusted)
    // the unit whose weapon a land team's range test uses (slot 42: the head's, else the first member's that
    // has one, team list order; the head itself when none has).
    const Unit& team_weapon_source(const Unit& head) const;
    // the targeting service (Service_Land 0x634810 / Service_Space 0x633ae0 after the scan; the TeamTargeting
    // service 0x62eeb0 for a land team head) and its helpers.
    void targeting_service(Unit& u, uint32_t frame, SimRng& rng);
    void team_targeting_service(Unit& head, uint32_t frame, SimRng& rng);
    void set_tstate(Unit& u, uint8_t s, ObjectId target);  // slot 31 0x568c80
    bool needs_turn_to(const Unit& u, const Unit& t) const;  // slot 48 0x568230
    float turn_step(const Unit& u) const;                    // 0x372560: Max_Rate_Of_Turn x the land multiplier
    void space_auto_rotate(Unit& u, const Unit& t, ObjectId tid, uint32_t frame);  // #1248, Service_Space 0x633ae0
    void face_toward(Unit& u, Vec3 p, float max_step);      // snap (max_step < 0) or [port] turn step; facing_set hook
    void attack_idle(Unit& u, bool arg, uint32_t frame, SimRng& rng, bool ordered);  // slot 47 (ordered: TD +0xf4)
    bool auto_deploy_check(const Unit& u, ObjectId target) const;  // 0x568e60
    void hold_fire(Unit& u, ObjectId target);                      // the services' last rule
    ObjectId container_or_self(ObjectId id) const;                 // a team member -> its container
    const Unit* land_team_head(const Unit& u) const;  // the head of a land team member (no TARGETING of its own)
    Unit* team_head_of(uint32_t team);  // a team's current live head (container unit, else team_leader), or null
    // the head of u's land team, u itself when u is that head (the container unit, or the team_leader stand-in,
    // members or not); null outside a land team. A team keeps TeamTargeting while its head lives, even with no member left.
    const Unit* land_team_lead(const Unit& u) const;
    Vec3 scan_pos(const Unit& u) const;  // a land team head's container position (set_team_position), else u.pos
    uint32_t convert_container(const Unit& v) const;  // v's 0x39b1a0 team container id (v's own when it is one), else 0
    bool targeting_idle(const Unit& u, uint32_t frame) const;  // phase D: stunned, unpowered or targeting suspended
    void drop_clash_targets();  // before phase D, targets of / at units in a hero clash dropped
    void drop_target(Unit& u);                        // slot 27: the order and scan targets are dropped
    bool lob_turret_aim(Unit& u);  // 0x631fe0 toward the lobbing order's point (one slew step)
    // r1b t10 (TACTICAL_COMBAT §2.9 Q2 "Hardpoint turret slew"): the turret frame of a hardpoint (origin, x, y, z; the
    // centre is -y), one HP_Update slew step (0x381ff0 with the aim 0x383650), and Fire_At's barrel pre-check (step 2).
    void turret_frame(const Unit& u, const HardpointDesc& hd, Vec3& o, Vec3& x, Vec3& y, Vec3& z) const;
    void turret_slew(const Unit& u, Hardpoint& h, ObjectId& main_cache_id, Vec3& main_cache_ap);
    bool turret_on_target(const Unit& u, const Hardpoint& h, Vec3 target) const;
    int32_t model_alt_of(const Unit& u) const;
    // Spawn_Projectile's garrison branch - a synced pick among the host's gun bones within 60 degrees of the target.
    bool garrison_muzzle(const Unit& shooter, Vec3 target, SimRng& rng, Vec3& out) const;
    // the gun bones of `host`'s current ALT entry in its current pose (garrison_muzzle, garrison_fire_bones);
    // false = no table / ALT outside the table / empty entry.
    bool host_fire_bones(const Unit& host, std::vector<GarrisonFireBone>& out) const;
    bool fire_hardpoint(Unit& u, Hardpoint& h, uint32_t frame, SimRng& rng);
    void fire_unit_weapon(Unit& u, uint32_t frame, SimRng& rng);
    // S8 t08 (TACTICAL_COMBAT §3.1.1): Is_Deployed_Or_Deploying (0x39a390) and the deploy transition (0x39a400 / 0x39b2a0),
    // both for a Deploys type with a locomotor only; the own-weapon gate 0x54c910 and the hardpoint gate 0x384850 (`t`:
    // the primary target, nullptr = none - steps 4-6 only).
    bool deployed_or_deploying(const Unit& u) const;
    bool deploy_transition(const Unit& u) const;
    bool unit_weapon_allowed(const Unit& u) const;
    bool crouch_fire_cone(const Unit& u, Vec3 target) const;  // |target yaw - facing yaw| <= the crouch cutoff
    bool hp_state_allows(const Unit& u, const Hardpoint& h, const Unit* t) const;
    bool opportunity_allowed(const Unit& u, const HardpointDesc& hd, bool idle) const;
    bool opportunity_fire(Unit& u, Hardpoint& h, uint32_t unit_index, uint32_t hp_index, uint32_t frame, SimRng& rng);
    bool opportunity_valid(const Unit& u, const Hardpoint& h, const Unit& t) const;
    float weapon_delay(const Unit& u, const HardpointDesc* hd) const;
    float fire_rate(const Unit& u) const;
    // `lob`: the solver's result for a WeaponBehavior grenade (launch from `muzzle`, speed / pitch from it, yaw
    // from `aim`; `q_point` = the un-led Q for the travel budget); nullptr: straight at `aim` (hardpoints - a
    // category-3 hardpoint shot still flies the parabola at Max_Speed).
    // `target` nullptr: a ground-point shot (no target object, no radius term in the travel budget).
    void spawn(const Unit& shooter, const ProjectileDesc& pd, uint32_t pdesc, float damage, uint16_t damage_type,
               Vec3 muzzle, Vec3 aim, const Unit* target, int32_t target_hp, float range, uint32_t frame,
               const LobSolution* lob = nullptr, Vec3 q_point = {});
    // S8 t27 (TACTICAL_COMBAT §3.1.1 "Own-weapon aim point", 0x54a270 steps 2-4): the un-led aim point of an own-weapon
    // shot at `t` (the member already chosen for a team container; `hp` = the shooter's target hardpoint index, -1 none).
    Vec3 own_aim_point(const Unit& t, int32_t hp, SimRng& rng) const;
    void lobbing_service(Unit& u, uint32_t frame);  // LobbingSuperweaponBehavior 0x4ea6f0 charge-up
    bool own_launch_point(const Unit& u, Vec3& out) const;  // the turret aim's launch point [port]

    // projectiles / damage
    void sweep(uint32_t pi, QueryContext& ctx);
    SweepHit sweep_segment(const Projectile& p, Vec3 delta, QueryContext& ctx) const;  // ray p.pos -> p.pos + delta
    // `segment` (rockets): the step's P -> N vector; the impact is p.pos + segment x t (else p.pos + dir x (speed x t)).
    void process_hit(Projectile& p, Unit& victim, float t, uint32_t frame, SimRng& rng, const Vec3* segment = nullptr,
                     int32_t mesh_hp = kMeshUnknown);
    int32_t hardpoint_by_mesh(const Unit& v, const std::string& mesh) const;  // §2.9 Q1 step 4 (0x394d40)
    // 3.3 expiry: detonation at the projectile's position; ground = the land ground / water hit 0x4cb070
    void expire_projectile(uint32_t i, uint32_t frame, bool ground = false);
    void area_damage(const Projectile& p, Vec3 center, ObjectId direct, uint32_t frame);
    // tru1 t08 (TRU1_A_RE_ANSWERS B1): which detonation path runs the effects. Ground hits skip the weaken effect,
    // expiries (lifetime, distance, path end, commanded) skip the ion-stun effect; object hits run the full list.
    enum class DetonationPath : uint8_t { Object, Ground, Expiry };
    void detonation_effects(const Projectile& p, Vec3 center, ObjectId direct, uint32_t frame,
                            DetonationPath path = DetonationPath::Object);
    bool ion_stun_unit(Unit& v, uint32_t pdesc, uint32_t frame);
    void apply_or_queue(const DamageRequest& r, float delay_secs, uint32_t frame);
    DamageResult take_damage_inner(const DamageRequest& r, uint32_t frame, int depth);
    // s78n t12 (HERO_CLASH §8.4.1 steps 5 - 8): the gates in front of the incognito clears - +0x37d invulnerable (kinds
    // other than 0 / 13), Immune_To_Damage, a garrisoned victim - then the victim's clear. False: the hit stops here
    // (nothing cleared, no damage).
    bool damage_gates(Unit& v, const DamageRequest& r, uint32_t frame);
    void hull_damage(Unit& v, float x, ObjectId source, DamageResult& out, uint32_t frame, uint8_t kind,
                     int32_t sub_key = -1);
    void hardpoint_damage(Unit& v, Hardpoint& h, float x, ObjectId source, DamageResult& out, uint32_t frame,
                          bool owner_dying = false, int32_t sub_key = -1);
    void kill(Unit& v, ObjectId killer, uint8_t kind, uint32_t frame, int32_t sub_key = -1, bool removal = false);
    // Pick_Death_Clone (0x3718f0) with index -1; one synced draw for a list of >= 2. -1 when no entry.
    int32_t pick_death_clone(const UnitDesc& vd, int32_t key, int32_t sub_key);
    // Missile_Shield_Deflect_Test (0x4c6e30): true + the outward direction for the first qualifying emitter
    // (ascending id) whose sphere holds the projectile.
    bool shield_away(const Projectile& p, Vec3& away) const;
    // one flight step of a spline rocket (0x4cfc40, §2.4.2), serial commit phase.
    void rocket_step(uint32_t i, uint32_t frame, SimRng& rng);
    void saber_step(uint32_t i, uint32_t frame, SimRng& rng);  // rocket == 2
    bool spline_rocket(const ProjectileDesc& pd) const;
    void add_rocket(const Projectile& p, Vec3 fire_at, Vec3 launch);
    Rocket* find_rocket(uint32_t serial);
    const Rocket* find_rocket(uint32_t serial) const;
    float projectile_turn_rate(const ProjectileDesc& pd) const;  // 0x372560
    bool has_energy_pool(const Unit& u) const { return desc_of(u).energy_capacity > 0.0f; }
    float unit_max_energy(const Unit& u) const;
    void burning_service(Unit& u, uint32_t frame);
    // INFECTION update (0x636ae0) of one unit, and attaching / resuming the behaviour on a victim.
    void infection_service(Unit& u, uint32_t frame, SimRng& rng);
    void infect(Unit& v, int32_t desc, int32_t player, ObjectId source, uint32_t frame);
    void converted_decay(Unit& u, uint32_t frame, SimRng& rng);
    SimRng* listener_rng() const { return tick_rng_ ? tick_rng_ : bound_rng_; }
    void track_damage(Unit& v, float amount, uint32_t frame);
    float diminishing(uint32_t frame, const Unit& v) const;
    void upkeep_unit(Unit& u, uint32_t frame);
    void flush();

    QueryContext* acquire_ctx();
    void release_ctx(QueryContext* c);

    const CombatData* data_;
    CombatConfig cfg_;
    std::vector<PlayerInfo> players_;
    std::vector<uint8_t> enemy_;  // [a * n + b]
    std::vector<uint8_t> sw_hp_enabled_;  // per player, player tactical data +0x2f0 (starts 1)
    std::vector<ModifierSet> player_mods_;
    std::vector<Unit> units_;  // sorted by id
    // units_[i].id beside units_ (find() searches these instead of the large Unit records); every change to units_ updates it
    std::vector<ObjectId> unit_ids_;
    // find()'s direct table: units_ index by id for ids in [0, kDirectIds) (-1: none); other ids use unit_ids_
    static constexpr ObjectId kDirectIds = 1 << 22;  // limit: guard direct-table ids (16 MiB at most; larger ids still found)
    std::vector<int32_t> slot_by_id_;
    void index_unit(size_t i);  // records units_[i] in the lookups (unit_ids_ already holds it)
    void reindex_units();       // rebuilds unit_ids_ and the direct table from units_
    // order_attack's squadron members: the indices of units_ with share_group share_memo_group_, ascending, while
    // share_ver_ (bumped by index_unit, reindex_units and set_share_group: every change of units_' layout or a
    // share_group) is share_memo_ver_
    uint64_t share_ver_ = 0, share_memo_ver_ = ~0ull;
    ObjectId share_memo_group_ = -1;
    std::vector<uint32_t> share_memo_;
    std::vector<Hardpoint> hps_;
    std::vector<std::vector<Candidate>> cands_;  // per unit index (phase C)
    // Phase C parallel pre-gather for hardpoint opportunity-fire scans (derived scratch, read in phase D).
    struct OppCand {
        ObjectId id = kNoObject;
        int32_t player = -1;
        float score = 0.0f;
    };
    struct OppSpan {
        uint32_t hp_index = 0;
        uint32_t begin = 0;
        uint32_t end = 0;
    };
    struct UnitOppCache {
        Vec3 facing{};
        float range_mult = 0.0f;
        int32_t priority_override = -1;
        uint8_t valid = 0;
        std::vector<OppSpan> spans;
        std::vector<OppCand> items;
    };
    std::vector<UnitOppCache> opp_cands_;
    mutable std::vector<uint8_t> broadside_masks_;  // per HardpointDesc: bit 0=fwd, 1=right, 2=left (cached on first use)
    // Phase D parallel weapon/turret scratch (derived per tick).
    struct PendingHpFire {
        uint32_t hp_index = 0;
        bool opp = false;
    };
    std::vector<uint8_t> unit_weapons_flags_;  // 0=skip, 1=active, 2=suspended
    std::vector<std::vector<PendingHpFire>> pending_hp_fires_;
    std::vector<Projectile> projectiles_;        // serial order
    std::vector<SweepHit> sweep_;                 // per projectile (phase E)
    std::vector<Delayed> delayed_;
    std::vector<DeathEvent> deaths_;
    std::vector<HardpointEvent> hp_events_;
    std::vector<StunVisualEvent> stun_visuals_;  // presentation only (not hashed / saved)
    uint32_t stun_visual_serial_ = 0;
    std::vector<SmokeEvent> smoke_events_;
    std::vector<DamageEvent> damage_events_;
    std::vector<HitEvent> hit_events_;  // S10-int
    std::vector<ObjectId> cough_events_;  // #688 presentation only
    std::vector<ShotEvent> shot_events_;  // OI fog
    std::vector<LobEvent> lob_events_;    // S8 t30
    std::vector<AttackStateEvent> attack_events_;  // s78f t08 (signal 0x1E)
    // ---- OI abilities ----
    std::vector<SurvivorEvent> survivor_events_;
    std::vector<std::pair<int32_t, ObjectId>> base_power_;  // (player, source), insertion order
    struct ShieldUpgrade {  // one Base_Shield_Upgrade entry
        int32_t player;
        ObjectId source;
        uint32_t crc;  // the ability's name CRC (the key's second half)
    };
    std::vector<ShieldUpgrade> shield_upgrade_;  // insertion order
    std::vector<uint32_t> bshields_;  // the shield list (live, not Always_Off), unit order; rebuilt each tick
    std::vector<BaseShieldSetState> bshield_sets_;  // this tick's Set_State calls (base_shield_set_states)
    std::vector<Repairer> repairs_;
    ObstacleCellFn obstacle_cell_;                              // OI tactical / S8 t01: LAND_OBSTACLE aim walk
    const tactical::EngagementQueries* eng_ = &tactical::no_engagement();  // scan range, shield sides (host)
    PreciseHitFn precise_hit_;                                  // projectile segment entry test
    std::function<ObjectId(ObjectId)> garrison_host_;           // garrison host query
    std::function<float(int32_t)> credits_get_;
    std::function<void(int32_t, float)> credits_add_;
    void service_repairs(Unit& u, uint32_t frame);
    // ---- base shields (base_shield.cpp) ----
    void service_base_shields(uint32_t frame);
    void clear_removed_base_shields();  // after flush() removed units (signal 0x28)
    // trn1 (surface_fx.cpp): the cover term of Get_Damage_Multiplier and the SURFACE_FX service.
    float cover_factor(const Unit& victim) const;
    void service_surface_fx(uint32_t frame);
    void surface_fx_step(Unit& u, uint16_t def_index, uint32_t slot, uint32_t surface, uint32_t frame);
    // trn1 t04 (ABILITIES_HARDPOINTS §4.12): a stun detonation's water test on one object of its victim query.
    void stun_water_kill(ObjectId id, uint32_t frame);
    void evaluate_base_shield(Unit& s, uint32_t frame);
    bool straddles_base_shield(const Unit& u, const Unit& s) const;
    bool dome_segment(const Unit& s, Vec3 a, Vec3 b, float& t) const;
    // Straddles_Shield's dome ray (the segment from +e to -e through the unit's target point): its ends.
    void straddle_segment(const Unit& u, const Unit& s, Vec3& a, Vec3& b) const;
    void dome_sweep(const Projectile& p, const ProjectileDesc& pd, Vec3 delta, SweepHit& best) const;
    void death_spawns(Unit& v, uint32_t frame);  // Die step 7 (respawn, Destruction_Survivors)
    bool effect_match(const Unit& v, uint64_t mask, const std::vector<int32_t>* types) const;
    // the convert projectile's victim test 0x395c10 (TACTICAL_COMBAT §3.5 step 2, HERO_CLASH §7.3), in order.
    bool convert_victim_ok(const Unit& v, uint64_t mask) const;
    void effect_victims(int32_t owner, bool enemies, Vec3 center, float radius, std::vector<Unit*>& out);
    std::vector<Unit*> effect_scratch_;
    void record_damage(const DamageRequest& r, const Unit& v, const Unit* src, int32_t hp, const DamageResult& out,
                       uint32_t frame);
    std::vector<uint32_t> emitters_;  // unit indices with emitter_radius > 0 (ascending id), phase F scratch
    std::vector<Rocket> rockets_;          // spline-rocket state, serial order
    std::vector<RocketNext> rocket_next_;  // phase E per-projectile scratch
    SurfaceQueries surface_;               // trn1: host terrain surface queries (not saved)
    RocketTerrain rocket_terrain_;         // host terrain (not saved: the host re-attaches it)
    CombatHooks* hooks_ = nullptr;
    SimRng* bound_rng_ = nullptr;
    SimRng* tick_rng_ = nullptr;
    std::vector<Hardpoint> flush_hps_;
    std::vector<std::pair<uint32_t, uint32_t>> leaders_;  // (team, unit index) scratch
    std::vector<std::pair<uint32_t, ObjectId>> team_heads_;  // OI tactical: (team, team_leader id), built in phase A
    std::vector<std::pair<uint32_t, Vec3>> team_pos_;  // (team, container position), ascending team; host-set
    std::vector<std::pair<ObjectId, ObjectId>> clash_pairs_;  // running hero clashes (host-set, not saved)
    // (team, unit id) of every live unit with a team, sorted; built in phase A and on read (not saved: a pure
    // function of the units; units that died or left since are skipped at read time).
    std::vector<std::pair<uint32_t, ObjectId>> team_members_;
    std::vector<ObjectId> land_heads_;  // ground team heads (TeamTargeting), phase A scratch read in phase D
    // one TeamTargeting service per land team per tick at the team's container slot = the team's highest unit
    // index (head included), reached first in phase D's descending walk. Built in phase A, slot descending (ties: team).
    struct LandTeamSlot {
        uint32_t slot = 0;     // units_ index the service runs just before
        uint32_t team = 0;
        uint8_t serviced = 0;  // serviced this tick
    };
    std::vector<LandTeamSlot> land_teams_;
    std::vector<float> dim_x_, dim_y_, dim_y2_;              // OI tactical: diminishing-firepower spline (sorted)
    uint32_t next_serial_ = 1;
    uint32_t frame_ = 0;
    uint32_t cand_reserve_ = 16;
    CombatStats stats_;
    // per-tick parameters for the parallel phases (lambdas capture `this` only)
    const TreeSet* trees_ = nullptr;
    // the host's tree set (set_trees, and each tick), for detonations the host triggers between ticks
    const TreeSet* last_trees_ = nullptr;
    std::mutex ctx_mutex_;
    std::vector<std::unique_ptr<QueryContext>> ctx_all_;
    std::vector<QueryContext*> ctx_free_;
    QueryContext serial_ctx_;
    std::array<float, 10> weather_acc_{1, 1, 1, 1, 1, 1, 1, 1, 1, 1};  // L1 systems: weather accuracy per category
    // Land weather inaccuracy factor (2 - m) of a shot by a unit of `owner`; 1 when the owner is not weather-affected.
    float weather_scale(const ProjectileDesc& pd, int32_t owner) const {
        if (hooks_ && !hooks_->weather_affected(owner)) return 1.0f;
        const float m = weather_acc_[static_cast<uint32_t>(pd.category) < 10u ? static_cast<uint32_t>(pd.category) : 0u];
        return 2.0f - m;
    }
};

}  // namespace alamo::tactical::combat
