#include "tactical_battle_internal.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

void TacticalBattle::apply_speed_factors() {
    // MOVEMENT 3.4 items 4, 5, 7 (product order: Mod_Multiplier, engines, list 5) [port: one factor].
    const float engines = catalog_->engines_disabled_speed_modifier();
    // trn1 t06 (MOVEMENT §3.4 item 6, 0x376990 [H]): while a retreat runs (coordinator +0x1c set), every unit whose owner is
    // neither the retreating player nor the first player of an Is_Neutral faction, and which is not on the retreat list,
    // moves at x its faction's Space_ / Land_Retreat_Pursue_Max_Speed_Mod_Factor. One factor per player, 1 otherwise.
    const std::vector<float> pursue = retreat_pursue_factors();
    const auto pursue_of = [&pursue](int32_t owner) {
        return owner >= 0 && static_cast<size_t>(owner) < pursue.size() ? pursue[static_cast<size_t>(owner)] : 1.0f;
    };
    // s78k t03 (TACTICAL_COMBAT §4.4 "Who the squad leader is", MOVEMENT §3.4 / §3.7, FIGHTER_FLYING §4.11 item 4): a TEAM
    // container's locomotor runs at the container's effective max speed - the minimum member Max_Speed (0x4049e0) x the
    // container's factors, whose SPEED Mod_Multiplier is the squad value 0x398010 returns for the container
    // (team_mod_multiplier, keyed by the container id: land teams and space squadrons alike, no mode gate). [port] The
    // container has no mover, so the movement layer applies it (set_team): a land member walks at most at that speed, a
    // squadron's formation speed is that speed. Every member keeps its own product for item 4 (a member never takes the
    // squad value; this replaces s78j t03's stand-in that gave members the team value). The container's engines / list 5
    // are not modelled (the port's containers take neither), so its factor is the Mod_Multiplier alone. One value per
    // team per tick (sorted (team, value) pairs, probed only).
    // SP5 (per-index writes): team_mod_multiplier is a const function of the combat state, which this service does not
    // change, so every needed team's value is computed up front (in parallel, one team per index) instead of lazily; then
    // each unit's factors are computed and written to its own movement entry in parallel (set_speed_factor / _override /
    // set_team touch only that unit; modifier() fills only that unit's combat cache), its "squad has a target" bit into its
    // own slot, gathered in unit order. Same values, same writes as the serial loop.
    const auto in_team_of = [this](const Unit& u) {
        return u.container < teams_.containers.size() && teams_.containers[u.container].team && !teams_.containers[u.container].removed;
    };
    std::vector<std::pair<uint32_t, float>> team_speed;
    for (const Unit& u : units_)
        if (u.alive && !u.retreated && u.movable && in_team_of(u)) team_speed.push_back({static_cast<uint32_t>(teams_.containers[u.container].id), 1.0f});
    if (!space_)
        for (const Container& c : teams_.containers)
            if (c.team && !c.removed && movement_->has_unit(c.id)) team_speed.push_back({static_cast<uint32_t>(c.id), 1.0f});
    std::sort(team_speed.begin(), team_speed.end());
    team_speed.erase(std::unique(team_speed.begin(), team_speed.end(),
                                 [](const std::pair<uint32_t, float>& a, const std::pair<uint32_t, float>& b) { return a.first == b.first; }),
                     team_speed.end());
    const ParallelFor serial = serial_for;
    const ParallelFor& pf = services_.tick.pf ? *services_.tick.pf : serial;
    const auto nt = static_cast<uint32_t>(team_speed.size());
    const auto team_fill = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            // the pursuit factor is part of the container's own chain (its owner = its members' owner)
            const auto team = static_cast<objects::ObjectId>(team_speed[i].first);
            team_speed[i].second = combat_->team_mod_multiplier(team_speed[i].first, tc::ModKind::Speed) *
                                   pursue_of(combat_->has_unit(team) ? combat_->owner(team) : container_owner(team));
        }
    };
    if (nt >= 8 && units_.size() >= services_.parallel_min) pf(nt, 1, team_fill);
    else team_fill(0, nt);
    const auto team_mult = [&](uint32_t team) {
        const auto it = std::lower_bound(team_speed.begin(), team_speed.end(), team,
                                         [](const std::pair<uint32_t, float>& e, uint32_t t) { return e.first < t; });
        return it->second;  // every team asked for is in the list
    };
    // the container types' raw Max_Speed (-1: no tag), looked up once per type (type data does not change in a battle)
    // instead of twice per unit and once per container per tick; filled here, serially, for every type the loops below read.
    const objects::GameObjectTypes& types = catalog_->types();
    if (spawners_.type_max_speed.size() < types.size()) spawners_.type_max_speed.resize(types.size(), BattleSpawners::kMaxSpeedUnread);
    for (const Container& c : teams_.containers) {
        if (!c.team || c.removed || c.type >= types.size()) continue;
        float& m = spawners_.type_max_speed[c.type];
        if (m == BattleSpawners::kMaxSpeedUnread) {
            const auto ct = static_cast<objects::TypeIndex>(c.type);
            m = types.get_string(ct, objects::tags::Max_Speed).empty() ? -1.0f : types.get(ct, objects::tags::Max_Speed);
        }
    }
    const auto container_max = [&](const Container& c) { return c.type < types.size() ? spawners_.type_max_speed[c.type] : -1.0f; };
    // s78n t14 (FIGHTER_FLYING §7.3 item 6): the land squads with a current target (0x397a40(K, 0) [M]: the container's,
    // else a member's - members read their head's target), ascending container id.
    const auto n = static_cast<uint32_t>(units_.size());
    std::vector<uint8_t> targets(n, 0);
    refresh_script_control();  // serial; the parallel fill only reads story_state_.script_ctl
    const bool scripted = !story_state_.script_ctls.empty() && story_state_.script_ctl.size() == n;
    const auto unit_fill = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (!u.alive || u.retreated || !u.movable) continue;
            // MOVEMENT §3.4 (0x376990) order: Mod_Multiplier SPEED, engines, retreat pursuit, (1 + list 5), base
            // shield, burning (On_Fire_Speed_Modifier while +0x3a1 bit 2).
            float f = combat_->mod_multiplier(u.id, tc::ModKind::Speed);
            if (u.engines_offline || l1_engines_off(u.id)) f = f * engines;  // L1 systems: + timed engine disables
            if (!rt_listed(u.id)) f = f * pursue_of(combat_->owner(u.id));
            f = f * (1.0f + combat_->modifier(u.id, tc::ModList::MaxSpeed));
            f = f * combat_->base_shield_speed_factor(u.id);  // tru1 t02 (TRU1_A A2): straddling a hostile shield wall
            f = f * combat_->burn_speed_factor(u.id);
            // OI follow-up t03 (A1_READINGS §28.9): the movement lock does not slow the unit (no speed-0 freeze); its users
            // stop it first and new move orders skip it (movement_locked).
            if (combat_->stunned(u.id, frame_)) f = 0.0f;  // OI abilities: land stun suspends the locomotor (0x647290)
            movement_->set_speed_factor(u.id, f);
            // OI host: Berserker_Speed (-1 = none); Override_Max_Speed (the lower of the two caps)
            float ov = abilities_->speed_override(u.id);
            if (scripted) {
                const ScriptUnitControl& sc = story_state_.script_ctl[i];
                if (sc.loco_suspended) f = 0.0f;  // Suspend_Locomotor: the locomotor does not run
                if (sc.max_speed >= 0.0f && (ov < 0.0f || sc.max_speed < ov)) ov = sc.max_speed;
                movement_->set_speed_factor(u.id, f);
            }
            movement_->set_speed_override(u.id, ov);
            const bool in_team = in_team_of(u);
            const auto team = in_team ? static_cast<uint32_t>(teams_.containers[u.container].id) : 0u;
            // s78l t01 (MOVEMENT §3.4 "Team cap, exact"): the container type's raw Max_Speed is in the team minimum (-1: no
            // tag / not in a team). [port] the container's further chain factors have no host state here (fleeing is the
            // movement layer's, s78n t14 part B).
            const float cmax = in_team ? container_max(teams_.containers[u.container]) : -1.0f;
            movement_->set_team(u.id, in_team ? teams_.containers[u.container].id : mv::ObjectId{-1}, in_team ? team_mult(team) : 1.0f, cmax);
            if (in_team && !space_ && combat_ && combat_->has_unit(u.id) && combat_->current_target(u.id) != tc::kNoObject) targets[i] = 1;
        }
    };
    if (n >= services_.parallel_min) pf(n, kSvcParallelGrain, unit_fill);
    else unit_fill(0, n);
    std::vector<mv::ObjectId> targeted;
    for (uint32_t i = 0; i < n; ++i)
        if (targets[i]) targeted.push_back(teams_.containers[units_[i].container].id);
    std::sort(targeted.begin(), targeted.end());
    // a movement-backed land squad container walks at the team speed - the same value its members' set_team
    // carries (the members' minimum with its own Max_Speed, x its factor).
    // each container writes only its own movement entry, so the containers run side by side.
    const auto nc = static_cast<uint32_t>(teams_.containers.size());
    const auto container_fill = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Container& c = teams_.containers[i];
            if (space_ || !c.team || c.removed || !movement_->has_unit(c.id)) continue;
            movement_->set_team(c.id, c.id, team_mult(static_cast<uint32_t>(c.id)), container_max(c));
            // s78n t14 (FIGHTER_FLYING §7.2 / §7.3): the squad's SPREAD_OUT state (a change re-lays its slots) and whether it
            // has a target (its members then do not recover to their slots).
            (void)movement_->set_team_spread_out(c.id, abilities_ && abilities_->spread_out(c.id));
            const bool tgt = (combat_ && combat_->has_unit(c.id) && combat_->current_target(c.id) != tc::kNoObject) ||
                             std::binary_search(targeted.begin(), targeted.end(), c.id);
            (void)movement_->set_team_target(c.id, tgt);
        }
    };
    if (n >= services_.parallel_min) pf(nc, kSvcParallelGrain / 4, container_fill);
    else container_fill(0, nc);
}

// s78n t18 (MOVEMENT §5.3 "Pair gates"): the garrison-host gate and "hidden" of the land contact tests
// (MovementSystem::set_pair_gate). A unit walking to / entering a host takes no collision object with that host; a
// squad garrisons as its container (FIGHTER_FLYING §7.4): its host is its first live member's, and while every live
// member is inside the container is hidden (no layer object, it does not walk, it takes no order). The host a unit
// has left is kept by set_garrison_exit (s4_leave / s4_apply) until its next order.
// s78n t18 review: the movement system does not save these, and its move() reads "hidden" in the command phase. They are
// a function of saved state only (units, containers, the garrison system), so they are set before the movement tick
// (FactMoment::MovementSpeeds), after every batch of garrison events (s4_apply), at the end of the battle tick (a death or
// a retreat changes who is "every live member") and after a load (finalize_load, #952): an order given right after a load
// meets the same gates as it would have in the saving run.
void TacticalBattle::feed_pair_gates() {
    if (space_ || !movement_) return;
    namespace tg = alamo::tactical::garrison;
    const auto host_of = [](tg::ObjectId h) { return h == tg::kNoObject ? mv::ObjectId{-1} : static_cast<mv::ObjectId>(h); };
    std::vector<tg::ObjectId> link(teams_.containers.size(), tg::kNoObject);
    std::vector<uint8_t> outside(teams_.containers.size(), 0), inside(teams_.containers.size(), 0);
    // SP5 (per-index writes): each unit's gate goes to its own movement entry and its holders to its own slot, in parallel;
    // the containers' aggregates are then built serially in unit order, as before.
    const auto n = static_cast<uint32_t>(units_.size());
    std::vector<std::pair<tg::ObjectId, tg::ObjectId>> held(n, {tg::kNoObject, tg::kNoObject});
    const auto gate = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (!u.alive || u.retreated) continue;
            held[i] = {garrison_.holder_of(u.id), garrison_.pending_holder(u.id)};
            if (u.movable && movement_->has_unit(u.id)) (void)movement_->set_pair_gate(u.id, host_of(held[i].second), false);
        }
    };
    if (services_.tick.pf && n >= services_.parallel_min) (*services_.tick.pf)(n, kSvcParallelGrain, gate);
    else gate(0, n);
    for (uint32_t i = 0; i < n; ++i) {
        const Unit& u = units_[i];
        if (!u.alive || u.retreated) continue;
        const tg::ObjectId in = held[i].first, pend = held[i].second;
        if (u.container >= teams_.containers.size()) continue;
        const Container& c = teams_.containers[u.container];
        if (!c.team || c.removed) continue;
        (in == tg::kNoObject ? outside : inside)[u.container] = 1;
        const tg::ObjectId h = in != tg::kNoObject ? in : pend;
        if (h != tg::kNoObject && link[u.container] == tg::kNoObject) link[u.container] = h;
    }
    for (size_t i = 0; i < teams_.containers.size(); ++i) {
        const Container& c = teams_.containers[i];
        if (!c.team || c.removed || !movement_->has_unit(c.id)) continue;
        (void)movement_->set_pair_gate(c.id, host_of(link[i]), inside[i] != 0 && outside[i] == 0);
    }
}

// s78n t20 (MOVEMENT §5.4.3 rule 4, §5.4.4 item 1, §5.4.5 items 1 / 3; MovementSystem::set_collision_info). The current
// target 0x397a40 of a single unit is its combat target (ordered, else acquired); of a squad container its own, else its
// first live member's that has one (team index = id order). A target that is a member of a movement-backed squad is
// named by its container (the layer object the collision records see), at the member's position. Attack range 0x3749d0 =
// Get_Max_Attack_Range; "short-range" 0x372210 = melee_attacker; the target's radius 0x397780 is added [port] for every
// unit the combat system knows (the weapon-list test of 0x685e10 is [M]). A container reads its targeting member, else
// its first live member, for the range and the melee test. Hero clash: the unit's own flag (+0x3b4).
void TacticalBattle::feed_collision_info(const objects::ObjectStore& store) {
    if (space_ || !movement_ || !combat_) return;
    using Info = mv::MovementSystem::CollisionInfo;
    const auto fill = [&](objects::ObjectId src, Info& ci) {
        if (!combat_->has_unit(src)) return;
        ci.attack_range = combat_->attack_range(src);
        ci.short_range = combat_->melee_attacker(src);
        const tc::ObjectId t = combat_->current_target(src);
        const Unit* tu = t != tc::kNoObject ? unit_by_id(t) : nullptr;
        if (!tu || !tu->alive || !store.alive(tu->h)) return;
        const Vec3 tp = store.position(tu->h);
        ci.target = tu->id;
        if (tu->container < teams_.containers.size()) {
            const Container& tk = teams_.containers[tu->container];
            if (tk.team && !tk.removed && movement_->is_land_team_container(tk.id)) ci.target = tk.id;
        }
        ci.target_pos = {tp.x, tp.y};
        ci.target_radius = movement_->collision_radius(ci.target);
    };
    // SP5 (per-index writes): each unit's record is built from const reads (its own combat cache aside) and written to its
    // own movement entry, so the units run in parallel; the containers below stay serial.
    const auto n = static_cast<uint32_t>(units_.size());
    const auto unit_fill = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (!u.alive || u.retreated || !u.movable || !movement_->has_unit(u.id)) continue;
            Info ci;
            fill(u.id, ci);
            ci.hero_clash = combat_->has_unit(u.id) && (combat_->flags(u.id) & tc::kUnitHeroClash) != 0;
            (void)movement_->set_collision_info(u.id, ci);
        }
    };
    if (services_.tick.pf && n >= services_.parallel_min) (*services_.tick.pf)(n, kSvcParallelGrain, unit_fill);
    else unit_fill(0, n);
    std::vector<objects::ObjectId> first(teams_.containers.size(), objects::kNoObjectId), aiming(teams_.containers.size(), objects::kNoObjectId);
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || u.container >= teams_.containers.size()) continue;
        if (first[u.container] == objects::kNoObjectId) first[u.container] = u.id;
        if (aiming[u.container] == objects::kNoObjectId && combat_->has_unit(u.id) && combat_->current_target(u.id) != tc::kNoObject)
            aiming[u.container] = u.id;
    }
    for (size_t i = 0; i < teams_.containers.size(); ++i) {
        const Container& c = teams_.containers[i];
        if (!c.team || c.removed || !movement_->is_land_team_container(c.id)) continue;
        Info ci;
        if (combat_->has_unit(c.id) && combat_->current_target(c.id) != tc::kNoObject) fill(c.id, ci);
        else if (aiming[i] != objects::kNoObjectId) fill(aiming[i], ci);
        else if (first[i] != objects::kNoObjectId) fill(first[i], ci);
        ci.hero_clash = combat_->has_unit(c.id) && (combat_->flags(c.id) & tc::kUnitHeroClash) != 0;
        (void)movement_->set_collision_info(c.id, ci);
    }
}

// REMAINING_GAPS §4.4 / §4.7: flying units strafe and fighters run at their combat target (ordered, else auto).
// SP5 (per-index writes): on land every unit writes only its own movement entry from const reads, so the units run in
// parallel; space keeps the serial loop (feed_fighter_target updates the host's formation records).
void TacticalBattle::feed_attack_targets(const objects::ObjectStore& store) {
    if (space_ && movement_) {
        // the chase ranges of each fighter formation's type, filled serially before the combat tick, so the
        // parallel scan (fighter_scan_range) reads the cache instead of the tag lookups (the same values either way).
        for (const FighterFormationRecord& r : fighters_.records) {
            const mv::FighterSquad* sq = fighter_squad_c(r.key);
            const Unit* leader = unit_by_id(sq && !sq->members.empty() ? sq->members.front() : r.key);
            if (leader) chase_ranges_fill(fighter_chase_type(*leader, sq != nullptr));
        }
    }
    const auto body = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (!u.alive || u.retreated || !u.movable || !movement_->has_unit(u.id)) continue;
            const mv::LocomotorKind k = movement_->locomotor_of(u.id);
            if (k == mv::LocomotorKind::Fighter && space_) {
                feed_fighter_target(u, store);  // FIGHTER_FLYING §4.3: the formation attack target (no point target)
                continue;
            }
            if (k != mv::LocomotorKind::Flying && k != mv::LocomotorKind::Fighter) continue;
            const Unit* t = unit_by_id(combat_->current_target(u.id));
            if (t && t->alive && store.alive(t->h)) {
                const Vec3 p = store.position(t->h);
                movement_->set_attack_target(u.id, true, {p.x, p.y}, p.z);
            } else {
                movement_->set_attack_target(u.id, false);
            }
        }
    };
    const auto n = static_cast<uint32_t>(units_.size());
    if (!space_ && services_.tick.pf && n >= services_.parallel_min) (*services_.tick.pf)(n, kSvcParallelGrain, body);
    else body(0, n);
}

}  // namespace alamo::sim
