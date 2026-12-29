#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "class_rules.hpp"
#include "classes/class_tools.hpp"

namespace alamo::tactical::abilities::class_detail {

using C = SpecialClass;
inline constexpr uint8_t kCablePulling = 3, kCableWrapping = 4, kCableParalyzed = 5;  // CableAttack states (+0x138)
inline constexpr uint8_t kKindCableAttack = 8;                                         // Damage_Cable_Attack
inline constexpr int32_t kHackFrames = 60;  // [port] Hack / Repair animation 0x5a length without a clip (§4.13 fallback)
inline constexpr int32_t kAnimHacking = 0x5a;    // Hack (TACTICAL_GAPS §2.3.10)
inline constexpr int32_t kAnimRepairing = 0x5b;  // Repair (RepairAbility apply 0x70c580 / update 0x70cb90, REPAIRING)
inline constexpr int32_t kAnimContaminate = 0x70;  // Radioactive_Contaminate's throw (CU8K_T02_T06_RE §2)
inline constexpr int32_t kAnimFlameAttack = 0x2d;  // Personal_Flame_Thrower (0x705e50)

}  // namespace alamo::tactical::abilities::class_detail
