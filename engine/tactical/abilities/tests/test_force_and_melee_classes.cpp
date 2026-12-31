// The Force classes, the waves and the melee classes on a fake host.
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/support.hpp"
#include "classes/arc_sweep.hpp"
#include "classes/drain_life.hpp"
#include "classes/eat_attack.hpp"
#include "classes/force_confuse.hpp"
#include "classes/force_lightning.hpp"
#include "classes/force_whirlwind.hpp"
#include "classes/generic_attack.hpp"
#include "classes/grip.hpp"
#include "classes/stun_wave.hpp"
#include "fake_class_host.hpp"

using namespace alamo;
using namespace alamo::tactical;
using namespace alamo::tactical::abilities;

namespace {

// Ramp 30 frames, then D = 2 % of 1000 + 10 every 0.5 s.
void test_earthquake() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::Earthquake, 200.0f);
    s.fields = GripFields{1.0f, 10.0f, 0.02f, 0.5f};
    FakeClassHost h(s, kForceTelekinesis);
    h.units.units[h.plain].earthquake_target = true;
    h.cfg.earthquake_transition_time = 0.99f;
    h.give_clips(12, -1);
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 1, {900, 0, 0});
    h.obj(1)->stealthed = 1;
    CHECK(special_service_interval(SpecialClass::Earthquake, 30) == 3);
    CHECK(h.accepts(1, 2) && !h.apply(1, 3) && !h.special(1).applied);  // out of Activation_Max_Range
    CHECK(h.apply(1, 2) && h.special(1).value == 30.0f && !h.obj(1)->stealthed);
    CHECK(h.obj(1)->anim_type == 0x25 && h.anim_busy(*h.obj(1), h.frame + 1));
    CHECK(!h.accepts(1, 2) && !h.obj(1)->cd.recharging(kForceTelekinesis));  // held already; no recharge of its own
    h.ticks(1, 30);  // the ramp ends: the next damage time is this frame
    CHECK(h.special(1).phase == 2 && h.combat().health(2) == 1000.0f);
    h.tick(1);
    CHECK(h.combat().health(2) == 970.0f);
    h.ticks(1, 15);
    CHECK(h.combat().health(2) == 940.0f);
    h.combat().set_position(2, {900, 0, 0});  // left the range: the release clip refuses the next apply
    h.tick(1);
    CHECK(!h.special(1).applied && h.obj(1)->anim_type == 0x27);
    h.combat().set_position(2, {100, 0, 0});
    ++h.frame;
    CHECK(!h.apply(1, 2));
    h.frame += 20;
    CHECK(h.apply(1, 2));
}

void test_telekinesis() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::Telekinesis, 200.0f);
    s.fields = GripFields{1.0f, 10.0f, 0.0f, 0.5f};
    FakeClassHost h(s, kForceTelekinesis);
    h.units.units[h.plain].telekinesis_target = true;
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.obj(1)->desc, 0, {50, 0, 0});  // a second user
    CHECK(h.apply(1, 2) && h.obj(1)->cd.recharging(kForceTelekinesis));
    CHECK(h.accepts(3, 2) && !h.apply(3, 2));  // the apply, not the accept, refuses a held target
    CHECK(h.apply(1, 2));                      // its own effect is removed first
    h.abilities.specials[0].fields = GripFields{0.0f, 10.0f, 0.0f, 0.5f};
    h.remove(1);
    const uint64_t draws = h.stream.draws();
    CHECK(!h.apply(1, 2) && h.stream.draws() == draws + 1);  // a chance of 0 still draws
}

void test_force_lightning() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::ForceLightning, 200.0f);
    s.fields = ForceLightningFields{{2, 50.0f}};
    s.look.target_particle_effect = "Bolt";
    FakeClassHost h(s, kForceLightning);
    h.give_clips(12, -1);
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 0, {110, 0, 0});  // the user's own
    h.add(4, h.plain, 1, {110, 0, 0});
    h.add(5, h.plain, 1, {120, 0, 0});  // past the maximum of 2
    CHECK(h.apply(1, 2) && (h.special(1).victims == std::vector<ObjectId>{2, 4}) && !h.special(1).applied);
    CHECK(!h.alive_unit(2) && h.alive_unit(3) && !h.alive_unit(4) && h.alive_unit(5));
    CHECK((h.visuals == std::vector<ObjectId>{2}) && h.obj(1)->cd.recharging(kForceLightning));
    ++h.frame;
    CHECK(h.anim_busy(*h.obj(1), h.frame) && !h.apply(1, 5));  // the cast lasts the clip
    h.frame += 12;
    CHECK(h.apply(1, 5) && !h.alive_unit(5));
}

void test_drain_life() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::DrainLife, 200.0f);
    s.fields = DrainLifeFields{{2, 150.0f}, 300.0f, 1.0f, true, 0.0f};
    FakeClassHost h(s, kDrainLife);
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 1, {120, 0, 0});
    h.combat().set_health(1, 500.0f);
    CHECK(h.apply(1, 2) && h.events[0].kind == AbilityEventKind::StopOrder && h.events[0].value == kStopHold);
    h.tick(1);  // 10 of each victim, and to the user
    CHECK(h.combat().health(2) == 990.0f && h.combat().health(3) == 990.0f && h.combat().health(1) == 520.0f);
    h.ticks(1, 28);
    CHECK(h.special(1).applied);
    h.tick(1);
    CHECK(!h.special(1).applied && h.combat().health(2) == 700.0f);

    // the charging variant: no victim outside Drain_Radius
    h.abilities.specials[0].fields = DrainLifeFields{{1, 110.0f}, 300.0f, 1.0f, false, 2.0f};
    CHECK(!h.apply(1, 3) && h.apply(1, 2));
    h.combat().set_position(2, {115, 0, 0});
    h.tick(1);
    CHECK(!h.special(1).applied && h.combat().health(2) == 700.0f);
}

// Three rings of 30: the victims at 50 and 80 are struck once each.
void test_waves() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::ForceWhirlwind, 200.0f);
    ForceWhirlwindFields ww{{90.0f, 0.1f}, 45.0f, {}};
    s.fields = ww;
    FakeClassHost h(s, kForceWhirlwind);
    h.give_clips(12, -1);
    h.add(2, h.plain, 1, {50, 0, 0});
    h.add(3, h.plain, 1, {80, 0, 0});
    h.add(4, h.plain, 0, {20, 0, 0});
    h.add(5, h.plain, 1, {120, 0, 0});
    const auto health = [&h](ObjectId id) { return h.combat().health(id); };
    CHECK(h.accepts(1, kNoObject) && h.apply(1, kNoObject) && h.special(1).radius == 60.0f && health(2) == 1000.0f);
    CHECK(h.apply(1, kNoObject) && h.special(1).radius == 60.0f);  // a running wave: true, nothing new
    h.tick(1);
    CHECK(health(2) == 955.0f && health(3) == 1000.0f && h.plays.size() == 1 && h.plays[0].id == 2 && h.plays[0].type == 0x1f);
    h.tick(1);
    CHECK(health(2) == 955.0f && health(3) == 955.0f && health(4) == 1000.0f && health(5) == 1000.0f && !h.special(1).applied);

    // an auto-use rolls the curve at the victim count, 2 here
    h.direct = false;
    ww.chance.curve.set({{0.0f, 1.0f}, {2.0f, 0.0f}});
    h.abilities.specials[0].fields = ww;
    CHECK(!h.apply(1, 2));
    ww.chance.curve.set({{0.0f, 0.0f}, {2.0f, 1.0f}});
    h.abilities.specials[0].fields = ww;
    CHECK(h.apply(1, 2));
    h.remove(1);
    h.combat().set_position(1, {900, 0, 0});  // out of Activation_Max_Range; a direct order asks neither
    CHECK(!h.apply(1, 2));
    h.direct = true;
    CHECK(h.apply(1, 2));
}

void test_stun_and_confuse() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::StunWave, 200.0f);
    s.fields = StunWaveFields{{100.0f, 0.0f}, 2.0f};  // no travel time: the whole range at once
    s.look.stunned_effect = "Stars";
    FakeClassHost h(s, kStun);
    h.add(2, h.plain, 1, {50, 0, 0});
    CHECK(h.apply(1, 1) && !h.special(1).applied && h.combat().stunned(2, h.frame) && (h.visuals == std::vector<ObjectId>{2}));
    CHECK(h.obj(1)->cd.recharging(kStun));

    s = class_test_special(SpecialClass::ForceConfuse, 200.0f);
    s.fields = ForceConfuseFields{{100.0f, 0.0f}, 4.0f};
    FakeClassHost c(s, kForceConfuse);
    c.add(2, c.plain, 1, {50, 0, 0});
    c.add(3, c.plain, 1, {150, 0, 0});
    CHECK(c.apply(1, 1) && c.started.size() == 1 && c.started[0] == std::pair(ObjectId{2}, UnitBehavior::Confuse) && c.obj(1)->cd.recharging(kForceConfuse));
}

MeleeFields blow(float amount) {
    MeleeFields m;
    m.attack_anim = "ATTACK";
    m.damage_amount = amount;
    return m;
}

void test_generic_attack() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::GenericAttack, 200.0f);
    s.fields = GenericAttackFields{blow(30.0f), 5};
    FakeClassHost h(s);
    h.give_clips(12, 40);  // ends at 10
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 1, {0, 100, 0});
    CHECK(!h.apply(1, 3));  // not within 5 degrees of the facing
    CHECK(h.apply(1, 2) && h.obj(1)->anim_type == 40);
    CHECK(!h.apply(1, 2));  // its own clip runs
    h.ticks(1, 4);
    CHECK(h.combat().health(2) == 1000.0f);
    h.tick(1);
    CHECK(h.combat().health(2) == 970.0f && h.special(1).applied);
    h.ticks(1, 5);
    CHECK(!h.special(1).applied && h.combat().health(2) == 970.0f);

    h.frame += 20;
    CHECK(h.apply(1, 2));
    h.obj(1)->anim_type = -1;  // another clip took its place: no blow, the default idle
    const size_t plays = h.plays.size();
    h.tick(1);
    CHECK(!h.special(1).applied && h.plays.size() == plays + 1 && h.plays.back().type == kAbilityPlayDefaultIdle);

    GenericAttackFields never{blow(30.0f), 5};
    never.attack.chance = 0.0f;
    h.abilities.specials[0].fields = never;
    const uint64_t draws = h.stream.draws();
    CHECK(!h.apply(1, 2) && h.stream.draws() == draws);  // a chance of 0 refuses without drawing
}

// 90 degrees in 0.1 s: three slices of 30 from -45, starting at frame 2; no clip, so the last slice ends it.
void test_arc_sweep() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::ArcSweep, 200.0f);
    ArcSweepFields f;
    f.attack = blow(50.0f);
    f.width = 90.0f;
    f.max_range = 100.0f;
    f.min_range = 10.0f;
    f.sweep_secs = 0.1f;
    f.first_damage_frame = 2;
    s.fields = f;
    FakeClassHost h(s);
    h.add(2, h.plain, 1, {60, -40, 0});  // -33.7 degrees
    h.add(3, h.plain, 1, {60, 40, 0});
    h.add(4, h.plain, 1, {60, 0, 0});
    h.add(5, h.plain, 1, {150, 0, 0});  // beyond Arc_Max_Range
    h.add(6, h.plain, 0, {60, 1, 0});
    const auto health = [&h](ObjectId id) { return h.combat().health(id); };
    CHECK(h.apply(1, 4) && h.special(1).radius == -45.0f && h.anim_busy(*h.obj(1), h.frame));
    h.tick(1);
    CHECK(health(2) == 1000.0f);
    h.tick(1);
    CHECK(health(2) == 950.0f && health(4) == 1000.0f);
    h.tick(1);
    CHECK(health(4) == 950.0f && health(3) == 1000.0f);
    h.tick(1);
    CHECK(health(3) == 950.0f && health(5) == 1000.0f && health(6) == 1000.0f);
    h.tick(1);
    CHECK(!h.special(1).applied && health(2) == 950.0f && health(3) == 950.0f && health(4) == 950.0f);

    f.right_to_left = true;
    h.abilities.specials[0].fields = f;
    CHECK(h.apply(1, 4) && h.special(1).radius == 45.0f);
    h.ticks(1, 2);
    CHECK(health(3) == 900.0f && health(2) == 950.0f);
}

void test_eat_attack() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::EatAttack, 200.0f);
    s.fields = EatAttackFields{blow(0.0f), "EATEN", 3, 6, 200.0f};
    FakeClassHost h(s);
    h.give_clips(12, 40);
    h.add(2, h.plain, 1, {0, 100, 0});  // no facing test
    h.combat().set_health(1, 500.0f);
    CHECK(h.apply(1, 2));
    ++h.frame;
    CHECK(h.anim_busy(*h.obj(1), h.frame));
    h.ticks(1, 2);  // frame 3: the grab
    CHECK(h.special(1).phase == 1 && h.events.back().kind == AbilityEventKind::StopOrder && h.events.back().id == 2);
    CHECK(h.plays.back().id == 2 && h.plays.back().loop && h.plays.back().type == 40);
    h.ticks(1, 3);
    CHECK(!h.alive_unit(2) && h.combat().health(1) == 700.0f && h.special(1).applied);
    h.ticks(1, 4);
    CHECK(!h.special(1).applied);
}

}  // namespace

void test_force_and_melee_classes() {
    test_earthquake();
    test_telekinesis();
    test_force_lightning();
    test_drain_life();
    test_waves();
    test_stun_and_confuse();
    test_generic_attack();
    test_arc_sweep();
    test_eat_attack();
}
