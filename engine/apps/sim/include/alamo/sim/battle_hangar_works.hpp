// #882 (architecture roadmap #794, phase A4): the battle's hangar glue that writes battle state, behind a write interface
// of its own. The read-only rules are BattleHangarGlue (battle_hangar_glue.hpp, #822); this is the part that acts.
//
//   BattleHangarState      the glue's saved state (TacticalBattle::hg_): written by TacticalBattle::state_io field by
//                          field in the order below, hashed by TacticalBattle::hg_hash (orphans and upgrades are not hashed).
//   BattleHangarSystems    the hangar module systems the glue drives (owned by the battle, saved as its parts).
//   BattleHangarWriteHost  a BattleHangarHost that also takes the glue's writes: spawn and adopt a unit, kill one
//                          silently, present an event, the credit hooks, the production-done record, the upgrade records.
//   BattleHangarWorks      the glue over one (host, state, systems): tactical production (commands, completion, refunds),
//                          station contents and their orphans, the station upgrade, the battle tech level, the hangar
//                          step of a unit's adoption and removal, the hangar launches and spawns, the engine-loop and
//                          HOLSTER_WEAPON services and Saber_Throw's thrower machine.
//
// TacticalBattle is the live host (tactical_battle_hangar.cpp); tests use a fake one (engine/apps/sim/tests/
// test_hangar_glue.cpp). The order of every write, RNG draw and host call is the one of the TacticalBattle members it
// replaces (hg_production, hg_production_command, hg_station_upgrade, hg_raise_tech, hg_refund, hg_forget,
// hg_unit_removed, hg_remove_silently; part 2: hg_tick, hg_spawn, hg_land_launch, hg_squadron_members, hg_adopt,
// hg_engine_service, hg_holster_*, saber_throw_service). The battle keeps its setup (the battle tables, the hangar
// descriptors and the HangarSystem's host callbacks, which reach into its own systems).
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/commands/events.hpp"  // RejectReason
#include "alamo/core/galaxy.hpp"      // Vec3
#include "alamo/core/sim_rng.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/battle_hangar_glue.hpp"
#include "alamo/sim/presentation_events.hpp"
#include "alamo/tactical/hangar/engine_loops.hpp"  // HolsterDesc

namespace alamo::tactical::hangar {
class ContentsSystem;
class TacticalProduction;
class HangarSystem;
class EngineLoops;
struct LaunchRequest;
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
    // cu8k t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.7 items 1-4): Saber_Throw's thrower machines (apply order; not
    // hashed). The apply records the target point T (event point); kSaberThrowDelay frames later the throw spawns the
    // Saber_Name projectile; from the throw + 6 (SWORD_CONTROL) the thrower ends the ability as soon as the saber is gone,
    // or catches it within Catch_Dist (3D) and ends 11 frames later (SWORD_CATCH). Saved in the battle state (version 10).
    struct SaberThrow {
        objects::ObjectId thrower = objects::kNoObjectId, target = objects::kNoObjectId;
        Vec3 aim;                       // T: the target point at the apply
        uint32_t throw_frame = 0;       // the throw (spawn) frame
        uint32_t serial = 0;            // the saber projectile, 0 = not thrown yet
        int32_t projectile = -1;        // its ProjectileDesc
        float catch_dist = 0.0f;
        uint32_t end_frame = 0;         // 0 = still flying / waiting; set at the catch (catch + 11)
    };
    std::vector<SaberThrow> sabers;
};

// cu8g t01 HOLSTER_WEAPON (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.3): per-type data, filled on first use (not saved).
struct BattleHolsterType {
    uint8_t known = 0, has_bone_name = 0;
    tactical::hangar::HolsterDesc desc;
    std::string bone;
};

struct BattleHangarSystems {
    tactical::hangar::ContentsSystem* contents = nullptr;      // null before setup
    tactical::hangar::TacticalProduction* production = nullptr;  // null: production not enabled
    tactical::hangar::HangarSystem* hangars = nullptr;
    tactical::hangar::EngineLoops* loops = nullptr;
    const std::vector<int32_t>* hangar_desc = nullptr;    // TypeIndex -> HangarDesc index (-1 none); made by setup
    std::vector<BattleHolsterType>* holster_types = nullptr;  // the HOLSTER_WEAPON per-type cache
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
    // a DUMMY_UPGRADE object's abilities (its Skirmish_Automatic ability is scheduled)
    virtual void add_upgrade_abilities(objects::ObjectId id, objects::TypeIndex type, int32_t owner, SimRng& rng) = 0;
    virtual void forget_ability_object(objects::ObjectId id) = 0;  // a non-unit object's ability record, if any
    virtual void kill_silently(objects::ObjectHandle h) = 0;     // RemoveSilently (no death clone, explosion, survivors)
    // the hangar part of a station upgrade (hardpoint copy, spawn flag, the old station dropped from the hangars)
    virtual void complete_station_upgrade(objects::ObjectId old_station, objects::ObjectId new_station) = 0;

    // --- launches and spawns ---
    // the Hangar counter-based stream is on: each carrier's draws come from stream_rng(seed, frame, Hangar, carrier)
    virtual bool hangar_stream(uint32_t& session_seed) const = 0;
    virtual bool company_members(int32_t type, std::vector<int32_t>& members) const = 0;  // §5.2 Company_Units / Squadron_Units
    // a squadron: `members` at origin / facing (ids ascending), then its team container, adopted by the battle;
    // `launched`: the hangar-spawned flag (+0x3a2 |= 2). `ordered` gets the movable members. Returns the object the hangar
    // binds (the team container, else the first member; kNoObjectId: nothing created).
    virtual objects::ObjectId spawn_squadron(int32_t type, std::span<const int32_t> members, int32_t owner, Vec3 origin, Vec3 facing,
                                             bool launched, SimRng& rng, std::vector<objects::ObjectId>& ordered) = 0;
    virtual void mark_hangar_spawned(objects::ObjectId id) = 0;  // a unit's hangar-spawned flag (+0x3a2 |= 2)
    virtual bool unit_movable(objects::ObjectId id) const = 0;   // the battle unit of `id` is movable
    struct UnitRow {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h;
        bool live = false;  // alive and not retreated
    };
    virtual void unit_rows(std::vector<UnitRow>& out) const = 0;  // every battle unit record, record order
    virtual void order_move(std::span<const objects::ObjectId> ids, Vec3 to, SimRng& rng) = 0;  // a formation move
    // a guard of `carrier` (kind 3, flag 0x02): the move to `to` with the carrier as its object goal, then the
    // squadron's formation record
    virtual void order_guard(std::span<const objects::ObjectId> ids, Vec3 to, objects::ObjectId carrier, SimRng& rng) = 0;
    virtual bool move_done(objects::ObjectId id) const = 0;  // signal 10: the object's move finished
    virtual bool spawn_off() const = 0;  // bkg3 b0028: a new carrier starts with spawning off

    // --- engine loops, holsters, Saber_Throw ---
    struct EngineInput {
        objects::ObjectId id = objects::kNoObjectId;
        uint8_t kind = 0;   // 0 none, 1 SimpleSpace locomotor service, 2 land Walk service
        bool flag = false;  // kind 1: in hyperspace (departing); kind 2: moving
        float speed = 0.0f;
    };
    virtual void engine_inputs(std::vector<EngineInput>& out) const = 0;  // one per battle unit, record order
    // > 0: `bone` (any case) is a bone of h's model
    virtual int model_bone(const objects::ObjectStore& st, objects::ObjectHandle h, std::string_view bone) const = 0;
    // a current attack target, a running Berserker, the current clip ATTACK / SPINMOVE or a hero clash
    virtual bool holster_engaged(objects::ObjectId id) const = 0;
    virtual bool in_combat(objects::ObjectId id) const = 0;  // the combat system has the unit
    virtual void play_clip(objects::ObjectId id, int32_t anim, bool loop, float speed, float blend) = 0;
    // Spawn_Projectile of a thrown saber from the thrower's target point; its serial, 0 on a spawn failure
    virtual uint32_t launch_saber(const BattleHangarState::SaberThrow& s) = 0;
    virtual bool saber_position(uint32_t serial, Vec3& out) const = 0;  // false once the saber is gone
    virtual Vec3 combat_position(objects::ObjectId id) const = 0;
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

    // tick (after the combat tick and its events): HangarSystem::update, then the launch requests in order, then the land
    // units that left their structure
    void launches(objects::ObjectStore& st, SimRng& rng);
    // A launched / produced unit: a squadron (company members at `origin` with `facing`, then its team container) or a
    // single ship on the first free ring spot around `ring_center`. Returns the object the hangar binds; `ordered` gets
    // the movable units for the initial order. #327 t05: `space_launch` = a space hangar's launch (0x594dc0 [H]): a
    // squadron only by Squadron_Units, and a single ship needs a free ring spot (0x595650: no spot, nothing created).
    objects::ObjectId spawn(objects::ObjectStore& st, int32_t type, int32_t owner, Vec3 origin, Vec3 facing, Vec3 ring_center, bool launched,
                            SimRng& rng, std::vector<objects::ObjectId>& ordered, bool space_launch = false);
    static bool squadron_members(const objects::GameObjectTypes& types, int32_t type, std::vector<int32_t>& members);  // Squadron_Units
    // after the battle's add_unit: the holster attach (st: null before the battle mode is set), the engine mode enter
    // (`engine_loop`: a SimpleSpace / Walk engine-loop unit), a SPAWN_SQUADRON carrier added (attach order)
    void adopt(const objects::ObjectStore* st, objects::ObjectHandle h, objects::ObjectId id, uint32_t type, bool engine_loop, SimRng& rng);
    void engine_service();                                 // tick: after the movement commit
    void holster_service(const objects::ObjectStore& st);  // tick: after the hangar services
    void saber_throw_service(const objects::ObjectStore& st);  // tick: after the combat tick, before holster_service

private:
    const BattleHolsterType* holster_type(objects::TypeIndex t);
    void holster_attach(const objects::ObjectStore& st, objects::ObjectHandle h, objects::ObjectId id);
    void land_launch(objects::ObjectStore& st, const tactical::hangar::LaunchRequest& r, SimRng& rng);  // r3g t03

    BattleHangarWriteHost* host_;
    BattleHangarState* s_;
    BattleHangarSystems sys_;
};

}  // namespace alamo::sim
