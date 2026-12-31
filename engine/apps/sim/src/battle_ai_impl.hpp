#pragma once

#include "alamo/sim/battle_ai.hpp"

#include "alamo/ai/tactical/tactical_perception.hpp"
#include "alamo/sim/tactical_battle.hpp"

namespace alamo::sim {

namespace at = alamo::ai::tactical;
namespace cmd = alamo::commands;
namespace mv = alamo::tactical::movement;
namespace tc = alamo::tactical::combat;

namespace battle_ai_detail {

inline constexpr objects::BehaviorTypeId kUnitAi = 0x12, kBuildObjects = 0x29;

inline uint32_t le32(std::span<const uint8_t> b, size_t o) {
    return static_cast<uint32_t>(b[o]) | (static_cast<uint32_t>(b[o + 1]) << 8) | (static_cast<uint32_t>(b[o + 2]) << 16) |
           (static_cast<uint32_t>(b[o + 3]) << 24);
}

// S9 hard points (AI_TACTICAL_PERCEPTION sec. 4) of combat unit `id` for the perception: kind, weapon range, health; power =
// the battle unit's AI_Combat_Power (`unit_power`, 0 without a battle unit) shared by its weapon hard points [port M].
void combat_hard_points(const tc::CombatSystem& cs, int32_t id, float unit_power, std::vector<at::PerceptionHardPoint>& hps);

}  // namespace battle_ai_detail

}  // namespace alamo::sim
