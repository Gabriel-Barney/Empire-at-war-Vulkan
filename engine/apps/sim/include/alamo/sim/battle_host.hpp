#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "alamo/core/sim_rng.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

struct BattleHostState {
    struct RemovalRecord {
        int32_t owner = -1;
        uint32_t object_type = 0, original_type = 0;
        bool survived = false;
    };
    struct MapMarker {
        objects::ObjectId id = objects::kNoObjectId;
        objects::TypeIndex type = objects::kNone;
        uint8_t kind = 0;  // MarkerKind (tactical_battle_host_internal.hpp)
        int32_t owner = -1;
        Vec3 pos{}, facing{1.0f, 0.0f, 0.0f};
        std::vector<objects::TypeIndex> specific;  // Marker_For_Specific_Object_Type
        bool used = false;
        int32_t map_id = -1;  // the placement's .ted object id (0x4B0 mini 00), the remembered marker id
    };
    struct UcRamp {
        objects::ObjectId id = objects::kNoObjectId;
        float rate = 0.0f;  // health per frame
    };

    std::vector<MapMarker> markers;  // MARKER objects with an owner, map (GOM list) order
    uint32_t players = 0;            // the host's player count (valid map owner ids)
    std::vector<RemovalRecord> removals;
    std::vector<objects::ObjectId> landing;
    std::vector<objects::ObjectId> shields;  // stamped shield objects, ascending id
    SimRng* rng = nullptr;                    // the host's synced RNG (setup / commands): pad objects' add_unit draws
    std::vector<objects::ObjectId> attrition_ids;
    uint32_t attrition_kills = 0;
    objects::ObjectId lead = objects::kNoObjectId;
    uint32_t lead_participant = 0xFFFFFFFFu;
    bool raid = false, sw_killed = false, used = false;
    bool have_ds = false;  // DEATH_STAR_POSITION marker found (space maps)
    objects::TypeIndex secondary_type = objects::kNone;  // #1239 map_secondary_type()
    std::vector<uint8_t> team_swap;
    Vec3 ds_pos{};
    std::vector<UcRamp> ramps;  // ascending id

    void bind(SimRng& synced, uint32_t count) {
        rng = &synced;
        players = count;
    }
    SimRng* synced_rng() const { return rng; }
    uint32_t player_count() const { return players; }
    void mark_used() { used = true; }

    bool has_lead_marker() const { return have_ds; }
    Vec3 lead_position() const { return ds_pos; }
    objects::ObjectId lead_object() const { return lead; }
    void register_lead(objects::ObjectId id, uint32_t participant) {
        lead = id;
        lead_participant = participant;
        used = true;
    }

    void record_removal(RemovalRecord record) { removals.push_back(record); }
    std::span<const RemovalRecord> removal_records() const { return removals; }

    void add_ramp(objects::ObjectId id, float rate) {
        const auto it = std::lower_bound(ramps.begin(), ramps.end(), id, [](const UcRamp& r, objects::ObjectId v) { return r.id < v; });
        ramps.insert(it, UcRamp{id, rate});
    }

    bool has_attrition(objects::ObjectId id) const {
        return std::find(attrition_ids.begin(), attrition_ids.end(), id) != attrition_ids.end();
    }
    void add_attrition(objects::ObjectId id) {
        if (has_attrition(id)) return;
        attrition_ids.push_back(id);
        used = true;
    }
};

}  // namespace alamo::sim
