#pragma once

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

struct BattleCallbacks {
    using OrderReplacedListener = std::function<void(objects::ObjectId)>;

    std::vector<std::pair<uint32_t, OrderReplacedListener>> order_replaced_listeners;  // token order
    std::function<void(objects::ObjectId)> formation_leave;  // #539: set_formation_leave (the battle AI's follow drop)
    uint32_t next_listener_token = 1;
    std::function<void(bool, int32_t, uint32_t)> upgrade_track;  // #459 (set_upgrade_tracking); not saved, re-installed
    std::function<float(int32_t)> credits_get;
    std::function<void(int32_t, float)> credits_add;
    std::function<void(int32_t, float)> credits_add_notify;  // #222: Add_Credits with the AI notify on (set_credit_hooks)
    std::function<void(objects::ObjectHandle, int32_t)> scoring_death;  // storyb t14
    std::function<void()> before_map_load;  // modc t32

    void set_credit_hooks(std::function<float(int32_t)> get, std::function<void(int32_t, float)> add,
                          std::function<void(int32_t, float)> notify) {
        credits_get = std::move(get);
        credits_add = std::move(add);
        credits_add_notify = std::move(notify);
    }
};

}  // namespace alamo::sim
