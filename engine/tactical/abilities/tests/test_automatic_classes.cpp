// The classes that work without an order (auras, player entries, upgrades, healing) on a fake host.
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/support.hpp"
#include "classes/battlefield_modifier.hpp"
#include "classes/combat_bonus.hpp"
#include "classes/enable_ability.hpp"
#include "classes/enhance_defense.hpp"
#include "classes/find_weakness.hpp"
#include "classes/force_healing.hpp"
#include "classes/garrison_upgrade.hpp"
#include "classes/weapon_swap.hpp"
#include "classes/weatherproof.hpp"
#include "fake_class_host.hpp"

using namespace alamo;
using namespace alamo::tactical;
using namespace alamo::tactical::abilities;
using combat::GameMode;
using combat::ModList;

namespace {

void test_combat_bonus() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::CombatBonus, 0.0f);
    s.stacking_category = 3;
    CombatBonusFields f;
    f.bonus[static_cast<size_t>(ModList::MaxHealth)] = 0.5f;
    f.bonus[static_cast<size_t>(ModList::Damage)] = 0.25f;
    s.fields = f;
    FakeClassHost h(s);
    h.add(2, h.plain, 0, {500, 0, 0});
    h.add(3, h.plain, 1, {500, 0, 0});
    h.add(4, h.plain, 2, {500, 0, 0});
    CHECK(h.apply(1, 1) && h.special(1).aura && h.special(1).applied && h.count(AbilityEventKind::EffectOn) == 1);
    combat::CombatSystem& cs = h.combat();
    // every unit allied with the owner but the source: 1500 maximum, the gain added to the health; no enemy
    CHECK(cs.max_health(2) == 1500.0f && cs.health(2) == 1500.0f && cs.modifier(4, ModList::Damage) == 0.25f);
    CHECK(cs.max_health(1) == 1000.0f && cs.max_health(3) == 1000.0f && cs.modifier(3, ModList::Damage) == 0.0f);
    CHECK(h.apply(1, 1) && h.count(AbilityEventKind::EffectOn) == 1);  // a second apply gives nothing

    h.add(5, h.plain, 0, {900, 0, 0});
    h.add(6, h.plain, 1, {900, 0, 0});
    h.announce(1, 5);
    h.announce(1, 6);
    CHECK(cs.max_health(5) == 1500.0f && cs.max_health(6) == 1000.0f);

    h.remove(1);
    CHECK(!h.special(1).aura && cs.max_health(2) == 1000.0f && cs.health(2) == 1000.0f && cs.modifier(4, ModList::Damage) == 0.0f);

    h.faction = 7;  // Specific_Faction resolved: the owner's faction decides, not the alliance
    h.app.player_faction = [](int32_t p) { return p == 1 ? 7 : 5; };
    CHECK(h.apply(1, 1) && cs.max_health(2) == 1000.0f && cs.max_health(3) == 1500.0f);
}

void test_combat_bonus_self_and_unique() {
    FakeClassHost h(class_test_special(SpecialClass::CombatBonus, 0.0f));
    CombatBonusFields f;
    f.bonus[static_cast<size_t>(ModList::Damage)] = 0.1f;
    h.abilities.specials[0].fields = f;
    h.abilities.objects[0].apply_self_on_creation = true;
    h.abilities.objects[0].unique_ground_type = 40;
    h.units.units[h.plain].object_type = 40;
    h.add(2, h.plain, 0, {500, 0, 0});
    CHECK(h.apply(1, 1) && h.combat().modifier(1, ModList::Damage) == 0.1f && h.combat().modifier(2, ModList::Damage) == 0.0f);
}

void test_enhance_defense() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::EnhanceDefense, 0.0f);
    s.fields = EnhanceDefenseFields{0.25f, true};
    FakeClassHost h(s);
    h.add(2, h.plain, 2, {0, 0, 0});
    h.add(3, h.plain, 1, {0, 0, 0});
    CHECK(h.apply(1, 1) && h.special(1).aura && !h.special(1).applied);
    const auto defense = [&h](ObjectId id) { return h.combat().modifier(id, ModList::Defense); };
    CHECK(defense(1) == 0.25f && defense(2) == 0.25f && defense(3) == 0.0f);
    h.remove(1);  // the entries stay, and a second apply adds none
    CHECK(h.apply(1, 1) && defense(1) == 0.25f && h.count(AbilityEventKind::EffectOn) == 1);

    s.fields = EnhanceDefenseFields{0.25f, false};
    FakeClassHost neutral(s);  // a neutral owner: the battle's defender, or nobody
    neutral.add(2, neutral.plain, 1, {0, 0, 0});
    neutral.app.defense_player = [](int32_t) { return -1; };
    CHECK(neutral.apply(1, 1) && !neutral.special(1).aura);
    neutral.app.defense_player = [](int32_t) { return 1; };
    CHECK(neutral.apply(1, 1) && neutral.combat().modifier(2, ModList::Defense) == 0.25f);
    CHECK(neutral.combat().modifier(1, ModList::Defense) == 0.0f);
}

void test_battlefield_modifier() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::BattlefieldModifier, 0.0f);
    s.stacking_category = 2;
    BattlefieldModifierFields f;
    f.fow_reveal = 1.5f;
    f.stealth_duration = 1.25f;
    f.base_shield_upgrade = f.special_weapons = f.all_allies = true;
    s.fields = f;
    CHECK(battlefield_modifier_reach(s) == ModifierReach::Allies);
    FakeClassHost h(s);
    std::vector<int32_t> revealed, hidden;
    h.app.fow_reveal_add = [&](int32_t p, int32_t category, uint64_t, float m) {
        CHECK(category == 2 && m == 1.5f);
        revealed.push_back(p);
    };
    h.app.fow_reveal_remove = [&](int32_t p, uint64_t) { hidden.push_back(p); };
    CHECK(h.apply(1, 1) && (revealed == std::vector<int32_t>{0, 2}));
    // the multiplier lists of every covered player, then the gates
    const auto entry = [&h](size_t i, int32_t player, uint8_t list, float value) {
        const PlayerEntry& e = h.player_lists[i];
        return e.player == player && e.list == list && e.value == value && e.source == 1;
    };
    const auto stealth = static_cast<uint8_t>(PlayerList::StealthDuration), gate = static_cast<uint8_t>(PlayerGate::SpecialWeapons);
    CHECK(h.player_lists.size() == 4);
    CHECK(entry(0, 0, stealth, 0.25f) && entry(1, 2, stealth, 0.25f) && entry(2, 0, gate, 1.0f) && entry(3, 2, gate, 1.0f));
    CHECK(h.combat().base_shield_upgraded(0) && h.combat().base_shield_upgraded(2) && !h.combat().base_shield_upgraded(1));
    h.remove(1);
    CHECK(h.player_lists.empty() && hidden.size() == 3 && !h.combat().base_shield_upgraded(0));

    f.reverse = true;  // Reverse_Application_Logic: the remove gives the entries, the apply takes them
    h.abilities.specials[0].fields = f;
    CHECK(battlefield_modifier_reach(h.abilities.specials[0]) == ModifierReach::None);
    CHECK(h.apply(1, 1) && h.player_lists.empty());
    h.remove(1);
    CHECK(h.player_lists.size() == 4 && h.combat().base_shield_upgraded(0));
    CHECK(battlefield_modifier_reach(class_test_special(SpecialClass::CombatBonus, 0.0f)) == ModifierReach::None);
}

void test_player_auras() {
    FakeClassHost power(class_test_special(SpecialClass::BasePower, 0.0f));
    CHECK(power.apply(1, 1) && power.combat().has_base_power(0) && power.combat().has_base_power(2) && !power.combat().has_base_power(1));
    power.remove(1);
    CHECK(!power.combat().has_base_power(0) && !power.combat().has_base_power(2));

    SpecialAbilityDesc s = class_test_special(SpecialClass::Weatherproof, 0.0f);
    s.fields = WeatherproofFields{true};
    FakeClassHost weather(s);
    weather.sources.push_back(SourceEntry{0, 9, 5u, kSourceInterdict});  // another object's entry stays
    CHECK(weather.apply(1, 1) && weather.sources.size() == 3);
    CHECK(weather.sources[1].player == 0 && weather.sources[2].player == 2 && weather.sources[2].kind == kSourceWeatherproof);
    weather.remove(1);
    CHECK(weather.sources.size() == 1 && weather.sources[0].source == 9);

    FakeClassHost retreat(class_test_special(SpecialClass::RetreatPrevention, 0.0f));
    CHECK(retreat.apply(1, 1) && retreat.sources.size() == 1 && retreat.sources[0].player == 1);
    CHECK(retreat.sources[0].kind == kSourceRetreatPrevention && retreat.sources[0].source == 1);
    retreat.remove(1);
    CHECK(retreat.sources.empty());

    s = class_test_special(SpecialClass::EnableAbility, 0.0f);
    s.fields = EnableAbilityFields{77u, true};
    FakeClassHost enable(s);
    CHECK(enable.apply(1, 1));
    enable.remove(1);
    CHECK((enable.enabled == std::vector<std::pair<int32_t, bool>>{{0, true}, {2, true}, {0, false}, {2, false}}));
}

void test_upgrades() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::GarrisonUpgrade, 0.0f);
    s.fields = GarrisonUpgradeFields{{4, 4, 9}, false};
    FakeClassHost garrison(s);
    garrison.cfg.skirmish = false;
    std::vector<std::pair<int32_t, bool>> calls;
    garrison.app.garrison_types = [&](int32_t p, const std::vector<int32_t>& types, bool add) {
        CHECK(types.size() == 3);
        calls.emplace_back(p, add);
    };
    CHECK(garrison.apply(1, 1) && calls.empty());  // only in a skirmish
    garrison.remove(1);
    garrison.cfg.skirmish = true;
    CHECK(garrison.apply(1, 1));
    garrison.remove(1);
    CHECK((calls == std::vector<std::pair<int32_t, bool>>{{0, true}, {0, false}}));

    s = class_test_special(SpecialClass::WeaponSwap, 0.0f);
    s.fields = WeaponSwapFields{1};
    FakeClassHost swap(s);
    swap.add(2, swap.plain, 0, {0, 0, 0});
    CHECK(swap.apply(1, 1) && swap.combat().weapon_index(1) == 1 && swap.combat().weapon_index(2) == 0);
    swap.obj(1)->combat_unit = 0;  // a team: its members
    swap.obj(1)->members = {2};
    CHECK(swap.apply(1, 1) && swap.combat().weapon_index(2) == 1);
}

void test_starbase_upgrade() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::StarbaseUpgrade, 0.0f);
    FakeClassHost h;
    const uint32_t upgrade = h.add_type(class_test_unit("Upgrade", 10.0f), kHunt, s);
    combat::UnitDesc sd = class_test_unit("Station", 5000.0f);
    sd.repairs_hardpoints = true;
    const uint32_t station = h.add_type(sd);
    h.start(GameMode::Space);
    h.add(1, upgrade, 0, {0, 0, 0});
    h.add(2, station, 1, {0, 0, 0});
    h.add(3, station, 0, {700, 0, 0});
    CHECK(h.apply(1, 1));
    h.tick(1);
    // the owner's own station, then the upgrade object goes; once
    CHECK(h.spawns.size() == 1 && h.spawns[0].purpose == SpawnPurpose::StationUpgrade && h.spawns[0].source == 3 && h.spawns[0].target == 1);
    CHECK(h.count(AbilityEventKind::RemoveSilently) == 1 && h.special(1).target == 3);
    h.tick(1);
    CHECK(h.spawns.size() == 1 && h.count(AbilityEventKind::RemoveSilently) == 1);

    h.app.upgrade_container = [](ObjectId) { return kNoObject; };  // no station: the object still goes
    CHECK(h.apply(1, 1));
    h.tick(1);
    CHECK(h.spawns.size() == 1 && h.count(AbilityEventKind::RemoveSilently) == 2);
}

void test_find_weakness() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::FindWeakness, 0.0f);
    s.fields = FindWeaknessFields{0.5f};
    FakeClassHost h;
    const uint32_t user = h.add_type(class_test_unit("User", 1000.0f), kHunt, s);
    combat::UnitDesc d = class_test_unit("Weak", 1000.0f);
    d.type_damage = 10.0f;
    const uint32_t weak = h.add_type(d);
    d.name = "Strong";
    d.type_damage = 20.0f;
    const uint32_t strong = h.add_type(d);
    h.start(GameMode::Space);
    h.add(1, user, 0, {0, 0, 0});
    h.add(2, weak, 1, {0, 0, 0});
    h.add(3, strong, 1, {0, 0, 0});
    h.add(4, strong, 1, {0, 0, 0});
    h.add(5, strong, 0, {0, 0, 0});
    CHECK(h.apply(1, 1));
    h.tick(1);
    CHECK(h.special(1).target == 3 && h.combat().modifier(3, ModList::Defense) == -0.5f);  // the first of the strongest enemies
    h.tick(1);
    CHECK(h.count(AbilityEventKind::EffectOn) == 1);  // the mark holds while its object lives
    h.combat().set_health(3, 0.0f);
    h.combat().remove_unit(3);
    h.tick(1);
    CHECK(h.special(1).target == 4 && h.combat().modifier(4, ModList::Defense) == -0.5f);
    h.remove(1);
    CHECK(h.combat().modifier(4, ModList::Defense) == 0.0f);
}

void test_force_healing() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::ForceHealing, 0.0f);
    s.look.target_particle_effect = "Glow";
    s.fields = ForceHealingFields{100.0f, 0.1f, 5.0f, 1.0f, false};  // every 30 frames
    FakeClassHost h(s);
    h.add(2, h.plain, 0, {50, 0, 0});
    h.add(3, h.plain, 2, {60, 0, 0});
    h.add(4, h.plain, 0, {150, 0, 0});
    h.add(5, h.plain, 1, {50, 0, 0});
    combat::CombatSystem& cs = h.combat();
    const auto hurt = [&cs](float health) { for (ObjectId u = 2; u <= 5; ++u) cs.set_health(u, health); };
    hurt(500.0f);
    CHECK(h.apply(1, 1));
    h.tick(1);
    CHECK(cs.health(2) == 605.0f && cs.health(3) == 605.0f && cs.health(4) == 500.0f && cs.health(5) == 500.0f);
    CHECK((h.visuals == std::vector<ObjectId>{2, 3}));
    for (int i = 0; i < 29; ++i) h.tick(1);
    CHECK(cs.health(2) == 605.0f);
    h.tick(1);
    CHECK(cs.health(2) == 710.0f);
    cs.set_health(2, 950.0f);  // never past the maximum
    h.obj(1)->heal_due = 0;
    h.tick(1);
    CHECK(cs.health(2) == 1000.0f);

    h.abilities.specials[0].fields = ForceHealingFields{100.0f, 0.1f, 0.0f, 1.0f, true};  // Single_Target_Heal: the lowest
    hurt(500.0f);
    cs.set_health(3, 400.0f);
    h.obj(1)->heal_due = 0;
    h.tick(1);
    CHECK(cs.health(2) == 500.0f && cs.health(3) == 500.0f);

    h.abilities.specials[0].fields = ForceHealingFields{100.0f, 0.0f, -30.0f, 1.0f, false};  // a harm pass
    hurt(500.0f);
    h.obj(1)->heal_due = 0;
    h.tick(1);
    CHECK(cs.health(5) == 470.0f && cs.health(2) == 500.0f && cs.health(4) == 500.0f);

    h.abilities.specials[0].fields = ForceHealingFields{0.0f, 0.2f, 0.0f, 1.0f, false};  // no range: the user itself
    cs.set_health(1, 100.0f);
    h.obj(1)->heal_due = 0;
    h.tick(1);
    CHECK(cs.health(1) == 300.0f && cs.health(2) == 500.0f);
}

}  // namespace

void test_automatic_classes() {
    test_combat_bonus();
    test_combat_bonus_self_and_unique();
    test_enhance_defense();
    test_battlefield_modifier();
    test_player_auras();
    test_upgrades();
    test_starbase_upgrade();
    test_find_weakness();
    test_force_healing();
}
