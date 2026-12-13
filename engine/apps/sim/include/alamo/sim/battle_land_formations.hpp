#pragma once

#include <span>
#include <utility>
#include <vector>

#include "alamo/sim/battle_formations.hpp"
#include "alamo/sim/formation_records.hpp"

namespace alamo::sim {

struct BattleLandFormations {
    std::vector<LandFormationRecord> records;

    std::span<const LandFormationRecord> all() const { return records; }
    const LandFormationRecord* find(objects::ObjectId id) const { return find_formation(records, id, &LandFormationRecord::mover); }
    LandFormationRecord* find(objects::ObjectId id) { return find_formation(records, id, &LandFormationRecord::mover); }
    void replace(LandFormationRecord record) { replace_formation(records, std::move(record), &LandFormationRecord::mover); }
    void erase(objects::ObjectId id) {
        std::erase_if(records, [id](const LandFormationRecord& r) { return r.mover == id; });
    }
};

}  // namespace alamo::sim
