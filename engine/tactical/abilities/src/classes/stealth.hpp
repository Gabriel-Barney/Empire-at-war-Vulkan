// Stealth_Ability (3.7) and Force_Cloak_Ability: the user is stealthed for a while, unless an enemy detects it.
#pragma once
#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct ClassCall;

void begin_stealth(ClassCall& c, uint8_t t);  // for unit ability t's Expiration_Seconds
void stealth_update(ClassCall& c);
void stealth_remove(ClassCall& c);

bool stealthed_now(const ClassHost& h, const AbilityObject& o, uint32_t frame);  // stealthed and not just detected
void refresh_stealth_flag(ClassHost& h, const AbilityObject& o, uint32_t frame);  // tells the combat system
void break_stealth(ClassHost& h, AbilityObject& o, uint32_t frame);  // 0x592d00; an applied Force_Cloak ends at its next update

}  // namespace alamo::tactical::abilities
