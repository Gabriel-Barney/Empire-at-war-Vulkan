// Starbase_Upgrade_Ability (legacy docs/re/STATION_HANGARS_SOUND.md §1.1, update 0x70ec20): the skirmish station upgrade.
// Armed when the upgrade object is created; on the first service (interval 2, first due = synced Get_Int(now, now + 2) at the
// SAP init) it asks the host for the station's Next_Level_Base (SpawnPurpose::StationUpgrade) and then for the upgrade
// object's silent removal (AbilityEventKind::RemoveSilently), whether or not a station was found. One-shot.
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId, int32_t) {
    c.sp.applied = 1;
    c.sp.phase = 0;
    return true;
}

// §1.2 step 1: the object itself when it is a station, else its parent container (+0x2b0) when that is one.
ObjectId station_of(const ClassHost& h, const AbilityObject& o) {
    const combat::CombatSystem& cs = h.combat();
    const auto is_station = [&](ObjectId id) {
        return id != kNoObject && h.alive_unit(id) && cs.data().units[cs.desc_index(id)].repairs_hardpoints;
    };
    ObjectId st = kNoObject;
    if (is_station(o.id)) st = o.id;
    else if (h.host().upgrade_container) st = h.host().upgrade_container(o.id);
    else if (is_station(o.container)) st = o.container;
    else  // [port] no host query: the owner's lowest-id live station
        for (size_t i = 0; i < cs.unit_count() && st == kNoObject; ++i)
            if (const ObjectId u = cs.unit_id_at(i); is_station(u) && cs.owner(u) == o.owner) st = u;
    return is_station(st) ? st : kNoObject;
}

void update(ClassCall& c) {  // once (SAP +0x230), then Kill(upgrade object, flag 1) whatever happened
    if (c.sp.phase != 0) return;
    c.sp.phase = 1;
    if (const ObjectId st = station_of(c.h, c.o); st != kNoObject) {  // steps 2-11 are the host's
        SpawnRequest q;
        q.purpose = SpawnPurpose::StationUpgrade;
        q.position = c.h.combat().position(st);
        q.facing = c.h.combat().facing(st);
        q.owner = c.h.combat().owner(st);
        q.source = st;
        q.target = c.o.id;
        c.h.request_spawn(q);
        c.sp.target = st;
    }
    c.h.event(AbilityEventKind::RemoveSilently, 0, c.o.id, kNoObject, c.frame);
}

}  // namespace

const ClassRules kStarbaseUpgradeRules{.apply = apply, .update = update, .service_frames = 2, .automatic = true};

}  // namespace alamo::tactical::abilities
