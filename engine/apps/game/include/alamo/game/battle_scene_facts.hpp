// #2069 / #2071: the battle facts the battle cam (app_cinematic.cpp), the info card (app_encyclopedia.cpp) and the smoke
// probes (app_probe.cpp) read, copied from the battle once per captured tick and published with its snapshot
// (PublishedSnapshot::scene_facts_payload), so inline and dedicated play read the same values. Presentation only: never
// hashed, never read by the sim.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "alamo/core/galaxy.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/battle_presentation.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_stats.hpp"

namespace alamo::game {

struct BattleSceneFacts {
    struct Hardpoint {
        objects::ObjectId target = objects::kNoObjectId;
        objects::TypeIndex type = objects::kNone;  // its HardPoint type (kNone: unresolved)
        std::optional<Vec3> world;
        bool destroyed = false;
    };
    // A live object that moves, fights, or is a mobile, TEAM or TRANSPORT object; everything else (props) is left out.
    struct Unit {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectId target = objects::kNoObjectId;  // CombatSystem::current_target
        int32_t owner = -1;
        Vec3 position{};
        float speed = 0.0f;
        uint32_t first_hardpoint = 0, hardpoint_count = 0;
        bool moves = false;   // has a movement unit
        bool fights = false;  // has a combat unit
        bool locomotor = false, team = false, transport = false;
        bool flying = false;  // its type's locomotor in this mode is FLYING_LOCOMOTOR
    };
    // The land clash list as the battle cam walks it (land mode +0x3f8). [port] The melee clashes, then the action clashes,
    // in start order; `key` is the clash's kind and first participant, `who` the two heroes or the action's objects.
    struct Clash {
        uint64_t key = 0;
        std::vector<objects::ObjectId> who;
    };

    uint32_t frame = 0;  // the battle's
    std::vector<Unit> units;  // ascending id
    std::vector<Hardpoint> hardpoints;
    std::vector<Clash> clashes;
    bool bombing_run_in_progress = false;  // the local player's
    std::optional<sim::presentation::BombingRunCamera> bombing_run;
    std::vector<uint32_t> enemies;  // per player, a bit for each player it is at war with
    // Set by the host, from the battle's and the session's own state:
    sim::BattleStats stats;
    BattleOrderStats orders;
    std::vector<objects::ObjectId> selection;  // the local player's
    std::shared_ptr<const std::map<objects::ObjectId, std::string>> ship_names;  // sim::ShipNames::names; ticks share a copy

    const Unit* unit(objects::ObjectId id) const;  // null: not in `units`
    std::span<const Hardpoint> hardpoints_of(objects::ObjectId id) const;
    const Hardpoint* hardpoint(objects::ObjectId id, uint32_t index) const;  // null: no such hardpoint
    bool hostile(int32_t a, int32_t b) const;
    std::string_view ship_name(objects::ObjectId id) const;  // #2254: the object's own name, quoted ("" none)
    size_t retained_bytes() const;
};

// Copies the facts on the thread that ticks the battle, between ticks. One per battle capture: it keeps the battle's
// HardPoint types resolved by name and the types that fly.
class BattleSceneCapture {
public:
    BattleSceneFacts capture(const sim::BattleReadView& view, const objects::ObjectStore& store,
                             const objects::GameObjectTypes& types, int32_t local_player, uint32_t players);

private:
    const void* combat_data_ = nullptr;
    std::vector<objects::TypeIndex> hardpoint_types_;
    std::unordered_map<objects::TypeIndex, bool> flying_types_;  // by the mode's locomotor token
};

}  // namespace alamo::game
