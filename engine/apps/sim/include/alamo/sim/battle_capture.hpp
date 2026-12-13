#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/garrison/capture.hpp"
#include "alamo/tactical/garrison/cash_point.hpp"

namespace alamo::sim {

struct BattleCapture {
    std::unique_ptr<tactical::garrison::CapturePointSystem> points;
    // mcx4 t05 (MCX4_RE_ANSWERS_TACTICAL §5): the CASH_POINT objects; made with points (s4_init). Hashed and saved
    // only once a point exists (battle part version 3), so battles without cash points keep their CRCs.
    std::unique_ptr<tactical::garrison::CashPointSystem> cash;
    bool used = false;  // some garrison / capture state exists (CRC section on from then)
    objects::ObjectStore* store = nullptr;  // the battle mode's primary store (capture rule b)
    // Influences_Capture_Point per type (-1 not looked up yet), filled on first use by the serial capture pass;
    // type data does not change in a battle, so this is a pure cache (never saved or hashed)
    std::vector<int8_t> influence;

    int32_t occupant_owner(std::span<const objects::ObjectId> occupants) const {
        if (occupants.empty() || !store) return -1;
        const objects::ObjectHandle h = store->find(occupants.front());
        return store->exists(h) ? store->owner(h) : -1;
    }
};

}  // namespace alamo::sim
