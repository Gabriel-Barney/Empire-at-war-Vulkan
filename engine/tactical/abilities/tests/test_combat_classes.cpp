// The beam, aimed-shot, stealth, defence and reveal classes, on a fake host.
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/support.hpp"
#include "classes/absorb_blaster.hpp"
#include "classes/aimed_shot.hpp"
#include "classes/energy_weapon.hpp"
#include "classes/force_sight.hpp"
#include "classes/laser_defense.hpp"
#include "classes/redirect_blaster.hpp"
#include "classes/sensor_jamming.hpp"
#include "classes/slowing_beam.hpp"
#include "classes/stealth.hpp"
#include "fake_class_host.hpp"

using namespace alamo;
using namespace alamo::tactical;
using namespace alamo::tactical::abilities;

namespace {

void test_tractor_beam() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::TractorBeam, 200.0f);
    s.fields = SlowingFields{0.25f, 0.0f};
    FakeClassHost h;
    h.cfg.corvette_category = 2;
    const uint32_t user = h.add_type(class_test_unit("User", 1000.0f), kTractorBeam, s);
    h.plain = h.add_type(class_test_unit("Plain", 1000.0f));
    const uint32_t corvette = h.add_type(class_test_unit("Corvette", 1000.0f));
    h.units.units[corvette].category_mask = 2;
    h.start(combat::GameMode::Space);
    h.add(1, user, 0, {0, 0, 0});
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, corvette, 1, {100, 0, 0});
    h.obj(2)->locomotor_busy = 1;
    CHECK(!h.accepts(1, kNoObject) && !h.accepts(1, 1) && !h.accepts(1, 2) && h.accepts(1, 3));
    h.obj(2)->locomotor_busy = 0;
    const auto slowed = [&h](ObjectId id) { return h.combat().modifier(id, combat::ModList::MaxSpeed); };
    CHECK(h.accepts(1, 2) && h.apply(1, 2) && slowed(2) == -0.25f && h.obj(1)->active[kTractorBeam]);
    h.tick(1);
    CHECK(h.obj(2)->tractored);
    CHECK(h.apply(1, 3) && slowed(2) == 0.0f && !h.obj(2)->tractored && slowed(3) == -0.5f);  // twice as much on a corvette
    h.combat().set_position(3, {900, 0, 0});
    h.tick(1);
    CHECK(!h.special(1).applied && slowed(3) == 0.0f && !h.obj(1)->active[kTractorBeam]);
}

// Each member of the user's team aims with its own projectile; `shot` is the ability under test.
struct AimedTeam : FakeClassHost {
    AimedTeam(SpecialClass cls, uint8_t type) : FakeClassHost(class_test_special(cls, 200.0f), type) {
        abilities.objects[0].unit_abilities[0].projectile_override = {-1, 3};
        abilities.objects[0].unit_abilities[0].combat.mult[static_cast<size_t>(combat::ModKind::CauseDamage) - 1] = 4.0f;
        add(2, plain, 1, {100, 0, 0});
        add(3, plain, 1, {100, 0, 0});
        add(4, 0, 0, {0, 0, 0});
        obj(1)->is_container = 1;
        obj(1)->members = {4};
        obj(4)->container = 1;
    }
};

void test_ion_cannon_shot() {
    AimedTeam h(SpecialClass::IonCannonShot, kIonCannonShot);
    int32_t projectile = 0;
    CHECK(aimed_shot_allowed(h, *h.obj(4), 3, -1, projectile) && projectile == 0);
    CHECK(h.accepts(1, 2) && h.apply(1, 2, -1) && !h.apply(1, 2, -1) && h.combat().ordered_target(4) == 2);
    CHECK(!aimed_shot_allowed(h, *h.obj(4), 3, -1, projectile) && aimed_shot_allowed(h, *h.obj(4), 2, -1, projectile) && projectile == 3);
    h.combat().order_attack(4, 3);
    h.tick(1);
    CHECK(h.combat().ordered_target(4) == 2);  // aimed again
    ion_shot_fired(h, *h.obj(4), 2, 0, h.frame);
    CHECK(h.obj(4)->active[kIonCannonShot]);  // another projectile
    ion_shot_fired(h, *h.obj(4), 2, 3, h.frame);
    CHECK(!h.obj(4)->active[kIonCannonShot] && h.special(1).applied);
    h.remove(1);
    CHECK(!h.obj(1)->active[kIonCannonShot] && h.obj(1)->shot_target[0] == kNoObject && h.obj(1)->cd.recharging(kIonCannonShot));

    AimedTeam unfired(SpecialClass::IonCannonShot, kIonCannonShot);
    CHECK(unfired.apply(1, 2, -1));
    unfired.able = false;
    unfired.tick(1);
    CHECK(!unfired.special(1).applied && !unfired.obj(1)->cd.recharging(kIonCannonShot));
}

void test_lucky_shot() {
    AimedTeam h(SpecialClass::LuckyShot, kLuckyShot);
    const auto factor = [&h](ObjectId source, ObjectId victim) {
        int32_t hp = -1;
        return lucky_shot_factor(h, *h.obj(source), victim, hp, {}, false);
    };
    CHECK(factor(4, 2) == 1.0f && h.apply(1, 2, -1));
    CHECK(factor(4, 3) == 1.0f && h.obj(4)->active[kLuckyShot]);  // another victim
    CHECK(factor(4, 2) == 4.0f && !h.obj(4)->active[kLuckyShot] && h.obj(1)->lucky_fired);
    h.remove(1);
    CHECK(h.obj(1)->cd.recharging(kLuckyShot) && !h.obj(1)->lucky_fired && factor(4, 2) == 1.0f);

    AimedTeam unfired(SpecialClass::LuckyShot, kLuckyShot);
    CHECK(unfired.apply(1, 2, -1));
    unfired.remove(1);
    CHECK(!unfired.obj(1)->cd.recharging(kLuckyShot));
}

void test_concentrate_fire() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::ConcentrateFire, 500.0f);
    s.fields = SlowingFields{0.25f, 0.0f};
    FakeClassHost h(s, kConcentrateFire);
    h.units.projectiles.resize(1);
    h.units.units[h.plain].weapon_projectile = 0;
    UnitAbilityRecord hunt;
    hunt.type = kHunt;
    h.abilities.objects[h.plain].unit_abilities = {hunt};
    UnitAbilityRecord& r = h.abilities.objects[0].unit_abilities[0];
    r.effective_radius = 300.0f;
    h.add(2, h.plain, 1, {400, 0, 0});
    h.add(3, h.plain, 0, {100, 0, 0});
    h.add(4, h.plain, 0, {-400, 0, 0});  // too far away
    h.add(5, h.plain, 0, {100, 0, 0});
    h.obj(5)->active[kHunt] = 1;
    CHECK(!h.apply(1, 2));  // unit ability 37 has no Expiration_Seconds
    r.expiration_seconds = 5.0f;
    h.abilities.objects[0].countdown = true;
    CHECK(h.apply(1, 2) && h.combat().modifier(2, combat::ModList::MaxSpeed) == -0.25f);
    CHECK(h.combat().ordered_target(3) == 2 && h.combat().ordered_target(4) == kNoObject && h.combat().ordered_target(5) == kNoObject);
    h.tick(1);
    CHECK(h.special(1).applied);
    h.obj(1)->active[kConcentrateFire] = 0;
    h.tick(1);
    CHECK(!h.special(1).applied && h.combat().modifier(2, combat::ModList::MaxSpeed) == 0.0f);
}

void test_energy_weapon() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::EnergyWeapon, 200.0f);
    s.fields = EnergyWeaponFields{5.0f};
    FakeClassHost h(s, kEnergyWeapon);
    h.add(2, h.plain, 1, {100, 0, 0});
    CHECK(h.accepts(1, 2) && !h.accepts(1, 1) && h.apply(1, 2));
    h.ticks(1, 2);
    CHECK(h.combat().health(2) == 990.0f);
    h.combat().set_position(2, {300, 0, 0});
    h.tick(1);
    CHECK(!h.special(1).applied && !h.obj(1)->active[kEnergyWeapon] && h.combat().health(2) == 990.0f);
}

void test_stealth() {
    FakeClassHost h(class_test_special(SpecialClass::Stealth, 0.0f), kStealth);
    h.cfg.stealth_detection_time = 0.1f;  // 3 frames
    h.abilities.objects[0].unit_abilities[0].expiration_seconds = 0.5f;
    h.abilities.objects[h.plain].stealth_detection_range = 50.0f;
    h.player_lists.push_back({0, static_cast<uint8_t>(PlayerList::StealthDuration), 0, 1.0f, kNoObject, 0});  // twice as long
    h.frame = 10;
    CHECK(h.apply(1, 1) && h.obj(1)->stealth_frames == 30 && stealthed_now(h, *h.obj(1), h.frame));
    CHECK((h.combat().flags(1) & combat::kUnitStealthed) && h.count(AbilityEventKind::StealthOn) == 1);
    h.add(2, h.plain, 1, {40, 0, 0});
    h.tick(1);
    CHECK(h.count(AbilityEventKind::StealthDetected) == 1 && h.count(AbilityEventKind::StealthRevealed) == 1);
    CHECK(!stealthed_now(h, *h.obj(1), h.frame) && !(h.combat().flags(1) & combat::kUnitStealthed) && h.special(1).applied);
    h.combat().set_position(2, {400, 0, 0});
    h.ticks(1, 3);
    CHECK(!stealthed_now(h, *h.obj(1), h.frame));
    h.tick(1);
    CHECK(stealthed_now(h, *h.obj(1), h.frame));
    h.ticks(1, 25);
    CHECK(!h.special(1).applied && !h.obj(1)->stealthed && h.count(AbilityEventKind::StealthBroken) == 1 && h.count(AbilityEventKind::Ended) == 1);
    CHECK(h.apply(1, 1));
    break_stealth(h, *h.obj(1), h.frame);  // the user fired
    CHECK(!h.special(1).applied && h.count(AbilityEventKind::Ended) == 1);
}

void test_force_cloak() {
    FakeClassHost h(class_test_special(SpecialClass::ForceCloak, 0.0f), kForceCloak);
    h.abilities.objects[0].unit_abilities[0].expiration_seconds = 0.5f;
    CHECK(h.accepts(1, 1) && h.accepts(1, kNoObject));
    h.add(2, h.plain, 1, {900, 0, 0});
    CHECK(!h.accepts(1, 2) && h.apply(1, 1) && h.obj(1)->stealth_frames == 15 && h.special(1).trigger == kForceCloak);
    break_stealth(h, *h.obj(1), h.frame);
    CHECK(h.special(1).applied);  // until its update sees it
    h.tick(1);
    CHECK(!h.special(1).applied && h.count(AbilityEventKind::Ended) == 0);
}

// Force_Cloak ends the user's Earthquake, without an Ended event.
void test_force_cloak_ends_the_earthquake() {
    FakeClassHost h(class_test_special(SpecialClass::ForceCloak, 0.0f), kForceCloak);
    h.abilities.specials.push_back(class_test_special(SpecialClass::Earthquake, 100.0f));
    SpecialState quake;
    quake.desc = static_cast<uint32_t>(h.abilities.specials.size() - 1);
    quake.applied = 1;
    quake.target = 1;
    h.obj(1)->specials.push_back(quake);
    CHECK(h.apply(1, 1) && !h.obj(1)->specials[1].applied && h.special(1).applied && h.count(AbilityEventKind::Ended) == 0);
}

void test_sensor_jamming() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::SensorJamming, 0.0f);
    s.fields = SensorJammingFields{0.1f};
    FakeClassHost h(s, kSensorJamming);
    h.units.units[0].passive_missile_shield_radius = 40.0f;
    UnitAbilityRecord& r = h.abilities.objects[0].unit_abilities[0];
    r.expiration_seconds = 0.2f;
    r.effective_radius = 150.0f;
    CHECK(applied_jamming(h, *h.obj(1)) == nullptr && h.apply(1, 1) && applied_jamming(h, *h.obj(1)) && h.special(1).frames == 6);
    CHECK(jamming_radius(h, *h.obj(1)) == 150.0f);
    h.ticks(1, 5);
    CHECK(h.special(1).applied);
    h.tick(1);
    CHECK(!h.special(1).applied && applied_jamming(h, *h.obj(1)) == nullptr);
    h.obj(1)->record[kSensorJamming] = -1;  // no record of 63: the ability's own duration, the passive radius
    CHECK(h.apply(1, 1) && h.special(1).frames == 3 && jamming_radius(h, *h.obj(1)) == 40.0f);
    h.obj(1)->nebula_frame = h.frame;
    h.cfg.nebula_ability_disable_time = 1.0f;
    h.tick(1);
    CHECK(!h.special(1).applied);
}

void test_laser_defense() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::LaserDefense, 0.0f);
    s.fields = LaserDefenseFields{0.3f, 100.0f, 0.1f, -1.0f, 1u << static_cast<uint32_t>(combat::ProjectileCategory::Missile)};
    FakeClassHost h(s, kLaserDefense);
    combat::ProjectileDesc missile;
    missile.max_speed = 10.0f;
    missile.max_lifetime = 900.0f;
    missile.category = combat::ProjectileCategory::Missile;
    combat::ProjectileDesc laser = missile;
    laser.category = combat::ProjectileCategory::Laser;
    h.units.projectiles = {missile, laser};
    h.add(2, h.plain, 1, {500, 0, 0});
    const auto shoot = [&h](uint32_t projectile, Vec3 from) {
        combat::ProjectileLaunch l;
        l.shooter = 2;
        l.owner = 1;
        l.projectile = projectile;
        l.from = from;
        l.dir = {-1, 0, 0};
        l.point = from;
        CHECK(h.combat().launch_projectile(l, h.frame));
    };
    shoot(1, {50, 0, 0});   // not targeted
    shoot(0, {150, 0, 0});  // out of reach
    shoot(0, {60, 0, 0});
    shoot(0, {70, 0, 0});
    CHECK(h.apply(1, 1) && h.special(1).frames == 9 && h.obj(1)->cd.recharging(kLaserDefense));
    h.tick(1);
    CHECK(h.count(AbilityEventKind::Zap) == 1 && h.events.back().target == 2 && h.special(1).cooldown == 3);
    h.ticks(1, 3);
    CHECK(h.count(AbilityEventKind::Zap) == 1);
    h.tick(1);
    CHECK(h.count(AbilityEventKind::Zap) == 2);
    h.ticks(1, 4);
    CHECK(h.count(AbilityEventKind::Zap) == 2 && !h.special(1).applied);  // none left within 100
}

void test_force_sight() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::ForceSight, 0.0f);
    s.fields = ForceSightFields{0.1f};
    FakeClassHost h(s, kForceSight);
    int revealed = 0;
    h.app.fog_reveal_all = [&revealed](int32_t player, bool on) { revealed += player == 0 ? (on ? 1 : -1) : 100; };
    CHECK(h.apply(1, 1) && revealed == 1 && h.special(1).player == 0 && h.obj(1)->cd.recharging(kForceSight) && !h.apply(1, 1));
    h.obj(1)->owner = 1;  // the player it was applied for
    h.ticks(1, 2);
    CHECK(revealed == 1);
    h.tick(1);
    CHECK(revealed == 0 && !h.special(1).applied && h.special(1).player == -1);
}

// The user faces +x and an enemy laser hits it from `dir`; the rolls are certain (chance 1) or impossible (0).
struct Struck : FakeClassHost {
    combat::ListenerShot shot;
    explicit Struck(const SpecialAbilityDesc& s, combat::ProjectileCategory cat = combat::ProjectileCategory::Laser)
        : FakeClassHost(s, kHunt) {
        combat::ProjectileDesc p;
        p.max_speed = 10.0f;
        p.max_lifetime = 900.0f;
        p.damage = 40.0f;
        p.category = cat;
        p.redirect_chance_modifier = p.block_chance_modifier = 1.0f;
        units.projectiles = {p};
        add(2, plain, 1, {100, 0, 0});
        shot.projectile_desc = 0;
        shot.flight = true;
        shot.dir = {-1, 0, 0};
        shot.damage = 40.0f;
    }
    bool hit(ObjectId source = 2) {
        ClassCall c{*this, *obj(1), special(1), desc(special(1)), frame};
        return class_rules(c.s.cls)->take_damage(c, source, shot, stream);
    }
};

void test_redirect_blaster() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::RedirectBlaster, 0.0f);
    s.fields = RedirectBlasterFields{1.0f, 1.0f, 180.0f, 0.0f, true};
    Struck h(s);
    CHECK(!h.apply(1, 2) && special_service_interval(SpecialClass::RedirectBlaster, 30) == 0);
    CHECK(h.hit() && h.count(AbilityEventKind::Redirected) == 1 && h.combat().projectile_count() == 1);
    CHECK(h.combat().projectile(0).owner == 0 && h.combat().projectile(0).shooter == 1);
    uint64_t draws = h.stream.draws();
    CHECK(!h.hit(kNoObject) && h.stream.draws() == draws);  // no shooter
    int32_t clip = 2;
    h.app.primary_clip = [&clip](ObjectId) { return clip; };
    CHECK(!h.hit() && h.count(AbilityEventKind::Redirected) == 2 && h.combat().projectile_count() == 2);  // sent on, not handled: it moves
    clip = 0;
    int turns = 0;
    h.app.face_direction = [&turns](ObjectId, Vec3) { ++turns; };
    h.shot.dir = {1, 0, 0};
    draws = h.stream.draws();
    CHECK(!h.hit() && turns == 1 && h.stream.draws() == draws);  // from behind
    h.shot.flight = false;
    CHECK(h.hit() && h.combat().projectile_count() == 2);  // a queued hit: blocked, nothing sent on

    s.fields = RedirectBlasterFields{0.0f, 1.0f, 360.0f, 0.0f, false};
    Struck block(s);
    CHECK(block.hit() && block.count(AbilityEventKind::Blocked) == 1 && block.combat().projectile_count() == 1);
    Struck rocket(s, combat::ProjectileCategory::Rocket);
    CHECK(!rocket.hit() && rocket.stream.draws() == 0);
}

void test_absorb_blaster() {
    SpecialAbilityDesc s = class_test_special(SpecialClass::AbsorbBlaster, 0.0f);
    s.fields = AbsorbBlasterFields{1.0f, 0.5f, 10.0f};
    Struck h(s);
    h.combat().set_health(1, 900.0f);
    CHECK(h.hit() && h.combat().health(1) == 930.0f && h.count(AbilityEventKind::Blocked) == 1);
    h.combat().set_health(1, 990.0f);
    CHECK(h.hit(kNoObject) && h.combat().health(1) == 1000.0f);  // any shooter; full health at most
    Struck missile(s, combat::ProjectileCategory::Missile);
    CHECK(!missile.hit() && missile.stream.draws() == 0);
    s.fields = AbsorbBlasterFields{0.0f, 0.5f, 10.0f};
    Struck unlucky(s);
    CHECK(!unlucky.hit() && unlucky.stream.draws() == 1);
}

}  // namespace

void test_combat_classes() {
    test_tractor_beam();
    test_ion_cannon_shot();
    test_lucky_shot();
    test_concentrate_fire();
    test_energy_weapon();
    test_stealth();
    test_force_cloak();
    test_force_cloak_ends_the_earthquake();
    test_sensor_jamming();
    test_laser_defense();
    test_force_sight();
    test_redirect_blaster();
    test_absorb_blaster();
}
