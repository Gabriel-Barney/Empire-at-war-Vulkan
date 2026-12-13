#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "alamo/objects/object_store.hpp"
#include "alamo/sim/battle_stats.hpp"
#include "alamo/tactical/spatial_tree.hpp"
#include "alamo/terrain/ted.hpp"

namespace alamo::galactic { class GalacticSim; }

namespace alamo::sim {

struct BattleMapState {
    struct MapPose {
        objects::ObjectId id = objects::kNoObjectId;
        float tilt_x = 0.0f, tilt_y = 0.0f;  // radians (0 for a mover)
        int32_t alt = -1;                    // mini 0x2B, -1 none
        float spawn_health = 0.0f;           // the store health after the spawn
    };

    struct MapUnitAiStamps {
        objects::ObjectId id = objects::kNoObjectId;
        int32_t reprojection_check = 0;
        int32_t second = 0;
    };

    struct PreplacedPad {
        objects::ObjectId pad = objects::kNoObjectId;
        objects::TypeIndex type = objects::kNone;
    };

    terrain::MapData map;
    std::optional<tactical::Aabb> land_box;  // #156: land_terrain_box(map.terrain), set with map in setup()
    // map hint names by object id (ascending), set by bt_map_load. Saved with the marker names (state version 20,
    // map3): a loaded battle is rebuilt after the id counter is restored, so the rebuild's map load hands out other ids
    // than the original run; the saved tables replace the rebuild's.
    std::vector<std::pair<objects::ObjectId, std::string>> map_hints;
    std::vector<std::pair<objects::ObjectId, std::string>> map_marker_names;  // 0x46E names (non-empty), id order
    std::vector<MapPose> map_poses;
    MapLoadStats map_stats;
    galactic::GalacticSim* slot_memory = nullptr;  // map1 t06
    bool slot_memory_write = false;
    bool have_focus = false;  // start_camera_focus
    Vec3 focus{};
    int32_t focus_player = -1;
    std::vector<MapUnitAiStamps> map_unit_ai_stamps;       // #414 transient: drawn in bt_map_load, consumed by BattleAi::fill
    std::vector<PreplacedPad> map_preplaced;

    void set_structure_memory(galactic::GalacticSim* galaxy, bool write) {
        slot_memory = galaxy;
        slot_memory_write = write;
    }
};

}  // namespace alamo::sim
