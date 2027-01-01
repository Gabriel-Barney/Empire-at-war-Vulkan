#pragma once

#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/combat/combat_data.hpp"
#include "alamo/tactical/combat/modifiers.hpp"
#include "alamo/tactical/combat/rocket.hpp"

namespace alamo::tactical::combat {

// Hooks the ability system (S9, engine/tactical/abilities) installs into the combat tick. Every call
// is made from a serial phase, in the order given, so implementations may draw from the synced RNG
// and call back into CombatSystem (no unit is added or removed while a hook runs).
// refixf t07 (TACTICAL_COMBAT §3.4, HOTSPOTS 0x2abcf0, SPACE_AVOIDANCE §5): the per-entry test of the projectile
// segment query, supplied by the host that owns the models. Called from the sweep phase (worker threads: read-only).
struct PreciseQuery {
    ObjectId victim = kNoObject;
    Vec3 a, b;               // the swept segment a -> b (world)
    uint32_t mask = 5;       // collision mask: 7 with Projectile_Does_Shield_Damage, else 5
    bool shield_up = false;  // shield points > 0: the victim's SHIELD mesh carries mask 2 (else 0) [port: no disable state]
    bool collide = true;     // model collide switch (§5.5): off while garrisoned
};
struct PreciseResult {
    float t = 1.0f;                     // segment fraction of the hit
    const std::string* mesh = nullptr;  // the struck sub-object's name (upper case); null: none recorded
};
enum class PreciseOutcome : uint8_t {
    NotModelled,  // no model data for this victim: the tree-box hit stands (the pre-t07 rule) [port]
    Miss,
    Hit,
};
using PreciseHitFn = std::function<PreciseOutcome(const PreciseQuery&, PreciseResult&)>;
// S8 t17 (FIGHTER_FLYING §4.10 A): the formation response-range test 0x4160a0(F, u, c, &Rr) of a kUnitScanQuery unit's
// formation (its squadron's, or its own). candidate = kNoObject: c = none (the scan cube). `range` = the unit's own
// Get_Max_Attack_Range R. Returns 0 (no response) or non-zero with rr = the response range Rr. Called from the parallel
// gather phase: must be read-only and thread-safe.
// asked through EngagementQueries::has_scan_range / scan_range (CombatSystem::set_engagement).

// S8 t01 (TACTICAL_GAPS 3.1 slot 43): answer of the host's obstacle-cell query for a LAND_OBSTACLE target.
enum class ObstacleCell : uint8_t {
    NoFootprint,  // the target occupies no passability cells (not stamped): the half-extent rule applies [port]
    Free,         // the cell containing the point is not one of the target's
    Occupied,     // the target is in that cell's hard-occupant list (0x59efa0)
};
// `query(target, p, centre)`: the cell containing p against `target`'s stamp; always writes that cell's centre (XY; z
// is free). Read-only: the targeting scan calls it from job workers.
using ObstacleCellFn = std::function<ObstacleCell(ObjectId target, Vec3 p, Vec3& centre)>;
// s78n t20 (FIGHTER_FLYING §4.11 E, 0x40edd0; MOVEMENT §4.3.2 item 7): the answer of the "can hit" query, in the order
// the three tests run. NoTarget: a dead / unknown attacker or target, or an attacker without a weapon range (retail
// skips members without TARGETING) - the formation rules read it as "can hit".
enum class CanHit : uint8_t { Yes = 0, NoTarget, OutOfMaxRange, InsideMinRange, LineBlocked };
// The land line-of-fire test 0x3b5ad0 (L1_S4_REMAINING §1.2): an active base shield holds exactly one of the two
// points. `shield_damage` false: one of the attacker's projectiles does no shield damage (only shields whose pack +0xc
// is set count [port: none]). Called from serial host code only.
// asked through EngagementQueries::has_shield_sides / opposite_shield_sides.

// mcx4 t23 (MCX4_T10_RE_ANSWERS §12 / §12a): the projectile behind a Take_Damage hit, for the damage listeners. `flight`:
// the shot's impact point, unit flight direction and damage are known (a direct hit); a queued Damage_Delay hit and a
// non-projectile hit carry none [port].
struct ListenerShot {
    int32_t projectile_desc = -1;
    bool flight = false;
    Vec3 pos, dir;
    float damage = 0.0f;
};

class CombatHooks {
public:
    virtual ~CombatHooks() = default;
    // After phase A (modifier purge / caches), before upkeep and targeting.
    virtual void begin_tick(uint32_t /*frame*/) {}
    // Phase D start, before the first unit (non-combat objects such as team containers).
    virtual void before_units(uint32_t /*frame*/, SimRng& /*rng*/) {}
    // Phase D per unit (newest first): before targeting (ability countdown) ...
    virtual void unit_begin(ObjectId /*id*/, uint32_t /*frame*/, SimRng& /*rng*/) {}
    // ... after targeting, before the hardpoints fire (pending targeted ability, special abilities).
    virtual void unit_after_targeting(ObjectId /*id*/, uint32_t /*frame*/, SimRng& /*rng*/) {}
    // Fire gate (0x397e00 / 0x394eb0): may swap the projectile (ion/lucky override) or forbid the
    // shot (a unit with ION_CANNON_SHOT / LUCKY_SHOT active fires only at its ability target).
    virtual bool shot_allowed(ObjectId /*shooter*/, ObjectId /*target*/, int32_t /*target_hp*/, int32_t& /*projectile*/) {
        return true;
    }
    // OI abilities (REMAINING_GAPS §5.5): the special-weapon state gate of Fire_At (0x3825b0 steps 1 and 4: the Blast
    // counter, SAP pack +0x394). `hardpoint` = the firing hard point (nullptr: the unit's own weapon). False refuses the
    // shot; may replace `projectile` (Blast_Ability_Fire_Projectile_Type) and set `damage_scale` (the shot's damage =
    // (hard point damage > 0 ? it : projectile damage) x damage_scale). Called before shot_allowed; no draws.
    virtual bool fire_gate(ObjectId /*shooter*/, const HardpointDesc* /*hardpoint*/, int32_t& /*projectile*/,
                           float& /*damage_scale*/) {
        return true;
    }
    // ... after the shot spawned (before shot_fired), same `hardpoint`: the Blast counts its charged shots.
    virtual void fire_done(ObjectId /*shooter*/, const HardpointDesc* /*hardpoint*/, uint32_t /*frame*/) {}
    // On_Shot_Fired (0x3a06a0): ion one-volley, stealth break.
    virtual void shot_fired(ObjectId /*shooter*/, ObjectId /*target*/, int32_t /*target_hp*/, int32_t /*projectile*/,
                            uint32_t /*frame*/) {}
    // S10-int (R3 hookup, host): world positions of hardpoint `hardpoint`'s fire bones A / B from the animated
    // pose (ANIM_PARTICLES 0.1: projectile spawn points read animated bones). Return true after writing both
    // (b = a when the hardpoint has no bone B); false keeps the HardpointDesc offsets (no draw either way).
    virtual bool fire_bones(ObjectId /*shooter*/, uint32_t /*hardpoint*/, Vec3& /*a*/, Vec3& /*b*/) { return false; }
    // Take_Damage step 11 (lucky shot): returns the extra CAUSE_DAMAGE factor (1 = none) and may move
    // a hull hit onto a hardpoint.
    virtual float lucky_shot(ObjectId /*source*/, ObjectId /*victim*/, int32_t& /*hardpoint*/, Vec3 /*impact*/,
                             bool /*has_impact*/) {
        return 1.0f;
    }
    // Take_Damage step 13 (style Take_Damage special abilities): true cancels the damage. `rng` is
    // null outside a tick unless bind_rng() was called; listeners that need draws then do nothing. `shot` is the
    // projectile behind the hit (projectile_desc -1: not a projectile hit); a listener may launch_projectile from here
    // (Redirect_Blaster's redirected / blocked shot): the projectile step works on a copy of the hit projectile.
    virtual bool damage_listener(ObjectId /*victim*/, ObjectId /*source*/, const ListenerShot& /*shot*/, uint32_t /*frame*/,
                                 SimRng* /*rng*/) {
        return false;
    }
    // mcx4 (MCX4_T11_T12_RE_ANSWERS §B4): `id`'s current primary clip is the crouched move (clip type 0x43); its own weapon
    // then fires only inside CombatConfig::crouch_move_fire_angle_cutoff. Serial fire step. Default: never.
    virtual bool crouch_moving(ObjectId /*id*/) const { return false; }
    // #263 (docs/re/WEAPON_CLIP_GATES.md, 0x54d090 after the gate 0x54c910): `id`'s animation clips hold its own weapon's
    // fire this service (anim::weapon_clip_hold). `contained`: garrisoned or in limbo (obj +0x3a7); `turret`: a TURRET
    // behaviour (obj +0x33d). The hard points (Fire_At 0x3825b0) have no clip gate. Serial fire step. Default: never.
    virtual bool clip_holds_fire(ObjectId /*id*/, bool /*contained*/, bool /*turret*/) const { return false; }
    // mcx4 (MCX4_T10_RE_ANSWERS §15, own-weapon inaccuracy 0x549f80): `shooter` is corrupted by a Corrupt_Systems ability
    // (its CORRUPT_SYSTEMS pack): true with `radius` = that ability's Inaccuracy_Radius, which replaces the fixed
    // inaccuracy radius of its own weapon (unscaled; the ability override too). Serial fire step. Default: never.
    virtual bool corrupt_inaccuracy(ObjectId /*shooter*/, float& /*radius*/) const { return false; }
    // Set_System_Online(hp, offline) (0x384d00), after the combat-side offline effects. `destroyed` = the hardpoint
    // was shot down (else disabled by the station-upgrade copy, legacy docs/re/HARDPOINT_DISABLED.md §3). `last_of_kind` = no
    // functioning hardpoint of the kind remains (Count_Functioning_Hardpoints 0x397c10). Default: nothing.
    virtual void hardpoint_offline(ObjectId /*owner*/, uint32_t /*index*/, HardpointKind /*kind*/, bool /*last_of_kind*/,
                                   bool /*destroyed*/, uint32_t /*frame*/) {}
    // Set_System_Online(hp, online) (0x384d00, legacy docs/re/HARDPOINT_DISABLED.md §9): a hardpoint was repaired to max health
    // (the only online caller), after the combat-side online effects (shield regen block cleared). No live-count
    // check: any one hardpoint of the kind runs it.
    virtual void hardpoint_online(ObjectId /*owner*/, uint32_t /*index*/, HardpointKind /*kind*/, uint32_t /*frame*/) {}
    // Die step 2 (before the death signal): emitter removal, ability effects.
    virtual void unit_dying(ObjectId /*id*/, uint32_t /*frame*/) {}
    // Ion stun applied (DEFEND is switched off).
    virtual void ion_stunned(ObjectId /*id*/, uint32_t /*frame*/) {}
    // After dead units were compacted away (end of tick, remove_unit).
    virtual void units_removed() {}
    // Fog of war (legacy docs/re/FOG_OF_WAR.md §5.2 FOW_Object_Hidden for `player`, with `force`): true = `target` is hidden. The
    // host fills it from its FogOfWar (the battle: TacticalBattle::fog_object_hidden). Unlike the hooks above this
    // query is ALSO called from the PARALLEL gather phase C (targeting filter step 4, TACTICAL_COMBAT 2.3, force 1
    // since OI tactical - TACTICAL_GAPS 5.8: AI shooters too) and from const queries (special-weapon can-fire,
    // force 1): it must be read-only and thread-safe. Default: nothing is hidden (no fog).
    virtual bool target_hidden(int32_t /*player*/, ObjectId /*target*/, bool /*force*/) const { return false; }
    // L1 systems (legacy docs/re/L1_S4_REMAINING.md §3.3): the victim's ion-storm lockout - its shields absorb nothing (0x549ac0).
    // Called from Take_Damage (serial phases / host calls). Default: never.
    virtual bool ion_storm_shields_down(ObjectId /*victim*/, uint32_t /*frame*/) const { return false; }
    // s78n t05 (HERO_CLASH §7, 0x395c10 step 6): `id` is a build pad whose under-construction or finished content is set
    // and alive (retail clears the slot in the frame the content dies). Read by the convert victim test (serial
    // detonation step). Default: no build pads.
    virtual bool occupied_build_pad(ObjectId /*id*/) const { return false; }
    // cu8 t01 (L1_S4_REMAINING §3.2, TACTICAL_GAPS §7.4): `player` is weather-affected (no Weatherproof entry). The land
    // weather accuracy factor applies only to shooters of such players. Called from the fire step (serial). Default: yes.
    virtual bool weather_affected(int32_t /*player*/) const { return true; }
    // cu8f t02 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.4, EnergyPool::Absorb 0x56c230): a projectile with Projectile_Does_Energy_Damage
    // and Projectile_Disables_Engines_When_Power_Drained took energy > 0 from `victim`'s pool (Take_Damage step 15, after
    // the shield steps). The host disables the engines for `seconds` (Locomotor_Set_Engines(destroyed 0, t): expiry =
    // max(old, now + int(FPS x t))), stops the current move and turns the moving, then the idle engine loop off. Called
    // from Take_Damage (serial phases / host calls). Default: nothing.
    virtual void engines_drained(ObjectId /*victim*/, float /*seconds*/, uint32_t /*frame*/) {}
    // OI abilities: a detonation effect / stun on `id` (serial phases, after the combat-side state changed).
    virtual void unit_effect(ObjectId /*id*/, UnitEffect /*effect*/, int32_t /*player*/, Vec3 /*point*/, uint32_t /*frame*/) {}
    // ---- s78f t03 (TACTICAL_COMBAT §3.1.1 "Targeting states, slots 47 / 48 and team copies") ----
    // Slot 47 (0x569540 / 0x569400, the attack-idle pose) on `id`: called with `arg` 1 at state 4 and on the own-weapon
    // "needs to turn" path, with 0 by a team container for its members (serial phase D). The host plays clip 6 Attack
    // Idle (index 0, looping, speed 1) when (`arg` 0 or Locomotor_Has_Animation_Priority clear), the unit is not moving
    // and its current clip is not a flinch, Attack or Attack Idle; the blend is ONE synced Get_Float(0.2, 0.75) from
    // `rng`, drawn only then. Default: nothing (no draw).
    virtual void attack_idle(ObjectId /*id*/, bool /*arg*/, uint32_t /*frame*/, SimRng& /*rng*/) {}
    // The targeting service turned `id` (the facing snap 0x394440 or the [port] turn step): the new facing (a level unit
    // vector) for the host's locomotor (serial phase D). Default: nothing.
    virtual void facing_set(ObjectId /*id*/, Vec3 /*facing*/) {}
    // 0x62d400: the turn request alone uses the bonus on a crush-flee path.
    virtual float infantry_turn_multiplier(ObjectId /*id*/) const { return 1.0f; }
    // #1248 (Service_Space 0x633ae0 [H]): the space targeting service asks the locomotor (behaviour 1) to turn in place to
    // `yaw_deg` (vf +0x218, the direction (cos, sin, 0) of the yaw). The host skips a suspended locomotor (vf +0x210
    // 0x42cd10: pack +0x260; [port] speed factor 0) and otherwise hands it to its turn-in-place (MovementSystem::
    // turn_in_place: a starship stops and turns at its rate, a fighter only in Dead_Stop). Serial phase D. No draws.
    // Default: nothing.
    virtual void turn_in_place(ObjectId /*id*/, float /*yaw_deg*/, uint32_t /*frame*/) {}
    // The unit's TURRET aim toward its current target (0x631cc0 / 0x632050) as the host models it: 1 the angles are
    // reached, 0 still slewing, -2 cannot aim (the aim yaw is beyond the rotate extent: 0x631cc0 false), -1 not modelled
    // or not aiming - [port] treated as reached. Serial phase D. Default: -1.
    virtual int8_t turret_aim_state(ObjectId /*id*/) const { return -1; }
    // The current yaw of the unit's TURRET in degrees, counter-clockwise from the bind pose (0x631210's +0x50). Read-only,
    // called from worker threads in phase B2.
    // Default: 0, not turned.
    virtual float turret_yaw(ObjectId /*id*/) const { return 0.0f; }
    // ---- s78f t08 (TACTICAL_COMBAT §3.1.1 "s78f t08 answers") ----
    // The unit's pending targeted ability (TD +0x148, written only by slot 38 0x5688f0: an Order_Attack with an ability
    // CRC, or the autofire driver's pick): its target while one waits for range, else kNoObject. Read-only (serial
    // phase D). Default: none.
    virtual ObjectId pending_ability_target(ObjectId /*id*/) const { return kNoObject; }
    // The deploy request 0x391260 (Walk vf +0x118(1): the Deploy transition) from the targeting service's auto-deploy
    // check 0x568e60 or slot 47's Auto_Deploys branch. The host refuses it without Deploys, a Walk locomotor or while a
    // deploy is pending. Serial phase D. Default: nothing.
    virtual void request_deploy(ObjectId /*id*/, uint32_t /*frame*/) {}
};

// Task force range signals (0x5fe5d0): entering targeting state 4 (0x1E) or a hardpoint's first successful
// primary shot (0x20). A team member reports on its container. The formation attack target takes precedence.
struct AttackStateEvent {
    ObjectId unit = kNoObject;
    ObjectId target = kNoObject;
    bool hardpoint = false;
};

// Unit flags (subset of the original's +0x3a0..+0x3b4 bytes).
enum UnitFlag : uint32_t {
    kUnitDead = 1u << 0,
    kUnitInvulnerable = 1u << 1,       // +0x37d: only kinds 0 and 13 pass
    kUnitCannotDie = 1u << 2,          // +0x3a1 bit 0x80
    kUnitStealthed = 1u << 3,          // 0x39b140
    kUnitUnderConstruction = 1u << 4,
    kUnitRetreating = 1u << 5,
    // tru1 t02 (TRU1_A_RE_ANSWERS A2 / A3): an AFFECTED_BY_SHIELD unit straddles the wall of an active hostile base
    // shield (pack +0x18 set). Written only by service_base_shields; Take_Damage step 6 multiplies by
    // Base_Shield_Vulnerability_Modifier, and TARGETING / WEAPON / TURRET are suspended (the unit is idle).
    kUnitInBaseShield = 1u << 6,
    // [port] the untargetable marker of the port's dummy targets (never a scan candidate, skipped by the port-only
    // victim filters). No longer the +0x3a1 & 0x10 stand-in - Blast sets kUnitIncognito, and Take_Damage's
    // CAUSE_DAMAGE rule reads only that bit.
    kUnitSkipTargeting = 1u << 7,
    kUnitGarrisoned = 1u << 8,
    kUnitConverted = 1u << 9,          // obj +0x3a2 bit 4: converted-unit decay (4.10)
    kUnitLocomotorBusy = 1u << 10,     // locomotor vfunc +0x2b0 (hyperspace jump ...): no ion stun
    // S9 t04 (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.2): walking-deployed (locomotor pack +0x2b3) or Deployed (walk
    // state 0x19). Set by the ability system's DEPLOY [port: on = deploying / deployed]. S8 t11 (TACTICAL_COMBAT §3.1.1
    // "Step 3 correction"): Is_Deployed_Or_Deploying = the walking-deployed flag or Walk state 0x19 only, so a unit in a
    // deploy transition (kUnitDeployTransition: 0x18 / 0x1A) does not count as deployed (deployed_or_deploying, the
    // death-clone remap).
    kUnitDeploying = 1u << 11,
    // S9 t04 (§1.5): an active INFECTION behaviour (0x54, suspend counter 0). Mirrors the behaviour state
    // (attached by a Causes_Infection hit or a spread, cleared while suspended); set_flag(kUnitInfected) attaches /
    // suspends it like the behaviour calls. Read by the death-clone remap.
    kUnitInfected = 1u << 12,
    // S7 t14 (MOVEMENT §3.1.1 step 6): TARGETING / WEAPON / SPECIAL_WEAPON suspended (Disable, suspend count +1) while
    // the unit is on its jetpack (the host mirrors MovementSystem's UnitView::secondary_locomotor). The unit neither
    // acquires targets nor fires its own weapon; orders and targets are kept. S8 t12 (MOVEMENT §3.2): the hardpoints are
    // NOT suspended - they keep their last target and still count down / fire (the deploy flags hold them). S7 t15 A2:
    // the WeaponBehavior recharge keeps elapsing
    // (the first service after the suspension subtracts every frame since the last one). [port] a flag stands for the
    // counter: the swap disables once (never twice) and the swap back enables (count - 1, floor 0).
    kUnitWeaponsSuspended = 1u << 13,
    // S8 t08 (TACTICAL_COMBAT §3.1.1): the walk locomotor is in a deploy transition (state 0x18 Deploying or 0x1A
    // Undeploying, 0x39a400 / 0x39b2a0) - a Deploys unit with a locomotor neither fires its own weapon nor counts its
    // weapon hardpoints down. Set by the ability system from the Walk deploy window (TacticalBattle::oi_deploy_sync).
    kUnitDeployTransition = 1u << 14,
    // S8 t11 (TACTICAL_COMBAT §3.1.1 "Gate details" step 6), mirrored by the host from the locomotor before each tick:
    // locomotor state 0x1C (fighter Idle) - the own weapon holds fire unless Can_Fighter_Fire_When_Idle; and state 0x16
    // on a locomotor whose vf +0x240 is true (Flying, JetPack, LandBomber, Starship) - the own weapon holds fire.
    // Derived state: not hashed (the locomotor state is MovementSystem's).
    kUnitFighterIdle = 1u << 15,
    kUnitHoverRest = 1u << 16,
    // S8 t11 (Gate details "ROCKET_ATTACK detection"): ROCKET_ATTACK (11) is active in any Unit_Abilities_Data position
    // (0x39b950 reads the per-type slot filled from every entry). The host mirrors the ability system's state; slots 0 / 1
    // are also read directly. Derived state: not hashed.
    kUnitRocketAttack = 1u << 17,
    // S8 t17 (FIGHTER_FLYING §4.10 A, TACTICAL_COMBAT §2.2): the unit's formation answers the response-range test
    // 0x4160a0 (a space fighter / squadron member with a formation record; a land unit or squad container with a
    // land formation record, not deployed): its scan asks the engagement scan_range for the cube R + Rr (land: else R with a
    // TURRET, else 0) and for candidates beyond R. Mirrored by the host before every tick; derived state, not hashed.
    kUnitScanQuery = 1u << 18,
    // S8 t25 (LOB_SOLVER §3.5 apply / release): TARGETING alone disabled (slot 9) - the Grenade_Attack / Remote_Bomb throw
    // from the apply to the toss animation's end or interruption. The unit acquires no target (decide skipped); its
    // targets are kept and the weapons are serviced as usual [M: whether retail's WEAPON fires at the kept target].
    // Set / cleared by the ability system; saved and hashed with the other flags.
    kUnitTargetingSuspended = 1u << 19,
    // s78f t03 (TACTICAL_COMBAT §3.1.1 "Targeting states"), mirrored by the host before every tick: the locomotor is
    // moving (0x39ade0 / vf +0x1a8: an order in progress); and the model has an Attack (type 5) clip (0x397ae0(obj, 5)
    // != 0). A moving land unit without TURRET attacks (state 4) only without Attack clips. Derived state: not hashed.
    kUnitMoving = 1u << 20,
    kUnitAttackClip = 1u << 21,
    // s78n t05 (HERO_CLASH §8.2, TACTICAL_COMBAT §5.4.3 item 5): obj +0x3a2 & 0x08 - a vehicle taken over by a vehicle
    // thief. Set by the boarding (host), never cleared (owner changes keep it). Read by the Bribe accept (step 6, on T)
    // and the convert-projectile victim test (0x395c10 step 2). Saved and hashed with the other flags.
    kUnitStolenVehicle = 1u << 22,
    // s78n t05 / t12 (HERO_CLASH §8.2, §8.4): obj +0x3a1 & 0x10 "incognito", set by the vehicle-thief boarding (on the
    // boarded vehicle) and by the Blast ability's apply (on the user) - not a candidate of the target scans (§2.3 item
    // 1, the hardpoint pick 0x385190), no auto-acquire of its own (targeting services, the hardpoint auto-scan
    // 0x387400), CAUSE_DAMAGE for a non-projectile source (§3.6 step 5). Cleared only by Take_Damage (take_damage_inner,
    // §8.4.1: on the victim for a non-projectile source or a projectile aimed at it; on a projectile's shooter; on a
    // non-projectile source that has it) and by MaximumFirepower's end 0x707390. [port] a bit of its own beside
    // kUnitSkipTargeting (the port's dummy-target marker). Saved and hashed.
    kUnitIncognito = 1u << 23,
    // s78n t06 (HERO_CLASH §3.1 / §5): obj +0x3b4 "in a hero clash", set on the two duelling hero objects (not their team
    // containers) by the host's HeroClashManager and cleared at the release. While set: the unit's TARGETING is suspended
    // and its current target dropped (the targeting services' clash test), its movement orders are locked (host), and
    // every target / fire / ability accept between it and others applies the pairing rule (clash_allows). Area damage is
    // not filtered. Saved and hashed with the other flags.
    kUnitHeroClash = 1u << 24,
    // s78n t06 review (A1_READINGS §28.9 item 4): the clash's share of the movement lock was released by a Lua
    // Unlock_Current_Orders through the hero's land TEAM object (retail decrements each locked member's counter, so the
    // duelling hero moves again while +0x3b4 stays set). Read only by the host's movement lock; cleared with
    // kUnitHeroClash. Saved and hashed with the other flags.
    kUnitHeroClashUnlocked = 1u << 25,
    // s78n t11 (TACTICAL_COMBAT §5.4.6 item 4.3): the walk locomotor is in state 0x18 Deploying (vf +0x130), which
    // kUnitDeployTransition (0x18 or 0x1A) cannot tell from Undeploying. Read by the slot 43 / 46 extents
    // (footprint_extents: the _Deployed extents apply in 0x18 and 0x19, not in 0x1A). Set by the ability system with
    // kUnitDeployTransition (set_deploy_state). Saved and hashed with the other flags.
    kUnitDeployingIn = 1u << 26,
    // s78n t20 batch 2 (MOVEMENT §5.3 "Hover in full", readers 0x567c50 / 0x5662b0 / 0x38d730): a Hover_Height unit whose
    // hover state (pack +0x2a8) is 1, raised. A melee attacker (Targeting_Max_Attack_Distance <= Melee_Cutoff_Range)
    // neither acquires it (candidate filters), keeps it (current-target validation) nor is given it (Order_Attack C step
    // 1). Mirrored by the host from MovementSystem::hover_state before every tick; derived state, not hashed.
    kUnitHoverRaised = 1u << 27,
    // STY1 t01 (docs/re s78j [H]): Lua Prevent_All_Fire - TARGETING and every weapon (own weapon and hardpoints) are not
    // serviced, as for a stunned unit; orders and targets are kept, the recharge still elapses. Mirrored by the host from
    // the script bridge before every tick; derived state, not hashed.
    kUnitScriptNoFire = 1u << 28,
    // STY1 t01 (legacy docs/re/STY1_OBJECT_SETTERS_RE_ANSWERS.md §4): Lua Set_In_Limbo - obj +0x3a7 written alone (no model hide, no
    // weapon suspend, no list removal). Wherever retail reads +0x3a7 as "contained / hidden" the port reads kUnitContained
    // (garrisoned or limbo): no damage, not a candidate / valid target / attack order target, no collision, no infection. Set
    // by the host from the script bridge before every tick; saved and hashed with the other flags.
    kUnitInLimbo = 1u << 29,
    // mcx6 (legacy docs/re/STORY_REWARDS_GALACTIC.md §1.20): the story reward DISABLE_SPECIAL_STRUCTURE's bit (obj +0x3a1 bit 0x04).
    // A BASE_SHIELD generator with it set is off at its next base-shield service (Evaluate_State 0x56bb00); cleared, it
    // comes back after Base_Shield_Delay_Time. Saved and hashed with the other flags.
    kUnitShieldStoryOff = 1u << 30,
};
inline constexpr uint32_t kUnitContained = kUnitGarrisoned | kUnitInLimbo;
// Mirrors the host rewrites before every tick (left out of hash_units).
inline constexpr uint32_t kUnitHostMirrorFlags = kUnitFighterIdle | kUnitHoverRest | kUnitRocketAttack | kUnitScanQuery |
                                                 kUnitMoving | kUnitAttackClip | kUnitHoverRaised | kUnitScriptNoFire;

struct UnitSpawn {
    ObjectId id = kNoObject;
    uint32_t desc = 0;
    int32_t owner = -1;
    Vec3 position;
    Vec3 facing{1.0f, 0.0f, 0.0f};
    uint32_t team = 0;              // squad / team container (0 = none)
    bool team_leader = false;       // Mod_Multiplier squad-minimum rule
    // s78g t06 (TACTICAL_COMBAT §3.6 step 2): the team the Take_Damage redirect / share rules count when `team` is 0 (a
    // space squadron member: its team takes no other combat team rule in this port). 0 = `team`.
    uint32_t damage_team = 0;
    ObjectId damage_parent = kNoObject;  // parent container that takes this unit's damage [M]
    float health_fraction = 1.0f;
    uint32_t flags = 0;
    UnitAbilityState ability_state;  // #417: the abilities module's state of the type's first two slots (activity off)
};

// tru1 t02 (TRU1_A_RE_ANSWERS A4): DamageRequest::hardpoint of a projectile that struck a base shield's dome mesh
// `shield` (the name Take_Damage step 15a tests). The victim is the generator; step 15a absorbs everything.
inline constexpr int32_t kHardpointBaseShieldDome = -3;

struct DamageRequest {
    ObjectId victim = kNoObject;
    float amount = 0.0f;
    uint16_t damage_type = kNoTypeId;
    uint8_t kind = kKindNormal;
    ObjectId source = kNoObject;
    bool source_is_projectile = false;
    // set by the team recursion of a self hit (source == victim: STIM_PACK) that is redirected to / shared with
    // teammates - the teammates' hits stay the user's own damage: no kill credit, no damage-record source, no final-blow
    // owner for it ([port], as for the self hit itself). Callers leave it false.
    bool self_origin = false;
    // s78n t12 (HERO_CLASH §8.4.1 step 8): the target (projectile pack +8) of the projectile that deals this damage,
    // kNoObject when it has none. Only a projectile aimed at the victim clears the victim's incognito bit (splash and
    // stray hits keep it). Read only with source_is_projectile.
    ObjectId projectile_target = kNoObject;
    int32_t projectile_desc = -1;
    int32_t hardpoint = -1;  // index within the victim's hardpoints (the "hardpoint name")
    bool no_team = false;
    bool has_impact = false;  // impact point known (projectile hits): lucky-shot hull re-route
    Vec3 impact;
    // a direct projectile hit's flight direction (unit) and the shot's own damage, for the damage listeners
    // (ListenerShot; Redirect_Blaster's arc and re-launch). has_flight false: none (delayed and non-projectile hits).
    bool has_flight = false;
    Vec3 shot_dir;
    float shot_damage = 0.0f;
};

struct DamageResult {
    bool applied = false;     // passed the gates
    float after_multipliers = 0.0f;  // amount after steps 4-12
    float absorbed = 0.0f;    // shield points removed (shield-armor space)
    float to_hardpoint = 0.0f;
    float to_hull = 0.0f;     // hull points removed (hull-armor space)
    // A1_READINGS §30.2 [H]: the actual hull loss hullBefore - hullAfter, hullAfter clamped to >= 0 (the original's health
    // setter clamps); 0 when the cannot-die restore ran. DAMAGE_TRACKING records absorbed + this.
    float hull_lost = 0.0f;
    float hull_armor_factor = 1.0f;
    bool killed = false;
    bool cancelled = false;  // a Take_Damage listener (redirect / absorb) cancelled the hit
    float energy_absorbed = 0.0f;
    // #367 (Take_Damage 0x3a9e30's out flag [H], docs/re/HIT_FLINCH.md §2): a shield (the base shield's dome, or SHIELDED)
    // absorbed at least the damage left. Apply_Direct_Damage then takes the shield-hit particle and no flinch. The energy
    // pool never sets it.
    bool shield_absorbed_all = false;
};

struct DeathEvent {
    ObjectId id = kNoObject;
    ObjectId killer = kNoObject;
    uint8_t kind = kKindNormal;  // damage kind of the killing hit
    // Death_Clone type to spawn (host; consumes an id), -1 none (kind 15, death clones off). When no list
    // matched this is the dying unit's own UnitDesc::object_type (0x29f270 clones the dying type).
    int32_t death_clone = -1;
    // the final death-clone key K of Die step 8 (after the remap and the existence check), -1 when no clone.
    // The host's infantry corpse path (S9 §1.6) reads it (K != 4).
    int32_t clone_key = -1;
    int32_t death_projectile = -1;  // Death_Projectiles entry fired (ProjectileDesc index), -1 none
    bool spin_away = false;      // OI abilities: DeathBehavior Initialise spin-away decision (TACTICAL_GAPS §1.9)
};

// OI abilities: Die step 7 world removal (0x391310, TACTICAL_GAPS §1.9): objects the host creates for a death, in
// order (each consumes an id). respawn: Tactical_Respawn_Time_In_Secs (same type, created at `due_frame`); otherwise
// a Destruction_Survivors pick (owner rule 0x3751a0: the dying owner if its faction may own the type, else the first
// player in list order whose faction can - the host decides; `owner` is the dying object's owner).
struct SurvivorEvent {
    ObjectId dead = kNoObject;
    int32_t type = -1;  // host TypeIndex
    int32_t owner = -1;
    Vec3 position, facing;
    bool respawn = false;
    uint32_t due_frame = 0;
};

// A hardpoint was destroyed (in event order; the host spawns Death_Explosion_Particles, then
// Death_Breakoff_Prop for live destruction, each consuming an object id; render applies B.10).
struct HardpointEvent {
    ObjectId owner = kNoObject;
    uint32_t index = 0;  // HardPoints list index
    HardpointKind kind = HardpointKind::DummyArt;
    bool owner_dying = false;    // killed by the owner's Die (still "live destruction" in vanilla)
    bool last_of_kind = false;   // last live hardpoint of this kind on the owner
    int32_t explosion_type = -1, breakoff_type = -1;
};

// vis1 t08 (ABILITY_PARTICLES §3, presentation only: never hashed, saved or read by the sim): one successful stun of a
// land stun detonation's victim, with the detonating projectile's ProjectileDesc index (its type's
// Projectile_Stun_Spawn_Effect plays on the victim, one per stun call). Serial 1, 2, ... (the host's cursor).
struct StunVisualEvent {
    uint32_t frame = 0;
    ObjectId victim = kNoObject;
    uint32_t projectile = 0;
    uint32_t serial = 0;
};

// One applied Take_Damage call (for the tactical AI's damage tracking). Filled in call order inside
// the serial phases (delayed damage, unit updates, projectile commit) and by host calls; cleared at
// the start of each tick. Hits stopped by the gates or cancelled by listeners are not reported.
struct DamageEvent {
    ObjectId victim = kNoObject;  // after parent / team redirection (one event per damaged unit)
    ObjectId source = kNoObject;
    int32_t source_owner = -1;    // -1 when the source is unknown or already removed
    bool source_is_projectile = false;
    int32_t projectile_desc = -1;
    uint8_t kind = kKindNormal;
    int32_t hardpoint = -1;       // hardpoint that took the damage (-1 = hull)
    float after_multipliers = 0.0f;
    float absorbed = 0.0f, energy_absorbed = 0.0f, to_hardpoint = 0.0f, to_hull = 0.0f;
    float hull_lost = 0.0f;  // DamageResult::hull_lost (A1_READINGS §30.2)
    bool killed = false;
    uint32_t frame = 0;
    // #2665: live sweep diagnostic only, never read by gameplay or saved. Zero after restore.
    // Team share x TAKE_DAMAGE x CAUSE_DAMAGE x Get_Damage_Multiplier at impact, before the victim can die.
    float sweep_scale = 0.0f;
};

// S10-int (R4 hookup): one projectile detonation, for the host's PARTICLE objects (TACTICAL_COMBAT 3.3 expiry,
// 3.5 step 4 visuals). Filled in the serial commit phase (projectile serial order); cleared each tick.
struct HitEvent {
    ObjectId victim = kNoObject;   // kNoObject: lifetime / distance expiry or a ground hit (no victim)
    ObjectId shooter = kNoObject;
    int32_t owner = -1;
    uint32_t projectile_desc = 0;
    Vec3 position;                 // impact point (expiry: the projectile's position)
    bool absorbed = false;         // absorbed by shields (shield-hit list, Absorbed_By_Shields particle)
    bool armor_reduced = false;    // hull armor factor <= 0.75 (armor-reduced detonation particle)
    bool delayed = false;          // Projectile_Damage_Delay_Secs: damage queued, absorption unknown [port]
    int32_t pick = -1;             // the synced pick from the victim's (shield-)hit-particle list, -1 none
    // tru1 t08 (TRU1_A_RE_ANSWERS B1): no victim, land ground / water hit (0x4cb070) - the host spawns
    // Projectile_Ground_Detonation_Particle at `position`; false with no victim = an expiry or a commanded
    // detonation (Projectile_Lifetime_Detonation_Particle). No fallback between the two particles.
    bool ground = false;
    // no victim, a commanded detonation 0x4caea0 (detonate_projectile: the laser-defense zap 0x716230, the
    // remote bomb) - the lifetime particle; the renderer's zap detection does not count it as a hit.
    bool commanded = false;
    // #367 (Apply_Direct_Damage 0x4c73d0 -> flinch 0x62dde0 [H]): the direction a victim flinches from, the projectile's
    // LastKnownVelocity (ProjectileBehavior +0x98) at the hit. A rocket's last move; a straight shot moves along its
    // direction ([port] a lobbed grenade's arc tangent is not kept: its launch direction). Zero without a victim.
    Vec3 travel;
};

// OI fog: one shot that reached the post-shot hook (On_Shot_Fired 0x3a06a0, from HP_Fire_At and WeaponBehavior
// vf6), in fire order inside the serial unit phase; cleared each tick. The fog flashes the shooter's footprint on
// the target owner's grid (REVEAL vf26, TACTICAL_GAPS 5.1). Not part of any hash.
// S8 t30 (TACTICAL_COMBAT §3.1.1, LobbingSuperweaponBehavior 0x4ea6f0): presentation of the lobbing charge-up - the turret
// aimed and the charge-up started (charged false: Lobbing_Superweapon_SFXEvent_Chargeup + Chargeup_Particle), or the
// charge-up ended (charged true: Lobbing_Superweapon_SFXEvent_Fire). Not hashed.
struct LobEvent {
    ObjectId id = kNoObject;
    bool charged = false;
    uint32_t frame = 0;
    Vec3 point;  // the ordered point
};

struct ShotEvent {
    ObjectId shooter = kNoObject;
    ObjectId target = kNoObject;
    int32_t target_owner = -1;  // at fire time
    // aud1 t04 (presentation): the CombatData::hardpoints index of the firing weapon hardpoint (-1 = the unit's own
    // WeaponBehavior weapon) and the serial of the projectile the shot spawned (the host's Fire_SFXEvent lookup).
    int32_t hardpoint = -1;
    uint32_t serial = 0;
};

// Damaged_Smoke_Asset_Name attachment (0x3ab890): hull crossed 75 % or 50 % downward in one hit.
struct SmokeEvent {
    ObjectId id = kNoObject;
    uint8_t percent = 75;
};

struct ProjectileView {
    uint32_t serial = 0;
    ObjectId shooter = kNoObject, target = kNoObject;
    int32_t target_hp = -1;
    Vec3 pos, dir;
    float damage = 0.0f, max_travel = 0.0f;
    // S9
    uint32_t desc = 0;
    int32_t owner = -1;
    float travelled = 0.0f;
    ProjectileCategory category = ProjectileCategory::Default;
    bool alive = true;
    // Presentation (render snapshot, read-only): current speed per frame (pos advances by dir x speed each flight step;
    // 0 for an armed bomb) and the spawn frame.
    float speed = 0.0f;
    uint32_t spawn_frame = 0;
    // a grenade (category 3) flying the closed-form parabola (pos / dir are the last step's point and chord;
    // speed = the launch speed s), and a sticky grenade that stopped: attached to `stuck_to` (kNoObject: resting).
    bool lob = false;
    bool stuck = false;
    ObjectId stuck_to = kNoObject;
};

// a spline rocket's flight state (projectile data pack fields of legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.4.1).
struct RocketView {
    bool planned = false;      // +0x30 set (the initial plan ran)
    float s = 0.0f;            // +0x38 RocketDistanceAlongSpline
    float budget = 0.0f;       // +0x54 RocketMaxFlightDistance
    Vec3 fire_at;              // +0x3c FireAtPosition
    Vec3 launch;               // +0x80 launch point
    Vec3 last_velocity;        // +0x98 LastKnownVelocity
    const RocketSpline* path = nullptr;
};

// L1 systems: a projectile launched by a host system that is not a combat weapon (special weapons, lobbing
// superweapons, bombardment / bombing-run shells; engine/tactical/abilities special_weapons.hpp). [port] No
// draws: no muzzle / inaccuracy / recharge (those belong to the launching system); flies straight from `from`.
struct ProjectileLaunch {
    ObjectId shooter = kNoObject;  // the launching object (need not be a combat unit; damage source / killer)
    int32_t owner = -1;            // projectile owner (hostility for the sweep, area damage)
    uint32_t projectile = 0;       // ProjectileDesc index
    Vec3 from;
    ObjectId target = kNoObject;   // a combat unit: aimed at its position with linear lead; kNoObject: `point`
    int32_t target_hp = -1;        // hardpoint of the target (-1 = none / the projectile's own routing)
    Vec3 point;                    // ground / space point when target == kNoObject (detonates there on expiry)
    float damage = -1.0f;          // < 0: the ProjectileDesc's
    // OI abilities: a BOMB / grenade timer (Bomb_Countdown_Seconds, Grenade_Explode_Timer): >= 0 makes the shot sit
    // at `from` and detonate when the fuse ran out (lifetime expiry, area damage + detonation effects) [port: no
    // flight for armed bombs]. < 0: normal flight.
    float fuse_seconds = -1.0f;
    // S8 t04 (LOB_SOLVER §5, abilities Grenade_Attack / Remote_Bomb): the BOMB timer runs while the shot flies instead of
    // placing it at `from` - a category-3 projectile is tossed on the lob solver's arc (launch_projectile's grenade
    // branch) and `fuse_seconds` >= 0 sets it off wherever it is (in flight, stuck or resting). Without `toss` a
    // category-3 launch with a fuse is still placed; one without a fuse always takes the grenade branch.
    bool toss = false;
    // mcx4 t23 (MCX4_T10_RE_ANSWERS §12, 0x4cca10): a shot sent on by Redirect_Blaster. Its travel limit is the type's
    // Projectile_Max_Flight_Distance (0: the lifetime rule), not the aim distance; with no `target` it flies along `dir`
    // (unit) from `from` (a blocked shot) instead of toward `point`.
    bool sent_on = false;
    Vec3 dir{1.0f, 0.0f, 0.0f};
};

// cu8k t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.7 items 1-3): Saber_Throw's thrown saber, a category-8 LIGHT_SABER projectile.
// Spawned at `from` (the throw), owned by the thrower; FireAtPosition = `fire_at` (the target point recorded at the
// activation: a target that moves later does not bend the path); MaxTravelDistance = Projectile_Max_Flight_Distance +
// the target's radius + |fire_at.z - from.z|. First step on the next frame: the two-leg spline plan (P0 -> T, T -> the
// thrower's target point at that step), then one Max_Speed step along it per frame with no sweep and the
// Projectile_Stun_Radius area damage to hostile units every step.
struct SaberLaunch {
    ObjectId thrower = kNoObject;  // shooter and the return leg's end
    int32_t owner = -1;
    uint32_t projectile = 0;       // ProjectileDesc index (the Saber_Name type)
    Vec3 from;
    Vec3 fire_at;
    ObjectId target = kNoObject;   // its radius joins the max travel (0 when gone)
};

// r3h t06 (TRU1_A_RE_ANSWERS Set_State 0x56b540 item 6): the generators whose Set_State got past its early outs in the
// last tick (unit order), with the new state (on) - the host plays SHIELD_ON / SHIELD_OFF. Presentation input, not saved.
struct BaseShieldSetState {
    ObjectId id = kNoObject;
    bool on = false;
};

struct CombatStats {  // diagnostics (not hashed)
    uint64_t scans = 0, shots = 0, hits = 0, expired = 0, deaths = 0, resweeps = 0;
};

}  // namespace alamo::tactical::combat
