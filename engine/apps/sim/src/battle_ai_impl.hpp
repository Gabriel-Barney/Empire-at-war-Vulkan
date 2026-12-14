#pragma once

#include "alamo/sim/battle_ai.hpp"

#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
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
inline void combat_hard_points(const tc::CombatSystem& cs, int32_t id, float unit_power, std::vector<at::PerceptionHardPoint>& hps) {
    hps.clear();
    if (!cs.has_unit(id)) return;
    const uint32_t n = cs.hardpoint_count(id);
    const tc::UnitDesc& ud = cs.data().units[cs.desc_index(id)];
    uint32_t weapons = 0;
    for (uint32_t k = 0; k < n; ++k) weapons += tc::is_weapon(cs.hardpoint_kind(id, k)) ? 1u : 0u;
    const float power = weapons > 0 ? unit_power / static_cast<float>(weapons) : 0.0f;
    for (uint32_t k = 0; k < n; ++k) {
        at::PerceptionHardPoint hp;
        hp.type = static_cast<int32_t>(cs.hardpoint_kind(id, k));
        const uint32_t hd = k < ud.hardpoints.size() ? ud.hardpoints[k] : 0xFFFFFFFFu;
        hp.weapon_range = hd < cs.data().hardpoints.size() ? cs.data().hardpoints[hd].fire_range : 0.0f;
        hp.power = power;
        const float mx = cs.hardpoint_max(id, k);
        hp.health = mx > 0.0f ? cs.hardpoint_health(id, k) / mx : 1.0f;
        hp.destroyable = true;
        hp.destroyed = cs.hardpoint_destroyed(id, k);
        hps.push_back(hp);
    }
}

}  // namespace battle_ai_detail

}  // namespace alamo::sim
#endif
