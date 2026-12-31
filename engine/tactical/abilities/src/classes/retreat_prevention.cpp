// Retreat_Prevention_Ability (TACTICAL_GAPS §1.5): the enemy players may not retreat while the source lives: an entry on
// their interdict lists [M].
#include "alamo/tactical/combat/combat_system.hpp"
#include "aura.hpp"

namespace alamo::tactical::abilities {
namespace {

void give(ClassCall& c) {
    const auto np = static_cast<int32_t>(c.h.combat().player_count());
    for (int32_t p = 0; p < np; ++p)
        if (c.h.enemy(c.o.owner, p)) c.h.source_entries().push_back(SourceEntry{p, c.o.id, c.s.name_crc, kSourceRetreatPrevention});
}

}  // namespace

const ClassRules kRetreatPreventionRules{.apply = aura_apply<give>, .remove = aura_remove<drop_source_entries>, .service_frames = 0,
                                         .automatic = true};

}  // namespace alamo::tactical::abilities
