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
inline constexpr int32_t kAnimFwAttack = 0x1f;     // Force_Whirlwind victims (TACTICAL_GAPS §2.3.7)
inline constexpr int32_t kAnimContaminate = 0x70;  // Radioactive_Contaminate's throw (CU8K_T02_T06_RE §2)
inline constexpr int32_t kAnimHeal = 0x76;         // Force_Healing harm (TACTICAL_GAPS §2.3.1)
inline constexpr int32_t kAnimFlameAttack = 0x2d;  // Personal_Flame_Thrower (0x705e50)
inline constexpr int32_t kAnimAttack = 5;      // Super_Laser (TACTICAL_GAPS §2.3.9), weapon shots, the Arc / Eat gates
// §4.14: begin / hold / release clips (anim_types.cpp)
inline constexpr int32_t kAnimFtkAttack = 0x21, kAnimFtkRelease = 0x23;  // Telekinesis
inline constexpr int32_t kAnimFbAttack = 0x25, kAnimFbRelease = 0x27;    // Earthquake
inline constexpr int32_t kAnimFlAttack = 0x28;                           // Force_Lightning (Force_Sight's: ability_special.cpp)

}  // namespace alamo::tactical::abilities::class_detail
