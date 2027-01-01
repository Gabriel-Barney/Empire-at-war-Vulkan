// The classes that put something into the battle (mines, objects, thrown bombs, projectiles) on a fake host.
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/support.hpp"
#include "classes/buzz_droids.hpp"
#include "classes/cluster_bomb.hpp"
#include "classes/delayed_creation.hpp"
#include "classes/grenade_attack.hpp"
#include "classes/infection.hpp"
#include "classes/proximity_mines.hpp"
#include "classes/remote_bomb.hpp"
#include "classes/saber_throw.hpp"
#include "classes/spawn.hpp"
#include "fake_class_host.hpp"

using namespace alamo;
using namespace alamo::tactical;
using namespace alamo::tactical::abilities;

namespace {

SpecialAbilityDesc creator(SpecialClass cls) {
    SpecialAbilityDesc s = class_test_special(cls, 200.0f);
    s.spawn_type = 9;
    s.projectile = 0;
    return s;
}

// A host with one lobbed projectile type (reach 225 on flat ground), object 2 an enemy 80 away.
struct Thrower : FakeClassHost {
    explicit Thrower(const SpecialAbilityDesc& s, uint8_t type) : FakeClassHost(s, type) {
        combat::ProjectileDesc g;
        g.max_speed = 15.0f;
        g.lobbed = true;
        g.category = combat::ProjectileCategory::Grenade;
        g.grenade_gravity = g.lob_mod = 1.0f;
        g.max_lifetime = 900.0f;
        units.projectiles = {g};
        add(2, plain, 1, {80, 0, 0});
    }
    size_t shots() const { return combat().projectile_count(); }
};

void test_proximity_mines() {
    SpecialAbilityDesc s = creator(SpecialClass::ProximityMines);
    s.fields = ProximityMinesFields{3, 0.5f, 10.0f};
    FakeClassHost h(s, kProximityMines);
    h.abilities.objects[0].unit_abilities[0].area_effect_decal_distance = 20.0f;
    h.battle.ground_height_fn = [](float, float) { return 7.0f; };
    h.add(2, h.plain, 1, {500, 0, 0});
    CHECK(h.accepts(1, kNoObject) && h.accepts(1, 2) && !h.apply(1, 2) && h.mine_list.empty());  // out of range
    const uint64_t draws = h.stream.draws();
    CHECK(h.apply(1, kNoObject) && h.stream.draws() == draws + 6 && !h.special(1).applied && h.obj(1)->cd.recharging(kProximityMines));
    CHECK(h.mine_list.size() == 3 && h.spawns.size() == 3 && h.mine_list[2].serial == 3 && h.mine_list[0].arm == h.frame + 16);
    for (const SpawnRequest& q : h.spawns)
        CHECK(q.purpose == SpawnPurpose::Mine && q.object_type == 9 && q.position.z == 7.0f && combat::distance_xy(q.position, {}) <= 20.01f);
    h.spawns.clear();
    h.mine_list.resize(1);
    h.mine_list[0].pos = {500, 0, 0};
    h.serve(14);  // not armed, though 2 stands on it
    CHECK(h.count(AbilityEventKind::MineTriggered) == 0 && h.mine_list.size() == 1);
    h.serve(5);
    CHECK(h.count(AbilityEventKind::MineTriggered) == 1 && h.events.back().target == 2 && h.events.back().frame == 20 && h.mine_list.empty());
}

void test_buzz_droids() {
    SpecialAbilityDesc s = creator(SpecialClass::BuzzDroids);
    s.fields = BuzzDroidsFields{0.1f, 50.0f, 300.0f, 30.0f, 60.0f};
    FakeClassHost h(s, kBuzzDroids);
    const uint32_t cloud = h.add_type(class_test_unit("Cloud", 100.0f));
    h.abilities.objects[cloud].special_weapon_valid_targets = 1;
    h.abilities.objects[cloud].max_speed = 10.0f;
    h.start(combat::GameMode::Space);
    h.add(2, h.plain, 1, {100, 0, 0});
    CHECK(h.apply(1, 2) && h.clouds.size() == 1 && h.clouds[0].end == h.frame + 3 && h.spawns[0].position.x == 100.0f);
    h.clouds.push_back(h.clouds[0]);  // one that the host never binds
    h.add(5, cloud, 0, {40, 0, 0});
    h.clouds[0].id = 5;
    h.serve(2);
    CHECK(h.clouds.size() == 1 && h.combat().health(5) == 100.0f);  // not active yet
    h.serve(1);
    CHECK(h.combat().health(5) == 99.0f && h.combat().position(5).x == 50.0f && h.combat().health(2) == 1000.0f);  // the chase
    h.serve(2);
    CHECK(h.combat().position(5).x == 60.0f && h.combat().health(2) == 998.0f);  // within 50: it stays and wears 2 down
    h.combat().kill_unit(5, 1, combat::kKindNormal, h.frame);
    h.serve(1);
    CHECK(h.clouds.empty());
}

// The mines are served before the clouds, and neither needs the user that made it: the cloud would kill the one enemy first.
void test_service_order() {
    static_assert(SpecialClass::ProximityMines < SpecialClass::BuzzDroids);
    FakeClassHost h;
    const uint32_t foe = h.add_type(class_test_unit("Foe", 1.0f));
    const uint32_t cloud = h.add_type(class_test_unit("Cloud", 100.0f));
    h.abilities.objects[cloud].special_weapon_valid_targets = 1;
    h.start(combat::GameMode::Space);
    h.add(2, foe, 1, {0, 0, 0});
    h.add(5, cloud, 0, {10, 0, 0});
    Mine mine;
    mine.owner = 0;
    mine.trigger = 50.0f;
    h.mine_list = {mine};
    BuzzCloud c;
    c.id = 5;
    c.chase = 300.0f;
    c.radius = 50.0f;
    c.enemy = 3000.0f;
    h.clouds = {c};
    h.frame = 4;
    h.serve(1);
    CHECK(h.count(AbilityEventKind::MineTriggered) == 1 && h.events.back().target == 2 && h.mine_list.empty());
    CHECK(!h.alive_unit(2) && h.clouds.size() == 1);
}

void test_delayed_creation() {
    for (const bool summon : {true, false}) {
        SpecialAbilityDesc s = creator(summon ? SpecialClass::Summon : SpecialClass::Radioactive);
        s.fields = DelayedCreationFields{0.1f};
        const uint8_t type = summon ? kSummon : kRadioactiveContaminate;
        FakeClassHost h(s, type);
        h.give_clips(12, -1);
        h.add(2, h.plain, 1, {100, 0, 0});
        h.special(1).trigger = type;
        CHECK(h.apply(1, 2) && h.obj(1)->cd.recharging(type) && h.events[0].value == kStopHold);
        CHECK(h.plays.size() == (summon ? 0u : 1u) && (summon || h.plays[0].type == 0x70));
        h.combat().set_position(2, {150, 0, 0});
        h.ticks(1, 2);
        CHECK(h.spawns.empty());
        h.tick(1);
        CHECK(h.spawns.size() == 1 && h.spawns[0].position.x == 100.0f && h.spawns[0].object_type == 9 && h.spawns[0].ability_type == type);
        CHECK(!h.special(1).applied);
    }
}

void test_grenade_attack() {
    SpecialAbilityDesc s = creator(SpecialClass::GrenadeAttack);
    s.fields = GrenadeAttackFields{{"TOSS", 5.0f, ""}, 2.0f, true};
    Thrower h(s, kStickyBomb);
    h.combat().set_position(2, {80, 0, 300});
    CHECK(!h.apply(1, 2));  // no arc to it
    h.combat().set_position(2, {80, 0, 0});
    h.obj(1)->cd.counter[kStickyBomb] = 1;  // its unit ability recharges: used up, nothing thrown
    CHECK(h.apply(1, 2) && !h.special(1).applied);
    h.obj(1)->cd.counter[kStickyBomb] = 0;
    CHECK(h.apply(1, 2) && h.obj(1)->immobilize == 1 && (h.combat().flags(1) & combat::kUnitTargetingSuspended));
    h.ticks(1, 5);
    CHECK(h.shots() == 0 && h.special(1).applied && !h.obj(1)->active[kStickyBomb]);
    h.tick(1);
    CHECK(h.shots() == 1 && h.combat().projectile(0).lob && h.obj(1)->active[kStickyBomb] && h.obj(1)->cd.recharging(kStickyBomb));
    CHECK(!h.special(1).applied && h.obj(1)->immobilize == 0 && !(h.combat().flags(1) & combat::kUnitTargetingSuspended));
}

void test_remote_bomb() {
    SpecialAbilityDesc s = creator(SpecialClass::RemoteBomb);
    s.fields = RemoteBombFields{{"TOSS", 5.0f, "Hand"}};
    Thrower h(s, kPlaceRemoteBomb);
    h.give_clips(12, 77);
    h.app.bone_position = [](ObjectId, std::string_view bone, Vec3& at) {
        at = {1, 2, 8};
        return bone == "Hand" ? 1 : 0;
    };
    CHECK(h.apply(1, 2) && h.obj(1)->immobilize == 1 && !h.apply(1, 2));  // a toss is running
    h.ticks(1, 6);
    CHECK(h.shots() == 1 && h.combat().projectile(0).pos.z == 8.0f && h.special(1).applied && h.obj(1)->cd.recharging(kPlaceRemoteBomb));
    CHECK(h.bombs.size() == 1 && h.bombs[0].player == 0 && h.bombs[0].serial == h.combat().projectile(0).serial);
    CHECK(h.events.back().kind == AbilityEventKind::MarkerTossed && h.events.back().target == 2);
    h.ticks(1, 5);
    CHECK(!h.special(1).applied && h.obj(1)->immobilize == 0);

    // another clip replaces the toss: unlocked, nothing thrown
    CHECK(h.apply(1, 2));
    h.ticks(1, 2);
    h.obj(1)->anim_type = 5;
    h.ticks(1, 6);
    CHECK(h.shots() == 1 && !h.special(1).applied && h.obj(1)->immobilize == 0);
    CHECK(h.apply(1, kNoObject) && h.special(1).target == kNoObject);  // [port] placed at the unit
}

// A garrisoned thrower: one draw among its host's gun bones that face the target, in list order.
void test_remote_bomb_from_a_garrison() {
    SpecialAbilityDesc s = creator(SpecialClass::RemoteBomb);
    Thrower h(s, kPlaceRemoteBomb);
    h.add(3, h.plain, 0, {0, 0, 0});
    h.combat().set_flag(1, combat::kUnitGarrisoned, true);
    h.battle.garrison_holder_fn = [](int32_t) { return 3; };
    h.app.garrison_fire_bones = [](ObjectId, Vec3& at, std::vector<combat::GarrisonFireBone>& bones) {
        at = {};
        bones.clear();
        for (const auto& [x, yaw] : {std::pair{1.0f, 180.0f}, {2.0f, 0.0f}, {3.0f, 10.0f}}) {
            combat::GarrisonFireBone& b = bones.emplace_back();
            b.pos = {x, 0, 0};
            b.yaw_deg = yaw;
        }
        return true;
    };
    CHECK(h.apply(1, 2));
    const uint64_t draws = h.stream.draws();
    h.tick(1);  // no Toss_Anim: tossed and over at once
    CHECK(h.stream.draws() == draws + 1 && h.shots() == 1 && h.combat().projectile(0).pos.x >= 2.0f && !h.special(1).applied);
}

void test_cluster_bomb() {
    SpecialAbilityDesc s = creator(SpecialClass::ClusterBomb);
    Thrower h(s, kClusterBomb);
    CHECK(h.accepts(1, kNoObject) && h.accepts(1, 1) && !h.accepts(1, 2));
    CHECK(h.apply(1, kNoObject) && h.shots() == 12 && !h.special(1).applied && h.obj(1)->cd.recharging(kClusterBomb));
    h.abilities.specials[0].fields = ClusterBombFields{2, 1.0f};
    CHECK(h.apply(1, kNoObject) && h.shots() == 14);
    h.abilities.specials[0].projectile = -1;
    CHECK(!h.apply(1, kNoObject));
}

void test_infection() {
    SpecialAbilityDesc s = creator(SpecialClass::Infection);
    s.fields = InfectionFields{70.0f, 2.0f, 30.0f, 3.0f, 4};
    s.applicable_categories = 0;
    Thrower h(s, kInfection);
    combat::UnitDesc& victim = h.units.units[h.plain];
    victim.has_locomotor = true;
    CHECK(!h.accepts(1, 2));
    victim.category_mask = 4;
    CHECK(h.accepts(1, 2));
    victim.has_locomotor = false;
    CHECK(!h.accepts(1, 2));
    victim.has_locomotor = true;
    h.combat().set_flag(2, combat::kUnitGarrisoned, true);
    CHECK(!h.accepts(1, 2));
    h.combat().set_flag(2, combat::kUnitGarrisoned, false);
    CHECK(h.apply(1, 2) && h.shots() == 1 && h.combat().projectile(0).target == 2 && h.obj(1)->cd.recharging(kInfection));
    CHECK(h.events[0].value == kStopHold && !h.special(1).applied);
    combat::UnitDesc u;
    link_infection(h.abilities.objects[0], h.abilities.specials, u);
    CHECK(u.infection.has && u.infection.distance_to_infect == 70.0f && u.infection.damage_per_second == 3.0f && u.infection.category_mask == 4);
    link_infection(h.abilities.objects[h.plain], h.abilities.specials, u);
    CHECK(!u.infection.has);
}

void test_infection_throw() {
    SpecialAbilityDesc s = creator(SpecialClass::Infection);
    InfectionFields f;
    f.toss = {"BOMBTOSS", 13.0f, "MuzzleB_00"};
    s.fields = f;
    Thrower h(s, kInfection);
    h.give_clips(30, 77);
    CHECK(h.apply(1, 2));
    CHECK(h.shots() == 0 && !h.obj(1)->cd.recharging(kInfection));
    CHECK(h.obj(1)->anim_type == 77 && !h.apply(1, 2));
    h.ticks(1, 12);
    CHECK(h.shots() == 0 && !h.obj(1)->cd.recharging(kInfection));
    h.app.bone_position = [](ObjectId id, std::string_view bone, Vec3& at) {
        at = {1, 2, 8};
        return id == 1 && bone == "MuzzleB_00" ? 1 : 0;
    };
    h.tick(1);
    CHECK(h.shots() == 1 && h.combat().projectile(0).pos.z == 8.0f && h.combat().projectile(0).target == 2);
    CHECK(h.obj(1)->cd.recharging(kInfection) && !h.special(1).applied && h.special(1).target == kNoObject);
    h.ticks(1, 16);
    CHECK(h.shots() == 1);

    Thrower missing(s, kInfection);
    CHECK(missing.apply(1, 2) && !missing.special(1).applied && missing.shots() == 0 && !missing.obj(1)->cd.recharging(kInfection));

    Thrower failed(s, kInfection);
    failed.give_clips(30, 77);
    CHECK(failed.apply(1, 2));
    failed.combat().set_position(2, {80, 0, 300});  // no arc at release
    failed.ticks(1, 13);
    CHECK(!failed.special(1).applied && !failed.obj(1)->cd.recharging(kInfection) && failed.shots() == 0);

    Thrower interrupted(s, kInfection);
    interrupted.give_clips(30, 77);
    CHECK(interrupted.apply(1, 2));
    interrupted.obj(1)->anim_type = 5;
    interrupted.ticks(1, 13);
    CHECK(!interrupted.special(1).applied && !interrupted.obj(1)->cd.recharging(kInfection) && interrupted.shots() == 0);
}

void test_spawn() {
    SpecialAbilityDesc s = creator(SpecialClass::Spawn);
    s.fields = SpawnFields{0.1f, 3.0f, "Bay"};
    FakeClassHost h(s, kTargetedHack);
    combat::ProjectileDesc boom;
    boom.max_speed = 1.0f;
    h.units.projectiles = {boom};
    const ClassRules& rules = *class_rules(SpecialClass::Spawn);
    h.app.bone_position = [](ObjectId, std::string_view, Vec3& at) {
        at = {5, 0, 10};
        return 0;
    };
    bool moving = true;
    h.app.moving = [&moving](ObjectId id) { return id == 50 && moving; };
    h.add(2, h.plain, 1, {100, 0, 0});
    CHECK(!h.accepts(1, 1) && h.apply(1, 2) && !h.apply(1, 2) && h.special(1).cooldown == static_cast<int32_t>(h.frame) + 90);
    h.ticks(1, 3);
    CHECK(h.spawns.size() == 1 && h.spawns[0].purpose == SpawnPurpose::Bomber && h.spawns[0].position.z == 10.0f && h.spawns[0].target == 2);
    h.add(50, h.plain, 0, {5, 0, 0});
    CHECK(rules.bound(h.special(1), 50) && !rules.bound(h.special(1), 51));  // one bomber
    h.tick(1);
    CHECK(h.events.back().kind == AbilityEventKind::MoveOrder && h.events.back().id == 50 && h.events.back().point.x == 100.0f);
    h.ticks(1, 5);
    CHECK(h.special(1).applied);
    moving = false;
    const uint32_t released = h.frame + 1;
    h.tick(1);
    CHECK(!h.special(1).applied && !h.alive_unit(50) && h.combat().projectile_count() == 1);
    CHECK(h.special(1).frames == static_cast<int32_t>(released) && !h.apply(1, 2));  // the recharge

    // a bomber that leaves the battle ends the ability without an explosion
    h.frame += 90;
    CHECK(h.apply(1, 2));
    h.ticks(1, 3);
    CHECK(rules.bound(h.special(1), 2));
    rules.object_removed(h.special(1), 2);
    CHECK(h.special(1).victims.empty() && h.special(1).target == kNoObject);
    h.tick(1);
    CHECK(!h.special(1).applied && h.alive_unit(2) && h.combat().projectile_count() == 1);
}

void test_saber_throw() {
    SpecialAbilityDesc s = creator(SpecialClass::SaberThrow);
    FakeClassHost h(s, kSaberThrow);
    h.units.units[h.plain].ranged_target_z_adjust = 6.0f;
    h.add(2, h.plain, 1, {100, 0, 0});
    h.add(3, h.plain, 1, {900, 0, 0});
    CHECK(!h.apply(1, 3) && h.apply(1, 2) && h.obj(1)->cd.recharging(kSaberThrow) && !h.special(1).applied);
    const AbilityEvent& e = h.events.back();  // the host throws and flies the saber
    CHECK(e.kind == AbilityEventKind::Unhandled && e.value == 1 && e.point.x == 100.0f && e.point.z == 6.0f);
}

}  // namespace

void test_created_classes() {
    test_proximity_mines();
    test_buzz_droids();
    test_service_order();
    test_delayed_creation();
    test_grenade_attack();
    test_remote_bomb();
    test_remote_bomb_from_a_garrison();
    test_cluster_bomb();
    test_infection();
    test_infection_throw();
    test_spawn();
    test_saber_throw();
}
