#pragma once
// What the ability bindings act on. Included by the binding files that ask the ability system.
#include "bind_objects_internal.hpp"

#if ALAMO_LUA_HAVE_ABILITIES
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::lua::object_bindings {

namespace ab = tactical::abilities;
// sp3 (AI lane): what an ability binding acts on - the live S9 system, or (ObjectBridge::lane_abilities) the frozen
// records of the AI slot with the writes queued through ObjectBridge::lane_write. The writes' same-call answers are then
// the records' dry runs (a tier-2 change of the lane, docs/SIMULATION.md "AI lane boundary rules"). `a->call()` as on a pointer.
class AbilityAccess {
public:
    AbilityAccess() = default;
    AbilityAccess(ab::AbilitySystem* live, ObjectBridge* b) : live_(live), b_(b) {}
    AbilityAccess(ObjectBridge* b, const objects::ObjectStore* st) : b_(b), st_(st) {}
    explicit operator bool() const { return b_ != nullptr; }
    const AbilityAccess* operator->() const { return this; }
    bool lane() const { return !live_; }

    bool has_ability(ObjectId id, uint8_t t) const { return live_ ? live_->has_ability(id, t) : bit(id, t, &LaneAbility::has); }
    bool is_ready(ObjectId id, uint8_t t, uint32_t frame) const { return live_ ? live_->is_ready(id, t, frame) : bit(id, t, &LaneAbility::ready); }
    // The bindings ask with (true, true) only, which is what the record holds.
    bool can_activate(ObjectId id, uint8_t t, bool recharge, bool nebula, uint32_t frame) const {
        return live_ ? live_->can_activate(id, t, recharge, nebula, frame) : bit(id, t, &LaneAbility::can);
    }
    bool is_active(ObjectId id, uint8_t t) const { return live_ ? live_->is_active(id, t) : bit(id, t, &LaneAbility::active); }
    bool is_autofire(ObjectId id, uint8_t t) const { return live_ ? live_->is_autofire(id, t) : bit(id, t, &LaneAbility::autofire); }
    ObjectId container_of(ObjectId id) const {
        if (live_) return live_->container_of(id);
        const LaneObject* o = rec(id);
        return o ? o->container : objects::kNoObjectId;
    }
    bool tractored(ObjectId id) const {
        if (live_) return live_->tractored(id);
        const LaneObject* o = rec(id);
        return o && o->tractored;
    }
    bool ion_stunned(ObjectId id, uint32_t frame) const {
        if (live_) return live_->combat().ion_stunned(id, frame);
        const LaneObject* o = rec(id);
        return o && o->ion_stunned;
    }
    // Are_Engines_Online's S9 share: not a combat unit, no ENGINE hard point, or one of them functioning.
    bool engines_online(ObjectId id) const {
        if (live_) {
            const tactical::combat::CombatSystem& cs = live_->combat();
            if (!cs.has_unit(id)) return true;
            bool any = false;
            for (uint32_t i = 0; i < cs.hardpoint_count(id); ++i)
                any = any || cs.hardpoint_kind(id, i) == tactical::combat::HardpointKind::Engine;
            return !any || cs.live_hardpoints(id, tactical::combat::HardpointKind::Engine) > 0;
        }
        const LaneObject* o = rec(id);
        return !o || !o->combat || !o->engine_hardpoints || o->engines_live;
    }
    int32_t immobilize_count(ObjectId id) const {
        if (live_) return live_->immobilize_count(id);
        const LaneObject* o = rec(id);
        return o ? o->immobilize : 0;
    }

    // ---- writes ----
    void set_autofire(std::span<const ObjectId> ids, uint8_t t, bool on) const {
        if (live_) return live_->set_autofire(ids, t, on);
        send(make(LaneWriteOp::SetAutofire, ids, t, on));
    }
    uint32_t set_unit_ability_mode(std::span<const ObjectId> ids, uint8_t t, bool on, uint32_t frame,
                                   ObjectId target = objects::kNoObjectId) const {
        if (live_) return live_->set_unit_ability_mode(ids, t, on, frame, target);
        LaneWrite w = make(LaneWriteOp::AbilityMode, ids, t, on);
        w.target = target;
        w.value = static_cast<int32_t>(predicted(ids, t, on ? &LaneAbility::mode_on : &LaneAbility::mode_off));
        send(w);
        return static_cast<uint32_t>(w.value);
    }
    uint32_t targeted_ability(std::span<const ObjectId> users, uint8_t t, ObjectId target, int32_t hp, uint32_t frame) const {
        if (live_) return live_->targeted_ability(users, t, target, hp, frame);
        LaneWrite w = make(LaneWriteOp::Targeted, users, t, false);
        w.target = target;
        const objects::ObjectHandle th = target == objects::kNoObjectId ? objects::ObjectHandle{} : st_->find(target);
        w.value = static_cast<int32_t>(st_->alive(th) ? predicted(users, t, &LaneAbility::targeted) : 0u);
        send(w);
        return static_cast<uint32_t>(w.value);
    }
    // Activate_Ability's position families on a Dummy_Barrage_Target the host spawns at `p` (ObjectBridge::
    // spawn_ability_target): the jet pack's mode on with the dummy, else the targeted ability at it. `spawned` false: the
    // host refused the dummy (live only; the lane predicts it spawns).
    uint32_t dummy_ability(std::span<const ObjectId> users, uint8_t t, bool jet, Vec3 p, int32_t owner, uint32_t frame, bool& spawned) const {
        spawned = true;
        if (live_) {
            const ObjectId dummy = b_->spawn_ability_target(p, owner);
            if (dummy == objects::kNoObjectId) {
                spawned = false;
                return 0;
            }
            return jet ? live_->set_unit_ability_mode(users, t, true, frame, dummy) : live_->targeted_ability(users, t, dummy, -1, frame);
        }
        LaneWrite w = make(LaneWriteOp::DummyAbility, users, t, jet);
        w.owner = owner;
        w.p = p;
        w.value = static_cast<int32_t>(predicted(users, t, jet ? &LaneAbility::mode_on : &LaneAbility::targeted));
        send(w);
        return static_cast<uint32_t>(w.value);
    }
    void force_recharge(ObjectId id, uint8_t t, float seconds) const {
        if (live_) {
            live_->force_recharge(id, t, seconds);
            return;
        }
        LaneWrite w = make(LaneWriteOp::ForceRecharge, std::span<const ObjectId>(&id, 1), t, false);
        w.seconds = seconds;
        send(w);
    }
    void reset_counters(ObjectId id) const {  // every ability id (Reset_Ability_Counter)
        if (live_) {
            live_->reset_counters(id);
            return;
        }
        send(make(LaneWriteOp::ResetCounter, std::span<const ObjectId>(&id, 1), 0, false));
    }
    void unlock_movement(ObjectId id, uint32_t frame) const {
        if (live_) {
            live_->lock_movement(id, false, frame);
            return;
        }
        send(make(LaneWriteOp::UnlockMovement, std::span<const ObjectId>(&id, 1), 0, false));
    }

private:
    ab::AbilitySystem* live_ = nullptr;
    ObjectBridge* b_ = nullptr;
    const objects::ObjectStore* st_ = nullptr;

    const LaneObject* rec(ObjectId id) const {
        const LaneObject* o = b_->lane_abilities->find(id);
        return o && o->abilities ? o : nullptr;
    }
    bool bit(ObjectId id, uint8_t t, uint8_t LaneAbility::*f) const {
        const LaneObject* o = rec(id);
        const LaneAbility* a = o ? b_->lane_abilities->ability(*o, t) : nullptr;
        return a && a->*f;
    }
    uint32_t predicted(std::span<const ObjectId> ids, uint8_t t, uint8_t LaneAbility::*f) const {
        uint32_t n = 0;
        for (const ObjectId id : ids) n += bit(id, t, f) ? 1u : 0u;
        return n;
    }
    LaneWrite make(LaneWriteOp op, std::span<const ObjectId> ids, uint8_t t, bool on) const {
        LaneWrite w;
        w.op = op;
        w.type = t;
        w.on = on ? 1 : 0;
        w.ids.assign(ids.begin(), ids.end());
        if (!ids.empty()) {
            const objects::ObjectHandle h = st_->find(ids.front());
            w.owner = st_->exists(h) ? st_->owner(h) : -1;
        }
        return w;
    }
    void send(const LaneWrite& w) const {
        if (b_->lane_write) b_->lane_write(w);
    }
};

}  // namespace alamo::lua::object_bindings
#endif
