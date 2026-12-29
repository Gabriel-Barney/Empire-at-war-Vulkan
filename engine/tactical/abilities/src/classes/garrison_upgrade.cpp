// Garrison_Upgrade_Ability (tru3 t05, SKIRMISH_SETUP §2.4 [H]): apply 0x6ffc60 / remove 0x6ffe30, skirmish only (0x6ffdb0).
// The apply appends the types to the affected players' skirmish garrison lists, the list the start-force re-delivery copies;
// the remove erases one occurrence of each. The allies (0x2823e0, relation 0) are read at each of the two.
#include "garrison_upgrade.hpp"

#include "../class_parse.hpp"
#include "aura.hpp"

namespace alamo::tactical::abilities {
namespace {

template <bool Add>
void set(ClassCall& c) {
    if (!c.h.config().skirmish || !c.h.host().garrison_types) return;
    const auto& f = class_fields<GarrisonUpgradeFields>(c.s);
    each_affected_player(c, f.all_allies, [&](int32_t p) { c.h.host().garrison_types(p, f.types, Add); });
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    GarrisonUpgradeFields f{p.object_types("Additional_Garrison_Units"), p.all_allies()};
    std::erase_if(f.types, [](int32_t t) { return t < 0; });
    s.fields = std::move(f);
}

}  // namespace

const ClassRules kGarrisonUpgradeRules{.apply = aura_apply<set<true>>, .remove = aura_remove<set<false>>, .parse = parse,
                                       .service_frames = 0, .automatic = true};

}  // namespace alamo::tactical::abilities
