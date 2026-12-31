#include "alamo/core/run_coverage.hpp"
#include "combat_system_internal.hpp"

namespace alamo::tactical::combat {

void CombatSystem::add_projectile(const Projectile& p) {
    projectiles_.push_back(p);
    if (coverage::Recorder* rec = coverage::recorder())
        rec->count(coverage::Table::Projectiles, data_->projectiles[p.desc].name);
}

float CombatSystem::projectile_turn_rate(const ProjectileDesc& pd) const {
    // 0x372560 (rate <= 0 path of Turn_Toward): Max_Rate_Of_Turn x Object_Max_Speed_Multiplier_{Space,Land} x 1.0.
    // Only generic PROJECTILE (type +0x790 byte 1 bit 0) bypasses the multiplier.
    if (pd.generic_projectile) return pd.max_rate_of_turn;
    return pd.max_rate_of_turn * (cfg_.mode == GameMode::Space ? cfg_.turn_multiplier_space : cfg_.turn_multiplier_land);
}

bool CombatSystem::shield_away(const Projectile& p, Vec3& away) const {
    // Missile_Shield_Deflect_Test (0x4c6e30), legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.3 [H]: emitters not allied with the
    // projectile's owner, radius = the ability system's qualifying radius (passive / ability 32 / jamming 63); the first
    // (ascending id) with |p - e|^2 < r^2 gives the outward direction (+x when p = e).
    for (const uint32_t idx : emitters_) {
        const Unit& e = units_[idx];
        if (e.flags & kUnitDead) continue;
        if (!is_enemy(e.owner, p.owner)) continue;
        const float r = e.emitter_radius;
        if (!(r > 0.0f)) continue;
        const Vec3 d = p.pos - e.pos;
        if (dot(d, d) < r * r) {
            away = dot(d, d) > 0.0f ? d : Vec3{1.0f, 0.0f, 0.0f};
            return true;
        }
    }
    return false;
}

// ---- spline rockets (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.4) -------------------------------------------------------

bool CombatSystem::spline_rocket(const ProjectileDesc& pd) const {
    return pd.category == ProjectileCategory::Rocket || pd.category == ProjectileCategory::MptlRocket;
}

void CombatSystem::add_rocket(const Projectile& p, Vec3 fire_at, Vec3 launch) {
    // Spawn (§2.4.10 step 1): FireAtPosition, launch point, s = 0, no path yet; the budget is set by the initial plan.
    Rocket rk;
    rk.serial = p.serial;
    rk.fire_at = fire_at;
    rk.launch = launch;
    rk.budget = data_->projectiles[p.desc].max_flight_distance;
    rockets_.push_back(std::move(rk));  // serials only grow: rockets_ stays in serial order
}

CombatSystem::Rocket* CombatSystem::find_rocket(uint32_t serial) {
    const auto it = std::lower_bound(rockets_.begin(), rockets_.end(), serial,
                                     [](const Rocket& r, uint32_t v) { return r.serial < v; });
    return (it == rockets_.end() || it->serial != serial) ? nullptr : &*it;
}

const CombatSystem::Rocket* CombatSystem::find_rocket(uint32_t serial) const {
    const auto it = std::lower_bound(rockets_.begin(), rockets_.end(), serial,
                                     [](const Rocket& r, uint32_t v) { return r.serial < v; });
    return (it == rockets_.end() || it->serial != serial) ? nullptr : &*it;
}

bool CombatSystem::rocket(size_t i, RocketView& out) const {
    if (i >= projectiles_.size() || !projectiles_[i].rocket) return false;
    const Rocket* rk = find_rocket(projectiles_[i].serial);
    if (!rk) return false;
    out.planned = rk->planned != 0;
    out.s = rk->s;
    out.budget = rk->budget;
    out.fire_at = rk->fire_at;
    out.launch = rk->launch;
    out.last_velocity = rk->last_vel;
    out.path = &rk->path;
    return true;
}

void CombatSystem::expire_projectile(uint32_t i, uint32_t frame, bool ground) {
    Projectile& p = projectiles_[i];
    const ProjectileDesc& pd = data_->projectiles[p.desc];
    ++stats_.expired;
    p.alive = 0;
    const Projectile pc = p;  // copy: the detonation may spawn projectiles
    HitEvent he;  // S10-int (R4): lifetime detonation particle; the ground particle on a ground hit
    he.shooter = pc.shooter;
    he.owner = pc.owner;
    he.projectile_desc = pc.desc;
    he.position = pc.pos;
    he.ground = ground;
    hit_events_.push_back(he);
    if (pd.blast_area_damage > 0.0f && pd.blast_area_range > 0.0f) area_damage(pc, pc.pos, kNoObject, frame);
    detonation_effects(pc, pc.pos, kNoObject, frame, ground ? DetonationPath::Ground : DetonationPath::Expiry);
}

void CombatSystem::rocket_step(uint32_t i, uint32_t frame, SimRng& rng) {
    // One ROCKET / MPTL_ROCKET flight step (0x4cfc40, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.4.2) [H unless tagged]. Serial commit
    // phase in projectile serial order, so the plan / re-plan draws come at this projectile's place in the stream, before
    // its hit draws (the original re-plans before the sweep). No reference into rockets_ / projectiles_ is used after a
    // call that can spawn (hit processing, expiry).
    Rocket* rk = find_rocket(projectiles_[i].serial);
    if (!rk) {  // [port] cannot happen (spawn / read keep rockets_ in step with the projectiles)
        projectiles_[i].alive = 0;
        return;
    }
    const ProjectileDesc& pd = data_->projectiles[projectiles_[i].desc];
    RocketParams rp;
    rp.curve_distance = pd.rocket_curve_distance;
    rp.curve_offset = pd.rocket_curve_offset;
    rp.straight_distance = pd.rocket_straight_distance;
    rp.max_flight_distance = pd.max_flight_distance;
    rp.target_on_terrain = pd.target_point_on_terrain;
    rp.explode_at_target = pd.explode_when_reached_target_radius;
    RocketContext ctx;
    ctx.params = &rp;
    ctx.terrain = &rocket_terrain_;
    ctx.rng = &rng;
    ctx.launch = rk->launch;
    const bool land = cfg_.mode == GameMode::Land;  // mode 1 = land builders, mode 2 = space
    const Vec3 P = projectiles_[i].pos;
    // 1. No path yet: the initial plan (first flight step, before the facing turns). [port] FireAtPosition is always set.
    const bool fresh = rk->planned == 0;
    if (fresh) {
        if (land) rocket_plan_land(rk->path, P, rk->fire_at, projectiles_[i].dir, rk->budget, ctx);
        else rocket_plan_space(rk->path, P, rk->fire_at, projectiles_[i].dir, rk->budget, ctx);
        rk->planned = 1;
        rk->s = 0.0f;
    }
    // 2. s += speed, N = sample(s) (phase E sampled the same s + speed for planned rockets). Past the path's end the
    //    rocket expires where it is (forced expiry: detonation at P).
    rk->s = rk->s + projectiles_[i].speed;
    Vec3 N;
    bool ok = false;
    if (fresh) {
        ok = rk->path.sample(rk->s, N);
    } else {
        ok = rocket_next_[i].ok != 0;
        N = rocket_next_[i].n;
    }
    if (!ok) {
        expire_projectile(i, frame);
        return;
    }
    Projectile& p = projectiles_[i];
    // 3. Turn_Toward P -> N at the type turn rate: only the facing turns (the position comes from the spline) [M].
    p.dir = turn_toward(p.dir, N - P, projectile_turn_rate(pd));
    // 4. Every qualifying emitter (§2.3 rules, no jamming skip), in list order, with the same P and N: a crossing (N inside,
    //    P outside; squares summed y, x, z) re-plans. A second crossing in the same step re-plans again from s = 0.
    for (const uint32_t idx : emitters_) {
        const Unit& e = units_[idx];
        if (e.flags & kUnitDead) continue;
        if (!is_enemy(e.owner, p.owner)) continue;
        const float R = e.emitter_radius;
        if (!(R > 0.0f)) continue;
        const Vec3 dn = N - e.pos, dp = P - e.pos;
        const float n2 = (dn.y * dn.y + dn.x * dn.x) + dn.z * dn.z;
        const float p2 = (dp.y * dp.y + dp.x * dp.x) + dp.z * dp.z;
        const float R2 = R * R;
        if (n2 <= R2 && R2 <= p2) {
            if (land) rocket_replan_land(rk->path, P, e.pos, rk->last_vel, rk->s, rk->budget, ctx);
            else rocket_replan_space(rk->path, P, e.pos, rk->last_vel, rk->s, rk->budget, ctx);
        }
    }
    // 5. Sweep P -> N (on a re-plan step still the OLD path's N), hit processing, else move to N.
    const Vec3 seg = N - P;
    SweepHit hit = fresh ? sweep_segment(p, seg, serial_ctx_) : sweep_[i];
    if (hit.id != kNoObject && !live(unit(hit.id))) {  // victim died earlier in this phase
        ++stats_.resweeps;
        hit = sweep_segment(p, seg, serial_ctx_);
    }
    if (hit.id != kNoObject) {
        Unit* v = unit(hit.id);
        p.alive = 0;
        Projectile pc = p;
        process_hit(pc, *v, hit.t, frame, rng, &seg, hit.mesh_hp);
        return;
    }
    // LastKnownVelocity (+0x98) = the move's displacement x the frame-time float 0x140b0a344 [M: 1 / FPS].
    rk->last_vel = seg * (1.0f / static_cast<float>(cfg_.fps));
    p.pos = N;
    p.travelled = p.travelled + p.speed;  // DistanceTravelled += speed
    // 6. End of flight (0x4c7050): Explode_When_Reached_Target_Radius and s >= budget, or the travel / lifetime rule of
    //    every projectile.
    bool expire = pd.explode_when_reached_target_radius && rk->s >= rk->budget;
    if (!expire)
        expire = p.max_travel > 0.0f
                     ? p.travelled >= p.max_travel
                     : static_cast<float>(frame - p.spawn_frame) / static_cast<float>(cfg_.fps) > pd.max_lifetime;
    if (expire) expire_projectile(i, frame);
}

// ---- the thrown saber (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.7 item 3) ----

uint32_t CombatSystem::launch_saber(const SaberLaunch& l, uint32_t frame) {
    if (l.projectile >= data_->projectiles.size()) return 0;
    const ProjectileDesc& pd = data_->projectiles[l.projectile];
    Projectile p;
    p.serial = next_serial_++;
    p.desc = l.projectile;
    p.shooter = l.thrower;
    p.owner = l.owner;
    p.target = l.target;
    p.pos = l.from;
    const Vec3 d = l.fire_at - l.from;
    const float dist = dmath::sqrt(dot(d, d));
    p.dir = dist > 0.0f ? d * (1.0f / dist) : Vec3{1.0f, 0.0f, 0.0f};
    p.speed = pd.max_speed;  // 0x370f00(type, 0): Max_Speed, no mode multiplier for category 8
    p.spawn_frame = frame;
    p.damage = pd.damage;
    p.damage_type = pd.damage_type;
    p.kind = pd.damage_kind;
    // Pack +0x6c: the max-travel override (Projectile_Max_Flight_Distance) + the target's radius (0x397780) + |dz|.
    const Unit* t = unit(l.target);
    const float radius = t ? desc_of(*t).radius : 0.0f;
    p.max_travel = pd.max_flight_distance + radius + abs_f(l.fire_at.z - l.from.z);
    p.rocket = 2;
    Rocket rk;
    rk.serial = p.serial;
    rk.fire_at = l.fire_at;
    rk.launch = l.from;
    rk.budget = pd.max_flight_distance;  // pack +0x54 := 250 (read only with Explode_When_Reached_Target_Radius)
    rk.thrower = l.thrower;
    rockets_.push_back(std::move(rk));  // serials only grow: rockets_ stays in serial order
    add_projectile(p);
    ++stats_.shots;
    return p.serial;
}

bool CombatSystem::saber_position(uint32_t serial, Vec3& out) const {
    const auto it = std::lower_bound(projectiles_.begin(), projectiles_.end(), serial,
                                     [](const Projectile& p, uint32_t v) { return p.serial < v; });
    if (it == projectiles_.end() || it->serial != serial || !it->alive || it->rocket != 2) return false;
    out = it->pos;
    return true;
}

void CombatSystem::saber_step(uint32_t i, uint32_t frame, SimRng& rng) {
    // LIGHT_SABER step 0x4cf460 (§2.7 item 3) [H unless tagged]. Serial commit phase, projectile serial order: the plan's
    // jitter draws come at this projectile's place in the stream on its first step.
    Rocket* rk = find_rocket(projectiles_[i].serial);
    if (!rk) {  // [port] cannot happen (spawn / read keep rockets_ in step with the projectiles)
        projectiles_[i].alive = 0;
        return;
    }
    const ProjectileDesc& pd = data_->projectiles[projectiles_[i].desc];
    RocketParams rp;
    rp.curve_distance = pd.rocket_curve_distance;
    rp.curve_offset = pd.rocket_curve_offset;
    rp.max_flight_distance = pd.max_flight_distance;
    RocketContext ctx;
    ctx.params = &rp;
    ctx.terrain = &rocket_terrain_;
    ctx.rng = &rng;
    ctx.launch = rk->launch;
    const Vec3 P = projectiles_[i].pos;
    if (rk->planned == 0) {
        // Path plan 0x4c8910 (first step): P0 = the spawn position; leg 1 P0 -> T (amp 1.0, length scale 1.1, land mode,
        // no ground end, plain end), leg 2 T -> L (amp 0.3, 1.1, land mode, ground end, plain end) with L = the thrower's
        // position + Ranged_Target_Z_Adjust at this step [port: the spawn point when the thrower is gone]; Build(10).
        const Unit* th = unit(rk->thrower);
        const Vec3 L = live(th) ? lob_target_point(*th) : rk->launch;
        rk->path.clear();
        rk->path.append(P);
        rocket_leg(rk->path, P, rk->fire_at, 1.0f, 1.1f, 1, false, true, ctx);
        rocket_leg(rk->path, rk->fire_at, L, 0.3f, 1.1f, 1, true, true, ctx);
        rk->path.build(10);
        rk->planned = 1;
        rk->s = 0.0f;
    }
    rk->s = rk->s + projectiles_[i].speed;
    Vec3 N;
    if (!rk->path.sample(rk->s, N)) {  // past the path's end: expire where it is
        expire_projectile(i, frame);
        return;
    }
    Projectile& p = projectiles_[i];
    p.dir = turn_toward(p.dir, N - P, projectile_turn_rate(pd));
    rk->last_vel = (N - P) * (1.0f / static_cast<float>(cfg_.fps));
    p.pos = N;
    p.travelled = p.travelled + p.speed;
    const bool detonate = p.max_travel > 0.0f && p.travelled >= p.max_travel;
    // Area damage every step: every live unit of a player hostile to the saber's owner within Projectile_Stun_Radius (3D)
    // takes Projectile_Damage of the saber's damage type, the saber's thrower as the source; no once-per-victim memory.
    // [port] ascending unit id (the original's 0x2a9ff0 query order is not read); [M] also on the detonation step.
    const float R = pd.stun_radius;
    if (R > 0.0f && p.damage > 0.0f) {
        const Projectile pc = p;  // damage may kill: no reference into projectiles_ / units_ is held across it
        const float R2 = R * R;
        std::vector<ObjectId> victims;
        for (const Unit& v : units_) {
            if (!live(&v) || !is_enemy(pc.owner, v.owner)) continue;
            const Vec3 dv = v.pos - pc.pos;
            if (dot(dv, dv) <= R2) victims.push_back(v.id);
        }
        for (const ObjectId vid : victims) {
            if (!live(unit(vid))) continue;
            DamageRequest r;
            r.victim = vid;
            r.amount = pc.damage;
            r.damage_type = pc.damage_type;
            r.kind = pc.kind;
            r.source = pc.shooter;
            r.source_is_projectile = true;
            r.projectile_target = pc.target;  // s78n t12
            r.projectile_desc = static_cast<int32_t>(pc.desc);
            apply_or_queue(r, 0.0f, frame);
        }
    }
    if (detonate) expire_projectile(i, frame);
}

// ---- grenade flight (legacy docs/re/LOB_SOLVER.md §6, ProjectileBehavior category 3 0x4ceea0) ----

Vec3 CombatSystem::lob_next(const Projectile& p, uint32_t frame) const {
    // §6.1: evaluated from scratch each step; t = frames since the creation frame (the first step, the frame after the
    // spawn, has t = 1).
    return lob_position(p.launch, p.lob_dir, p.speed, p.gravity, static_cast<float>(frame - p.spawn_frame));
}

bool CombatSystem::ground_hit(Vec3 a, Vec3 b, GroundHit& out) const {
    // Ground test 0x4d0630 (§6.2 step 3) -> 0x135840 (§6.6): the segment a -> b against the heightmap cells'
    // triangles and the water plane, two-sided, nearest t in (0, 1) (rocket.hpp ground_segment). [port] No grid from
    // the host: a plane at z 0.
    return ground_segment(rocket_terrain_.grid, a, b, out);
}

bool CombatSystem::straight_ground_test(const Projectile& p, Vec3 delta) const {
    // A1j t03 (TACTICAL_COMBAT §3.4 step 1, 0x4d0630) [H]: land mode only. For Projectile_Category DEFAULT (and an unknown
    // category, -1; the port parses those as DEFAULT) the test is skipped while the target point is still ahead: the sign
    // of (target point - position) equals the sign of the step on all three axes (sign(0) = +). Target point = the
    // targeted hardpoint's position (0x396ce0) with a hardpoint index, else position + Ranged_Target_Z_Adjust (0x398440).
    // No target: tested. Every other category (LASER 7 included) is tested on every step.
    if (cfg_.mode != GameMode::Land) return false;
    if (data_->projectiles[p.desc].category != ProjectileCategory::Default) return true;
    const Unit* t = unit(p.target);
    if (!live(t)) return true;  // [port] a dead target stands for the cleared pack reference
    Vec3 tp;
    if (p.target_hp >= 0 && static_cast<uint32_t>(p.target_hp) < t->hp_count)
        tp = hp_world(*t, data_->hardpoints[hps_[t->hp_begin + static_cast<uint32_t>(p.target_hp)].desc]);
    else
        tp = lob_target_point(*t);
    auto sgn = [](float v) { return v >= 0.0f; };
    return !(sgn(tp.x - p.pos.x) == sgn(delta.x) && sgn(tp.y - p.pos.y) == sgn(delta.y) && sgn(tp.z - p.pos.z) == sgn(delta.z));
}

Vec3 CombatSystem::stuck_local(const Unit& v, Vec3 world) const {
    // S8 t06 (§6.4, LOB_SOLVER §8 item 18): the stuck point in the parent's frame (yaw of its facing, as local_to_world),
    // so it turns with the parent. [port] Retail carries it on the hit bone (bone animation and pitch / roll ignored).
    float fx = v.facing.x, fy = v.facing.y;
    const float len2 = fx * fx + fy * fy;
    if (len2 > 0.0f) {
        const float inv = 1.0f / dmath::sqrt(len2);
        fx = fx * inv;
        fy = fy * inv;
    } else {
        fx = 1.0f;
        fy = 0.0f;
    }
    const Vec3 d = world - v.pos;
    return Vec3{d.x * fx + d.y * fy, d.y * fx - d.x * fy, d.z};
}

uint32_t CombatSystem::bomb_frame(float seconds, uint32_t armed_frame) const {
    // BOMB arm 0x58f030 (§6.4): detonation frame = int((float)FPS x seconds + (float)frame + 0.5); it fires on the first
    // service with frame >= it. [port] Negative / huge results clamp to 0 / UINT32_MAX.
    const float f = static_cast<float>(cfg_.fps) * seconds + static_cast<float>(armed_frame) + 0.5f;
    if (!(f > 0.0f)) return 0;
    if (!(f < 4294967040.0f)) return 0xFFFFFFFFu;
    return static_cast<uint32_t>(static_cast<int64_t>(f));  // frame-cast-ok: range-guarded above
}

void CombatSystem::lob_step(uint32_t i, uint32_t frame, SimRng& rng) {
    // §6.2 in the serial commit phase (projectile serial order). No reference into projectiles_ is used after a call that
    // can spawn (hit processing, detonation).
    Projectile& p = projectiles_[i];
    const ProjectileDesc& pd = data_->projectiles[p.desc];
    const float age = static_cast<float>(frame - p.spawn_frame) / static_cast<float>(cfg_.fps);
    // BOMB timer (Grenade_Explode_Timer, armed at the throw = the spawn frame; S8 t06, §6.4): fires on the first frame >=
    // int(FPS x secs + spawn frame + 0.5), wherever the grenade is (in flight, stuck or resting). Remote bombs carry none.
    const bool fuse_out = p.fuse >= 0.0f && frame >= bomb_frame(p.fuse, p.spawn_frame);
    if (p.stuck) {
        // §6.4: flight stopped (vfunc +0xc0): no lifetime any more, only the BOMB timer or the remote detonation. An
        // attached grenade rides on its object: S8 t06 the BOMB service puts it at the stuck point carried by the
        // parent, here the offset kept in the parent's frame turned with its facing ([port] no bone animation).
        if (p.stuck_to != kNoObject)
            if (const Unit* v = unit(p.stuck_to); live(v)) p.pos = local_to_world(*v, p.stuck_offset);
        if (fuse_out) expire_projectile(i, frame);
        return;
    }
    // 1. N = N(t); 2. facing := the chord P -> N.
    const Vec3 P = p.pos;
    const Vec3 N = lob_next(p, frame);
    const Vec3 seg = N - P;
    const float l2 = dot(seg, seg);
    if (l2 > 0.0f) p.dir = seg * (1.0f / dmath::sqrt(l2));
    // 3. sweep: the object hit of phase E (re-swept when its victim died earlier in this phase) and the land-only ground
    //    test; the object hit wins when its fraction <= the ground fraction.
    SweepHit hit = sweep_[i];
    if (hit.id != kNoObject && !live(unit(hit.id))) {
        ++stats_.resweeps;
        hit = sweep_segment(p, seg, serial_ctx_);
    }
    GroundHit gh;
    const bool ground = cfg_.mode == GameMode::Land && ground_hit(P, N, gh);
    const float tg = gh.t;
    const bool object = hit.id != kNoObject && (!ground || hit.t <= tg);
    if (pd.sticks_on_collision && (object || ground)) {
        // 5. §6.4: no damage; attach to the struck object or rest on the ground, then wait (BOMB timer / remote).
        p.stuck = 1;
        p.speed = 0.0f;
        if (object) {
            p.pos = P + seg * hit.t;
            p.stuck_to = hit.id;
            p.stuck_offset = stuck_local(*unit(hit.id), p.pos);  // in the parent's frame
        } else {
            p.pos = gh.point;
            p.stuck_to = kNoObject;
        }
        if (fuse_out) expire_projectile(i, frame);
        return;
    }
    if (object) {  // 4. Process_Hit (direct + area damage, effects)
        Unit* v = unit(hit.id);
        p.alive = 0;
        Projectile pc = p;
        process_hit(pc, *v, hit.t, frame, rng, &seg, hit.mesh_hp);
        return;
    }
    if (ground) {  // 4. On_Detonate 0x4cb070 at the ground hit point: no direct damage, area damage + effects there
        p.pos = gh.point;
        expire_projectile(i, frame, true);  // ground particle
        return;
    }
    // Move_And_Expire 0x4c7050 (§6.5): DistanceTravelled += s; the lifetime rule replaces the travel budget when the
    // budget is 0 or the type has a Max_Lifetime > 0 (every grenade is category 3).
    p.pos = N;
    p.travelled = p.travelled + p.speed;
    const bool lifetime_rule = !(p.max_travel > 0.0f) || pd.max_lifetime > 0.0f;
    const bool expire = fuse_out || (lifetime_rule ? age > pd.max_lifetime : p.travelled >= p.max_travel);
    if (expire) expire_projectile(i, frame);
}

}  // namespace alamo::tactical::combat
