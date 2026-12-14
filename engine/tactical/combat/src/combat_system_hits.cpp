#include "combat_system_internal.hpp"
#include "alamo/core/x86_int.hpp"

namespace alamo::tactical::combat {

// ================================================================================================
// projectiles (sections 3.3-3.5)
// ================================================================================================

CombatSystem::SweepHit CombatSystem::sweep_segment(const Projectile& p, Vec3 delta, QueryContext& ctx) const {
    SweepHit best{kNoObject, 0.0f};
    const Ray ray{p.pos, delta, 1.0f};
    const auto np = static_cast<int32_t>(std::min<uint32_t>(player_count(), trees_->player_count()));
    // Find_First_Object_Hit_By_Segment_All_Enemies (0x2abcf0, §3.4): hostile players' trees, Query_Ray, then per entry
    // the precise model test (0x38f900) or the Collision_Box_Modifier sphere (the host's precise_hit_; the
    // query mask is 7 with Projectile_Does_Shield_Damage, else 5). The original returns the first passing entry in tree
    // order; the port takes the minimum (segment fraction, object id) over every passing entry of every hostile tree.
    PreciseQuery pq;
    pq.a = p.pos;
    pq.b = p.pos + delta;
    const ProjectileDesc& pd = data_->projectiles[p.desc];
    pq.mask = pd.does_shield_damage ? 7u : 5u;
    auto scan = [&](int32_t q, SweepHit& out) {
        for (const RayHit& hit : trees_->player(static_cast<uint32_t>(q)).query_ray(ray, kSkipDead, ctx)) {
            const Unit* v = unit(static_cast<ObjectId>(hit.handle));
            if (!live(v)) continue;
            SweepHit c{v->id, hit.t};
            if (precise_hit_) {
                pq.victim = v->id;
                pq.shield_up = v->shield > 0.0f;
                pq.collide = (v->flags & kUnitContained) == 0;
                PreciseResult r;
                const PreciseOutcome o = precise_hit_(pq, r);
                if (o == PreciseOutcome::Miss) continue;
                if (o == PreciseOutcome::Hit) {
                    c.t = r.t;
                    c.mesh_hp = r.mesh ? hardpoint_by_mesh(*v, *r.mesh) : -1;
                }
            }
            if (out.id == kNoObject || c.t < out.t || (c.t == out.t && c.id < out.id)) out = c;
            // Without the precise test the entries are sorted by (t, id): the first live one is this tree's minimum.
            if (!precise_hit_) break;
        }
    };
    for (int32_t q = 0; q < np; ++q)
        if (is_enemy(p.owner, q)) scan(q, best);
    dome_sweep(p, pd, delta, best);  // hostile base-shield domes (TRU1_A A5)
    // §3.4 step 3: nothing hit and Friendly_Damage_Amount > 0 or Causes_Infection -> the own-player variant
    // 0x2acb90. S8 t10 ("Own-player variant 0x2acb90" [H]): the query over the projectile owner's tree skips only the
    // projectile itself (never in a port tree), NOT the shooter, and yields its first passing candidate (the port's order:
    // the minimum (t, id), as the hostile scan); Sweep then keeps it only when it is the projectile's own target and has no
    // TRANSPORT_LANDING - otherwise there is no own hit (the query does not go on to the next candidate).
    if (best.id == kNoObject && (pd.friendly_damage_amount > 0.0f || pd.causes_infection) && p.owner >= 0 && p.owner < np) {
        SweepHit own{kNoObject, 0.0f};
        scan(p.owner, own);
        if (own.id != kNoObject && own.id == p.target) {
            const Unit* v = unit(own.id);
            if (v && !desc_of(*v).transport_landing) best = own;
        }
    }
    return best;
}

Vec3 CombatSystem::straight_delta(const Projectile& p, uint32_t frame) const {
    // mcx4 t18 (MCX4_RE_ANSWERS_TACTICAL §12, service 0x4ce6a0 [H]): a BOMB (2) / CLUSTER_BOMB (9) shot moves by speed along
    // its direction, then its z drops by the fall speed f, and f grows by Projectile_Bomb_Fall_Accel_Rate after each move
    // (f starts at 0, no cap, land and space alike). [port] f is not stored: a straight shot moves once on every frame after
    // its spawn frame, so on frame F it has made F - spawn_frame - 1 moves and f = rate x that count (no new save state).
    Vec3 d = p.dir * p.speed;
    const float drop = bomb_drop(p, frame);
    if (drop != 0.0f) d.z -= drop;
    return d;
}

float CombatSystem::bomb_drop(const Projectile& p, uint32_t frame) const {
    const ProjectileDesc& pd = data_->projectiles[p.desc];
    using PC = ProjectileCategory;
    if ((pd.category != PC::Bomb && pd.category != PC::ClusterBomb) || pd.bomb_fall_accel == 0.0f || frame <= p.spawn_frame + 1)
        return 0.0f;
    return pd.bomb_fall_accel * static_cast<float>(frame - p.spawn_frame - 1);
}

int32_t CombatSystem::hardpoint_by_mesh(const Unit& v, const std::string& mesh) const {
    // 0x394d40 (§2.9 Q1 step 4): the first hardpoint in HardPoints order whose Collision_Mesh equals the name (_stricmp;
    // both sides are upper case); -1 when none.
    if (mesh.empty()) return -1;
    for (uint32_t i = 0; i < v.hp_count; ++i)
        if (data_->hardpoints[hps_[v.hp_begin + i].desc].collision_mesh == mesh) return static_cast<int32_t>(i);
    return -1;
}

void CombatSystem::sweep(uint32_t pi, QueryContext& ctx) {
    const Projectile& p = projectiles_[pi];
    SweepHit best{kNoObject, 0.0f};
    // OI abilities: placed bombs only detonate on the fuse; a stuck sticky grenade no longer sweeps.
    const bool placed = p.fuse >= 0.0f && !p.lob;
    if (p.alive && p.spawn_frame < frame_ && !placed && !p.stuck) {
        if (p.lob) {
            best = sweep_segment(p, lob_next(p, frame_) - p.pos, ctx);  // P -> N(t) (LOB_SOLVER §6.2 step 3)
        } else if (p.rocket == 2) {
            rocket_next_[pi].ok = 0;  // a thrown saber never sweeps (category 8: no direct hit)
        } else if (p.rocket) {
            // a planned spline rocket sweeps P -> N, N = the path sampled at s + speed (§2.4.2 steps 2 / 5;
            // read-only here, the commit phase advances s). An unplanned one (first flight step) is planned and swept in
            // the serial commit phase (its plan draws).
            RocketNext& rn = rocket_next_[pi];
            rn.ok = 0;
            const Rocket* rk = find_rocket(p.serial);
            Vec3 n;
            if (rk && rk->planned && rk->path.sample(rk->s + p.speed, n)) {
                rn.n = n;
                rn.ok = 1;
                best = sweep_segment(p, n - p.pos, ctx);
            }
        } else {
            const Vec3 delta = straight_delta(p, frame_);
            best = sweep_segment(p, delta, ctx);
            // Sweep 0x4c97a0 step 1, the land ground test 0x4d0630 of the same segment (TACTICAL_COMBAT §3.4).
            if (straight_ground_test(p, delta)) best.ground = ground_hit(p.pos, p.pos + delta, best.gh);
        }
    }
    sweep_[pi] = best;
}

void CombatSystem::apply_or_queue(const DamageRequest& r, float delay_secs, uint32_t frame) {
    if (delay_secs > 0.0f) {
        Delayed d;
        d.victim = r.victim;
        d.frames = delay_frames(delay_secs, cfg_.fps);
        d.amount = r.amount;
        d.damage_type = r.damage_type;
        d.kind = r.kind;
        d.source_is_projectile = r.source_is_projectile ? 1 : 0;
        d.source = r.source;
        d.projectile_desc = r.projectile_desc;
        d.hardpoint = r.hardpoint;
        d.projectile_target = r.projectile_target;  // s78n t12
        delayed_.push_back(d);
    } else {
        take_damage(r, frame);
    }
}

void CombatSystem::process_hit(Projectile& p, Unit& v, float t, uint32_t frame, SimRng& rng, const Vec3* segment,
                               int32_t mesh_hp) {
    // Process_Hit (0x4cb280) [H unless tagged].
    const ProjectileDesc& pd = data_->projectiles[p.desc];
    const UnitDesc& vd = desc_of(v);
    ++stats_.hits;
    float dmg = p.damage;
    if (dmg == 0.0f) dmg = pd.blast_area_damage;
    const Vec3 impact = segment ? p.pos + *segment * t : p.pos + p.dir * (p.speed * t);
    // refixf t06 (TACTICAL_COMBAT §2.9 Q1 steps 1-3): the hardpoint the hit names.
    int32_t random_hp = -1;
    if (pd.damages_random_hardpoints && v.hp_count > 0) {
        // synced Get_Int(0, count - 1), then probe forward (wrapping) to a live destroyable one
        const auto start = static_cast<uint32_t>(rng.range_int(0, static_cast<int32_t>(v.hp_count) - 1));
        for (uint32_t k = 0; k < v.hp_count; ++k) {
            const uint32_t j = (start + k) % v.hp_count;
            const Hardpoint& h = hps_[v.hp_begin + j];
            if (!hp_dead(h) && data_->hardpoints[h.desc].destroyable) {
                random_hp = static_cast<int32_t>(j);
                break;
            }
        }
    }
    int32_t hp = -1;
    if (mesh_hp == kHardpointBaseShieldDome) {
        hp = kHardpointBaseShieldDome;  // tru1 t02 (TRU1_A A4): the dome mesh name goes to Take_Damage as passed
    } else if (v.id == p.target && p.target_hp >= 0) {
        hp = p.target_hp;  // Take_Damage name override: the targeted hardpoint wins (the random draw is still made)
    } else if (cfg_.mode == GameMode::Land) {
        hp = closest_hardpoint(v, impact, true);  // land: closest live targetable to the projectile [M: impact point]
    } else if (pd.damages_random_hardpoints) {
        hp = random_hp;  // space: the random pick's Collision_Mesh
    } else {
        // space: the struck mesh's hardpoint (from the precise test; without one the mesh_hardpoint stand-in)
        hp = mesh_hp == kMeshUnknown ? mesh_hardpoint(v, impact) : mesh_hp;
    }
    DamageRequest r;
    r.victim = v.id;
    r.amount = dmg;
    r.damage_type = p.damage_type;
    r.kind = p.kind;
    r.source = p.shooter;
    r.source_is_projectile = true;
    r.projectile_target = p.target;  // s78n t12
    r.projectile_desc = static_cast<int32_t>(p.desc);
    r.hardpoint = hp;
    r.has_impact = true;
    r.impact = impact;
    r.has_flight = true;  // the damage listeners' view of the shot (Redirect_Blaster)
    r.shot_dir = p.dir;
    r.shot_damage = p.damage;
    // S9 t04 (§1.5): a Causes_Infection hit attaches the INFECTION behaviour (or resumes it: counter - 1). [port] Before
    // Take_Damage (the order inside 0x4cb280 was not traced); the shooter's INFECTION-ability test is left to the data
    // (vanilla: only Infection_Projectile, thrown by that ability). The behaviour runs with the shooter type's
    // Infection_Ability parameters; a shooter that is gone or has none starts a parameterless one (flag only) [port].
    if (pd.causes_infection) {
        const Unit* sh = unit(p.shooter);
        const int32_t idesc = sh && desc_of(*sh).infection.has ? static_cast<int32_t>(sh->desc) : -1;
        infect(v, idesc, p.owner, p.shooter, frame);
    }
    bool absorbed_all = false;
    HitEvent he;  // S10-int (R4): the detonation for the host's PARTICLE objects
    he.victim = v.id;
    he.shooter = p.shooter;
    he.owner = p.owner;
    he.projectile_desc = p.desc;
    he.position = impact;
    const Rocket* hrk = p.rocket ? find_rocket(p.serial) : nullptr;  // #367: LastKnownVelocity, the flinch direction
    he.travel = hrk ? hrk->last_vel : p.dir;
    if (pd.damage_delay_secs > 0.0f) {
        const float delay = rng.range_float(0.25f * pd.damage_delay_secs, pd.damage_delay_secs);  // synced
        apply_or_queue(r, delay, frame);
        he.delayed = true;
    } else {
        const DamageResult res = take_damage(r, frame);
        absorbed_all = res.shield_absorbed_all;  // #367: Take_Damage's flag [H] (was: nothing reached hull / hard point [M])
        he.armor_reduced = res.hull_armor_factor <= 0.75f;
    }
    // Visual picks are synced draws too (section 0.1).
    if (!absorbed_all) {
        if (vd.hit_particle_count > 0) he.pick = rng.range_int(0, static_cast<int32_t>(vd.hit_particle_count) - 1);
    } else if (vd.shield_hit_particle_count > 0) {
        he.pick = rng.range_int(0, static_cast<int32_t>(vd.shield_hit_particle_count) - 1);
    }
    he.absorbed = absorbed_all;
    hit_events_.push_back(he);
    if (pd.blast_area_damage > 0.0f && pd.blast_area_range > 0.0f) area_damage(p, impact, v.id, frame);
    detonation_effects(p, impact, v.id, frame);  // S9: on-detonation effects (ion stun)
}

bool CombatSystem::effect_match(const Unit& v, uint64_t mask, const std::vector<int32_t>* types) const {
    // OI abilities: the per-effect victim filter (0x39f300 / 0x395c10): CategoryMask & mask, or a listed unit type;
    // mask 0 without types = every category [M].
    const UnitDesc& vd = desc_of(v);
    if (types)
        for (int32_t t : *types)
            if (t >= 0 && t == vd.object_type) return true;
    if (mask == 0) return !types || types->empty();
    return (vd.category_mask & mask) != 0;
}

bool CombatSystem::convert_victim_ok(const Unit& v, uint64_t mask) const {
    // s78n t05 (TACTICAL_COMBAT §3.5 "Convert and its team rule" step 2, HERO_CLASH §7.3: 0x395c10 with
    // Projectile_Convert_Enemy_Targets_Category_Mask), in order: 1. CategoryMask & mask; 2. not a vehicle taken over by a
    // vehicle thief (+0x3a2 & 0x08); 3. no PROXIMITY_MINE; 4. Friendly_Damage_Amount <= 0; 5. not Is_Named_Hero; 6. not
    // a build pad holding a live under-construction or finished object (the host's pad state).
    const UnitDesc& vd = desc_of(v);
    if (!effect_match(v, mask, nullptr)) return false;
    if (v.flags & kUnitStolenVehicle) return false;
    if (vd.proximity_mine) return false;
    if (vd.friendly_damage_amount > 0.0f) return false;
    if (vd.named_hero) return false;
    if (hooks_ && hooks_->occupied_build_pad(v.id)) return false;
    return true;
}

void CombatSystem::effect_victims(int32_t owner, bool enemies, Vec3 center, float radius, std::vector<Unit*>& out) {
    // Per-player GOM queries around the detonation (0x2a8fb0), players in list order, ascending id within a player
    // (port, §1.10); enemies of `owner`, or owner + allies (not enemies) when !enemies. Live units, XY circle [M].
    out.clear();
    if (!(radius > 0.0f) || !trees_) return;
    const auto np = static_cast<int32_t>(std::min<uint32_t>(player_count(), trees_->player_count()));
    for (int32_t q = 0; q < np; ++q) {
        if (enemies != is_enemy(owner, q)) continue;
        for (EntityHandle id : trees_->player(static_cast<uint32_t>(q)).query_circle_xy(CircleXY{center, radius}, kSkipDead, serial_ctx_)) {
            Unit* v = unit(static_cast<ObjectId>(id));
            if (live(v)) out.push_back(v);
        }
    }
}

void CombatSystem::detonation_effects(const Projectile& p, Vec3 center, ObjectId direct, uint32_t frame,
                                      DetonationPath path) {
    // 0x4cb070 order (TACTICAL_GAPS §1.10 [H dispatch, M effects]): stun -> distract -> heal -> convert ->
    // invulnerability -> ion stun -> combat mod; weaken from the detonate paths (0x4d0800) last [M].
    const ProjectileDesc& pd = data_->projectiles[p.desc];
    std::vector<Unit*>& vs = effect_scratch_;
    // Stun (land only): STUNNABLE victims of every enemy player in radius (0x4d01c0 -> 0x647290).
    if (pd.stun && cfg_.mode == GameMode::Land && pd.stun_radius > 0.0f && pd.stun_frames != 0) {
        effect_victims(p.owner, true, center, pd.stun_radius, vs);
        // trn1 t04 (ABILITIES_HARDPOINTS §4.12, 0x4d01c0): per object, the stun, then the Destroy_When_Stunned_Over_Water
        // test for every object of the query (stunnable or not). Ids first: the water kill's Take_Damage may detonate
        // (death projectile) into effect_scratch_ and add units.
        std::vector<ObjectId> ids;
        ids.reserve(vs.size());
        for (const Unit* v : vs) ids.push_back(v->id);
        for (const ObjectId id : ids) {
            Unit* v = unit(id);
            if (!live(v)) continue;
            if (desc_of(*v).stunnable && effect_match(*v, pd.stun_mask, &pd.stun_types) && stun_unit(id, pd.stun_frames, frame)) {
                // the presentation copy (Projectile_Stun_Spawn_Effect on the victim); never read by the sim
                if (!stun_visuals_.empty() && stun_visuals_.front().frame + kStunVisualKeepFrames < frame)
                    std::erase_if(stun_visuals_, [frame](const StunVisualEvent& e) { return e.frame + kStunVisualKeepFrames < frame; });
                stun_visuals_.push_back({frame, id, p.desc, ++stun_visual_serial_});
            }
            stun_water_kill(id, frame);
        }
    }
    // Distract: enemies in radius matching the mask get an order toward the detonation (0x2a7b80) [M] - the host's.
    if (pd.distract && pd.distract_radius > 0.0f && hooks_) {
        effect_victims(p.owner, true, center, pd.distract_radius, vs);
        for (Unit* v : vs)
            if (effect_match(*v, pd.distract_mask, nullptr)) hooks_->unit_effect(v->id, UnitEffect::Distracted, p.owner, center, frame);
    }
    // Instant heal: owner and allies in radius: health := min(max, health + int Health_Increase).
    if (pd.heal && pd.heal_radius > 0.0f) {
        effect_victims(p.owner, false, center, pd.heal_radius, vs);
        for (Unit* v : vs) {
            if (!effect_match(*v, pd.heal_mask, nullptr)) continue;
            const float mh = unit_max_hull(*v);
            const float hnew = v->health + static_cast<float>(pd.heal_amount);
            v->health = hnew < mh ? hnew : mh;
            if (hooks_) hooks_->unit_effect(v->id, UnitEffect::Healed, p.owner, center, frame);
        }
    }
    // Convert: enemies in radius -> the victim and its team members: converted flag (decay) + owner := projectile owner.
    if (pd.convert && pd.convert_radius > 0.0f && p.owner >= 0) {
        effect_victims(p.owner, true, center, pd.convert_radius, vs);
        // s78h t04 (TACTICAL_COMBAT §3.5 "Convert and its team rule"): a victim already owned by the new owner is skipped
        // (0x4ca2f0), so a team listed several times converts once. The team is the 0x39b1a0 container: damage_team
        // (= team on land, the squadron in space), so a space squadron converts as a whole as a land team does.
        for (Unit* v : vs) {
            if (!convert_victim_ok(*v, pd.convert_mask) || !live(v)) continue;  // 0x395c10 in full
            if (v->owner == p.owner) continue;
            // s78i t04 (§3.5 steps 3-5): Change_Owner covers the container and every member. Order = the notification
            // order: the victim, then the container when it is a combat unit (a member victim's container; a container
            // victim is the victim), then the other members ([port] list order = ascending id).
            const uint32_t team = convert_container(*v);
            const ObjectId vid = v->id;
            convert_unit(vid, p.owner);
            if (team != 0) {
                if (team <= static_cast<uint32_t>(kNoObject) && static_cast<ObjectId>(team) != vid)
                    convert_unit(static_cast<ObjectId>(team), p.owner);  // no-op unless the container is a live combat unit
                for (Unit& m : units_)
                    if (m.damage_team == team && m.id != vid && static_cast<uint32_t>(m.id) != team && live(&m))
                        convert_unit(m.id, p.owner);
            }
        }
    }
    // Invulnerability: the projectile's target first, then owner + allies in radius, up to Max_Targets (0x4cc010).
    if (pd.invulnerability && pd.invulnerability_frames > 0) {
        int32_t n = 0;
        const int32_t cap = pd.invulnerability_max_targets > 0 ? pd.invulnerability_max_targets : 0x7FFFFFFF;
        auto give = [&](Unit* v) {
            if (n >= cap || !live(v) || v->invuln_end > frame) return;
            make_invulnerable(v->id, pd.invulnerability_frames, frame);
            ++n;
        };
        if (Unit* t = unit(p.target); live(t) && effect_match(*t, pd.invulnerability_mask, nullptr)) give(t);
        effect_victims(p.owner, false, center, pd.invulnerability_radius, vs);
        for (Unit* v : vs)
            if (v->id != p.target && effect_match(*v, pd.invulnerability_mask, nullptr)) give(v);
    }
    // Ion stun. tru1 t08 (B1): the expiry paths (0x4c7050, 0x4caea0) do not run it. trl2 t04 (ABILITIES_HARDPOINTS §4.4,
    // read 2026-11-20): Projectile_Ion_Stun_Radius (+0x4d8) only chooses the path - an object hit (Process_Hit 0x4cb280)
    // stuns the hit victim when it is exactly 0 and runs the area stun 0x4cbbb0 otherwise; a ground hit (0x4cb070) runs
    // the area stun when it is > 0. The area stun gathers its victims with Projectile_Stun_Radius (+0x1e90) and does
    // nothing unless that is > 0 and Projectile_Stun_Duration_Frames (+0x1e8c) != 0 (enemy trees, XY circle, id order).
    const bool ion_area = path == DetonationPath::Object ? pd.ion_stun_radius != 0.0f : pd.ion_stun_radius > 0.0f;
    if (pd.ion_stun && path != DetonationPath::Expiry) {
        if (!ion_area) {
            Unit* v = path == DetonationPath::Object ? unit(direct) : nullptr;
            if (live(v)) ion_stun_unit(*v, p.desc, frame);
        } else if (pd.stun_radius > 0.0f && pd.stun_frames != 0) {
            effect_victims(p.owner, true, center, pd.stun_radius, vs);
            // trn1 t04 (ABILITIES_HARDPOINTS §4.12, 0x4cbbb0): the ion stun, then the water test, in the same per-object
            // block (skipped for a locomotor-busy object).
            std::vector<ObjectId> ids;
            ids.reserve(vs.size());
            for (const Unit* v : vs) ids.push_back(v->id);
            for (const ObjectId id : ids) {
                Unit* v = unit(id);
                if (!live(v) || (v->flags & kUnitLocomotorBusy)) continue;
                ion_stun_unit(*v, p.desc, frame);
                stun_water_kill(id, frame);
            }
        }
    }
    // Combat mod (0x4c6950): enemies within Projectile_Blast_Area_Range: append-insert into list (code - 1).
    if (pd.combat_mod > 0 && pd.combat_mod <= kModListCount) {
        const auto list = static_cast<ModList>(pd.combat_mod - 1);
        const uint32_t crc = name_crc(pd.name);
        effect_victims(p.owner, true, center, pd.blast_area_range, vs);
        for (Unit* v : vs)
            if (effect_match(*v, pd.combat_mod_mask, nullptr))
                v->mods.insert(list, 0, pd.combat_mod_value, expiry_frame(frame, pd.combat_mod_seconds, cfg_.fps), crc, -1);
    }
    // Weaken (0x4d0800): two replace-by-source inserts of -Take_Damage_Increase and -Cause_Damage_Reduction for the
    // duration [L: which two lists - taken as defense (list 0, used as 1 - r) and damage dealt (list 1)].
    // tru1 t08 (B1): the ground hit 0x4cb070 does not run it.
    if (pd.weaken && pd.weaken_radius > 0.0f && path != DetonationPath::Ground) {
        const uint32_t crc = name_crc(pd.name);
        const uint32_t expiry = expiry_frame(frame, pd.weaken_seconds, cfg_.fps);
        effect_victims(p.owner, true, center, pd.weaken_radius, vs);
        for (Unit* v : vs) {
            if (!effect_match(*v, pd.weaken_mask, nullptr)) continue;
            v->mods.set_by_source(ModList::Defense, 0, -pd.weaken_take_increase, expiry, crc, -1);
            v->mods.set_by_source(ModList::Damage, 0, -pd.weaken_cause_reduction, expiry, crc, -1);
        }
    }
}

bool CombatSystem::ion_stun_unit(Unit& v, uint32_t pdesc, uint32_t frame) {
    // IonStunEffect::Apply (0x62b920) [H]. #92: both callers (the object hit 0x4cb280 and the area stun 0x4cbbb0) run it
    // only on the object's ION_STUN_EFFECT behaviour (vf +0x10 (0x45)) [H]: a unit without one is not stunned. The area
    // stun's water test runs either way (stun_water_kill).
    if (!desc_of(v).ion_stun_effect) return false;
    const ProjectileDesc& pd = data_->projectiles[pdesc];
    const auto frames = trunc_i32(static_cast<float>(cfg_.fps) * pd.ion_stun_duration);  // mcx8 t11
    if (frames <= 0 || (v.flags & kUnitLocomotorBusy)) return false;
    float secs = pd.ion_stun_duration;
    if (!pd.ion_stun_stack_duration || v.ion_stun_end <= frame) {
        v.ion_stun_end = frame + static_cast<uint32_t>(frames);
    } else {
        v.ion_stun_end = v.ion_stun_end + static_cast<uint32_t>(frames);
        secs = static_cast<float>(v.ion_stun_end - frame + 1u) / static_cast<float>(cfg_.fps);
    }
    if (hooks_) hooks_->ion_stunned(v.id, frame);  // DEFEND is switched off
    const uint32_t crc = name_crc(pd.name);
    const uint32_t expiry = expiry_frame(frame, secs, cfg_.fps);
    v.mods.set_by_source(ModList::MaxSpeed, 1, -pd.ion_stun_speed_reduction, expiry, crc, -1);
    v.mods.set_by_source(ModList::FireRate, 1, -pd.ion_stun_shot_rate_reduction, expiry, crc, -1);
    return true;
}

void CombatSystem::area_damage(const Projectile& p, Vec3 center, ObjectId direct, uint32_t frame) {
    // Apply_Area_Damage (0x4c7f70) [H unless tagged].
    const ProjectileDesc& pd = data_->projectiles[p.desc];
    const Unit* shooter = unit(p.shooter);
    const float scatter = shooter ? mult(*shooter, ModKind::ScatterRadius) : 1.0f;
    const float R = pd.blast_area_range * scatter;
    if (!(R > 0.0f) || !trees_) return;  // #21 (C6011): no trees, no victims (the loop below found none)
    int32_t victims = 0;
    const auto np = static_cast<int32_t>(std::min<uint32_t>(player_count(), trees_->player_count()));
    for (int32_t q = 0; q < np; ++q) {
        // 2. An Immune_Faction blast visits every player (the owner, allies, neutrals) but members of that
        //    faction; otherwise enemies only.
        if (pd.blast_immune_faction != 0) {
            if (player(q).faction == pd.blast_immune_faction) continue;
        } else if (!is_enemy(p.owner, q)) {
            continue;
        }
        const auto ids = trees_->player(static_cast<uint32_t>(q)).query_circle_xy(CircleXY{center, R}, kSkipDead, serial_ctx_);
        for (EntityHandle id : ids) {
            Unit* v = unit(static_cast<ObjectId>(id));
            if (!live(v)) continue;
            if (v->id == direct && v->hp_count == 0) continue;
            float d = distance_xy(center, v->pos);
            // mcx4 t03 (0x4c7f70 [H], TACTICAL_COMBAT §3.5 steps 4-5): only with Projectile_Blast_Area_Dropoff (and R > 0)
            // is d cut to the victim and the tiered factor applied; without it every victim takes the full blast damage.
            float factor = 1.0f;
            if (pd.blast_dropoff) {  // cut to the victim's surface [M: retail's segment collision point / 0 inside]
                d = d - desc_of(*v).radius;
                if (d < 0.0f) d = 0.0f;
                factor = area_falloff(d, R, pd.blast_dropoff_tiers);
            }
            const float amount = factor * pd.blast_area_damage;
            DamageRequest r;
            r.victim = v->id;
            r.damage_type = p.damage_type;
            r.kind = p.kind;
            r.source = p.shooter;
            r.source_is_projectile = true;
            r.projectile_target = p.target;  // a splash victim is cleared only when it was the target
            r.projectile_desc = static_cast<int32_t>(p.desc);
            if (v->hp_count == 0) {
                r.amount = amount;
                apply_or_queue(r, area_delay_seconds(d, R, cfg_.max_secs_for_ae_delayed_damage), frame);
            } else {
                // split equally over live destroyable hardpoints within R (3D), each with its own delay
                uint32_t n = 0;
                for (uint32_t i = 0; i < v->hp_count; ++i) {
                    const Hardpoint& h = hps_[v->hp_begin + i];
                    const HardpointDesc& hd = data_->hardpoints[h.desc];
                    if (!h.destroyed && hd.destroyable && distance3(center, hp_world(*v, hd)) <= R) ++n;
                }
                if (n == 0) {  // [L] nothing in reach: the hull takes it
                    r.amount = amount;
                    apply_or_queue(r, area_delay_seconds(d, R, cfg_.max_secs_for_ae_delayed_damage), frame);
                } else {
                    const float share = amount / static_cast<float>(n);
                    for (uint32_t i = 0; i < v->hp_count; ++i) {
                        const Hardpoint& h = hps_[v->hp_begin + i];
                        const HardpointDesc& hd = data_->hardpoints[h.desc];
                        if (h.destroyed || !hd.destroyable) continue;
                        const float dh = distance3(center, hp_world(*v, hd));
                        if (!(dh <= R)) continue;
                        DamageRequest rh = r;
                        rh.amount = share;
                        rh.hardpoint = static_cast<int32_t>(i);
                        apply_or_queue(rh, area_delay_seconds(dh, R, cfg_.max_secs_for_ae_delayed_damage), frame);
                    }
                }
            }
            ++victims;
            if (pd.blast_max_victims > 0 && victims >= pd.blast_max_victims) return;
        }
    }
}

}  // namespace alamo::tactical::combat
