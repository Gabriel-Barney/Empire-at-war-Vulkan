#include "battle_hooks.hpp"
#include "tactical_battle_internal.hpp"
#include "alamo/sim/hit_particle_pose.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/galactic/campaign.hpp"

namespace alamo::sim {

objects::ObjectHandle TacticalBattle::spawn_particle(TacticalMode& mode, int32_t type, Vec3 pos, int32_t owner) {
    // R4 B.1 layer 1: a PARTICLE GameObject (consumes an id), removed at frame + Particle_Lifetime_Frames.
    if (type < 0 || static_cast<size_t>(type) >= catalog_->types().size()) return {};
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(type);
    sp.owner = owner;
    sp.position = pos;
    sp.facing = {1.0f, 0.0f, 0.0f};
    const objects::ObjectHandle h = mode.primary().create(sp);  // not in the spatial trees (never a target)
    int32_t life = catalog_->types().get(sp.type, objects::tags::Particle_Lifetime_Frames);
    if (life <= 0) life = static_cast<int32_t>(cfg_.particle_default_lifetime);
    visuals_.particles.push_back({mode.primary().id(h), h, frame_ + static_cast<uint32_t>(life)});
    ++stats_.particles;
    explosion_flinch(mode, h);
    return h;
}

void TacticalBattle::place_hit_particle(objects::ObjectStore& store, objects::ObjectHandle ph, objects::ObjectHandle victim, Vec3 at,
                                        const Vec3* normal) {
    // #733 (Apply_Direct_Damage 0x4c73d0 [H], hit_particle_pose.hpp): an absorbed hit's particles are spawned turned to the
    // hit normal (0x29f810 with the 0x20acd0 angles, pitch + 90); a type with Particle_Attach_To_Collision (+0xb7) is then
    // attached to the victim (0x38d320 with inverse(bone) x the spawn transform), turned or not.
    if (!store.alive(ph)) return;
    HitParticle r;
    r.id = store.id(ph);
    r.h = ph;
    Vec3 facing{};
    float pitch = 0.0f;
    if (normal && normal_pose(*normal, facing, pitch)) {
        store.set_facing(ph, facing);
        r.normal = *normal;
    }
    // ledger: consumes GameObjectType.Particle_Attach_To_Collision
    if (store.alive(victim) && catalog_->types().get(store.type(ph), objects::tags::Particle_Attach_To_Collision)) {
        const ObjectFrame fr = object_frame(store.facing(victim));
        const Vec3 vp = store.position(victim);
        r.host = store.id(victim);
        r.offset = to_frame(fr, Vec3{at.x - vp.x, at.y - vp.y, at.z - vp.z});
        r.facing = to_frame(fr, store.facing(ph));
        r.normal_local = to_frame(fr, r.normal);
    }
    if (r.host == objects::kNoObjectId && r.normal.x == 0.0f && r.normal.y == 0.0f && r.normal.z == 0.0f) return;
    visuals_.hit_particles.push_back(r);
}

void TacticalBattle::follow_hit_particles(objects::ObjectStore& store) {
    // #733: drop the records whose particle left; move and turn the attached ones with their victim's frame. A victim that
    // left frees its particles where they are [port: retail's detach on the parent's removal was not read].
    size_t w = 0;
    for (size_t i = 0; i < visuals_.hit_particles.size(); ++i) {
        HitParticle r = visuals_.hit_particles[i];
        if (!store.alive(r.h)) continue;
        if (r.host != objects::kNoObjectId) {
            const objects::ObjectHandle vh = store.find(r.host);
            if (!store.alive(vh)) {
                r.host = objects::kNoObjectId;
            } else {
                const ObjectFrame fr = object_frame(store.facing(vh));
                const Vec3 vp = store.position(vh);
                const Vec3 d = from_frame(fr, r.offset);
                store.set_position(r.h, Vec3{vp.x + d.x, vp.y + d.y, vp.z + d.z});
                Vec3 facing = from_frame(fr, r.facing);
                float pitch = 0.0f;
                if (r.normal.x != 0.0f || r.normal.y != 0.0f || r.normal.z != 0.0f) {
                    r.normal = from_frame(fr, r.normal_local);
                    normal_pose(r.normal, facing, pitch);
                }
                store.set_facing(r.h, facing);
            }
        }
        if (r.host == objects::kNoObjectId && r.normal.x == 0.0f && r.normal.y == 0.0f && r.normal.z == 0.0f) continue;
        visuals_.hit_particles[w++] = r;
    }
    visuals_.hit_particles.resize(w);
}

bool TacticalBattle::hit_particle_pitch(objects::ObjectId id, float& pitch_rad) const {
    // #733: a turned hit particle's render pitch (normal_pose); the records are in ascending id
    const auto it = std::lower_bound(visuals_.hit_particles.begin(), visuals_.hit_particles.end(), id,
                                     [](const HitParticle& r, objects::ObjectId v) { return r.id < v; });
    if (it == visuals_.hit_particles.end() || it->id != id) return false;
    Vec3 facing{};
    return normal_pose(it->normal, facing, pitch_rad);
}

void TacticalBattle::explosion_flinch(TacticalMode& mode, objects::ObjectHandle h) {
    // #362 (legacy ANIM_PARTICLES §A.12 [M caller]; TACTICAL_COMBAT slot 47 "s78l t03" step-2 "Start" [M] for the weight):
    // ExplosionBehavior's Initialise (vf9 0x622440) runs the area flinch 0x62e040 when an EXPLOSION object is created:
    // every object whose tree box overlaps the cube of half-extent Induced_Flinch_Range (+0x20e0, default 100) around it
    // in the projectile-collidable tree (GOM +0xd8, Query_AABB 0x20e780), with no owner, dying or self filter, gets the
    // flinch start 0x62dde0 with weight clamp(I x (1 - d^2 / (2 R^2)), 0.25, 1) - d horizontal, I = the explosion type's
    // Induced_Flinch_Intensity (+0x20e4, default 1) - and the direction victim - explosion. The flinch gates (IDLE, the
    // cooldown, the current clip) are on_hit's. [port] Victims in ascending id (the query's order; retail walks the
    // tree's list): each accepted flinch play draws the synced variant. [port] A projectile whose detonation particle is
    // an EXPLOSION flinches its victim here first (the particle precedes anim_hit), so the direct hit's own flinch finds
    // it in progress; the retail order inside Apply_Direct_Damage 0x4c73d0 was not read. [port] The anim hook's frame is
    // the tick's (TacticalAnimHooks::set_tick); a retreat self-destruct explosion (before set_tick) stamps the last one.
    objects::ObjectStore& store = mode.primary();
    if (!hooks_ || !hooks_->anim_active() || &hooks_->anim_mode()->primary() != &store || !store.exists(h) ||
        !store.has_behavior(h, objects::beh::Explosion))
        return;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = store.type(h);
    const float range = types.get(t, objects::tags::Induced_Flinch_Range);
    const float intensity = types.get(t, objects::tags::Induced_Flinch_Intensity);
    if (!(range > 0.0f)) return;  // [port] no cube (and no division by zero)
    const Vec3 at = store.position(h);
    tactical::Aabb cube;
    cube.min = {at.x - range, at.y - range, at.z - range};
    cube.max = {at.x + range, at.y + range, at.z + range};
    for (const tactical::EntityHandle hit : mode.trees().all().query_aabb(cube, tactical::QueryFilter{}, queries_.explosion_query)) {
        const objects::ObjectId id = static_cast<objects::ObjectId>(hit);
        const objects::ObjectHandle vh = store.find(id);
        if (!store.exists(vh)) continue;
        const Vec3 vp = store.position(vh);
        const Vec3 d{vp.x - at.x, vp.y - at.y, vp.z - at.z};
        hooks_->anim_flinch(id, store.facing(vh), d, anim::explosion_flinch_weight(intensity, range, anim::Float3{d.x, d.y, d.z}));
    }
}

objects::ObjectHandle TacticalBattle::spawn_death_clone(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner) {
    if (type < 0 || static_cast<size_t>(type) >= catalog_->types().size()) return {};
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(type);
    // storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §3.2 steps 2, 6 [H]): the clone belongs to the neutral player and starts at
    // the dying object's health, which Die has set to 0.
    const int32_t neutral = galaxy_ ? galaxy_->neutral_player() : -1;
    sp.owner = neutral >= 0 ? neutral : owner;
    sp.position = pos;
    sp.facing = facing;
    const objects::ObjectHandle h = mode.spawn_death_clone(sp);
    if (h) mode.primary().set_health(h, 0.0f);
    return h;
}

void TacticalBattle::spawn_death_explosion(TacticalMode& mode, std::span<const int32_t> list, uint32_t object_type, Vec3 pos,
                                           int32_t clone_owner, SimRng& rng) {
    // #358 (DeathBehavior's effects 0x58cf90, phases 0 and 2 [H], read in the decompile): one entry of the list picked with
    // the synced 0x1ffb40(0, n - 1) - which returns without a draw for n = 1 - spawned at 0x398440(object) = the object's
    // position + (0, 0, its type's Ranged_Target_Z_Adjust +0x4dc). [port, tier 3] Entries that resolve to no type are dropped
    // before the draw (#221; only a list naming missing types draws differently). storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §3.4 [H]): owned by the clone's owner (the
    // neutral player); an Is_Decoration explosion type goes to the mode's secondary store, which the port marks
    // objects::kFlagMapDecoration (kept in the primary store for drawing, out of the CRC, the trace and the Lua searches).
    const objects::GameObjectTypes& types = catalog_->types();
    std::vector<int32_t> valid;
    for (const int32_t t : list)
        if (t >= 0 && static_cast<size_t>(t) < types.size()) valid.push_back(t);
    if (valid.empty()) return;
    size_t pick = 0;
    if (valid.size() > 1) pick = static_cast<size_t>(rng.range_int(0, static_cast<int32_t>(valid.size()) - 1));
    const int32_t type = valid[pick];
    if (object_type < types.size())
        pos.z += types.get(static_cast<objects::TypeIndex>(object_type), objects::tags::Ranged_Target_Z_Adjust);  // ledger: consumes GameObjectType.Ranged_Target_Z_Adjust
    const size_t before = visuals_.particles.size();
    spawn_particle(mode, type, pos, clone_owner);
    if (visuals_.particles.size() == before) return;
    if (types.get(static_cast<objects::TypeIndex>(type), objects::tags::Is_Decoration))
        mode.primary().set_flag(visuals_.particles.back().h, objects::kFlagMapDecoration);
}

void TacticalBattle::spawn_death_explosion_start(TacticalMode& mode, uint32_t holder_type, Vec3 pos, int32_t owner, SimRng& rng, bool spin) {
    // 0x58cf90 phase 0 (Death_Explosions, +0xcd8) of the DeathBehavior holder `holder_type` at `pos` - or, for a spin-away,
    // phase 1 (Spin_Away_On_Death_Explosion, +0x2210 [H]) - the pick and lift of spawn_death_explosion, owned by the neutral
    // player (the clone's owner, storyb t17 §3.4 [H]; `owner` without one). #357: a spin-away's phase 0 runs at its end
    // (service_spin_wrecks).
    const std::vector<int32_t> list =
        resolved_type_list(holder_type, spin ? objects::tags::Spin_Away_On_Death_Explosion : objects::tags::Death_Explosions);
    if (list.empty()) return;
    const int32_t neutral = galaxy_ ? galaxy_->neutral_player() : -1;
    spawn_death_explosion(mode, list, holder_type, pos, neutral >= 0 ? neutral : owner, rng);
}

std::vector<int32_t> TacticalBattle::resolved_type_list(uint32_t type, const objects::ListTag& tag) const {
    const objects::GameObjectTypes& types = catalog_->types();
    std::vector<int32_t> out;
    if (type >= types.size()) return out;
    for (const std::string_view n : types.get(static_cast<objects::TypeIndex>(type), tag)) {
        const std::string_view name = ascii_trim(n);
        const objects::TypeIndex t = name.empty() ? objects::kNone : types.resolve_name(name);
        if (t != objects::kNone && t < types.size()) out.push_back(static_cast<int32_t>(t));
    }
    return out;
}

void TacticalBattle::spawn_death_explosion_end(TacticalMode& mode, objects::ObjectHandle clone, SimRng& rng) {
    // #221: DeathBehavior's effects 0x58cf90 phase 2, whose only caller is the behaviour-detach hook 0x58d830 (vtable slot
    // 15) that the object destructor runs for every behaviour (0x38a310 -> 0x3893e0 -> 0x3a52f0; traced in PR #218 [M]):
    // every deletion of a death clone spawns one entry of the clone type's Death_Explosions_End (+0xcf8; data +0xd00,
    // count +0xd08) - the pick and lift of spawn_death_explosion (#358) - at the clone's position plus the clone type's
    // (x, y) half extents 0x371be0 turned by the clone's facing yaw, owned by the clone's owner. [port, presentation: no sim
    // reader] No Layer_Z_Adjust lift, particle facing, projectile pack or camera shake 0x2cdbb0. Not called at the battle's end (remove_death_clones without an RNG): see there. A remove-at-once
    // clone's entry comes after the dying unit's phase-0 Death_Explosions object (its callers spawn that first), as
    // retail's phase 0 runs before the deletion.
    const objects::ObjectStore& store = mode.primary();
    if (!store.exists(clone)) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const auto ct = static_cast<uint32_t>(store.type(clone));
    if (ct >= types.size()) return;
    const std::vector<int32_t> list = resolved_type_list(ct, objects::tags::Death_Explosions_End);
    if (list.empty()) return;
    float hx = 0.0f, hy = 0.0f;
    type_half_extents(ct, hx, hy);
    float s = 0.0f, c = 1.0f;
    dmath::sincos(yaw_of(store.facing(clone)) * (dmath::kPiF / 180.0f), s, c);
    Vec3 at = store.position(clone);
    at.x += hx * c - hy * s;
    at.y += hx * s + hy * c;
    spawn_death_explosion(mode, list, ct, at, store.owner(clone), rng);
}

bool TacticalBattle::death_clone_corpse_path(uint32_t dying_type, int32_t clone_type, int32_t key) const {
    // legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.6 [L]: the clone is made by the mode's other object manager (mode +0x20, the
    // secondary / local store of OBJECT_RUNTIME §1 [M]) when the dying type is in category Infantry, the clone type has
    // none of HIDE_WHEN_FOGGED (0x19), IMPOSING_PRESENCE (0x40), LAND_OBSTACLE (0x14), PROXIMITY_MINE (0x55) and the
    // key is not 4 (Force lightning). [port] The 0x5051d0 test is not read (taken as passing). A secondary-store object
    // takes no sim id, so the port makes no object at all: the clone lives only as the dying unit's corpse row
    // (SimAnimation::corpse_clone). Vanilla: the typed infantry clones (Infantry_*_Death_Clone_*: melt, disruptor) take
    // it; the own-type infantry clones keep the primary path (their types have HIDE_WHEN_FOGGED).
    const objects::GameObjectTypes& types = catalog_->types();
    if (clone_type < 0 || static_cast<size_t>(clone_type) >= types.size() || dying_type >= types.size() || key == 4) return false;
    if (!queries_.infantry_category) {
        const auto m = types.enums().get(objects::EnumId::GameObjectCategory).lookup("Infantry");
        queries_.infantry_category = m ? static_cast<uint64_t>(*m) : ~uint64_t{0};
    }
    if (*queries_.infantry_category == ~uint64_t{0} || (types.get(dying_type, objects::tags::CategoryMask) & *queries_.infantry_category) == 0) return false;
    const auto ct = static_cast<objects::TypeIndex>(clone_type);
    // storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §3.2 step 4 [H]): the clone type's generic <Behavior> set only (not the
    // Land / Space / Galactic sets), and 0x5051d0: a collision-avoiding (Avoidance_Disabled false, a UnitCollisionClass)
    // death-clone obstacle (IsDeathCloneObstacle) keeps the primary path.
    for (const objects::BehaviorTypeId b : {objects::BehaviorTypeId{0x19}, objects::BehaviorTypeId{0x40}, objects::BehaviorTypeId{0x14},
                                            objects::BehaviorTypeId{0x55}})
        if (types.has_behavior(ct, objects::BehaviorSet::Generic, b)) return false;
    if (!types.get(ct, objects::tags::Avoidance_Disabled) && !types.get_string(ct, objects::tags::UnitCollisionClass).empty() &&
        types.get(ct, objects::tags::IsDeathCloneObstacle))
        return false;
    return true;
}

objects::ObjectHandle TacticalBattle::spawn_prop(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner) {
    if (type < 0 || static_cast<size_t>(type) >= catalog_->types().size()) return {};
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(type);
    sp.owner = owner;
    sp.position = pos;
    sp.facing = facing;
    return mode.spawn(sp, 1.0f);
}

}  // namespace alamo::sim
