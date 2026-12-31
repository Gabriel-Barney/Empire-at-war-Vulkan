// The event-driven classes (TACTICAL_COMBAT §5.4, TACTICAL_GAPS §2.3.11): an effect on players or other units that is given
// once, when the ability is applied, and taken back when it ends.
#pragma once
#include <vector>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

template <void (*Give)(ClassCall&)>
bool aura_apply(ClassCall& c, ObjectId, int32_t) {
    if (c.sp.aura || c.o.dead) return true;
    c.sp.aura = 1;
    c.sp.applied = 1;
    Give(c);
    c.h.event(AbilityEventKind::EffectOn, c.sp.trigger, c.o.id, kNoObject, c.frame);
    return true;
}

template <void (*Take)(ClassCall&)>
void aura_remove(ClassCall& c) {
    if (!c.sp.aura) return;
    c.sp.aura = 0;
    c.sp.applied = 0;
    Take(c);
}

// The user's player and, with `allies` (Apply_To_All_Allies), every player allied with it (relation 0: a neutral player is
// not), index order.
template <class F>
void each_affected_player(const ClassCall& c, bool allies, F f) {
    const auto np = static_cast<int32_t>(c.h.combat().player_count());
    for (int32_t p = 0; p < np; ++p)
        if (p == c.o.owner || (allies && c.h.friendly(c.o.owner, p))) f(p);
}

// The remove of a class whose effect is its SourceEntry lines.
inline void drop_source_entries(ClassCall& c) {
    std::erase_if(c.h.source_entries(), [&](const SourceEntry& e) { return e.source == c.o.id && e.crc == c.s.name_crc; });
}

}  // namespace alamo::tactical::abilities
