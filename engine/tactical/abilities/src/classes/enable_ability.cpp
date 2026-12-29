// Enable_Ability (0x6f8fb0 [M]): the named special ability is enabled for the affected players while the source lives.
#include "enable_ability.hpp"

#include "../class_parse.hpp"
#include "alamo/core/hash.hpp"
#include "aura.hpp"

namespace alamo::tactical::abilities {
namespace {

template <bool On>
void set(ClassCall& c) {
    // s78n t07 (TACTICAL_GAPS §2 table): [port] "allies" read as relation 0 (`friendly`) like the other per-player writers;
    // 0x6f8fb0's own test is not traced [M].
    const auto& f = class_fields<EnableAbilityFields>(c.s);
    each_affected_player(c, f.all_allies, [&](int32_t p) { c.h.set_special_enabled(p, f.ability_name_crc, On); });
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    std::string_view name = p.e.text("Ability_Name");
    if (name.empty()) name = p.e.text("Special_Ability_Name");
    s.fields = EnableAbilityFields{name.empty() ? 0u : name_crc(name), p.all_allies()};
}

}  // namespace

const ClassRules kEnableAbilityRules{.apply = aura_apply<set<true>>, .remove = aura_remove<set<false>>, .parse = parse,
                                     .service_frames = 0, .automatic = true};

}  // namespace alamo::tactical::abilities
