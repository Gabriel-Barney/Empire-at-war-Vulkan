// The classes that act on a chosen target with the user's own weapons, tools or money, on a fake host.
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/support.hpp"
#include "classes/blast.hpp"
#include "classes/cable.hpp"
#include "classes/corrupt_systems.hpp"
#include "classes/flame_thrower.hpp"
#include "classes/leech_shields.hpp"
#include "classes/shield_flare.hpp"
#include "classes/super_laser.hpp"
#include "classes/team_action.hpp"
#include "classes/vehicle_thief.hpp"
#include "fake_class_host.hpp"

using namespace alamo;
using namespace alamo::tactical;
using namespace alamo::tactical::abilities;

namespace {

// Object 2, an enemy with 100 shield points at (100, 0, 0).
void add_shielded(FakeClassHost& h) {
    h.units.units[h.plain].shield_points = 100.0f;
    h.add(2, h.plain, 1, {100, 0, 0});
}

void test_super_laser() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::SuperLaser, 200.0f);
    s.fields = SuperLaserFields{.damage_per_frame = 5.0f, .fire_frame = 2, .fire_delay_secs = 0.1f, .face_target = true,
                                .turn_rate = 30.0f, .firing_cone = 10.0f, .continuation_secs = 0.1f};
    FakeClassHost h(s, kSuperLaser);
    h.give_clips(30, -1);
    h.abilities.objects[0].countdown = true;
    h.abilities.objects[0].unit_abilities[0].expiration_seconds = 0.5f;
    h.add(2, h.plain, 1, {0, 100, 0});  // 90 degrees to the left
    // an ordinary user: the clip at once, fire at its second frame but not before Fire_Delay
    CHECK(h.apply(1, 2) && h.obj(1)->active[kSuperLaser] && h.plays.size() == 1 && h.special(1).phase == 1);
    h.ticks(1, 2);
    CHECK(h.combat().health(2) == 1000.0f);
    h.tick(1);
    CHECK(h.combat().health(2) == 995.0f && h.special(1).phase == 2);
    h.tick(1);
    h.combat().kill_unit(2, 1, combat::kKindNormal, h.frame);
    h.ticks(1, 3);
    CHECK(h.special(1).applied && h.special(1).frames >= 0);  // the beam runs on
    h.tick(1);
    CHECK(!h.special(1).applied && !h.obj(1)->active[kSuperLaser] && h.obj(1)->cd.recharging(kSuperLaser));

    // a tactical super weapon turns 30 degrees a frame and starts its clip inside the cone
    h.abilities.objects[0].tactical_super_weapon = true;
    h.add(3, h.plain, 1, {0, 100, 0});
    h.plays.clear();
    CHECK(h.apply(1, 3) && h.plays.empty() && h.special(1).phase == 0);
    h.ticks(1, 2);
    CHECK(h.plays.empty() && std::abs(h.combat().facing(1).x - 0.5f) < 1e-5f);
    h.tick(1);
    CHECK(h.plays.size() == 1 && h.special(1).phase == 1);
    h.combat().set_position(3, {0, 900, 0});
    h.tick(1);
    CHECK(!h.special(1).applied);  // out of range
}

void test_leech_shields() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::LeechShields, 200.0f);
    s.fields = LeechShieldsFields{1.0f, 300.0f, 0.5f};
    FakeClassHost h(s, kLeechShields);
    add_shielded(h);
    h.able = false;
    CHECK(!h.apply(1, 2));
    h.able = true;
    CHECK(h.apply(1, 2) && h.obj(1)->active[kLeechShields] && h.combat().modifier(1, combat::ModList::Damage) == 0.5f);
    h.tick(1);
    CHECK(h.combat().shield(2) == 90.0f);
    h.able = false;
    h.tick(1);
    CHECK(!h.special(1).applied && h.combat().shield(2) == 90.0f && h.combat().modifier(1, combat::ModList::Damage) == 0.0f);
    h.able = true;
    CHECK(h.apply(1, 2));
    h.ticks(1, 9);
    CHECK(h.combat().shield(2) == 0.0f && !h.special(1).applied);  // drained before the second is over
}

void test_corrupt_systems() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::CorruptSystems, 200.0f);
    s.fields = CorruptSystemsFields{0.2f, 300.0f, 12.0f};
    FakeClassHost h(s, kCorruptSystems);
    add_shielded(h);
    float radius = 0.0f;
    CHECK(!corrupted_inaccuracy(h, 2, radius));
    CHECK(h.accepts(1, kNoObject) && !h.apply(1, kNoObject) && h.apply(1, 2) && h.obj(2)->corrupted && h.count(AbilityEventKind::StopOrder) == 1);
    CHECK(corrupted_inaccuracy(h, 2, radius) && radius == 12.0f && !corrupted_inaccuracy(h, 1, radius));
    h.ticks(1, 5);
    CHECK(h.special(1).applied && h.combat().shield(2) == 50.0f);
    CHECK(h.apply(1, 2) && h.count(AbilityEventKind::StopOrder) == 1);  // already corrupted: no stop
    h.ticks(1, 6);
    CHECK(!h.special(1).applied && !h.obj(2)->corrupted);
}

void test_blast() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::Blast, 200.0f);
    s.fields = BlastFields{0.1f, 3.0f};
    FakeClassHost h;
    combat::HardpointDesc special;
    special.kind = combat::HardpointKind::WeaponSpecial;
    special.health = 100.0f;
    special.destroyable = special.targetable = true;
    special.blast_projectile = 7;
    combat::HardpointDesc laser;
    laser.kind = combat::HardpointKind::WeaponLaser;
    laser.health = 100.0f;
    h.units.hardpoints = {special, laser};
    combat::UnitDesc u = class_test_unit("User", 1000.0f);
    u.hardpoints = {0, 1};
    const uint32_t type = h.add_type(u, kBlast, s);
    h.start(combat::GameMode::Space);
    h.add(1, type, 0, {0, 0, 0});
    int32_t projectile = 0;
    float scale = 1.0f;
    const auto fires = [&](const combat::HardpointDesc* hp) { return blast_fire_gate(h, *h.obj(1), hp, projectile, scale); };
    CHECK(fires(&laser) && fires(nullptr) && blast_counter(h, *h.obj(1)) == 0);
    CHECK(h.accepts(1, 1) && h.apply(1, kNoObject) && blast_counter(h, *h.obj(1)) == 3 && (h.combat().flags(1) & combat::kUnitIncognito));
    CHECK(!fires(&special) && !fires(nullptr));
    h.ticks(1, 3);
    CHECK(blast_counter(h, *h.obj(1)) == -1 && !fires(&laser) && !fires(nullptr) && fires(&special) && projectile == 7 && scale == 3.0f);
    blast_shot_fired(h, *h.obj(1), &laser, h.frame);
    CHECK(h.special(1).applied);
    blast_shot_fired(h, *h.obj(1), &special, h.frame);
    CHECK(!h.special(1).applied && fires(&laser));
    CHECK(h.apply(1, kNoObject));
    combat::DamageRequest hit;
    hit.victim = 1;
    hit.hardpoint = 0;
    hit.amount = 1000.0f;
    hit.kind = combat::kKindNormal;
    h.combat().take_damage(hit, h.frame);
    h.ticks(1, 3);
    CHECK(!h.special(1).applied);  // charged with nothing to fire
}

// Hack and Repair: the team member that can does it.
void test_team_action() {
    for (const bool hack : {true, false}) {
        SpecialAbilityDesc s = class_test_special(hack ? SpecialClass::Hack : SpecialClass::Repair, 200.0f);
        s.fields = TeamActionFields{42};
        s.look.target_particle_effect = "Sparks";
        FakeClassHost h(s, hack ? kTargetedHack : kTargetedRepair);
        h.give_clips(12, -1);
        h.abilities.objects[h.plain].object_type = 42;
        h.add(2, h.plain, hack ? 1 : 0, {100, 0, 0});
        h.add(3, h.plain, 0, {0, 0, 0});
        h.add(4, h.plain, 0, {0, 0, 0});
        AbilityObject& team = *h.obj(4);
        team.is_container = 1;
        team.members = {1, 3};
        CHECK(acting_member(h, *h.obj(1), h.desc(h.special(1))) == 1);  // not in the team
        h.obj(1)->container = 4;
        CHECK(acting_member(h, *h.obj(1), h.desc(h.special(1))) == 3);
        h.combat().set_health(2, 400.0f);
        CHECK(h.accepts(1, 2) && h.accepts(1, 3) == !hack && h.apply(1, 2) && h.visuals.size() == 1);
        CHECK(h.plays.size() == 1 && h.plays[0].id == 3 && h.plays[0].type == (hack ? 0x5a : 0x5b));
        h.ticks(1, 9);
        CHECK(h.special(1).applied && h.obj(2)->owner == (hack ? 1 : 0) && h.combat().health(2) == 400.0f);
        h.tick(1);
        CHECK(!h.special(1).applied && h.obj(2)->owner == 0 && h.combat().owner(2) == 0 && h.combat().health(2) == (hack ? 400.0f : 1000.0f));
        CHECK(h.events[h.events.size() - 2].kind == AbilityEventKind::StopOrder && h.events[h.events.size() - 2].id == 4);  // the team
    }
}

void test_tactical_bribe() {
    FakeClassHost h(class_test_special(SpecialClass::TacticalBribe, 200.0f), kTacticalBribe);
    float purse = 100.0f;
    h.app.pay_credits = [&purse](int32_t, float cost) {
        if (cost > purse) return false;
        purse -= cost;
        return true;
    };
    h.abilities.objects[0].bribe_modifier_uncorrupted = 2.0f;
    AbilityObjectDesc& victim = h.abilities.objects[h.plain];
    h.add(2, h.plain, 1, {100, 0, 0});
    const auto cost = [&h](ObjectId target) { return class_rules(SpecialClass::TacticalBribe)->credits(h, *h.obj(1), target); };
    victim.tactical_bribe_cost = 1;
    CHECK(cost(2) == 0.0f && !h.accepts(1, 2) && !h.accepts(1, 1));
    victim.tactical_bribe_cost = 60;
    victim.named_hero = true;
    CHECK(!h.accepts(1, 2));
    victim.named_hero = false;
    CHECK(cost(2) == 120.0f && h.accepts(1, 2));
    CHECK(h.apply(1, 2) && h.events.back().kind == AbilityEventKind::BribeRefused && h.obj(2)->owner == 1 && purse == 100.0f);
    victim.tactical_bribe_cost = 30;
    h.obj(2)->stealthed = 1;
    CHECK(h.apply(1, 2) && purse == 40.0f && h.obj(2)->owner == 0 && h.obj(2)->bribed && !h.obj(2)->stealthed);
    CHECK(!h.special(1).applied && h.count(AbilityEventKind::StopOrder) == 3 && h.visuals.size() == 1 && h.obj(1)->cd.recharging(kTacticalBribe));
    CHECK(!h.accepts(1, 2));  // no enemy any more
}

void test_vehicle_thief() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::VehicleThief, 200.0f);
    s.min_range = 20.0f;
    s.fields = VehicleThiefFields{0.0f};
    FakeClassHost h(s, kCaptureVehicle);
    h.add(2, h.plain, 1, {100, 0, 0});
    const uint64_t draws = h.stream.draws();
    CHECK(!h.apply(1, 2) && h.stream.draws() == draws + 1);  // the chance
    h.abilities.specials[0].fields = VehicleThiefFields{1.0f};
    h.combat().set_position(2, {24, 0, 0});
    CHECK(!h.apply(1, 2) && h.stream.draws() == draws + 1);  // 19 to its edge
    h.combat().set_position(2, {100, 0, 0});
    CHECK(h.apply(1, 2) && !h.special(1).applied && h.alive_unit(2) && h.obj(1)->active[kCaptureVehicle]);
    CHECK(h.spawns.size() == 1 && h.spawns[0].purpose == SpawnPurpose::CaptureVariant && h.spawns[0].target == 2 && h.spawns[0].owner == 1);
}

void test_maximum_firepower() {
    FakeClassHost h(class_test_special(SpecialClass::MaximumFirepower, 200.0f), kMaximumFirepower);
    h.abilities.objects[0].countdown = true;
    h.abilities.objects[0].unit_abilities[0].expiration_seconds = 0.1f;
    h.add(2, h.plain, 1, {900, 0, 0});  // any distance
    CHECK(h.apply(1, 2) && h.obj(1)->active[kMaximumFirepower] && h.combat().ordered_target(1) == 2);
    h.combat().set_flag(1, combat::kUnitIncognito, true);
    h.tick(1);
    CHECK(h.special(1).applied);
    h.obj(1)->cd.counter[kMaximumFirepower] = h.obj(1)->cd.maximum[kMaximumFirepower];
    h.tick(1);
    CHECK(!h.special(1).applied && !h.obj(1)->active[kMaximumFirepower] && !(h.combat().flags(1) & combat::kUnitIncognito));
    CHECK(h.apply(1, 2));
    h.combat().kill_unit(2, 1, combat::kKindNormal, h.frame);
    h.tick(1);
    CHECK(!h.special(1).applied);
}

void test_flame_thrower() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::FlameThrower, 200.0f);
    s.fields = FlameThrowerFields{100.0f, 90.0f, 0.1f, 0.2f, 0.1f, "p_flame"};
    FakeClassHost h(s, kFlameThrower);
    h.give_clips(12, -1);
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 1, {100, 50, 0});
    h.add(4, h.plain, 1, {0, 100, 0});
    CHECK(h.apply(1, 2));
    h.ticks(1, 2);
    CHECK(h.plays.empty() && h.combat().health(3) == 1000.0f);
    h.tick(1);  // 100 over 0.1 s x 30: 33.3 a frame; the target from after the damage delay on
    CHECK(h.plays.size() == 1 && h.plays[0].type == 0x2d && h.combat().health(3) < 970.0f && h.combat().health(2) == 1000.0f);
    CHECK(spent_flame_emitter(h, *h.obj(1)).empty());
    h.ticks(1, 5);
    CHECK(!h.special(1).applied && h.plays.size() == 1 && h.combat().health(4) == 1000.0f);  // outside the cone
    CHECK(h.combat().health(2) < 1000.0f && h.combat().health(3) < h.combat().health(2) && spent_flame_emitter(h, *h.obj(1)) == "p_flame");
}

void test_shield_flare() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::ShieldFlare, 0.0f);
    s.fields = ShieldFlareFields{0.1f, 150.0f, 200.0f};
    FakeClassHost h(s, kShieldFlare);
    h.units.units[0].shield_points = 100.0f;
    h.combat().set_shield(1, 50.0f);
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 1, {160, 0, 0});
    CHECK(h.accepts(1, kNoObject) && !h.accepts(1, 2) && h.apply(1, 1));
    h.ticks(1, 2);
    CHECK(h.special(1).applied && h.combat().health(2) == 1000.0f);
    h.tick(1);
    CHECK(!h.special(1).applied && h.combat().health(2) == 900.0f && h.combat().health(3) == 1000.0f && h.combat().shield(1) == 0.0f);
}

void test_cancel_special() {
    FakeClassHost h(class_test_special(SpecialClass::CancelSpecial, 1.0f), kHunt);
    h.add(2, h.plain, 1, {900, 0, 0});
    h.add(3, h.plain, 2, {0, 0, 0});
    CHECK(!h.accepts(1, 1) && !h.accepts(1, 3) && !h.apply(1, 3) && h.started.empty());
    CHECK(h.accepts(1, 2) && h.apply(1, 2) && h.apply(1, 2) && h.special(1).victims.size() == 1 && h.special(1).applied);
    CHECK(h.started[0] == std::pair(ObjectId{2}, UnitBehavior::AbilitiesDisabled) && h.ended.empty());
    h.remove(1);
    CHECK(h.ended.size() == 1 && h.ended[0] == h.started[0] && h.special(1).victims.empty());
}

void test_cable() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::Cable, 200.0f);
    s.fields = CableFields{2.0f, 3.0f, 80.0f};
    FakeClassHost h(s, kCableAttack);
    bool circling = true, walking = true;
    int stops = 0;
    h.app.circling = [&circling](ObjectId) { return circling; };
    h.app.moving = [&walking](ObjectId id) { return id != 1 && walking; };
    h.app.cable_stop_circling = [&stops](ObjectId) { ++stops; };
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 1, {100, 0, 0});
    CHECK(h.apply(1, 2) && h.special(1).phase == 3 && h.obj(1)->cd.recharging(kCableAttack));
    circling = false;
    h.tick(1);
    CHECK(!h.special(1).applied && stops == 0);
    circling = true;
    CHECK(h.apply(1, 2));
    h.ticks(1, 5);
    CHECK(h.special(1).phase == 4 && stops == 1);
    h.ticks(1, 31);  // still walking: it trips
    CHECK(!h.alive_unit(2) && !h.special(1).applied);
    walking = false;
    CHECK(h.apply(1, 3));
    h.ticks(1, 5 + 31);
    CHECK(h.special(1).phase == 5 && h.special(1).counter == 80 && h.obj(3)->cable_holds == 1 && h.obj(3)->immobilize == 1);
    h.ticks(1, 80);
    CHECK(!h.special(1).applied && h.obj(3)->cable_holds == 0 && h.obj(3)->immobilize == 0);
}

}  // namespace

void test_weapon_classes() {
    test_super_laser();
    test_leech_shields();
    test_corrupt_systems();
    test_blast();
    test_team_action();
    test_tactical_bribe();
    test_vehicle_thief();
    test_maximum_firepower();
    test_flame_thrower();
    test_shield_flare();
    test_cancel_special();
    test_cable();
}
