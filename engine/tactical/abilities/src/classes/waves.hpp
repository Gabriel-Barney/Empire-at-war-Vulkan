// Force_Whirlwind, Stun and Force_Confuse (TACTICAL_GAPS §2.3.7): a ring that grows from the user and strikes each enemy it
// reaches once.
#pragma once
#include <algorithm>

#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

struct WaveFields {
    float range = 0.0f;
    float travel_secs = 0.0f;  // of the ring to its full range; 0 = at once
};

// 0x592e30: self or no target. The waves also take the auto-use target [port].
bool wave_accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame);
// Starts the ring and gives it its first step through the class's update. Without a direct order it needs a target in the
// distance band, an enemy in range and `chance` (null: none).
bool wave_apply(ClassCall& c, ObjectId target, const WaveFields& w, uint8_t recharges, float (*chance)(const ClassCall& c, float victims));
// 0x2a9ff0 (mode 2) around the user: enemy, applicable filter, alive, not 0x80 / 0x02, not garrisoned, not already in the
// per-cast id list; ascending id.
void wave_reach(const ClassCall& c, float radius, std::vector<ObjectId>& out);
void wave_grow(ClassCall& c, float range);

// One step: `Strike` on each enemy the ring reached now, then the ring grows, up to the range.
template <void (*Strike)(ClassCall& c, ObjectId victim)>
void wave_step(ClassCall& c, const WaveFields& w) {
    wave_reach(c, c.sp.radius, c.h.scratch());
    for (const ObjectId v : c.h.scratch()) {
        c.sp.victims.push_back(v);
        Strike(c, v);
        if (c.o.dead) return;
    }
    wave_grow(c, w.range);
}

}  // namespace alamo::tactical::abilities
