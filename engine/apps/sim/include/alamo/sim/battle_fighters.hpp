#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "alamo/sim/battle_formations.hpp"
#include "alamo/sim/formation_records.hpp"

namespace alamo::sim {

struct BattleFighters {
    using Ranges = std::array<float, 4>;
    std::vector<FighterFormationRecord> records;
    std::vector<Ranges> cache;
    std::vector<uint8_t> known;

    const FighterFormationRecord* find(objects::ObjectId id) const { return find_formation(records, id, &FighterFormationRecord::key); }
    FighterFormationRecord* find(objects::ObjectId id) { return find_formation(records, id, &FighterFormationRecord::key); }
    void replace(FighterFormationRecord record) { replace_formation(records, std::move(record), &FighterFormationRecord::key); }
    void erase(objects::ObjectId id) {
        std::erase_if(records, [id](const FighterFormationRecord& r) { return r.key == id; });
    }

    // Shared by fighter and land chase. Only the serial pass fills the per-type cache.
    const Ranges* ranges(uint32_t type) const {
        return type < known.size() && known[type] ? &cache[type] : nullptr;
    }

    template <class Read>
    void fill_ranges(uint32_t type, std::size_t count, Read read) {
        if (known.size() != count) {
            known.assign(count, 0);
            cache.assign(count, {});
        }
        if (type >= count || known[type]) return;
        cache[type] = read();
        known[type] = 1;
    }
};

}  // namespace alamo::sim
