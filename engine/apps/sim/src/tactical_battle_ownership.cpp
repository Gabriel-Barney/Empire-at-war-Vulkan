#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"

namespace alamo::sim {

// --- end L1/S4 wave 2b ---

bool TacticalBattle::change_owner(TacticalMode& mode, objects::ObjectHandle h, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    if (!store.alive(h) || owner < 0) return false;
    const objects::ObjectId id = store.id(h);
    if (!abilities_ || !abilities_->has_object(id)) return false;
    const int32_t old_owner = store.owner(h);
    if (!store.set_owner(h, owner)) return false;
    mode.trees().set_owner(static_cast<tactical::EntityHandle>(id), owner);
    abilities_->set_owner(id, owner);
    l1_.change_owner(id, owner);  // L1 systems
    if (movement_) movement_->set_owner(id, owner);  // OI tactical: crush hostility
    fog_owner_changed(mode, h, old_owner);  // fog of war: REVEAL vf18 (owner: fog agent)
    s4_owner_changed(mode, id, old_owner, owner);  // S4: garrison owners (STORY_CAPTURE_HERO has no dispatcher: L1_S4_REMAINING §4.3)
    if (Unit* u = unit_by_id(id)) {
        if (owner == req_.info.defender) u->side = 0;
        else if (owner == req_.info.attacker) u->side = 1;
    }
    return true;
}

bool TacticalBattle::script_change_owner(TacticalMode& mode, objects::ObjectHandle h, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    if (!store.alive(h) || owner < 0) return false;
    if (!owner_change_one(mode, h, owner)) return false;
    team_change_owner(mode, store.id(h), owner);
    return true;
}

bool TacticalBattle::owner_change_one(TacticalMode& mode, objects::ObjectHandle h, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    if (change_owner(mode, h, owner)) return true;
    const objects::ObjectId id = store.id(h);
    const int32_t old_owner = store.owner(h);
    if (!store.set_owner(h, owner)) return false;
    mode.trees().set_owner(static_cast<tactical::EntityHandle>(id), owner);
    fog_owner_changed(mode, h, old_owner);
    s4_owner_changed(mode, id, old_owner, owner);
    return true;
}

// s78j t04 (TACTICAL_COMBAT §3.5 "Convert and its team rule" step 4, 0x38e5a0): Change_Owner spreads through a team by
// itself - a member calls it on its TEAM container, a container on each member in list order, and an object that already
// has the new owner returns at once. So after `id` (a member or the container) changed, the container follows, then
// every other live member ([port] list order = ascending id, as convert_container's spread in CombatSystem). The
// container's record (Container::owner: loss records, replenish spawns) follows too. CombatSystem::set_owner does not
// spread, so the host does it here for the Lua / story / AI Change_Owner paths.
void TacticalBattle::team_change_owner(TacticalMode& mode, objects::ObjectId id, int32_t owner) {
    objects::ObjectStore& store = mode.primary();
    uint32_t ci = kNoContainer;
    if (const Unit* u = unit_by_id(id)) {
        ci = u->container;
    } else {
        for (size_t c = 0; c < teams_.containers.size(); ++c)
            if (teams_.containers[c].id == id && !teams_.containers[c].removed) ci = static_cast<uint32_t>(c);
    }
    if (ci >= teams_.containers.size()) return;
    Container& ct = teams_.containers[ci];
    ct.owner = owner;
    if (ct.id != id && !ct.removed && store.alive(ct.h) && store.owner(ct.h) != owner) owner_change_one(mode, ct.h, owner);
    for (size_t i = 0; i < units_.size(); ++i) {  // owner_change_one does not add or remove units
        const Unit& m = units_[i];
        if (m.container != ci || m.id == id || !m.alive || m.retreated || !store.alive(m.h) || store.owner(m.h) == owner) continue;
        owner_change_one(mode, m.h, owner);
    }
}

int32_t TacticalBattle::container_owner(objects::ObjectId id) const {
    for (const Container& c : teams_.containers)
        if (c.id == id) return c.owner;
    return -1;
}

}  // namespace alamo::sim
