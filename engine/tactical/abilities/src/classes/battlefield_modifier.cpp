// Battlefield_Modifier_Ability (TACTICAL_GAPS §2.3.11, CU8F_T04_T06_RE §3.3 [H]): permanent entries, keyed by the source, on
// the affected players' battle lists: the fog reveal range (FOW §5.2), the multipliers, the base-shield upgrade, then the
// Enable_* gates. Reverse_Application_Logic swaps apply and remove. Affected players (0x6f1130): the owner, or with
// Apply_To_All_Allies every player allied with it.
#include "battlefield_modifier.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "aura.hpp"

namespace alamo::tactical::abilities {
namespace {

uint64_t reveal_key(const ClassCall& c) { return (static_cast<uint64_t>(c.sp.desc) << 32) | static_cast<uint32_t>(c.o.id); }

void push_entries(ClassCall& c) {  // 0x6f02c0
    const auto& f = class_fields<BattlefieldModifierFields>(c.s);
    std::vector<PlayerEntry>& lists = c.h.player_entries();
    each_affected_player(c, f.all_allies, [&](int32_t p) {
        if (f.fow_reveal != 1.0f && c.h.host().fow_reveal_add)  // list +0x1f8 <- m - 1 (FOW §5.2)
            c.h.host().fow_reveal_add(p, c.s.stacking_category, reveal_key(c), f.fow_reveal);
        const auto put = [&](PlayerList l, float m) {
            if (m != 1.0f)
                lists.push_back(PlayerEntry{p, static_cast<uint8_t>(l), c.s.stacking_category, m - 1.0f, c.o.id, c.s.name_crc});
        };
        // +0x230 holds round(F x m) - F frames (F = the reinforcement-time constant, unknown here): kept as m - 1, the
        // host scales its own timer [port].
        put(PlayerList::ReinforcementTime, f.reinforcement_time);
        put(PlayerList::StealthDuration, f.stealth_duration);
        put(PlayerList::CaptureTime, f.capture_time);
        put(PlayerList::ReinforcementDeploy, f.reinforcement_deploy);
        if (f.base_shield_upgrade) c.h.combat().add_base_shield_upgrade(p, c.o.id, c.s.name_crc);  // tru1 t02 / tru3 t03
    });
    each_affected_player(c, f.all_allies, [&](int32_t p) {
        const auto open = [&](bool on, PlayerGate g) {
            if (on) lists.push_back(PlayerEntry{p, static_cast<uint8_t>(g), 0, 1.0f, c.o.id, c.s.name_crc});
        };
        open(f.bombing_runs, PlayerGate::BombingRuns);        // -> list +0x1c8
        open(f.special_weapons, PlayerGate::SpecialWeapons);  // -> list +0x1e0
        open(f.bombardment, PlayerGate::Bombardment);         // -> list +0x250
    });
}

void delete_entries(ClassCall& c) {  // 0x6f13b0: every entry of this source and this ability
    const auto& f = class_fields<BattlefieldModifierFields>(c.s);
    const auto np = static_cast<int32_t>(c.h.combat().player_count());
    if (c.h.host().fow_reveal_remove && f.fow_reveal != 1.0f)
        for (int32_t p = 0; p < np; ++p) c.h.host().fow_reveal_remove(p, reveal_key(c));
    std::erase_if(c.h.player_entries(), [&](const PlayerEntry& e) { return e.source == c.o.id && e.crc == c.s.name_crc; });
    if (f.base_shield_upgrade)
        for (int32_t p = 0; p < np; ++p) c.h.combat().remove_base_shield_upgrade(p, c.o.id, c.s.name_crc);
}

void give(ClassCall& c) { class_fields<BattlefieldModifierFields>(c.s).reverse ? delete_entries(c) : push_entries(c); }
void take(ClassCall& c) { class_fields<BattlefieldModifierFields>(c.s).reverse ? push_entries(c) : delete_entries(c); }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    BattlefieldModifierFields f;
    f.fow_reveal = p.number("FOW_Reveal_Range_Multiplier", 1.0f);
    f.reinforcement_time = p.number("Reinforcement_Time_Multiplier", 1.0f);
    f.stealth_duration = p.number("Stealth_Duration_Multiplier", 1.0f);
    f.capture_time = p.number("Capture_Point_Time_Multiplier", 1.0f);
    f.reinforcement_deploy = p.number("Reinforcement_Deploy_Time_Multiplier", 1.0f);
    f.base_shield_upgrade = p.e.bool_or("Base_Shield_Upgrade", false);
    f.bombing_runs = p.e.bool_or("Enable_Bombing_Runs", false);
    f.bombardment = p.e.bool_or("Enable_Planetary_Bombardment", false);
    f.special_weapons = p.e.bool_or("Enable_Special_Weapons", false);
    f.all_allies = p.all_allies();
    f.reverse = p.e.bool_or("Reverse_Application_Logic", false);
    s.fields = f;
}

}  // namespace

const ClassRules kBattlefieldModifierRules{.apply = aura_apply<give>, .remove = aura_remove<take>, .parse = parse,
                                           .service_frames = 0, .automatic = true};

ModifierReach battlefield_modifier_reach(const SpecialAbilityDesc& s) {
    const auto& f = class_fields<BattlefieldModifierFields>(s);
    if (s.cls != SpecialClass::BattlefieldModifier || f.reverse) return ModifierReach::None;
    return f.all_allies ? ModifierReach::Allies : ModifierReach::Owner;
}

}  // namespace alamo::tactical::abilities
