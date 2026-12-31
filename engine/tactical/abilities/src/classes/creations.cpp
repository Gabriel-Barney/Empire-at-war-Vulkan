#include "creations.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {

combat::ProjectileLaunch launch_of(const ClassCall& c) {
    combat::ProjectileLaunch l;
    l.shooter = c.o.combat_unit ? c.o.id : kNoObject;
    l.owner = c.o.owner;
    l.projectile = static_cast<uint32_t>(c.s.projectile);
    return l;
}

SpawnRequest creation_of(const ClassCall& c, SpawnPurpose purpose, Vec3 at, uint8_t ability_type) {
    SpawnRequest q;
    q.purpose = purpose;
    q.object_type = c.s.spawn_type;
    q.position = at;
    q.facing = facing_of(c.h, c.o);
    q.owner = c.o.owner;
    q.source = c.o.id;
    q.ability_type = ability_type;
    return q;
}

Vec3 target_position(const ClassCall& c, ObjectId target) {
    const combat::CombatSystem& cs = c.h.combat();
    return target != kNoObject && cs.has_unit(target) ? cs.position(target) : c.h.position(c.o);
}

}  // namespace alamo::tactical::abilities
