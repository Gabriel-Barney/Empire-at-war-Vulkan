// #1205: the TURRET of battle units without a movement unit (land turret structures, space defense satellites). The
// TURRET behaviour (service 0x632270: aim 0x632050 + motion 0x631210, behaviour interval 1) is the object's, so these
// slew as MovementSystem::tick_turrets slews the movers (alamo/tactical/movement/turret.hpp), and the targeting service
// reads their aim state through BattleHooks::turret_aim_state (3 while slewing, 4 once aimed).
#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "tactical_battle_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

void TacticalBattle::structure_turret_service(const objects::ObjectStore& store) {
    if (!combat_) return;
    const float now = static_cast<float>(frame_) / 30.0f;  // seconds, as tick_turrets
    const objects::GameObjectTypes& types = catalog_->types();
    const auto less = [](const StructureTurret& r, objects::ObjectId id) { return r.id < id; };
    for (const Unit& u : units_) {
        if (u.movable || !u.alive || u.retreated || !store.alive(u.h) || !combat_->has_unit(u.id)) continue;
        auto it = std::lower_bound(visuals_.structure_turrets.begin(), visuals_.structure_turrets.end(), u.id, less);
        if (it == visuals_.structure_turrets.end() || it->id != u.id) {
            // first service: the type's turret (unit_params.cpp: TURRET with Turret_Rotate_Speed > 0), at its rest angle
            StructureTurret r;
            r.id = u.id;
            if (u.type < types.size()) {
                const mv::UnitDesc d = mv::unit_desc_from_type(types, static_cast<objects::TypeIndex>(u.type));
                r.on = d.turret;
                r.speed = d.turret_speed;
                r.extent = d.turret_extent;
                r.rest_delay = d.turret_rest_delay;
                for (size_t k = 0; k < 3; ++k) r.rest[k] = r.s.cur[k] = r.s.tgt[k] = d.turret_rest[k];
            }
            it = visuals_.structure_turrets.insert(it, r);
        }
        StructureTurret& r = *it;
        if (!r.on) continue;
        // the aim point: the current combat target (Engagement::turret_aim)
        const tc::ObjectId t = combat_->current_target(u.id);
        const bool has_aim = t != tc::kNoObject && combat_->has_unit(t) && combat_->alive(t);
        const tactical::Vec3 at = has_aim ? combat_->position(t) : tactical::Vec3{};
        const Vec3 p = store.position(u.h);
        mv::TurretParams tp;
        tp.speed = r.speed;
        tp.extent = r.extent;
        tp.rest_delay = r.rest_delay;
        tp.rest = r.rest;
        mv::turret_step(r.s, tp, has_aim, at.x, at.y, at.z, p.x, p.y, p.z, yaw_of(store.facing(u.h)), now);
    }
}

const TacticalBattle::StructureTurret* TacticalBattle::structure_turret(objects::ObjectId id) const {
    const auto it = std::lower_bound(visuals_.structure_turrets.begin(), visuals_.structure_turrets.end(), id,
                                     [](const StructureTurret& r, objects::ObjectId x) { return r.id < x; });
    return it == visuals_.structure_turrets.end() || it->id != id || !it->on ? nullptr : &*it;
}

int8_t TacticalBattle::structure_turret_aim(objects::ObjectId id) const {
    const StructureTurret* r = structure_turret(id);
    return r ? mv::turret_aim_state(r->s, r->extent) : int8_t{-1};
}

float TacticalBattle::structure_turret_yaw(objects::ObjectId id) const {
    const StructureTurret* r = structure_turret(id);
    return r ? r->s.cur[2] : 0.0f;
}

void TacticalBattle::structure_turret_hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(visuals_.structure_turrets.size()));
    for (const StructureTurret& r : visuals_.structure_turrets) {
        h.i32(r.id);
        h.boolean(r.on);
        if (!r.on) continue;
        for (size_t k = 1; k < 3; ++k) {
            h.f32(r.s.cur[k]);
            h.f32(r.s.tgt[k]);
        }
        h.f32(r.s.idle);
        h.boolean(r.s.hold);
        h.boolean(r.s.aim);
    }
}

}  // namespace alamo::sim
