// #882 (architecture roadmap #794, phase A4): the battle's hangar glue that writes battle state, behind a write interface
// of its own. The read-only rules are BattleHangarGlue (battle_hangar_glue.hpp, #822); this is the part that acts.
//
//   BattleHangarState      the glue's saved state (TacticalBattle::hg_): written by TacticalBattle::state_io field by
//                          field in the order below, hashed by TacticalBattle::hg_hash (orphans and upgrades are not hashed).
//   BattleHangarSystems    the hangar module systems the glue drives (owned by the battle, saved as its parts).
//   BattleHangarWriteHost  a BattleHangarHost that also takes the glue's writes: spawn and adopt a unit, kill one
//                          silently, present an event, the credit hooks, the production-done record, the upgrade records.
//   BattleHangarWorks      the glue over one (host, state, systems): tactical production (commands, completion, refunds),
//                          station contents and their orphans, the station upgrade, the battle tech level and the hangar
//                          step of a unit's removal.
//
// TacticalBattle is the live host (tactical_battle_hangar.cpp); tests use a fake one (engine/apps/sim/tests/
// test_hangar_glue.cpp). The order of every write, RNG draw and host call is the one of the TacticalBattle members it
// replaces (hg_production, hg_production_command, hg_station_upgrade, hg_raise_tech, hg_refund, hg_forget,
// hg_unit_removed, hg_remove_silently).
#pragma once
#include <cstdint>
#include <vector>

#include "alamo/commands/events.hpp"  // RejectReason
#include "alamo/core/galaxy.hpp"      // Vec3
#include "alamo/core/sim_rng.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/battle_hangar_glue.hpp"
#include "alamo/sim/presentation_events.hpp"

namespace alamo::tactical::hangar {
class ContentsSystem;
class TacticalProduction;
class HangarSystem;
class EngineLoops;
}  // namespace alamo::tactical::hangar

namespace alamo::sim {

struct BattleHangarState {
    struct OrderCost {
        uint32_t order = 0;
        int32_t player = -1;
        float cost = 0.0f;  // the entry's price (charged at enqueue unless ai)
        bool ai = false;    // #222: an AI player's entry (0x289050 true): not charged, refunded the paid fraction
    };
    struct UpgradeObject {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
    };
    // A station upgrade done (battle order): the host copies selection / control groups old -> new and plays the
    // announcement (owner = the upgrade object's owner: own / ally / enemy SFXEvent_Starbase_*_Upgraded).
    struct StationUpgrade {
        objects::ObjectId old_station = objects::kNoObjectId, new_station = objects::kNoObjectId;
        int32_t owner = -1;
    };
    std::vector<OrderCost> order_cost;          // the price per open order (issue order)
    std::vector<UpgradeObject> upgrade_objs;    // DUMMY_UPGRADE objects created by production (creation order)
    std::vector<objects::ObjectId> orphans;     // contents of a removed container: removed next frame (not hashed)
    bool prod_used = false;                     // station contents / production hashed once used
    std::vector<int32_t> tech_bonus;            // per player: station-upgrade tech levels in this battle [port]
    std::vector<StationUpgrade> upgrades;       // not hashed (the battle AI and CampaignBattles read them)
    uint32_t launches = 0;
    bool used = false;                          // hashed once a carrier / upgrade existed
};

struct BattleHangarSystems {
    tactical::hangar::ContentsSystem* contents = nullptr;      // null before setup
    tactical::hangar::TacticalProduction* production = nullptr;  // null: production not enabled
    tactical::hangar::HangarSystem* hangars = nullptr;
    tactical::hangar::EngineLoops* loops = nullptr;
};

class BattleHangarWriteHost : public BattleHangarHost {
public:
    virtual uint32_t frame() const = 0;  // the battle frame
    virtual bool space() const = 0;      // a space battle

    // --- credits (the battle's credit hooks) ---
    virtual float credits(int32_t player) const = 0;             // 0 without a hook
    virtual void add_credits(int32_t player, float delta) = 0;   // Add_Credits (nothing without a hook)
    virtual void refund_credits(int32_t player, float amount) = 0;  // Add_Credits with the AI notify on (#222)
    // a build's time factors after Tactical_Build_Time_Multiplier, in this order; false: the factor does not apply
    virtual bool ai_build_time_multiplier(int32_t player, float& m) const = 0;  // skm1 t07: a non-human AI's
    virtual bool corruption_time_factor(int32_t player, float& f) const = 0;    // mcx4 t07: a campaign battle's

    // --- presentation and records ---
    virtual void present(PresentationEventKind kind, int32_t player, objects::ObjectId builder, int32_t type, uint32_t order) = 0;
    // signal 0x22 for a finished build (BattleRecords::ProductionDone); `to_pool`: the type joins the player's
    // reinforcement pool first (add_built_reserve), its key recorded
    virtual void production_done(int32_t player, uint32_t type, bool to_pool) = 0;
    virtual void track_upgrade(bool add, objects::ObjectHandle h, const objects::ObjectStore& st) = 0;  // #459

    // --- units ---
    struct UnitRef {
        objects::ObjectHandle h;
        uint32_t type = 0;  // the unit record's type
        bool live = false;  // alive and not retreated
    };
    virtual bool find_unit(objects::ObjectId id, UnitRef& out) const = 0;  // the battle unit record of `id`
    // a unit of `type` for `owner` at pos / facing, adopted by the battle (kNoObjectId: none)
    virtual objects::ObjectId spawn_unit(int32_t type, Vec3 pos, Vec3 facing, int32_t owner) = 0;
    // a finished space build: the battle's tactical spawn at the builder (a squadron or a ring-spot ship, no order)
    virtual void spawn_built(int32_t type, int32_t owner, Vec3 pos, Vec3 facing, SimRng& rng) = 0;
    // a DUMMY_UPGRADE object's abilities (its Skirmish_Automatic ability is scheduled)
    virtual void add_upgrade_abilities(objects::ObjectId id, objects::TypeIndex type, int32_t owner, SimRng& rng) = 0;
    virtual void forget_ability_object(objects::ObjectId id) = 0;  // a non-unit object's ability record, if any
    virtual void kill_silently(objects::ObjectHandle h) = 0;     // RemoveSilently (no death clone, explosion, survivors)
    // the hangar part of a station upgrade (hardpoint copy, spawn flag, the old station dropped from the hangars)
    virtual void complete_station_upgrade(objects::ObjectId old_station, objects::ObjectId new_station) = 0;
};

class BattleHangarWorks {
public:
    BattleHangarWorks(BattleHangarWriteHost& host, BattleHangarState& state, const BattleHangarSystems& systems)
        : host_(&host), s_(&state), sys_(systems) {}

    // A Production command {type_index, location = the builder, cancel, index} (TacticalBattle::hg_production_command).
    struct ProductionOrder {
        uint32_t location = 0;
        bool cancel = false;
        uint32_t index = 0;
        uint32_t type = 0;
    };
    // ai: the tactical AI's Produce_Force order (no credit test, no charge: b0147, the plan's escrow pays).
    commands::RejectReason production_command(const objects::ObjectStore& st, int32_t player, const ProductionOrder& o, bool ai);
    // tick (before the object services): last frame's orphans removed silently, then the production update and the
    // finished builds.
    void production(objects::ObjectStore& st, SimRng& rng);
    // the station upgrade of `source` (SpawnPurpose::StationUpgrade; `target`: the upgrade object)
    void station_upgrade(objects::ObjectStore& st, objects::ObjectId source, objects::ObjectId target);
    void raise_tech(int32_t player);  // Tactical_Build_Increments_Tech_Level (0x498170)
    // a cancelled order: credits back 0x499000's amount (done = its built fraction) and drops its charge record
    void refund(uint32_t order, float done);
    void forget(uint32_t order);  // a completed order: drops its charge record
    // the hangar step of a unit's removal (death / silent kill / retreat / container removal)
    void unit_removed(objects::ObjectId id);
    // RemoveSilently of an object: contents / abilities / upgrade bookkeeping of a non-unit
    void remove_silently(objects::ObjectId id, const objects::ObjectStore& st);

private:
    BattleHangarWriteHost* host_;
    BattleHangarState* s_;
    BattleHangarSystems sys_;
};

}  // namespace alamo::sim
