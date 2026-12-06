// #731 the ground colour tints (docs/re/GROUND_TINT.md): a unit with SurfaceFX entering a modifier surface pulses its model
// colour towards a GameConstants tint (SurfaceFXBehavior step 0x5ee820 -> 0x5f0330: light effect mode 5,
// Continuous_Smooth_Pulse, colour = the tint, 1.0 s [H]). Data-free: the host feeds each unit's surface step.
#pragma once
#include <cstdint>

namespace alamo::ui {

// Which tint a surface takes (0x5ee820 [H]): good ground 12 -> Good_Ground_Color_Tint, high 13 -> High_, slow 14 and
// water 4 -> Slow_, damage 15 and lava 8 -> Lava_, infantry 16 -> Infantry_; any other surface none.
enum class GroundTint : uint8_t { None = 0, Good, High, Slow, Lava, Infantry };
inline GroundTint ground_tint_of(uint32_t surface) {
    switch (surface) {
        case 12: return GroundTint::Good;
        case 13: return GroundTint::High;
        case 14:
        case 4: return GroundTint::Slow;
        case 15:
        case 8: return GroundTint::Lava;
        case 16: return GroundTint::Infantry;
        default: return GroundTint::None;
    }
}

struct GroundTintAction {
    bool clear = false;                  // clear the running light effect (0x3a8bd0 mode 0)
    GroundTint start = GroundTint::None;  // then start this tint (replacing any running effect)
};

// One step of a unit (0x5ee820 [H]). `prev` = the surface last seen (0 for a unit not seen before), `surface` = now,
// `set` = the surface's SurfaceFX branch applies (the same test as its status icon: Defense / Damage mods on good ground,
// FOW / fire range on high ground, Speed_Mod on slow ground / water, Terrain_Damage > 0 on damage ground / lava, a
// Status_Icon_Name on infantry ground; good and high ground also need the unit not converted), `running_type` = the
// unit's running light effect type (0 none).
// - Same surface: the tint starts again only when no light effect runs.
// - New surface: leaving a tint surface for one outside the icon keep set (0xf150: 4, 6, 8, 12-15) clears a running
//   mode-5 effect; then a tint surface whose branch applies starts its tint.
// [port] retail's same-surface re-apply does not test the converted flag; `set` here does (one predicate for both).
inline GroundTintAction ground_tint_step(uint32_t prev, uint32_t surface, bool set, uint8_t running_type) {
    GroundTintAction a;
    const GroundTint t = ground_tint_of(surface);
    if (surface == prev) {
        if (running_type == 0 && set) a.start = t;
        return a;
    }
    const bool keep_set = surface < 16 && ((0xf150u >> surface) & 1u) != 0;
    if (ground_tint_of(prev) != GroundTint::None && !keep_set && running_type == 5) a.clear = true;
    if (set) a.start = t;
    return a;
}

}  // namespace alamo::ui
