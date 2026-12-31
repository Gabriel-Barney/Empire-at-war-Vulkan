// Enhance_Defense_Ability (TACTICAL_COMBAT §5.4.4 item 3c, EnhanceDefenseAbilityClass): a player bonus, not a unit aura.
#include "enhance_defense.hpp"

#include <algorithm>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {
namespace {

using combat::ModList;

bool apply(ClassCall& c, ObjectId, int32_t) {
    // s78n t04 (apply 0x6fa920, reached only from SAP init at the source's creation - apply_automatic): one permanent entry
    // {Enhancement_Percentage, keyed by Stacking_Category, source = S} appended to list 0 (defense) of the player's tactical
    // ModifierSet, for p = the owner (a neutral owner -> the battle's defender through AbilityHost::defense_player; -1 ->
    // nothing), or with Apply_To_All_Allies for every player whose relation to p is 0 (p included, player order). Never
    // removed: not at the source's death or removal, not by an abilities-disabled cancel (the apply registers no target), so
    // `applied` stays 0 and `aura` marks the one insert of this source (a second apply adds nothing [port]). The reader is
    // every list-0 read of the player's objects (Gather_Modifiers merges the player set; max-then-sum per category, the 0.75
    // cap of list 0), so the version bump of the player's set invalidates their cached reductions
    // (CombatSystem::ensure_cache).
    auto& [h, o, sp, s, frame] = c;
    if (sp.aura || o.dead) return true;
    const int32_t p = h.host().defense_player ? h.host().defense_player(o.owner) : o.owner;
    const auto np = static_cast<int32_t>(h.combat().player_count());
    if (p < 0 || p >= np) return true;
    sp.aura = 1;
    const auto& f = class_fields<EnhanceDefenseFields>(s);
    for (int32_t i = 0; i < np; ++i)
        if (i == p || (f.all_allies && h.friendly(i, p)))
            h.combat().insert_player_modifier(i, ModList::Defense, s.stacking_category, std::max(f.enhancement, 0.0f),
                                              combat::kPermanent, h.desc(o).name_crc, o.id);
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, kNoObject, frame);  // the presentation 0x48e4d0
    return true;
}

void remove(ClassCall&) {}  // never removed (0x6fae20 is unreachable)

void parse(const ClassParse& p, SpecialAbilityDesc& s) { s.fields = EnhanceDefenseFields{p.defense_bonus(), p.all_allies()}; }

}  // namespace

const ClassRules kEnhanceDefenseRules{.apply = apply, .remove = remove, .parse = parse, .service_frames = 0, .automatic = true};

}  // namespace alamo::tactical::abilities
