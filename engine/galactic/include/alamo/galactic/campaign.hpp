// S3 "Galactic economy & fleets": the galactic mode's simulation state and per-frame update
// (docs/re/GALACTIC_ECONOMY.md = GE, legacy docs/re/MAIN_LOOP.md, legacy docs/re/OBJECT_RUNTIME.md, legacy docs/re/COMMANDS.md).
//
// Ownership: GalacticSim owns the galactic data packs (players' credit store, PlanetaryDataPack-like
// planet state, FleetDataPack-like fleet state, production queues) and is the single mutation owner of
// them. Planets, fleets, starbases, structures and units are game objects in the caller's galactic
// primary ObjectStore (legacy docs/re/OBJECT_RUNTIME.md section 7): planets get PLANET, fleets FLEET + LOCOMOTOR, so
// the store's serviced list gives the original's newest-first service order. Unit -> fleet/planet
// membership lives here (ObjectStore has no container setter; ships carry no container).
//
// Per galactic frame f (update(), GE 5.1 as corrected by AI_GALACTIC_3 §5):
//   1. object services, newest registered first: fleet locomotors (motion, arrival, merge) and the
//      planet service: derived owner + political-control ramp, then ProductionBehavior::Service (the AI
//      market hook, then the planet's ground and space queues);
//   2. the planets' delayed-spawn (hero respawn) lists 0x3fc750 (P4 6.2), planet row order;
//   3. the store's delayed creations and deferred-delete flush (ObjectStore::update);
//   4. the fiscal cycle when next_cycle_frame <= f (income, black-market reroll); the first one is on frame 1350 (the
//      mode's frame-0 cycle runs before the galaxy exists: start() applies its empty bookkeeping);
//   5. the mode frame advances (T12), unless the galactic pause counter is raised (then nothing runs).
// Commands are applied by the host before update() (CommandPipeline::begin_tick -> handle_command);
// AI and Lua call execute() directly (legacy docs/re/COMMANDS.md section 5).
//
// Determinism: every container is a vector walked in index order (planets in <Locations> row order =
// the category-3 list order, players in player-list index order, fleets in creation order), all money
// and speed arithmetic is float32 in the documented order, the only RNG is the synced SimRng (one
// black-market draw per qualifying planet per fiscal cycle, planet order). The only parallel step is the
// owner derivation (pure, per planet) when every fleet services before every planet; its results are
// applied serially, so any ParallelFor gives identical state.
#pragma once

#include "alamo/galactic/campaign_types.hpp"

namespace alamo::galactic {

// How GalacticSim::visit_objects_at walks.
// Outside GalacticSim: clang rejects a nested type with member initialisers as a default argument of its own class.
struct PlanetWalk {
    bool orbit_first = false;
    bool stationary_fleets = false;
};

class GalacticSim {
public:
    // `rules`, `store` (the galactic mode's primary store) and `rng` (the session's SYNCED instance) must
    // outlive the sim.
    GalacticSim(const GalacticRules& rules, objects::ObjectStore& store, SimRng& rng);

    // Creates planet objects (row order), the starting forces (setup order), the first ownership pass
    // and the credit caps. Returns false (with diagnostics) when the setup is unusable.
    bool start(const GalacticSetup& setup, std::vector<std::string>* diagnostics = nullptr);
    // Optional fan-out for the owner derivation (results do not depend on it).
    void set_parallel_for(ParallelFor pf) { pf_ = std::move(pf); }

    // One galactic mode tick (see the header comment).
    void update();
    int32_t frame() const { return frame_; }  // mode frame (+0x10)
    int32_t galactic_day() const { return cycle_counter_; }  // fiscal cycle counter (+0x370)
    int32_t next_cycle_frame() const { return next_cycle_frame_; }
    int32_t last_cycle_frame() const { return last_cycle_frame_; }
    // Galactic pause counter (GMM +0x2c, MAIN_LOOP 1.5): while > 0 the mode frame is frozen and nothing
    // is serviced. The story block below freezes the frame the same way (paused()), except that the hero spawn
    // lists still run.
    void push_pause() { ++pause_; }
    void pop_pause() { if (pause_ > 0) --pause_; }
    // The counter alone (0x140b1540c): the "paused" argument of the story T9 (legacy docs/re/STORY.md 4.1 step 2) reads only this, not
    // the story block.
    int32_t pause_count() const { return pause_; }
    // The galactic "paused" query 0x4b2360: the pause counter, or the story block below. The command executors
    // (SpecialAbility 0x4b4d70, FleetManagement 0x5af260, MoveThroughObjects 0x3c4460, Invade 0x48ff50) and Lua
    // Move_Object 0x68f5b0 test the same two conditions (A1_READINGS §31.7).
    bool paused() const { return pause_ > 0 || story_block(); }
    // REMAINING_GAPS 6.4 story block: a story-linked battle is pending and the LOCAL player is attacker or defender of a
    // queued conflict (0x2b0350). Only the local player counts, whoever issued the command: an AI player's orders run
    // while the local player is in no queued conflict, and are dropped like the human's while it is.
    bool story_block() const {
        return linked_battle_pending_ && hooks_.conflicts && hooks_.conflicts->in_queued_conflict(reveal_.local_player);
    }
    // REMAINING_GAPS 6.4 (GMM +0xf0): set when story LINK_TACTICAL or a corruption mission queues its battle (0x28bd70;
    // refused - returns false - while one is already queued), cleared when that battle starts (0x28c640). Its effect on
    // commands and the paused query is story_block().
    bool queue_linked_battle() {
        if (linked_battle_pending_) return false;
        linked_battle_pending_ = true;
        return true;
    }
    void clear_linked_battle() { linked_battle_pending_ = false; }
    bool linked_battle_pending() const { return linked_battle_pending_; }
    // #999: the LandInvade presentation event of a Land_Invade call (galactic_events.hpp); invade() and the host's
    // story-linked land battle start raise it. No state changes.
    void land_invade_presented(int32_t player, PlanetIndex planet) {
        GalacticEvent ev;
        ev.kind = GalacticEventKind::LandInvade;
        ev.player = player;
        ev.planet = planet;
        emit(ev);
    }

    // ---- commands -----------------------------------------------------------------------------------
    // Applies one event for `player` (scheduled path and AI/Lua direct path alike). Handled:
    // MoveObjectToObject (object = fleet, target = planet), MoveThroughObjects (waypoint planets,
    // object = fleet), Production (build / cancel), Invade (land units from orbit), FleetManagement (FleetOp above:
    // form / detach / merge / launch / land, for the HUD's fleet drag, the AI and Lua alike), P4 sim: SpecialAbility
    // kinds 1 / 4 / 5 / 7 (special_systems.hpp; NotAllowed while the galactic pause is raised). Others (SpecialAbility
    // kind 6 included): Unhandled.
    RejectReason execute(uint8_t player, const commands::EventData& event);
    RejectReason handle_command(uint64_t tick, const commands::Command& cmd);  // for CommandPipeline::set_handler

    // ---- direct operations (Lua / story / tests) ------------------------------------------------------
    RejectReason enqueue(int32_t player, PlanetIndex planet, uint32_t type);
    // Cancel by index (0x403770). refund = the UI path (true).
    RejectReason cancel(int32_t player, PlanetIndex planet, uint32_t queue, uint32_t index, bool refund = true);
    // Re-evaluation (0x402490 / 0x402660): tail -> head, no refund, stops after deleting the head.
    void reevaluate_queue(PlanetIndex planet, uint32_t queue, int32_t level);
    RejectReason move_fleet(int32_t player, uint32_t fleet, PlanetIndex destination);
    // Explicit hop list (source first, consecutive planets must be graph neighbours).
    RejectReason move_fleet_path(int32_t player, uint32_t fleet, std::span<const PlanetIndex> path);
    // Battle retreat (0x2ba6c0 -> 0x39f380, BATTLE_TRANSITIONS §3.3a): the two-planet path [current, destination], one
    // straight hop whether or not a trade route joins them (no path finding). The normal departure / hop / arrival
    // machinery runs; the hop factor is the route's HS_Speed_Factor only when the planets are connected, else 1.0.
    // Refused (the fleet stays) when moving, not at a planet, the destination is its planet, or it cannot jump.
    RejectReason move_fleet_direct(int32_t player, uint32_t fleet, PlanetIndex destination);
    // Lua Launch_Units stand-in: the player's surface units at `planet` join the player's orbiting fleet.
    RejectReason launch_units(int32_t player, PlanetIndex planet, std::span<const ObjectHandle> units);
    // The battle retreat's lift-off (0x2ba850 [H]): `units`, on the surface or in the player's fleets in orbit, form one new
    // fleet above `planet`. A fleet left empty is gone. kNoFleet: none of them is alive.
    uint32_t lift_into_new_fleet(int32_t player, PlanetIndex planet, std::span<const ObjectHandle> units);
    // Invade stand-in: the player's ground units in orbit land (empty list = all of them). Refused when
    // hostile surface forces are present (that needs a tactical battle) [L].
    RejectReason invade(int32_t player, PlanetIndex planet, std::span<const ObjectHandle> units);
    // Removes a unit, structure, starbase or fleet (battle outcome / story stand-in).
    bool destroy_object(ObjectHandle object);
    // Lua-attached particles count in the owner's galactic free store but cannot be sent on missions.
    void attach_particle(ObjectHandle parent, int32_t lifetime);
    int32_t attached_particle_count(int32_t player) const;
    // mcx4 Q4 (MCX4_GAL2_RE_ANSWERS): an auto-resolve kill - the same removal, with ObjectDestroyed value 1.
    bool destroy_object_auto_resolve(ObjectHandle object);
    // mcx4 t22 (MCX4_RE_ANSWERS_TACTICAL §13 / MCX4_GAL2_RE_ANSWERS Q4: the battle end 0x2b5360 removes the members
    // marked lost): a company (Company_Units) that survives a fought battle with members dead keeps only its survivors,
    // as member types in Company_Units order; the next tactical spawn makes those. An empty list or the full member
    // list clears the record. Saved (galactic v12), hashed once one exists; dropped when the object is destroyed.
    void set_company_survivors(ObjectHandle company, std::vector<uint32_t> member_types);
    // #191 (docs/re/GALACTIC_SELL.md): the credits paid for an object (object +0x32c), written at its production
    // completion (0x402840 -> 0x499000) [H]; 0 for an object that was never produced (starting forces, spawns).
    float paid_cost(ObjectHandle object) const;
    void set_paid_cost(ObjectHandle object, float credits);  // 0 drops the record
    const std::vector<std::pair<int32_t, float>>& paid_costs() const { return records_.paid_costs; }  // (ObjectId, credits) ascending
    // GalacticSell (command 46, GalacticSellEventClass::Execute 0x5327a0) [H]: the object found by id (no owner check)
    // is removed with what it carries, and `player` (the issuer) gets back round(paid / 2) when paid > 1, nothing when
    // 0 < paid <= 1, else Build_Cost_Credits / 2 (integer halving). InvalidUnit when no live object has the id.
    RejectReason sell(int32_t player, ObjectHandle object);
    int32_t sell_refund(ObjectHandle object) const;
    // What the sell button offers `player` for an object at `planet` (0x2e8fb0 [H], docs/re/GALACTIC_SELL.md); nullopt: it
    // cannot be sold. in_production: an item in that planet's queues requires the structure, so the button is disabled.
    struct SellOffer {
        int32_t refund = 0;
        bool in_production = false;
    };
    std::optional<SellOffer> sell_offer(int32_t player, ObjectHandle object, PlanetIndex planet) const;
    const std::vector<uint32_t>* company_survivors(ObjectHandle company) const;  // nullptr = the full company
    // The company's current members: its survivor record, else its type's Company_Units (empty for a plain unit).
    std::vector<uint32_t> company_members(ObjectHandle company) const;
    // mcx4 t22 (§13 / Q4 step 3): the battle end removes a surviving company's lost members - each one is reported as
    // ObjectDestroyed value 2 (the story's STORY_DESTROY, and STORY_DEFEAT_HERO for a hero member, as 0x2b5360 runs
    // them through 0x3a01f0 / 0x327070), then the record becomes `survivors`. No respawn: 0x48eb10's TRANSPORT test
    // refuses while a teammate lives.
    void lose_company_members(ObjectHandle company, std::vector<uint32_t> survivors, PlanetIndex planet);
    float add_credits(int32_t player, float amount, bool notify_ai = true);  // A2K_T10_CREDIT_NOTIFY_RE Q3 table for the flag
    float player_income(int32_t player, bool consume);
    float planet_income(PlanetIndex planet, bool gross);
    // Planet_Income(P, gross = 0) 0x3f68b0 read-only, without its side effects (the galactic AI's income tokens) [port]:
    // in float, in this order: the unexpired IncomeAbility entries (list order), base x black-market multiplier, the
    // force-alignment term (when kept), the political term (owner not the neutral player), trade routes (neighbour a
    // planet held by the owner); then the min / max clamp, no siphon. 0 for a non-planet, an unknown type or a halt.
    float planet_income_preview(PlanetIndex planet) const;
    // #1031 (0x3e8a80 [H]), display only: planet_income_net_preview = planet_income(P, false) read-only, the siphon
    // included (*siphoned = the share it would take; 0 when it has ended or the planet is halted). player_income_preview =
    // Player_Income(player, consume = 0) 0x4b16f0 read-only: what the next fiscal cycle would pay (Text_Day_Credits).
    float planet_income_net_preview(PlanetIndex planet, float* siphoned = nullptr, std::vector<IncomeLine>* lines = nullptr) const;
    float player_income_preview(int32_t player) const;
    // mcx4 t09 (MCX4_T09_RE_ANSWERS Q1, getter 0x3716b0): the Corruption_N_Success_Credit_Bonus of the planet type's first
    // choice slot whose type is `type` (0 when none or `type` is none). first_corruption_player (0x2948d0): the first
    // player whose faction has Benefits_From_Corruption (kNoPlayer when none), who is paid on a normal completion.
    float corruption_credit_bonus(PlanetIndex planet, int8_t type) const;
    // #68 (0x3715d0): the Corruption_N_Success_Planet_Specific_Tactical_Upgrade of the same first matching slot, kNoIndex
    // when none.
    uint32_t corruption_tactical_upgrade(PlanetIndex planet, int8_t type) const;
    int32_t first_corruption_player() const;

    void recompute_credit_caps();

    // Instant corruption change (story / Lua / host stand-ins): cancels a running transition (0x4b6c50), sets the
    // type, rebuilds the particle pairs (0x3ff230), notifies. Timed changes: begin_corruption_gain / _removal.
    // #68: it leaves the per-planet tactical upgrade lists alone (0x3f9690's only callers are 0x3fc5b0 and 0x28dbe0).
    void set_corruption(PlanetIndex planet, int8_t type, int32_t corrupting_player);

    // ---- GRC: planet reveal (src/reveal.cpp) -------------------------------------------------------------------
    // The local player = the first human player in player order, pinned at start (kNoPlayer: nothing is revealed by
    // the pre-step). Multiplayer is not modelled (Is_Planet_Revealed would answer true).
    int32_t local_player() const { return reveal_.local_player; }
    bool is_planet_hidden(PlanetIndex planet) const;
    // Is_Planet_Revealed 0x3fa420 (takes no player: the local player's byte): no planet / hidden -> false;
    // auto-reveal -> true; else the byte.
    bool is_planet_revealed(PlanetIndex planet) const;
    // The raw byte D +0x2c9: the human hop gate, trade-route visibility, the hyperspace fleet test.
    bool planet_revealed_raw(PlanetIndex planet) const;
    void set_planet_revealed(PlanetIndex planet, bool revealed);
    // mcx4 t09 (MCX4_GAL2_RE_ANSWERS Q3, the fleet visibility vote 0x433090) [H]: whether the local player's client shows
    // `fleet` (its map icon, tooltip count, radar) and plays its Galactic_Fleet_Hyperspace departure SFX. Presentation
    // only: reads sim state, writes nothing, outside the CRC. True for the local player's own fleets and with no local
    // player; false for a dead fleet.
    bool fleet_visible_to_local(uint32_t fleet) const;
    // Batch form of fleet_visible_to_local for every fleet index: identical result, collects revealers once.
    void all_fleet_visible_to_local(std::vector<uint8_t>& out) const;
    bool planet_auto_reveal() const { return reveal_.auto_reveal; }
    void set_planet_auto_reveal(bool on) {
        if (reveal_.auto_reveal != on) {
            reveal_.auto_reveal = on;
            ++reveal_.meta_gen;
        }
    }  // story ENABLE_GALACTIC_REVEAL (0x44)
    uint64_t galaxy_meta_gen() const { return reveal_.meta_gen; }
    uint64_t galaxy_force_gen() const { return reveal_.force_gen; }
    // Story rewards (GRC 1.5): REVEAL_PLANET (0x33) on every planet of a type (`on` = atoi(Param2) != 0) and
    // REVEAL_ALL_PLANETS (0x39).
    void reveal_planets_of_type(uint32_t planet_type, bool on);
    void reveal_all_planets();
    // True once after a pre-step revealed something on a frame > 0 (SFXEvent_Planet_Revealed, presentation).
    bool consume_reveal_sfx();

    // ---- GRC 2: planet visibility masks (src/visibility.cpp) ----------------------------------------------------------
    // visibility_mask(planet, player) = the OR fold (0x3fa490 / 0x3fd080 / 0x50c550; the list min/max clamps have no
    // writer and are not modelled) of
    //   * baseline (key (planet, 0); the local player only): Planet_Owner 0x9FFF when the planet's owner is the local
    //     player, else the local faction's default (faction_default_visibility);
    //   * presence (key (planet, 1); players with an AI system only): the player's faction default, 0x71 with an own
    //     live fleet in orbit, | 0x191 with an own live surface unit; Maximum [port: the signalled level -1] when the
    //     player owns the planet;
    //   * always-on spies (Galactic_Automatic System_Spy_Ability, TypeSpecial::auto_spy_mask) of the player's live objects
    //     at a planet Q (orbit fleet members, surface units, structures, the planet itself when owned) where Q == planet or
    //     the object's type has Galactic_Influence_Range r > 0 and |Q - planet|^2 <= r^2 (float, as launch_reveal);
    //   * the stored entries of the (planet, player) list, in list order (Ground_Activated spies, story, host).
    // The derived three are recomputed on every query [port: the original upserts them into the list on each refresh
    // 0x3a51e0, i.e. on reveals, ownership, arrivals, spies, story; between refreshes its entries can be stale]. They are
    // pure functions of hashed state, so only the stored entries enter the CRC. 0 for an invalid planet / player.
    uint32_t visibility_mask(PlanetIndex planet, int32_t player) const;
    uint32_t visibility_presence(PlanetIndex planet, int32_t player) const;
    // Batch form of visibility_mask for every planet for `player`: identical bits, O(P + objects) instead of O(P^2 * objects).
    void all_visibility_masks(int32_t player, std::vector<uint32_t>& out) const;
    struct VisibilitySources {
        uint32_t baseline = 0, presence = 0, auto_spy = 0, stored = 0;
        uint32_t mask() const { return baseline | presence | auto_spy | stored; }
    };
    VisibilitySources visibility_sources(PlanetIndex planet, int32_t player) const;
    // The stored entries of (planet, player), list order (empty for an invalid pair).
    std::span<const VisibilityModifier> visibility_modifiers(PlanetIndex planet, int32_t player) const;
    // Upsert by key (an existing entry keeps its list position; a new one is appended). seconds < 0 (-1): never expires;
    // else expiry = mode frame + (int)((float)FPS x seconds + 0.5f) (0: removed by the next frame's planet service).
    // False for an invalid planet / player.
    bool add_visibility_modifier(PlanetIndex planet, int32_t player, const VisibilityKey& key, uint32_t value, float seconds,
                                 uint32_t name_hash = 0);
    // Removes the entry with that key; false when there was none.
    bool remove_visibility_modifier(PlanetIndex planet, int32_t player, const VisibilityKey& key);
    // Story SET_PLANET_VISIBILITY_LEVEL (0x51, 0x461a60): P1 planet, P2 faction (player_of_faction: first match), P3 level
    // text (parse_visibility_level) or "none" (case-insensitive) = remove, P4 key text -> key (planet, crc(P4)) and name
    // hash crc(P4) (special_name_crc), P5 seconds (missing = -1 = never). False when nothing was changed (bad planet /
    // faction / level, or "none" without an entry).
    bool story_set_planet_visibility(PlanetIndex planet, std::string_view faction, std::string_view level, std::string_view key,
                                     float seconds = -1.0f);
    // System_Spy_Ability, Ground_Activated (probe droid; applied through ground_activated_trigger / special_apply): one
    // entry per target planet in the owner's list, key (unit id, 0, ability name crc), value = the spy mask, duration =
    // Duration_In_Secs (fixed-up). Targets [M]: the unit's planet, or every planet within its type's
    // Galactic_Influence_Range (r > 0, squared <=, planet row order).
    // system_spy_remove (0x70fb90) drops every stored entry keyed by the unit, every planet and player; returns the count.
    int32_t system_spy_remove(ObjectHandle unit);
    // Trade-route visibility (GRC 2.4 step 4 / port note 8): both endpoints' raw revealed bytes (a missing planet counts
    // as revealed). Presentation.
    bool trade_route_visible(uint32_t route) const;

    // ---- GRC 4: corruption transitions (src/reveal.cpp) ----------------------------------------------------------
    // Fraction 0x4b7e20 (presentation only: particles, path tint, UI percent; game logic must not branch on it).
    // now = 0 -> the current mode frame.
    float corruption_transition_fraction(PlanetIndex planet, uint32_t now = 0) const;
    // 0x4b7e90: the pending type while a transition runs, else the current type.
    int8_t effective_corruption_type(PlanetIndex planet) const;
    bool corruption_transition_active(PlanetIndex planet) const;  // D +0x2e2 || +0x2e3
    struct CorruptionParticlePairs {
        bool present = false;  // particle object D +0x300
        float brightness_start = 1.0f, brightness_end = 1.0f, scale_start = 1.0f, scale_end = 1.0f, energy_start = 1.0f,
              energy_end = 1.0f;
    };
    CorruptionParticlePairs corruption_particle_pairs(PlanetIndex planet) const;
    // Wrappers 0x3f6810 (gain) / 0x3f6770 (removal): begin (guards of 0x4b72e0 / 0x4b7260) and rebuild the pairs
    // (the "increase_corruption" / "decrease_corruption" script notification is not emitted [port]). False when the
    // guard refused. Completion runs in the planet service (frame >= end).
    // Durations (GRC 4.3): corruption action direct path / mission success 5 s, Corrupt_Planet_Ability its +0x17C,
    // Remove_Corruption_Ability Corruption_Removal_Time_In_Secs, Death Star hack 5 s, story REMOVE_CORRUPTION P2
    // (default 10 s).
    bool begin_corruption_gain(PlanetIndex planet, int8_t type, int32_t corrupting_player, float seconds);
    bool begin_corruption_removal(PlanetIndex planet, float seconds);
    void cancel_corruption_transition(PlanetIndex planet);  // 0x4b6c50
    void set_black_market_influence(PlanetIndex planet, bool on);
    void set_destroyed(PlanetIndex planet, bool destroyed);
    void set_credit_halt(PlanetIndex planet, int32_t until_frame);
    void set_siphon(PlanetIndex planet, int32_t player, float fraction, int32_t until_frame);
    // ---- galab (src/galab_abilities.cpp, legacy docs/re/GALAB_ABILITIES_RE.md) ------------------------------------------
    // Accept tests of the Ground_Activated GALAB abilities (also used by AI and UI callers): Remove_Corruption (own planet,
    // corrupted, no transition), Planet_Destruction (not destroyed, owner not self / ally), Siphon_Credits (owner not self
    // / ally, playable).
    bool remove_corruption_accepts(int32_t player, PlanetIndex planet) const;
    float corruption_removal_cost(const SpecialAbilityDef& a, PlanetIndex planet) const;
    bool planet_destruction_accepts(int32_t player, PlanetIndex planet) const;
    bool siphon_accepts(int32_t player, PlanetIndex planet) const;
    // The Space_ / Land_Upgrade_Type list of the player's held Galaxy_Wide_Upgrade bonuses (player +0x300 / +0x318),
    // spawned for the player at the start of a space / land battle (0x2afc10).
    std::vector<uint32_t> player_upgrades(int32_t player, bool space) const;
    // #68 (0x281620 / 0x281760): the player's planet_upgrades types for `planet`, in list order (empty for an invalid
    // player). The battle start spawns the affiliated DUMMY_UPGRADE ones for the player (CampaignBattles).
    std::vector<uint32_t> planet_upgrades(int32_t player, PlanetIndex planet) const;
    // The live objects at a planet, the one walk behind the galactic ability rules (#134): the surface units in list order,
    // then the contents of the live fleets in orbit (fleets in arrival order, members in fleet order) [M]. orbit_first
    // swaps the two lists (Neutralize_Hero's candidates); stationary_fleets skips a moving fleet (the political holders).
    // f(ObjectHandle, bool in_orbit); when f returns bool, true stops the walk and visit_objects_at returns true.
    template <class F>
    bool visit_objects_at(PlanetIndex planet, F&& f, PlanetWalk walk = {}) const;
    // Tarkin's Political_Transition_Bonus at the planet: the product over stacking categories of the smallest
    // Time_Reduction_Percentage of the owner's holders present (1.0 = none); it divides the political ramp time.
    float political_transition_factor(PlanetIndex planet) const;
    // Tarkin's Political_Control_Protection (GA §6.1): a holder of the planet's owner is there (the planet's D +0x250
    // list is non-empty). While it is, an adverse political update (owner change or a lower target) skips the ramp.
    bool political_control_protected(PlanetIndex planet) const;
    PlanetIndex home_planet(int32_t player) const {
        return valid_player(player) ? players_[static_cast<size_t>(player)].home : kInvalidPlanet;
    }
    // Neutralize_Hero (GALAB §7). Accept (vf5 0x6166d0): a planet with no hack-target super weapon in orbit. Candidates
    // (0x615fd0 + cost 0x6171e0): the visible enemy heroes in orbit, then on the surface, then the siphoning hero; each
    // with its two respawn times drawn (synced, Get_Float) and its cost lines. Draws: call it only where the original does.
    bool neutralize_accepts(PlanetIndex planet) const;
    std::vector<NeutralizeCandidate> neutralize_candidates(const SpecialAbilityDef& a, ObjectHandle neutralizer, int32_t player,
                                                           PlanetIndex planet);
    // The planet's Hero_Protection multiplier for `target` (map D +0x2A8 without the target's own entry): over stacking
    // categories, the product of each category's largest Neutralization_Cost_Multiplier (1.0 = none).
    float hero_protection(PlanetIndex planet, ObjectHandle target) const;
    // GameScoring Get_Neutralized_Count_For_Type(type, player): heroes of `type` neutralized by `player` (saved, hashed).
    int32_t neutralized_count(int32_t player, uint32_t type) const;
    // The last human Neutralize_Hero panel (NeutralizeDialog event): its candidates, neutralizer and planet. Not sim state.
    const std::vector<NeutralizeCandidate>& neutralize_offer() const { return neutralize_offer_; }
    // 0x616740: execute one candidate for `neutralizer` (SpecialAbility kind 3, and the AI pick).
    RejectReason neutralize_execute(int32_t player, PlanetIndex planet, ObjectHandle neutralizer, const NeutralizeCandidate& c);
    void set_income_limits(PlanetIndex planet, bool has_min, float min_value, bool has_max, float max_value);
    void add_income_entry(PlanetIndex planet, float value, int32_t expiry);
    void set_hidden(PlanetIndex planet, bool hidden);
    // Set_Tech_Level 0x288980 (REMAINING_GAPS 1.4): level < 1 -> 0, then min(level, max tech). With `sweep`, every type
    // in type order that is affiliated with the player's faction, Tech_Level < the new level, Build_Initially_Locked,
    // Build_Can_Be_Unlocked_By_Slicer and not yet unlocked joins the unlocked list (TypeUnlocked events, value 1).
    // Story SET_TECH_LEVEL, Lua Set_Tech_Level, production of a Build_Advances_Tech_Level item and the campaign start
    // sweep; skirmish-style callers pass sweep = false.
    void set_tech_level(int32_t player, int32_t level, bool sweep = true);
    // 0x282190: tech + 1 with the sweep when below the max tech; false at max (slice, Give_Random_Sliceable_Tech,
    // story BUILDABLE_UNIT).
    bool raise_tech_level(int32_t player);

    // ---- queries ----------------------------------------------------------------------------------------
    const GalacticRules& rules() const { return *rules_; }
    // TypeSpecial::trigger_order entry (SpecialApplied.value) -> definition. Public for the app's activation
    // presentation (#62 t06).
    const SpecialAbilityDef& special_def(uint32_t ref) const;
    const objects::ObjectStore& store() const { return *store_; }
    const PlanetGraph& graph() const { return graph_; }
    const GalaxyMap& map() const { return map_; }
    std::span<const PlayerState> players() const { return players_; }
    std::span<const PlanetState> planets() const { return planets_; }
    // AI_GALACTIC_TOKENS §9.4: the planet's persisted tactical built objects, for the battle host that adds / removes
    // records (null for a bad row). The vector lives as long as the session (planet rows are never re-created).
    std::vector<PersistedBuiltObject>* built_objects(PlanetIndex planet) {
        return planet < planets_.size() ? &planets_[planet].built_objects : nullptr;
    }
    // map1 t06 (REMAINING_GAPS 3.2 step 4): a galactic structure's tactical placement memory, written by the battle host when
    // it places the structure on a map marker: obj +0x3ac (the slot index) and +0x3b0 (the marker's map object id). The next
    // battle on that planet reuses the remembered marker before the normal placement (pass 1). The original keeps both on the
    // object; the port keeps one record per galactic object id (id-ascending). Saved (v9, live objects only), hashed in the
    // "MSL1" tail once a live entry exists.
    using StructureSlot = galactic::StructureSlot;  // galactic_parts.hpp
    const StructureSlot* structure_slot(objects::ObjectId object) const;
    void set_structure_slot(objects::ObjectId object, int32_t slot, int32_t marker);
    std::span<const StructureSlot> structure_slots() const { return records_.structure_slots; }
    // ui4 t13 (COMMANDS kind 53 SetMarkerID, execute 0x5b0660; GALACTIC_PLANET_MAP §4.4-§6.2): the marker alone (+0x3b0) of
    // any object, kept in the same records - a structure's for its next battle placement, a landed unit's for its planet-map
    // pad. The slot (+0x3ac) is kept; a record with neither (slot and marker -1, the object's default) is erased.
    void set_object_marker(objects::ObjectId object, int32_t marker);
    // #515 fleet lead ("pathfinder", legacy docs/re/UI.md §7.4 [H]): unit +0x1b0 -> UI record +0x32, set by COMMANDS kind 56
    // SetGUIIndex (execute 0x5b12a0) to (index == Pathfinder_Slot_Index, 999). No unit starts as one; the organiser's
    // q{n}_0000 pad drop is the only writer. Read by the land lead rule (a) (0x29c0c0, TACTICAL_GAPS §4.2) and the
    // sandbox flagship split (0x2bd500 rule 3). Kept as object ids (ascending); saved (v17) and hashed ("PFL1") for live
    // objects only. set_gui_index: the issuer's own live unit [port: retail's execute checks no owner, but its only
    // sender, the organiser, offers own units only, so the check refuses only forged commands; tier 1 unchanged for
    // retail-reachable input]; InvalidUnit / NotOwner. Moving units into a fleet that already has a lead clears the moved
    // units' flags (the organiser drop 0x3d02e0 does it before its merge [H]; here every FleetManagement op that adds
    // units to an existing fleet does) [port: retail's other merge paths are not traced; the clear keeps one lead per
    // fleet, the state the organiser drop itself leaves, so the lead rule reads the same unit; tier 2].
    bool pathfinder(ObjectHandle unit) const;
    RejectReason set_gui_index(int32_t player, ObjectHandle unit, uint32_t index);
    std::span<const int32_t> pathfinders() const { return records_.pathfinders; }
    // Owner filter 0x4b7d90: erase every record of `planet` whose owner is not `keep`, walking last to first (the order of
    // the rest is unchanged). Called after every land result (ConflictManager: fought battle, land auto-resolve, invasion
    // without a battle); other owner changes keep the records.
    void keep_built_objects(PlanetIndex planet, int32_t keep);
    // #459 (docs/re/HOLOCRON_SUMMARY_SORT.md): the planet's persistent upgrade objects. add = 0x4b7090 ("Successfully added
    // to persistent tracking"; refused when a record of the same owner and type is there), remove = 0x4bb690 (the record
    // of that owner and type) [H]. False when nothing changed.
    bool add_upgrade_object(PlanetIndex planet, int32_t owner, uint32_t type);
    bool remove_upgrade_object(PlanetIndex planet, int32_t owner, uint32_t type);
    std::span<const FleetState> fleets() const { return fleets_; }
    std::span<const uint32_t> live_fleets() const { return live_fleets_; }
    // [port: Gabriel, 2026-11-13] Fleet and ship names (docs/DECISIONS.md "Fleet and ship names"; retail has none). A name
    // belongs to a fleet object or a unit object (it stays with a unit that changes fleets; a merged-away fleet's name goes
    // with it). Presentation only: no sim system reads a name, so names are saved (galactic.state v7) but not hashed.
    // object_name: "" = no name (the HUD shows the default). rename: the issuer's own live fleet, or a live unit the
    // issuer owns that is in a fleet or on a planet's surface list; `name` is normalised (commands::normalize_object_name),
    // empty clears. InvalidUnit (no such fleet / unit) / NotOwner / InvalidTarget (bad name).
    // Allowed while paused (it changes nothing the sim reads). Event: commands::rename_object_event (PortExtension).
    std::string_view object_name(ObjectHandle object) const;
    RejectReason rename(int32_t player, ObjectHandle object, std::string_view name);
    // Every stored name {ObjectId, name}, id-ascending (names of dead objects are dropped on the next rename / save).
    std::span<const std::pair<int32_t, std::string>> object_names() const { return records_.names; }
    float credits(int32_t player) const { return players_[static_cast<size_t>(player)].account.credits; }
    int32_t neutral_player() const { return neutral_player_; }
    int32_t player_of_faction(std::string_view faction) const;
    int32_t player_of_faction(uint32_t faction) const;  // first player of that faction index, kNoPlayer when none
    uint32_t fleet_of(ObjectHandle object) const;    // kNoFleet if not a live fleet object
    PlanetIndex planet_of(ObjectHandle object) const;  // planet row of a planet object
    // Live fleets of `player` orbiting `planet`, orbit order.
    std::vector<uint32_t> fleets_at(PlanetIndex planet, int32_t player) const;
    // The fleet of `owner` in orbit slot `slot` of `planet`, kNoFleet if none (orbit order is the search order).
    uint32_t fleet_in_slot(PlanetIndex planet, int32_t owner, int32_t slot) const;
    // True while no slot was ever chosen by a command: slots are then only auto-assigned and not hashed (see hash_slots).
    bool slot_state_default() const { return !slot_choices_; }
    // PlanetState::structures holds the ground and the orbital family; these see completed ground buildings only.
    bool is_live_ground_structure(ObjectHandle h) const;
    int32_t ground_structure_count(PlanetIndex planet) const;
    // Ground base level (planet data +0x130) [M]: the ground structure count, at most 5.
    int32_t ground_base_level(PlanetIndex planet) const;
    // STRATEGIC_GAPS §1.3 step 18: the planet's ground (orbital) family structures on the surface - none without a ground
    // base level (a starbase) - plus the queued items of that family in both queues, every player's.
    int32_t structure_family_count(PlanetIndex planet, bool orbital) const;
    int32_t planets_owned(int32_t player) const;
    int32_t derive_owner(PlanetIndex planet) const;  // GE 4.1 precedence (pure)
    int32_t physical_owner(PlanetIndex planet) const;  // GE 4.1 steps 1-5 only; kNoPlayer when none (bkg2 b0125)
    int32_t residual_owner(PlanetIndex planet) const;  // gal1 t01: residual influence (0x3f3830 step 7); kNoPlayer when none
    int32_t political_control_level(PlanetIndex planet) const;  // the planet's Political_Control v, 0..5 (story override first)
    // Target political control (bkg2 b0125, BKG1_RE_ANSWERS 9; 0x3f3830 / 0x3f6af0 / 0x3f6df0) [H] for the derived owner.
    int32_t target_political_control(PlanetIndex planet, int32_t derived) const;
    bool corrupted(PlanetIndex planet) const { return planets_[planet].corruption != kCorruptionNone; }
    float build_time_for(int32_t player, PlanetIndex planet, uint32_t type) const;
    int32_t build_cost_for(int32_t player, PlanetIndex planet, uint32_t type) const;
    // A2K_T01_BUILD_COST_RE 1.2 (0x559c10 price / 0x55a010 time): the production bonus of `type` built by `player` at
    // `planet` = sum over stacking categories (ascending) of the largest value in each, over the merged player-wide
    // and planet-local tables, capped at 0.999999; the multiplier is 1 - bonus. 0 when nothing applies.
    float production_bonus(int32_t player, PlanetIndex planet, uint32_t type, bool time) const;
    // [port] While a QueryScan lives, the galaxy-wide holder scans of production_bonus (the player's production
    // abilities) and of the visibility fold (the player's always-on spies) run once per player and are reused. Only for
    // a run of const queries (the sim cannot change under it): a build bar asks for hundreds of types and a galaxy map
    // for every planet, each scan walking every object; Thrawn's Revenge's galaxy made that seconds per frame. Nested
    // scopes keep the outer memo.
    struct AutoSpyHolder {
        uint32_t mask = 0;
        PlanetIndex at = 0;
        float range = 0.0f;  // the holder type's reach (influence range, its company units' too); <= 0: only `at`
    };
    // True when `type` passes every planet-independent buildability gate for `player` (subset of build_check steps).
    bool type_globally_buildable(int32_t player, uint32_t type) const;
    // O(1) self-validating hint lookup for the planet whose surface list holds `unit` (kInvalidPlanet if none).
    PlanetIndex surface_planet_of(ObjectHandle unit) const;
    // Clears any active QueryScan memo in place when the sim mutates underneath an outer scan.
    void invalidate_query_memo() const {
        if (query_memo_) query_memo_->clear();
    }
    struct QueryMemo {
        // per player: the galaxy-wide production ability indices of its holders, each once
        std::vector<std::pair<int32_t, std::vector<uint32_t>>> production;
        // per player: its always-on spy holders (planets it owns, its live objects at every planet)
        std::vector<std::pair<int32_t, std::vector<AutoSpyHolder>>> auto_spy;
        // per planet (indexed by it; ready once filled): the planet-local production ability indices (its type's, its
        // owner's holders there), each once; an AI plan solve asks production_bonus for every candidate type at every
        // source planet
        std::vector<std::vector<uint32_t>> local_production;
        std::vector<uint8_t> local_ready;
        // per (player, type, time): the player-wide part of production_bonus: the largest value per stacking category,
        // and the bonus it gives alone (no planet-local record)
        struct PlayerBonus {
            std::vector<std::pair<int32_t, float>> cats;
            float alone = 0.0f;
        };
        std::unordered_map<uint64_t, PlayerBonus> player_bonus;
        // the last build_time_for (player, planet, type) and its value: a solve's can-build check asks it and its
        // estimate asks it again at once
        uint64_t build_time_key = ~uint64_t{0};
        float build_time = 0.0f;
        // per type: its Required_Special_Structures sorted (build_time_for's factory count at every source planet)
        std::unordered_map<uint32_t, std::vector<uint32_t>> sorted_required;
        // per player: live_count() and queued_count() maps built once per QueryScan instead of per (type, planet)
        std::vector<std::pair<int32_t, std::unordered_map<uint32_t, int32_t>>> live_counts;
        std::vector<std::pair<int32_t, std::unordered_map<uint32_t, int32_t>>> queued_counts;
        // per planet: unique live structure type indices (sorted) + 64-bit bloom filter (build_check step 14)
        std::vector<std::vector<uint32_t>> planet_structures;
        std::vector<uint64_t> planet_structure_bloom;
        std::vector<uint8_t> planet_structures_ready;
        // per planet: cached ground_base_level() (-1 = uncached)
        std::vector<int8_t> ground_base_levels;
        void clear();
    };
    class QueryScan {
    public:
        explicit QueryScan(const GalacticSim& g);
        ~QueryScan();
        QueryScan(const QueryScan&) = delete;
        QueryScan& operator=(const QueryScan&) = delete;

    private:
        const GalacticSim& g_;
        std::unique_ptr<QueryMemo> memo_;  // set when this scope is the outermost
    };
    bool pays_as_you_go(int32_t player) const;
    // `for_path`: the view only feeds the path rules (find_fleet_path, the AI floods), which read the local visibility
    // mask only for a human or AI-less mover (PlayerView::is_passable): for any other the mask's auto-spy scan is skipped
    // and ownership_visible / local_orbit_visible stay empty.
    PlayerView player_view(int32_t player, bool for_path = false) const;

#include "alamo/galactic/campaign/hooks.inl"
    // ---- S10 battle transitions (conflicts.hpp) ----------------------------------------------------------
    void set_conflict_hooks(ConflictHooks* hooks) { hooks_.conflicts = hooks; }
    ConflictHooks* conflict_hooks() const { return hooks_.conflicts; }
    // Hostility = relation(a, b) == Enemy (every galactic consumer: interception, blockade, conflicts, victory, AI).
    bool is_hostile(int32_t a, int32_t b) const { return hostile(a, b); }
    // ---- diplomacy (Lua Make_Ally / Make_Enemy / Is_Ally / Is_Enemy) ----
    // relation(): Neutral for an invalid player. set_relation() writes a's own entry for b only, as Make_Ally / Make_Enemy
    // do (0x288800 [H]); ignored for a == b, r == Self or an invalid player. The table is hashed (diplomacy tail)
    // once anything was set; reset_relations() returns to the defaults (and drops the tail).
    Relation relation(int32_t a, int32_t b) const;
    void set_relation(int32_t a, int32_t b, Relation r);
    void reset_relations() {
        relations_.clear();
        ++reveal_.meta_gen;
    }
    bool allied(int32_t a, int32_t b) const;  // relation 0 in the original: self or Ally ("held by me or an ally")
    bool diplomacy_state_default() const;      // relation table and unlocked lists untouched (tail skipped)
    // Planet in the galactic conflict list: impassable for the path finder (legacy docs/re/GALACTIC.md §3 check 4).
    void set_in_battle(PlanetIndex planet, bool on);
    // Battle write-back: replaces the planet's starbase by `type` (level = its Base_Level, same owner);
    // kNoIndex destroys it (level 0). False when there is no starbase.
    bool replace_starbase(PlanetIndex planet, uint32_t type);
    // The planet's current starbase type (0x3f8b40, planet data +0x140; A2GAL_READINGS 2.2), kNoIndex for none. refix t05
    // [port] decision: the original keeps the starbase as a TYPE on the planet (no object); the port keeps it as the
    // planet's starbase object, so the type is that object's type. starbase, starbase_level and starbase_owner are set
    // and cleared together (create_unit, replace_starbase, destroy_object, the story capture, load), and update()
    // clears level and owner of a planet whose starbase object was removed outside the sim (a direct ObjectStore
    // destroy, e.g. a galactic Lua Take_Damage), as destroy_object does, so no "level without a starbase" state lasts
    // past the next galactic frame.
    uint32_t starbase_type(PlanetIndex planet) const;
    // Clears a production queue without refunds (capture after a won battle, §3.2).
    void clear_queue(PlanetIndex planet, uint32_t queue);
    // Appends a host-made event (battle results) to the S4 stream (stamped with the mode frame).
    void post_event(const GalacticEvent& e) { emit(e); }
    // Land campaign-battle credit transfer (A1 tactical_credits.hpp): the player's account and its AI
    // Credit_Multiplier (1 for humans / no difficulty). Null for an invalid player.
    econ::CreditAccount* credit_account(int32_t player) {
        return valid_player(player) ? &players_[static_cast<size_t>(player)].account : nullptr;
    }
    float ai_credit_multiplier(int32_t player) const { return valid_player(player) ? credit_multiplier(player) : 1.0f; }
    // the AI player's DifficultyAdjustments entry (AI_GALACTIC §1.2 GetAdj; tactical damage / health / shield
    // multipliers). Null for humans, players without an AI system or adjustment (the all-1.0 dummy) and invalid players.
    const DifficultyRules* ai_difficulty(int32_t player) const;
    // skm2 t01 (SKIRMISH_SETUP 1.1, Set_Difficulty 0x4b0dc0): the AI player's DifficultyAdjustments row (`difficulty` =
    // a GalacticRules::difficulties index, kNoIndex = none). False for humans, players without an AI system, invalid
    // players and an unchanged row. The host rescales the running battle's objects (CombatSystem::set_player_difficulty).
    bool set_ai_difficulty(int32_t player, uint32_t difficulty);

#include "alamo/galactic/campaign/story.inl"
#include "alamo/galactic/campaign/special_systems.inl"
#include "alamo/galactic/campaign/strategic.inl"
    // ---- the galactic victory monitor's records and event-driven tests (victory.cpp) ----------------
    // Records (setup 0x289a90, per player): none for an Is_Neutral faction; the Human_ list for the
    // starting_active_faction's player(s); every other player the AI_ list plus one implicit Opponent_Controls_No_Planets
    // (no faction filter) when that list is non-empty. Every record has countdown 30 frames. Built from the rules and
    // the current player list (start() calls it with setup.victory; tests and hosts may call it after start()). Not
    // saved: start() rebuilds it from the same setup before a load.
    void set_victory_rules(VictoryRules rules);
    const VictoryRules& victory_rules() const { return victory_.rules; }
    std::span<const VictoryRecord> victory_records() const { return victory_.records; }
    // 0 = no records (neutral), 1 = Human_ list, 2 = AI_ list.
    uint8_t victory_side(int32_t player) const {
        return valid_player(player) && static_cast<size_t>(player) < victory_.side.size() ? victory_.side[static_cast<size_t>(player)] : uint8_t{0};
    }
    // [port] (headless AI-vs-AI): a player counts as AI for the type 1 "both AI" skip only when it is AI-controlled, not
    // human and not on the Human_ side, so the Starting_Active_Player slot an AI plays stays "the human".
    bool victory_ai_player(int32_t player) const;
    // Test wrapper 0x28f570: false when `player` has no record of `type`; while the monitor is held, queue {type,
    // player} (no duplicates) and answer false; once something is declared, true only for the declared {type, player};
    // else run the test and, when it passes, declare it (claim with the record's countdown). True = passed.
    bool victory_test(int32_t player, VictoryCondition type);
    // The declared claim: the first claim whose {type, player} is registered (a record, or a story claim), else null.
    const VictoryClaim* victory_declared() const;
    // Deferred {player, type} tests (monitor +0x60), queue order. Saved (v6), hashed in the "OIG1" tail once non-empty.
    std::span<const std::pair<int32_t, uint8_t>> victory_deferred() const { return victory_.deferred; }

    // ---- CRC ----------------------------------------------------------------------------------------------
    // Ordered digest of every S3 data pack (players, planets incl. queues and income lists, fleets, cycle).
    void hash_state(StateHasher& h) const;
    // N1 save / load (contract: alamo/core/save_file.hpp; layout in src/galactic_save.cpp), chunk "galactic.state".
    // Every galactic data pack (players, planets incl. queues / income / visibility / respawn lists, fleets incl. paths
    // and slots, relations, OI / GRC state, pending S4 events, mode counters). read() needs the session built from the
    // same setup (start()) and the store restored first (objects are saved by ObjectId); false and nothing changed on
    // a version / fingerprint mismatch, an invalid value, an unknown object id or truncated data. Hooks are the host's.
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);
    // Registers "<prefix>.state" (hash_state) and, when include_store, the store as "<prefix>.objects"
    // (+ "<prefix>.objects.parity", the retail object-CRC sum). The SimRng is the host's to register.
    void register_crc(CrcRegistry& registry, const std::string& prefix = "galactic", bool include_store = true) const;
    // Launch reveal 0x4f40c0 (REMAINING_GAPS 6.1), on lift-off from `planet`: R = max Galactic_Influence_Range of the
    // unit's type and its Company_Units [port: a company is one galactic object]; R <= 0 -> the launch planet's influence
    // set only, else every planet within R (squared 3-D distance <=, planet row order).
    void launch_reveal(PlanetIndex planet, ObjectHandle unit);
    // The route of a player's order from `source`: refused for a story-restricted or unreachable destination. `hidden`: every
    // moving unit is (0x3a9760), which lets it pass enemies.
    RejectReason order_path(int32_t player, PlanetIndex source, PlanetIndex destination, bool hidden, std::vector<PlanetIndex>& path);
    bool surface_defended(PlanetIndex planet, int32_t player) const;  // hostile ground forces: landing needs a battle
    bool invasion_disabled(PlanetIndex planet) const;                 // the story locks out invasion orders here
    void emit_units_landed(int32_t player, PlanetIndex planet, size_t count);  // the last `count` surface units
    // Surface test 0x375220 (STRATEGIC_GAPS 1.3 step 24) [H]: the type's Planet_Surface_Accessible, false once the planet
    // is destroyed (planet data +0x2C8). Every retail caller goes through it (land, invade, auto-land, AI token, build).
    bool surface_accessible(PlanetIndex planet) const {
        if (planet >= planets_.size()) return false;
        const PlanetState& p = planets_[planet];
        return !p.destroyed && (p.type >= rules_->types.size() || rules_->types[p.type].surface_accessible);
    }

private:
    struct Derived {
        int32_t owner = kNoPlayer;
    };
    const FactionRules& faction_of(int32_t player) const;
    bool benefits(int32_t player) const;
    bool hostile(int32_t a, int32_t b) const;
    bool valid_player(int32_t p) const { return p >= 0 && static_cast<size_t>(p) < players_.size(); }
    bool valid_planet(PlanetIndex p) const { return p < planets_.size() && planets_[p].is_planet; }
    float credit_multiplier(int32_t player) const;
    int32_t planet_base(const PlanetState& p) const;
    // planet_income_preview's sum before the clamp; false for a non-planet, an unknown type or a halt.
    bool planet_income_preview_sum(PlanetIndex planet, float* sum, std::vector<IncomeLine>* lines = nullptr) const;
    void set_income_entry(PlanetState& p, uint8_t kind, float value);
    void remove_income_entry(PlanetState& p, uint8_t kind);

    // every player in player order, `types` in order per player; the first pass stops the walk.
    void victory_tests(std::initializer_list<VictoryCondition> types);
    // ownership
    void apply_ownership(PlanetIndex planet, int32_t derived);
    void first_political_corruption(PlanetIndex planet);  // 0x3fb040's first-call type-3 block
    void on_owner_change(PlanetIndex planet, int32_t old_owner);
    // production
    int32_t queue_kind_of(const TypeInfo& t) const;  // -1 = not producible
    bool prerequisites_met(int32_t player, PlanetIndex planet, const TypeInfo& t, bool at_enqueue) const;
    // The planet type's corruption choice of `type`: its Success_Unlock_Unit_Type, kNoIndex when none.
    uint32_t corruption_unlock(PlanetIndex planet, int8_t type) const;
    // REMAINING_GAPS 1.5 item 5 (0x3f9690), after the planet's corruption changed from (old_type, old_player): the
    // replaced type's Success_Unlock_Unit_Type leaves the old player's unlocked list (even when another planet still
    // grants it), the current type's joins the corrupting player's when its planet build cost (0x3711c0) > 0.
    void corruption_unlocks(PlanetIndex planet, int8_t old_type, int32_t old_player);
    // pay_corruption_bonus (MCX4_T09_RE_ANSWERS Q1): corruption_credit_bonus(planet, type) added to `player` as a float,
    // notify 0, when > 0 (0x3f9690 step 2 and the first-owner path 0x3fb040).
    void pay_corruption_bonus(PlanetIndex planet, int8_t type, int32_t player);
    // #68 (0x3f9690 [H]), after the planet's corruption changed from old_type to new_type: every player with a faction
    // gets {planet, the faction's Automatic_Planetary_Corruption_Upgrade_Type of new_type} (0x33e310) and loses the one of
    // old_type; then `player` (P: no-op when invalid) gets the planet type's Success_Planet_Specific_Tactical_Upgrade of
    // new_type (0x3715d0) and loses the one of old_type. kCorruptionNone on either side skips that side.
    void corruption_upgrades(PlanetIndex planet, int8_t new_type, int8_t old_type, int32_t player);
    // enqueue()'s checks; *cost = the build cost when None (A2 galactic: shared with can_enqueue).
    RejectReason check_enqueue(int32_t player, PlanetIndex planet, uint32_t type, int32_t* cost) const;
    void restart_head(BuildEntry& e) const;
    void pop_head(PlanetIndex planet, uint32_t queue);
    void service_production(PlanetIndex planet);
    void planet_production(PlanetIndex planet);  // production hook + service_production
    void complete_build(PlanetIndex planet, const BuildEntry& e);
    bool enemy_fleet_in_orbit(PlanetIndex planet, int32_t player) const;
    // #433 (docs/re/STARBASE_ORBIT_FLEETS.md) [H]: the starbase orbit test of production rule 2 (0x402840) and buildability
    // step 20 (0x2804d0): an alive fleet in the orbit whose owner is not `player` (allies and neutrals included) and that
    // is not hidden (0x3a9760), and whose fleet data byte +0x94 is set (FleetState::counts_for_starbase, #456).
    bool starbase_orbit_blocked(PlanetIndex planet, int32_t player) const;
    bool contested_surface(PlanetIndex planet) const;
    // objects
    ObjectHandle spawn(int32_t player, PlanetIndex planet, uint32_t type, ObjectHandle container);
    bool create_unit(int32_t player, PlanetIndex planet, uint32_t type);
    // slot < 0: the owner's lowest free slot (settle_slots); else that slot as it is, shared or not (0x4338d0 with a literal).
    uint32_t create_fleet(int32_t player, PlanetIndex planet, int32_t slot = -1);
    // 0x400f30's orbit slot for a new company fleet [H]: the first of 1, 2 that no fleet of any owner holds there when the
    // transport is hidden (galactic stealth, 0x3a9760), else (or when both are held) 0.
    int32_t company_orbit_slot(PlanetIndex planet, ObjectHandle transport) const;
    void fleet_member_joined(uint32_t fleet, ObjectHandle unit);  // the sticky story auto-resolve lock
    uint32_t orbit_fleet(int32_t player, PlanetIndex planet);  // find or create
    void kill_fleet(uint32_t fleet);
    void remove_from_orbit(PlanetIndex planet, uint32_t fleet);
    // fleets
    RejectReason begin_move(uint32_t fleet, std::vector<PlanetIndex> path);
    float departure_speed(std::span<const ObjectHandle> units, std::vector<uint8_t>& carried, std::vector<uint32_t>& stay) const;
    void depart_hop(uint32_t fleet, PlanetIndex from, PlanetIndex to, bool leave_orbit);
    void service_fleet(uint32_t fleet);
    void arrive(uint32_t fleet);
    bool orbit_conflict(PlanetIndex planet, uint32_t fleet) const;
    void merge_fleet(uint32_t from, uint32_t into);
    // Orbit slots (src/fleet_slots.cpp)
    void settle_slots(PlanetIndex planet);                       // unslotted idle fleets take the owner's lowest free slot
    int32_t lowest_free_slot(PlanetIndex planet, int32_t owner, uint32_t except) const;  // -1: all kOrbitSlots taken
    bool place_in_slot(uint32_t fleet, int32_t slot);            // false: slot invalid or taken by another fleet
    uint32_t slot_occupant(PlanetIndex planet, int32_t owner, int32_t slot, uint32_t except) const;
    void hash_slots(StateHasher& h) const;
    RejectReason fleet_management(int32_t player, const commands::EventData& ev);  // FleetOp (A2 galactic, ai_hooks.cpp)
    uint32_t route_between(PlanetIndex a, PlanetIndex b) const;  // kNoRoute if none
    // cycle
    void fiscal_cycle();
    // events
    void emit(GalacticEvent e) {
        if (!emit_events_) return;
        e.frame = frame_;
        events_.push_back(e);
    }
    void emit_production(GalacticEventKind kind, PlanetIndex planet, uint32_t queue, const BuildEntry& e, int32_t extra);
    // ProductionCanceled for `e`. `voiced`: removed by a queue cancel (retail 0x403770 / 0x4035d0 / 0x403900, kCancelVoiced in
    // galactic_events.hpp), which plays the build-cancelled line; false for a silent queue wipe. Every site says which.
    void emit_cancel(PlanetIndex planet, uint32_t queue, const BuildEntry& e, bool refunded, bool voiced);
    PlanetIndex location_of(ObjectHandle object) const;  // planet of a unit / structure / starbase / fleet
    // P4 sim (src/special_systems.cpp)
    const SpecialRules& special() const { return rules_->special; }
    const TypeSpecial& special_type(ObjectHandle h) const;
    // QueryScan's memo (null outside a scope): not saved, not hashed.
    mutable QueryMemo* query_memo_ = nullptr;
    // collect_auto_spy: per type of rules_, 1 when it has an auto-spy mask (start() builds it from the rules; empty: no
    // type is skipped). Derived from the rules: not saved, not hashed.
    std::vector<uint8_t> auto_spy_types_;
    float build_time_compute(int32_t player, PlanetIndex planet, uint32_t type) const;  // build_time_for, not memoised
    // The galaxy-wide production abilities (special().production indices, each once) of `player`'s holders: the planets it
    // owns, its live objects at every planet and in every fleet. production_bonus's player-wide part; memoised in a scope.
    void collect_player_production(int32_t player, std::vector<uint32_t>& out) const;
    // The planet-local production abilities (special().production indices, not Galaxy_Wide, each once) of `planet`:
    // its type's, and those of its owner's live structures, starbase, surface units and stationary orbit fleets there;
    // none on a destroyed or unowned planet. production_bonus's local part; memoised in a scope.
    void collect_local_production(PlanetIndex planet, std::vector<uint32_t>& out) const;
    bool is_hero_type(uint32_t type) const;
    bool faction_pairing(int32_t player, int32_t owner) const;  // 0x48d900
    bool special_accepts(const SpecialAbilityDef& a, ObjectHandle unit, int32_t owner, PlanetIndex planet) const;
    bool special_apply(uint32_t ability, ObjectHandle unit, int32_t owner, PlanetIndex planet);
    bool apply_black_market(const SpecialAbilityDef& a, ObjectHandle hero, int32_t player, PlanetIndex planet);
    bool apply_slicer(const SpecialAbilityDef& a, ObjectHandle slicer, int32_t player, PlanetIndex planet);
    bool slice_accepts(int32_t player, PlanetIndex planet) const;
    // `story` (out): false when the apply skips the story LAND_ON / DEPLOY call (the vigilance catch, 0x5b1920).
    bool apply_sabotage(const SpecialAbilityDef& a, ObjectHandle saboteur, int32_t player, PlanetIndex planet, bool* story = nullptr);
    bool apply_hack(ObjectHandle hacker, int32_t player, PlanetIndex planet);
    bool apply_corruption(ObjectHandle defiler, int32_t player, PlanetIndex planet);
    // galab (src/galab_abilities.cpp)
    bool apply_remove_corruption(const SpecialAbilityDef& a, ObjectHandle hero, int32_t player, PlanetIndex planet);
    bool apply_planet_destruction(ObjectHandle shooter, int32_t player, PlanetIndex planet);
    bool apply_siphon(const SpecialAbilityDef& a, ObjectHandle hero, int32_t player, PlanetIndex planet);
    bool siphon_blocked_by_presence(PlanetIndex planet) const;
    bool apply_neutralize(const SpecialAbilityDef& a, ObjectHandle neutralizer, int32_t player, PlanetIndex planet);
    bool neutralize_target_visible(ObjectHandle target, int32_t player, PlanetIndex planet, bool space) const;
    bool neutralize_do(int32_t player, PlanetIndex planet, ObjectHandle neutralizer, const NeutralizeCandidate& c);
    void count_neutralized(int32_t player, uint32_t type);
    bool has_planet_bonus(PlanetIndex planet) const;
    void service_planet_bonuses(PlanetIndex planet);
    void move_planet_bonuses(PlanetIndex planet);
    void refresh_tech_cost(int32_t player);
    bool galab_state_default() const;
    void hash_galab(StateHasher& h) const;
    std::vector<uint8_t> sabotage_options_of(const SpecialAbilityDef& a, PlanetIndex planet, int32_t player) const;
    int32_t sabotage_cost_with(const SpecialAbilityDef* a, int32_t player, PlanetIndex planet, ObjectHandle structure) const;
    std::vector<BlackMarketOffer> offers_with(const SpecialAbilityDef* a, int32_t player, PlanetIndex planet) const;
    bool bm_purchase(int32_t player, PlanetIndex planet, ObjectHandle hero, uint32_t item, float price, float seconds);
    void hack_effect(int32_t player, PlanetIndex planet, ObjectHandle hacker, ObjectHandle weapon);
    void destroy_structure_sabotage(PlanetIndex planet, ObjectHandle structure, int32_t player, bool story);
    void consume_prerequisites(int32_t player, PlanetIndex planet, const CorruptionChoiceDef& c);
    int32_t count_required_units(int32_t player, const std::vector<uint32_t>& types) const;
    void despawn(ObjectHandle h);
    void service_respawns();
    void service_income_abilities(PlanetIndex planet);
    RejectReason special_command(int32_t player, const commands::EventData& ev);
    bool planet_destroy_impl(PlanetIndex planet, int32_t destroyer, int32_t event_value, bool hack_orbit);  // L1 TSW split
    void emit_special(GalacticEventKind kind, int32_t player, PlanetIndex planet, ObjectHandle object, uint32_t type,
                      int32_t value, int32_t other);
    void hash_special(StateHasher& h) const;
    Relation default_relation(int32_t a, int32_t b) const;
    void hash_diplomacy(StateHasher& h) const;
    // OI galactic (src/strategic.cpp)
    bool place_company(int32_t player, PlanetIndex planet, uint32_t type);
    bool hostile_visible_in_orbit(PlanetIndex planet, int32_t player) const;
    void count_build(int32_t player, uint32_t type);
    int32_t queued_count(int32_t player, uint32_t type) const;
    bool oi_state_default() const;
    void hash_oi(StateHasher& h) const;
    void oi_on_spawn(ObjectHandle h);

    const GalacticRules* rules_;
    objects::ObjectStore* store_;
    SimRng* rng_;
    ParallelFor pf_ = serial_for;

    GalaxyMap map_;
    PlanetGraph graph_;
    std::vector<PlayerState> players_;
    std::vector<uint8_t> relations_;  // P x P Relation, [a * P + b]; empty = defaults (default_relation)
    std::vector<PlanetState> planets_;
    std::vector<FleetState> fleets_;
    std::vector<uint32_t> fleet_by_slot_;   // store slot -> fleet index (kNoFleet)
    std::vector<uint32_t> live_fleets_;     // the alive fleets' indices, ascending (fleet_containing walks these)
    bool starting_join_ = false;  // #1022: GalacticSetup::starting_ships_join while start() creates the starting forces (not saved)
    bool slot_choices_ = false;  // a command chose a slot or a destination slot: hashed in the "FSL1" tail from then on
    std::vector<PlanetIndex> planet_by_slot_;  // store slot -> planet row
    int32_t neutral_player_ = kNoPlayer;
    int32_t frame_ = 0;
    uint32_t next_build_serial_ = 0;  // BuildEntry::serial source (trace only, not saved)
    int32_t pause_ = 0;
    bool linked_battle_pending_ = false;  // REMAINING_GAPS 6.4; hashed in the OI tail
    // Fiscal-cycle fields. The mode's frame-0 cycle runs before the galaxy is built, so it pays nobody and draws no
    // black-market value; the first payment is on frame 1350 (Q2 traces: retail F fields 0 / 1350 / 1 at mode frame 0,
    // first credit change at mode frame 1351) [H]. start() leaves them as that empty cycle does.
    int32_t last_cycle_frame_ = 0;   // +0x368
    int32_t next_cycle_frame_ = 0;   // +0x36c: one fiscal period after start()
    int32_t cycle_counter_ = 0;      // +0x370: 1 after start()
    PathScratch scratch_;
    std::vector<Derived> derived_;   // per planet row (parallel derivation output)
    bool emit_events_ = false;
    // mcx4 Q4: true only inside destroy_object_auto_resolve (not state, not hashed or saved): tags ObjectDestroyed.
    bool destroy_auto_resolve_ = false;
    ObjectHandle last_spawn_;  // newest object made by spawn() (event payloads only, never hashed)
    std::vector<GalacticEvent> events_;  // S4 stream (not hashed)
    // A2 galactic: the last cycle's raw income per player (re-derived by the next cycle; saved, not hashed)
    std::vector<float> last_income_;
    void set_pathfinder(objects::ObjectId object, bool on);
    void keep_one_lead(uint32_t fleet, const std::vector<ObjectHandle>& moved);  // before `moved` join `fleet`
    // #515: `moved` left their fleet for no fleet (landed) or a fleet of their own (detach, a new moving fleet): their lead
    // flags clear. [port: the spec's "clears when that unit leaves the fleet"; retail keeps the flag on the unit (+0x1b0)
    // and the traced readers only look at fleet members, so a landed lead is never read; a detached one would lead only
    // its own fleet of one; tier 2: the invasion lead rule reads the same unit while the unit stays in its fleet.]
    void leave_leads(const std::vector<ObjectHandle>& moved);
    // galab §7: GameScoring's GalacticNeutralizedTable {player, type, count}, (player, type)-ascending (v8, "GLB1" tail)
    struct NeutralizedEntry {
        int32_t player = 0;
        uint32_t type = 0;
        int32_t count = 0;
    };
    std::vector<NeutralizedEntry> neutralized_;
    std::vector<NeutralizeCandidate> neutralize_offer_;  // UI only (not saved, not hashed)
    void prune_names();                                     // drops names of objects that are no longer alive
    // GRC reveal / corruption transitions (src/reveal.cpp)
    void reveal_prestep();      // 0x4b2600
    void sync_starbases();      // a starbase object removed outside the sim -> level 0 (starbase_type())
    bool reveal_one(PlanetIndex planet);  // pre-step step 4: true when the byte was clear
    bool begin_gain_raw(PlanetIndex planet, float seconds, int8_t type, int32_t player);  // 0x4b72e0
    bool begin_removal_raw(PlanetIndex planet, float seconds);                            // 0x4b7260
    void complete_corruption(PlanetIndex planet);                                         // 0x3fc5b0 (frame >= end)
    void rebuild_corruption_pairs(PlanetIndex planet);                                    // 0x3ff230
    bool reveal_state_default() const;
    void hash_reveal(StateHasher& h) const;
    int32_t groundbase_owner(PlanetIndex planet) const;  // D +0x124 [port: first live ground structure owner]
    // GRC 2 (src/visibility.cpp)
    uint32_t visibility_baseline(PlanetIndex planet, int32_t player) const;
    uint32_t visibility_auto_spy(PlanetIndex planet, int32_t player) const;
    void collect_auto_spy(int32_t player, std::vector<AutoSpyHolder>& out) const;  // visibility_auto_spy's holder scan
    uint32_t visibility_expiry_frame(float seconds) const;
    bool apply_system_spy(const SpecialAbilityDef& a, ObjectHandle unit, int32_t owner, PlanetIndex planet);
    void expire_visibility(PlanetIndex planet);  // planet service 0x3fe1b0 -> 0x285e40
    bool visibility_state_default() const;
    void hash_visibility(StateHasher& h) const;

    // ---- #829 domain parts (galactic_parts.hpp; the ledger lists each part, the part comments give its fields' kinds) ----
    // The host's listeners and callbacks. Not saved, not hashed: the hosts register them again.
    struct Hooks {
        ConflictHooks* conflicts = nullptr;  // S10 (not owned)
        // A2 galactic listeners (registration order) and their ids
        std::vector<std::pair<uint32_t, IncomeHook>> income;
        std::vector<std::pair<uint32_t, CreditNotifyHook>> credit;
        uint32_t next_id = 1;
        std::function<void(PlanetIndex)> production;
        SpawnHook spawn;  // a2k t12
        InstallmentHook installment;
        ScoringHooks scoring;              // storyb t14
        ContestedCheckHook contested_check;  // #65 t05
        SpaceConflictHook space_conflict;   // signals 0x11 and 0x12
        RetreatHook retreat;                 // signal 0x1b
    };
    Hooks hooks_;
    GalacticObjectRecords records_;
    GalacticVictory victory_;
    GalacticReveal reveal_;
    GalacticStoryRules story_;
};

template <class F>
bool GalacticSim::visit_objects_at(PlanetIndex planet, F&& f, PlanetWalk walk) const {
    if (!valid_planet(planet)) return false;
    const PlanetState& p = planets_[planet];
    using Result = std::invoke_result_t<F&, ObjectHandle, bool>;
    static_assert(std::is_void_v<Result> || std::is_same_v<Result, bool>, "visit_objects_at: f returns void or bool");
    const auto visit = [&](ObjectHandle h, bool in_orbit) {
        if (!store_->alive(h)) return false;
        if constexpr (std::is_same_v<Result, bool>) {
            return f(h, in_orbit);
        } else {
            f(h, in_orbit);
            return false;
        }
    };
    const auto surface = [&] {
        for (ObjectHandle u : p.surface)
            if (visit(u, false)) return true;
        return false;
    };
    const auto orbit = [&] {
        for (uint32_t i : p.orbit) {
            const FleetState& fleet = fleets_[i];
            if (!fleet.alive || (walk.stationary_fleets && fleet.moving)) continue;
            for (ObjectHandle m : fleet.contents)
                if (visit(m, true)) return true;
        }
        return false;
    };
    return walk.orbit_first ? orbit() || surface() : surface() || orbit();
}

}  // namespace alamo::galactic
