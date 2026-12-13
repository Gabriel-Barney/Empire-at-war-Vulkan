#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

class TacticalMode;

struct BattleVictoryState {
    struct VmRecord {
        uint8_t type = 0;
        int32_t player = -1;
        int32_t countdown = 0;  // +8: frames from the declaration to the end
        bool silent = false;    // +0x15
    };
    struct VmTracked {  // a victory-relevant object at the last scan
        objects::ObjectId id = objects::kNoObjectId;
        int32_t owner = -1;
        bool base = false;  // skirmish map: DUMMY_LAND_BASE_LEVEL_COMPONENT (land) / DUMMY_STAR_BASE (space)
    };

    bool declared = false;
    VmRecord declaration;
    int32_t countdown = 0;
    int32_t hold = 0;
    std::vector<std::pair<uint8_t, int32_t>> queue;  // +0x60 AwaitingVictoryTestType {type, player}
    std::vector<VmRecord> records;
    std::vector<VmTracked> tracked;                    // last scan, ascending id
    uint32_t tsw_seen = 0;                             // l1_sw_.victory_holds() at the last sync
    uint32_t declared_frame = 0;                       // frame_ of the declaration (the countdown runs from the next tick)
    bool cp_armed = false;                             // mode +0x2b0..+0x2b8, the domination timer
    int32_t cp_timer = -1;
    int32_t cp_player = -1;
    std::vector<objects::ObjectId> deaths;             // transient: this tick's combat deaths in event order
    TacticalMode* mode = nullptr;

    void disarm() {
        cp_armed = false;
        cp_timer = -1;
        cp_player = -1;
    }

    bool defer_if_held(uint8_t type, int32_t player) {
        if (hold <= 0) return false;
        const std::pair<uint8_t, int32_t> request{type, player};
        if (std::find(queue.begin(), queue.end(), request) == queue.end()) queue.push_back(request);
        return true;
    }

    void declare(const VmRecord& record, uint32_t frame, uint32_t hold_frames) {
        declared = true;
        declaration = record;
        countdown = std::max(record.countdown, static_cast<int32_t>(hold_frames));
        declared_frame = frame;
    }

    void tick_countdown(uint32_t frame) {
        if (declared && frame > declared_frame && countdown > 0) --countdown;
    }

    bool ready() const { return declared && countdown <= 0 && hold <= 0; }
};

}  // namespace alamo::sim
