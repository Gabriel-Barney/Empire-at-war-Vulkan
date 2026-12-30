#pragma once

#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/abilities/ability_events.hpp"
#include "alamo/tactical/combat/combat_events.hpp"

namespace alamo::tactical::abilities {
struct SpecialAbilityDesc;
class AbilitySystem;
}  // namespace alamo::tactical::abilities
namespace alamo::tactical::combat {
class CombatSystem;
}  // namespace alamo::tactical::combat

namespace alamo::sim {

// Read-only between ticks. Views and descriptors borrow the battle's storage.
struct ObjectLook {
    uint64_t ability_bits[2]{};
    float shield = -1, health = 0, max_health = 0;
    // What a health bar shows (0x396470 [H]): the hull fraction, or the hardpoints' when that is lower and the type is
    // destroyed with them (CombatSystem::script_hull). Set with max_health.
    float bar_health = 1;
    uint8_t base_state = 0;
    bool combat_unit = false, ion_stunned = false;
    bool shield_down = false, upgraded = false;
    bool bribed = false, stealth_applied = false, stealth_broken = false;
};

struct BeamInput {
    uint8_t kind = 0;
    uint32_t crc = 0;
    objects::ObjectId target = objects::kNoObjectId;
    int32_t hardpoint = -1;
    uint8_t phase = 0;
    int32_t counter = 0;
};

struct JammerLook {
    bool jammed = false, stealthed = false;
    float radius = 0;
    const tactical::abilities::SpecialAbilityDesc* special = nullptr;
};

struct VisualEvents {
    uint32_t fps = 30;
    float earthquake_time = 0, telekinesis_time = 0;
    std::span<const tactical::abilities::AbilityVisualEvent> abilities;
    std::span<const tactical::combat::StunVisualEvent> stuns;
};

struct EffectLook {
    bool infected = false, contact = false;
    tactical::Vec3 point{}, normal{};
    int32_t animation = 0;
    float clip_frame = 0;
};

// Also used by the focused live combat and beam fixtures.
ObjectLook combat_look(const tactical::combat::CombatSystem& combat, objects::ObjectId id, uint32_t frame);
void collect_beams(const tactical::abilities::AbilitySystem& abilities, const tactical::combat::CombatSystem& combat,
                   objects::ObjectId id, std::vector<BeamInput>& out);
uint32_t active_zap(const tactical::abilities::AbilitySystem& abilities, objects::ObjectId id);

}  // namespace alamo::sim
