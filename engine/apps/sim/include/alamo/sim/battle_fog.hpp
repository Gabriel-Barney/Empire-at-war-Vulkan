#pragma once

#include <cstdint>
#include <vector>

#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/fog/fog_of_war.hpp"

namespace alamo::sim {

class TacticalMode;

struct BattleFogState {
    std::vector<objects::ObjectId> pings;  // fog follow-up: live ping objects, spawn order
    tactical::fog::FogOfWar system;
    TacticalMode* mode = nullptr;
    bool enabled = false;
    bool global_active = true, global_render = true;
    objects::BehaviorTypeId reveal_beh = 0, hide_beh = 0, team_beh = 0;
    bool weather_dirty = false;  // Int-final: a weather FowDirty event not yet seen by fog_service

    void start(const tactical::fog::FogSetup& setup) {
        system.start(setup);
        global_active = system.fow_active();  // land forces both flags on at every battle start
        global_render = system.render_option();
    }

    void set_active(bool fow_active, bool render_option) {
        if (enabled) system.set_flags(fow_active, render_option);
        global_active = fow_active;
        global_render = render_option;
    }

    bool active() const { return enabled && system.fow_active(); }
    bool render_option() const { return enabled && system.render_option(); }
    void decay(uint32_t frame) {
        if (enabled) system.decay_step(frame);
    }
};

}  // namespace alamo::sim
