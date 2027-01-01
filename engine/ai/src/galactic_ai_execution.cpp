#include "galactic_ai_impl.hpp"

#include "alamo/ai/ai_free_store_path.hpp"

namespace alamo::ai {

// ================================================================ execution: units, statuses

int32_t GalacticAiWorld::Impl::new_status(int32_t plan, int32_t tf, StatusKind kind) {
    StatusRec s;
    s.id = next_status++;
    s.plan = plan;
    s.tf = tf;
    s.kind = kind;
    s.started = now;
    if (kind == StatusKind::Done) {
        s.finished = true;
        s.result = lua::AiStatusResult::True;
    }
    statuses.emplace(s.id, s);
    return s.id;
}

void GalacticAiWorld::Impl::prune_tf(TaskForceRec& tf) {
    auto& u = tf.units;
    const size_t before = u.size();
    const auto lost = [this, &tf](ObjectHandle h) { return !store.alive(h) || store.owner(h) != tf.player; };
    // a2m t03 (A2M_T08_T10_T14_RE t10.3, vf +0x188 -> 0x5ff610) [H]: a removed member erases the first TF +0x60 entry of its
    // type. Since the TF starts with one entry per selection (A2M_T03_PRODUCE_FORCE_CLAIMS Q1), this matters for members
    // added before Produce_Force turned the entries into build tasks. [port] A member whose slot is already flushed is
    // typed by its PotentialPlan selection (type, unit); one that was not selected is then skipped.
    const PotentialPlanRec* pp = nullptr;
    if (const auto pit = plans.find(tf.plan); pit != plans.end())
        if (const auto ppit = pps.find(pit->second.pp); ppit != pps.end()) pp = &ppit->second;
    for (const ObjectHandle h : u) {
        if (!lost(h)) continue;
        uint32_t type = gal::kNoIndex;
        if (store.exists(h)) {
            type = store.type(h);
        } else if (pp) {
            for (const PpSelection& s : pp->sel)
                if (s.unit == h) type = s.type;
        }
        const auto w = std::find(tf.wanted.begin(), tf.wanted.end(), type);
        if (w == tf.wanted.end()) continue;
        const auto k = w - tf.wanted.begin();
        tf.wanted.erase(w);
        if (static_cast<size_t>(k) < tf.wanted_source.size()) tf.wanted_source.erase(tf.wanted_source.begin() + k);
    }
    for (const ObjectHandle h : u)
        if (lost(h)) lost_members.emplace_back(tf.id, h);  // bkg2 b0099: event 2 at the drain
    u.erase(std::remove_if(u.begin(), u.end(), lost), u.end());
    // a member removed (0x10) or no longer the player's (0x1a) reached the TF base handler 0x5fe5d0.
    if (u.size() < before && std::find(lost_tfs.begin(), lost_tfs.end(), tf.id) == lost_tfs.end()) lost_tfs.push_back(tf.id);
}

// a2m t10 (A2M_T08_T10_T14_RE t10.3) [H]: an entry counts as a real unit when its type is not Is_Named_Hero (+0x13), not
// Is_Generic_Hero (+0x14), not Is_Special_Weapon_In_Space (+0x1e) and has no Land LOBBING_SUPERWEAPON (0x37).
bool GalacticAiWorld::Impl::counted_entry_type(uint32_t type) const {
    if (type >= tinfo.size()) return true;
    const GalacticAiTypeInfo& t = tinfo[type];
    return !t.hero && !t.generic_hero && !t.special_weapon_space && !t.lobbing_superweapon;
}

// a2m t10 (A2M_T08_T10_T14_RE t10.3 / t10.8) [H]: after the member's removal (vf +0x188 erases the first TF +0x60 entry
// of its company type), the base handler 0x5fe5d0 raises event 7 No_Units_Remaining unless a remaining entry has a
// counted type; it runs on every such signal, so a TF left with only heroes / special weapons gets the event again on each
// further loss. The TF +0x60 entries are the plan solve's planned units (0x66fb30 -> 0x5f9fd0), so the port reads them
// as the members (their company type: the member object's own type [port]), the wanted types not yet given build tasks
// and the build tasks still Queued / Producing. [port] Raised at the drain within the frame of the prune that saw the
// loss (the execution service's claim_units sweep, or a binding's prune), not inside the simulation step. [L] Retail's
// other senders (a fleet object the TF still listens to, the saboteur exit at frame 248) are not modelled.
// bkg2 b0099 (A2M_T08_T10_T14_RE t10.3, base handler step 1) [H]: before that test, each removed member raises event 2
// Unit_Destroyed (argument: the member) synchronously; a handler may end the plan, which skips the event 7 test.
// [port] All the TF's removals of the prune are raised first, then one event 7 test (retail tests after each signal).
void GalacticAiWorld::Impl::drain_lost_members() {
    while (!lost_tfs.empty()) {
        const int32_t id = lost_tfs.front();
        lost_tfs.erase(lost_tfs.begin());
        auto it = tfs.find(id);
        if (it == tfs.end()) continue;
        auto pit = plans.find(it->second.plan);
        if (pit == plans.end() || pit->second.ended) continue;
        prune_tf(it->second);
        std::vector<ObjectHandle> removed;
        for (const auto& [t, h] : lost_members)
            if (t == id) removed.push_back(h);
        lost_members.erase(std::remove_if(lost_members.begin(), lost_members.end(), [id](const auto& e) { return e.first == id; }),
                           lost_members.end());
        for (const ObjectHandle h : removed) {
            it = tfs.find(id);
            if (it == tfs.end()) break;
            pit = plans.find(it->second.plan);
            if (pit == plans.end() || pit->second.ended) break;
            lua::AiEventArg a;
            a.kind = lua::AiEventArg::Object;
            a.object = h;
            const TaskForceRec copy = it->second;
            tf_event(copy, PlanEvent::UnitDestroyed, {a});
        }
        it = tfs.find(id);
        if (it == tfs.end()) continue;
        pit = plans.find(it->second.plan);
        if (pit == plans.end() || pit->second.ended) continue;
        TaskForceRec& tf = it->second;
        bool counted = false;
        for (const ObjectHandle u : tf.units) counted = counted || counted_entry_type(store.type(u));
        for (const uint32_t ty : tf.wanted) counted = counted || counted_entry_type(ty);
        for (const int32_t b : tf.builds) {
            const auto bit = builds.find(b);
            counted = counted || (bit != builds.end() &&
                                  (bit->second.state == BuildState::Queued || bit->second.state == BuildState::Producing) &&
                                  counted_entry_type(bit->second.type));
        }
        if (counted) continue;
        if (tf.units.empty()) tf.no_units_sent = true;  // the empty-TF sweep in claim_units does not raise it again
        decide(tf.player, "tf " + tf.name + " no units remaining (" + std::to_string(tf.units.size()) + " uncounted)");
        const TaskForceRec copy = tf;
        tf_event(copy, PlanEvent::NoUnitsRemaining, {});
    }
    lost_members.clear();  // entries of a TF or plan that ended before its turn
}

// Add_Force 0x6cd1a0 (A2L_T01_RE_ANSWERS Q8.2 step 1) [H]: the unit joins the member list (add order); while TF +0x120
// is null it becomes the unit's parent fleet, when that parent is a fleet (a unit on a surface elects nothing). Later
// adds do not change it. bkg2 b0097: `elect` false is the port's early join of a sync-move claim, whose Add_Force retail
// runs only at the unit's departure (Q2F_T09_RE_ANSWERS Q2.4: PRE_PATH_SEPERATE / PRODUCTION_END); the departure then
// elects through tf_elect.
void GalacticAiWorld::Impl::tf_join(TaskForceRec& tf, ObjectHandle u, bool elect) {
    tf.units.push_back(u);
    if (elect) tf_elect(tf, fleet_of_unit(u));
}

// Set-if-null 0x6d05c0 (BKG1_RE_ANSWERS 1.1 items 2-3) [H]: while TF +0x120 is null, a live fleet becomes the
// FleetObject. Callers: Add_Force (tf_join), the Launch_Units block's signal 5 (0x72c130: the fleet a launched member
// formed into) and the build task's TRANSPORTS_TO_ORBIT signal 5 (0x649be0); the port calls it right after the launch,
// since its fleet orders run synchronously.
void GalacticAiWorld::Impl::tf_elect(TaskForceRec& tf, uint32_t f) {
    // A dead stored fleet is dropped first (retail clears it on 0x10 at once and re-elects in member order).
    if (tf.fleet != gal::kNoFleet) tf_fleet_object(tf);
    if (tf.fleet != gal::kNoFleet || f == gal::kNoFleet) return;
    if (f < sim.fleets().size() && sim.fleets()[f].alive && !sim.fleets()[f].contents.empty()) tf.fleet = f;
}

// A surface member launched for its task force: launch_and_form, then the signal-5 election of the fleet it is in.
bool GalacticAiWorld::Impl::tf_launch(TaskForceRec& tf, PlanetIndex p, ObjectHandle u, uint32_t fleet) {
    const bool ok = launch_and_form(tf.player, p, u, fleet);
    if (ok) tf_elect(tf, fleet_of_unit(u));
    return ok;
}

// TF +0x120 as stored state (bkg1 b0098, BKG1_RE_ANSWERS 1.1 / 1.4) [H]: retail never elects when the field is read.
// Signal 0x10 handler 0x6cf810: (a) no member left -> null; (b) a FleetObject that is gone (destroyed, merged away or
// emptied: the sim removes an emptied fleet at once, so "not being removed" reads as alive with contents) is dropped and
// re-elected as the parent fleet of the first member (member order) in a live fleet; with the field already null, 0x10
// elects nothing. 0x1b never re-elects, so a FleetObject that lives on without any TF member keeps its place and Move_To
// moves it. [port] The 0x10 handling runs where the field is read and in the per-service sweep (claim_units), not on the
// signal itself; the members' fleets in between do not change outside the AI's own orders.
uint32_t GalacticAiWorld::Impl::tf_fleet_object(TaskForceRec& tf) {
    if (tf.fleet == gal::kNoFleet) return tf.fleet;
    bool member = false;
    for (const ObjectHandle u : tf.units) member = member || store.alive(u);
    if (!member) {  // 0x6d0320 / 0x6d0370 / 0x10 (a): the member list emptied
        tf.fleet = gal::kNoFleet;
        return tf.fleet;
    }
    const auto fleets = sim.fleets();
    auto live = [&fleets](uint32_t f) { return f < fleets.size() && fleets[f].alive && !fleets[f].contents.empty(); };
    if (live(tf.fleet)) {
        // [port] The launches into a shared orbit fleet (launch_and_form with kNoFleet: no company transports) stand in
        // for retail's new fleet (op 0). When no member is in the stored fleet and no live member is in any fleet (they
        // landed), retail's own launch fleet would have emptied and died (0x10, nothing to re-elect), so the stored fleet
        // is dropped. A member that moved on to another fleet (0x1b) keeps the stored fleet in place.
        bool in_fo = false, in_any = false;
        for (const ObjectHandle u : tf.units) {
            if (!store.alive(u)) continue;
            const uint32_t uf = fleet_of_unit(u);
            in_fo = in_fo || uf == tf.fleet;
            in_any = in_any || uf != gal::kNoFleet;
        }
        if (in_fo || in_any) return tf.fleet;
    }
    tf.fleet = gal::kNoFleet;  // 0x10 (b): dropped, then re-elected
    for (const ObjectHandle u : tf.units) {
        if (!store.alive(u)) continue;
        const uint32_t f = fleet_of_unit(u);
        if (live(f)) {
            tf.fleet = f;
            break;
        }
    }
    return tf.fleet;
}

std::vector<uint32_t> GalacticAiWorld::Impl::tf_fleets(const TaskForceRec& tf) const {
    std::vector<uint32_t> out;
    for (const ObjectHandle u : tf.units) {
        const uint32_t f = fleet_of_unit(u);
        if (f != gal::kNoFleet && std::find(out.begin(), out.end(), f) == out.end()) out.push_back(f);
    }
    return out;
}

// The fleet can jump: GalacticSim's rule (a member with Hyperspace and a speed > 0; begin_move refuses otherwise).
bool GalacticAiWorld::Impl::movable_fleet(uint32_t f) const {
    if (f >= sim.fleets().size() || !sim.fleets()[f].alive) return false;
    for (const ObjectHandle u : sim.fleets()[f].contents)
        if (store.alive(u) && unit_jumps(u)) return true;
    return false;
}

// STRATEGIC_GAPS Â§1.7: a ground company jumps as its Company_Transport_Unit (GalacticSim::travel_type).
bool GalacticAiWorld::Impl::unit_jumps(ObjectHandle u) const {
    const gal::TypeInfo* t = type_info(sim.travel_type(u));
    return t && t->hyperspace && t->hyperspace_speed > 0.0f;
}

uint32_t GalacticAiWorld::Impl::movable_tf_fleet_at(const TaskForceRec& tf, PlanetIndex p) const {
    for (const uint32_t f : tf_fleets(tf))
        if (!sim.fleets()[f].moving && sim.fleets()[f].planet == p && movable_fleet(f)) return f;
    return gal::kNoFleet;
}

// Galactic free-store admission (vf19 0x68ece0 -> 0x4d2c90 step 6, A2L_T01_RE_ANSWERS Q7.1 / Q7.2) [H]: a unit of the AI
// player that is not a structure gets the store script's On_Unit_Added synchronously. It runs for the initial fill and
// every later admission, including a unit a task force gives back (0x6c27d0: Release_Unit, Release_Forces, plan end).
void GalacticAiWorld::Impl::free_store_admitted(int32_t player, ObjectHandle u) {
    PlayerAi* pa = player_ai(player);
    if (!pa || !pa->fs_vm || now <= 0 || !is_free_unit(u, player)) return;
    const gal::TypeInfo* ti = type_info(store.type(u));
    if (!ti || structure_kind(ti->kind)) return;
    lua::AiEventArg a;
    a.kind = lua::AiEventArg::Object;
    a.object = u;
    std::string err;
    if (!lua::call_global_function(*pa->fs_vm, "On_Unit_Added", {a}, &err) && !err.empty())
        errors.push_back("free store " + std::to_string(player) + " On_Unit_Added: " + err);
}

void GalacticAiWorld::Impl::claim_units(int32_t player) {
    PlayerAi* pa = player_ai(player);
    if (!pa) return;
    std::vector<ObjectHandle> objs = player_units(player);
    for (const gal::PlanetState& ps : sim.planets()) {
        if (ps.starbase && store.alive(ps.starbase) && store.owner(ps.starbase) == player) objs.push_back(ps.starbase);
        for (const ObjectHandle s : ps.structures)
            if (store.alive(s) && store.owner(s) == player) objs.push_back(s);
    }
    for (const ObjectHandle u : objs) {
        const objects::ObjectId id = store.id(u);
        if (!pa->known.insert(id).second) continue;
        const uint32_t type = store.type(u);
        // Signals 3 / 4 of the producing planet (0x53c4f0): the AI build task with the matching production
        // (planet, type, earliest queue id) claims the new object.
        const PlanetIndex cp = sim.planet_of(sim.container_of(u));
        const PlanetIndex at = cp != kInvalidPlanet ? cp : planet_of_unit(u);
        BuildTask* match = nullptr;
        for (auto& [bid, b] : builds)
            if (b.state == BuildState::Producing && b.player == player && b.type == type && b.producing_at == at &&
                (!match || b.queue_id < match->queue_id))
                match = &b;
        if (match) {
            const auto tit = tfs.find(match->tf);
            PlanetBuildQueue& q = planet_queues[match->producing_at][match->queue];
            if (q.current == match->id) {
                q.current = -1;
                q.current_queue_id = -1;
                q.current_type = gal::kNoIndex;
            }
            finish_build(*match);  // PRODUCTION_END makes no budget call (0x5f9f90 is a TF type counter, Q5.1)
            // a2m t03 (A2M_T03_PRODUCE_FORCE_CLAIMS Q3) [H]: 0x6498f0 with a null destination (plain Produce_Force())
            // admits the new object to the free store (PRODUCTION_FINISHED); only a task with a destination goes on to
            // PRODUCTION_END -> Add_Force.
            if (tit != tfs.end() && tit->second.stage >= 0) {
                // bkg2 b0121 (BKG1_RE_ANSWERS 10, GROUND_UNIT_PRODUCTION 0x648120) [H path; M re-admit]: a landed ground unit
                // whose destination is not its build planet fails the task (PRODUCTION_FAILED -> Production_Failed) when
                // the build planet is blockaded (0x3fa370); the money is spent and the unit goes to the free store.
                const gal::TypeInfo* uti = type_info(type);
                if (on_surface(u) && uti && ground_kind(uti->kind) && static_cast<int32_t>(at) != tit->second.stage &&
                    sim.ai_blockaded(at)) {
                    fail_build(*match, "blockaded");
                    free_store_admitted(player, u);
                    continue;
                }
                tf_join(tit->second, u);  // PRODUCTION_END -> JOIN_TASK_FORCE
                tit->second.had_units = true;
                continue;
            }
        } else {
            // A finished production whose task is gone (the plan ended): the queue frees and the object goes to
            // the free store.
            if (at < planet_queues.size())
                for (PlanetBuildQueue& q : planet_queues[at])
                    if (q.current < 0 && q.current_queue_id >= 0 && q.current_type == type) {
                        q.current = kQueueTaskEnded;
                        q.current_queue_id = -1;
                        q.current_type = gal::kNoIndex;
                        break;
                    }
        }
        free_store_admitted(player, u);
    }
    // Task forces that lost every unit (No_Units_Remaining, galactic code 7 [H]). a TF with a member loss queued
    // in lost_tfs is decided by drain_lost_members instead (the counted-entry rule); this sweep keeps the empty TFs whose
    // members left by release (Release_Unit / Release_Forces).
    drain_lost_members();
    std::vector<int32_t> empty;
    for (auto& [id, tf] : tfs) {
        if (tf.player != player) continue;
        prune_tf(tf);
        tf_fleet_object(tf);  // the 0x10 handling of TF +0x120 at a fixed point of the service (bkg2 b0097)
        if (std::find(lost_tfs.begin(), lost_tfs.end(), id) != lost_tfs.end()) continue;
        if (tf.had_units && tf.units.empty() && !builds_pending(tf) && !tf.no_units_sent) {
            tf.no_units_sent = true;
            empty.push_back(id);
        }
    }
    for (const int32_t id : empty) {
        const auto it = tfs.find(id);
        if (it != tfs.end()) {
            const TaskForceRec copy = it->second;
            tf_event(copy, PlanEvent::NoUnitsRemaining, {});
        }
    }
    drain_lost_members();
}

void GalacticAiWorld::Impl::service_statuses(int32_t player) {
    std::vector<int32_t> ids;
    for (const auto& [id, s] : statuses) {
        if (s.finished) continue;
        if (script_player(s.plan) == player) ids.push_back(id);
    }
    for (const int32_t id : ids) {
        const auto it = statuses.find(id);
        if (it == statuses.end() || it->second.finished) continue;
        for (int k = 0; k < 50 && !it->second.finished; ++k)  // up to 50 transitions per service [H]
            if (!step_status(it->second)) break;
    }
    for (auto s = statuses.begin(); s != statuses.end();)
        s = (s->second.finished && plans.find(s->second.plan) == plans.end()) ? statuses.erase(s) : std::next(s);
}

bool GalacticAiWorld::Impl::builds_pending(const TaskForceRec& tf) const {
    for (const int32_t id : tf.builds) {
        const auto it = builds.find(id);
        if (it != builds.end() && (it->second.state == BuildState::Queued || it->second.state == BuildState::Producing))
            return true;
    }
    return false;
}

// MovementBlockStatus (FoC 0x6af791, 0x6af810) listens on its elected fleet for the start, then on
// that orbit's planet for the end. A task force can also have members in unrelated fleets.
void GalacticAiWorld::Impl::on_space_conflict(PlanetIndex planet, int32_t attacker, int32_t defender, bool begin) {
    const auto from = begin ? StatusKind::MoveTo : StatusKind::MoveInConflict;
    std::vector<int32_t> listeners;
    for (const auto& [id, s] : statuses) {
        if (s.finished || s.kind != from || s.fleet >= sim.fleets().size()) continue;
        const auto& fleet = sim.fleets()[s.fleet];
        if (!fleet.alive || fleet.moving || fleet.planet != planet || fleet.contents.empty()) continue;
        if (fleet.owner == attacker || fleet.owner == defender) listeners.push_back(id);
    }
    // Handlers can release forces or issue another order. Only signal the blocks present at entry.
    for (const int32_t id : listeners) {
        const auto it = statuses.find(id);
        if (it == statuses.end() || it->second.finished || it->second.kind != from) continue;
        StatusRec& s = it->second;
        const auto tit = tfs.find(s.tf);
        if (tit == tfs.end() || !tit->second.alive || tit->second.units.empty()) continue;
        s.kind = begin ? StatusKind::MoveInConflict : StatusKind::MoveTo;
        const TaskForceRec copy = tit->second;
        tf_event(copy, begin ? PlanEvent::SpaceConflictBegin : PlanEvent::SpaceConflictEnd, {});
    }
}

// One FSM step; returns true when it changed state and may step again this service.
bool GalacticAiWorld::Impl::step_status(StatusRec& s) {
    auto finish = [&s](bool ok) {
        s.finished = true;
        s.result = ok ? lua::AiStatusResult::True : lua::AiStatusResult::False;
        return false;
    };
    const auto tit = tfs.find(s.tf);
    switch (s.kind) {
        case StatusKind::Done: return finish(true);
        case StatusKind::DesireBonus: return false;  // finished by the bonus loop (PlayerAi::execution_service)
        case StatusKind::BudgetWait: {
            const double v = budget_op(s.plan, s.op == lua::AiBudgetOp::WaitSpendable ? lua::AiBudgetOp::Spendable : lua::AiBudgetOp::Unallocated,
                                       0.0, {});
            if (v - s.amount >= -0.0001) return finish(true);
            return false;
        }
        case StatusKind::ProduceForce: {
            if (tit == tfs.end()) return finish(false);
            TaskForceRec& tf = tit->second;
            prune_tf(tf);
            // Q2F_T09_RE_ANSWERS Q2.4–5: only synchronized assembly holds ready units at their origins.
            // Ordinary tasks travel independently and wait for the other builds at the staging planet.
            const bool pending = builds_pending(tf);
            if (pending && (tf.sync || tf.stage < 0 || tf.units.empty())) return false;
            if (tf.units.empty()) return finish(false);
            if (tf.stage < 0) return finish(true);
            const auto stage = static_cast<PlanetIndex>(tf.stage);
            bool all_there = true;
            std::vector<ObjectHandle> drop;
            std::vector<ObjectHandle> to_orbit;  // surface members at the stage (TRANSPORTS_TO_ORBIT after WAIT_FOR_ALL)
            // q2f t09 synchronized gather (WAIT_FOR_SYNC_MOVE 0x18 -> SYNC_MOVE_COUNTDOWN 0x19, Q2F_T09_RE_ANSWERS Q2.4)
            // [H code; M units]: the barrier holds until every build is done (above) and no unit is in transit; then
            // each unit not at the stage gets its own ETA (a failing ETA is that task's Production_Failed: the unit
            // leaves the TF [port]), the countdown starts at the largest one and drops by the elapsed seconds on each
            // pass. A unit is held while the countdown is above its ETA; it departs (split, launch, path) at or below.
            std::vector<ObjectHandle> held;
            if (tf.sync) {
                if (!tf.sync_started) {
                    for (const ObjectHandle u : tf.units) {
                        const gal::TypeInfo* uti = type_info(store.type(u));
                        if (uti && structure_kind(uti->kind)) continue;
                        if (planet_of_unit(u) == kInvalidPlanet) return false;  // in transit: not every task is waiting
                    }
                    tf.sync_started = true;
                    tf.sync_frame = now;
                    tf.sync_left = -1.0;
                    for (const ObjectHandle u : tf.units) {
                        const gal::TypeInfo* uti = type_info(store.type(u));
                        if (uti && structure_kind(uti->kind)) continue;
                        const PlanetIndex at = planet_of_unit(u);
                        if (at == stage) continue;
                        const double e = sync_eta(tf.player, u, at, stage);
                        if (e < 0.0) {
                            drop.push_back(u);
                            continue;
                        }
                        tf.sync_units.push_back(u);
                        tf.sync_etas.push_back(e);
                        if (e > tf.sync_left) tf.sync_left = e;  // 0x64c1b0: raised only by a strictly larger ETA
                    }
                    if (!drop.empty()) {
                        for (const ObjectHandle d : drop) tf_release_unit(tf.id, d);
                        decide(tf.player, "tf " + tf.name + " sync move: " + std::to_string(drop.size()) + " units without a path");
                        drop.clear();
                    }
                    if (!tf.sync_units.empty())
                        decide(tf.player, "tf " + tf.name + " sync move to " + planet_name(stage) + " countdown " + std::to_string(tf.sync_left));
                } else {
                    tf.sync_left -= static_cast<double>(now - tf.sync_frame) / kAiFps;
                    tf.sync_frame = now;
                }
                for (size_t i = 0; i < tf.sync_units.size(); ++i)
                    if (store.alive(tf.sync_units[i]) && tf.sync_left > tf.sync_etas[i]) held.push_back(tf.sync_units[i]);
            }
            auto is_held = [&held](ObjectHandle u) { return std::find(held.begin(), held.end(), u) != held.end(); };
            // Pickups: ground units on a surface without a TF hyperspace fleet in orbit get one sent to them
            // (first idle TF fleet, planet order) [port: AIBuildTask TRANSPORTS_TO_ORBIT / PATHING_DEST].
            std::vector<uint32_t> busy;
            {
                std::vector<PlanetIndex> pickup;
                for (const ObjectHandle u : tf.units) {
                    const PlanetIndex at = planet_of_unit(u);
                    if (at == kInvalidPlanet || at == stage || !on_surface(u) || is_held(u)) continue;
                    const gal::TypeInfo* uti = type_info(store.type(u));
                    if (uti && structure_kind(uti->kind)) continue;
                    if (tf.sync && unit_jumps(u)) continue;
                    const uint32_t here = movable_tf_fleet_at(tf, at);
                    if (here != gal::kNoFleet) {  // launch (op 4) then form (op 0) into that fleet; it waits this pass
                        // With delayed orders the unit is still on the surface during the departure pass.
                        if (tf_launch(tf, at, u, here)) held.push_back(u);
                        busy.push_back(here);
                    } else if (unit_jumps(u)) {
                        // a company with its own transport (SG 1.7) launches into a fleet of its own below
                    } else if (std::find(pickup.begin(), pickup.end(), at) == pickup.end()) {
                        pickup.push_back(at);
                    }
                }
                std::sort(pickup.begin(), pickup.end());
                for (const PlanetIndex p : pickup) {
                    bool coming = false;
                    for (const uint32_t f : tf_fleets(tf)) coming = coming || (sim.fleets()[f].moving && sim.fleets()[f].to == p);
                    if (coming) continue;
                    for (const uint32_t f : tf_fleets(tf)) {
                        if (sim.fleets()[f].moving || !movable_fleet(f) || std::find(busy.begin(), busy.end(), f) != busy.end()) continue;
                        if (std::find(pickup.begin(), pickup.end(), sim.fleets()[f].planet) != pickup.end()) continue;
                        if (move_to_stage(tf.player, f, p, true)) busy.push_back(f);
                        break;
                    }
                }
            }
            bool any_movable = false;
            for (const uint32_t f : tf_fleets(tf)) any_movable = any_movable || movable_fleet(f);
            for (const ObjectHandle u : tf.units) {
                const gal::TypeInfo* uti = type_info(store.type(u));
                if (uti && structure_kind(uti->kind)) continue;  // starbases / structures stay where built
                const PlanetIndex at = planet_of_unit(u);
                if (at == stage) {
                    // A surface member at the stage waits for WAIT_FOR_ALL (to_orbit, below). A sync member already in
                    // a fleet at the stage has ETA 0, so it "departs" (PRODUCTION_END -> Add_Force) when the countdown
                    // reaches 0, after every other member (Q2F_T09_RE_ANSWERS Q2.4) (bkg2 b0097).
                    if (on_surface(u)) {
                        if (uti && ground_kind(uti->kind)) to_orbit.push_back(u);
                    } else if (tf.sync && tf.sync_left <= 0.0) {
                        tf_elect(tf, fleet_of_unit(u));
                    }
                    continue;
                }
                all_there = false;
                if (at == kInvalidPlanet || is_held(u)) continue;  // in transit, or waiting for its sync departure
                const uint32_t f = fleet_of_unit(u);
                if (tf.sync && f != gal::kNoFleet && movable_fleet(f) && !sim.fleets()[f].moving && sim.fleets()[f].contents.size() > 1 &&
                    unit_jumps(u) && std::find(busy.begin(), busy.end(), f) == busy.end()) {
                    // Sync departure from a shared fleet: PRE_PATH_SEPERATE (Q2F_T09_RE_ANSWERS Q2.2) [H]: op 2 (detach) and op 0
                    // (form) run directly, then the unit's own fleet paths. Every task's countdown update runs in the same
                    // service, so all units due at one planet split and leave on the same frame (wave 1: all MonCalimari units
                    // on 7088) and the shared fleet takes further splits on this pass. A split that has not taken effect yet
                    // (orders through the AI latency pipeline) leaves the fleet busy: the unit paths on the next pass [port].
                    fleet_op(tf.player, gal::kFleetDetach, static_cast<uint32_t>(store.id(sim.planets()[at].object)),
                             static_cast<uint32_t>(store.id(sim.fleets()[f].object)), static_cast<uint32_t>(store.id(u)),
                             "split " + std::to_string(store.id(u)) + " at " + planet_name(at));
                    const uint32_t own = fleet_of_unit(u);
                    if (own == f || own == gal::kNoFleet) {
                        busy.push_back(f);
                    } else if (movable_fleet(own) && !sim.fleets()[own].moving) {
                        tf_elect(tf, own);  // PRE_PATH_SEPERATE -> PRODUCTION_END -> Add_Force (bkg2 b0097)
                        if (!move_to_stage(tf.player, own, stage)) return finish(false);  // pathing to the destination failed
                    }
                    continue;
                }
                if (f == gal::kNoFleet || !movable_fleet(f)) {
                    if (f == gal::kNoFleet && unit_jumps(u)) {
                        if (tf_launch(tf, at, u, kAloneFleet)) {
                            const uint32_t launched = fleet_of_unit(u);
                            if (launched != gal::kNoFleet && !move_to_stage(tf.player, launched, stage) && !pending) return finish(false);
                        }
                    } else if (f == gal::kNoFleet && movable_tf_fleet_at(tf, at) != gal::kNoFleet) {
                        tf_launch(tf, at, u, movable_tf_fleet_at(tf, at));
                    } else if (f != gal::kNoFleet || (!any_movable && !pending)) {
                        drop.push_back(u);  // stuck in a fleet without hyperspace, or no ship to fetch it [port]
                    }
                } else if (!sim.fleets()[f].moving && std::find(busy.begin(), busy.end(), f) == busy.end()) {
                    if (tf.sync) tf_elect(tf, f);  // a sync departure without a split: PRODUCTION_END -> Add_Force
                    // A failed route cannot complete Produce_Force while peers are still building.
                    if (!move_to_stage(tf.player, f, stage) && !pending) return finish(false);
                }
            }
            if (!drop.empty()) {
                for (const ObjectHandle d : drop) tf_release_unit(tf.id, d);
                decide(tf.player, "tf " + tf.name + " leaves " + std::to_string(drop.size()) + " immobile units");
                return true;
            }
            // WAIT_FOR_ALL (0xf) is a barrier over every build task of the TF (Q2F_T09_RE_ANSWERS Q2.5, A2K_T08_RE_ANSWERS
            // Q2.3 step 4) [H]: nothing below runs before every member is at the stage (bkg2 b0101).
            if (pending || !all_there) return false;  // [H] no time-out in the build FSM
            // (galactic) TRANSPORTS_TO_ORBIT (0x13) [H state; M name]: a member landed on the stage's surface (a claimed
            // free-store unit: GROUND_UNIT_PRODUCTION) is launched (op 4) and formed (op 0) into a NEW fleet; its signal 5
            // elects the FleetObject while it is null (0x649be0, BKG1_RE_ANSWERS 1.1). Not while the stage is blockaded
            // (0x3fa370) [port: the member stays; retail fails that task]. [port] A unit that cannot jump by itself stays in
            // the orbit fleet (no company transports, launch_and_form). READY_TO_MERGE then merges on the next pass.
            if (!sim.ai_blockaded(stage)) {
                bool launched = false;
                for (const ObjectHandle u : to_orbit)
                    launched = tf_launch(tf, stage, u, unit_jumps(u) ? kAloneFleet : gal::kNoFleet) || launched;
                if (launched) return false;
            }
            // READY_TO_MERGE -> DO_TASK_FORCE_MERGE / JOIN_TASK_FORCE (A2K_T08_RE_ANSWERS Q2.3 step 4) [H: only fleets
            // holding TF members merge, op 3 into the TF fleet]: at the stage each member's stationary fleet merges into
            // the TF FleetObject when it orbits the stage (Q8.3), else into the fleet of the first member there
            // (member order). Arrival no longer merges (GalacticSim::arrive, Q1), so this is what keeps the gathered force
            // one fleet for Move_To. [port] Unit-wise, like Form_Units, in the pass that finishes the task.
            {
                uint32_t dst = gal::kNoFleet;
                if (const uint32_t fo = tf_fleet_object(tf);
                    fo != gal::kNoFleet && !sim.fleets()[fo].moving && sim.fleets()[fo].planet == stage)
                    dst = fo;
                for (const ObjectHandle u : tf.units) {
                    const uint32_t f = fleet_of_unit(u);
                    if (f == gal::kNoFleet || sim.fleets()[f].moving || sim.fleets()[f].planet != stage) continue;
                    if (dst == gal::kNoFleet) {
                        dst = f;
                        continue;
                    }
                    if (f == dst || !sim.fleets()[dst].alive) continue;
                    fleet_op(tf.player, gal::kFleetMerge, static_cast<uint32_t>(store.id(sim.fleets()[dst].object)),
                             static_cast<uint32_t>(store.id(sim.fleets()[f].object)), static_cast<uint32_t>(store.id(u)),
                             "merge " + std::to_string(store.id(u)) + " at " + planet_name(stage));
                }
            }
            return finish(true);
        }
        case StatusKind::MoveInConflict:
        case StatusKind::MoveTo: {
            // MovementBlockStatus of Move_To (0x6af230 / 0x6aedc0, A2L_T01_RE_ANSWERS Q8.1, A2K_T08_RE_ANSWERS Q2.1) [H]:
            // it holds the single fleet chosen at the order (block +0x48) and moves only that fleet, hop by hop; it
            // neither launches nor walks the members, so members in other fleets are left behind. Done when the fleet
            // reaches the destination after combat. Losing the fleet (signal 0x10) fails the move.
            if (tit == tfs.end()) return finish(false);
            if (sim.paused()) return false;
            TaskForceRec& tf = tit->second;
            prune_tf(tf);
            if (tf.units.empty()) return finish(false);
            if (s.fleet == gal::kNoFleet) s.fleet = tf_fleet_object(tf);  // a status from a save before version 8
            const uint32_t f = s.fleet;
            if (f >= sim.fleets().size() || !sim.fleets()[f].alive || sim.fleets()[f].contents.empty()) return finish(false);
            const gal::FleetState& fs = sim.fleets()[f];
            if (fs.moving) return false;
            if (!valid_planet(fs.planet)) return finish(false);
            if (sim.planets()[fs.planet].in_battle) return false;
            if (s.kind == StatusKind::MoveInConflict) return finish(false);
            if (fs.planet == s.dest) return finish(true);
            if (!movable_fleet(f)) return finish(false);
            gal::PathScratch scratch;
            std::vector<PlanetIndex> path;
            const gal::PlayerView view = sim.player_view(tf.player, true);  // find_fleet_path only
            const gal::PathRequest req = gal::PathRequest::for_fleet_move_mode(fs.planet, s.dest, s.mode);
            if (!gal::find_fleet_path(sim.graph(), view, req, scratch, path) || path.size() < 2) {
                const gal::PathRequest any = gal::PathRequest::for_fleet_move_mode(fs.planet, s.dest, 5);
                if (!gal::find_fleet_path(sim.graph(), view, any, scratch, path) || path.size() < 2) {
                    decide(tf.player, "tf " + tf.name + " no path " + planet_name(fs.planet) + " -> " + planet_name(s.dest));
                    return finish(false);
                }
            }
            const PlanetIndex hop = path[1];
            if (hop != s.dest && s.mode < 2) {
                bool hostile_orbit = false;
                for (const uint32_t o : sim.planets()[hop].orbit)
                    hostile_orbit = hostile_orbit || (sim.fleets()[o].alive && sim.is_hostile(tf.player, sim.fleets()[o].owner));
                if (hostile_orbit) return finish(false);
            }
            if (!move_fleet(tf.player, f, hop)) return finish(false);
            return false;
        }
        case StatusKind::Invade: {
            if (!valid_planet(s.dest)) return finish(false);
            const gal::PlanetState& ps = sim.planets()[s.dest];
            const int32_t player = tit != tfs.end() ? tit->second.player : script_player(s.plan);
            if (ps.owner == player) return finish(true);
            if (ps.in_battle) return false;
            if (now - s.started > static_cast<int64_t>(kAiFps) * 30) return finish(false);
            return false;
        }
    }
    return false;
}

int32_t GalacticAiWorld::Impl::tf_order(int32_t tf, lua::AiTfOrder kind, const lua::AiArg& arg) {
    const auto it = tfs.find(tf);
    if (it == tfs.end() || !it->second.alive) return -1;
    TaskForceRec& t = it->second;
    prune_tf(t);
    const int32_t plan = t.plan;
    switch (kind) {
        case lua::AiTfOrder::MoveTo:
        case lua::AiTfOrder::Raid: {
            // Move_To 0x6cf370 (A2L_T01_RE_ANSWERS Q8.1, A2K_T08_RE_ANSWERS Q2.1) [H]: nil when TF +0x120 is null / gone or
            // the TF has no units ("No units in TaskForce %s, or no FleetObject"), when the fleet is not at a planet, or
            // when the argument is not a planet target. Otherwise one MovementBlockStatus moves that single fleet with
            // everything in it; members in other fleets stay where they are (still in the TF).
            const PlanetIndex dest = planet_arg(arg);
            const uint32_t fleet = tf_fleet_object(t);
            if (fleet == gal::kNoFleet || t.units.empty()) {
                decide(t.player, "tf " + t.name + " move: no units, or no FleetObject");
                return -1;
            }
            if (sim.fleets()[fleet].moving || !valid_planet(dest)) return -1;
            const int32_t id = new_status(plan, tf, StatusKind::MoveTo);
            StatusRec& s = statuses[id];
            s.dest = dest;
            s.fleet = fleet;
            const auto pit = plans.find(plan);
            s.mode = pit != plans.end() && pit->second.goal_type < defs.goals.size()
                         ? static_cast<uint8_t>(std::min(5, static_cast<int>(defs.goals[pit->second.goal_type].reachability)))
                         : uint8_t{5};
            decide(t.player, "tf " + t.name + " move to " + planet_name(dest));
            return id;
        }
        case lua::AiTfOrder::LandUnits: {
            // Land_Units 0x6cec80 (A2M_T04_RE_ANSWERS Q6) [H]:
            //   1. the elected FleetObject (TF +0x120) and at least one unit, else the warning and nil;
            //   2. X = the fleet's orbit planet (retail does not null-check: a fleet in transit would crash; the port
            //      returns the status and logs it, open item 5);
            //   3. the status; 4. a surface that is not accessible (0x375220) -> nothing else happens;
            //   5. X's surface count (0x3f9530, any owner) == Max_Ground_Forces_On_Planet -> nothing (the test is ==, so
            //      an over-full surface still proceeds);
            //   6. the fleet's contents from the last index down, stopping when the count == the maximum: a transport
            //      lands (op 2 + op 5) only when X's ground owner is the player or an ally; otherwise the first cargo unit
            //      with a ready Ground_Activated ability that accepts X fires it (0x3a00b0); a non-transport fires its
            //      own. No landing, invasion or battle at an enemy, neutral or unowned planet. The walk stops when the
            //      FleetObject is gone.
            // [port] The sim carries ground companies in fleets directly: a ground-kind member is the transport and its
            // own cargo (the land order is op 5 alone, no transport to detach). 0x398670 + 0x3a00b0 are one
            // GalacticSim::ground_activated_trigger call (it applies the ability's style / ready / accept / black-market
            // gates and fires nothing for a unit without such an ability).
            const uint32_t fleet = tf_fleet_object(t);
            if (fleet == gal::kNoFleet || t.units.empty()) {
                decide(t.player, "GalacticTaskForceClass::Lua_Land_Units -- No units in TaskForce " + t.name + ", or no FleetObject");
                return -1;
            }
            const int32_t id = new_status(plan, tf, StatusKind::Done);
            const PlanetIndex x = sim.fleets()[fleet].moving ? kInvalidPlanet : sim.fleets()[fleet].planet;
            if (!valid_planet(x)) {
                decide(t.player, "tf " + t.name + " land: FleetObject not in orbit (retail would dereference null)");
                return id;
            }
            if (!sim.surface_accessible(x)) return id;
            const int32_t max_forces = sim.rules().constants.max_ground_forces_on_planet;
            int32_t count = 0;
            for (const ObjectHandle s : sim.planets()[x].surface) count += store.alive(s) ? 1 : 0;
            if (count == max_forces) return id;
            // 0x39a2c0(X, player, 1): X's ground owner D+0x74 is the player or an ally (no owner -> false).
            const int32_t ground_owner = sim.planets()[x].owner;
            bool friendly = false;
            if (ground_owner >= 0) {
                const gal::Relation rel = sim.relation(t.player, ground_owner);
                friendly = rel == gal::Relation::Self || rel == gal::Relation::Ally;
            }
            const std::vector<ObjectHandle> contents = sim.fleets()[fleet].contents;  // count read once
            std::vector<std::pair<ObjectHandle, PlanetIndex>> fire;
            for (size_t i = contents.size(); i-- > 0;) {
                if (count == max_forces) break;
                const ObjectHandle u = contents[i];
                if (!store.alive(u)) continue;
                const gal::TypeInfo* ti = type_info(store.type(u));
                const bool transport = ti && ground_kind(ti->kind);
                if (transport && friendly) {
                    const uint32_t f = fleet_of_unit(u);
                    if (f != gal::kNoFleet &&
                        fleet_op(t.player, gal::kFleetLand, static_cast<uint32_t>(store.id(sim.planets()[x].object)),
                                 static_cast<uint32_t>(store.id(sim.fleets()[f].object)), static_cast<uint32_t>(store.id(u)),
                                 "land " + std::to_string(store.id(u)) + " at " + planet_name(x)) == cmd::RejectReason::None)
                        ++count;  // the land order may apply later (AI pipeline): count it now
                } else {
                    fire.emplace_back(u, x);
                    ground_trigger(t, fire);  // in walk order: an apply may draw (respawn time) or remove the unit
                    fire.clear();
                }
                if (fleet >= sim.fleets().size() || !sim.fleets()[fleet].alive || sim.fleets()[fleet].contents.empty()) break;
            }
            return id;
        }
        case lua::AiTfOrder::LaunchUnits: {
            // Launch_Units 0x6cf070 (BKG1_RE_ANSWERS 1.2) [H]: the members in member order; each one on a planet surface
            // is launched (op 4) then formed (op 0) directly. A member on a blockaded planet (0x3fa370) logs and returns
            // nil; the members launched before it stay launched. The LandUnitsBlockStatus's signal 5 (0x72c130) elects the
            // fleet of the first launched member as the FleetObject while TF +0x120 is null (bkg2 b0097). [port] The
            // launched units share the orbit fleet (no company transports, see launch_and_form).
            const std::vector<ObjectHandle> members = t.units;
            for (const ObjectHandle u : members) {
                if (!store.alive(u) || !on_surface(u)) continue;
                const PlanetIndex p = planet_of_unit(u);
                if (sim.ai_blockaded(p)) {
                    decide(t.player, "tf " + t.name + " launch: " + planet_name(p) + " is now under blockade, can't launch units");
                    return -1;
                }
                tf_launch(t, p, u, gal::kNoFleet);
            }
            return new_status(plan, tf, StatusKind::Done);
        }
        case lua::AiTfOrder::Invade: {
            std::map<PlanetIndex, std::vector<ObjectHandle>> by_planet;
            for (const ObjectHandle u : t.units) {
                const gal::TypeInfo* ti = type_info(store.type(u));
                const uint32_t f = fleet_of_unit(u);
                if (ti && ground_kind(ti->kind) && f != gal::kNoFleet && !sim.fleets()[f].moving) by_planet[sim.fleets()[f].planet].push_back(u);
            }
            if (by_planet.empty()) return -1;
            auto pick = by_planet.begin();
            const auto pit = plans.find(plan);
            if (pit != plans.end() && pit->second.target >= 0) {
                const auto at_target = by_planet.find(static_cast<PlanetIndex>(pit->second.target));
                if (at_target != by_planet.end()) pick = at_target;
            }
            const auto& [p, units] = *pick;
            if (!valid_planet(p)) return -1;
            // 0x6ce600 calls GameObjectManager::Land_Invade (GalacticSim::invade) directly with the fleet owner as the
            // attacker, not the Invade event: the event executor's gates (0x48ff50: galactic pause counter, pending
            // story-linked battle, issuer = local player) do not apply (A1_READINGS §31.2).
            if (note_order(t.player, sim.invade(t.player, p, units), "invade " + planet_name(p) + " with " + std::to_string(units.size())) !=
                cmd::RejectReason::None)
                return -1;
            const int32_t id = new_status(plan, tf, StatusKind::Invade);
            statuses[id].dest = p;
            return id;
        }
        case lua::AiTfOrder::FormUnits: {
            // Form_Units 0x6cd5b0: merge (op 3) per orbit. A2 galactic: FleetManagement merge of each task-force unit
            // into the fleet of the orbit's first task-force unit (unit-wise, so other units stay where they are).
            std::map<PlanetIndex, std::vector<ObjectHandle>> by_planet;
            for (const ObjectHandle u : t.units) {
                const uint32_t f = fleet_of_unit(u);
                if (f != gal::kNoFleet && !sim.fleets()[f].moving) by_planet[sim.fleets()[f].planet].push_back(u);
            }
            for (const auto& [p, units] : by_planet) {
                if (units.size() < 2) continue;
                const uint32_t dst = fleet_of_unit(units.front());
                for (size_t i = 1; i < units.size(); ++i) {
                    const uint32_t src = fleet_of_unit(units[i]);
                    if (src == gal::kNoFleet || src == dst || dst == gal::kNoFleet || !sim.fleets()[dst].alive) continue;
                    fleet_op(t.player, gal::kFleetMerge, static_cast<uint32_t>(store.id(sim.fleets()[dst].object)),
                             static_cast<uint32_t>(store.id(sim.fleets()[src].object)), static_cast<uint32_t>(store.id(units[i])),
                             "merge " + std::to_string(store.id(units[i])) + " at " + planet_name(p));
                }
            }
            return new_status(plan, tf, StatusKind::Done);
        }
        case lua::AiTfOrder::ActivateAbility: {
            // P4 ai: GalacticTaskForce vf39 0x6cd180 -> 0x3a00b0 per member (P4_SIM_SYSTEMS Â§1.7 / Â§6.1): every member in
            // orbit (in a fleet that is not moving; landed units do not fire) tries its Ground_Activated abilities at its
            // fleet's planet, task-force order. The applies run inside GalacticSim (AI picks on the synced RNG).
            // L1P4_LUA_GAPS 1.2: with a type argument, only the members whose representative type (squadron / company
            // type, GalacticSim::representative_type) is that type (tf_activate_ability).
            std::vector<std::pair<ObjectHandle, PlanetIndex>> at;
            for (const ObjectHandle u : t.units) {
                if (activate_filter != gal::kNoIndex && sim.representative_type(u) != activate_filter) continue;
                const uint32_t f = fleet_of_unit(u);
                if (f != gal::kNoFleet && !sim.fleets()[f].moving) at.emplace_back(u, sim.fleets()[f].planet);
            }
            ground_trigger(t, at);
            return new_status(plan, tf, StatusKind::Done);
        }
        case lua::AiTfOrder::ForceTestSpaceConflict: return new_status(plan, tf, StatusKind::Done);
    }
    return -1;
}

// P4 ai: GalacticSim::ground_activated_trigger (P4_SIM_SYSTEMS Â§6.1) for each (unit, planet), in the given order. A unit
// the trigger removes (departure, vigilance, hack) is pruned from the task force by the next prune_tf.
// L1P4_LUA_GAPS 1: GalacticTaskForce.Activate_Ability([object type]): the ActivateAbility order restricted to the members
// of the named type (the binding validated the name; an unknown one here fires nothing).
int32_t GalacticAiWorld::Impl::tf_activate_ability(int32_t tf, std::string_view ability, bool, const lua::AiArg& arg) {
    activate_filter = ability.empty() ? gal::kNoIndex : sim.rules().find_type(ability);
    if (!ability.empty() && activate_filter == gal::kNoIndex) return -1;
    const int32_t id = tf_order(tf, lua::AiTfOrder::ActivateAbility, arg);
    activate_filter = gal::kNoIndex;
    return id;
}

void GalacticAiWorld::Impl::ground_trigger(TaskForceRec& t, const std::vector<std::pair<ObjectHandle, PlanetIndex>>& at) {
    for (const auto& [u, p] : at) {
        if (!store.alive(u) || !valid_planet(p)) continue;
        const std::string what = type_name(store.type(u)) + " " + std::to_string(store.id(u)) + " at " + planet_name(p);
        bool accepted = false;
        const bool applied = sim.ground_activated_trigger(u, p, &accepted);
        if (accepted) decide(t.player, "tf " + t.name + " ability " + what + (applied ? " applied" : " not applied"));
    }
    prune_tf(t);
}

// BudgetWrapper (the plan's goal struct, AI_GALACTIC_2 Â§3.4) [M where noted].
double GalacticAiWorld::Impl::budget_op(int32_t script, lua::AiBudgetOp op, double amount, std::string_view goal_type) {
    PlanInstance* p = plan_of_script(script);
    if (!p) return 0.0;
    PlayerAi* pa = player_ai(p->player);
    if (!pa) return 0.0;
    AiBudget& b = pa->ctx.budget;
    const auto a = static_cast<float>(amount);
    const AiBudget::GoalEntry* e = b.goal(p->category, p->goal_key);
    switch (op) {
        case lua::AiBudgetOp::Allocate: b.spend(p->category, p->goal_key, a); break;  // req -= n, alloc += n
        case lua::AiBudgetOp::FlushAll:  // 0x6bcdf0 (AI_GALACTIC_3 Â§8) [H]: alloc -= min(goal cost, alloc), then req = 0
            if (e) {
                const auto pit = pps.find(p->pp);
                const float cost = pit == pps.end() ? 0.0f : pit->second.net;  // goal +0x78 = the PP's net cost
                b.set_alloc(p->category, p->goal_key, e->alloc - std::min(cost, e->alloc));
                b.set_request(p->category, p->goal_key, 0.0f);
            }
            break;
        case lua::AiBudgetOp::FlushUnallocated:  // [M] the outstanding request is dropped
            b.set_request(p->category, p->goal_key, 0.0f);
            break;
        case lua::AiBudgetOp::Spendable:  // [M] allocated and covered, not yet spent
            return e ? std::max(0.0, std::min(static_cast<double>(e->alloc - e->s), static_cast<double>(sim.credits(p->player)))) : 0.0;
        case lua::AiBudgetOp::Unallocated: return e ? std::max(0.0, static_cast<double>(e->req)) : 0.0;
        case lua::AiBudgetOp::GiveToGoal:
        case lua::AiBudgetOp::TakeFromGoal: {
            const uint32_t g = defs.find_goal(goal_type);
            for (auto& [id, q] : plans)
                if (q.player == p->player && q.goal_type == g && q.target == p->target && id != script) {
                    const float d = op == lua::AiBudgetOp::GiveToGoal ? a : -a;
                    b.spend(q.category, q.goal_key, -d);
                    b.spend(p->category, p->goal_key, d);
                    break;
                }
            break;
        }
        default: break;
    }
    return 0.0;
}

}  // namespace alamo::ai
