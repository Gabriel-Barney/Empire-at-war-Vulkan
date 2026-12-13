#pragma once

#include <cstdint>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

struct BattleSpawners {
    struct IndigenousSpawner {
        objects::ObjectId id = objects::kNoObjectId;
        int8_t state = -1;     // chance activation: -1 undecided, 0 off, 1 on
        uint32_t next = 0;     // next spawn frame (mode frame)
        std::vector<objects::ObjectId> spawned;  // its live spawned objects, spawn order
    };
    struct DebrisPiece {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectId particle = objects::kNoObjectId;  // the Debris_Attached_Particle object (kNoObjectId: none)
        uint32_t expiry = 0;   // mode frame of the expiry, 0 = never
        float roll = 0.0f, pitch = 0.0f, yaw = 0.0f;  // orientation angles (degrees), obj +0x84 / +0x88 / +0x8c
    };
    std::vector<IndigenousSpawner> sources;  // the global spawner list, attach order ([port] ascending id)
    std::vector<DebrisPiece> debris;          // ascending id
    // tru2 t01 (TRU1_C_RE §1.3 / §1.4, MCX4_T11_T12_RE_ANSWERS "Max_Distance_From_Spawner"): the INDIGENOUS_UNIT (0x20)
    // objects in ascending id and the home / leash a spawner wrote on the ones it made (pack +0x28..+0x34; the others keep
    // no home: (-1, -1, -1), leash 0, so they wander over the map rectangle).
    struct IndigenousHome {
        objects::ObjectId id = objects::kNoObjectId;
        Vec3 home{-1.0f, -1.0f, -1.0f};
        float leash = 0.0f;
    };
    std::vector<objects::ObjectId> indigenous;  // ascending id
    std::vector<IndigenousHome> homes;          // ascending id
    objects::ObjectId scanned = 0;            // highest object id already looked at for the two behaviours
    bool used = false;
    // Max_Speed per type for apply_speed_factors (kMaxSpeedUnread: not looked up yet, -1: no tag); a pure cache
    static constexpr float kMaxSpeedUnread = -2.0f;
    std::vector<float> type_max_speed;

    int64_t debris_expiry(objects::ObjectId id) const {
        for (const DebrisPiece& d : debris)
            if (d.id == id) return d.expiry;
        return -1;
    }
};

}  // namespace alamo::sim
