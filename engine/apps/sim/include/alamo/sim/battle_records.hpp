// #823 (architecture roadmap #794, phase A4): the battle's outbound records - the one channel through which a
// TacticalBattle hands its host what happened in a tick. The game host (GameSession, App, GameAudioHost, the radar),
// the renderer's effects and the sim's own hosts (CampaignBattles, BattleAi) read them through
// TacticalBattle::records(), and nothing else.
//
//   Per-tick records   what the last tick() did (and, for the lists marked so, the commands before it). Each list is
//                      cleared or trimmed at the next tick's start (the "clear" service: begin_tick), except where a
//                      reader says otherwise; read them between ticks.
//   Presentation       the PresentationEvents since the host's last drain (drain_presentation; presentation_events.hpp).
//
// Derived state: nothing here is saved, hashed or read back by the battle's rules (tactical_battle_ledger.hpp: one
// DERIVED entry). Only TacticalBattle writes the records (friend); readers get const spans.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "alamo/core/galaxy.hpp"  // Vec3
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/presentation_events.hpp"
#include "alamo/tactical/abilities/special_weapons.hpp"
#include "alamo/tactical/hangar/engine_loops.hpp"

namespace alamo::sim {

class TacticalBattle;

class BattleRecords {
public:
    // --- record types (TacticalBattle names each one too: TacticalBattle::StrikeEvent, ...) ---
    // STORY_GENERIC names the battle raised this tick (start_hyperspace, start_bombard, activate_deployed_ability),
    // each with the acting player (-1 = every plot set).
    struct StoryGeneric {
        const char* name;
        int32_t player;
    };
    // a1i t04 (A1_READINGS §35.3): signal 0x19 (ReinforcementsUnloadedDataClass) of the land landing objects that finished
    // their unload during the last tick() or the commands before it (cleared when tick() starts): the landing object, the
    // reserve's galactic id, the owner, the carried company type and the unloaded units in spawn order. No listener yet.
    struct LandingUnload {
        objects::ObjectId landing = objects::kNoObjectId;
        objects::ObjectId galactic_id = objects::kNoObjectId;
        int32_t owner = -1;
        uint32_t carried_type = 0;
        std::vector<objects::ObjectId> units;
    };
    // q6 t19 (SKIRMISH_SETUP §3 / §3.1): a land or skirmish unit build goes to reserves: 0x27fad0 appends
    // the type to the player's reinforcement pool (TacticalBattle::add_built_reserve) and signal 0x22 tells the build task
    // it completed. The records of the tick just run, in completion order.
    struct ProductionDone {
        int32_t player = -1;
        uint32_t type = 0;
        objects::ObjectId key = objects::kNoObjectId;  // the pool entry, kNoObjectId when the pool refused the type
    };
    // S4 garrison story feeds (this tick, cleared at the start of tick()): a unit entering (or leaving) a holder, and a
    // structure capture.
    struct StoryGarrisonEvent {
        objects::ObjectId unit = objects::kNoObjectId, holder = objects::kNoObjectId;
    };
    struct StoryCaptureEvent {
        objects::ObjectId object = objects::kNoObjectId;
        int32_t old_owner = -1, new_owner = -1;
    };
    // mcx4 t13 (presentation feed; MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Object_Building_Started family"): build
    // pad starts (0x42dbd0; `object` = the under-construction object, `type` its type), completions (0x42e890; `object` =
    // the finished object, `uc` = the gone under-construction object, `type` the UC type) and sales (0x5248b0; `object` =
    // the sold object, gone by now, `type` its type), in this tick or in the command phase before it, in event order.
    // `owner` = the builder / the finished object's owner / the seller; `sfx` = the start came from a build command (the
    // Lua pad.Build start passes sfx 0).
    struct PadEvent {
        enum class Kind : uint8_t { Started, Completed, Sold };
        Kind kind = Kind::Started;
        bool sfx = false;
        objects::ObjectId object = objects::kNoObjectId, uc = objects::kNoObjectId;
        objects::TypeIndex type = objects::kNone;
        int32_t owner = -1;
        Vec3 position{};
    };
    // mcx4 t13 (presentation feed; MCX4_T13_RE_ANSWERS "Faction.SFXEvent_GUI_Toggle_Non_Hero_Ability_On family",
    // SetUnitAbilityModeEvent 0x430270): a SetUnitAbilityMode with its sound flag that toggled at least one unit, in this
    // tick or in the command phase before it, in event order.
    struct AbilityToggleEvent {
        int32_t player = -1;
        uint8_t ability = 0;
        bool on = false;
    };
    // mcx4 t13 (presentation feed; MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Bombard_Available family"): land strikes started
    // in this tick or in the command phase before it. A bombing run names its first bomber (0x492d60). A bombardment's
    // SFXEvent_Bombard_Incoming is the app's, from the bombard click (#717, bombardment_ship_type).
    struct StrikeEvent {
        int32_t player = -1;
        bool bombard = false;
        objects::ObjectId first_bomber = objects::kNoObjectId;
    };
    // #314 (presentation feed; docs/re/BOMBARD_FLASH.md, 0x52a110 [H]): the bombardment shots of this tick that make a
    // light: the faction's Bombardment_Lighting_Seconds_List entry for the shot's salvo index is > 0. The colour and
    // intensity are that salvo's entries (0 past the end of their lists).
    struct BombardFlashEvent {
        Vec3 at;
        Vec3 color;
        float intensity = 0.0f;
        float seconds = 0.0f;
    };
    // #664 (presentation feed; 0x392600's tactical branch [H]): the kill bounties paid this tick, one per paid player, for
    // the floating "+n" text at the victim (0x2de390). `at` = the victim's position, `type` its type (the host adds the
    // type's +0x4dc height, Ranged_Target_Z_Adjust [H]).
    struct BountyPaid {
        int32_t player = -1;
        int32_t amount = 0;
        Vec3 at{};
        int32_t type = -1;
    };
    // mcx4 t13 (presentation; MCX4_T13_RE_ANSWERS "Tractor_Beam_Attack_Ability.SFXEvent_Unit_Summoned",
    // "Radioactive_Contaminate_Ability.SFXEvent_Radioactive", "Buzz_Droids_Ability.Activate_SFX"): objects a Summon /
    // Radioactive_Contaminate / Buzz_Droids ability created since the last tick, request order. `ability` = the unit
    // ability type (kSummon / kRadioactiveContaminate / kBuzzDroids), `source` = the user.
    struct SummonSpawn {
        objects::ObjectId spawned = objects::kNoObjectId;
        objects::ObjectId source = objects::kNoObjectId;
        int32_t owner = -1;
        uint8_t ability = 0;
    };
    // mcx4 t13 (presentation feed, this tick): gravity control generators that came under base power (on) or lost it
    // (AbilityEventKind::GravityFieldPower, legacy docs/re/TRU1_GRAVITY_FIELD.md §1.2), in event order.
    struct GravityPowerEvent {
        objects::ObjectId generator = objects::kNoObjectId;
        bool on = false;
    };
    // aud1 t05 (legacy docs/re/AUDIO.md §9.6): a hyperspace sound moment. Arrive: a start-fleet arrival record's timer
    // reaching 35 (state 4) and, [port], a space reserve deployment (the stand-in reinforcement has no arrival state, so
    // its sound comes at the deploy). Depart: a Hyperspace_Away departure's jump (timer 90) and a completed space
    // retreat's units.
    struct HyperspaceSfx {
        enum class Kind : uint8_t { Arrive, Depart };
        Kind kind = Kind::Arrive;
        objects::ObjectId id = objects::kNoObjectId;
        uint32_t type = 0;  // TypeIndex
        int32_t owner = -1;
        Vec3 position;
    };
    // trl2 t04: a retreat cancel (presentation read for the *_Retreat_Cancel_SFXEvent lines).
    struct RetreatCancel {
        int32_t player = -1;
        bool by_player = false;
        std::vector<objects::ObjectId> units;  // the retreat list at the cancel (the side's live movers, ascending id)
    };

    // --- story and AI feeds (CampaignBattles, BattleAi) ---
    // Reserve units deployed during the last tick() (StorySession STORY_REINFORCE), deploy order.
    std::span<const objects::ObjectId> story_reinforced() const { return story_reinforced_; }
    std::span<const StoryGeneric> story_generics() const { return story_generics_; }
    // S7 t15 A1 - "unit ability finished" (object signal 0x29) raised during the last tick(), in order: ability ends
    // (AbilitySystem Ended: countdown expiry, special removals, the Remote_Bomb toss at its Toss_Anim end) and the jetpack's swap
    // back to the primary locomotor (MOVEMENT §3.1.1 step 6, seen as the end of the weapons suspension before the combat
    // tick, or at the end of the tick when the swap runs after that point: S7 t27). The tactical AI and the story bridge read it.
    std::span<const objects::ObjectId> ability_finished_events() const { return ability_finished_; }
    struct AbilityAvailability {
        objects::ObjectId id;
        uint8_t type;
        bool cancelled;
    };
    std::span<const AbilityAvailability> ability_availability() const { return ability_availability_; }
    std::span<const LandingUnload> landings_unloaded() const { return landings_unloaded_; }
    std::span<const ProductionDone> production_done() const { return production_done_; }
    std::span<const StoryGarrisonEvent> story_garrisoned() const { return story_garrisoned_; }
    std::span<const StoryCaptureEvent> story_captured() const { return story_captured_; }
    // the special weapon events of this tick (cleared when the L1 weapons service runs)
    std::span<const tactical::abilities::SpecialWeaponEvent> special_weapon_events() const { return l1_sw_events_; }
    // the TSW owner on the tick a TSW destroyed its planet, else -1 (TacticalBattle's TSW notes; the battle host then
    // destroys the galactic planet in the same tick: GalacticSim::tsw_destroy_planet).
    int32_t tsw_kill_owner() const { return l1_tsw_kill_owner_; }

    // --- presentation feeds (the game host's audio, HUD and effects) ---
    // mcx4 t13: units that left a garrison (Exited / Ejected) in this tick or in the command phase before it, in event order.
    std::span<const StoryGarrisonEvent> story_vacated() const { return story_vacated_; }
    std::span<const PadEvent> pad_events() const { return pad_events_; }
    // mcx4 t13 (MCX4_T13_RE_ANSWERS "Faction.Reinforcements_Selection_SFXEvent family", Player::Update 0x287e70): players
    // whose skirmish start-force re-delivery timer expired this tick, slot order.
    std::span<const int32_t> garrison_redelivered() const { return sk_redelivered_; }
    std::span<const AbilityToggleEvent> ability_toggles() const { return ability_toggles_; }
    std::span<const StrikeEvent> strike_starts() const { return strike_starts_; }
    std::span<const BombardFlashEvent> bombard_flashes() const { return bombard_flashes_; }
    std::span<const BountyPaid> bounties_paid() const { return bounties_paid_; }
    std::span<const SummonSpawn> summon_spawns() const { return summon_spawns_; }
    // mcx4 t13 (this tick, cleared at the start of tick()): the victim of every asteroid field damage hit, in service
    // order (SFXEvent_Damaged_By_Asteroid, 0x436920).
    std::span<const objects::ObjectId> asteroid_hits() const { return l1_asteroid_hits_; }
    std::span<const GravityPowerEvent> gravity_power_changes() const { return gravity_power_; }
    // legacy docs/re/HARDPOINT_DISABLED.md §9.1: units whose engines came back online this tick (EnginesOnline: an ENGINE
    // hardpoint repaired to max) - the host restarts their SFXEvent_Engine_Idle_Loop.
    const std::vector<objects::ObjectId>& engines_restarted() const { return engines_restarted_; }
    // The hyperspace sound moments of this battle, an append-only log (the audio host reads it from its own cursor, so
    // it works whatever runs between ticks; a save / load starts it empty).
    std::span<const HyperspaceSfx> hyperspace_sfx() const { return hyperspace_sfx_; }
    // Engine-loop requests of the last tick (EngineLoops: Set_Engine_Idle_Loop / Set_Engine_Moving_Loop in call order;
    // start = fade-in, stop = fade-out) for the audio host.
    std::span<const tactical::hangar::EngineLoopRequest> engine_loop_requests() const { return engine_loop_requests_; }
    // the cancels of the last tick and of the commands before it (dropped at the next tick's start once a tick reported
    // them).
    std::span<const RetreatCancel> retreat_cancels() const { return retreat_cancels_; }

    // --- presentation events (presentation_events.hpp) ---
    // the events since the last drain, appended to `out`. Empty unless the host turned emission on
    // (TacticalBattle::set_emit_presentation).
    void drain_presentation(PresentationEvents& out) {
        out.insert(out.end(), presentation_.begin(), presentation_.end());
        presentation_.clear();
    }

private:
    friend class TacticalBattle;

    // The "clear" service at the start of tick(): the last tick's records go; the lists the commands between ticks
    // add to (marked) drop only the entries the last tick reported, so a command-phase record stays for this tick's
    // readers.
    void begin_tick() {
        story_generics_.clear();
        story_reinforced_.clear();   // L1/S4 wave 2b story hook: this tick's reserve deployments
        ability_finished_.clear();   // S7 t15 A1: this tick's signal 0x29
        ability_availability_.clear();
        landings_unloaded_.clear();  // signal 0x19 records of the last tick
        trim(retreat_cancels_, retreat_cancels_mark_);
        production_done_.clear();    // signal 0x22 records of the last tick
        story_garrisoned_.clear();   // S4: this tick's garrison entries / structure captures
        story_captured_.clear();
        l1_asteroid_hits_.clear();   // mcx4 t13
        gravity_power_.clear();
        sk_redelivered_.clear();
        trim(story_vacated_, story_vacated_mark_);
        trim(pad_events_, pad_events_mark_);
        trim(ability_toggles_, ability_toggles_mark_);
        trim(strike_starts_, strike_starts_mark_);
        trim(bombard_flashes_, bombard_flashes_mark_);
        trim(bounties_paid_, bounties_paid_mark_);
        trim(summon_spawns_, summon_spawns_mark_);
    }
    // the end of tick(): the marked lists' entries so far are the ones this tick reported.
    void end_tick() {
        story_vacated_mark_ = story_vacated_.size();
        pad_events_mark_ = pad_events_.size();
        ability_toggles_mark_ = ability_toggles_.size();
        strike_starts_mark_ = strike_starts_.size();
        bombard_flashes_mark_ = bombard_flashes_.size();
        bounties_paid_mark_ = bounties_paid_.size();
        summon_spawns_mark_ = summon_spawns_.size();
        retreat_cancels_mark_ = retreat_cancels_.size();
    }
    template <class T>
    static void trim(std::vector<T>& list, size_t& mark) {
        list.erase(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(mark));
        mark = 0;
    }

    // story and AI feeds
    std::vector<objects::ObjectId> story_reinforced_;
    std::vector<StoryGeneric> story_generics_;
    std::vector<objects::ObjectId> ability_finished_;  // signal 0x29 this tick
    std::vector<AbilityAvailability> ability_availability_;  // signals 0x2b and 0x2c, in order
    std::vector<LandingUnload> landings_unloaded_;
    std::vector<ProductionDone> production_done_;
    std::vector<StoryGarrisonEvent> story_garrisoned_;
    std::vector<StoryCaptureEvent> story_captured_;
    std::vector<tactical::abilities::SpecialWeaponEvent> l1_sw_events_;
    int32_t l1_tsw_kill_owner_ = -1;
    // presentation feeds (a list with a mark keeps the entries the commands add between ticks; the mark = how many
    // entries the last tick reported)
    std::vector<StoryGarrisonEvent> story_vacated_;
    size_t story_vacated_mark_ = 0;
    std::vector<PadEvent> pad_events_;
    size_t pad_events_mark_ = 0;
    std::vector<int32_t> sk_redelivered_;
    std::vector<AbilityToggleEvent> ability_toggles_;
    size_t ability_toggles_mark_ = 0;
    std::vector<StrikeEvent> strike_starts_;
    size_t strike_starts_mark_ = 0;
    std::vector<BombardFlashEvent> bombard_flashes_;
    size_t bombard_flashes_mark_ = 0;
    std::vector<BountyPaid> bounties_paid_;
    size_t bounties_paid_mark_ = 0;
    std::vector<SummonSpawn> summon_spawns_;
    size_t summon_spawns_mark_ = 0;
    std::vector<objects::ObjectId> l1_asteroid_hits_;
    std::vector<GravityPowerEvent> gravity_power_;
    std::vector<objects::ObjectId> engines_restarted_;
    std::vector<HyperspaceSfx> hyperspace_sfx_;
    std::vector<tactical::hangar::EngineLoopRequest> engine_loop_requests_;
    std::vector<RetreatCancel> retreat_cancels_;
    size_t retreat_cancels_mark_ = 0;
    // presentation events since the host's last drain
    PresentationEvents presentation_;
};

}  // namespace alamo::sim
