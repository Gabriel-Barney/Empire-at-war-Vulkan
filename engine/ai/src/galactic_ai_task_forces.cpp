#include "galactic_ai_impl.hpp"

namespace alamo::ai {

// ================================================================ AiScriptHost: task forces

int32_t GalacticAiWorld::Impl::tf_force_count(int32_t tf) {
    const auto it = tfs.find(tf);
    if (it == tfs.end() || !it->second.alive) return 0;
    prune_tf(it->second);
    return static_cast<int32_t>(it->second.units.size());
}

void GalacticAiWorld::Impl::tf_set_flag(int32_t tf, lua::AiTfFlag flag, bool value) {
    const auto it = tfs.find(tf);
    if (it == tfs.end()) return;
    const auto pit = plans.find(it->second.plan);
    if (pit == plans.end()) return;
    PlanInstance& pi = pit->second;
    switch (flag) {
        case lua::AiTfFlag::PlanResult: pi.result = value; break;
        case lua::AiTfFlag::Removable: pi.non_removable = !value; break;
        case lua::AiTfFlag::TestTargetContrast: pi.test_contrast = value; break;  // writes PP+0x4D (Â§5.1)
        case lua::AiTfFlag::BlockGoalProposal:  // +0x2a0 list of the goal system (Â§5.1) [H]
            if (PlayerAi* pa = player_ai(pi.player)) {
                if (value) {
                    pa->ctx.goals.block_proposals(pi.goal_key);
                    pi.blocking = true;
                } else {
                    pa->ctx.goals.unblock_proposals(pi.goal_key);
                    pi.blocking = false;
                }
            }
            break;
    }
}

int32_t GalacticAiWorld::Impl::tf_produce_force(int32_t tf, const lua::AiArg& stage, bool sync) {
    const auto it = tfs.find(tf);
    if (it == tfs.end() || !it->second.alive) return -1;
    TaskForceRec& t = it->second;
    // Destination (0x5fe240, A2L_T03_RE_ANSWERS Q5.3) [H]: the planet argument only (a planet object or a planet
    // AITargetLocationWrapper); no argument -> null, whatever the TF's stage (TF +0x100 is not read), so nothing
    // gathers and every build task's +0x98 is null.
    // a2m t05 (A2M_T04_RE_ANSWERS Q4) [H]: an argument that is not a planet is a script error (kAiNotAPlanet: nothing
    // created); with no argument in galactic mode the PotentialPlan's +0x4d Test_Target_Contrast is cleared.
    PlanetIndex sp = kInvalidPlanet;
    if (stage.present) {
        if (stage.target >= 0) sp = static_cast<PlanetIndex>(stage.target);
        else if (stage.object) sp = sim.planet_of(stage.object);  // a planet object's row; any other object: none
        if (!valid_planet(sp)) return lua::kAiNotAPlanet;
    } else if (const auto pit = plans.find(t.plan); pit != plans.end()) {
        pit->second.test_contrast = false;  // inert until the running-plan contrast re-test 0x6c47c0 is ported
    }
    t.stage = valid_planet(sp) ? static_cast<int32_t>(sp) : -1;
    // the second argument is the sync flag (BT +0xda, Q2F_T09_RE_ANSWERS Q1.5) [H].
    t.sync = sync;
    t.sync_started = false;
    t.sync_left = -1.0;
    t.sync_frame = now;
    t.sync_units.clear();
    t.sync_etas.clear();
    // a2m t03 (A2M_T03_PRODUCE_FORCE_CLAIMS Q2) [H]: one build task per TF +0x60 entry, the free selections included
    // (their tasks claim the free-store units, resolve_claim, which also does the PRE_PATH_SEPERATE split).
    create_build_tasks(t);
    return new_status(t.plan, tf, StatusKind::ProduceForce);
}

// AIBuildTask WAIT_FOR_FREESTORE_ALLOC -> PRE_PATH_SEPERATE (0x64aec0, A2K_T08_RE_ANSWERS Q2.3) [H]: a claimed free-store
// unit in a fleet of more than one object is split into a fleet of its own (op 2, then op 0) before it paths to the
// stage, so the gather never carries foreign units. [port] Done at the hand-over for a unit in a stationary fleet; one
// in transit keeps its fleet. A unit that cannot jump by itself stays in its fleet (free_store_move's rule). No
// destination: PRODUCTION_FINISHED, no split. With the sync flag the split waits for the unit's departure
// (WAIT_FOR_SYNC_MOVE: no split and no move yet, Q2.1).
void GalacticAiWorld::Impl::claim_split(const TaskForceRec& t, ObjectHandle u) {
    if (t.stage < 0 || t.sync || !store.alive(u) || !unit_jumps(u)) return;
    const uint32_t f = fleet_of_unit(u);
    if (f == gal::kNoFleet || sim.fleets()[f].moving || sim.fleets()[f].contents.size() < 2) return;
    const PlanetIndex at = sim.fleets()[f].planet;
    if (!valid_planet(at)) return;
    fleet_op(t.player, gal::kFleetDetach, static_cast<uint32_t>(store.id(sim.planets()[at].object)),
             static_cast<uint32_t>(store.id(sim.fleets()[f].object)), static_cast<uint32_t>(store.id(u)),
             "split " + std::to_string(store.id(u)) + " at " + planet_name(at));
}

bool GalacticAiWorld::Impl::tf_all_on_free_store(int32_t tf) {
    // Are_All_Units_On_Free_Store (0x5fa090) = not 0x6bffe0(PP): PP +0x108 has no null slot, over the whole PP (every
    // task force), not the free store or the TF (A2M_T03_PRODUCE_FORCE_CLAIMS Q1) [H]. A plan without a PP: false.
    const auto it = tfs.find(tf);
    if (it == tfs.end()) return false;
    const auto pit = plans.find(it->second.plan);
    if (pit == plans.end()) return false;
    const auto ppit = pps.find(pit->second.pp);
    if (ppit == pps.end()) return false;
    for (const PpSelection& s : ppit->second.sel)
        if (!s.unit) return false;
    return true;
}

void GalacticAiWorld::Impl::tf_release_forces(int32_t tf, double fraction) {
    const auto it = tfs.find(tf);
    if (it == tfs.end()) return;
    TaskForceRec& t = it->second;
    const auto n = std::min(static_cast<size_t>(std::floor(fraction * static_cast<double>(t.units.size()) + 1e-9)), t.units.size());
    for (size_t i = 0; i < n; ++i) pp_unit_left(t.plan, t.units[i]);  // 0x5ff610 -> 0x6c27d0
    const std::vector<ObjectHandle> left(t.units.begin(), t.units.begin() + static_cast<std::ptrdiff_t>(n));
    const int32_t player = t.player;
    t.units.erase(t.units.begin(), t.units.begin() + static_cast<std::ptrdiff_t>(n));
    for (const ObjectHandle u : left) free_store_admitted(player, u);  // re-admitted (Q7.1)
}

void GalacticAiWorld::Impl::tf_release_unit(int32_t tf, ObjectHandle unit) {
    const auto it = tfs.find(tf);
    if (it == tfs.end()) return;
    auto& u = it->second.units;
    if (std::find(u.begin(), u.end(), unit) == u.end()) return;
    pp_unit_left(it->second.plan, unit);  // 0x5ff610 -> 0x6c27d0
    u.erase(std::remove(u.begin(), u.end(), unit), u.end());
    free_store_admitted(it->second.player, unit);  // re-admitted (Q7.1)
}

std::vector<ObjectHandle> GalacticAiWorld::Impl::tf_units(int32_t tf) {
    const auto it = tfs.find(tf);
    if (it == tfs.end()) return {};
    prune_tf(it->second);
    return it->second.units;
}

std::string GalacticAiWorld::Impl::tf_goal_type_name(int32_t tf) {
    const auto pit = plans.find(plan_of_tf(tf));
    if (pit == plans.end() || pit->second.goal_type >= defs.goals.size()) return {};
    return defs.goals[pit->second.goal_type].name;
}

// #81 (legacy docs/re/A1_READINGS.md §39.3) [H]: the galactic task force's slot 47 is a stub (0x13b7d0 returns 0), so
// 0x5fc040 collects nothing in galactic mode: the free store and the task force stay as they are. (The tactical task force
// collects by category: TacticalAiWorld::Impl::tf_collect_free_units.)
bool GalacticAiWorld::Impl::tf_collect_free_units(int32_t /*tf*/, uint64_t /*category_mask*/) { return false; }

double GalacticAiWorld::Impl::target_distance(int32_t target, const lua::AiArg& other) {
    if (!target_valid(target)) return -1.0;
    const PlanetIndex o = planet_arg(other);
    if (!valid_planet(o)) return -1.0;
    const Vec3 a = sim.planets()[static_cast<size_t>(target)].position, b = sim.planets()[o].position;
    const double dx = static_cast<double>(a.x) - b.x, dy = static_cast<double>(a.y) - b.y, dz = static_cast<double>(a.z) - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool GalacticAiWorld::Impl::free_store_has(int32_t script, ObjectHandle unit) {
    const int32_t p = script >= kFreeStoreScriptBase ? script - kFreeStoreScriptBase : -1;
    return is_free_unit(unit, p);
}

int32_t GalacticAiWorld::Impl::free_store_count(int32_t script, int which) {
    const int32_t p = script - kFreeStoreScriptBase;
    // Retail admits attachments on creation (0x2b3670). Get_Object_Count(true) counts every non-transport
    // entry (0x4d4690), even particles that are never candidates for a move or a task force.
    int32_t n = which == 0 ? 0 : sim.attached_particle_count(p);
    for (const ObjectHandle u : free_units(p)) {
        const gal::TypeInfo* t = type_info(store.type(u));
        const bool space = t && space_kind(t->kind);
        if (which < 0 || (which == 1) == space) ++n;
    }
    return n;
}

bool GalacticAiWorld::Impl::unit_safe(ObjectHandle unit) {
    // Only ground units in orbiting fleets can be unsafe [H]: unsafe when a hostile fleet shares the orbit [L].
    const gal::TypeInfo* t = type_info(store.type(unit));
    if (!t || !ground_kind(t->kind)) return true;
    const uint32_t f = fleet_of_unit(unit);
    if (f == gal::kNoFleet || sim.fleets()[f].moving) return true;
    const PlanetIndex p = sim.fleets()[f].planet;
    if (!valid_planet(p)) return true;
    for (const uint32_t o : sim.planets()[p].orbit)
        if (o < sim.fleets().size() && sim.fleets()[o].alive && sim.is_hostile(store.owner(unit), sim.fleets()[o].owner)) return false;
    return true;
}

}  // namespace alamo::ai
