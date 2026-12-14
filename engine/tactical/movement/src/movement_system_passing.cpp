#include "movement_system_internal.hpp"

namespace alamo::tactical::movement {

// ---- s78n t23 (MOVEMENT §5.4.2 / §5.4.6): MovingVsMoving for every pair ----

// vf +0x1f8 as the chooser reads it: the unit's facing, or its wanted facing while it turns in place.
V2 MovementSystem::mvm_facing(const Unit& u) const {
    if (u.m.state == LocoState::WalkStartTurn) return wanted_dir(u);
    if (u.aturn != LocoState::None) return dir_from_deg(u.turn_to);
    if (u.fturn) return dir_from_deg(land_wanted_yaw(u));
    return dir_from_deg(u.m.yaw);
}

// 0x680510 (§5.4.6 state 1): the last hold tag of u's top path naming `obstacle` whose waypoint u has not passed yet.
// s78n t23 (t21 review item 9): a same-frame cut may leave push_next at the path size - such tags are not pending.
const HoldTag* MovementSystem::pending_tag(const Unit& u, ObjectId obstacle) const {
    if (!u.pushed) return nullptr;
    const HoldTag* r = nullptr;
    for (const HoldTag& t : u.push_tags)
        if (t.obstacle == obstacle && t.index >= u.push_next && t.index < u.push_path.size()) r = &t;
    return r;
}

// 0x372fe0 (MOVEMENT §3.4): the unit's own type's acceleration per frame, OverrideAcceleration scaled like the speed
// (x the mode multiplier x the speed factor, Unit::lp.accel); not set (<= 0) -> 0.05, not the locomotor's "full speed
// in one frame". A squad container reads its own type too (s78n t23 review fix 3: not the members' rate 0x5ab540).
float MovementSystem::accel_per_frame(const Unit& u) const {
    return u.d.accel > 0.0f && u.lp.accel > 0.0f ? u.lp.accel : 0.05f;
}

// s78n t26 closing review (MOVEMENT §3.4 "Units with Walk_Transition" [H], §3.5.2 F): the clip data of a Walk_Transition
// Walk / Bike unit from the model (set_deploy_clip_fn's hook: frames, fps; variant 0 [H], BKR2 Q2 (e) - [port] the hook
// answers the drawn variant once that clip plays). Refreshed each land tick before the plan and the walk (not saved:
// derived from the model); no hook -> off (the unit keeps the OverrideAcceleration / OverrideDeceleration getters).
void MovementSystem::walk_transition_fill(Unit& u) const {
    u.wt = WalkTransition{};
    if (!deploy_clip_ || cfg_.mode != MoveMode::Land) return;
    // anm1 t02: a Bike's clips time its own states (0x21 holds MOVESTART) with or without Walk_Transition
    const bool bike = u.d.locomotor == LocomotorKind::Bike;
    if (!bike && (!u.d.walk_transition || u.d.locomotor != LocomotorKind::Default)) return;
    u.wt.on = u.d.walk_transition;
    u.wt.states = u.d.locomotor == LocomotorKind::Default;
    u.wt.s = u.d.anim_scale_speed;
    for (size_t i = 0; i < std::size(kWtClips); ++i) {
        uint32_t n = 0;
        float fps = 0.0f;
        if (deploy_clip_(u.d.id, kWtClips[i], n, fps) && fps > 0.0f) {
            u.wt.count[i] = static_cast<float>(n);
            u.wt.step[i] = fps / 30.0f;
        }
    }
}

// vf +0x2e0: the Walk deceleration - a Walk_Transition unit's from its MOVE_ENDONE clip (V = `vmax`), else lp.decel.
float MovementSystem::walk_decel(const Unit& u, float vmax) const {
    return u.wt.on ? walk_transition_decel(u.wt, vmax, u.m.speed, u.m.wt_f0) : u.lp.decel;
}

namespace bo3split {

bool infantry_class(int32_t k) { return k == kUccInfantry || k == kUccBike; }
}  // namespace bo3split

// Chooser 0x67f7b0 (MOVEMENT §5.4.2 steps 1 - 7 for two Infantry / Bike movers, §5.4.6 for every other pair). p0 / p1 =
// the record's participants in list order (a, b); the result starts as M = p0, mode 0, swap_ok 1. `rerun`: the re-runs
// of states 2 and 6 (the relation code's own-record clause is false). [port] pack +0x110 (the corridor-squeeze layout
// index) is always 0; the head-on "formation extent" is the formation's member count (the port keeps no extent); the
// overtake test's object flag +0x3a0 bit 2 and same-coordinator exception are not modelled.
MovementSystem::MvmChoice MovementSystem::mvm_choose(const CollisionObject& c, const Unit& p0, const Unit& p1, bool rerun) const {
    using S = CollisionState;
    MvmChoice r;
    // 1. the predictor 0x442540 fails
    if (!mvm_contact(p0, p1)) {
        r.state = S::Resolved;
        return r;
    }
    // 2. starvation (state 2's countdown ran out): the starved unit becomes M of state 15
    if (c.starve == 0 && c.starve_next != 2) {
        r.state = S::Starved;
        r.master = c.starve_next;
        return r;
    }
    const V2 f0 = mvm_facing(p0), f1 = mvm_facing(p1);
    const float ahead0 = dot(p1.m.pos - p0.m.pos, f0), ahead1 = dot(p0.m.pos - p1.m.pos, f1);
    const bool inf = infantry_class(p0.d.collision_class) && infantry_class(p1.d.collision_class);
    const uint8_t farther = ahead0 < ahead1 ? uint8_t{0} : uint8_t{1};  // the one farther ahead
    // 3. same formation: the unit with the front slot behind the other -> 11 (Infantry / Bike), 13 (interchangeable:
    // 0x67ea40), else Pass (pack +0x110 = 0, mode 1), M = the front-slot unit; otherwise Speed Slave Only
    if (p0.form_id != 0 && p0.form_id == p1.form_id) {
        const float s0 = p0.form_slot.x, s1 = p1.form_slot.x;
        int32_t f = -1;
        if (s1 > s0 && ahead0 < -0.001f) f = 1;
        else if (s1 < s0 && ahead1 < -0.001f) f = 0;
        if (f < 0) {
            r.state = S::SpeedSlave;
            r.master = farther;
            return r;
        }
        r.master = static_cast<uint8_t>(f);
        const Unit& fu = f == 0 ? p0 : p1;
        const Unit& bu = f == 0 ? p1 : p0;
        if (inf) {
            r.state = S::FormationFollow;
        } else {
            const V2 hf = foot_half(fu), hb = foot_half(bu);
            const float tol = 10.0f * fu.d.formation_spacing;
            const bool same_type = !fu.d.type_name.empty() && fu.d.type_name == bu.d.type_name;
            const bool alike = fu.d.formation_order == bu.d.formation_order && std::fabs(hf.x - hb.x) <= tol &&
                               std::fabs(hf.y - hb.y) <= tol;
            if (same_type || alike) {
                r.state = S::SwapSlots;
            } else {
                r.state = S::Pass;
                r.mode = 1;
            }
        }
        return r;
    }
    // 4. exactly one on a forced top path: the other detours, never swapped
    const bool fz0 = p0.forced && !p0.pushed && p0.has_goal, fz1 = p1.forced && !p1.pushed && p1.has_goal;
    if (fz0 != fz1) {
        r.state = S::PathAround;
        r.master = fz0 ? uint8_t{0} : uint8_t{1};
        r.mode = 2;
        r.swap_ok = false;
        return r;
    }
    // 5. the relation code 0x679750(p0, p1)
    const uint8_t rel = unit_relation(p0, p1, !rerun);
    if (inf) {  // §5.4.2 step 7: headings within 60 degrees -> Speed Slave Only, else Repulse (M = p1)
        if (rel == kRelSameWay || rel == kRelSameWaySlower) {
            r.state = S::SpeedSlave;
            r.master = farther;
        } else {
            r.state = S::Repulsion;
            r.master = 1;
        }
        return r;
    }
    const bool c0 = crushes(p0, p1), sc0 = c0 && scatters(p1);
    const bool c1 = crushes(p1, p0), sc1 = c1 && scatters(p0);
    // 6. same direction: the rear one that cannot crush the front one passes it (overtake test) or follows it (6)
    if (dot(f0, f1) > 0.0f) {
        if (ahead0 < -0.001f) {  // p1 is the rear one; with c1 the Giant step follows (the other order is not tried)
            if (!c1) {
                if (mvm_overtake(p1, p0)) {
                    r.state = S::Pass;
                    r.master = 1;
                    r.mode = 1;
                } else {
                    r.state = S::MovingWithSpeed;
                    r.master = 0;
                }
                return r;
            }
        } else if (ahead1 < -0.001f && !c0) {
            if (mvm_overtake(p0, p1)) {
                r.state = S::Pass;
                r.master = 0;
                r.mode = 1;
            } else {
                r.state = S::MovingWithSpeed;
                r.master = 1;
            }
            return r;
        }
    }
    // 7. a Giant against a non-Giant it cannot crush, or one that scatters: the other detours, never swapped
    const int32_t k0 = p0.d.collision_class, k1 = p1.d.collision_class;
    if (k0 == kUccGiantVehicle && k1 != kUccGiantVehicle && (!c0 || sc0)) {
        r.state = S::PathAround;
        r.master = 0;
        r.mode = 2;
        r.swap_ok = false;
        return r;
    }
    if (k1 == kUccGiantVehicle && k0 != kUccGiantVehicle && (!c1 || sc1)) {
        r.state = S::PathAround;
        r.master = 1;
        r.mode = 2;
        r.swap_ok = false;
        return r;
    }
    // 8. by the relation code
    switch (rel) {
        case kRelStanding:
        case kRelHeld:  // p0 standing or held: p0 detours (both run on when p1 can crush p0)
            r.master = 1;
            if (c1) {
                r.state = S::Crusher;
            } else {
                r.state = S::PathAround;
                r.mode = 2;
                r.swap_ok = !c0;
            }
            return r;
        case kRelHeadOn: {
            if (c0 && !sc0) {
                r.state = S::Crusher;
                r.master = 0;
                return r;
            }
            if (c1 && !sc1) {
                r.state = S::Crusher;
                r.master = 1;
                return r;
            }
            r.state = S::PathAround;
            r.mode = 2;
            r.swap_ok = !c0 && !c1;
            // M = the higher class; equal class, both in formations: the larger formation by 0x41a5c0's half extent
            // (form_extent), equal -> p1 when the id of formation 0's member-vector index 0 is lower than formation 1's,
            // else p0 (BKR1_RE_ANSWERS Q3 [H]); else the lower max speed (tie p0)
            if (k0 != k1) {
                r.master = k0 > k1 ? uint8_t{0} : uint8_t{1};
            } else if (p0.form_id != 0 && p1.form_id != 0) {
                const float e0 = form_extent(p0.form_id), e1 = form_extent(p1.form_id);
                if (e1 > e0) r.master = 1;
                else if (e0 > e1) r.master = 0;
                else r.master = p0.form_first < p1.form_first ? uint8_t{1} : uint8_t{0};
            } else {
                r.master = walk_max_speed(p1) < walk_max_speed(p0) ? uint8_t{1} : uint8_t{0};
            }
            return r;
        }
        case kRelCrossing:
            if (c0 && sc0) {
                r.state = S::PathAround;
                r.master = 0;
                r.mode = 2;
                r.swap_ok = false;
            } else if (c0) {
                if (c1 && sc1) {
                    r.state = S::PathAround;
                    r.master = 1;
                    r.mode = 2;
                    r.swap_ok = false;
                } else {
                    r.state = S::Crusher;
                    r.master = 0;
                }
            } else if (c1) {
                if (sc1) {
                    r.state = S::PathAround;
                    r.master = 1;
                    r.mode = 2;
                    r.swap_ok = false;
                } else {
                    r.state = S::Crusher;
                    r.master = 0;
                }
            } else {  // the one less far ahead detours
                r.state = S::PathAround;
                r.mode = 2;
                r.swap_ok = true;
                r.master = ahead0 > ahead1 ? uint8_t{1} : uint8_t{0};
            }
            return r;
        case kRelSameWay:
        case kRelSameWaySlower:  // headings within 60 degrees (step 6 did not decide): slave the rear one
            r.state = S::MovingWithSpeed;
            r.master = ahead1 > ahead0 ? uint8_t{0} : uint8_t{1};
            return r;
        default:
            r.state = S::Active;  // decided again next frame
            return r;
    }
}

// Overtake test 0x683260(a = rear, b = front): a can get past b, with b slowed to vs, before its own path ends. mov1 t05
// (BKR1_RE_ANSWERS Q3 [H]): a and b of the same coordinator (0x426140: one group order, Unit::coord_id) skip the
// Vb <= Va test, and when the time test passes with both in formations a passes only when b's formation ranks behind a's
// (FormationClass +0x23c, unsigned: rank_b > rank_a) - inside one group move the rear unit passes the front one only when
// the front one heads to a destination behind its own. [port] the killed / being-removed bit +0x3a0 & 2 is not tested
// (a removed unit has no record here; S3).
bool MovementSystem::mvm_overtake(const Unit& a, const Unit& b) const {
    if (a.d.collision_class == kUccGiantVehicle) return false;
    const auto speed = [this](const Unit& x) { return x.in_formation && x.formation_speed < kInf ? x.formation_speed : walk_max_speed(x); };
    const float va = speed(a), vb = speed(b);
    const bool same = a.coord_id != 0 && a.coord_id == b.coord_id;
    if (!(vb <= va) && !same) return false;
    const float vs = std::min(vb, 0.5f * va);
    if (!(vs <= va) || va == 0.0f || va - vs == 0.0f || near_path_end(a)) return false;
    std::vector<V2> pts;
    stack_points(a, pts);
    const float d = path_length(pts);
    const V2 dd = a.m.pos - b.m.pos;
    const float dz = a.z - b.z;
    const float dist = std::sqrt(dd.x * dd.x + dd.y * dd.y + dz * dz);
    if (!((steer_radius(a) + steer_radius(b) + dist) / (va - vs) <= d / va)) return false;
    if (same && a.form_id != 0 && b.form_id != 0)
        return static_cast<uint32_t>(b.form_rank) > static_cast<uint32_t>(a.form_rank);
    return true;
}

// 0x41a5c0(formation): a scalar half extent in cells (BKR1_RE_ANSWERS Q3 [H]). n = the member count, k =
// ceil(sqrt n), cell = the largest (FormationSpacing + 2 hx / 20) over the members with a locomotor, hx = the X (length)
// half extent (0x396a30: the hard X extent, deployed when deployed, a squad container's team box); A = the sum over
// members of (2 hx / 20 + g)(2 hy / 20 + g), g = FormationSpacing. Result max(k cell + 0.25, sqrt(max(1, 1.8 A))).
// [port] a squad container's area term uses its team box like every member ([M] in retail: (2 x 0x404cd0 / 20)^2).
float MovementSystem::form_extent(uint32_t form_id) const {
    uint32_t n = 0;
    float cell = 0.0f, area = 0.0f;
    for (const Unit& x : units_) {
        if (x.form_id != form_id) continue;
        ++n;
        const V2 h = foot_half(x);
        const float g = x.d.formation_spacing;
        if (!x.d.no_locomotor) cell = std::max(cell, g + 2.0f * h.x / kCellSize);
        area += (2.0f * h.x / kCellSize + g) * (2.0f * h.y / kCellSize + g);
    }
    const float side = std::ceil(std::sqrt(static_cast<float>(n)));
    return std::max(side * cell + 0.25f, std::sqrt(std::max(1.0f, area * cfg_.constants.spread_out_spacing_coefficient)));
}

// 0x680c00: Try Again Later with a retry frame NOW + 30 + one synced draw in [0, 15].
void MovementSystem::mvm_fail(CollisionObject& c, uint32_t frame, SimRng& rng) {
    c.state = CollisionState::TryAgainLater;
    ++c.failures;
    c.retry = frame + 30u + static_cast<uint32_t>(rng.range_int(0, 15));
}

// 0x682e80 (mode 1): M path-arounds S (flag 1, kind 4; the record is in state 4 already, so a backward detour is
// refused), then the two hold lines from S's swept box: A = its rear centre + E a, B = its front centre - E a,
// E = hx_S + hx_M.
bool MovementSystem::mvm_pass_setup(CollisionObject& c, Unit& m, const Unit& s, uint32_t frame) {
    if (!path_around(c, m, &s, true, 4, 0, frame)) return false;
    const FootRect box = unit_swept_box(s, m, unit_relation(s, m));
    const float e = foot_half(s).x + foot_half(m).x;
    c.line_a = box.c - box.a * box.hx + box.a * e;
    c.line_b = box.c + box.a * box.hx - box.a * e;
    c.line_dir = box.a;
    return true;
}

// 0x683140 (mode 2), one attempt: S path-arounds M (kind 7 when M can crush S and S scatters, else 4); the early-pop
// gate +0xbc := rel(M, S) is 4, 8 or 0x10 after it.
bool MovementSystem::mvm_detour(CollisionObject& c, Unit& m, Unit& s, bool flag, uint32_t frame) {
    const uint8_t kind = crushes(m, s) && scatters(s) ? uint8_t{7} : uint8_t{4};
    if (!path_around(c, s, &m, flag, kind, 0, frame)) return false;
    const uint8_t rel = unit_relation(m, s);
    c.early_pop = rel == kRelHeadOn || rel == kRelCrossing || rel == kRelSameWay;
    return true;
}

// Decision 0x682d00 (state 0, under quota). False: no service this frame.
bool MovementSystem::mvm_decide(CollisionObject& c, Unit& a, Unit& b, uint32_t frame, SimRng& rng) {
    using S = CollisionState;
    const MvmChoice ch = mvm_choose(c, a, b, false);
    c.state = ch.state;
    c.set_master(ch.master);  // the role slots' answers follow the roles (RE f8afef8d)
    if (ch.state == S::Active || ch.state == S::Resolved) return false;
    Unit& m = c.master == 0 ? a : b;
    Unit& s = c.master == 0 ? b : a;
    if (ch.mode == 1) {  // Pass: failure -> 0x680c00, M and S swap, state 12, serviced at once
        if (mvm_pass_setup(c, m, s, frame)) return true;
        mvm_fail(c, frame, rng);
        c.swap_roles();
        c.state = S::PassFailed;
        return true;
    }
    if (ch.mode == 2) {  // Path Around: S around M; then swapped, swapped back with flag 1, swapped with flag 1
        // s78n t23 (MOVEMENT §5.4.1 "The stamp in full" item 3): the roles (+0x7c / +0x80) are swapped before each
        // retry, so every detour lands on the record's S of that moment
        if (mvm_detour(c, m, s, false, frame)) return true;
        if (!ch.swap_ok) {
            c.state = S::Crusher;
            return true;
        }
        c.swap_roles();
        if (mvm_detour(c, s, m, false, frame)) return true;
        c.swap_roles();
        if (mvm_detour(c, m, s, true, frame)) return true;
        c.swap_roles();
        if (mvm_detour(c, s, m, true, frame)) return true;
        mvm_fail(c, frame, rng);  // all four failed: the roles are left swapped, no service this frame
        return false;
    }
    return true;
}

// Validity 0x680650 (start of the service): a participant without a locomotor -> 9; a participant whose top path is
// not forced on an impassable cell (a first, b only when a passed) is stopped -> 9; either one not Moving -> 9.
bool MovementSystem::mvm_valid(CollisionObject& c, Unit& a, Unit& b, uint32_t frame) {
    if (a.d.no_locomotor || b.d.no_locomotor) {
        c.state = CollisionState::Resolved;
        return false;
    }
    if (Unit* const s = on_blocked_cell(a) ? &a : on_blocked_cell(b) ? &b : nullptr) {
        collision_stop(*s, c, frame);
        c.state = CollisionState::Resolved;
        return false;
    }
    if (!unit_moving(a) || !unit_moving(b)) {
        c.state = CollisionState::Resolved;
        return false;
    }
    return true;
}

// Early detour pop 0x6807e0 (state 1 with +0xbc): S is behind M by hx_S + hx_M, S's path owner is none or this record
// and the rectangle from S to its detour's last point (S's half extents; M and S excluded) meets no layer object S has
// a collision record with. Then S's collision-owned path is removed: back on its ordered path at once. [port] (M:
// the query's field roles) the rectangle is S's footprint stretched along that segment.
bool MovementSystem::mvm_early_pop(CollisionObject& c, const Unit& m, Unit& s, uint32_t frame) {
    const V2 hs = foot_half(s);
    if (!(dot(s.m.pos - m.m.pos, mvm_facing(m)) < -(hs.x + foot_half(m).x))) return false;
    if (!s.pushed || s.push_path.empty() || !(s.push_owner == kNoDetour || s.push_owner == c.seq)) return false;
    const V2 e = s.push_path.back();
    FootRect r = foot_of(s);
    const V2 d = e - s.m.pos;
    const float len = length(d);
    if (len > 0.0f) r.a = d * (1.0f / len);
    r.c = s.m.pos + d * 0.5f;
    r.hx = hs.x + 0.5f * len;
    r.hy = hs.y;
    r.round = false;
    std::vector<uint32_t> cand;
    layer_box_query(r.c, r.hx + r.hy, cand);
    for (uint32_t ci : cand) {
        const Unit& o = units_[ci];
        if (o.d.id == s.d.id || o.d.id == m.d.id || !foot_overlap(r, foot_of(o))) continue;
        for (const CollisionObject& k : coll_.list())
            if ((k.a == s.d.id && k.b == o.d.id) || (k.a == o.d.id && k.b == s.d.id)) return false;
    }
    if (pop_top(s, true, frame)) {  // the order path has no waypoint left: arrived where it stands
        s.has_goal = false;
        s.arrived = true;
        s.exit_host = -1;
        land_arrival_turn(s);
        arrival_turn_rest(s);
        brake_to_stop(s, frame);
    }
    return true;
}

// Starvation 0x681d30 (state 2, after 0x67eb90). True: the countdown has run out (state 0; the chooser gives 15).
bool MovementSystem::mvm_starve(CollisionObject& c, const Unit& m, const Unit& s) const {
    if (c.starve == 0) return true;
    c.starve_next = 2;
    const float am = accel_per_frame(m), as = accel_per_frame(s);
    const float vm = c.master == 0 ? c.speed_a : c.speed_b, vs = c.master == 0 ? c.speed_b : c.speed_a;
    if (vm < am && record_cap(s) < as) {
        --c.starve;
        c.starve_next = c.master;
    } else if (vs < as && record_cap(m) < am) {
        --c.starve;
        c.starve_next = static_cast<uint8_t>(1u - c.master);
    }
    return false;
}

// State 13 (0x554660): the two members swap their formation slots. [port] the goals, slots and exact slot points are
// swapped and both re-plan from the next frame.
void MovementSystem::mvm_swap_slots(Unit& f, Unit& b, uint32_t frame) {
    std::swap(f.goal, b.goal);
    std::swap(f.form_slot, b.form_slot);
    std::swap(f.self_goal, b.self_goal);
    for (Unit* u : {&f, &b}) {
        if (!u->has_goal) continue;
        u->need_path = true;
        u->start_frame = frame + 1;
    }
}

// MovingVsMoving service 0x6814f0 (every frame; the decision 0x682d00 in state 0 under quota).
void MovementSystem::mvm_service(CollisionObject& c, Unit& a, Unit& b, bool full, uint32_t frame, SimRng& rng) {
    using S = CollisionState;
    // the re-decide stamp (§5.4.1 "The stamp in full" item 5): each participant gives up the record id (the detour
    // stays on its stack), state 0, and case 0 runs at once - no decision in this frame (s78n t23 review fix 2: the
    // next frame decides, a set-up under quota)
    bool fired = false;
    if (c.redecide != 0 && c.redecide <= frame) {
        c.redecide = 0;
        for (Unit* u : {&a, &b}) {
            if (u->pushed && u->push_owner == c.seq) {
                u->push_owner = kNoDetour;
                u->push_weight = 0;
            }
        }
        c.state = S::Active;
        fired = true;
    }
    if (c.state == S::Active && (!full || fired)) {  // case 0: M = p0, speeds 0, both flags 1 (the answer is max)
        if (!fired) ++stats_.quota_deferrals;
        c.master = 0;
        c.speed_a = c.speed_b = 0.0f;
        c.now_a = c.now_b = true;
        return;
    }
    if (!mvm_valid(c, a, b, frame)) return;
    if (c.state == S::Active && !mvm_decide(c, a, b, frame, rng)) return;
    Unit& m = c.master == 0 ? a : b;
    Unit& s = c.master == 0 ? b : a;
    float& vm = c.master == 0 ? c.speed_a : c.speed_b;
    float& vs = c.master == 0 ? c.speed_b : c.speed_a;
    bool& nm = c.master == 0 ? c.now_a : c.now_b;
    bool& ns = c.master == 0 ? c.now_b : c.now_a;
    const auto reset = [&] {  // 0x67f080
        c.speed_a = c.speed_b = kInf;
        c.now_a = c.now_b = false;
    };
    bool touch = false;
    switch (c.state) {
        case S::PathAround: {  // 1: S walks its detour around M; M stops at once on its hold line
            reset();
            if (c.early_pop && mvm_early_pop(c, m, s, frame)) {
                c.state = S::Resolved;
                break;
            }
            const HoldTag* tag = pending_tag(s, m.d.id);
            if (!tag && !holds_path(s, c)) {
                c.state = S::Resolved;
                break;
            }
            const bool mc = crushes(m, s);
            if (!mc) {
                vm = slave_speed(m, s, touch);
                if (touch) nm = true;
            }
            vs = follow_speed(s, c);
            if (tag && !mc && dot(m.m.pos - tag->pt, tag->dir) >= -0.001f) {
                vm = 0.0f;
                nm = true;
            }
            break;
        }
        case S::SpeedSlave: {  // 2: the chooser must give 2 again (roles not refreshed)
            // s78n t23 follow-up (MOVEMENT §5.4.6 "State 2 service", RE 2): the re-run runs before the reset, with the state
            // still 2, so record_cap folds this record's own stored answer for p0 (no self-exclusion: retail). Stored 0 (the
            // constructor, case 0) -> a relation-path pair of Infantry / Bike movers bails to state 0 writing nothing and
            // re-decides every frame (answered max speed); only the same-formation state 2 (decided before the relation)
            // slaves the rear unit. Not "fixed", as retail.
            if (mvm_choose(c, a, b, true).state != S::SpeedSlave) {
                c.state = S::Active;
                break;
            }
            reset();
            vs = slave_speed(s, m, touch);
            if (touch || vs == 0.0f) ns = true;
            if (mvm_passed(a, b)) c.state = S::Resolved;
            else if (mvm_starve(c, m, s)) c.state = S::Active;
            break;
        }
        case S::Repulsion:  // 3: both max speed, the flags keep their value
            c.speed_a = c.speed_b = kInf;
            if (mvm_passed(a, b)) c.state = S::Resolved;
            break;
        case S::Pass: {  // 4: M passes S; S runs free up to line A, slows, and stops at once at line B
            reset();
            const HoldTag* tag = pending_tag(m, s.d.id);
            if ((!tag && !holds_path(m, c)) ||
                dot(s.m.pos - m.m.pos, dir_from_deg(m.m.yaw)) <= -(foot_radius(m) + foot_radius(s))) {
                c.state = S::Resolved;
                break;
            }
            const bool sc = crushes(s, m);
            if (sc || dot(s.m.pos - c.line_a, c.line_dir) < -0.001f) {
                vs = kInf;
            } else if (dot(s.m.pos - c.line_b, c.line_dir) >= -0.001f) {
                vs = 0.0f;
                ns = true;
            } else {
                vs = std::min(closing_speed(s, m, touch), 0.5f * m.m.speed);
                if (touch) ns = true;
            }
            if (tag && !sc && dot(s.m.pos - tag->pt, tag->dir) >= -0.001f) {
                vs = 0.0f;
                ns = true;
            }
            break;
        }
        case S::MovingWithSpeed:  // 6: the chooser must give 6 again (roles not refreshed); S follows M
            // s78n t23 follow-up (MOVEMENT §5.4.6 "State 2 service" item 5, 0x681939): case 6 resets before its re-run, so
            // the re-run reads both answers as max speeds and a bail leaves (max, max, flags 0)
            reset();
            if (mvm_choose(c, a, b, true).state != S::MovingWithSpeed) {
                c.state = S::Active;
                break;
            }
            if (!crushes(s, m)) {
                vs = closing_speed(s, m, touch);
                if (touch) ns = true;
            }
            if (!mvm_contact(m, s)) c.state = S::Resolved;
            break;
        case S::Crusher:  // 7: both max speed, validity only
            reset();
            break;
        case S::TryAgainLater: {  // 10: both brake to 0, except the one behind the other runs; retry -> state 0
            reset();
            vm = vs = 0.0f;
            if (dot(m.m.pos - s.m.pos, mvm_facing(s)) < -0.001f) vs = kInf;
            else if (dot(s.m.pos - m.m.pos, mvm_facing(m)) < -0.001f) vm = kInf;
            if (c.retry <= frame) {
                c.state = S::Active;
                c.retry = frame + 30u + static_cast<uint32_t>(rng.range_int(0, 15));
            }
            break;
        }
        case S::FormationFollow:  // 11: no reset; S follows M until it has fallen back behind it
            vm = kInf;
            vs = closing_speed(s, m, touch);
            if (touch) ns = true;
            if (dot(s.m.pos - m.m.pos, mvm_facing(m)) < -(foot_radius(s) + foot_radius(m))) c.state = S::Resolved;
            break;
        case S::PassFailed:  // 12: S follows M; retry -> state 0
            reset();
            vs = closing_speed(s, m, touch);
            if (touch) ns = true;
            if (c.retry <= frame) {
                c.retry = frame + 30u + static_cast<uint32_t>(rng.range_int(0, 15));
                c.state = S::Active;
            } else if (!mvm_contact(m, s)) {
                c.state = S::Resolved;
            }
            break;
        case S::SwapSlots:  // 13
            mvm_swap_slots(m, s, frame);
            c.state = S::Resolved;
            break;
        case S::Starved: {  // 15: M stops; while M is the starved master of exactly one record it path-arounds S
            // mov1 t01 (BKR1_RE_ANSWERS Q1 [H], 0x681ef0): the list is 0x505630 - M's MovingVsMoving records in
            // state 15 whose master is M - not every record of M, so a Pass / MovingVsStopped / Terrain record of M does
            // not make it stand. Flag = (wanted yaw M - wanted yaw S) wrapped into [0, 360) < 90 (0x20b100, one-sided). No
            // timeout and no retry count: the search runs every frame until it succeeds or the record ends by validity.
            if (c.starve == 0) c.starve = 30;
            reset();
            vm = 0.0f;
            if (starved_partner_count(m) == 1) {
                const bool flag = norm_deg(heading_deg(wanted_dir(m)) - heading_deg(wanted_dir(s))) < 90.0f;
                if (path_around(c, m, &s, flag, 4, 0, frame)) c.state = S::StarvedDetour;
            }
            break;
        }
        case S::StarvedDetour:  // 16: M walks its detour, S stands
            reset();
            vs = 0.0f;
            if (!pending_tag(m, s.d.id) && !holds_path(m, c)) c.state = S::Resolved;
            break;
        default: break;
    }
}

// Push 0x6859a0 (A1_READINGS §36.4, §40): direction = a's heading turned 45 degrees toward b's side; the free-position
// search (push_spot) and a land path to the spot; b walks it as a pushed move over its order move (§40.3: no return
// move). A deploying / deployed b is not pushed when its Max_Dist_Walk_While_Deployed (M) is <= 0 (MOVEMENT
// §3.2.1 item 5: a deployed Destroyer Droid is pushed and walks the push deployed). [port] A b already on a pushed move
// counts as pushed (the original
// pushes a blocker that is moving again, decision 0x684f90 step 2).
bool MovementSystem::push_aside(const CollisionObject& c, const Unit& a, Unit& b, bool flee, uint32_t frame) {
    // s78n t20 batch 1 (MOVEMENT §5.4.5 item 2, 0x6859a0 first test): a b without a locomotor is not pushed - a death-clone
    // obstacle is killed (0x391310(b, 1), the normal death: the host does it after the tick, push_kills) and the push
    // succeeds; any other locomotor-less b fails the push. No spot search, no path.
    if (b.d.no_locomotor) {
        if (!b.d.death_clone_obstacle) return false;
        if (std::find(push_kills_.begin(), push_kills_.end(), b.d.id) == push_kills_.end()) push_kills_.push_back(b.d.id);
        return true;
    }
    // [port] a unit still walking the path this record pushed it on keeps it, path kind (crush-flee or not) included.
    // (a push by another record replaces the older collision path - the claim is forced, A1_READINGS §40.3.)
    if (holds_path(b, c)) return true;
    if (b.anchor >= 0) return false;  // s78n t03 [port]: a steering member is not pushed (it steers back to its slot)
    if (!(b.lp.max_speed > 0.0f) || deploy_immobile(b)) {
        ++stats_.push_failures;  // an attempt on a blocker that cannot walk counts as a failed push too
        return false;
    }
    std::vector<V2> scratch;
    const StackPoly sp = stack_poly(a, scratch);  // the pusher's heading along the top of its path stack
    if (sp.next >= sp.pts.size()) return false;
    const V2 h = normalize_retail(sp.pts[sp.next] - a.m.pos);
    if (!(length_sq(h) > 0.0f)) return false;
    constexpr float kCos45 = 0.70710678f;
    const V2 rel = b.m.pos - a.m.pos;
    const float sin45 = cross(h, rel) <= 0.0f ? -kCos45 : kCos45;  // -45 degrees when b is on a's right
    const V2 dir{h.x * kCos45 - h.y * sin45, h.x * sin45 + h.y * kCos45};
    V2 spot;
    LandPath out;
    if (push_spot(b, dir, 0.78539819f, 0.33f, spot)) {  // the push's cone pi / 4 and outside radius 0.33
        // 0x67b730: b's land path to the spot (synchronous); no path fails the push.
        LandPathRequest q;
        q.start = b.m.pos;
        q.goal = spot;
        q.mask = b.lp.mask;
        // s78n t14 part B: a squad container plans without clearance (as plan_land)
        q.clearance_radius = b.d.radius > kCellSize && !b.d.team_container ? b.d.radius : 0.0f;
        LandPathScratch sc;
        find_land_path(grid_, regions_, q, sc, out);
    }
    if (!out.ok || out.points.size() < 2) {
        ++stats_.push_failures;
        return false;
    }
    // Ownership (A1_READINGS §40.3): the claim is forced - an owner of higher weight is released. The path is the top
    // record of b's stack: kind 7 (0x5c8900 / 0x5c8890 by the caller) when `flee`, else kind 4.
    (void)claim(b, c, true, frame);
    push_top(b, std::move(out.points), 1, flee, c, frame);
    ++stats_.pushes;
    return true;
}

// Free-position search 0x440f90 around b itself (A1_READINGS §40.1-40.2, path_around.hpp ring_search): rings from radius
// 0 (step 1, +0.8 per ring up to min(1.5 r, 10), at most 20 rings), n = trunc(R 2pi / r) + 1 samples (at least 4 after
// ring 0) at theta = 2pi i / n counter-clockwise from `dir`; only theta <= `cone` lies on the ring, the other samples at
// `outside` from b. The first sample that is on the map, reachable, unoccupied and off the paths of the movers heading
// into b is the spot. r = b's footprint radius 0x3969f0 (foot_radius: a squad container's joint box). [port]
// reachability = b's mask and region component. s78n t20 (MOVEMENT §5.4.3 "Occupancy, settled"): a layer object other than
// b blocks the sample when its centre comes within (r + 5 x FormationSpacing) + its directional radius of the sample
// swept one unit along world +x (ring_blocked; a squad member is never a layer object, a squad container is). The
// movers' path stacks stand for their path approximations (clearance = the mover's half width + r + 4).
bool MovementSystem::push_spot(const Unit& b, V2 dir, float cone, float outside, V2& out) const {
    const float r = foot_radius(b);
    const float reach = r + b.d.formation_spacing * 20.0f * 0.25f;  // + the margin +0x48
    // 0x505490: the other participants of b's MovingVsStopped collisions (kind 3), in collision-list order.
    struct Avoid {
        std::vector<V2> pts;  // the mover's path stack from its position
        float clearance;
    };
    std::vector<Avoid> avoid;
    for (const CollisionObject& c : coll_.list()) {
        if (c.kind != CollisionKind::MovingVsStopped || c.b != b.d.id) continue;
        const Unit* m = unit_ptr(c.a);
        if (!m) continue;
        Avoid av;
        stack_points(*m, av.pts);
        if (av.pts.size() < 2) continue;
        av.clearance = half_width(*m) + r + 4.0f;
        avoid.push_back(std::move(av));
    }
    // 0x50ecd0: both cells pass b's mask and lie in one connected region of it.
    const int32_t bcx = world_to_cell(b.m.pos.x), bcy = world_to_cell(b.m.pos.y);
    if (!grid_.passable_cell(bcx, bcy, b.lp.mask)) return false;
    const int32_t comp = regions_built_ ? regions_.component_at(b.slot, bcx, bcy) : -1;
    std::vector<uint32_t> occ;
    RingSetup ring;
    ring.centre = b.m.pos;
    ring.dir = dir;
    ring.r = r;
    ring.cone = cone;
    ring.outside = outside;
    return ring_search(
        ring,
        [&](V2 p, uint32_t) {
            const int32_t cx = world_to_cell(p.x), cyy = world_to_cell(p.y);
            if (!grid_.in_range(cx, cyy) || !grid_.passable_cell(cx, cyy, b.lp.mask)) return false;
            if (comp >= 0 && regions_.component_at(b.slot, cx, cyy) != comp) return false;
            layer_box_query(p, reach + 1.0f, occ);
            for (uint32_t ci : occ)
                if (units_[ci].d.id != b.d.id && ring_blocked(p, reach, foot_of(units_[ci]))) return false;  // occupied
            for (const Avoid& av : avoid) {
                V2 s0 = av.pts[0];
                for (size_t k = 1; k < av.pts.size(); ++k) {
                    const V2 s1 = av.pts[k];
                    const V2 seg = s1 - s0;
                    const float l2 = length_sq(seg);
                    const float t = l2 > 0.0f ? std::clamp(dot(p - s0, seg) / l2, 0.0f, 1.0f) : 0.0f;
                    if (length_sq(p - (s0 + seg * t)) < av.clearance * av.clearance) return false;  // on a mover's path
                    s0 = s1;
                }
            }
            return true;
        },
        out);
}

// ---- s78n t20 (MOVEMENT §5.4.3): StoppedVsStopped ----

// Escape direction 0x5c74b0 of X against the other participant O: toward X's target when it has one; X's own facing for
// a Vehicle / Large / Giant unit facing away from a unit of a higher class; else straight away from O.
V2 MovementSystem::svs_escape_dir(const Unit& x, const Unit& o) const {
    const V2 fx = dir_from_deg(x.m.yaw);
    if (x.ci.target >= 0) {
        const V2 d = normalize_retail(x.ci.target_pos - x.m.pos);
        if (length_sq(d) > 0.0f) return d;
    }
    const int32_t cx = x.d.collision_class;
    if (cx >= kUccVehicle && cx <= kUccGiantVehicle && o.d.collision_class > cx && dot(x.m.pos - o.m.pos, fx) > 0.0f) return fx;
    const V2 away = normalize_retail(x.m.pos - o.m.pos);
    return length_sq(away) > 0.0f ? away : fx;
}

// Cost 0x686b20(x, y, d): the time to turn to the escape direction d plus the time to clear y along it. v = x's effective
// max speed, D = y - x, r = sqrt(hx^2 + hy^2) of each TYPE's extents 0x371df0, R = r_x + r_y.
float MovementSystem::svs_cost(const Unit& x, const Unit& y, V2 d) const {
    const float v = walk_max_speed(x);
    const V2 delta = y.m.pos - x.m.pos;
    const V2 hx = type_half(x), hy = type_half(y);
    const float big_r = std::sqrt(hx.x * hx.x + hx.y * hx.y) + std::sqrt(hy.x * hy.x + hy.y * hy.y);
    const float along = v * dot(d, delta), side = v * (d.y * delta.x - d.x * delta.y);
    const float dist = length(delta);
    bool have = false;
    float t = 0.0f;
    if (along > 0.0f) {
        t = (dist + big_r) / along;
        have = true;
    } else if (along < 0.0f) {
        t = dist > big_r ? 0.0f : (big_r - dist) / -along;
        have = true;
    }
    if (side != 0.0f) {
        const float ts = big_r / side;  // signed, as coded
        if (!have || ts < t) {
            t = ts;
            have = true;
        }
    }
    if (!have || t < 0.0f) return 0.0f;
    const float rate = loco_turn_rate(x);
    const float turn = std::fabs(wrap_deg(heading_deg(d) - x.m.yaw));
    return (rate > 0.0f ? turn / rate : 0.0f) + t;
}

// Which unit moves, 0x687010 (first match): a Landing Transport -> the other; a lowering hover unit -> the other;
// deployed / deploying units with Max_Dist_Walk_While_Deployed <= 0 never move (both: nobody; the droid, M > 0,
// can be the one moved); exactly one has a target -> the one without; two Infantry-class
// units with targets -> nobody; against a Giant of a higher class only the smaller one is a candidate; else both are,
// the cheaper first (cost(p1) <= cost(p0) -> p1 first). Of the candidates the first whose locomotor would accept the
// claim moves (no owner, this record, or an owner of lower weight). A participant without a locomotor (a death clone
// batch 1) makes the other one move (rule 1). mov3 t04 (BKR2_RE_ANSWERS Q4 [H]): no max-speed rule - a unit whose effective
// max speed is 0 costs 0 (svs_cost: no along / side term), so it is the cheaper candidate (ties to p1), takes the claim and
// holds the record in state 1 without moving.
uint8_t MovementSystem::svs_pick_mover(const CollisionObject& c, const Unit& p0, const Unit& p1) const {
    if (p0.d.collision_class == kUccLandingTransport || p0.d.no_locomotor) return 1;  // (s78n t20 batch 1: no locomotor)
    if (p1.d.collision_class == kUccLandingTransport || p1.d.no_locomotor) return 0;
    if (p0.hover == 3) return 1;
    if (p1.hover == 3) return 0;
    const bool i0 = deploy_immobile(p0), i1 = deploy_immobile(p1);
    if (i0 && i1) return 2;
    if (i0) return 1;
    if (i1) return 0;
    const bool t0 = p0.ci.target >= 0, t1 = p1.ci.target >= 0;
    if (t0 != t1) return t0 ? uint8_t{1} : uint8_t{0};
    const int32_t c0 = p0.d.collision_class, c1 = p1.d.collision_class;
    const bool both_inf = c0 == kUccInfantry && c1 == kUccInfantry;
    if (both_inf && t0 && t1) return 2;
    uint8_t cand[2] = {2, 2};
    if (!both_inf && c0 != c1 && std::max(c0, c1) == kUccGiantVehicle) {
        cand[0] = c0 < c1 ? uint8_t{0} : uint8_t{1};
    } else {
        const bool p1_first = svs_cost(p1, p0, svs_escape_dir(p1, p0)) <= svs_cost(p0, p1, svs_escape_dir(p0, p1));
        cand[0] = p1_first ? uint8_t{1} : uint8_t{0};
        cand[1] = p1_first ? uint8_t{0} : uint8_t{1};
    }
    for (const uint8_t k : cand) {
        if (k > 1) continue;
        const Unit& x = k == 0 ? p0 : p1;
        if (!x.pushed || x.push_owner == kNoDetour || x.push_owner == c.seq || x.push_weight < 3) return k;  // vf +0x168
    }
    return 2;
}

// Service 0x687570 with the resolution 0x687720 (MOVEMENT §5.4.3). No instant displacement: the unit chosen by
// svs_pick_mover walks a land path to the first free spot of the ring search around itself (cone toward its escape
// direction), pushed above its own paths as a collision path; the record is Resolving while it holds that path and
// Resolved when the path is gone. No mover, no spot (or its own position: ring 0), no path or a refused claim -> Try Again
// Later, re-tried every 30 frames. mov1 t07 (BKR2_RE_ANSWERS Q4 [H]): the contact is never re-tested - a record
// whose resolution failed cycles 4 -> 0 -> 4 until validity ends it (a participant gone, or one on a cell impassable for
// it), and while it lives detection's pair filter (0x5c7900, any kind, any state) gives the pair no MovingVsStopped /
// MovingVsMoving record. Each retry re-runs the mover pick and the ring search, so a mover now walking an order still gets
// the spot's path pushed over it when the other unit is near (ring 0, its own position, when they are apart: state 4).
void MovementSystem::svs_service(CollisionObject& c, Unit& a, Unit& b, uint32_t frame) {
    using S = CollisionState;
    // Validity 0x686e80: a participant standing on a cell that is impassable for it -> Unresolvable
    // (s78n t20 batch 1: only a participant with a locomotor is tested)
    const auto off_cell = [this](const Unit& u) { return !u.d.no_locomotor && !grid_.passable_world(u.m.pos, u.lp.mask); };
    if (off_cell(a) || off_cell(b)) {
        for (Unit* u : {&a, &b})
            if (holds_path(*u, c)) {
                end_push(*u);
                u->path_change = frame;
            }
        c.state = S::Resolved;
        return;
    }
    if (c.state == S::Active) {  // the resolution (the first service after the record was made runs it at once)
        c.state = S::TryAgainLater;
        c.master = svs_pick_mover(c, a, b);
        if (c.master > 1) return;
        Unit& x = c.master == 0 ? a : b;
        const Unit& o = c.master == 0 ? b : a;
        const bool inf = x.d.collision_class == kUccInfantry;
        V2 spot;
        if (!push_spot(x, svs_escape_dir(x, o), inf ? 3.1415927f : 2.3561945f, inf ? 1.0f : 0.75f, spot)) return;
        if (spot == x.m.pos) return;  // ring 0: nothing is near any more
        // 0x5a2830: a land path from the main pathfinder ([port] the same request as the push's; its flags are not decoded)
        LandPathRequest q;
        q.start = x.m.pos;
        q.goal = spot;
        q.mask = x.lp.mask;
        q.clearance_radius = x.d.radius > kCellSize && !x.d.team_container ? x.d.radius : 0.0f;
        LandPathScratch sc;
        LandPath out;
        find_land_path(grid_, regions_, q, sc, out);
        if (!out.ok || out.points.size() < 2) return;
        if (!claim(x, c, false, frame)) return;  // an owner of equal or higher weight refuses
        const float len = path_length_3d(out.points);
        push_top(x, std::move(out.points), 3, false, c, frame);
        // s78n t26.1 (MOVEMENT §3.2.1 item 5): the path starts through Walk vf +0x148 0x61e570 - a deployed / deploying
        // mover walks it deployed when it is shorter than M, else it undeploys
        deploy_path_start(x, len, frame);
        c.state = S::Resolving;
        return;
    }
    if (c.state == S::Resolving) {
        const Unit& x = c.master == 0 ? a : b;
        if (c.master > 1) c.state = S::Resolved;
        else if (x.pushed && x.push_owner != kNoDetour && x.push_owner != c.seq) c.state = S::TryAgainLater;  // owned by another record
        else if (!holds_path(x, c)) c.state = S::Resolved;  // walked to its end and popped, or dropped
        return;
    }
    if (c.state == S::TryAgainLater && frame >= c.retry) {
        c.retry = frame + 30;
        c.state = S::Active;  // no end rule - the resolution runs again at the next service
    }
}

void MovementSystem::end_push(Unit& u) {
    u.pushed = false;
    u.push_flee = false;  // s78n t14 part B: the crush-flee path ends with the push (popped)
    u.push_path.clear();
    u.push_next = 0;
    u.push_frac.clear();  // s78n t26.2
    u.push_turn_done = false;
    u.push_owner = kNoDetour;  // the locomotor gives up the record id (pack +0x248)
    u.push_weight = 0;
    u.push_kind = 0;
    u.push_resume = 0;
    u.push_tags.clear();
}

}  // namespace alamo::tactical::movement
