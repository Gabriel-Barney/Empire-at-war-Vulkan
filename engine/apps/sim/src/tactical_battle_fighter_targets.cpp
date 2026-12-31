#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

void TacticalBattle::feed_fighter_target(const Unit& u, const objects::ObjectStore& store) {
    mv::ObjectId addr = u.id;
    if (u.container < teams_.containers.size()) {
        const objects::ObjectId cid = teams_.containers[u.container].id;
        if (const mv::FighterSquad* s = movement_->fighter_squad(cid)) {
            if (s->members.empty() || s->members.front() != u.id) return;
            addr = cid;
        }
    }
    const auto live = [&](objects::ObjectId id) -> const Unit* {
        const Unit* x = id != objects::kNoObjectId ? unit_by_id(id) : nullptr;
        return x && x->alive && !x->retreated && store.alive(x->h) && combat_->has_unit(x->id) ? x : nullptr;
    };
    const int32_t me = store.owner(u.h);
    FighterTargetInputs in;
    if (live(combat_->ordered_target(u.id))) in.ordered = combat_->ordered_target(u.id);
    in.pushed = fighter_push(u, addr == u.id ? fighter_key(u) : addr, store);
    if (const Unit* g = live(combat_->attack_goal(u.id))) {
        in.goal = g->id;
        in.goal_hostile = combat_->is_enemy(me, store.owner(g->h));
    }
    mv::FighterTarget ft;
    const objects::ObjectId chosen = fighter_formation_target(in);
    if (chosen != objects::kNoObjectId && movement_->fighter_squad(chosen)) {  // a pushed squadron (a team: dogfight)
        ft.id = chosen;
        ft.hidden = fog_object_hidden(me, ft.id, true);
    } else if (const Unit* t = live(chosen)) {
        const mv::FighterSquad* ts = t->container < teams_.containers.size() ? movement_->fighter_squad(teams_.containers[t->container].id) : nullptr;
        if (ts) {
            ft.id = ts->id;
        } else {
            ft.id = t->id;
            const tactical::Vec3 p = combat_->position(t->id);
            ft.pos = {p.x, p.y, p.z};
            const tc::CombatData& cd = combat_->data();
            const uint32_t di = combat_->desc_index(t->id);
            if (di < cd.units.size()) {
                const tc::UnitDesc& ud = cd.units[di];
                ft.radius = ud.radius;
                const int32_t hp = combat_->ordered_target(u.id) == t->id ? combat_->ordered_hardpoint(u.id) : -1;
                if (hp >= 0 && static_cast<size_t>(hp) < ud.hardpoints.size() && ud.hardpoints[static_cast<size_t>(hp)] < cd.hardpoints.size() &&
                    combat_->hardpoint_targetable(t->id, static_cast<uint32_t>(hp))) {
                    const tactical::Vec3 l = cd.hardpoints[ud.hardpoints[static_cast<size_t>(hp)]].attach_offset;
                    const tactical::Vec3 f = combat_->facing(t->id);
                    float fx = f.x, fy = f.y;
                    const float len2 = fx * fx + fy * fy;
                    if (len2 > 0.0f) {
                        const float inv = 1.0f / dmath::sqrt(len2);
                        fx = fx * inv;
                        fy = fy * inv;
                    } else {
                        fx = 1.0f;
                        fy = 0.0f;
                    }
                    ft.hard_point = hp;
                    ft.pos = {p.x + (l.x * fx - l.y * fy), p.y + (l.x * fy + l.y * fx), p.z + l.z};
                }
            }
        }
        ft.hidden = fog_object_hidden(me, ft.id, true);
    }
    movement_->set_fighter_target(addr, ft);
}

// enter_idle (§4.7 step 4, 0x5c9ca0 -> 0x406370(team, null)): the squadron's team target is dropped - every member's
// TARGETING Set_Target(null), the hard points' targets too - so the targeting service rescans on its next due frame; the
// formation and its blocks are kept (§4.7, §4.9 step 3). S7 t25 (§4.10 D): enter_idle comes from the movement tick's
// EnterIdle events, raised only at its four retail call sites (Directed_Combat NoTarget, Moving path complete); the t22
// state-transition detection (which also caught the Dead_Stop / hyperspace ends) is gone. A member's ordered target that
// stands for its order's object block (the Attack / Attack_Move object) is kept [port: the block is the ordered slot];
// Provoke / Retarget orders (team targets only in retail) are dropped.
void TacticalBattle::fighter_enter_idle() {
    if (!space_ || !movement_) return;
    std::vector<objects::ObjectId> keys;  // first-seen order (event order)
    for (const mv::FighterEvent& e : movement_->fighter_events()) {
        if (e.kind != mv::FighterEvent::EnterIdle) continue;
        const Unit* u = unit_by_id(e.who);
        if (!u) continue;
        const objects::ObjectId key = fighter_key(*u);
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    }
    for (const objects::ObjectId key : keys) {
        std::span<const objects::ObjectId> members(&key, 1);
        if (const mv::FighterSquad* s = movement_->fighter_squad(key)) members = s->members;
        const FighterFormationRecord* r = fighter_formation(key);
        for (const objects::ObjectId m : members) {
            if (!combat_->has_unit(m) || combat_->current_target(m) == objects::kNoObjectId) continue;
            const objects::ObjectId o = combat_->ordered_target(m);
            if (o != objects::kNoObjectId && (o == combat_->attack_goal(m) || (r && o == r->goal_object))) continue;
            combat_->clear_targets(m);
        }
    }
}

objects::ObjectId TacticalBattle::fighter_combat_unit(objects::ObjectId id) const {
    for (const mv::FighterSquad& s : movement_->fighter_squads())
        if (s.id == id) return s.members.empty() ? objects::kNoObjectId : s.members.front();
    return id;
}

// The locomotor's orders (0x38d730) as combat attack orders, in event order: Provoke (§4.5 step 2.2) - squadron `who`
// attacks `target`, unless `who` has unit ability 0x29 (ION_CANNON_SHOT) or 0x22 (LUCKY_SHOT) active (0x39b950; the
// spec names them by number only); Retarget (§4.3) - container `who` attacks a dogfight-cell entry. Every live member
// of `who` (or `who` itself when it is a unit) is ordered at the target object (a squadron: its leader).
void TacticalBattle::forward_fighter_events() {
    for (const mv::FighterEvent& e : movement_->fighter_events()) {
        if (e.kind == mv::FighterEvent::EnterIdle) continue;  // fighter_enter_idle
        if (e.kind == mv::FighterEvent::Provoke && abilities_ && (abilities_->is_active(e.who, 0x29) || abilities_->is_active(e.who, 0x22)))
            continue;
        const objects::ObjectId tgt = fighter_combat_unit(e.target);
        if (tgt == objects::kNoObjectId || !combat_->has_unit(tgt) || !combat_->alive(tgt)) continue;
        auto order = [&](objects::ObjectId m) {
            if (m == tgt || !combat_->has_unit(m) || !combat_->alive(m)) return;
            if (!combat_->is_enemy(combat_->owner(m), combat_->owner(tgt))) return;
            combat_->order_attack(m, tgt);
        };
        bool squad = false;
        for (const mv::FighterSquad& s : movement_->fighter_squads())
            if (s.id == e.who) {
                squad = true;
                for (const mv::ObjectId m : s.members) order(m);
            }
        if (!squad) order(e.who);
    }
}

}  // namespace alamo::sim
