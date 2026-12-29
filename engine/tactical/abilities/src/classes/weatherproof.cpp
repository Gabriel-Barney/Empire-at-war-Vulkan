// Weatherproof_Ability (TACTICAL_GAPS §7.4, 0x711720): weather does not affect the player's units.
#include "weatherproof.hpp"

#include "../class_parse.hpp"
#include "aura.hpp"

namespace alamo::tactical::abilities {
namespace {

void give(ClassCall& c) {
    // s78n t07: "allied to the owner" = relation 0 (`friendly`); [port] the faction +0x20a8 flag [M] is not read.
    each_affected_player(c, class_fields<WeatherproofFields>(c.s).all_allies, [&](int32_t p) {
        c.h.source_entries().push_back(SourceEntry{p, c.o.id, c.s.name_crc, kSourceWeatherproof});
    });
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) { s.fields = WeatherproofFields{p.all_allies()}; }

}  // namespace

const ClassRules kWeatherproofRules{.apply = aura_apply<give>, .remove = aura_remove<drop_source_entries>, .parse = parse,
                                    .service_frames = 0, .automatic = true};

}  // namespace alamo::tactical::abilities
