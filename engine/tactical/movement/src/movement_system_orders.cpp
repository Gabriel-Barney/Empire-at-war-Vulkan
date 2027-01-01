#include "movement_system_internal.hpp"

#include <format>

#include "alamo/core/visual_log.hpp"

namespace alamo::tactical::movement {

// ---------------------------------------------------------------- orders
V2 MovementSystem::pick_land_slot(const Unit& u, V2 p, std::vector<uint64_t>& taken) const {
    const int32_t cx = world_to_cell(p.x), cy = world_to_cell(p.y);
    const int32_t ucx = world_to_cell(u.m.pos.x), ucy = world_to_cell(u.m.pos.y);
    const int32_t comp = regions_.component_at(u.slot, ucx, ucy);
    float best = kInf;
    int32_t bx = cx, by = cy, found_ring = -1;
    const int32_t max_r = 64;
    for (int32_t r = 0; r <= max_r; ++r) {
        if (found_ring >= 0 && r > found_ring + 1) break;
        for (int32_t y = cy - r; y <= cy + r; ++y) {
            for (int32_t x = cx - r; x <= cx + r; ++x) {
                if (std::max(std::abs(x - cx), std::abs(y - cy)) != r) continue;
                if (!grid_.passable_cell(x, y, u.lp.mask)) continue;
                if (comp >= 0 && regions_.component_at(u.slot, x, y) != comp) continue;
                if (contains_key(taken, cell_key(x, y))) continue;
                const float d = distance(p, cell_center(x, y));
                if (d < best) {
                    best = d;
                    bx = x;
                    by = y;
                    if (found_ring < 0) found_ring = r;
                }
            }
        }
    }
    if (found_ring < 0) return p;
    const int32_t rr = static_cast<int32_t>(u.d.radius / kCellSize);
    for (int32_t y = by - rr; y <= by + rr; ++y)
        for (int32_t x = bx - rr; x <= bx + rr; ++x) insert_key(taken, cell_key(x, y));
    return cell_center(bx, by);
}

void MovementSystem::move(const MoveOrder& order, SimRng& rng, uint32_t frame) {
    std::vector<uint32_t> idx = order_indices(order);
    // s78n t18 [port]: a hidden unit (a squad container garrisoned with its whole squad) takes no move order
    std::erase_if(idx, [this](uint32_t i) { return units_[i].hidden; });
    // s78n t26.1 (MOVEMENT §3.2.1 item 2, the group move 0x2a7b80 / waypoint queue 0x2a8240): a deployed `Deploys` unit
    // (0x39a390) that is not an auto-deployer (0x39a320) is skipped entirely - not moved, not stopped, its path and orders
    // kept; the rest of the selection moves, and an all-deployed selection gets no move.
    if (cfg_.mode == MoveMode::Land)
        std::erase_if(idx, [this](uint32_t i) { return deployed_d(units_[i]) && !auto_deployer(units_[i]); });
    ALAMO_VISUAL_LOG(
        const auto goal = order.attack.target >= 0 ? order.attack.target : order.goal_object;
        const auto text = std::format("{}{} to ({}, {}){}", order.flags & kMoveFlagQueue ? "Queue " : "",
                                      order.flags & kMoveFlagAttackMove ? "Attack move" : "Move", order.destination.x,
                                      order.destination.y, goal >= 0 ? std::format(" target #{}", goal) : "");
        for (const auto i : idx) {
            const auto& u = units_[i];
            visual_log::line(u.d.id, "move", {u.m.pos.x, u.m.pos.y, u.z}, {order.destination.x, order.destination.y, u.z}, text);
        });
    if (!fform_internal_) fform_waypoint(order, idx);  // fighters with a formation append the block instead
    if (idx.empty()) return;
    if (!fform_internal_)  // #714: an order cancels the idle wait and ends a drift
        for (uint32_t i : idx) {
            units_[i].idle_due = -1;
            units_[i].idle_drift = false;
        }
    if (order.switch_locomotor)  // MOVEMENT §6.2: multi-locomotor units swap first (others ignore the bit)
        for (uint32_t i : idx) swap_locomotor(units_[i], true);
    std::vector<uint32_t> delays(idx.size(), 0);
    const bool queued = (order.flags & kMoveFlagQueue) != 0;
    // #715: with ShouldSkipLandFormup clear a land order's delays are drawn per one-member formation in move_land
    if (queued && (cfg_.mode != MoveMode::Land || cfg_.constants.should_skip_land_formup))
        for (uint32_t& dl : delays) dl = static_cast<uint32_t>(rng.range_int(0, cfg_.constants.max_move_frame_delay));
    // cu8j t01 (MOVEMENT §4.6.2): a new coordinator whose formations come at the next coordinator update. Not for a queued
    // order (it adds a block to the existing formations [M]) or the formation tick's own re-paths (fform_internal_).
    uint32_t serial = 0;
    // s78n t25.2 (MOVEMENT §4.3.2 item 8, §4.6.2): a land attack re-plan is not a composition - no new coordinator, no
    // FormationClass ctor draw; its formations persist (Unit::atk_form)
    const bool atk_replan = cfg_.mode == MoveMode::Land && order.attack.target >= 0 && order.attack.replan;
    if (!queued && !fform_internal_ && !atk_replan) {
        V2 goal = order.destination;
        if (cfg_.mode == MoveMode::Space && space_.has_box()) {
            goal.x = std::clamp(goal.x, space_.box_min().x, space_.box_max().x);
            goal.y = std::clamp(goal.y, space_.box_min().y, space_.box_max().y);
        }
        serial = compose_register(cfg_.mode == MoveMode::Space, true, goal);
    }
    if (cfg_.mode == MoveMode::Land) move_land(order, idx, frame, delays, serial, rng);
    else move_space(order, idx, frame, delays, serial);
    if (!fform_internal_) fform_order(order, idx, frame, serial);  // a new formation holding the order's block
}

void MovementSystem::move_land(const MoveOrder& order, const std::vector<uint32_t>& idx, uint32_t frame,
                               const std::vector<uint32_t>& delays, uint32_t serial, SimRng& rng) {
    rebuild_regions_if_dirty();
    const MovementConstants& k = cfg_.constants;
    std::vector<FormationMember> mem;
    mem.reserve(idx.size());
    for (uint32_t i : idx) {
        const Unit& u = units_[i];
        FormationMember f;
        f.id = u.d.id;
        f.pos = u.m.pos;
        f.max_speed = loco_max_speed(u);  // 0x41b2a0 reads vf74: S7 t14, the jetpack's alternate while airborne-kind
        if (u.d.team_container && u.team_cap < kInf) f.max_speed = u.team_cap;  // a container walks at the team speed
        // s78n t26 review round 2 (MOVEMENT §4.3 correction [H]): the layout's rank key, the attack range 0x3749d0
        f.attack_range = eng_->attack_range(u.d.id);
        // bkm1 t04 (MOVEMENT §4.2 step 2 item 7 test 9 [H]): E = 0x4f6e40 (a move: the attack range; an attack
        // order: the entry's engage, set below), K = min(E, Targeting_Min_Attack_Distance), 0 under a guard block
        f.engage = f.attack_range;
        f.min_engage = eng_->min_attack_distance(u.d.id);
        f.radius = u.d.radius;
        f.spacing = u.d.formation_spacing;
        f.hero = u.d.hero;
        f.type_name = u.d.type_name;
        f.grouping = u.d.grouping;
        f.order = u.d.formation_order;
        f.collision_class = u.d.collision_class;
        f.team_member = u.d.team_member;
        f.z = u.z;        // d_min is 3-D
        // mov2 t03 [port]: the parent team (retail pack +0x1f0) is Unit::team unless it is the unit itself - a land squad
        // container's set_team link to itself is the host's speed link, not a parent (BKR2 Q8: formations hold containers
        // and lone units, whose parent team is null in FoC)
        f.team = u.team != u.d.id ? u.team : -1;
        mem.push_back(f);
    }
    // s78n t25.2 (MOVEMENT §4.3.2): a land attack order (an object goal, block kind 3); `replan` = a re-plan of its
    // formations (no split, no slot test)
    const bool attack = order.attack.target >= 0;
    const bool replan = attack && order.attack.replan;
    const uint32_t coord = replan ? 0u : ++coord_serial_;  // one movement coordinator per order (0x426140)
    for (size_t n = 0; n < idx.size(); ++n) {  // E and K of the recruitment's test 9
        if (attack)
            if (const LandAttackUnit* e = attack_entry(order, units_[idx[n]].d.id)) mem[n].engage = e->engage;
        mem[n].min_engage = attack && order.attack.guard ? 0.0f : std::min(mem[n].engage, mem[n].min_engage);
    }
    if (attack && !replan && !order.attack.guard) {
        // s78n t25.2 (MOVEMENT §4.2 item 6 [H]): a seed goes solo when it is already in max range of the target (slot 44),
        // or melee (0x372210), or its 3-D distance to the target d < r_seed (0x3969f0) + E_r + Solo_Attack_Range. The flag
        // is set on every member and read only for the seed (members are not seeds until picked). Otherwise the seed is
        // short-range when d < E_r x Short_Range_Attack_Formation_Coefficient (1.6), and a short-range seed recruits
        // only units of its own exact type (§4.2 step 2 item 7 test 3, correcting "recruits nobody").
        for (size_t n = 0; n < idx.size(); ++n) {
            const Unit& u = units_[idx[n]];
            const LandAttackUnit* e = attack_entry(order, u.d.id);
            if (!e) continue;
            const float dx = u.m.pos.x - order.attack.c.x, dy = u.m.pos.y - order.attack.c.y, dz = u.z - order.attack.cz;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            mem[n].solo_attack = e->in_range || e->melee || d < foot_radius(u) + e->engage + k.solo_attack_range;
            mem[n].short_range_attack = !mem[n].solo_attack && d < e->engage * k.short_range_attack_formation_coefficient;
        }
    }
    // s78n t26 review round 2 (MOVEMENT §4.2 step 2 item 4 [H]): a candidate joins a seed with the same locomotor kind
    // (vf +0x240 and vf +0x238 agree; FIGHTER_FLYING §4.10 B: kind 1 = Walk, Bike, LandTeamContainer, LandTeamInfantry,
    // kind 2 = Flying, LandBomber, JetPack, Fighter; vf +0x240 true only for JetPack, whose kind is 2 in pack state 0 or
    // 0x0F - 0x13, MOVEMENT §2 "Layers") when both are zone-connected (0x50ee10) to the destination, each for its own
    // class. Movement masks need not agree: infantry and vehicles share a formation (its class: formation_class_mask).
    // The destination is the seed's zone-validated point (§4.2 step 2 item 2: 0x50f480(P, the seed, its class, 30); P
    // itself with flag 0x20, for an air seed or a seed off passable ground, or when the validation fails) - [port] [M]
    // for an object goal too, whose block then drops the validated point; P is the order point, for an attack the
    // object's position. [port] With no grid (unit tests without terrain) every unit is connected.
    const auto loco_kind = [](const Unit& u) -> int32_t {
        switch (u.d.locomotor) {
            case LocomotorKind::Jetpack: {
                const auto st = static_cast<uint8_t>(u.sm.state);
                return st == 0 || (st >= 0x0F && st <= 0x13) ? 0x102 : 0x101;  // vf +0x240 true, kind 2 / 1
            }
            case LocomotorKind::Flying:
            case LocomotorKind::LandBomber:
            case LocomotorKind::Fighter: return 2;
            default: return 1;
        }
    };
    const V2 order_p = attack ? order.attack.c : order.destination;
    std::vector<V2> seed_dest(idx.size());
    std::vector<uint8_t> seed_dest_set(idx.size(), 0);
    const auto dest_of = [&](uint32_t sd) -> V2 {
        if (!seed_dest_set[sd]) {
            seed_dest_set[sd] = 1;
            seed_dest[sd] = order_p;
            const Unit& su = units_[idx[sd]];
            V2 v;
            if (!(order.flags & kMoveFlagSkipValidation) && !is_air(su) && grid_.passable_world(su.m.pos, su.lp.mask) &&
                zone_validate(regions_, order_p, su.m.pos, su.lp.mask, v))
                seed_dest[sd] = v;
        }
        return seed_dest[sd];
    };
    const bool no_grid = grid_.width() == 0 || grid_.height() == 0;
    const auto compatible = [&](uint32_t a, uint32_t b) {
        const Unit& ua = units_[idx[a]];
        const Unit& ub = units_[idx[b]];
        if (loco_kind(ua) != loco_kind(ub)) return false;
        if (no_grid) return true;
        const V2 d = dest_of(a);
        return zone_connected(regions_, ua.lp.mask, ua.m.pos, d) && zone_connected(regions_, ub.lp.mask, ub.m.pos, d);
    };
    // mov2 t03 (§4.2 step 2 item 7 test 12 [H]): the terrain line (0x5a4c10) from the candidate to the seed with the
    // candidate's class, or a path (0x5a2830) candidate -> seed no longer than 1.4 x d_min (the 3-D distance to the nearest
    // member)
    LandPathScratch reach_sc;
    const auto reach = [&](uint32_t sd, uint32_t cand, float d_min) {
        if (no_grid) return true;
        const Unit& us = units_[idx[sd]];
        const Unit& uc = units_[idx[cand]];
        if (line_passable(grid_, uc.m.pos, us.m.pos, uc.lp.mask)) return true;
        LandPathRequest q;
        q.start = uc.m.pos;
        q.goal = us.m.pos;
        q.mask = uc.lp.mask;
        q.snap_goal = false;
        LandPath lp;
        find_land_path(grid_, regions_, q, reach_sc, lp);
        return lp.ok && !(path_length(lp.points) > k.formation_recruit_path_ratio * d_min);
    };
    std::vector<uint64_t> taken;
    std::vector<LandForm> forms;  // every formation of the order, laid out before any goal is given
    PendingComposition* pc = serial != 0 ? &pending_.back() : nullptr;
    // P1 double-click (0x80): speed-band recruitment; the destination check ranks the formations fastest-first (0x439360).
    const bool dbl = (order.flags & kMoveFlagDoubleClick) != 0;
    const float speed_ratio = dbl ? k.double_click_move_max_speed_ratio : 0.0f;
    V2 group_c{};
    for (const FormationMember& f : mem) group_c = group_c + f.pos;
    group_c = group_c * (1.0f / static_cast<float>(mem.size()));
    // s78n t20 batch 2 (MOVEMENT §4.2 step 2, §4.3.1 item 7): each formation's destination is the ordered point validated
    // against its seed's zone (0x50f480(P, the seed's position, its class, 30)) - a position order without flag 0x20 only
    // (the host's skip_destination_check marks the port's object-goal moves; a queued order has no composition pass).
    // [port] a seed standing on a cell its class cannot enter keeps P (the port keeps its blocked-start escape, as the
    // impassable-cell rule's exemption of batch 1 item 1.3); air units use retail's position finder (not modelled): P.
    // A validation that fails ends the composition pass: this formation and every later one of the order get no move
    // ([port] their units are stopped and report `failed`).
    const bool queued = (order.flags & kMoveFlagQueue) != 0;
    const bool position_order =
        !(order.flags & kMoveFlagSkipValidation) && !order.skip_destination_check && !attack && !queued;  // + attack
    // bkm3 t01 (MOVEMENT §4.2 step 2 "Destination"): an attack order's point P (the target's goal point C, 0x583150)
    // is validated per seed as well - its result is used only for position goals, but a failure still ends the pass: this
    // formation and every later one get no move. Not for a re-plan (no composition pass) or a queued order.
    // mov2 t06 (MOVEMENT §4.2 step 2, MOV2_RE_QUESTIONS Q3 [H]): a move to an object (skip_destination_check, not an
    // attack) is validated the same way - only block flag 0x20 skips 0x50f480 - against the order point ([port] the host's
    // object point stands for 0x583150's choice: the stored point when fogged, the seed's position for an unseen stealthed
    // target, the hard point, the targeted team member, the object's position); its result is not used, a failure ends
    // the pass.
    const bool object_goal = order.skip_destination_check && !attack;
    const bool validate_only = (attack || object_goal) && !replan && !(order.flags & kMoveFlagSkipValidation) && !queued;
    bool zone_failed = false;
    std::vector<uint32_t> no_move;  // indices into idx: the units of the formations the failed validation left out
    if (replan) {
        // s78n t25.2 (MOVEMENT §4.3.2 item 8, §4.6.2 [port]): a re-plan keeps the formations of its attack order - the
        // order's units grouped by Unit::atk_form (0: a group of its own) in order position, lead = the first; each keeps
        // its slot (form_slot), the formation its id; no split, no stagger, no coordinator
        std::vector<uint32_t> keys;
        std::vector<std::vector<uint32_t>> groups;
        for (uint32_t n = 0; n < idx.size(); ++n) {
            const uint32_t key = units_[idx[n]].atk_form;
            size_t gi = groups.size();
            if (key != 0)
                for (size_t j = 0; j < keys.size(); ++j)
                    if (keys[j] == key) gi = j;
            if (gi == groups.size()) {
                keys.push_back(key);
                groups.emplace_back();
            }
            groups[gi].push_back(n);
        }
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            LandForm lf;
            lf.members = groups[gi];
            V2 c{};
            float fspeed = kInf;
            for (const uint32_t m : lf.members) {
                c = c + mem[m].pos;
                fspeed = std::min(fspeed, mem[m].max_speed);
                const Unit& u = units_[idx[m]];
                Slot sl;
                sl.member = m;
                if (keys[gi] != 0) {
                    sl.back = -u.form_slot.x;
                    sl.lateral = u.form_slot.y;
                }
                lf.slots.push_back(sl);
            }
            lf.centroid = c * (1.0f / static_cast<float>(lf.members.size()));
            lf.speed = fspeed;
            lf.centre = order.attack.g;
            lf.fwd = normalize_retail(lf.centre - lf.centroid);
            if (length_sq(lf.fwd) == 0.0f) lf.fwd = {1.0f, 0.0f};
            lf.keep_id = keys[gi];
            // cmb2 t05 (BKT1_ATTACK_RE §2.2 [H]): 0x414720's G0 is the block's goal point C (staging has not run yet)
            set_form_mask(idx, lf, order.attack.c);  // s78n t26 review round 2 (0x4779e0); 0x414720
            forms.push_back(std::move(lf));
        }
    }
    for (const std::vector<uint32_t>& bucket : replan ? std::vector<std::vector<uint32_t>>{} : kmeans_buckets(mem, k.max_formation_area)) {
        for (const std::vector<uint32_t>& f : split_into_formations(mem, bucket, k, compatible, speed_ratio, reach)) {
            V2 centre = order.destination;
            bool fresh = false;
            if ((position_order || validate_only) && !zone_failed) {
                const Unit& seed = units_[idx[f[0]]];
                if (!is_air(seed) && grid_.passable_world(seed.m.pos, seed.lp.mask)) {
                    V2 v;
                    const V2 p = attack ? order.attack.c : order.destination;
                    if (!zone_validate(regions_, p, seed.m.pos, seed.lp.mask, v)) {
                        zone_failed = true;
                    } else if (position_order && !(v == order.destination)) {
                        centre = v;
                        fresh = true;
                    }
                }
            }
            if (zone_failed) {
                no_move.insert(no_move.end(), f.begin(), f.end());
                continue;
            }
            // cu8j t01 (MOVEMENT §1.6 / §4.6, correcting cu8i): the formation, its PathFrameDelay stagger (0x43c1b0) and
            // its FormationClass ctor draw come at the next coordinator update (compose_land); [port] the split itself is
            // made here, with the order frame's positions. A queued order adds a block to the existing formations [M]:
            // no new formation, no draw, the per-unit delays.
            if (pc) {
                pc->forms.emplace_back();
                for (uint32_t m : f) pc->forms.back().push_back(units_[idx[m]].d.id);  // seed first
            }
            V2 c{};
            float fspeed = kInf;
            for (uint32_t m : f) {
                c = c + mem[m].pos;
                fspeed = std::min(fspeed, mem[m].max_speed);
            }
            c = c * (1.0f / static_cast<float>(f.size()));
            // s78n t20 batch 2: a fresh block (V != P) carries no formation facing
            V2 fwd = order.facing_deg != kNoFacing && !fresh ? dir_from_deg(order.facing_deg) : normalize_retail(centre - c);
            if (length_sq(fwd) == 0.0f) fwd = {1.0f, 0.0f};
            LandForm lf;
            lf.members = f;
            lf.centroid = c;
            lf.speed = fspeed;
            lf.fwd = fwd;
            lf.slots = layout_formation(mem, f, fwd, k);
            lf.centre = centre;
            lf.fresh = fresh;
            // cmb2 t05 (BKT1_ATTACK_RE §2.2 [H]): an attack order's G0 is the block's goal point C, not the staged G
            set_form_mask(idx, lf, attack ? order.attack.c : centre);  // s78n t26 review round 2 (0x4779e0); 0x414720
            forms.push_back(std::move(lf));
        }
    }
    // s78n t20 batch 2: the units a failed zone validation left without a formation do not move
    if (!no_move.empty()) {
        std::vector<ObjectId> ids;
        for (const uint32_t m : no_move) ids.push_back(units_[idx[m]].d.id);
        stop(ids);
        for (const uint32_t m : no_move) {
            Unit& u = units_[idx[m]];
            u.failed = true;
            u.arrived = false;
            u.in_formation = false;
            u.formation_speed = kInf;
        }
    }
    // s78n t20 (MOVEMENT §4.3.1 item 2): the destination check - not for a forced-path order (flag 0x20), an object goal
    // (the host's skip_destination_check) or a queued order (no composition pass). It never refuses the order: it only
    // moves the centre the formations' slots are laid around.
    if (position_order && !forms.empty()) {
        destination_check(order, idx, forms, group_c);
        for (LandForm& lf : forms) set_form_mask(idx, lf, lf.centre);  // 0x414720 runs again at the plan, for the moved goal
    }
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 G 5 [H]): a re-path of a moving formation on a non-guard block leaves
    // a member that is in range (slots 44 / 45 from where it stands, the host's in_range) and not moving (no goal, speed 0:
    // locomotor vf +0x1c0(0) false) on its own path - no new goal, no path, its slot kept
    std::vector<uint8_t> atk_keep(idx.size(), 0);
    // mov2 t12 (BKR2_RE_ANSWERS Q7 item 6 [H]): an attack order's members as they were before the slot loop - a
    // failed plan (0x41c1a0 returns 0) sets no path, so they keep their path stacks and walk on
    std::vector<Unit> atk_snap(attack ? idx.size() : 0);
    std::vector<uint8_t> snapped(idx.size(), 0);
    std::vector<uint32_t> no_draw;
    if (replan && order.attack.repath && !order.attack.guard)
        for (size_t n = 0; n < idx.size(); ++n) {
            const Unit& u = units_[idx[n]];
            const LandAttackUnit* e = attack_entry(order, u.d.id);
            atk_keep[n] = e && e->in_range && !u.has_goal && !(u.m.speed > 0.0f) ? 1 : 0;
        }
    {
        for (const LandForm& lf : forms) {
            const std::vector<uint32_t>& f = lf.members;
            const V2 fwd = lf.fwd;
            const float fspeed = lf.speed;
            const uint32_t form_id = lf.keep_id != 0 ? lf.keep_id : ++form_serial_;  // a re-plan keeps it
            for (const Slot& s : lf.slots) {
                if (atk_keep[s.member]) continue;  // s78n t26 review round 3: G 5
                Unit& u = units_[idx[s.member]];
                if (attack) {  // mov2 t12
                    atk_snap[s.member] = u;
                    snapped[s.member] = 1;
                }
                // mov1 t02 / t05 (BKR1_RE_ANSWERS Q3 [H]): the formation's rank (0x439360), its member-vector index 0 (seed
                // first, 0x43e5b0) and the order's coordinator (an attack re-plan keeps the order's). A queued order adds a
                // block to the existing formations [M]: a unit that has a coordinator keeps it, its rank and member 0
                if (!queued || u.coord_id == 0) {
                    u.form_rank = lf.rank;
                    u.form_first = units_[idx[f[0]]].d.id;
                    if (!replan) u.coord_id = coord;
                }
                const V2 exact = slot_world(lf.centre, fwd, s);
                V2 target = exact;
                // s78n t20 F5 (MOVEMENT §4.3.1: the block goal := the accepted centre): the cell snap only for slots the
                // destination check did not place ([port] unchecked orders keep the older slot search)
                // not for an attack order (its goals come from the attack plan, exact)
                if (!(order.flags & kMoveFlagSkipValidation) && !lf.checked && !attack) target = pick_land_slot(u, target, taken);
                // s78n t20 (MOVEMENT §5.4.4 item 5, §4.3.1 item 6): the formation identity and the slot in its frame;
                // the single-member shortcut of the plan (no flag 0x20, no object goal; [port] flag 0x10 has no sender)
                u.form_id = form_id;
                u.form_slot = {-s.back, s.lateral};
                u.self_arrive =
                    f.size() == 1 && !(order.flags & kMoveFlagSkipValidation) && !order.skip_destination_check && !attack;
                // s78n t25.2 (MOVEMENT §4.3.2 item 8): the attack slot survives only an attack re-plan; every unit of an
                // attack order joins its formation's block
                if (!replan) u.atk_theta = u.atk_rho = 0.0f;
                u.atk_form = attack ? form_id : 0u;
                u.atk_target = attack ? order.attack.target : -1;
                u.self_goal = exact;  // s78n t20 F5: the shortcut measures to the exact goal, not a snapped cell
                u.goal = target;
                u.lane.clear();  // s78p: set below for a formation of 2+
                u.has_goal = true;
                u.need_path = true;
                u.arrived = false;
                u.failed = false;
                u.facing = lf.fresh ? kNoFacing : order.facing_deg;  // s78n t20 batch 2: a fresh block has no facings
                // s78k t01 (MOVEMENT §6.1, §3.5.1): the final facing and the flag-0x20 straight path of this move; a new
                // order drops a running arrival turn.
                u.final_facing = lf.fresh ? kNoFacing : order.final_facing_deg;
                u.forced = (order.flags & kMoveFlagSkipValidation) != 0;
                arrival_reset(u);  // the arrival turn state too
                // a re-plan starts at once, unless the unit still waits for its composition
                // #715 (MOVEMENT §3.2.1, plan 0x41c1a0 [H]): the queued-order delay is drawn for a one-member formation, or
                // for any land formation while ShouldSkipLandFormup is set (FoC: the draws above, in order)
                uint32_t delay = delays[s.member];
                if (queued && !k.should_skip_land_formup && f.size() == 1)
                    delay = static_cast<uint32_t>(rng.range_int(0, k.max_move_frame_delay));
                u.start_frame = pc ? kStartPending : replan && u.pend != 0 ? u.start_frame : frame + delay;
                if (pc) {
                    u.pend = serial;
                    u.adopted = false;  // it leaves the adopt's coordinator for the order's
                }
                u.formation_speed = f.size() > 1 ? fspeed : kInf;
                u.air_fit = kInf;  // #649: set again by the type-2 re-plan (attack_plan, below)
                u.in_formation = f.size() > 1;  // OI tactical
                u.exit_host = -1;  // s78n t18 (MOVEMENT §5.3): a new order ends the garrison-host gate of a unit that left
                if (u.d.team_container) {
                    // s78n t18 (FIGHTER_FLYING §7.7 item 5): a new order while moving is not taken at once - the
                    // container brakes at its rate (0x14), coasting straight on, then starts the new path from speed 0.
                    // s78n t26.5 (MOVEMENT §3.5.2 G): the coast starts at the path set (set_path_started); until the plan
                    // a moving container walks on along its old order path (team_walk)
                    u.fturn = false;
                    if (!(u.m.speed > 0.0f)) {
                        u.path_started = false;
                        u.m.state = LocoState::WalkStopped;
                    }
                }
                u.jiggle = V2{};
                // s78n t23 review fix 6 (MOVEMENT §5.4.1 "The stamp in full" item 7): the order path goes through the push
                // and stamps the unit's held records only when no collision record owns the unit; with an owner every
                // path record (the detour too) is destroyed with no stamp, and that record ends at its next service
                // an attack order's stamp waits for its plan (a failed plan sets no path, so no stamp)
                if (u.push_owner == kNoDetour && !attack) stamp_held(u, frame);
                end_push(u);  // a1k t03 [port]: a new move ends a pushed move
                u.threat = order.threat_threshold;  // §4.2
                if (u.d.locomotor != LocomotorKind::Default) {  // §4.3-4.6
                    SpecialMotion& sm = u.sm;
                    sm.dest = target;
                    sm.circling = false;
                    sm.idle_frames = 0;
                    sm.turn_back = false;
                    if (u.d.locomotor == LocomotorKind::LandBomber) {
                        // §4.6 state 0x16 (0x646990): a pass to the formation destination + 2 x XYExpansionDistanceLand
                        // ([M] along the approach direction) at Prepare_Strafe_Height + the target z.
                        V2 dir = normalize_retail(target - u.m.pos);
                        if (length_sq(dir) == 0.0f) dir = dir_from_deg(u.m.yaw);
                        u.goal = target + dir * (2.0f * k.xy_expansion_distance_land);
                        sm.pass_z = u.sp.prepare_strafe_height + terrain(target);
                        sm.state = LocoState::WalkStopped;
                    } else if (u.d.locomotor == LocomotorKind::Jetpack && !sm.airborne) {
                        sm.state = LocoState::None;
                    }
                }
            }
        }
    }
    // s78p (MOVEMENT §3.5.2 D / G, s78n t26 RE 2): a land formation of 2+ plans one formation path (0x417520: from
    // the members' centroid when the lead reaches it, else from the lead, to the formation's destination, for the
    // formation's class - attack_path) and every member follows its lane on it (0x413340, set_lanes), ending at its slot.
    // [port] built here at the order, with the order frame's positions (retail: at the plan, after the composition); not
    // for a forced-path order (flag 0x20: the straight path) or air members; a failed formation path leaves the members to
    // plan singly to their slots, as before.
    // The layout 0x40eb90 runs after the path (the form-up box oriented at the path's start, §4.3.1 item 1): [port] the
    // slots are laid out again along the formation path's first segment, so the members' left / right order is the
    // lanes' order (the layout keeps it, §4.3 item 2), and each member's slot is updated.
    if (!attack && !(order.flags & kMoveFlagSkipValidation) && !no_grid)
        for (LandForm& lf : forms) {
            if (lf.members.size() < 2) continue;
            const Unit& lead = units_[idx[lf.members[0]]];
            if (is_air(lead)) continue;
            V2 g = lf.centre;
            std::vector<V2> fpath;
            if (!attack_path(lead, lf.mask, lf.centroid, g, fpath) || fpath.size() < 2) {
                ++stats_.formation_path_failures;
                continue;
            }
            ++stats_.formation_paths;
            const V2 fwd0 = lane_dir(fpath, 0);
            if (length_sq(fwd0) > 0.0f) {
                lf.slots = layout_formation(mem, lf.members, fwd0, k);
                for (const Slot& s : lf.slots) units_[idx[s.member]].form_slot = {-s.back, s.lateral};
            }
            set_lanes(idx, lf, fpath, atk_keep, mem, 0.0f, lf.fresh ? kNoFacing : order.facing_deg);  // the facing
            // #715 (MOVEMENT §3.2.1 item 2 "several members, type 1" [H]; the formation path's start afterwards [M]):
            // with ShouldSkipLandFormup clear each member first walks a lead-in path to its form-up point, its slot in the
            // layout at the path's start (0x414d90). [port] retail's record is path kind 2 from the pathfinder 0x5a2830 (a
            // straight line only for block flag 0x20); the port pushes a straight line as top record kFormupRecord, and the
            // lane underneath resumes when the lead-in ends (the stack pop), as a popped detour does. [port] the F +0x9c
            // term (set by 0x417520 for a flag-0x20 block, which gets a lead-in even with the flag set) is not modelled:
            // flag-0x20 orders skip this formation path.
            if (!k.should_skip_land_formup && length_sq(fwd0) > 0.0f)
                for (const Slot& s : lf.slots) {
                    Unit& x = units_[idx[s.member]];
                    if (is_air(x) || x.forced || !x.has_goal) continue;
                    push_formup(x, slot_world(fpath.front(), fwd0, s), frame);
                }
        }
    // s78n t25.2 (MOVEMENT §4.3.2 items 2 and 6 - 7): the attack slots of a new order (0x438c10; not at a re-plan;
    // guard blocks too, by the guard L rule), then the attack plan of every formation (the "every member can
    // fire" stop, the slot leg, the fire trim, the member goals), before the squad start-delay draws below (a stopped
    // container gets no path, so no draw).
    if (attack) {
        ++(replan ? stats_.attack_replans : stats_.attack_orders);
        if (!replan) attack_slots(order, idx, forms);
        std::vector<uint8_t> plan_failed(idx.size(), 0);
        for (const LandForm& lf : forms)
            if (attack_plan(order, idx, lf, frame, atk_keep, mem, atk_snap))
                for (const uint32_t m : lf.members) plan_failed[m] = 1;
        // the order path's stamp of the held records (deferred from the slot loop) for the members that got one
        for (size_t n = 0; n < idx.size(); ++n)
            if (snapped[n] && !plan_failed[n] && atk_snap[n].push_owner == kNoDetour)
                stamp_held(units_[idx[n]], frame);
        for (size_t n = 0; n < idx.size(); ++n)
            if (plan_failed[n]) no_draw.push_back(idx[n]);
    }
    // s78n t14 (FIGHTER_FLYING §7.3 item 2, the path-set hook 0x5ad140 for a kind-1 path): a squad container standing still
    // (speed 0) that gets this move draws every steering member's start delay, synced int [0, Max_Move_Frame_Delay], in team
    // index order. [port] drawn here at the order (the order's units in index order, after the formation layout), not at
    // the path's arrival from the planner.
    for (uint32_t i : idx) {
        const Unit& tc = units_[i];
        // (s78n t20 batch 2: a container the failed zone validation left without a formation gets no path: no draw)
        if (!tc.d.team_container || tc.m.speed != 0.0f || !tc.has_goal) continue;
        if (std::find(no_draw.begin(), no_draw.end(), i) != no_draw.end()) continue;  // a failed plan sets no path
        for (const LandTeamSlot& e : land_team(tc.d.id))
            if (Unit* m = unit_ptr(e.member))
                m->start_delay = static_cast<uint32_t>(rng.range_int(0, cfg_.constants.max_move_frame_delay));
    }
}

/// ---- s78n t20 (MOVEMENT §4.3.1 items 3 - 4): the destination check of a land move order ----
// 0x439360: every formation whose lead (its seed) is a land layer object, nearest first to the group centroid C. The
// first one, R, is test-planned to D = R's own block goal (s78n t20 batch 2: for a position order the point validated
// for R's seed, §4.2 step 2 - not the raw order point); fewer than 2 path points end the pass with nothing changed (a
// lead on ground its class cannot enter: retail's region search needs the start region to pass the class mask). Axis a
// = the order's facing (not for a fresh block, which carries none), else the direction d1 of that path's last segment;
// phi = the signed angle from its first to its last segment. Passes n = 0 .. 40 over the centre Dn (D, then 20 x
// ceil(n / 8) out at (n mod 8) x 45 degrees; pass 0 tests nothing about D; for n >= 1 Dn must pass the lead's class, be
// zone-connected to D (0x50ee10) and be reachable from it by a straight line or a path <= 1.8 x the distance): each
// formation is placed by place_formation with the step direction v = normalise(rotate(centroid - C, phi)), or -d1 for
// the only formation or a zero offset; a formation that cannot be placed sends the pass to the next n. After n = 40 one
// forced pass at D accepts everything. The order is never refused. An impassable D (only when R's seed stands on ground
// its class cannot enter, or is airborne) is left as it is: retail's tries all fail there and the forced pass keeps D
// (§4.3.1 item 7, "What reaches the destination check"); [port] the port then keeps its slot search (pick_land_slot).
// [port] the taken rectangles of a failed pass are dropped.
// s78n t26 review round 2 (MOVEMENT §4.3.1 item 7 (c), §4.3.2 item 5 [H]): 0x4779e0 - of the movement classes whose
// mask lies inside the intersection of the members' masks, the one with the most mask bits ([port] [L] ties: the lowest
// class index; none inside: the intersection itself). One class for a single-class formation. bkm1 t03:
// 0x414720's switch to the class without the Shield bit is applied where the formation's goal is known
// (shield_free_mask, at the layout and again after the destination check).
uint32_t MovementSystem::best_class_within(uint32_t inter, bool& found) const {
    uint32_t best = inter;
    int32_t best_bits = -1;
    for (uint32_t c = 0; c < kMovementClassCount; ++c) {
        const uint32_t cm = cfg_.classes.mask(static_cast<int32_t>(c));
        if ((cm & ~inter) != 0u) continue;
        const auto bits = static_cast<int32_t>(std::popcount(cm));
        if (bits > best_bits) {
            best_bits = bits;
            best = cm;
        }
    }
    found = best_bits >= 0;
    return best;
}

void MovementSystem::set_form_mask(const std::vector<uint32_t>& idx, LandForm& lf, V2 goal) const {
    lf.inter = ~0u;
    for (const uint32_t m : lf.members) lf.inter &= units_[idx[m]].lp.mask;
    bool found = false;
    lf.best = best_class_within(lf.inter, found);
    lf.mask = lf.members.empty() ? lf.best : shield_free_mask(lf.inter, lf.best, units_[idx[lf.members[0]]].m.pos, goal);
}

// bkm1 t03 (MOVEMENT §4.3.1 item 7 (c) [H]): at every plan 0x414720 takes 0x4779e0's class c; when the goal G is
// zone-connected to the lead for c (or 0x50f480 validates it, G := the validated point) and G is also zone-connected to
// the lead for the best class without the Shield bit 0x40 (0x477b00: of the classes whose mask lies inside the members'
// intersection with bit 0x40 cleared, the one with the most bits), the formation plans for that class instead - so it
// keeps out of base-shield cells whenever the goal is reachable without them. [port] [L] ties as 0x4779e0 (the lowest
// class index); no grid: c.
uint32_t MovementSystem::shield_free_mask(uint32_t inter, uint32_t best, V2 lead, V2 goal) const {
    if (grid_.width() == 0 || grid_.height() == 0 || (best & kPassShield) == 0u) return best;
    V2 g = goal;
    if (!zone_connected(regions_, best, lead, g) && !zone_validate(regions_, goal, lead, best, g)) return best;
    bool found = false;
    const uint32_t ns = best_class_within(inter & ~kPassShield, found);
    if (!found || ns == best) return best;
    return zone_connected(regions_, ns, lead, g) ? ns : best;
}

uint32_t MovementSystem::plan_mask(const Unit& u) const {
    if (cfg_.mode != MoveMode::Land || !u.has_goal) return u.lp.mask;
    bool found = false;
    const uint32_t best = best_class_within(u.lp.mask, found);
    return shield_free_mask(u.lp.mask, found ? best : u.lp.mask, u.m.pos, u.goal);
}

void MovementSystem::destination_check(const MoveOrder& order, const std::vector<uint32_t>& idx, std::vector<LandForm>& forms,
                                       V2 group_c) {
    std::vector<uint32_t> ord;
    for (uint32_t i = 0; i < forms.size(); ++i)
        if (land_layer_object(units_[idx[forms[i].members[0]]])) ord.push_back(i);
    if (ord.empty()) return;
    std::stable_sort(ord.begin(), ord.end(), [&](uint32_t x, uint32_t y) {
        return length_sq(forms[x].centroid - group_c) < length_sq(forms[y].centroid - group_c);
    });
    const LandForm& rf = forms[ord[0]];
    const Unit& lead = units_[idx[rf.members[0]]];
    const V2 dest = rf.centre;
    if (!grid_.passable_world(lead.m.pos, rf.mask) || !grid_.passable_world(dest, rf.mask)) return;
    LandPathScratch sc;
    LandPath test;
    {
        LandPathRequest q;
        q.start = lead.m.pos;
        q.goal = dest;
        q.mask = rf.mask;
        q.clearance_radius = lead.d.radius > kCellSize && !lead.d.team_container ? lead.d.radius : 0.0f;  // as plan_land
        find_land_path(grid_, regions_, q, sc, test);
    }
    if (!test.ok || test.points.size() < 2) return;
    const size_t np = test.points.size();
    const V2 d0 = normalize_retail(test.points[1] - test.points[0]);
    const V2 d1 = normalize_retail(test.points[np - 1] - test.points[np - 2]);
    if (!(length_sq(d1) > 0.0f)) return;
    const V2 axis = order.facing_deg != kNoFacing && !rf.fresh ? dir_from_deg(order.facing_deg) : d1;
    // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B4, 0x439360 [H]): with Rotate_Formation_Facing_Moves (FoC true) and a facing, phi
    // is measured from the first segment to the facing; without the flag, to the path's last segment
    const V2 dl = order.facing_deg != kNoFacing && !rf.fresh && cfg_.constants.rotate_formation_facing_moves ? axis : d1;
    const float cphi = length_sq(d0) > 0.0f ? dot(d0, dl) : 1.0f, sphi = length_sq(d0) > 0.0f ? cross(d0, dl) : 0.0f;
    const bool several = ord.size() > 1;
    constexpr float kC = 0.70710678f;
    static constexpr V2 kRing[8] = {{1.0f, 0.0f}, {kC, kC}, {0.0f, 1.0f}, {-kC, kC}, {-1.0f, 0.0f}, {-kC, -kC}, {0.0f, -1.0f}, {kC, -kC}};
    std::vector<FootRect> taken;
    std::vector<V2> centres(ord.size());
    for (uint32_t n = 0; n <= 41; ++n) {
        const bool forced = n == 41;  // the forced pass at D after n = 40
        V2 dn = dest;
        if (n > 0 && !forced) {
            dn = dest + kRing[n % 8u] * (20.0f * static_cast<float>((n + 7u) / 8u));
            // the pass tests keep 0x4779e0's class (the test plan above is a plan: 0x414720's class)
            if (!grid_.passable_world(dn, rf.best) || !zone_connected(regions_, rf.best, dest, dn)) continue;
            if (!line_passable(grid_, dest, dn, rf.best)) {
                LandPathRequest q;
                q.start = dest;
                q.goal = dn;
                q.mask = rf.best;
                q.snap_goal = false;
                LandPath lp;
                find_land_path(grid_, regions_, q, sc, lp);
                if (!lp.ok || path_length(lp.points) > 1.8f * distance(dest, dn)) continue;
            }
        }
        taken.clear();
        bool ok = true;
        for (size_t r = 0; r < ord.size() && ok; ++r) {
            const LandForm& lf = forms[ord[r]];
            V2 v = d1 * -1.0f;
            if (several) {
                const V2 off = lf.centroid - group_c;
                const V2 rot = normalize_retail(V2{off.x * cphi - off.y * sphi, off.x * sphi + off.y * cphi});
                if (length_sq(rot) > 0.0f) v = rot;
            }
            ok = place_formation(idx, lf, dn, v, axis, r == 0, several, forced, taken, centres[r]);
        }
        if (!ok) continue;
        for (size_t r = 0; r < ord.size(); ++r) {
            forms[ord[r]].centre = centres[r];
            forms[ord[r]].checked = true;  // s78n t20 F5
        }
        // mov1 t05 (BKR1_RE_ANSWERS Q3 [H]): after the placement passes the Land-layer formations are sorted by
        // 0x43b110 - descending projection of the block goal on the order axis about D, front-most first - or, with order
        // flag 0x80, by 0x43b420 - descending speed of the slowest member, fastest first - and given ranks 0, 1, 2, ...
        // (descriptor +0x22c, copied to FormationClass +0x23c). [port] ties keep the nearest-first order (retail std::sort
        // is unstable).
        std::vector<uint32_t> rk = ord;
        const bool fastest = (order.flags & kMoveFlagDoubleClick) != 0;
        std::stable_sort(rk.begin(), rk.end(), [&](uint32_t x, uint32_t y) {
            if (fastest) return forms[x].speed > forms[y].speed;
            return dot(forms[x].centre - dest, axis) > dot(forms[y].centre - dest, axis);
        });
        for (size_t r = 0; r < rk.size(); ++r) forms[rk[r]].rank = static_cast<int32_t>(r);
        return;
    }
}

// 0x43d6a0, one formation: S = BetweenFormationSpacing, E = the destination query extension; (HX, HY) = the half extents
// of the union of its members' slot rectangles (slot +- the member's footprint half extents 0x396850; a lone squad
// container: its joint slot box); R = the rectangle (HX + S, HY + S) on `axis`. Up to 40 tries (destination_try_offset).
// A try is rejected when: several formations and R contains Dn; R overlaps a rectangle taken in this pass; its centre
// cell or R is impassable ([port] R's centre and corners); while "crossed", it is not zone-connected to Dn (0x50ee10) or
// its path from Dn is > 1.8 x the straight line; or the object test fails. Ground state (s78n t20 batch 2): "met" at the
// first impassable try, "crossed" at the next passable one; a try that fails after the ground tests while crossed,
// followed later by another impassable try, ends the tries at once. Before "met" the first formation uses the halved,
// alternating offsets. Object test: the layer objects in R grown by E, without the order's own units and, for a
// formation that is all Infantry / Bike or all Giant and not all squad containers, without single Infantry-class units;
// no owner test and no moving test. Each counts where it is going - its footprint at the end of its path with the final
// direction when it has one - and is a blocker when a member's slot rectangle (its half extents + S) overlaps it, the
// two classes interact and the member cannot crush it. Rejected iff the sum of the blockers' hx x hy > 0.15 x (HX + S)
// (HY + S). Accepted: `centre` and R joins the taken list. Forced pass: when no try is accepted, `centre` := the centre
// of the last try that reached the object test, or Dn when none did, and that rectangle joins the taken list.
// [port] the union box is centred where the slots put it (the port's layout is not centred on the destination).
bool MovementSystem::place_formation(const std::vector<uint32_t>& idx, const LandForm& f, V2 dn, V2 v, V2 axis, bool first,
                                     bool several, bool forced, std::vector<FootRect>& taken, V2& centre) const {
    const float sp = cfg_.constants.between_formation_spacing, ext = cfg_.constants.destination_query_extension;
    float x0 = 3.0e38f, x1 = -3.0e38f, y0 = 3.0e38f, y1 = -3.0e38f;
    bool all_inf = true, all_giant = true, all_containers = true;
    // s78n t20 F8 [port]: the slots are laid along the layout's forward axis f.fwd, R along `axis`: each slot rectangle's
    // centre and extents are taken in the axis frame (the same box when the two agree); formation_box
    const V2 right = formation_right(axis);
    if (!formation_box(idx, f, axis, x0, x1, y0, y1)) return false;
    for (const Slot& s : f.slots) {
        const Unit& m = units_[idx[s.member]];
        const int32_t cls = m.d.collision_class;
        all_inf = all_inf && (cls == kUccInfantry || cls == kUccBike);
        all_giant = all_giant && cls == kUccGiantVehicle;
        all_containers = all_containers && m.d.team_container;
    }
    const float hx = 0.5f * (x1 - x0) + sp, hy = 0.5f * (y1 - y0) + sp;
    const V2 box_off = axis * (0.5f * (x1 + x0)) + right * (0.5f * (y1 + y0));
    const float m_side = std::min(hx, hy);
    const bool skip_infantry = (all_inf || all_giant) && !all_containers;
    const auto inside = [](const FootRect& r, V2 p) {
        const V2 d = p - r.c;
        return std::fabs(dot(d, r.a)) <= r.hx && std::fabs(dot(d, perp_left(r.a))) <= r.hy;
    };
    std::vector<uint32_t> cand;
    LandPathScratch sc;
    enum class Ground : uint8_t { None, Met, Crossed };
    Ground ground = Ground::None;
    bool crossed_fail = false;  // a try failed after the ground tests while crossed
    bool reached = false;       // a try reached the object test (forced pass: the last one is taken)
    V2 last_c = dn;
    FootRect last_rect{dn + box_off, axis, hx, hy, false};
    for (uint32_t k = 0; k < 40; ++k) {
        const V2 c = dn + destination_try_offset(k, first && ground == Ground::None, v, m_side);
        const FootRect rect{c + box_off, axis, hx, hy, false};
        if (several && inside(rect, dn)) continue;
        bool hit = false;
        for (const FootRect& t : taken) hit = hit || foot_overlap(rect, t);
        if (hit) continue;
        bool pass = grid_.passable_world(c, f.mask) && grid_.passable_world(rect.c, f.mask);
        const V2 b = perp_left(axis);
        for (int corner = 0; corner < 4 && pass; ++corner) {
            const V2 p = rect.c + axis * ((corner & 1) ? hx : -hx) + b * ((corner & 2) ? hy : -hy);
            pass = grid_.passable_world(p, f.mask);
        }
        if (!pass) {
            if (crossed_fail) break;  // the early end
            if (ground == Ground::None) ground = Ground::Met;
            continue;
        }
        if (ground == Ground::Met) ground = Ground::Crossed;
        if (ground == Ground::Crossed) {
            if (!zone_connected(regions_, f.mask, dn, c)) {
                crossed_fail = true;
                continue;
            }
            if (!line_passable(grid_, dn, c, f.mask)) {
                LandPathRequest q;
                q.start = dn;
                q.goal = c;
                q.mask = f.mask;
                q.snap_goal = false;
                LandPath lp;
                find_land_path(grid_, regions_, q, sc, lp);
                if (!lp.ok || path_length(lp.points) > 1.8f * distance(dn, c)) {
                    crossed_fail = true;
                    continue;
                }
            }
        }
        // ---- the object test
        reached = true;
        last_c = c;
        last_rect = rect;
        layer_box_query(rect.c, std::sqrt(hx * hx + hy * hy) + ext, cand);
        float sum = 0.0f;
        for (uint32_t ci : cand) {
            if (std::find(idx.begin(), idx.end(), ci) != idx.end()) continue;  // the order's own units
            const Unit& o = units_[ci];
            if (skip_infantry && o.d.collision_class == kUccInfantry && !o.d.team_container) continue;
            // where it is going (0x43a7f0): the end of its path with the final direction when it has a path
            FootRect ro = foot_of(o);
            V2 end = o.m.pos, dir{};
            bool has_path = false;
            if (o.has_goal) {
                has_path = true;
                end = o.goal;
                const size_t n = o.m.path.size();
                dir = !o.need_path && n >= 2 ? o.m.path[n - 1] - o.m.path[n - 2] : o.goal - o.m.pos;
            } else if (o.pushed && o.push_path.size() >= 2) {
                has_path = true;
                const size_t n = o.push_path.size();
                end = o.push_path[n - 1];
                dir = o.push_path[n - 1] - o.push_path[n - 2];
            }
            if (has_path) {
                ro.c = end;
                const V2 dnorm = normalize_retail(dir);
                if (length_sq(dnorm) > 0.0f) ro.a = dnorm;
            }
            bool blocker = false;
            for (const Slot& s : f.slots) {
                const Unit& m = units_[idx[s.member]];
                if (!collision_classes_interact(m.d.collision_class, o.d.collision_class) || crushes(m, o)) continue;
                const V2 h = foot_half(m);
                const FootRect mr{slot_world(c, f.fwd, s), f.fwd, h.x + sp, h.y + sp, false};
                if (foot_overlap(mr, ro)) {
                    blocker = true;
                    break;
                }
            }
            if (blocker) {
                const V2 h = foot_half(o);
                sum += h.x * h.y;
            }
        }
        if (sum > 0.15f * hx * hy) {
            if (ground == Ground::Crossed) crossed_fail = true;
            continue;
        }
        centre = c;
        taken.push_back(rect);
        return true;
    }
    if (!forced) return false;
    centre = reached ? last_c : dn;
    taken.push_back(last_rect);
    return true;
}

float MovementSystem::collision_radius(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u ? steer_radius(*u) : 0.0f;
}

void MovementSystem::move_space(const MoveOrder& order, const std::vector<uint32_t>& idx, uint32_t frame,
                                const std::vector<uint32_t>& delays, uint32_t serial) {
    const MovementConstants& k = cfg_.constants;
    // cu8j t01 (MOVEMENT §4.6.4): the order's units wait for the space composition at the next coordinator update, which
    // draws the formations' ctor int(1, FPS) and starts each unit at the update frame + its offset below. [port] The
    // destinations are picked here, at the order.
    PendingComposition* pc = serial != 0 ? &pending_.back() : nullptr;
    if (pc) pc->forms.assign(1, {});
    std::vector<ObjectId> ordered;
    for (uint32_t i : idx) ordered.push_back(units_[i].d.id);
    std::sort(ordered.begin(), ordered.end());
    // MOVEMENT §4.6.4: a selected squadron occupies one slot, represented here by its first ordered fighter.
    std::vector<uint32_t> squadrons;
    const auto slot_key = [this](const Unit& u) {
        return u.fs.squad >= 0 && fhooks_.team_locomotor && !fhooks_.team_locomotor(u.d.id) ? u.d.id : fkey(u);
    };
    std::map<ObjectId, std::vector<uint32_t>> members;
    std::map<uint32_t, std::vector<uint32_t>> groups;  // the other ships, by layer
    for (uint32_t m = 0; m < idx.size(); ++m) {
        const Unit& u = units_[idx[m]];
        if (u.d.locomotor == LocomotorKind::Fighter) {
            auto& squad = members[slot_key(u)];
            if (squad.empty()) squadrons.push_back(m);
            squad.push_back(m);
        } else groups[u.d.space_layer].push_back(m);
    }
    std::vector<FormationMember> mem;
    for (uint32_t m : squadrons) {
        const Unit& u = units_[idx[m]];
        FormationMember f;
        f.id = u.d.id;
        f.pos = u.m.pos;
        f.max_speed = u.lp.max_speed;
        // bkm1 t05 (MOVEMENT §4.3 item 1 with the s78n t19 correction [H]): 0x41a080 ranks by the attack range
        // 0x3749d0 in space too (the speed key was a [port] stand-in)
        f.attack_range = eng_->attack_range(u.d.id);
        f.radius = u.d.radius;
        f.spacing = u.d.formation_spacing;
        f.hero = u.d.hero;
        f.type_name = u.d.type_name;
        f.grouping = u.d.grouping;
        f.order = u.d.formation_order;
        mem.push_back(f);
    }
    // [port: Gabriel 2026-11-13] fleet cohesion (MoveOrder::cohesion_tight): every ship of the order that is not a
    // fighter and can move plans at the slowest such ship's max speed, so the fleet keeps its spacing in flight. A loose
    // order (or a tight one with fewer than two such ships) clears the cap: retail behaviour.
    float cohesion = kInf;
    if (order.cohesion_tight) {
        uint32_t ships = 0;
        for (uint32_t i : idx) {
            const Unit& u = units_[i];
            if (u.d.locomotor == LocomotorKind::Fighter || !(u.lp.max_speed > 0.0f)) continue;
            cohesion = std::min(cohesion, u.lp.max_speed);
            ++ships;
        }
        if (ships < 2) cohesion = kInf;
    }
    // [port: Gabriel 2026-12-04] #157: the capped ships of a tight order also keep pace together (cohesion_pace), so a
    // speed factor on one of them or a slower turn holds the rest back.
    const uint32_t group = cohesion < kInf ? ++cohesion_serial_ : 0u;
    for (uint32_t i : idx) {
        Unit& u = units_[i];
        const bool fighter = u.d.locomotor == LocomotorKind::Fighter;
        u.cohesion_speed = fighter ? kInf : cohesion;
        u.cohesion_group = fighter ? 0u : group;
    }
    V2 dest = order.destination;
    if (space_.has_box()) {
        dest.x = std::clamp(dest.x, space_.box_min().x, space_.box_max().x);
        dest.y = std::clamp(dest.y, space_.box_min().y, space_.box_max().y);
    }
    // 0x5d4730, 0x5d58f0: the ships of an order arrive together. Each flies at the share of its speed that its way (0x5d05c0)
    // has of the longest one. A way counts the ship's height above or below the ordered point, which lies at height 0. In
    // an attack the ways lead to the target. A tight order has its own common speed.
    const auto way = [&](const Unit& u) {
        const V2 to = (order.attackers.empty() ? dest : order.attack_target) - u.m.pos;
        const float turn = length_sq(to) > 0.0f ? std::fabs(wrap_deg(heading_deg(to) - u.m.yaw)) : 0.0f;
        return std::sqrt(length_sq(to) + u.z * u.z) / u.lp.max_speed + (u.lp.turn_rate > 0.0f ? turn * 0.5f / u.lp.turn_rate : 0.0f);
    };
    const auto paced = [](const Unit& u) { return u.d.locomotor != LocomotorKind::Fighter && u.lp.max_speed > 0.0f; };
    float longest = 0.0f;
    for (uint32_t i : idx)
        if (group == 0 && !order.attack_again && paced(units_[i])) longest = std::max(longest, way(units_[i]));
    for (uint32_t i : idx) {
        Unit& u = units_[i];
        if (paced(u) && way(u) > 0.0f && way(u) < longest) u.cohesion_speed = std::max(u.lp.max_speed * way(u) / longest, k.space_idle_movement_speed);
    }
    const auto submit = [&](uint32_t member, V2 target, uint32_t delay, uint32_t avoid) {
        Unit& u = units_[idx[member]];
        u.goal = target;
        u.has_goal = true;
        u.space_plan = {{}, avoid, u.need_path ? u.space_plan.since : frame, target};
        u.need_path = true;
        u.arrived = false;
        u.failed = false;
        u.turning = false;
        u.facing = order.facing_deg;
        const uint32_t offset = delays[member] + delay;
        u.start_frame = pc ? kStartPending : frame + offset;
        if (pc) {
            pc->forms[0].push_back(u.d.id);
            pc->offsets.push_back(offset);
            u.pend = serial;
            u.adopted = false;
        }
        u.threat = order.threat_threshold;  // §4.2
        if (u.d.locomotor == LocomotorKind::Fighter) fighter_order(u);  // FIGHTER_FLYING §2 step 6
    };
    const bool validate = !(order.flags & kMoveFlagSkipValidation);
    // The spots given out on these layers: the goals of the ships that have not submitted their path yet (in retail an
    // order's ships submit theirs before the next order is placed).
    std::vector<ReservedSpot> reserved;
    const auto reserve_goals = [&](uint32_t layers) {
        reserved.clear();
        for (const Unit& u : units_) {
            if (!u.has_goal || (u.d.space_layer & layers) == 0) continue;
            if (!u.need_path || std::binary_search(ordered.begin(), ordered.end(), u.d.id)) continue;
            reserved.push_back({u.goal, u.d.radius * k.occupation_radius_coefficient_space});
        }
    };
    const auto near = [&](const Unit& u, V2 target, float start_radius, uint32_t avoid) {
        if (validate)
            target = find_space_destination(space_, k, target, u.m.pos, u.d.radius, u.d.space_layer, u.d.id, frame, reserved,
                                            start_radius, {}, avoid);
        reserved.push_back({target, u.d.radius * k.occupation_radius_coefficient_space});
        return target;
    };
    // MOVEMENT §4.6.4: each ship is a formation of its own; those of one layer are placed and started as a group.
    for (auto& [layer, members] : groups) {
        reserve_goals(layer);
        std::vector<uint32_t> placed;  // without a point of their own
        std::vector<SpaceGroupShip> ships;
        // attackers start the nearest to the target first, as 0x5d4730 orders them along the way
        std::stable_sort(members.begin(), members.end(), [&](uint32_t a, uint32_t b) {
            return length_sq(units_[idx[a]].m.pos - dest) < length_sq(units_[idx[b]].m.pos - dest);
        });
        const auto group_ship = [&](const Unit& u, V2 to) {
            return SpaceGroupShip{u.d.id, u.m.pos, u.z, u.d.radius, u.lp.max_speed, u.lp.turn_rate, length(type_half(u)),
                                  u.d.space_layer, space_avoid_mask(u, to)};
        };
        std::vector<uint32_t> attacking;
        std::vector<SpaceAttackShip> attackers;
        for (uint32_t m : members) {
            const Unit& u = units_[idx[m]];
            if (const auto a = order.attackers.find(u.d.id); a != order.attackers.end()) {
                attacking.push_back(m);
                attackers.push_back({group_ship(u, a->second.aim), u.m.yaw, a->second.stand_off, a->second.nearest});
            } else {
                placed.push_back(m);
                ships.push_back(group_ship(u, dest));
            }
        }
        std::vector<SpaceGroupShip> holding;
        for (ObjectId id : order.holding) {
            const Unit* u = unit_ptr(id);
            if (u && u->d.space_layer == layer) holding.push_back(group_ship(*u, u->m.pos));
        }
        const V2 aim = attacking.empty() ? V2{} : order.attackers.at(units_[idx[attacking[0]]].d.id).aim;
        const auto spots = place_space_attack(space_, k, aim, holding, attackers, frame, reserved);
        for (size_t i = 0; i < attacking.size(); ++i) {
            const Unit& u = units_[idx[attacking[i]]];
            const uint32_t avoid = attackers[i].ship.mask;
            const V2 spot = spots[i] ? *spots[i] : near(u, order.attackers.at(u.d.id).point, 0.0f, avoid);  // #1407
            submit(attacking[i], spot, static_cast<uint32_t>(i) * k.space_pathfind_frame_delay_delta, avoid);
        }
        const std::vector<SpaceGroupMove> moves = place_space_group(space_, k, dest, ships, frame, reserved, validate);
        for (size_t i = 0; i < placed.size(); ++i) submit(placed[i], moves[i].destination, moves[i].delay, ships[i].mask);
    }
    uint32_t squadron_layers = 0;
    for (uint32_t m : squadrons) squadron_layers |= units_[idx[m]].d.space_layer;
    if (squadron_layers != 0) reserve_goals(squadron_layers);
    for (const std::vector<uint32_t>& bucket : kmeans_buckets(mem, k.max_formation_area)) {
        for (const std::vector<uint32_t>& f : split_into_formations(mem, bucket, k)) {
            V2 c{};
            for (uint32_t m : f) c = c + mem[m].pos;
            c = c * (1.0f / static_cast<float>(f.size()));
            V2 fwd = order.facing_deg != kNoFacing ? dir_from_deg(order.facing_deg) : normalize_retail(dest - c);
            if (length_sq(fwd) == 0.0f) fwd = {1.0f, 0.0f};
            uint32_t n = 0;
            for (const Slot& s : layout_formation(mem, f, fwd, k)) {  // the attack-range key
                const uint32_t member = squadrons[s.member];
                const Unit& u = units_[idx[member]];
                const auto attacker = order.attackers.find(u.d.id);
                const bool pointed = attacker != order.attackers.end();
                const V2 target = near(u, pointed ? attacker->second.point : slot_world(dest, fwd, s),
                                       order.search_from_goal || pointed ? 0.0f : -1.0f, kSpaceDefaultMask);  // #1407
                const uint32_t delay = n++ * k.space_pathfind_frame_delay_delta;
                for (uint32_t m : members.at(slot_key(u))) submit(m, target, delay, kSpaceDefaultMask);
            }
        }
    }
}

std::optional<V2> MovementSystem::space_path_end(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    if (!u || (u->has_goal && u->need_path)) return std::nullopt;
    if (!u->following) return u->m.pos;
    return u->flight == Flight::Steered || u->wps.empty() ? u->goal : u->wps.back().pos;
}

V2 MovementSystem::space_position_ahead(ObjectId id, uint32_t frame, uint32_t ahead) const {
    const Unit* u = unit_ptr(id);
    if (!u) return {};
    const bool fighter = u->d.locomotor == LocomotorKind::Fighter;
    if (u->following && !fighter && u->flight == Flight::Planned && !u->wps.empty())
        return eval_space_path(u->wps, static_cast<float>(frame - u->path_start + ahead) + u->path_lag).pos;
    if (!u->following && !fighter) return u->m.pos;
    float way = u->m.speed * static_cast<float>(ahead);
    if (!fighter) way = std::min(way, distance(u->m.pos, u->goal));
    return u->m.pos + dir_from_deg(u->m.yaw) * way;
}

void MovementSystem::stop(std::span<const ObjectId> ids) {
    fform_stop(ids);  // Stop drops the fighter formations
    for (ObjectId id : ids) {
        Unit* u = unit_ptr(order_id(id));  // a steering member's stop stops its container
        if (!u) continue;
        if (is_air(*u) && u->d.locomotor == LocomotorKind::LandBomber) continue;  // §4.6 [port]: a bombing pass runs out
        u->has_goal = false;
        u->need_path = false;
        u->pend = 0;  // cu8j t01 [port]: a stop leaves a composition still waiting
        if (u->start_frame == kStartPending) u->start_frame = 0;
        u->m.path.clear();
        u->make_for(0);
        // #905: FLYING_LOCOMOTOR's stop (vf +0x138 = 0x63d040 [H]) clears the path stack (0x42cfc0 -> 0x554480) and enters
        // the loiter 0x27 without touching the speed (pack +0xec): the flyer flies straight on at its speed
        if (u->d.locomotor != LocomotorKind::Flying) u->m.speed = 0.0f;
        u->m.state = LocoState::WalkStopped;
        u->around.clear();  // the path stack is cleared
        u->form_id = 0;     // it leaves its formation
        u->form_rank = 0;   // and its coordinator
        u->form_first = -1;
        u->coord_id = 0;
        u->cohesion_speed = kInf;  // [port] fleet cohesion: a stop ends the move's cap
        u->cohesion_group = 0;     // and its pace group (#157)
        u->self_arrive = false;
        u->atk_theta = u->atk_rho = 0.0f;  // a stop drops the attack block (halt() keeps it)
        u->atk_form = 0;
        u->atk_target = -1;
        u->lane.clear();  // s78p: a lane not yet taken goes with the order
        u->lane_d = 0.0f;
        u->lane_z = 0.0f;
        u->coast = u->fturn = u->path_started = false;  // s78n t18 (0x5ad320): state 0x16, the speed zeroed at once
        u->exit_host = -1;  // s78n t18 [port]: Stop counts as the unit's next order for the garrison-host gate
        end_push(*u);  // a1k t03 [port]: a stop ends a pushed move
        u->following = false;
        arrival_reset(*u);  // s78l t02
        u->wps.clear();
        if (cfg_.mode == MoveMode::Space) park_space(*u, u->path_start);
        switch (u->d.locomotor) {  // §4.3-4.7 [port]: where a stop leaves the special locomotors
            case LocomotorKind::Jetpack: u->sm.state = u->sm.airborne ? LocoState::WalkEndMove : LocoState::WalkStopped; break;
            case LocomotorKind::Flying:
                u->sm.state = LocoState::FlyNoPath;
                u->sm.idle_frames = 0;
                u->sm.dest = u->m.pos;
                break;
            case LocomotorKind::Bike: u->sm.state = LocoState::BikePreStopped; break;
            case LocomotorKind::Fighter:
                u->goal = u->m.pos;
                if (is_fighter(*u)) {
                    fighter_stop(*u);
                } else {
                    u->sm.state = LocoState::FighterIdle;
                }
                break;
            default: break;
        }
    }
}

void MovementSystem::halt(std::span<const ObjectId> ids, uint32_t frame) {
    for (const ObjectId id : ids) {
        const ObjectId one[] = {id};
        Unit* u = unit_ptr(order_id(id));
        if (!u || cfg_.mode != MoveMode::Land || u->d.locomotor != LocomotorKind::Default || u->deploy != LocoState::None) {
            const float th = u ? u->atk_theta : 0.0f, rh = u ? u->atk_rho : 0.0f;  // the block is kept
            const uint32_t af = u ? u->atk_form : 0u;
            const ObjectId at = u ? u->atk_target : -1;
            const uint32_t fid = u ? u->form_id : 0u;  // s78o: and the formation identity
            const int32_t frk = u ? u->form_rank : 0, ffi = u ? u->form_first : -1;  // and the coordinator
            const uint32_t cid = u ? u->coord_id : 0u;
            stop(one);
            if (u) {
                u->atk_theta = th;
                u->atk_rho = rh;
                u->atk_form = af;
                u->atk_target = at;
                u->form_id = fid;
                u->form_rank = frk;
                u->form_first = ffi;
                u->coord_id = cid;
            }
            continue;
        }
        const float v = u->m.speed;
        const LocoState s = u->m.state;
        // s78n t25.2 (MOVEMENT §4.3.2 item 8): the land stop and item 6's stop end the walk, not the attack block
        // s78o (FIGHTER_FLYING §7.5 item 4): nor the formation - form_id (form_slot is not touched by stop()) stays,
        // so halted mates side-step by the footprint overlap coefficient, not the distance ramp, and the deploy gate keeps
        // the formation together
        const float th = u->atk_theta, rh = u->atk_rho;
        const uint32_t af = u->atk_form;
        const ObjectId at = u->atk_target;
        const uint32_t fid = u->form_id;
        const int32_t frk = u->form_rank, ffi = u->form_first;  // mov1 t05
        const uint32_t cid = u->coord_id;
        stop(one);
        u->atk_theta = th;
        u->atk_rho = rh;
        u->atk_form = af;
        u->atk_target = at;
        u->form_id = fid;
        u->form_rank = frk;
        u->form_first = ffi;
        u->coord_id = cid;
        if (!(v > 0.0f)) continue;
        u->m.speed = v;  // the speed is kept: the unit brakes through End Move
        u->m.state = s;
        brake_to_stop(*u, frame);
    }
}

void MovementSystem::clear_attack_block(std::span<const ObjectId> ids) {
    for (const ObjectId id : ids) {
        Unit* u = unit_ptr(order_id(id));
        if (!u) continue;
        u->atk_theta = u->atk_rho = 0.0f;
        u->atk_form = 0;
        u->atk_target = -1;
    }
}

void MovementSystem::brake_to_stop(Unit& u, uint32_t frame) {
    const float v = u.m.speed, dec = u.lp.decel;
    if (u.d.team_container && v > 0.0f) {
        u.coast = true;  // 0x14 with no top path: the coast brakes at the team rate (team_walk)
        return;
    }
    if (u.d.team_container || !(v > 0.0f) || !(dec > 0.0f)) {
        u.m.speed = 0.0f;
        u.m.state = LocoState::WalkStopped;
        u.coast = false;
        return;
    }
    // s78n t26.4 (MOVEMENT §3.5.2 C.1 / C.4, §5.4.1 "The impassable-cell rule" item 3): a Walk unit keeps its speed and
    // state; with no started path its walk goes to End Move at T = a and coasts along its last frame's displacement to
    // 0x15 (the t20 braking stub record is gone)
    (void)frame;
}

// L1 systems: Teleport (0x3a8f90): stop, place, re-register (collision tree / stationary space track).
bool MovementSystem::set_heading(ObjectId id, float yaw_deg) {
    Unit* u = unit_ptr(id);
    if (!u) return false;
    u->m.yaw = wrap_deg(yaw_deg);
    return true;
}

bool MovementSystem::turn_in_place(ObjectId id, float yaw_deg, uint32_t frame) {
    if (cfg_.mode != MoveMode::Space) {
        // #90 (Walk vf +0x218 0x61e4b0 [H]): the kind-5 record ends at once into the arrival turn to its heading; the turn
        // runs from the next tick (arrival_turn_frame). The special land locomotors: the stub 0x13b7d0. [port] idle units
        // only; a team container (0x5ad3f0) is refused.
        Unit* u = unit_ptr(id);
        if (!u || u->d.locomotor != LocomotorKind::Default || is_air(*u) || u->d.team_container) return false;
        if (u->has_goal || u->pushed || u->deploy != LocoState::None) return false;
        u->final_facing = wrap_deg(yaw_deg);
        land_arrival_turn(*u);
        arrival_turn_rest(*u);
        return true;
    }
    if (const FighterSquad* s = squad_ptr(id)) {  // TEAM_LOCOMOTOR 0x62fe10: each member (the fighter locomotor accepts)
        const std::vector<ObjectId> members = s->members;
        for (const ObjectId m : members) (void)turn_in_place(m, yaw_deg, frame);
        return true;
    }
    Unit* u = unit_ptr(id);
    if (!u) return false;
    if (is_fighter(*u)) {  // FIGHTER_LOCOMOTOR 0x5cb490: Dead_Stop only - the heading is its stored orientation
        if (u->sm.state != LocoState::FighterDeadStop) return false;
        u->fs.stored = FAttitude{0.0f, 0.0f, fighter_wrap360(yaw_deg)};
        return true;
    }
    const ObjectId one[] = {id};
    stop(one);
    const float to = wrap_deg(yaw_deg);
    if (!(std::fabs(wrap_deg(to - u->m.yaw)) > 0.01f) || !(u->lp.turn_rate > 0.0f)) return true;
    u->facing = to;
    u->has_goal = true;
    u->arrived = false;
    start_space_turn(*u, to, frame);
    park_space(*u, frame);
    return true;
}

bool MovementSystem::teleport(ObjectId id, V2 pos, float z, float yaw_deg, uint32_t frame) {
    Unit* u = unit_ptr(id);
    if (!u) return false;
    u->has_goal = false;
    u->need_path = false;
    u->arrived = false;
    u->pend = 0;  // cu8j t01 [port]: the order is dropped, so is its waiting composition
    if (u->start_frame == kStartPending) u->start_frame = 0;
    u->m.path.clear();
    u->make_for(0);
    u->m.speed = 0.0f;
    u->m.state = LocoState::WalkStopped;
    u->following = false;
    arrival_reset(*u);  // s78l t02
    u->wps.clear();
    u->around.clear();  // s78n t18
    u->form_id = 0;     // s78n t20
    u->form_rank = 0;   // mov1 t05
    u->form_first = -1;
    u->coord_id = 0;
    u->self_arrive = false;
    u->atk_theta = u->atk_rho = 0.0f;  // s78n t25.2
    u->atk_form = 0;
    u->atk_target = -1;
    u->lane.clear();  // s78p
    u->lane_d = 0.0f;
    u->lane_z = 0.0f;
    if (cfg_.mode == MoveMode::Land) u->path_change = frame;
    u->coast = u->fturn = u->path_started = false;
    end_push(*u);  // a1k t03 [port]: a teleport ends a pushed move
    const V2 old = u->m.pos;
    u->m.pos = pos;
    u->m.yaw = wrap_deg(yaw_deg);
    u->z = z;
    if (u->d.locomotor != LocomotorKind::Default) {  // §4.3-4.7: idle where placed
        u->sm.anim = AnimPlay{};
        u->sm.dest = pos;
        u->goal = pos;
        if (u->d.locomotor == LocomotorKind::Jetpack) {
            u->sm.state = LocoState::WalkStopped;
            u->sm.airborne = false;
        } else if (u->d.locomotor == LocomotorKind::Flying) {
            u->sm.state = LocoState::FlyNoPath;
            u->sm.idle_frames = 0;
        } else if (u->d.locomotor == LocomotorKind::Bike) {
            u->sm.state = LocoState::BikeStopped;
        } else if (u->d.locomotor == LocomotorKind::Fighter) {
            u->sm.state = LocoState::FighterIdle;
            if (is_fighter(*u)) {  // [port] placed at rest: V = 0, D = P, path dropped
                u->fs.b.p = {pos.x, pos.y, z};
                u->fs.b.v = F3{};
                u->fs.b.o.yaw = fighter_wrap360(yaw_deg);
                u->fs.dest = u->fs.b.p;
                u->fs.idx = 0;
                u->fs.hold = 0;
            }
        }
    }
    if (cfg_.mode == MoveMode::Land && u->d.team_container) {
        // s78n t18 (FIGHTER_FLYING §7.4, 0x3abb80(K, pos)): every member of the container's TEAM list is put at pos +
        // (m.P - K.P), its offset from the container kept, with its locomotor idle; member facings are not written. The
        // steering members and the members suspended for a hero clash ([port] they are TEAM entries too); a parked
        // (garrisoned) member is not in the system and keeps its stored offset. Start delays, jiggle, the slots and the
        // laid-out flag are untouched.
        const ObjectId k = u->d.id;
        const auto place = [&](Unit& m) {
            m.m.pos = pos + (m.m.pos - old);
            m.m.speed = 0.0f;
            m.m.state = LocoState::WalkStopped;
            m.recovery = 0;
            if (height_) m.z = height_(m.m.pos.x, m.m.pos.y);
            update_tree(m);
        };
        for (Unit& m : units_)
            if (m.anchor == k) place(m);
        for (const LandTeamSlot& p : parked_)
            if (p.container == k)
                if (Unit* m = unit_ptr(p.member)) place(*m);
    }
    if (cfg_.mode == MoveMode::Land) update_tree(*u);
    else park_space(*u, frame);
    return true;
}

}  // namespace alamo::tactical::movement
