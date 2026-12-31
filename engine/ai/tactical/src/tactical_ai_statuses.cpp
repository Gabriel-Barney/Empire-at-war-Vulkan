#include "tactical_ai_impl.hpp"

namespace alamo::ai::tactical {

// ================================================================ statuses

void TacticalAiWorld::Impl::service_statuses(int32_t player) {
    std::vector<int32_t> ids;
    for (const auto& [id, s] : statuses)
        if (!s.finished && script_player(s.plan) == player) ids.push_back(id);
    for (const int32_t id : ids) {
        const auto it = statuses.find(id);
        if (it == statuses.end() || it->second.finished) continue;
        for (int k = 0; k < 50 && !it->second.finished; ++k)
            if (!step_status(it->second)) break;
    }
    for (auto s = statuses.begin(); s != statuses.end();)
        s = (s->second.finished && plans.find(s->second.plan) == plans.end()) ? statuses.erase(s) : std::next(s);
    // No_Units_Remaining is raised from the removal signals (refresh, release, production failure), not polled here.
}

bool TacticalAiWorld::Impl::step_status(StatusRec& s) {
    auto finish = [&s](bool ok) {
        s.finished = true;
        s.result = ok ? lua::AiStatusResult::True : lua::AiStatusResult::False;
        return false;
    };
    TfRec* t = tf_rec(s.tf);
    switch (s.kind) {
        case StatusKind::Done: return finish(true);
        case StatusKind::Failed: return finish(false);
        case StatusKind::ProduceForce:
            if (!t) return finish(false);
            prune_tf(*t);
            // AI_GALACTIC_3 §1.11 / §1.11.1: a started tactical build registers the unit with the plan and waits for it.
            // A finished build (signal 0x22, production_completed) ends its entry with no event. An entry whose
            // builder is gone is the queue cancel (signal 3, re-validation 0x497140): Production_Failed(tf, type), then
            // the No_Units_Remaining test. [port] The other cancel causes (build limit, prerequisites lost) are not seen
            // here, and the TF's wanted-list erase quirk of 0x5fdd90 is not modelled (the port keeps no wanted list).
            if (const size_t before = t->producing.size(); before > 0) {
                // a builder replaced by a station upgrade keeps the entry, at the new station (the host
                // retargets the queue, STATION_HANGARS_SOUND §1.2 steps 7-8).
                for (auto& e : t->producing)
                    if (!store.alive(store.find(e.second)))
                        if (const int32_t r = battle().replaced_builder(e.second); r >= 0) e.second = r;
                std::vector<int32_t> cancelled;
                for (const auto& e : t->producing)
                    if (!store.alive(store.find(e.second))) cancelled.push_back(e.first);
                t->producing.erase(std::remove_if(t->producing.begin(), t->producing.end(),
                                                  [this](const std::pair<int32_t, int32_t>& e) { return !store.alive(store.find(e.second)); }),
                                   t->producing.end());
                for (const int32_t type : cancelled) {
                    lua::AiEventArg a;
                    a.kind = lua::AiEventArg::String;
                    a.text = type_name(type);
                    const TfRec copy = *t;
                    tf_event(copy, "Production_Failed", {a});
                }
                if (t->producing.size() < before) units_lost(*t);  // a build entry failed
            }
            if (!t->producing.empty()) return false;
            if (logging()) guard_diag.produced.emplace(t->id, now);  // #442 diagnostic: Produce_Force returns
            return finish(true);  // §1.11.1: ProduceForceBlockStatus Result is the base true, finished or cancelled
        case StatusKind::Move: {
            if (!t && s.unit) {  // L1 final: one-unit move (Explore_Area on an object)
                if (!store.alive(s.unit)) return finish(false);
                if (now <= s.started) return false;
                const TacticalAiObject* f = fact(id_of(s.unit));
                return (f && f->moving) ? false : finish(true);
            }
            if (!t) return finish(false);
            prune_tf(*t);
            if (t->units.empty()) {
                if (s.target >= 0) block_end_log(s, *t, "task force empty");
                return finish(false);
            }
            if (s.target >= 0) return step_object_block(s, *t);
            if (now <= s.started) return false;
            for (const ObjectHandle u : t->units) {
                if (!listed(s, id_of(u))) continue;  // taken out by signal 0xb (or joined after the order)
                const TacticalAiObject* f = fact(id_of(u));
                if (f && f->moving) return false;
            }
            return finish(true);
        }
        case StatusKind::SpaceReinforce: return false;  // advanced only by the Lua poll (status_finished)
        case StatusKind::Reinforce: return false;       // advanced by the signal 0x19 records (reinforcements_unloaded)
        case StatusKind::Explore: {
            // aitac t07 (§2.3.1): 0x10 / 0x1a of a unit (dead, or another owner) take it out of the list; signal 10 (the
            // formation arrived) asks for a new pick, made at this poll (IsFinished 0x6b04a0); Result is true.
            // [port] Arrival = a listed unit was seen moving after the last order (`direction` 1; 0 at the order) and now
            // none is: a move that never starts (an unreachable point) gets no arrival, as retail gets no signal 10.
            const int32_t owner = s.members.empty() ? -1 : store.owner(store.find(s.members.front()));
            // A unit another task force collected (a newer TF order of this AI raises 0xb on it, §33.3) leaves too.
            const TfRec* ft = s.tf >= 0 ? tf_rec(s.tf) : nullptr;
            std::erase_if(s.members, [&](int32_t id) {
                const ObjectHandle h = store.find(id);
                if (!store.alive(h) || store.dying(h) || (owner >= 0 && store.owner(h) != owner)) return true;
                if (s.tf < 0) return false;
                if (!ft) return true;
                const ObjectHandle team = store.container(h);
                return std::find(ft->units.begin(), ft->units.end(), h) == ft->units.end() &&
                       (!team || std::find(ft->units.begin(), ft->units.end(), team) == ft->units.end());
            });
            if (!s.lists && now > s.last_order) {
                bool moving = false;
                for (const int32_t id : s.members)
                    if (const TacticalAiObject* f = fact(id); f && f->moving) moving = true;
                if (moving) s.direction = 1;
                else if (s.direction == 1 && !s.members.empty()) s.lists = true;
            }
            if (s.lists) explore_pick(s);
            if (s.finished) s.result = lua::AiStatusResult::True;
            return false;
        }
        case StatusKind::Ambush:
        case StatusKind::Ability: return false;  // S7 t21 / S7 t15 A1: advanced by the object signals (status_signals)
        case StatusKind::AttackTarget: {
            const ObjectHandle h = store.find(s.target);
            if (!store.alive(h)) return finish(true);
            if (!t) return finish(false);
            prune_tf(*t);
            if (t->units.empty()) return finish(false);
            return false;
        }
        case StatusKind::Guard: {
            // a1h t02 (A1_READINGS §33.2): passive, Result = the BlockingStatus default (nil). An object guard finishes when
            // the object dies or the TF is empty, and stays open after arrival (the battle host's movement follows the
            // object, §33.4); a position guard finishes when every unit has arrived. A newer order of the TF finishes it
            // too (supersede). aitac t05 (§33.2): the object's new order (0xb, movement_block_signal) or its turning hostile
            // to the TF's owner (0x1a, the guard mode bit 0x02; an owner change seen by polling) ends it too.
            auto end = [&s] {
                s.finished = true;
                s.result = lua::AiStatusResult::Nil;
                return false;
            };
            if (!t) return end();
            prune_tf(*t);
            if (t->units.empty()) return end();
            if (s.target >= 0) {
                const ObjectHandle target = store.find(s.target);
                if (!store.alive(target)) return movement_target_destroyed(s);
                const int32_t owner = store.owner(target);
                if (owner != s.target_owner) {
                    s.target_owner = owner;
                    if (owner >= 0 && owner != t->player && w.rel(t->player, owner) == 1) return end();
                }
                return false;
            }
            if (now <= s.started) return false;
            for (const ObjectHandle u : t->units) {
                if (!listed(s, id_of(u))) continue;  // taken out by signal 0xb (or joined after the order)
                const TacticalAiObject* f = fact(id_of(u));
                if (f && f->moving) return false;
            }
            return end();
        }
    }
    return false;
}

// A1_READINGS §33.2.3 (0x739890): finish the movement block before notifying its plan.
// Keep the port's true result on a space attack-move death (0x6af930 [M]). Guards and land moves return nil.
bool TacticalAiWorld::Impl::movement_target_destroyed(StatusRec& s) {
    s.finished = true;
    const bool space = cfg.mode == TacticalMode::Space;
    s.result = space && s.kind == StatusKind::Move ? lua::AiStatusResult::True : lua::AiStatusResult::Nil;
    if (space) plan_event(s.plan, "Current_Target_Destroyed");
    return false;
}

void TacticalAiWorld::Impl::block_end_log(const StatusRec& s, const TfRec& t, const char* why) {
    if (!cfg.log_decisions) return;
    const PerceptionObject* o = object(s.target);
    char buf[160];
    std::snprintf(buf, sizeof buf, "plan %d tf %s attack-move block on obj %d %s/p%d ended: %s", s.plan, t.name.c_str(), s.target,
                  o ? type_name(o->type).c_str() : "?", o ? o->owner : -1, why);
    decide(t.player, buf);
}

// An Attack_Move to an OBJECT (0x73c4f0; Move_To keeps no object, tf_tactical_order) - A1_READINGS §33.2 modes 0 / 1,
// §33.2.1 / §33.2.2, AI_TACTICAL §7.7.3 item 1. Passive (the battle host's movement follows the object, §33.4).
// Land Result is nil in every case (0x17d070), target death included. It finishes
//   * at once when the object dies (signal 0x10) or its owner changed and it is no longer hostile (0x1a with the attack
//     flag, which every TF Attack_Move on an object sets) [port: the owner change is polled once per status service];
//   * when every unit of its all-units list (`members`, the TF units at the order) has left the task force;
//   * in the pending-empty test: object no longer hostile (0x39a4e0: owner relation to the TF player == 1), fails
//     0x5680b0 (TacticalAiObject::valid_target), or fogged for the TF player (real fog, force 1) while its type has
//     neither *_State_Visible_Under_FOW flag. Otherwise it stays open after arrival.
// The pending list is filled once, at the order (issue_move: the moved units, refused attack orders excluded). A unit
// leaves it once: on arrival [port: the first service after the order frame that sees it without a movement goal stands
// in for its formation's signal 10] or when it leaves the task force (0xb / 0x10 / 0x1a of the unit); a later re-path
// never re-adds it. The pending-empty test runs when a removal empties the list (arrival or a unit leaving); with an
// empty list from the start (every attack order refused) it runs only when a unit leaves.
bool TacticalAiWorld::Impl::step_object_block(StatusRec& s, const TfRec& t) {
    auto end = [&](const char* why) {
        block_end_log(s, t, why);
        s.finished = true;
        s.result = lua::AiStatusResult::Nil;
        return false;
    };
    const ObjectHandle h = store.find(s.target);
    if (!store.alive(h)) {
        block_end_log(s, t, "target destroyed");
        return movement_target_destroyed(s);
    }
    const int32_t owner = store.owner(h);
    const bool hostile = owner >= 0 && owner != t.player && w.rel(t.player, owner) == 1;
    if (owner != s.target_owner) {
        s.target_owner = owner;
        if (!hostile) return end("target owner changed, no longer hostile");
    }
    const auto in_tf = [&](int32_t id) {
        for (const ObjectHandle u : t.units)
            if (id_of(u) == id) return true;
        return false;
    };
    bool test = false;
    // units that left the task force leave both lists (0xb / 0x10 / 0x1a of a unit)
    const size_t members_before = s.members.size();
    std::erase_if(s.members, [&](int32_t id) { return !in_tf(id); });
    const bool left = s.members.size() < members_before;
    const size_t pending_before = s.pending.size();
    std::erase_if(s.pending, [&](int32_t id) { return !in_tf(id); });
    if (left && s.pending.empty()) test = true;
    // arrival (signal 10 stand-in): each pending unit leaves once
    if (now > s.started) {
        std::erase_if(s.pending, [&](int32_t id) {
            const TacticalAiObject* f = fact(id);
            return !f || !f->moving;
        });
        if (pending_before > 0 && s.pending.empty()) test = true;
    }
    if (s.members.empty()) return end("all units gone");
    if (!test || !s.pending.empty()) return false;
    if (!hostile) return end("arrived, target not hostile");
    const TacticalAiObject* f = fact(s.target);
    const PerceptionObject* o = object(s.target);
    if (!f || !o || !o->alive || !f->valid_target) return end("arrived, target not targetable");
    if (!f->applies.last_state_visible_under_fow && !f->applies.initial_state_visible_under_fow && w.object_fogged &&
        w.object_fogged(t.player, s.target))
        return end("arrived, target fogged");
    return false;
}

}  // namespace alamo::ai::tactical
