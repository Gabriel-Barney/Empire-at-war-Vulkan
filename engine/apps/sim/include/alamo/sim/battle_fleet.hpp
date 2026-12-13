#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "alamo/sim/battle_presentation.hpp"
#include "alamo/sim/fleet_groups.hpp"

namespace alamo::sim {

// FleetGroups owns reserve assignments. The queues below hold pending orders per unit.
struct BattleFleet {
    using QueuedOrder = presentation::QueuedOrder;
    struct OrderQueue {
        objects::ObjectId id = objects::kNoObjectId;
        std::vector<QueuedOrder> orders;  // pending, run order
        bool has_current = false;         // the current order came from this queue (else: live state)
        QueuedOrder::Kind current = QueuedOrder::Kind::Move;
    };

    std::vector<OrderQueue> queues;  // ascending id, never empty orders
    uint32_t queue_group = 0;        // command serial
    bool queue_used = false;         // some order was queued (CRC section on from then)
    FleetGroups groups;  // Separate save chunk, hashed once a group or reserve pick was made.
    bool enabled = false;
    std::array<uint8_t, 8> cohesion{};  // [port] fleet cohesion per player (1 = tight; state version 13)

    bool tight(uint8_t player) const { return player < cohesion.size() && cohesion[player] != 0; }
    void set_cohesion(uint8_t player, bool tight_move) {
        if (player < cohesion.size()) cohesion[player] = tight_move ? 1u : 0u;
    }
    bool orders_empty() const { return queues.empty(); }
    const OrderQueue* find_queue(objects::ObjectId id) const {
        const auto it = std::lower_bound(queues.begin(), queues.end(), id, before);
        return it != queues.end() && it->id == id ? &*it : nullptr;
    }

    void clear_queues(std::span<const objects::ObjectId> ids) {
        if (queues.empty()) return;  // AI-only battles never queue orders
        for (const auto id : ids) {
            const auto it = std::lower_bound(queues.begin(), queues.end(), id, before);
            if (it != queues.end() && it->id == id) queues.erase(it);
        }
    }

    // One serial per command. Only idle units without pending orders run it immediately.
    template <class Busy>
    std::vector<objects::ObjectId> enqueue(std::span<const objects::ObjectId> ids, QueuedOrder order, Busy busy) {
        queue_used = true;
        order.group = ++queue_group;
        std::vector<objects::ObjectId> now;
        for (const auto id : ids) {
            auto it = std::lower_bound(queues.begin(), queues.end(), id, before);
            if (it == queues.end() || it->id != id) {
                if (!busy(id)) {
                    now.push_back(id);
                    continue;
                }
                it = queues.emplace(it);
                it->id = id;
            }
            it->orders.push_back(order);
        }
        return now;
    }

private:
    static bool before(const OrderQueue& queue, objects::ObjectId id) { return queue.id < id; }
};

}  // namespace alamo::sim
