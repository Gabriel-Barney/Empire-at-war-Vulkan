// Buzz_Droids_Ability (MCX4_T10_RE_ANSWERS §15): a cloud at the target that chases enemy craft and wears them and itself down.
#include "buzz_droids.hpp"

#include <algorithm>
#include <utility>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {
namespace {

// 0x71c430: the cloud (Object_Type) is created at once at the target's position; its pack: active from now + int(FPS x
// Activation_Time_In_Seconds), Chase_Radius, Damage_Radius, Own_ / Enemy_Damage_Per_Second and the target position.
bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.range_ok(o, s, target)) return false;
    h.stop_order(o.id, frame, kStopHold);  // cu8l t02 (CU8K_T02_T06_RE §2 row 0x71c4b2)
    if (s.spawn_type >= 0) {
        const auto& f = class_fields<BuzzDroidsFields>(s);
        BuzzCloud cloud;
        cloud.point = target_position(c, target);
        cloud.serial = h.request_spawn(creation_of(c, SpawnPurpose::Summon, cloud.point, kBuzzDroids));
        cloud.made = frame;
        cloud.end = frame + static_cast<uint32_t>(std::max(0, frames_of(f.activation_secs, h.config().fps)));
        cloud.chase = f.chase_radius;
        cloud.radius = f.damage_radius;
        cloud.own = f.own_damage_per_second;
        cloud.enemy = f.enemy_damage_per_second;
        h.buzz_clouds().push_back(cloud);
    }
    h.start_recharge(o, kBuzzDroids);
    h.event(AbilityEventKind::EffectOn, kBuzzDroids, o.id, target, frame);
    return true;
}

// BuzzDroidsBehavior vf6 0x6379a0 and its finder 0x637540 [H unless tagged]. Each frame from the pack's end frame on, a cloud C:
// 1. damages itself by Own_Damage_Per_Second / FPS (kind 1, source C);
// 2. for each enemy player of C's owner, each object X of that player within Chase_Radius of the pack's target
//    position whose CategoryMask meets C's type Special_Weapon_Valid_Targets: p = the point of X's hardpoint closest to
//    C (0x394a80), else X's position; |C - p| < Damage_Radius: X takes Enemy_Damage_Per_Second / FPS (kind 1, source C,
//    that hardpoint) and the cloud stays; otherwise, while no X was in the damage radius, the nearest such X is the
//    chase target;
// 3. with a chase target and none damaged, C moves its Max_Speed toward the target's position (0x3a8f90).
// [port] The finder's object-byte tests (+0x333, +0x33a, +0x3a0 bits) are not modelled; enemies in player index
// order, objects in unit order (retail: the spatial query's order).
void cloud_step(ClassHost& h, const BuzzCloud& c, uint32_t frame) {
    combat::CombatSystem& cs = h.combat();
    const auto fps = static_cast<float>(h.config().fps);
    combat::DamageRequest self;
    self.victim = c.id;
    self.amount = c.own / fps;
    self.kind = combat::kKindNormal;
    self.source = c.id;
    cs.take_damage(self, frame);
    if (!h.alive_unit(c.id)) return;
    const int32_t owner = cs.owner(c.id);
    const AbilityObject* co = h.obj(c.id);
    const uint64_t valid = co ? h.desc(*co).special_weapon_valid_targets : 0u;
    const Vec3 cp = cs.position(c.id);
    bool damaged = false;
    ObjectId chase = kNoObject;
    float best = 1e18f;
    for (int32_t p = 0; p < static_cast<int32_t>(cs.player_count()); ++p) {
        if (!h.enemy(owner, p)) continue;
        for (size_t i = 0; i < cs.unit_count(); ++i) {
            const ObjectId x = cs.unit_id_at(i);
            if (x == c.id || !h.alive_unit(x) || cs.owner(x) != p) continue;
            if ((cs.data().units[cs.desc_index(x)].category_mask & valid) == 0) continue;
            if (combat::distance3(cs.position(x), c.point) > c.chase) continue;
            Vec3 at = cs.position(x);
            const int32_t hp = cs.closest_hardpoint(x, cp, false);
            if (hp >= 0) (void)cs.hardpoint_world(x, hp, at);
            const Vec3 d = cp - at;
            const float d2 = d.x * d.x + d.y * d.y + d.z * d.z;
            if (d2 < c.radius * c.radius) {
                damaged = true;
                combat::DamageRequest r;
                r.victim = x;
                r.amount = c.enemy / fps;
                r.kind = combat::kKindNormal;
                r.source = c.id;
                r.hardpoint = hp;
                cs.take_damage(r, frame);
                if (!h.alive_unit(c.id)) return;
                continue;
            }
            if (!damaged && d2 < best) {
                best = d2;
                chase = x;
            }
        }
    }
    if (damaged || chase == kNoObject || !co) return;
    Vec3 dir = cs.position(chase) - cp;
    const float len = dmath::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len > 0.0f) dir = dir * (1.0f / len);
    const Vec3 np = cp + dir * h.desc(*co).max_speed;
    cs.set_position(c.id, np);
    if (h.host().place) h.host().place(c.id, np);
}

void service(ClassHost& h, uint32_t frame) {
    std::vector<BuzzCloud>& clouds = h.buzz_clouds();
    for (const BuzzCloud& c : clouds)
        if (c.id != kNoObject && h.alive_unit(c.id) && frame >= c.end) cloud_step(h, c, frame);
    clouds.erase(std::remove_if(clouds.begin(), clouds.end(),
                                [&h, frame](const BuzzCloud& c) {
                                    return c.id == kNoObject ? frame > c.made : !h.combat().has_unit(c.id) || !h.alive_unit(c.id);
                                }),
                 clouds.end());
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    BuzzDroidsFields f{p.number("Activation_Time_In_Seconds"), p.damage_range(), std::max(0.0f, p.number("Chase_Radius")),
                       std::max(0.0f, p.number("Own_Damage_Per_Second")), std::max(0.0f, p.number("Enemy_Damage_Per_Second"))};
    if (f.damage_radius >= f.chase_radius) {  // post-parse 0x71c670: reported and the two swapped
        p.note("Buzz_Droids_Ability '" + s.name + "': Damage_Radius must be less than Chase_Radius (swapped)");
        std::swap(f.damage_radius, f.chase_radius);
    }
    s.spawn_type = p.created_type();
    s.fields = f;
}

}  // namespace

const ClassRules kBuzzDroidsRules{.accepts = accepts_point, .apply = apply, .parse = parse, .service = service};

}  // namespace alamo::tactical::abilities
