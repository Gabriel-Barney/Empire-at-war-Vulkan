// Base_Power_Ability (TACTICAL_GAPS §7.3): base power for every player allied to the source, keyed by it.
#include "alamo/tactical/combat/combat_system.hpp"
#include "aura.hpp"

namespace alamo::tactical::abilities {
namespace {

void give(ClassCall& c) {  // 0x6efaf0
    // s78n t07: allied = 0x39a2c0, relation 0 (`friendly`), the owner included; a neutral player gets no power.
    const auto np = static_cast<int32_t>(c.h.combat().player_count());
    for (int32_t p = 0; p < np; ++p)
        if (c.h.friendly(c.o.owner, p)) c.h.combat().add_base_power(p, c.o.id);
}

void take(ClassCall& c) {  // 0x6eff70
    const auto np = static_cast<int32_t>(c.h.combat().player_count());
    for (int32_t p = 0; p < np; ++p) c.h.combat().remove_base_power(p, c.o.id);
}

}  // namespace

const ClassRules kBasePowerRules{.apply = aura_apply<give>, .remove = aura_remove<take>, .service_frames = 0, .automatic = true};

}  // namespace alamo::tactical::abilities
