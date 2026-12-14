#include "combat_system_internal.hpp"
#include "alamo/core/profile.hpp"

namespace alamo::tactical::combat {

// ================================================================================================
// tick
// ================================================================================================

QueryContext* CombatSystem::acquire_ctx() {
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (ctx_free_.empty()) {
        ctx_all_.push_back(std::make_unique<QueryContext>());
        ctx_all_.back()->reserve(std::max<size_t>(cand_reserve_, 64));
        ctx_free_.reserve(ctx_all_.size());
        return ctx_all_.back().get();
    }
    QueryContext* c = ctx_free_.back();
    ctx_free_.pop_back();
    return c;
}

void CombatSystem::release_ctx(QueryContext* c) {
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    ctx_free_.push_back(c);
}

void CombatSystem::tick(uint32_t frame, const TreeSet& trees, SimRng& rng, const ParallelFor& pf) {
    frame_ = frame;
    trees_ = &trees;
    last_trees_ = &trees;
    tick_rng_ = &rng;
    deaths_.clear();
    hp_events_.clear();
    smoke_events_.clear();
    damage_events_.clear();
    hit_events_.clear();  // S10-int
    cough_events_.clear();  // #688
    shot_events_.clear();  // OI fog
    lob_events_.clear();   // S8 t30
    attack_events_.clear();  // s78f t08 (signal 0x1E)
    survivor_events_.clear();  // OI abilities
    const auto n = static_cast<uint32_t>(units_.size());
    profile::Steps steps;  // the phases' times (cmb.*), timing only

    service_base_shields(frame);  // BASE_SHIELD state, AFFECTED_BY_SHIELD straddles (serial)
    service_surface_fx(frame);  // SURFACE_FX terrain modifiers / terrain damage (serial, unit order)
    // A. modifiers
    for (ModifierSet& ps : player_mods_) ps.purge_expired(frame);  // player-level purge [M: cadence]
    {
        const RangeFn fn = [this](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i) {
                Unit& u = units_[i];
                if (u.flags & kUnitDead) continue;
                u.mods.purge_expired(frame_);  // once per object update
                ensure_cache(u);
                u.own_mult = u.ability_state.mult;
                u.mult = u.own_mult;  // the team_leader too (the squad value is team_mod_multiplier)
            }
        };
        pf(n, cfg_.grain, fn);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.a_mods");
    // Team heads (serial). No squad rule here any more; a member (the team_leader stand-in included) keeps its own
    // Mod_Multiplier, and the container's squad value is team_mod_multiplier (TACTICAL_COMBAT §4.4).
    leaders_.clear();
    for (uint32_t i = 0; i < n; ++i)
        if (units_[i].team != 0 && units_[i].team_leader && !(units_[i].flags & kUnitDead)) leaders_.emplace_back(units_[i].team, i);
    // OI tactical team targeting: (team, team_leader id) for team_head() (read-only in the parallel gather phase).
    team_heads_.clear();
    for (const auto& [team, index] : leaders_) team_heads_.emplace_back(team, units_[index].id);
    std::sort(team_heads_.begin(), team_heads_.end());
    rebuild_team_members();  // team owners / container targets of the stickiness test
    // the heads of ground teams (TeamTargeting services in phase D), ascending id. A member keeps no target of
    // its own (TD +8 null, TACTICAL_COMBAT §3.1.1 "Team targeting copies"): one it picked before it became a member (its
    // head appeared later) is dropped here, since its scan no longer runs to replace it (s78f review).
    land_heads_.clear();
    if (cfg_.mode == GameMode::Land)
        for (uint32_t i = 0; i < n; ++i)
            if (!(units_[i].flags & kUnitDead))
                if (const Unit* h = land_team_lead(units_[i])) {  // a head with no member left too
                    land_heads_.push_back(h->id);
                    Unit& m = units_[i];
                    if (h != &m && m.auto_target != kNoObject) {
                        m.auto_target = kNoObject;
                        m.auto_hp = -1;
                        m.target_score = 0.0f;
                    }
                }
    std::sort(land_heads_.begin(), land_heads_.end());
    land_heads_.erase(std::unique(land_heads_.begin(), land_heads_.end()), land_heads_.end());
    // s78h t06 (TACTICAL_COMBAT §3.1.1 "When the container is serviced"): each land team's container slot = its highest
    // live unit index (members and head) in phase A; phase D's descending walk reaches it before any of the team's units.
    land_teams_.clear();
    if (cfg_.mode == GameMode::Land) {
        // (team, top index) per live unit, then the highest per team (was a linear search of land_teams_ per unit);
        // the same slots, ordered below.
        std::vector<std::pair<uint32_t, uint32_t>> tops;
        for (uint32_t i = 0; i < n; ++i) {
            const Unit& m = units_[i];
            if (m.flags & kUnitDead) continue;
            const Unit* h = land_team_lead(m);  // s78i t03
            if (!h) continue;
            const auto hi = static_cast<uint32_t>(h - units_.data());
            tops.emplace_back(m.team, hi > i ? hi : i);
        }
        std::sort(tops.begin(), tops.end());
        for (size_t i = 0; i < tops.size(); ++i)
            if (i + 1 == tops.size() || tops[i + 1].first != tops[i].first)  // the team's last = highest top
                land_teams_.push_back(LandTeamSlot{tops[i].second, tops[i].first, 0});
    }
    std::sort(land_teams_.begin(), land_teams_.end(), [](const LandTeamSlot& a, const LandTeamSlot& b) {
        return a.slot != b.slot ? a.slot > b.slot : a.team < b.team;
    });
    if (hooks_) hooks_->begin_tick(frame);
    ALAMO_PROFILE_STEP(steps, "cmb.a_teams");

    // B1. delayed damage (queue order)
    if (!delayed_.empty()) {
        size_t w = 0;
        const size_t count = delayed_.size();
        for (size_t i = 0; i < count; ++i) {
            Delayed d = delayed_[i];
            d.frames -= 1;
            if (d.frames > 0) {
                delayed_[w++] = d;
                continue;
            }
            DamageRequest r;
            r.victim = d.victim;
            r.amount = d.amount;
            r.damage_type = d.damage_type;
            r.kind = d.kind;
            r.source = d.source;
            r.source_is_projectile = d.source_is_projectile != 0;
            r.projectile_target = d.projectile_target;  // s78n t12
            r.projectile_desc = d.projectile_desc;
            r.hardpoint = d.hardpoint;
            take_damage(r, frame);
        }
        delayed_.resize(w);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.b1_delayed");
    // B2. shields and hull/hardpoint coupling (per unit)
    {
        const RangeFn fn = [this](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i) upkeep_unit(units_[i], frame_);
        };
        pf(n, cfg_.grain, fn);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.b2_upkeep");
    // C. target candidates (parallel, no draws)
    if (!cfg_.parallel_units && opp_cands_.size() < n) opp_cands_.resize(n);
    {
        const RangeFn fn = [this](uint32_t b, uint32_t e) {
            QueryContext* c = acquire_ctx();
            for (uint32_t i = b; i < e; ++i) gather(i, *c);
            release_ctx(c);
        };
        pf(n, cfg_.grain, fn);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.c_gather");
    // D. decide + fire, newest unit first (serial: every synced draw of the tick happens here or in F).
    //    S9 per-unit order (OBJECT_RUNTIME 4.4 behaviours, legacy docs/re/ABILITIES_HARDPOINTS.md 6.2): ability
    //    countdown (hook) -> burning -> targeting -> pending ability + special abilities (hook) ->
    //    hardpoints / weapons -> converted-unit decay.
    unit_weapons_flags_.assign(n, 0);
    if (hooks_) hooks_->before_units(frame, rng);
    drop_clash_targets();  // s78n t06
    size_t next_team = 0;  // land_teams_ cursor (slot descending)
    for (uint32_t k = n; k-- > 0;) {
        // a land team's TeamTargeting runs once, at its container slot just before its highest-index unit, even
        // when that unit died earlier in the walk, while the team has a live head (after an in-tick hand-over: the heir).
        for (; next_team < land_teams_.size() && land_teams_[next_team].slot >= k; ++next_team) {
            LandTeamSlot& ts = land_teams_[next_team];
            if (ts.serviced) continue;
            ts.serviced = 1;
            Unit* h = team_head_of(ts.team);
            if (!h) continue;
            const auto hi = static_cast<uint32_t>(h - units_.data());
            if (hi >= n) continue;  // spawned this tick: phase C has no candidates for it [port]
            h->acquired = 0;
            if (!targeting_idle(*h, frame)) {
                decide(*h, cands_[hi], frame, rng);
                team_targeting_service(*h, frame, rng);
            }
        }
        Unit& u = units_[k];
        if (u.flags & kUnitDead) continue;
        if (hooks_) {
            hooks_->unit_begin(u.id, frame, rng);
            if (u.flags & kUnitDead) continue;
        }
        burning_service(u, frame);
        if (u.flags & kUnitDead) continue;
        infection_service(u, frame, rng);  // refix t02 [M: slot next to the other damage-over-time behaviour]
        if (u.flags & kUnitDead) continue;
        // OI abilities: a stunned unit's targeting / turret behaviours are suspended (0x647290); its STUNNABLE service
        // at the end frame releases it [inferred]. Requires_Base_Power units do not act without base power (0x632270).
        if (u.stun_end != 0 && frame >= u.stun_end) {
            u.stun_end = 0;
            if (hooks_) hooks_->unit_effect(u.id, UnitEffect::StunEnded, u.owner, u.pos, frame);
        }
        const bool idle = u.stun_end > frame || (desc_of(u).requires_base_power && !has_base_power(u.owner)) ||
                          (u.flags & kUnitScriptNoFire) != 0;  // Prevent_All_Fire
        // on the jetpack (MOVEMENT §3.1.1) TARGETING and WEAPON are suspended; S8 t12 (MOVEMENT §3.2): the
        // hardpoints are not (update_weapons' `suspended`). tru1 t02 (TRU1_A A2): straddling a hostile shield wall
        // suspends the unit's TARGETING, WEAPON and TURRET the same way; its hardpoints (own objects) keep firing [port].
        const bool suspended = (u.flags & (kUnitWeaponsSuspended | kUnitInBaseShield)) != 0;
        // S7 t15 A2: an idle unit's weapons are not serviced; the WeaponBehavior recharge still elapses (fire_unit_weapon
        // subtracts the frames since its last service when it runs again).
        // a land team head's TARGETING (TeamTargeting) ran at its team's container slot above (its acquired flag
        // was reset there); a member has none of its own (its container's service writes its state).
        const bool land_head = std::binary_search(land_heads_.begin(), land_heads_.end(), u.id);
        if (!land_head) u.acquired = 0;
        if (!idle && !suspended && !(u.flags & (kUnitTargetingSuspended | kUnitHeroClash))) {  // S8 t25
            // TARGETING = the scan, then the state service (TACTICAL_COMBAT §3.1.1 "Targeting states").
            if (!land_head && !land_team_head(u)) {
                decide(u, cands_[k], frame, rng);
                targeting_service(u, frame, rng);
            }
        }
        if (hooks_) {
            hooks_->unit_after_targeting(u.id, frame, rng);
            if (u.flags & kUnitDead) continue;
        }
        service_repairs(u, frame);  // OI abilities: hardpoint update 0x387010 -> repair 0x387170, before the weapons
        if (!idle) {
            unit_weapons_flags_[k] = suspended ? uint8_t{2} : uint8_t{1};
            if (cfg_.parallel_units) update_weapons_own(u, frame, rng, suspended);
            else update_weapons(u, frame, rng, suspended);
        }
        converted_decay(u, frame, rng);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.d_serial");
    if (cfg_.parallel_units) {
        const uint32_t tick_seed = rng.next15() | (rng.next15() << 15);
        if (pending_hp_fires_.size() < n) pending_hp_fires_.resize(n);
        {
            const RangeFn fn = [this, frame, tick_seed](uint32_t b, uint32_t e) {
                QueryContext* ctx = acquire_ctx();
                for (uint32_t i = b; i < e; ++i) {
                    if (unit_weapons_flags_[i] == 0 || (units_[i].flags & kUnitDead)) {
                        pending_hp_fires_[i].clear();
                        continue;
                    }
                    update_weapons_hp_parallel(units_[i], i, frame, unit_weapons_flags_[i] == 2, tick_seed, *ctx);
                }
                release_ctx(ctx);
            };
            pf(n, 16, fn);
        }
        ALAMO_PROFILE_STEP(steps, "cmb.d_hp_par");
        for (uint32_t k = n; k-- > 0;) {
            if (pending_hp_fires_[k].empty()) continue;
            Unit& u = units_[k];
            if (u.flags & kUnitDead) continue;
            for (const PendingHpFire& pf_item : pending_hp_fires_[k]) {
                Hardpoint& h = hps_[u.hp_begin + pf_item.hp_index];
                uint64_t x = (static_cast<uint64_t>(tick_seed ^ 0x5A5A5A5Au) << 32) ^
                             (static_cast<uint64_t>(frame) * 0x9E3779B97F4A7C15ull) ^
                             (static_cast<uint64_t>(static_cast<uint32_t>(u.id)) * 0xBF58476D1CE4E5B9ull) ^
                             (static_cast<uint64_t>(pf_item.hp_index) * 0x94D049BB133111EBull);
                x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
                x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
                SimRng shot_rng(static_cast<uint32_t>(x ^ (x >> 31)));
                if (!pf_item.opp) {
                    if (!fire_hardpoint(u, h, frame, shot_rng)) {
                        const HardpointDesc& hd = data_->hardpoints[h.desc];
                        const bool hp_idle = !live(unit(h.target));
                        if (cfg_.opportunity_fire && opportunity_allowed(u, hd, hp_idle))
                            opportunity_fire(u, h, k, pf_item.hp_index, frame, shot_rng);
                    }
                } else {
                    const ObjectId save_t = h.target;
                    const int32_t save_hp = h.target_hp;
                    h.target = h.opp_target;
                    h.target_hp = h.opp_hp;
                    fire_hardpoint(u, h, frame, shot_rng);
                    h.target = save_t;
                    h.target_hp = save_hp;
                }
            }
        }
    } else {
        // r1b t10: turret slew is read-only on other units and has no RNG draws, so it runs in parallel across all units.
        const RangeFn fn = [this](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i) {
                if (unit_weapons_flags_[i] == 0) continue;
                Unit& u = units_[i];
                if (u.flags & kUnitDead || u.hp_count == 0) continue;
                ObjectId main_cache_id = kNoObject;
                Vec3 main_cache_ap{};
                for (uint32_t hi = 0; hi < u.hp_count; ++hi) {
                    Hardpoint& h = hps_[u.hp_begin + hi];
                    const HardpointDesc& hd = data_->hardpoints[h.desc];
                    if (hd.turret && hd.turret_model && !hp_out(h)) turret_slew(u, h, main_cache_id, main_cache_ap);
                }
            }
        };
        pf(n, 32, fn);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.d_units");
    // E. projectile sweeps (parallel)
    const auto np = static_cast<uint32_t>(projectiles_.size());
    sweep_.resize(np);
    rocket_next_.resize(np);  // refixf t01
    {
        const RangeFn fn = [this](uint32_t b, uint32_t e) {
            QueryContext* c = acquire_ctx();
            for (uint32_t i = b; i < e; ++i) sweep(i, *c);
            release_ctx(c);
        };
        pf(np, cfg_.grain, fn);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.e_sweep");
    // F. commit in serial order. Hit processing can spawn projectiles (death projectiles), so no
    //    reference into projectiles_ is held across it: work on a copy, write back by index.
    emitters_.clear();  // missile-shield emitters, ascending id (S9 port choice, 6.3)
    for (uint32_t i = 0; i < n; ++i)  // OI abilities: registered (Add_Emitter) and qualifying (radius) emitters
        if (!(units_[i].flags & kUnitDead) && units_[i].emitter_radius > 0.0f && units_[i].emitter_entries > 0) emitters_.push_back(i);
    for (uint32_t i = 0; i < np; ++i) {
        if (!projectiles_[i].alive || projectiles_[i].spawn_frame >= frame) continue;
        if (projectiles_[i].rocket == 2) {  // thrown saber (category 8 step 0x4cf460)
            saber_step(i, frame, rng);
            continue;
        }
        if (projectiles_[i].rocket) {  // spline rocket (0x4cfc40)
            rocket_step(i, frame, rng);
            continue;
        }
        if (projectiles_[i].lob) {  // grenade (0x4ceea0)
            lob_step(i, frame, rng);
            continue;
        }
        SweepHit hit = sweep_[i];
        if (hit.id != kNoObject && !live(unit(hit.id))) {  // victim died earlier in this phase
            ++stats_.resweeps;
            sweep(i, serial_ctx_);
            hit = sweep_[i];
        }
        // the object hit wins when its segment fraction <= the ground fraction; a ground hit detonates there
        // (On_Detonate 0x4cb070: no direct damage, area damage and effects at the ground point), as lob_step.
        if (hit.id != kNoObject && (!hit.ground || hit.t <= hit.gh.t)) {
            Unit* v = unit(hit.id);
            projectiles_[i].alive = 0;
            Projectile pc = projectiles_[i];
            const Vec3 seg = straight_delta(pc, frame);  // a falling bomb's impact lies on its bent segment
            process_hit(pc, *v, hit.t, frame, rng, bomb_drop(pc, frame) != 0.0f ? &seg : nullptr, hit.mesh_hp);
            continue;
        }
        if (hit.ground) {
            projectiles_[i].pos = hit.gh.point;
            expire_projectile(i, frame, true);  // On_Detonate 0x4cb070, ground particle
            continue;
        }
        Projectile& p = projectiles_[i];
        const ProjectileDesc& pd = data_->projectiles[p.desc];
        // OI abilities (TACTICAL_GAPS §1.5 [H], disassembly 0x1404ce768): the MISSILE branch tests Is_Jammed on the
        // projectile's TARGET - no target or a jammed target -> straight flight.
        // S9 t05 (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.2 / §2.3): the flight modes steer by Turn_Toward (0x3abe40) limited to
        // Max_Rate_Of_Turn x the mode multiplier per step - homing toward the target, and in the straight / homing modes
        // away from a missile-shield emitter holding the projectile (that goal replaces the target for the step).
        // Rockets fly rocket_step (spline, re-plan on crossing); bombs, grenades and sabers are never shield-tested.
        using PC = ProjectileCategory;
        const PC cat = pd.category;
        const bool jammed = is_jammed(p.target, frame);
        const Unit* homing_target = nullptr;
        if ((pd.homing || cat == PC::Missile) && !jammed) {
            const Unit* t = unit(p.target);
            if (live(t)) homing_target = t;
            // mcx4 t03 (TACTICAL_COMBAT §3.3 "Lost targets"): a homing shot whose target is gone scans for a new one within
            // Projectile_Max_Scan_Range, but retail's scan starts its best distance at 0 and so never picks a candidate:
            // the shot flies on straight whatever the range. The port keeps that by not scanning at all.
            // ledger: consumes GameObjectType.Projectile_Max_Scan_Range
        }
        bool steer = false;
        Vec3 goal;
        // ROCKET / MPTL_ROCKET never get here (rocket_step above).
        if (cat != PC::Bomb && cat != PC::Grenade && cat != PC::StaticBomb && cat != PC::LightSaber &&
                   cat != PC::ClusterBomb && !emitters_.empty()) {
            steer = shield_away(p, goal);
        }
        if (!steer && homing_target) {
            goal = homing_target->pos - p.pos;
            steer = true;
        }
        if (steer) p.dir = turn_toward(p.dir, goal, projectile_turn_rate(pd));
        p.pos = p.pos + straight_delta(p, frame);
        p.travelled = p.travelled + p.speed;
        bool expire;
        if (p.fuse >= 0.0f) {  // OI abilities: armed bomb timer (the BOMB arm's frame rounding, §6.4)
            expire = frame >= bomb_frame(p.fuse, p.spawn_frame);
        } else {
            expire = p.max_travel > 0.0f
                         ? p.travelled >= p.max_travel
                         : static_cast<float>(frame - p.spawn_frame) / static_cast<float>(cfg_.fps) > pd.max_lifetime;
        }
        if (expire) expire_projectile(i, frame);
    }
    ALAMO_PROFILE_STEP(steps, "cmb.f_projectiles");
    // G. velocity history (OI tactical: two steps for the circular-lead fit), flush
    for (Unit& u : units_) {
        u.prev_pos = u.last_pos;
        u.last_pos = u.pos;
    }
    flush();
    // s78n review: the team member lists as a load rebuilds them (combat_save), so readers between ticks (the movement
    // tick's fighter-formation in_range hook -> inside_min_range -> nearest_team_member) agree live and after a load.
    rebuild_team_members();
    ALAMO_PROFILE_STEP(steps, "cmb.g_flush");
    trees_ = nullptr;
    tick_rng_ = nullptr;
}

void CombatSystem::flush() {
    bool any_dead = false;
    for (const Unit& u : units_)
        if (u.flags & kUnitDead) {
            any_dead = true;
            break;
        }
    if (any_dead) {
        // a dead team_leader hands the role over (kill() already did it for deaths through Die; this covers
        // remove_unit and saves taken between the two).
        for (const Unit& d : units_)
            if (d.flags & kUnitDead) hand_over_team(d);
        flush_hps_.clear();
        size_t w = 0;
        for (size_t i = 0; i < units_.size(); ++i) {
            if (units_[i].flags & kUnitDead) continue;
            Unit& u = units_[i];
            const auto begin = static_cast<uint32_t>(flush_hps_.size());
            for (uint32_t k = 0; k < u.hp_count; ++k) flush_hps_.push_back(hps_[u.hp_begin + k]);
            u.hp_begin = begin;
            if (w != i) {
                units_[w] = std::move(units_[i]);
                std::swap(cands_[w], cands_[i]);
            }
            ++w;
        }
        units_.resize(w);
        reindex_units();
        cands_.resize(w);
        hps_.swap(flush_hps_);
        // OI abilities: repairer lists of removed units go with them.
        repairs_.erase(std::remove_if(repairs_.begin(), repairs_.end(), [this](const Repairer& r) { return find(r.unit) < 0; }),
                       repairs_.end());
        clear_removed_base_shields();  // signal 0x28 of a removed generator
        if (hooks_) hooks_->units_removed();
    }
    size_t w = 0;
    for (size_t i = 0; i < projectiles_.size(); ++i)
        if (projectiles_[i].alive) projectiles_[w++] = projectiles_[i];
    projectiles_.resize(w);
    // rocket states follow their projectiles (both in serial order).
    if (!rockets_.empty()) {
        size_t rw = 0, j = 0;
        for (size_t k = 0; k < rockets_.size(); ++k) {
            while (j < projectiles_.size() && projectiles_[j].serial < rockets_[k].serial) ++j;
            if (j < projectiles_.size() && projectiles_[j].serial == rockets_[k].serial) {
                if (rw != k) rockets_[rw] = std::move(rockets_[k]);
                ++rw;
            }
        }
        rockets_.resize(rw);
    }
}

}  // namespace alamo::tactical::combat
