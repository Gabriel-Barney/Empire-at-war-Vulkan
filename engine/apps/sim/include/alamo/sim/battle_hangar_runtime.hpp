#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "alamo/sim/battle_hangar_works.hpp"

namespace alamo::sim {

class TacticalMode;

struct BattleHangarRuntime {
    // bkg3 b0028 (BKG3 RE b0028 [H]): the garrison / hangar spawn byte (retail obj +0x3CB). hg_adopt adds a SPAWN_SQUADRON
    // carrier with spawning off while hg_spawn_off is set: the skirmish team-marker structures (0x295cf0 clears +0x3CB
    // after the create), map placements of a skirmish whose placement byte (mini 0x29) is 0 (every _MP_ map object), and
    // structures built on a skirmish pad (the pad's byte is copied; every skirmish pad holds 0). bt_.team_swap marks the
    // map_state_.map.objects entries made by the team-marker swap (index parallel to map_state_.map.objects after bt_filter).
    bool hg_spawn_off = false;
    std::vector<BattleHolsterType> hg_holster_types;  // the HOLSTER_WEAPON per-type cache (lazy, not saved)
    const TacticalMode* hg_mode = nullptr;  // set by hg_setup (before the map load)
    std::vector<int32_t> hangar_desc;           // TypeIndex -> HangarDesc index (-1 none)
    std::vector<std::vector<std::string>> hg_land_bones;  // per HangarDesc, Spawned_Squadron_Location_Bones
};

}  // namespace alamo::sim
