#pragma once
// #687 (the #687 RE comments, retail FoC x64 [H] unless marked): the HARASS (0x58dd10, BehaviorClass slot 6) and
// AVOID_DANGER (0x58e8e0) exclusion-range behaviours. Both do nothing while the unit (a team member: its container) has a
// movement order in progress (0x39ade0, the locomotor's path stack), when the type's range is 0, or with no enemy in a
// square grid query of half-size R around the unit; otherwise they pick the strongest enemy (0x370e60) and move away.
// [port] Nothing services HARASS / AVOID_DANGER yet: the service cadence (slot 6's 0x650000 return) and the strength
// score's count field are not read, and the retail decompile is missing (2026-12-06). The ranges are read into the AI's
// type facts (BattleAi::TypeFacts) and the move point below is the [H] formula, for the service when it lands.

namespace alamo::ai::tactical {

struct ExclusionVec2 {
    float x = 0.0f, y = 0.0f;
};

// The shared gate: a positive range and a unit that is not moving.
bool exclusion_active(float range, bool moving);
// Harass's move point: from the enemy, along normalize(map_centre - enemy), at the enemy's weapon range (0x3749d0), clamped
// to the map box (centre +- half extent, mode +0x208). [port] retail then snaps it to a free cell (0x6552a0 / 0x655070),
// which the caller's move order does. An enemy on the map centre (no direction) gives the enemy's own position.
ExclusionVec2 harass_point(ExclusionVec2 enemy, ExclusionVec2 map_centre, ExclusionVec2 map_half, float enemy_weapon_range);

}  // namespace alamo::ai::tactical
