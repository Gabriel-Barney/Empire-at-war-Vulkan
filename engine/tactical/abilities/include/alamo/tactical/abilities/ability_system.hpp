// S9 - AbilitySystem: unit abilities (Unit_Abilities_Data slots, countdowns, command 43 / 40 / 57 /
// 58 paths, Can_Activate gates, Is_Active, Mod_Multiplier via combat system B) and the special
// abilities this pass covers (tractor beam, ion cannon shot, lucky shot, concentrate fire, energy
// weapon, stealth, sensor jamming, laser defense, interdict, missile shield, redirect / absorb
// blaster listeners). Spec: legacy docs/re/ABILITIES_HARDPOINTS.md (sections in the comments below).
//
// WIRING
//   * Wraps one CombatSystem and installs itself as its CombatHooks; the host keeps calling
//     CombatSystem::tick (or AbilitySystem::tick, the same thing). All ability work happens inside
//     the combat tick's serial phases (begin_tick, phase D per unit, fire / damage / death hooks),
//     so it is identical for any worker count.
//   * Objects: every combat unit with abilities is added through add_unit() (which adds the combat
//     unit: hardpoints are created there with their one synced draw each, HardPoints order), and
//     team containers (squadrons) through add_container(). Kept sorted by id; all-object scans run
//     in ascending id (port choice, 6.3).
//   * Commands (command phase, before the tick): set_unit_ability_mode (43), targeted_ability
//     (40 / 57 with a host-spawned dummy target), set_autofire (58). Lua Activate_Ability /
//     Cancel_Ability execute the same calls directly.
//   * Per unit inside the tick (6.2): countdown (unit_begin) -> targeting -> pending targeted ability
//     + special-ability updates (unit_after_targeting) -> hardpoints. Team containers are serviced
//     before the units (before_units, descending id) [port].
//
// RNG: no draw anywhere in the ability framework (6.1); the only synced draws S9 adds are in combat
// (hardpoint creation, death projectile, converted decay) and in the Take_Damage listeners here
// (redirect / block rolls, TACTICAL_COMBAT 3.8).
#pragma once

#include "alamo/tactical/abilities/ability_host.hpp"

namespace alamo::tactical::abilities {

class AbilitySystem final : public combat::CombatHooks {
public:
    AbilitySystem(combat::CombatSystem& combat, const AbilityData& data, AbilityConfig config);
    ~AbilitySystem() override;
    AbilitySystem(const AbilitySystem&) = delete;
    AbilitySystem& operator=(const AbilitySystem&) = delete;

    const AbilityConfig& config() const { return cfg_; }
    combat::CombatSystem& combat() { return *combat_; }
    const combat::CombatSystem& combat() const { return *combat_; }
    void reserve(uint32_t objects, uint32_t events = 512);

    // ---- objects (host) ----
    // GameObject::Init_From_Type (0x3989a0) order: unit-ability slots (XML order, later entries of a
    // type replace earlier ones) -> combat unit + hardpoints (one synced Get_Int each, list order)
    // -> special abilities (automatic styles applied) -> Active_By_Default [port]. `container` = the
    // team container the unit belongs to (added later with add_container, or before).
    bool add_unit(const combat::UnitSpawn& s, uint32_t ability_desc, uint32_t frame, SimRng& rng,
                  ObjectId container = kNoObject);
    // A team container (squadron, TEAM behaviour): not a combat unit. Ids strictly increasing across
    // add_unit / add_container.
    // OI abilities: `rng` makes the SAP-init draws of the container's own special abilities (§4.3); nullptr: none.
    bool add_container(ObjectId id, uint32_t ability_desc, int32_t owner, std::span<const ObjectId> members,
                       uint32_t frame, SimRng* rng = nullptr);
    void remove(ObjectId id);  // host removal (combat unit removed too)
    // S10-int: Change_Owner (Lua / story): the object's owner here and, for a combat unit, in combat.
    bool set_owner(ObjectId id, int32_t owner);

    // ---- commands ----
    // 43 SetUnitAbilityMode (0x430270): per object Can_Activate(t, on, on), skip when Is_Active == on,
    // turning on with a countdown needs counter < 1, then Set_Unit_Ability_Active. Returns how many
    // objects changed.
    uint32_t set_unit_ability_mode(std::span<const ObjectId> objects, uint8_t type, bool on, uint32_t frame,
                                   ObjectId target = kNoObject);
    // 40 TacticalSpecialAbility (0x429960) / 57 (host spawns the Dummy_Barrage_Target and passes it):
    // attack order + pending ability for every accepted user. Returns the number accepted.
    uint32_t targeted_ability(std::span<const ObjectId> users, uint8_t type, ObjectId target, int32_t hardpoint,
                              uint32_t frame);
    // 58 SetAbilityAutofire (0x4b3860): slot byte +9 on listed non-member objects that have it.
    void set_autofire(std::span<const ObjectId> objects, uint8_t type, bool on);
    // Set_Unit_Ability_Active (0x38a350), public for Lua / host.
    bool set_unit_ability_active(ObjectId id, uint8_t type, bool on, uint32_t frame, ObjectId target = kNoObject);

    // ---- queries ----
    bool has_object(ObjectId id) const { return find(id) >= 0; }
    // #296 bribe_display (0x2ad280 -> 0x3e3f20 [H]): while a Tactical_Bribe targeting runs, the cost (0x5b0ec0) for the
    // first of `users` whose bribe ability accepts `target` (targeted_ability's checks, acting on nothing); -1 when no user
    // does or the cost has no data. Presentation only.
    float targeting_bribe_cost(std::span<const ObjectId> users, uint8_t type, ObjectId target, uint32_t frame) const;
    // Team membership (TEAM slot +0x348): the team container a member was added with (add_unit `container`, or
    // add_container's member list), kNoObject when none / unknown; and a container's members (add order; dead members
    // stay listed until the host removes them). Empty for a non-container.
    ObjectId container_of(ObjectId member) const;
    std::span<const ObjectId> members_of(ObjectId container) const;
    bool has_ability(ObjectId id, uint8_t type) const;
    bool is_active(ObjectId id, uint8_t type) const;  // Is_Unit_Ability_Active (0x39b950)
    // Bit t of bits[t / 64] set = has_ability(id, t) && is_active(id, t), for t in 0 .. min(kMaxAbilityType, 127) (one
    // lookup of `id` instead of two per type; the render snapshot asks it per object per tick). bits are not cleared.
    void active_ability_bits(ObjectId id, uint64_t (&bits)[2]) const;
    // the object's Saber_Throw data - the Saber_Name projectile (-1 none) and Catch_Dist; false without one.
    bool saber_params(ObjectId id, int32_t& projectile, float& catch_dist) const;
    bool can_activate(ObjectId id, uint8_t type, bool check_recharge, bool check_nebula, uint32_t frame) const;
    // sp3 (the AI lane's capture, docs/SIMULATION.md "AI lane boundary rules"): the objects in ascending id order, and per object the
    // ability types it answers has_ability or is_autofire for (ascending), each with the kLane* bits of its answers at
    // `frame`: has_ability, is_ready, can_activate(t, true, true), is_active, is_autofire, and two dry runs that act on
    // nothing - set_unit_ability_mode(on / off) would count the object (its gates 1-3), targeted_ability would count it as a
    // user (every check but the target's own).
    static constexpr uint8_t kLaneHas = 1, kLaneReady = 2, kLaneCan = 4, kLaneActive = 8, kLaneAutofire = 16, kLaneModeOn = 32,
                             kLaneModeOff = 64, kLaneTargeted = 128;
    void object_ids(std::vector<ObjectId>& out) const;
    void lane_types(ObjectId id, uint32_t frame, std::vector<std::pair<uint8_t, uint8_t>>& out) const;
    bool is_ready(ObjectId id, uint8_t type, uint32_t frame) const;  // Lua Is_Ability_Ready
    bool is_autofire(ObjectId id, uint8_t type) const;
    const UnitAbilityRecord* record(ObjectId id, uint8_t type) const;  // Get_Unit_Ability_Record (0x397d90)
    int32_t countdown_counter(ObjectId id, uint8_t type) const;
    int32_t countdown_maximum(ObjectId id, uint8_t type) const;
    uint8_t countdown_phase(ObjectId id, uint8_t type) const;
    int32_t pending_type(ObjectId id) const;  // -1 none
    ObjectId pending_target(ObjectId id) const;
    // bkt1 t01 (BKT1_ATTACK_RE §1.1 [H]): the pending targeted ability's Activation_Min_Range / Activation_Max_Range
    // (the special named by the pending CRC in the unit's ability list); false when nothing is pending or it is unknown.
    bool pending_ranges(ObjectId id, float& min_range, float& max_range) const;
    bool is_stealthed(ObjectId id, uint32_t frame) const;  // Is_Stealthed (0x39b140)
    // #475 (TACTICAL_COMMANDBAR_COMPONENTS "Overhead status record"): obj +0x3cc, set to 1 only when a Tactical_Bribe
    // converts the object [H]. [port] also true for a member of a bribed team container.
    bool bribed(ObjectId id) const;
    // #1343 (0x6fb360 -> 0x392ba0(pick, 4)): the live units a Find_Weakness ability has marked (ascending id). The
    // renderer pulses them with GameConstants.GUI_Cycle_Color.
    void weakness_marks(std::vector<ObjectId>& out) const;
    bool tractored(ObjectId id) const;                     // CD +0x132
    bool interdicting(ObjectId id) const;
    // TRU1 t03 (legacy docs/re/TRU1_GRAVITY_FIELD.md): `id` is slowed by a gravity control field (obj +0x3a1 bit 0x40; also
    // refuses DEPLOY on); the generator's powered state and the units it slows (add order).
    bool in_gravity_field(ObjectId id) const;
    bool gravity_field_on(ObjectId generator) const;
    std::span<const ObjectId> gravity_field_units(ObjectId generator) const;
    bool interdicted(int32_t player) const;  // some enemy interdict entry targets this player [L]
    int32_t immobilize_count(ObjectId id) const;
    // OI follow-up t01 (§4.14 [port]): the owner's primary-slot animation type as the sim records it after the advance of
    // `frame` (-1 = none); what the apply gates read (tests, probes).
    int32_t anim_type_at(ObjectId id, uint32_t frame) const;
    // #1294 (presentation): the clip position of that recorded clip at `frame` ((frame - play frame) x clip frames per sim
    // frame; the clip does not move in its play frame), -1 when there is none. Stands for 0x395550 (model +0xd0).
    float anim_clip_frame(ObjectId id, uint32_t frame) const;
    // #1294 (presentation, 0x7060e0 -> 0x7061b0 [H]): the Personal_Flame_Thrower special of `id` that has flamed and stopped
    // (not applied now) and names a Flame_Emitter_Model_Name, else null. The host hides that proxy while the world still
    // plays FLAME_ATTACK (the ability queues the clip to the world; its own record does not hold it).
    const SpecialAbilityDesc* spent_flame(ObjectId id) const;
    bool special_applied(ObjectId id, uint32_t ability_name_crc) const;
    ObjectId special_target(ObjectId id, uint32_t ability_name_crc) const;
    // R5 jamming visual (presentation only): the applied Sensor_Jamming_Ability of `id` (null when none / dead) and the radius
    // its update jams with (unit ability 63 Effective_Radius, else the type's Passive_Missile_Shield_Radius).
    const SpecialAbilityDesc* jamming_special(ObjectId id, float& radius) const;
    // vis1 t06 (ABILITY_PARTICLES §10, presentation only): the specials of `id` that are applied now (list order) with
    // their targets (and a Force_Lightning special holding its last cast's victims: the caller gates it on FL_Attack,
    // #728); the description of a specials index; the target visuals of the last kVisualKeepFrames frames
    // (record order; a host takes the entries whose serial is above the last one it saw).
    void applied_specials(ObjectId id, std::vector<AppliedSpecialView>& out) const;
    // #1241 (presentation only): the object that acts for special `special` of `id` - Hack / Repair's Team_Member_With_Ability
    // member, else `id` (kNoObject for an unknown id or special).
    ObjectId special_actor(ObjectId id, uint32_t special) const;
    const SpecialAbilityDesc* special_desc(uint32_t index) const {
        return index < data_->specials.size() ? &data_->specials[index] : nullptr;
    }
    static constexpr uint32_t kVisualKeepFrames = 64;
    std::span<const AbilityVisualEvent> visual_events() const { return visuals_; }
    // aud1 t10 (presentation only, like visual_events): the EffectOn events of the last kVisualKeepFrames frames. The
    // battle clears events() inside its tick (consume_events), so a host reading between ticks takes these, by serial.
    std::span<const AbilityActivation> activation_events() const { return activations_; }
    // the clips started since the last take (play order), moved into `out` (cleared first). The battle takes
    // them right after its combat tick and plays them on its animation world (presentation of the ability record).
    void take_anim_plays(std::vector<AbilityAnimPlay>& out) {
        out.clear();
        out.swap(anim_plays_);
    }
    // a clip the host started on `id` outside the ability system (Lua / cinematic Play_Animation, a flinch, a
    // death): Generic / Arc_Sweep / Eat see their Attack_Animation replaced and abort at their next update (§4.14 "What else
    // ends them"); the others ignore it. The record ends (type none).
    void external_play(ObjectId id, uint32_t frame);
    // the host's animation world shows `type` as `id`'s primary clip after the advance of frame - 1 (the state an
    // apply of `frame` reads). When the record's view of that frame shows another clip, a play outside the ability system
    // replaced it (or the world refused the ability's play): external_play. Weapon-shot records and finished views are
    // not compared.
    void observe_clip(ObjectId id, int32_t type, uint32_t frame);
    // r3h t01 (§4.14 "Hold"): an ability clip of the record runs on `id` as of the advance of frame - 1 (not finished, not a
    // weapon shot): the hold suspends the IDLE behaviour and stops the locomotor, so the host plays no locomotor / idle clip.
    bool ability_clip_running(ObjectId id, uint32_t frame) const;
    float get_hull(ObjectId id) const { return combat_->script_hull(id); }      // Lua Get_Hull
    float get_shield(ObjectId id) const { return combat_->shield_fraction(id); }  // Lua Get_Shield

    // ---- Lua helpers (5) ----
    bool force_recharge(ObjectId id, uint8_t type, float seconds = -1.0f);  // Force_Ability_Recharge
    // Reset_Ability_Counter (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Reset_Ability_Counter [H]): a counter that is NOT zero
    // becomes counter = maximum = 1 frame (true); a zero counter is left alone (false). reset_counters: every ability id.
    bool reset_counter(ObjectId id, uint8_t type);
    void reset_counters(ObjectId id);

    // ---- host-fed state ----
    void set_nebula(ObjectId id, uint32_t frame);         // CD +0x104: last frame inside a nebula
    // CD +0x110, the Force-disable stamp (gate 3, TACTICAL_GAPS §2.3.1a). The battle stamps it every frame for
    // objects with has_force_ability() in range of a Disable_Force_Abilities_Range emitter (its only writer).
    void set_force_disabled(ObjectId id, uint32_t frame);
    // Some unit ability of the object has the F (Force power) column set (0x3986b0 x 0x43fa30 over the types).
    bool has_force_ability(ObjectId id) const;
    void set_ion_storm(ObjectId id, uint32_t frame);      // CD +0x100
    // ---- L1 systems: space fields (legacy docs/re/L1_S4_REMAINING.md §3.3) ----
    void clear_nebula(ObjectId id);     // stamp CD +0x104 := -1 (left the nebula)
    void clear_ion_storm(ObjectId id);  // stamp CD +0x100 := -1
    bool nebula_stamped(ObjectId id) const;  // stamp set (in a nebula, or its lockout running)
    bool nebula_lockout(ObjectId id, uint32_t frame) const;     // 0x380bb0
    bool ion_storm_lockout(ObjectId id, uint32_t frame) const;  // 0x380b70
    // Nebula entry (0x4376f0): every active unit-ability slot of the object is deactivated (Deactivated events);
    // returns how many.
    uint32_t cancel_active_abilities(ObjectId id, uint32_t frame);
    // CombatHooks: shields neither absorb nor count as up during the ion-storm lockout (0x549ac0).
    bool ion_storm_shields_down(ObjectId victim, uint32_t frame) const override;
    void set_locomotor_busy(ObjectId id, bool busy);      // also the combat flag (no ion stun)
    // SAP +0x28, "special abilities disabled" (legacy docs/re/CU8F_T01_T02_T07_RE.md §1). Its only writer is the Cancel_Special_Ability
    // class (apply: disable the target, remove: enable it); public for tests / hosts. While set, every manager entry point
    // returns early (SAP update, activate-by-name, autofire driver / style-9 fallback, Take_Damage listeners, automatic
    // applies) and gate 5 refuses every unit ability. Set (0x37b9e0, no-op when already set): each enabled, mode-allowed
    // special of an automatic style (1..5, 12) is cancelled on its live target (remembered for the restore). Clear
    // (0x37d7f0, no-op when clear): byte first, then per enabled, mode-allowed special in list order: interval > 0 -> one
    // synced Get_Int(now, now + interval) due frame (the bound RNG; none bound: due = now), then a cancelled effect is
    // re-applied to its target when that is still live.
    void set_abilities_disabled(ObjectId id, bool off, uint32_t frame = 0);
    bool abilities_disabled(ObjectId id) const;
    void set_corrupted(ObjectId id, bool on);             // CORRUPT_SYSTEMS behaviour on the victim
    void set_weapons_disabled(ObjectId id, bool off);     // obj +0x3a0 bit 0x10
    void set_garrison_count(ObjectId id, int32_t n);
    void set_special_enabled(int32_t player, uint32_t ability_name_crc, bool enabled);  // player override
    // P4 tactical: campaign Black Market gate (ABILITIES_HARDPOINTS 2.4, 0x39bbd0 / 0x39b0b0; P4_SIM_SYSTEMS 1.5).
    // `name_crcs` = the ability names (name_crc: UnitAbilityRecord::gui_name_crc / SpecialAbilityDesc::name_crc) that
    // are blocked for `player`: the host lists a name when its record has Must_Be_Bought_On_Black_Market, some
    // BlackMarketItem lists it and the player bought none of those items (GalacticSim::bm_allows_*). Set once at
    // battle start, before the units are added (purchases cannot happen during a battle); replaces the player's
    // list. Ignored when config().skirmish (skirmish always passes). Not hashed: a battle-start input derived from
    // the galactic state, its effects are in the hashed state. Effect:
    //   * unit abilities: a slot whose record (team containers: the first live member's, as record()) is marked and
    //     blocked fails can_activate / is_ready / black_market_allows, and command 43 (turning on) / 40 / 57 skip
    //     the object. The internal Can_Activate (0x39b480: autofire, container member checks) is unchanged [H];
    //   * special abilities: a marked, blocked special never applies (part of the generic trigger, like a
    //     player-disabled one).
    void set_black_market_blocked(int32_t player, std::vector<uint32_t> name_crcs);
    bool black_market_allows(ObjectId id, uint8_t type) const;  // Black_Market_Allows_Ability (0x39bbd0)
    // Fog follow-up: Force Sight (ForceSightAbilityClass, legacy docs/re/FOG_OF_WAR.md §3.3) calls fn(owner, true) when it starts
    // channelling (Reveal_All for the owner) and fn(owner, false) when it ends / the user dies or is removed (Undo
    // Reveal_All), from the serial tick phases or the command / Lua call that activated it. Unset: no fog effect.
    void set_fog_reveal_all(std::function<void(int32_t player, bool on)> fn) { fog_reveal_all_ = std::move(fn); }

    // ---- OI abilities (legacy docs/re/TACTICAL_GAPS.md §1, §2, §7) ----
    // also resolves every Combat_Bonus Specific_Faction through the host's faction_index (the validate
    // 0x6f4ff0: an unknown name logs "Unrecognized faction given for Specific_Faction value." and is treated as unset).
    void set_host(AbilityHost h);
    // The battle's answers; not saved (the host sets them at setup).
    void set_world(const WorldQueries* q) { world_ = q ? q : &no_world(); }
    const WorldQueries& world() const { return *world_; }
    // Objects to create after this tick (cleared by clear_events()); bind_spawn tells which object a request became.
    std::span<const SpawnRequest> spawn_requests() const { return spawns_; }
    bool bind_spawn(uint32_t serial, ObjectId id);
    // #57 t02: a clip the host starts on an object it has just created (DEPLOY_TROOPERS' Rope Slide), queued with the
    // ability plays (variant already drawn, blend 0, speed 1): that object joins the animation world only at the next
    // sync, and the queue is saved and played at its own frame. False (nothing queued) when the model lacks the clip.
    bool queue_host_play(ObjectId id, int32_t type, uint32_t variant, bool loop, uint32_t frame) {
        return queue_play(id, type, variant, loop, 0.0f, 1.0f, frame);
    }
    // Active_By_Default (0x3a82a0, §1.2 [H]): the first two Unit_Abilities_Data entries with Active_By_Default are
    // switched on. add_unit / add_container call it at creation; the A1/A2 AI layer calls it when a script-locked
    // unit's order finishes (free store, after the lock is released) or a task force releases a unit whose movement
    // is not locked (A1_READINGS §28.8).
    void apply_active_by_default(ObjectId id, uint32_t frame);
    // Movement lock 0x3a8e50(obj, lock) (A1_READINGS §28.8 [H]) on the ability-held share of the obj +0x3a8 counter:
    // lock adds 1 (0 -> 1 raises Immobilised: the host stops the unit); unlock subtracts 1, clamped at 0 (1 -> 0
    // raises Released), with no other effect. The Disable_Movement handlers (MISSILE_SHIELD, INTERDICT) use it; so
    // does a Lua Unlock_Current_Orders on a unit that holds no script lock (the shared counter lets it release an
    // ability's lock). [port] Lock_Current_Orders' own share is the script state's orders_locked. False for an
    // unknown object.
    bool lock_movement(ObjectId id, bool lock, uint32_t frame);
    // Order cancel 0x38f5d0 (§1.1 [H]): every new move / attack / escort order (commands, Lua, AI) switches off
    // BARRAGE, LUCKY_SHOT, ION_CANNON_SHOT (on the team container) and HUNT when active. Not called for the moves
    // abilities issue themselves (MoveOrder events).
    void order_cancel(ObjectId id, uint32_t frame);
    // mcx4 (MCX4_T10_RE_ANSWERS §13): `id` got a new move order (0x4f6b60, player or AI; not the moves abilities issue
    // themselves): the effects of its specials with Terminate_Effect_On_Move_Command end at once.
    void move_ordered(ObjectId id, uint32_t frame);
    // Autofire setter 0x3a78b0 (command 58 / Lua Set_Single_Ability_Autofire, §1.3): writes the slot byte AND the
    // per-object map entry (keyed by the ability name CRC); refused (false) for records without Supports_Autofire
    // unless the owner is an AI player.
    bool set_ability_autofire(ObjectId id, uint8_t type, bool on);
    // 0x48d5e0: the map entry when set, else true for AI-controlled (non-human) owners.
    bool autofire_on(ObjectId id, uint8_t type) const;
    // Retreat permission (0x282750 / 0x2825e0, §1.5; mcx4 t13, MCX4_PRES_RE_ANSWERS_2 Q4): the kind of the first
    // interdict / Retreat_Prevention entry that targets `player`: 0 interdict (refusal code 3), 1 Retreat_Prevention
    // (code 4), -1 none. TacticalBattle refuses the player's retreat (and the auto-resolve stop) while one holds (the
    // original returns the entry's reason code +0x38 [M]).
    int32_t retreat_block_kind(int32_t player) const;
    // Command 45 RepairHardpointEvent (§1.12): adds `player` as a repairer of the hardpoint (CombatSystem).
    bool repair_hardpoint(ObjectId id, uint32_t hp, int32_t player);
    // Lua Set_Targeting_Priorities(name) on a unit or container (members follow their head): the named
    // Targeting_Priority_Set overrides the type's (empty name clears). False for an unknown set / object.
    bool set_targeting_priorities(ObjectId id, std::string_view set_name);
    // Battlefield_Modifier player lists (max-then-sum over stacking categories, ascending; 0 when empty).
    float player_list(int32_t player, PlayerList l) const;
    // the entries of `player`'s list `g` - returns their count (0 = empty) and their AND in `all` (true when
    // empty). Entries: Battlefield_Modifier Enable_* sources (true, keyed by object + ability) and the Lua entry below.
    uint32_t player_gate(int32_t player, PlayerGate g, bool& all) const;
    // Lua PlayerWrapper.Disable_Bombing_Run / Disable_Orbital_Bombardment: one entry per (player, list, key), replaced by
    // every call, value `allowed` (the Lua bool negated [M high]). No object source.
    void set_player_gate_entry(int32_t player, PlayerGate g, uint32_t key, bool allowed);
    // cu8f t06 (CU8F_T04_T06_RE §3.2): live DEPLOY_TROOPERS squads of `id` (deploy pack +0x58: the squads list count; a
    // squad leaves it once none of its troopers is left in the battle [port: still a combat unit, or still requested]).
    int32_t trooper_squads(ObjectId id) const;
    // cu8f t06 (CU8F_T04_T06_RE §3.1): the LURE behaviour of `id` - running (not suspended), pulses made, next pulse frame,
    // the bound Particle_Effect object (kNoObject: none).
    bool lure_running(ObjectId id) const;
    int32_t lure_pulses(ObjectId id) const;
    uint32_t lure_next(ObjectId id) const;
    ObjectId lure_effect(ObjectId id) const;
    // Weatherproof (§7.4): weather-affected = no entry for the player (every Weatherproof entry is false). the
    // battle gates the land weather sight and accuracy factors on it (CombatHooks::weather_affected).
    bool weather_affected(int32_t player) const override;
    bool hunting(ObjectId id) const;     // HUNT behaviour enabled
    bool deployed(ObjectId id) const;    // DEPLOY state (DEPLOY 2 Is_Active)
    // the host's Walk deploy state of `id` (MovementSystem::deploy_state: 0 none, 0x18 Deploying, 0x19 Deployed,
    // 0x1A Undeploying). DEPLOY Is_Active (0x39a390) := state == 0x19; combat kUnitDeploying := state == 0x19 (0x39a390,
    // the death-clone remap and the Fire_When_(Un)Deployed gates); kUnitDeployTransition := 0x18 or 0x1A (0x39a400 /
    // 0x39b2a0: neither weapon source fires).
    void set_deploy_state(ObjectId id, uint8_t walk_state);
    bool spread_out(ObjectId id) const;  // SPREAD_OUT member flag obj +0x448 (default idle: Idle Crouch)
    size_t mine_count() const { return mines_.size(); }
    // REMAINING_GAPS §5.2: DEPLOY_TROOPERS behaviour data +0x40 (troopers deployed so far) and the trooper list +0x10
    // (ids the host bound with bind_spawn, spawn order).
    int32_t troopers_deployed(ObjectId id) const;
    std::span<const ObjectId> troopers(ObjectId id) const;
    // REMAINING_GAPS §5.5: the Blast special-weapon state counter (SAP pack +0x394) of `id`: > 0 charging, < 0 charged
    // shots left (negated), 0 none.
    int32_t blast_counter(ObjectId id) const;
    // TACTICAL_GAPS 2.3.2: the Berserker speed override (apply: locomotor +0x2a0 := Berserker_Speed, flag +0x29c := 1,
    // 0x3a8c90) while a Berserker special of `id` is applied; -1 = none. [inferred] the flag clears when the special is
    // removed (the remove path is not traced). The host forwards it to MovementSystem::set_speed_override each frame.
    float speed_override(ObjectId id) const;

    // ---- outputs ----
    std::span<const AbilityEvent> events() const { return events_; }
    void clear_events() {  // host: once per frame after consuming them (OI abilities: and the spawn requests)
        events_.clear();
        spawns_.clear();
    }
    void hash(StateHasher& h) const;
    // Adds "<prefix>.objects" and the combat extension "<combat_prefix>.ext".
    void register_crc(CrcRegistry& registry, const std::string& prefix = "abilities",
                      const std::string& combat_prefix = "combat") const;
    // N1 stage 2: save / load during a battle (contract: alamo/core/save_file.hpp; layout: ability_save.cpp). Between
    // ticks only. Writes this system's state only (objects with their slots, countdowns, special-ability states and
    // OI behaviour state, spawn requests, mines, player / source lists, remote bombs, events, overrides, stealth bonus,
    // black-market lists, counters); the wrapped CombatSystem saves itself (CombatSystem::write). read() checks the
    // descriptor counts (AbilityData objects / specials, players), validates every index, requires r.done() and
    // leaves the system unchanged on failure. Not saved (re-attached by the host): AbilityHost, bound RNG, fog
    // reveal-all callback, config. No host call is needed after read (the combat hooks stay installed).
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);
    // #417: hands every combat unit it knows its ability state again, built from the type's slots and combat's saved
    // activity (CombatSystem::restore_ability_state). read() calls it; a host that reads combat after the abilities calls it
    // once both are loaded.
    void restore_combat_states();

    void tick(uint32_t frame, const TreeSet& trees, SimRng& rng, const ParallelFor& pf = serial_for) {
        combat_->tick(frame, trees, rng, pf);
        anim_follow_ups(frame, rng);  // the clips that follow a finished one-shot (hold loop / idle)
    }

    // ---- CombatHooks ----
    void begin_tick(uint32_t frame) override;
    void before_units(uint32_t frame, SimRng& rng) override;
    void unit_begin(ObjectId id, uint32_t frame, SimRng& rng) override;
    void unit_after_targeting(ObjectId id, uint32_t frame, SimRng& rng) override;
    bool shot_allowed(ObjectId shooter, ObjectId target, int32_t target_hp, int32_t& projectile) override;
    void shot_fired(ObjectId shooter, ObjectId target, int32_t target_hp, int32_t projectile, uint32_t frame) override;
    // REMAINING_GAPS §5.5: Blast_Ability state in Fire_At (0x3825b0).
    bool fire_gate(ObjectId shooter, const combat::HardpointDesc* hardpoint, int32_t& projectile, float& damage_scale) override;
    void fire_done(ObjectId shooter, const combat::HardpointDesc* hardpoint, uint32_t frame) override;
    float lucky_shot(ObjectId source, ObjectId victim, int32_t& hardpoint, Vec3 impact, bool has_impact) override;
    bool damage_listener(ObjectId victim, ObjectId source, const combat::ListenerShot& shot, uint32_t frame, SimRng* rng) override;
    // mcx4 (§15): the Inaccuracy_Radius of the Corrupt_Systems ability corrupting `shooter` (lowest user id first).
    bool corrupt_inaccuracy(ObjectId shooter, float& radius) const override;
    // Set_System_Online (0x384d00) ability side, legacy docs/re/HARDPOINT_DISABLED.md §9: offline (destroyed or disabled) / online.
    void hardpoint_offline(ObjectId owner, uint32_t index, combat::HardpointKind kind, bool last_of_kind, bool destroyed,
                           uint32_t frame) override;
    void hardpoint_online(ObjectId owner, uint32_t index, combat::HardpointKind kind, uint32_t frame) override;
    // ENABLE_SPECIAL_ABILITY (§9.6, Set_Special_Ability_Enabled 0x288890): the special ability `crc` of every object of
    // type `desc` owned by `player` (and later spawns of it) is enabled / disabled. [port] kept as a (player, type,
    // ability) override that takes precedence over set_special_enabled.
    void set_type_special_enabled(int32_t player, uint32_t desc, uint32_t ability_name_crc, bool enabled);
    // Special ability `ability_name_crc` usable state for the object (black market, type override, player override,
    // Initially_Enabled). False for an unknown object / ability.
    bool special_enabled(ObjectId id, uint32_t ability_name_crc) const;
    void unit_dying(ObjectId id, uint32_t frame) override;
    void ion_stunned(ObjectId id, uint32_t frame) override;
    void units_removed() override;
    void unit_effect(ObjectId id, combat::UnitEffect effect, int32_t player, Vec3 point, uint32_t frame) override;  // OI abilities

private:
    static constexpr uint32_t kNever = 0xFFFFFFFFu;
    struct SpecialState {
        uint32_t desc = 0;
        uint32_t due = 0;
        uint8_t applied = 0;
        uint8_t fired = 0;
        uint8_t trigger = 0;  // unit-ability type that forwarded to it
        ObjectId target = kNoObject;
        int32_t hp = -1;
        int32_t frames = 0;
        int32_t cooldown = 0;
        int32_t player = -1;  // Force Sight: the player Reveal_All was applied for (not hashed: fog is not in the CRC)
        // ---- OI abilities: class state (TACTICAL_GAPS §2.3) ----
        uint32_t next = 0;    // class timer frame (fire / damage / creation / spawn frame)
        int32_t counter = 0;  // class counter (Berserker / Drain / Leech duration, Blast charge)
        uint8_t phase = 0;    // class state machine
        uint8_t direct = 0;   // ordered directly (pending context / no target): the auto-use pre-check is skipped
        uint8_t aura = 0;     // event-driven class applied (Combat_Bonus / Battlefield_Modifier / Base_Power ...)
        float radius = 0.0f;  // wave radius / sweep angle
        float value = 0.0f;   // stored damage D
        Vec3 point;           // target point
        std::vector<ObjectId> victims;  // per-cast id list (waves, lightning, drain; Cancel_Special: the disabled targets)
        // the target an abilities-disabled cancel removed this effect from (Restore re-applies it there on
        // enable); kNoObject = nothing to restore. Hashed and saved only when set.
        ObjectId restore = kNoObject;
    };
    struct Obj {
        ObjectId id = kNoObject;
        uint32_t desc = 0;
        int32_t owner = -1;
        ObjectId container = kNoObject;
        uint8_t is_container = 0, combat_unit = 0, dead = 0;
        std::vector<ObjectId> members;
        std::array<int16_t, kAbilitySlots> record{};  // index into unit_abilities, -1 = empty slot
        std::array<uint8_t, kAbilitySlots> active{}, autofire{}, behavior{};
        Countdown cd;
        // pending targeted ability (CD +0x148 / +0x150 / +0x154)
        ObjectId pending_target = kNoObject;
        int32_t pending_hp = -1;
        uint32_t pending_crc = 0;
        int32_t pending_type = -1;
        // host-fed
        uint32_t nebula_frame = kNever, force_frame = kNever, ion_storm_frame = kNever;
        uint8_t locomotor_busy = 0, sap_disabled = 0, corrupted = 0, weapons_disabled = 0;
        int32_t garrison_count = 0;
        // state
        uint8_t gravity_well_destroyed = 0, tractored = 0, interdicting = 0;
        int32_t immobilize = 0;
        uint8_t stealthed = 0;
        int32_t stealth_frames = 0;
        uint32_t last_detected = 0;
        uint8_t bribed = 0;  // #475: obj +0x3cc, set by the Tactical_Bribe convert (0x5b07c0) [H]; the overhead bribed_icon
        // ion cannon shot [0] / lucky shot [1] per shooter (members get copies)
        std::array<ObjectId, 2> shot_target{kNoObject, kNoObject};
        std::array<int32_t, 2> shot_hp{-1, -1};
        std::array<int32_t, 2> shot_proj{-1, -1};
        uint8_t lucky_fired = 0;
        std::vector<SpecialState> specials;
        // ---- OI abilities ----
        uint32_t heal_due = 0;  // Force_Healing due frame, shared by every healing ability of the object (+0x25c)
        std::vector<std::pair<uint32_t, uint8_t>> autofire_map;  // SAP pack +0x100 map: ability name CRC -> on
        uint32_t hunt_due = 0;  // HUNT behaviour next service
        uint8_t deployed = 0, spread = 0, self_destruct = 0, confused = 0, barrage = 0, stunned = 0;
        uint32_t confuse_end = 0;
        ObjectId barrage_dummy = kNoObject;
        uint8_t pending_direct = 0;  // the pending ability came from a command (context flag +0x2e -> +0x11)
        // ---- REMAINING_GAPS §5 ----
        int32_t troopers_deployed = 0;  // §5.2 DEPLOY_TROOPERS behaviour data +0x40
        std::vector<ObjectId> troopers; // §5.2 trooper list +0x10 (bound ids)
        // ---- cu8f t06 ----
        std::vector<int32_t> trooper_squads;  // squad number of each trooper (parallel to `troopers`, CU8F §3.2)
        int32_t squads_formed = 0;            // squad numbers handed out (one per DEPLOY_TROOPERS spawn)
        uint8_t lure_on = 0;                  // LURE behaviour running (suspend counter 0; CU8F §3.1)
        int32_t lure_pulses = 0;              // LureDataPack +8: pulses made
        uint32_t lure_next = 0;               // LureDataPack +0xc: next pulse frame
        ObjectId lure_effect = kNoObject;     // LureDataPack +0x18: the Particle_Effect object
        // ---- OI follow-up t01 (§4.14 [port]): the clip the ability system last started in the owner's primary slot, on
        // sim frames (no playing clock is read). anim_type -1 = none (no play yet, or none with clip data).
        int32_t anim_type = -1;
        uint32_t anim_start = 0;  // frame of the play (the clip does not move in that frame)
        float anim_rate = 1.0f;   // clip frames per sim frame: fps / 30 x speed
        float anim_end = 0.0f;    // max(count - 2, 0): where a one-shot finishes
        uint8_t anim_loop = 0;
        uint8_t anim_then = 0;    // after a one-shot finishes: kAnimStay / kAnimIdle / kAnimHoldLoop
        uint8_t lock_flags = 0;   // OI follow-up t04: which 0x3a8e50 pairs hold a lock (kLock*)
        // ---- GRAVITY_CONTROL_FIELD (legacy docs/re/TRU1_GRAVITY_FIELD.md) ----
        uint32_t gravity_due = 0;            // generator: next service frame (interval 60)
        uint8_t gravity_on = 0;              // generator: powered state of the last service (pack +0x48)
        uint8_t in_gravity_field = 0;        // victim: obj +0x3a1 bit 0x40 (slowed by some generator)
        std::vector<ObjectId> gravity_list;  // generator: the units it slows, in the order they were added (pack +0x30)
        // ---- the timed DEPLOY_TROOPERS machine (owner) and the trooper's rope landing ----
        uint8_t troop_state = 0;   // owner: 0 idle, 1 wait stopped, 2 wait deployed, 3 Drop Rope, 4 spawn, 5 Deploy
                                   // Troopers, 8 Lift Rope (0x591a90 states; 6 / 7 folded into 5 -> 8 [port])
        uint8_t troop_deploy = 0;  // owner: this deploy asked the locomotor to deploy (undeployed at the end)
        uint32_t troop_end = 0;    // owner: the frame the playing clip reports finished
        uint8_t rope_state = 0;    // trooper: 0 none, 1 hanging on the bone, 2 sliding down, 3 hanging, lock not taken yet
                                   // (spawned this tick), 4 Rope Land playing
        uint32_t rope_end = 0;     // trooper: the frame its slide ends (2), or its Rope Land (4: unlocked, joins the
                                   // coordinator)
        float rope_z = 0.0f;       // trooper: the bone height it was created at
        ObjectId rope_owner = kNoObject;
        uint8_t cable_holds = 0;   // cables holding this walker paralyzed (kLockCable while > 0; 0x3a8e50 counts)
    };
    static constexpr uint8_t kAnimStay = 0;      // parks at its end (Super_Laser)
    static constexpr uint8_t kAnimIdle = 1;      // the owner returns to idle: the record ends
    static constexpr uint8_t kAnimHoldLoop = 2;  // begin -> hold: animation type + 1 loops (FB / FTK / Force_Revel)
    // what the host plays when the one-shot finishes (anim_view treats them as kAnimIdle: the record ends).
    static constexpr uint8_t kAnimIdleLoop0 = 3;     // Idle (type 0) loop, 0xFFFF, blend 0.2 (FB / FTK release end)
    static constexpr uint8_t kAnimIdleService = 4;   // nothing: the IDLE behaviour replaces it (Force_Revel_End, Hack)
    static constexpr uint8_t kAnimWeaponShot = 5;    // a weapon shot's Attack (the host played it): never mirrored
    static constexpr uint32_t kDrawVariant = 0xFFFF;  // play_anim: index 0xFFFF (one synced draw when >= 2 variants)
    static constexpr uint8_t kLockGrenade = 1, kLockDeploy = 2, kLockSelfDestruct = 4, kLockConfuse = 8;
    static constexpr uint8_t kLockRemoteBomb = 16;  // the Remote_Bomb toss (LOB_SOLVER §3.5)
    static constexpr uint8_t kLockCable = 32;       // a cable-paralyzed walker (0x6f3800 -> 0x3a8e50(target, 1))
    static constexpr uint8_t kLockTroops = 64;      // DEPLOY_TROOPERS activate 0x58f6a0 .. release 0x58f600
    static constexpr uint8_t kLockRope = 128;       // a trooper on its rope until its LANDING ends
    // The owner's primary slot as of the advance of `frame` (type -1 = none: every gate passes).
    struct AnimView {
        int32_t type = -1;
        bool finished = false;
    };
    struct RemoteBomb {  // Remote_Bomb_Ability bombs waiting for DETONATE_REMOTE_BOMB (0x280ec0)
        int32_t player;
        uint32_t serial;  // combat projectile serial
    };
    struct Mine {  // ProximityMineBehavior (0x6373b0) on a spawned Mine_Type object
        uint32_t serial = 0;    // spawn request
        ObjectId id = kNoObject;
        int32_t owner = -1;
        Vec3 pos;
        float trigger = 0.0f;
        float detect = 0.0f;    // its own detection range (0x3979d0) [port: Trigger_Radius x 2]
        uint32_t arm = 0;
        uint8_t detected = 0, dead = 0;
    };
    // mcx4 (MCX4_T10_RE_ANSWERS §15): BuzzDroidsBehavior (vf6 0x6379a0) on a spawned Buzz_Droids Object_Type: its pack
    // (+0x228), filled by the apply 0x71c430.
    struct BuzzCloud {
        uint32_t serial = 0;     // spawn request
        ObjectId id = kNoObject;
        uint32_t made = 0;       // frame of the request (unbound past it: dropped)
        uint32_t end = 0;        // pack +8: active from this frame on
        float chase = 0.0f;      // +0xc Chase_Radius
        float radius = 0.0f;     // +0x10 Damage_Radius
        float own = 0.0f;        // +0x28 Own_Damage_Per_Second
        float enemy = 0.0f;      // +0x2c Enemy_Damage_Per_Second
        Vec3 point;              // +0x30 the target position
    };
    struct PlayerEntry {  // Battlefield_Modifier player-list entry (append insert 0x38c850, permanent)
        int32_t player;
        uint8_t list;
        int32_t category;
        float value;
        ObjectId source;
        uint32_t crc;
    };
    struct SourceEntry {  // interdict / Retreat_Prevention list (+0x180), Weatherproof list (+0x410)
        int32_t player;
        ObjectId source;
        uint32_t crc;
        uint8_t kind;  // 0 interdict, 1 retreat prevention, 2 weatherproof
    };
    struct PlayerOverride {
        int32_t player;
        uint32_t crc;
        uint8_t enabled;
    };

    int32_t find(ObjectId id) const;
    Obj* obj(ObjectId id);
    const Obj* obj(ObjectId id) const;
    const AbilityObjectDesc& desc(const Obj& o) const { return data_->objects[o.desc]; }
    const AbilityTypeInfo& info(uint32_t t) const { return ability_type_info(t); }
    const UnitAbilityRecord* own_record(const Obj& o, uint32_t t) const;
    const UnitAbilityRecord* record_of(const Obj& o, uint32_t t) const;
    bool has(const Obj& o, uint32_t t) const;
    bool active_state(const Obj& o, uint32_t t) const;
    bool can(const Obj& o, uint32_t t, bool check_recharge, bool check_nebula, uint32_t frame) const;
    bool in_nebula_lockout(const Obj& o, uint32_t frame) const;
    bool set_active(Obj& o, uint32_t t, bool on, uint32_t frame, ObjectId target);
    void handler(Obj& o, uint32_t t, bool on, uint32_t frame, ObjectId target);
    void sync_combat(Obj& o);
    void update_emitter(Obj& o);
    void immobilize(Obj& o, int32_t delta, uint32_t frame);
    void event(AbilityEventKind k, uint8_t type, ObjectId id, ObjectId target, uint32_t frame);
    float own_recharge_bonus(const Obj& o) const;  // list 9 of the object's own set only
    void start_active(Obj& o, uint32_t t);
    void start_recharge(Obj& o, uint32_t t);
    void deactivate_early(Obj& o, uint32_t t, uint32_t frame);
    void update_countdown(Obj& o, uint32_t frame);
    // TRU1 t03 (gravity_field.cpp): GRAVITY_CONTROL_FIELD service (vf6 0x61c700), apply (0x61bec0), release.
    void gravity_service(Obj& g, uint32_t frame);
    void gravity_apply(Obj& g, uint32_t frame);
    void gravity_release(Obj& g, Obj& victim, uint32_t frame);
    void gravity_release_all(Obj& g, uint32_t frame);
    void gravity_unit_dying(Obj& o, uint32_t frame);
    void expire(Obj& o, uint32_t t, uint32_t frame);
    Vec3 position(const Obj& o) const;
    bool alive_unit(ObjectId id) const;

    // special abilities
    SpecialState* special_by_crc(Obj& o, uint32_t crc);
    const SpecialState* special_by_crc(const Obj& o, uint32_t crc) const;
    bool allowed(const SpecialAbilityDesc& s) const;
    bool enabled(int32_t player, const SpecialAbilityDesc& s) const;
    bool enabled(const Obj& o, const SpecialAbilityDesc& s) const;  // + the (player, type) override (§9.6)
    bool bm_blocked(int32_t player, bool must_be_bought, uint32_t name_crc) const;  // P4 tactical
    bool bm_ok(const Obj& o, uint32_t t) const;                                     // P4 tactical (unit slot)
    bool activate_by_name(Obj& o, uint32_t crc, ObjectId target, int32_t hp, uint32_t frame, uint8_t trigger);
    bool accepts(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) const;
    bool target_filter(const SpecialAbilityDesc& s, ObjectId target) const;
    // Tactical_Bribe accept (0x5b0f70) and cost (0x5b0ec0; -1 = no cost data, [port] free).
    bool bribe_accepts(const Obj& o, ObjectId target) const;
    float bribe_cost(const Obj& o, ObjectId target) const;
    // s78m t08 (TACTICAL_COMBAT §5.4.2): Target_In_Range and not Must_Close_Range; `container` = the target's team
    // container for Tactical_Bribe's container-or-member rule (kNoObject: the target alone).
    bool in_range(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, ObjectId container = kNoObject) const;
    bool apply(Obj& o, SpecialState& sp, ObjectId target, int32_t hp, uint32_t frame);
    void update_special(Obj& o, SpecialState& sp, uint32_t frame);
    void remove_special(Obj& o, SpecialState& sp, uint32_t frame);
    void sap_update(Obj& o, uint32_t frame);
    void try_pending(Obj& o, uint32_t frame);
    void apply_automatic(Obj& o, uint32_t frame);
    void interdict(Obj& o, bool on, uint32_t frame);
    void break_stealth(Obj& o, uint32_t frame);
    void refresh_stealth_flag(const Obj& o, uint32_t frame);
    bool stealthed_now(const Obj& o, uint32_t frame) const;
    void detect(Obj& o, uint32_t frame);
    void shot_units(Obj& o, std::array<Obj*, 64>& out, uint32_t& n);  // the owner itself or its members

    // ---- OI abilities (ability_behaviors.cpp / ability_classes.cpp) ----
    int32_t interval_of(const SpecialAbilityDesc& s) const {  // §1.4 per class unless overridden
        return s.service_interval >= 0 ? s.service_interval : special_service_interval(s.cls, cfg_.fps);
    }
    void sap_init(Obj& o, uint32_t frame, SimRng* rng);         // §4.3 first-due stagger draws
    void active_by_default(Obj& o, uint32_t frame);             // §1.2
    void autofire_driver(Obj& o, ObjectId target, uint32_t frame);  // §1.3
    float draw_unit();                                          // inline synced [0, 1] draw (0x5324d0)
    float draw_float(float lo, float hi);
    int32_t draw_int(int32_t lo, int32_t hi);
    bool not_enemy(int32_t a, int32_t b) const { return a == b || (a >= 0 && b >= 0 && !combat_->is_enemy(a, b)); }
    bool enemy(int32_t a, int32_t b) const { return combat_->is_enemy(a, b); }
    // the retail ally test (0x39a230 / 0x39a2c0 / 0x6f1130: relation == 0, own player included, a neutral
    // relation-2 player is not allied).
    bool friendly(int32_t a, int32_t b) const { return world_->allied(a, b); }
    bool moving(const Obj& o) const;
    void move_order(ObjectId id, Vec3 p, uint32_t frame, uint8_t type = 0);  // type: the ability issuing it (event)
    void stop_order(ObjectId id, uint32_t frame, int32_t hold = kStopPlain);
    void stop_hold(ObjectId id, uint32_t frame);  // 0x3a9880 in this call (stop_hold_now); the event without a host
    void change_owner(Obj& o, int32_t owner, uint32_t frame);
    uint32_t request_spawn(SpawnRequest r);
    float max_health_and_shield(ObjectId id) const;
    bool map_rect(Vec3& lo, Vec3& hi) const;
    // event-driven classes (auras)
    void auras_unit_added(Obj& n, uint32_t frame);
    void aura_on(Obj& src, SpecialState& sp, uint32_t frame);
    void aura_off(Obj& src, SpecialState& sp, uint32_t frame);
    void aura_give(const Obj& src, const SpecialAbilityDesc& s, ObjectId target);
    bool aura_target(const Obj& src, uint32_t di, const Obj& t) const;  // di: AbilityData::specials index
    // s78n t04 (§5.4.4 item 3c): Enhance_Defense's apply 0x6fa920 - permanent list-0 entries in the players' sets.
    void enhance_defense_apply(Obj& src, SpecialState& sp, uint32_t frame);
    float player_reduce(int32_t player, uint8_t list) const;
    // unit-ability handler bodies (§2.1) and behaviours (§2.2)
    bool team_gates(Obj& o, uint32_t t, uint32_t frame);
    void h_deploy(Obj& o, bool on, uint32_t frame);
    void h_jet_pack(Obj& o, ObjectId target, uint32_t frame);
    void h_barrage(Obj& o, bool on, ObjectId target, uint32_t frame);
    void h_spread_out(Obj& o, bool on, uint32_t frame);
    void h_replenish(Obj& o, uint32_t frame);
    void h_instant(Obj& o, uint32_t t, ObjectId target, uint32_t frame);
    void h_eject_thief(Obj& o, uint32_t frame);                                // REMAINING_GAPS §5.1
    void deploy_troopers(Obj& o, const UnitAbilityRecord& r, uint32_t frame);  // §5.2 (state 4 -> 0x590730)
    void troopers_service(Obj& o, uint32_t frame);   // the timed DEPLOY_TROOPERS states
    void rope_service(Obj& t, uint32_t frame);       // a trooper's rope landing
    // #57 t02: a one-shot rope clip played as Play_Animation(type, 0xFFFF, no loop, `blend`, speed 1): the variant drawn,
    // the play queued for the host (AbilityAnimPlay), `finish` = sim frames until that variant finishes. False (no draw,
    // finish 0) when the model lacks the clip.
    bool rope_play(ObjectId id, int32_t anim_type, float blend, uint32_t frame, uint32_t& finish);
    void release_troopers(Obj& o, uint32_t frame);  // state 5's end (0x392160 + LANDING resume)
    void troopers_abort(Obj& o, uint32_t frame);    // the machine's end / abort (unlock, undeploy)
    void rope_release(Obj& t, uint32_t frame, uint32_t rope_end);  // off the bone, TrooperReleased
    SpecialState* blast_state(Obj& o);                                         // §5.5: the applied Blast, if any
    void h_behavior(Obj& o, uint32_t t, bool on, uint32_t frame);
    void behaviors_service(Obj& o, uint32_t frame);  // HUNT, SELF_DESTRUCT, CONFUSE expiry
    void hunt_decide(Obj& o, uint32_t frame);
    // cu8f t06 (CU8F_T04_T06_RE §3.1 / §3.2): LURE activate / deactivate / service / pulse / victim, the live squad count.
    void lure_activate(Obj& o, uint32_t frame);
    void lure_deactivate(Obj& o, uint32_t frame);
    void lure_service(Obj& o, uint32_t frame);
    void lure_pulse(Obj& o, const UnitAbilityRecord& r, uint32_t frame);
    void lure_victim(Obj& o, ObjectId v, uint32_t frame);
    int32_t live_squads(const Obj& o) const;
    // cu8f t06 (§3.3): the Enable_* entries of a Battlefield_Modifier source (push = apply, else delete by source).
    void gate_entries(const Obj& src, const SpecialAbilityDesc& s, bool push);
    // cu8g t05 (§3.3): every entry of a Battlefield_Modifier source (reveal list, float lists, Enable_* lists): push =
    // apply, else delete by source; Reverse_Application_Logic swaps which of apply / remove pushes (the caller's choice).
    void modifier_entries(const Obj& src, uint32_t desc, const SpecialAbilityDesc& s, bool push);
    // cu8f t06 (§3.4): one Turn_Toward yaw step of the owner toward `target` (rate <= 0: the type's turn rate) and the
    // Firing_Cone test.
    void super_laser_turn(Obj& o, const SpecialAbilityDesc& s, ObjectId target);
    bool super_laser_in_cone(const Obj& o, const SpecialAbilityDesc& s, ObjectId target) const;
    void confuse(Obj& v, float secs, uint32_t frame);
    void mines_update(uint32_t frame);
    // special-ability class bodies (ability_classes.cpp)
    bool class_accepts(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) const;
    bool class_apply(Obj& o, SpecialState& sp, ObjectId target, int32_t hp, uint32_t frame);
    void class_update(Obj& o, SpecialState& sp, uint32_t frame);
    void class_remove(Obj& o, SpecialState& sp, uint32_t frame);
    // mcx4 t06 (Spawn_Ability, §14): the detonation 0x71dff0 (also the remove) and the object-removed notice 0x71de50.
    void spawn_detonate(Obj& o, SpecialState& sp, uint32_t frame);
    void spawn_object_removed(ObjectId id);
    // S8 t06 (LOB_SOLVER §3.5): Remote_Bomb range object (the target's garrison host when garrisoned), the toss 0x71a200
    // (true = a bomb spawned) and its launch point (garrison gun bones within 60°, Spawn_Bone, else position + z adjust).
    ObjectId remote_bomb_range_target(ObjectId target) const;
    bool remote_bomb_toss(Obj& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame);
    Vec3 remote_bomb_launch(Obj& o, const SpecialAbilityDesc& s, ObjectId target);
    bool range_ok(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, bool with_container = false) const;
    void heal_pass(Obj& o, const SpecialAbilityDesc& s, uint32_t frame);
    void find_weakness_pass(Obj& o, SpecialState& sp, const SpecialAbilityDesc& s, uint32_t frame);  // #1343
    uint32_t wave_victims(Obj& o, SpecialState& sp, float radius, std::vector<ObjectId>& out);
    // an animation's timing on sim frames (§4.13). rate = clip frames per sim frame at speed 1 (clip fps / 30,
    // the sim animation's clock); count = clip frames, end = max(count - 2, 0) (where a one-shot finishes); count = 0:
    // no clip (rate 1, the fixed fallbacks).
    struct ClipTiming {
        float rate = 1.0f;
        float count = 0.0f;
        float end = 0.0f;
    };
    ClipTiming clip_timing(ObjectId id, int32_t anim_type, std::string_view anim_name, uint32_t variant = 0) const;
    // OI follow-up t01 (§4.14 [port]): start a clip in the owner's record (type < 0: resolve `anim_name`). Without clip
    // data nothing changes (as the original play returns 0 for a missing clip). Variant kDrawVariant = one synced
    // draw when the clip has >= 2 variants; the play is also queued for the host (AbilityAnimPlay) unless `then`
    // is kAnimWeaponShot. `direct`: ModelClass play called directly (no lock, no Berserker redirect).
    uint32_t play_anim(Obj& o, int32_t type, std::string_view anim_name, uint32_t variant, bool loop, float speed, uint8_t then,
                   uint32_t frame, float blend = 0.0f, bool direct = false);
    // a play without a record (victims: FW_Attack, Eat's grab; Contaminate / Heal / Hack users ...): queued for the
    // host when `id`'s model has the clip, variant kDrawVariant drawn as play_anim does. True when queued.
    bool queue_play(ObjectId id, int32_t type, uint32_t variant, bool loop, float blend, float speed, uint32_t frame,
                    bool only_from_idle = false);
    uint32_t resolve_variant(ObjectId id, int32_t type, uint32_t variant);  // kDrawVariant -> the draw; else as given
    uint32_t variant_count(ObjectId id, int32_t type) const;
    void anim_follow_ups(uint32_t frame, SimRng& rng);  // plays that follow a one-shot finishing at `frame`
    std::vector<AbilityAnimPlay> anim_plays_;          // plays waiting for the host (saved, not hashed)
    AnimView anim_view(const Obj& o, uint32_t frame) const;
    // Apply gates read the previous frame's advance (Object Service advances the model before the SAP update).
    AnimView anim_before(const Obj& o, uint32_t frame) const { return anim_view(o, frame > 0 ? frame - 1 : 0); }
    int32_t anim_type_of(std::string_view anim_name) const;
    bool anim_busy(const Obj& o, uint32_t frame) const;  // 0x39a350
    bool class_state(const Obj& o, SpecialClass cls) const;  // a special of that class is applied on the owner
    // trl2 t03 (TACTICAL_GAPS §2.3.4): `target`'s EARTHQUAKE_TARGET / TELEKINESIS_TARGET state is 1 or 2 - an applied
    // effect of that class from any user other than `except` holds it (Earthquake's accepts: kNoObject; Telekinesis's
    // apply: the user, whose own effect was removed just before).
    bool target_affected(ObjectId target, SpecialClass cls, ObjectId except) const;
    bool class_has(const Obj& o, SpecialClass cls) const;    // the owner lists a special of that class
    bool locked(const Obj& o) const;  // 0x39ad40: this system's share or the host's (script lock, forced move)
    // mcx4 (§15): the member that acts for Hack / Repair (Team_Member_With_Ability), else `o` itself.
    ObjectId acting_member(const Obj& o, const SpecialAbilityDesc& s) const;
    // mcx4 t23 (0x4cca10): Redirect_Blaster's new shot - at `target` (a redirect), or kNoObject: sent back with `angle`.
    bool redirect_shot(ObjectId victim, ObjectId target, const combat::ListenerShot& shot, float angle, uint32_t frame,
                       SimRng& rng);
    void snap_face(Obj& o, ObjectId target);  // 0x20acd0 + 0x3a8710 at a thrown ability's apply (LOB_SOLVER §3.5)
    void lock_pair(Obj& o, uint8_t flag, bool lock, uint32_t frame);  // a 0x3a8e50 lock / unlock pair of one caller
    void lightning_targets(Obj& o, const SpecialAbilityDesc& s, ObjectId primary, std::vector<ObjectId>& out);

    AbilityHost host_;
    const WorldQueries* world_ = &no_world();
    // Specific_Faction per special (AbilityData::specials index) resolved by set_host; -1 = unset / unknown.
    std::vector<int32_t> specific_faction_;
    SimRng* rng_ = nullptr;  // synced RNG for draws outside a tick (bind_rng) and inside (the hooks' rng)
    std::vector<SpawnRequest> spawns_;
    uint32_t spawn_serial_ = 1;
    std::vector<Mine> mines_;
    std::vector<BuzzCloud> buzz_;  // live buzz-droid clouds, request order
    void buzz_update(uint32_t frame);
    std::vector<PlayerEntry> player_entries_;
    std::vector<SourceEntry> source_entries_;
    std::vector<RemoteBomb> remote_bombs_;
    std::vector<ObjectId> scratch_;  // per-call query scratch (reserved)
    std::vector<int32_t> member_scratch_;  // §5.2 company member types (host query output)
    uint8_t direct_ctx_ = 1;         // activate_by_name: the apply comes from a direct order (not autofire)

public:
    // OI abilities: the synced RNG ability applies use outside the combat tick (commands 43 / 40 / Lua; chance rolls,
    // Confuse destinations, mine scatter). The tick binds its own for the tick's duration.
    void bind_rng(SimRng* rng) { rng_ = rng; }

private:
    combat::CombatSystem* combat_;
    const AbilityData* data_;
    AbilityConfig cfg_;
    std::vector<Obj> objs_;  // sorted by id
    // find()'s direct table: an objs_ index by id for ids in [0, kDirectIds), checked against objs_ (a stale entry reads as
    // absent); every change to objs_ re-records the entries from the first index it moved (reindex_from)
    static constexpr ObjectId kDirectIds = 1 << 22;  // limit: guard direct-table ids (16 MiB at most; larger ids still found)
    std::vector<int32_t> slot_by_id_;
    void reindex_from(size_t first);
    std::vector<AbilityEvent> events_;
    std::vector<AbilityVisualEvent> visuals_;  // presentation only (not hashed / saved; visual_events())
    uint32_t visual_serial_ = 0;               // the last AbilityVisualEvent::serial
    void visual(AbilityVisualKind k, uint32_t frame, ObjectId owner, ObjectId target, uint32_t special);
    std::vector<AbilityActivation> activations_;  // presentation only (not hashed / saved)
    uint32_t activation_serial_ = 0;
    std::vector<PlayerOverride> overrides_;
    struct TypeOverride {
        int32_t player;
        uint32_t desc;
        uint32_t crc;
        uint8_t enabled;
    };
    std::vector<TypeOverride> type_overrides_;  // insertion order; hashed only when non-empty
    std::vector<std::vector<uint32_t>> bm_blocked_;  // P4 tactical: per player, sorted unique name CRCs
    std::function<void(int32_t, bool)> fog_reveal_all_;  // fog follow-up (Force Sight)
};

}  // namespace alamo::tactical::abilities
