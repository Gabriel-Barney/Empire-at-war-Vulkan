#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

Vec3 TacticalBattle::slot_position(uint8_t side, uint32_t mask) {
    const uint32_t k = deployment_.placed[side]++;
    const float spacing = space_ ? cfg_.space_spacing : cfg_.land_spacing;
    const float row = static_cast<float>(k / 6u), col = static_cast<float>(k % 6u) - 2.5f;
    const Vec3 f = deployment_.facing[side];
    const Vec3 right{-f.y, f.x, 0.0f};
    const Vec3 p{deployment_.anchor[side].x - f.x * row * spacing + right.x * col * spacing,
                 deployment_.anchor[side].y - f.y * row * spacing + right.y * col * spacing, 0.0f};
    return snap_passable(p, mask, true);
}

Vec3 TacticalBattle::snap_passable(Vec3 p, uint32_t mask, bool always) const {
    float mn[2], mx[2];
    if (map_state_.map.playable_box(mn, mx)) {
        p.x = std::clamp(p.x, mn[0], mx[0]);
        p.y = std::clamp(p.y, mn[1], mx[1]);
    }
    if (!space_ && movement_) {
        const mv::PassabilityGrid& g = movement_->grid();
        if (!always && g.passable_world({p.x, p.y}, mask)) {
            p.z = map_state_.map.terrain.sample_height(p.x, p.y);
            return p;
        }
        const int32_t cx = mv::world_to_cell(p.x), cy = mv::world_to_cell(p.y);
        bool found = false;
        for (int32_t r = 0; r <= 60 && !found; ++r)
            for (int32_t dy = -r; dy <= r && !found; ++dy)
                for (int32_t dx = -r; dx <= r && !found; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                    if (!g.passable_cell(cx + dx, cy + dy, mask)) continue;
                    const mv::V2 c = mv::cell_center(cx + dx, cy + dy);
                    p.x = c.x;
                    p.y = c.y;
                    found = true;
                }
        p.z = map_state_.map.terrain.sample_height(p.x, p.y);
    }
    return p;
}

void TacticalBattle::deploy(TacticalMode& mode, uint32_t pi, SimRng& rng, uint32_t member_first, uint32_t member_count) {
    Participant& P = parts_[pi];
    const bool range = member_first != 0 || member_count != 0xFFFFFFFFu;  // one landing unload step
    if (!P.begin_deploy(range)) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const uint8_t side = P.side;
    const bool flies = flies_as_transport(P), team = !flies && !rules_->type(P.type).members.empty();
    if (P.unplaced) return;  // §3.2 step 4: no free marker -> not spawned (the galactic structure is untouched)
    // 1. member objects (each consumes an id), movement.
    const size_t first = units_.size();
    std::vector<uint32_t> members_types = spawn_types(P);
    if (flies && (P.reserve || !P.built)) {
        // #2147 [H]: in the reserve the company's own population counts; its ships then count with theirs (0x2bf2d0), and a
        // transport that starts the battle with none (0x2a00b0).
        P.pop = 0.0f;
        for (const uint32_t t : members_types)
            if (P.reserve || t != rules_->type(P.type).space_transport) P.pop += participant_pop(rules_->type(t));
    }
    if (P.other_type >= 0) members_types.assign(P.spots.size(), static_cast<uint32_t>(P.other_type));  // §3.2 step 3
    size_t spot = 0;
    const size_t mk_end = std::min(members_types.size(), static_cast<size_t>(member_first) + member_count);
    for (size_t mk = member_first; mk < mk_end; ++mk) {
        const uint32_t t = members_types[mk];
        mv::UnitDesc md = mv::unit_desc_from_type(types, t);
        md.locomotor = mv::locomotor_kind_from_type(types, t, space_ ? mv::MoveMode::Space : mv::MoveMode::Land);  // REMAINING_GAPS §4.3-4.7
        Vec3 pos;
        Vec3 face = deployment_.facing[side];
        // s78i t02 (TACTICAL_COMBAT §3.1.1 "other spawns"): a reserve drop (0x2b5fe0 land / 0x2bf2d0 space) gives every
        // object it creates the owner's entry-facing record (mode +0x288; yaw 0 when unset). A landing object's company
        // takes the per-member unload facing of deployment_.drop_face.
        if (P.reserve && !range && !deployment_.deploy_unload) {
            const Vec3 df = side < kMaxSides ? deployment_.drop_facing[side] : Vec3{};  // as spawn_landing: the participant's side record
            face = df.x == 0.0f && df.y == 0.0f ? facing_of_yaw(0.0f) : df;
        }
        if (mk < deployment_.drop_face.size()) face = deployment_.drop_face[mk];
        const bool lead_sw = space_ && bt_.has_lead_marker() && !P.reserve && bt_.lead_object() == objects::kNoObjectId && bt_is_super_weapon(t);
        if (spot < P.spots.size()) {  // §3.2: the marker chosen for the starbase / structure / step-3 type
            pos = P.spots[spot].first;
            face = P.spots[spot].second;
            ++spot;
        } else if (P.starbase) {
            pos = {deployment_.anchor[side].x - deployment_.facing[side].x * 600.0f, deployment_.anchor[side].y - deployment_.facing[side].y * 600.0f, 0.0f};
        } else if (lead_sw) {
            pos = bt_.lead_position();  // battle host: the spawned super-weapon at DEATH_STAR_POSITION (TACTICAL_GAPS §4.8) [M]
        } else if (!deployment_.drop_pos.empty()) {  // a1g t04 follow-up: order_reinforce's land drop layout (member order)
            // the slots passed land_drop_valid, so they are used as they are (no clamp, no nearest-cell move).
            const size_t k = mk;
            if (k < deployment_.drop_pos.size()) {
                pos = deployment_.drop_pos[k];
                if (!space_) pos.z = map_state_.map.terrain.sample_height(pos.x, pos.y);
            } else {
                pos = slot_position(side, movement_->classes().mask(md.movement_class));
            }
        } else {
            pos = slot_position(side, space_ ? 0u : movement_->classes().mask(md.movement_class));
        }
        // 0x388faa: add the newly created ship's layer once, regardless of which placement supplied its position.
        if (space_) pos.z += md.layer_z;
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = P.owner;
        sp.position = pos;
        sp.facing = face;
        sp.parent_mode_id = P.built ? objects::kNoObjectId : P.galactic_id;  // a pool entry from tactical production
        const objects::ObjectHandle h = mode.spawn(sp, 1.0f);
        if (lead_sw) {  // battle host: lead object +0x28 = the spawned super-weapon's id
            bt_.register_lead(mode.primary().id(h), pi);
        }
        Unit u;
        u.id = mode.primary().id(h);
        u.h = h;
        u.participant = pi;
        u.type = t;
        u.side = side;
        u.movable = mode.movable(h) && !P.starbase && !P.structure;
        const auto& ti = galaxy_->rules().types;
        u.power = t < ti.size() ? ti[t].ai_combat_power : 0.0f;
        if (u.movable) {
            md.id = u.id;
            md.pos = {pos.x, pos.y};
            md.z = pos.z;
            md.yaw_deg = yaw_of(face);
            md.owner = P.owner;  // OI tactical: crush hostility
            mv_type_extents(md, t);  // s78n t20
            arrival_note(md.id, ArrivalStep::Movement, md.owner);
            movement_->add_unit(md);
        }
        if (side < kMaxSides && u.movable && !P.reserve && !P.built && !stats_.start_placed[side]) {  // s78n t20 (stats only)
            stats_.start_placed[side] = true;
            stats_.first_start[side] = pos;
        }
        units_.push_back(u);
        ++P.spawned;
        ++P.alive;
        ++stats_.spawned;
        if (P.reserve) records_.story_reinforced_.push_back(u.id);  // L1/S4 wave 2b story hook (STORY_REINFORCE)
    }
    // 2. REMAINING_GAPS §3.4 team helper 0x2a5a60 (start placement 0x2a00b0): it runs when the first spawned member's type
    //    has Create_Team, or always in space. Members in list order in chunks of min(k, remaining), k = the company's
    //    Max_Squad_Size (default 10); per chunk one object of the Create_Team_Type (fallback "Team"; neither resolves ->
    //    nothing), owner / facing of the chunk's first member, position = the chunk's float centroid [M: the land
    //    passability snap of the centroid is not applied], TEAM behaviour type = the team type, or the company type when
    //    Create_Team_Type is empty. Land companies without Create_Team keep separate members (no container). Containers
    //    are created after every member (ids ascending: members, then the teams in chunk order); then the members join
    //    combat / abilities in id order, then the containers (S10-int: not in the trees, not combat units; the ability
    //    system services them). [M] Space formation offsets of the members are not applied (members keep their slots).
    uint32_t team_obj = 0xFFFFFFFFu, team_beh = 0xFFFFFFFFu, squad = 0;
    const bool run_team = team && units_.size() > first && bt_team(P.type, units_[first].type, team_obj, team_beh, squad);
    std::vector<std::vector<tc::ObjectId>> groups;
    const size_t c0 = teams_.containers.size();
    if (run_team) {
        const size_t n = units_.size() - first, g = static_cast<size_t>(squad);
        for (size_t s = 0; s < n; s += g) {
            const size_t end = std::min(n, s + g);
            Vec3 c{0.0f, 0.0f, 0.0f};
            for (size_t i = first + s; i < first + end; ++i) {
                const Vec3 p = mode.primary().position(units_[i].h);
                c.x = c.x + p.x;
                c.y = c.y + p.y;
                c.z = c.z + p.z;
            }
            const float inv = static_cast<float>(end - s);
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(team_obj);
            sp.owner = mode.primary().owner(units_[first + s].h);
            sp.position = Vec3{c.x / inv, c.y / inv, c.z / inv};
            sp.facing = mode.primary().facing(units_[first + s].h);
            const objects::ObjectHandle ch = mode.primary().create(sp);
            Container ct;
            ct.id = mode.primary().id(ch);
            ct.h = ch;
            ct.team = true;
            ct.type = team_beh;
            ct.owner = sp.owner;
            ct.squad_type = P.type;  // S7 fighters: Squadron_Formation_Error_Tolerance
            ct.alive = static_cast<uint32_t>(end - s);
            groups.emplace_back();
            for (size_t i = first + s; i < first + end; ++i) {
                units_[i].container = static_cast<uint32_t>(teams_.containers.size());
                groups.back().push_back(units_[i].id);
            }
            teams_.add_container(ct);
            ++stats_.containers;
            bt_.mark_used();
            // cu8l t01 (CU8K_T02_T06_RE §1.2, §4 rules 1 / 4): a land team container's LandTeamContainer locomotor
            // registers it at creation (0x5abac0: its own coordinator, Move_To its own position, no formation): no draw
            // now; the coordinator composes at the next step 10 (one int(1, FPS), coordinator creation order) unless an
            // order takes the members first. s78n t03 (TACTICAL_COMBAT §5.4.4 item 2): the container is a movement unit
            // walking its own path, its members steering to their slots, so its own coordinator holds it. [port] A squad
            // with a member that cannot steer (mv_squad_add false) keeps the members standing in for the container.
            mv_register_land_team(mode, teams_.containers.size() - 1, team_obj, groups.back());
        }
    }
    // 3. combat / ability units (hardpoint draws, HardPoints order), then the containers.
    for (size_t i = first; i < units_.size(); ++i) {
        Unit& u = units_[i];
        tc::UnitSpawn cs;
        cs.id = u.id;
        cs.desc = desc_of(u.type);
        cs.owner = P.owner;
        cs.position = tv(mode.primary().position(u.h));
        cs.facing = tv(mode.primary().facing(u.h));
        // s78f t07 (TACTICAL_COMBAT §3.1.1 "Team targeting copies"): a land team member joins combat with its team (the
        // container's object id); the chunk's first member (list order, the lowest id, as slot 31's 0x4ec820) is the
        // team_leader standing in for the container, which is no combat unit here. This runs the TeamTargeting copy,
        // team scoring and the Take_Damage redirect / share and convert team rules. [port] Space squadrons keep their
        // FIGHTER_FLYING §4.10 B shared target and are not registered (no space team targeting service).
        if (!space_ && u.container != kNoContainer) {
            cs.team = static_cast<uint32_t>(teams_.containers[u.container].id);
            cs.team_leader = i == first || units_[i - 1].container != u.container;
        }
        // s78g t06 (TACTICAL_COMBAT §3.6 step 2, no mode gate): a space squadron member still counts in its squadron for
        // the Take_Damage redirect / share rules (vanilla Luke_XWing in Red Squadron, TIE_Prototype in Vader's squadron).
        if (space_ && u.container != kNoContainer) cs.damage_team = static_cast<uint32_t>(teams_.containers[u.container].id);
        arrival_note(cs.id, ArrivalStep::Abilities, cs.owner);
        abilities_->add_unit(cs, cs.desc, frame_, rng, u.container != kNoContainer ? teams_.containers[u.container].id : tc::kNoObject);
        arrival_note(u.id, ArrivalStep::Hangar);
        hg_adopt(u, rng);  // hangars: engine mode enter, SPAWN_SQUADRON add_carrier (attach order)
        arrival_note(u.id, ArrivalStep::Range);
        u.range = combat_->attack_range(u.id);
        arrival_note(u.id, ArrivalStep::Garrison);
        s4_register(mode, u);  // S4: garrison holder / occupant
        arrival_note(u.id, ArrivalStep::SpecialWeapons);
        l1_register(mode, u.h, static_cast<int32_t>(u.type));  // L1 systems: special-weapon / TSW pack
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
        if (mode.primary().has_behavior(u.h, kDamageTrackingBehavior)) {
            arrival_note(u.id, ArrivalStep::DamageTracking);
            damage_tracking_.enable(u.id, combat_->max_health(u.id), combat_->max_shield_of(u.id));
            u.tracked = true;
            u.dt_next = frame_;  // a new behaviour instance is due at once
        }
#endif
    }
    // cu8j t02 (MOVEMENT §4.7.3): the team helper 0x2a5a60 adopts each chunk's container (0x39bcb0, one FormationClass
    // ctor draw when it qualifies) right after creating it, before the next chunk: the adopt follows each container's
    // creation draws. The skirmish company placer runs the helper only for a Create_Team first member (the port's space
    // containers of other companies are not adopted).
    // cu8l t01 (CU8K_T02_T06_RE §4 rule 4): it draws only in space (TeamLocomotor squadrons); a land container already
    // sits in the coordinator its locomotor made (above), so the predicate's check 5 fails: no draw.
    // cu8l t02 (CU8K_T02_T06_RE §3 row 0x6a1f90, rule 8): Lua Spawn_Unit's company path runs the same placer 0x29e960 and
    // helper, so a script-spawned space container adopts at once too (with the placer's Create_Team condition [M]).
    const bool helper = (cfg_.skirmish || deployment_.deploy_script) ? units_.size() > first && units_[first].type < types.size() &&
                                                                types.get(units_[first].type, objects::tags::Create_Team)
                                                          : true;
    for (size_t k = 0; k < groups.size(); ++k) {  // OI abilities: + the container's SAP-init draws
        abilities_->add_container(teams_.containers[c0 + k].id, desc_of(team_beh), P.owner, groups[k], frame_, &rng);
        if (space_ && helper) (void)mv_adopt(mode, teams_.containers[c0 + k].h, rng);
    }
    // cu8l t01 (CU8K_T02_T06_RE §1.5, §4 rules 1 / 3) [port interim rule, untraced: the space skirmish trace is still
    // missing]: a ship whose locomotor is SimpleSpace registers itself at creation like a land container (0x625090): no
    // draw now, one space composition (0x5d58f0) at the next step 10, in unit order. [port] Not for a SimpleSpace team
    // member [L: whether its own registration survives joining the team is not read]. The campaign start forces
    // too - the fleet placement then teleports (the pending composition empties: no draw) and re-adopts every placed
    // object, so only an unplaced ship composes; and the campaign spawn's adopt below finds it in that coordinator (no
    // draw: retail traced no 0x2a1bcd adopt for the Kashyyyk ships).
    if (space_ && movement_)
        for (size_t i = first; i < units_.size(); ++i)
            if (units_[i].container == kNoContainer && units_[i].movable && mv_self_registers(units_[i].type)) {
                const objects::ObjectId one[] = {units_[i].id};
                (void)movement_->hold_from_birth(one);
            }
    // the campaign spawn 0x2a00b0 (start forces of a galactic battle) then adopts each member not in a team, one
    // draw each (land vehicles, heroes, ...). Skirmish start forces and reinforcements do not.
    if (!cfg_.skirmish && !P.reserve && !deployment_.deploy_script && !range)
        for (size_t i = first; i < units_.size(); ++i)
            if (units_[i].container == kNoContainer) (void)mv_adopt(mode, units_[i].h, rng);
    fleet_join_spawned(mode, pi, first, mk_end >= members_types.size());  // #173 [port] fleet groups (off: nothing)
}

// ---- tick ----------------------------------------------------------------------------------------------------------

float TacticalBattle::side_power(uint8_t side) const {
    float p = 0.0f;
    for (const Unit& u : units_)
        if (u.side == side && u.alive && !u.retreated && !parts_[u.participant].third) p += u.power;
    for (const Participant& q : parts_)
        if (q.side == side && !q.deployed && !q.third) p += q.power;
    return p;
}

void TacticalBattle::reinforce(TacticalMode& mode, SimRng& rng, bool force_empty_sides) {
    if (arrival_held()) return;  // reinforcements wait in hyperspace
    for (uint8_t side = 0; side < side_count(); ++side) {  // a skirmish map's slots 2.. too
        bool empty = true;
        for (const Unit& u : units_)
            if (u.side == side && u.alive && !u.retreated && !parts_[u.participant].third) {
                empty = false;
                break;
            }
        const bool due = cfg_.reinforce_interval > 0 && frame_ % cfg_.reinforce_interval == 0;
        if (!due && !(force_empty_sides && empty)) continue;
        // #84: the stand-in follows the Reinforce command's rule (reinforce_block): once a side has started a land retreat
        // (countdown or completed), its reserves do not deploy. The retreat list is taken at the request, so a unit
        // deployed during the countdown would only die at the completion.
        if (!space_ && retreat_.side == static_cast<int32_t>(side)) continue;
        bool first = true;
        for (uint32_t i = 0; i < parts_.size(); ++i) {
            Participant& p = parts_[i];
            if (p.side != side || !p.in_reserve()) continue;
            // P host: a human player's reserves deploy by Reinforce commands only. #1170 (docs/DECISIONS.md "The empty-side
            // auto-deploy is the stand-in's"): an empty human side gets nothing either; retail reserves never count for
            // victory 0xb (BATTLE_TRANSITIONS §3.1a item 1 [H]), so that side loses unless it calls them in.
            if (commanded_by_player(p.owner)) continue;
            // #1168: the one gate (reinforce_gate: switch, retreat, hold, room 0x2b03e0) of every issuer
            const commands::RejectReason gate = reinforce_gate(p.owner, i, &mode);
            if (gate == commands::RejectReason::QueueFull ? !(empty && first) : gate != commands::RejectReason::None)
                continue;  // [port] an empty side always gets its next pool unit, room or not
            // #128: with the Reinforce stream on, each participant's deploy draws from its own stream.
            SimRng own;
            deploy(mode, i, svc_rng(static_cast<uint32_t>(tactical::services::StreamId::Reinforce), i, rng, own));
            ++stats_.reinforcements;
            first = false;
        }
    }
}

}  // namespace alamo::sim
