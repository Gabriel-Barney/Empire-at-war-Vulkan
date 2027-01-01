#include "movement_system_internal.hpp"
#include "alamo/tactical/movement/turret.hpp"

namespace alamo::tactical::movement {

namespace bo3split {

uint64_t cell_key(int32_t x, int32_t y) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(y)) << 32) | static_cast<uint32_t>(x);
}

bool contains_key(const std::vector<uint64_t>& v, uint64_t k) { return std::binary_search(v.begin(), v.end(), k); }
void insert_key(std::vector<uint64_t>& v, uint64_t k) {
    auto it = std::lower_bound(v.begin(), v.end(), k);
    if (it == v.end() || *it != k) v.insert(it, k);
}

float slowdown_for_layer(const MovementConstants& k, uint32_t layer) {
    if (layer & (kLayerCapital | kLayerSuperCapital)) return k.turn_in_place_slowdown_capital;
    if (layer & kLayerFrigate) return k.turn_in_place_slowdown_frigate;
    if (layer & kLayerCorvette) return k.turn_in_place_slowdown_corvette;
    return 1.0f;
}
}  // namespace bo3split

MovementSystem::MovementSystem(MovementConfig cfg) : cfg_(std::move(cfg)) {
    space_.set_window(cfg_.constants.space_object_tracking_tree_count, cfg_.constants.space_object_tracking_interval);
}

void MovementSystem::set_grid(PassabilityGrid grid, const ParallelFor& pf) {
    grid_ = std::move(grid);
    regions_built_ = false;
    rebuild_regions_if_dirty(pf);
}

void MovementSystem::set_grid(PassabilityGrid grid, RegionMap regions, std::span<const uint32_t> masks, const ParallelFor& pf) {
    grid_ = std::move(grid);
    const std::vector<uint32_t> own = cfg_.classes.distinct_masks();
    if (regions.grid_version() == grid_.version() && std::equal(masks.begin(), masks.end(), own.begin(), own.end())) {
        regions_ = std::move(regions);
        regions_built_ = true;
        for (Unit& u : units_) u.slot = regions_.mask_slot(u.lp.mask);
        return;
    }
    regions_built_ = false;
    rebuild_regions_if_dirty(pf);
}

void MovementSystem::rebuild_regions_if_dirty(const ParallelFor& pf) {
    if (regions_built_ && regions_.grid_version() == grid_.version()) return;
    const std::vector<uint32_t> masks = cfg_.classes.distinct_masks();
    regions_.build(grid_, masks, pf);
    regions_built_ = true;
    for (Unit& u : units_) u.slot = regions_.mask_slot(u.lp.mask);
}

// cu8i t02 (CU8G_T02_ENV_PICK_RE §7 P1 results): FormationClass ctor 0x40d0d0, one synced int(1, FPS).
int32_t MovementSystem::formation_ctor_draw(SimRng& rng) { return rng.range_int(1, kFormationFps); }

bool MovementSystem::has_coordinator(ObjectId id) const {
    id = order_id(id);  // a steering member's coordinator is its container's
    // cu8i t02 [port]: a unit has a movement coordinator (retail locomotor pack +0x1f0 formation) while it has an order
    // (a goal) or a formation; the coordinator-less rest is what 0x39bcb0 adopts at Load_Map's tail.
    // also while it waits for its order's composition (pend) or holds in an adopt's coordinator (adopted).
    const Unit* u = unit_ptr(id);
    return u && (u->has_goal || u->in_formation || u->adopted || u->pend != 0);
}

// ---------------------------------------------------------------- coordinator update, adopt
uint32_t MovementSystem::compose_register(bool space, bool moves, V2 goal) {
    if (++pend_serial_ == 0) pend_serial_ = 1;  // 0 = none (a wrap after 2^32 orders)
    PendingComposition pc;
    pc.serial = pend_serial_;
    pc.space = space;
    pc.moves = moves;
    pc.goal = goal;
    pending_.push_back(std::move(pc));
    return pend_serial_;
}

// MOVEMENT §4.6.2: the coordinators in creation order; a space composition stopped by a seed without speed stays.
void MovementSystem::coordinator_update(uint32_t frame, uint64_t global_frame, SimRng& rng) {
    if (pending_.empty()) return;
    std::vector<PendingComposition> work;
    work.swap(pending_);
    std::vector<PendingComposition> keep;
    for (const PendingComposition& pc : work) {
        if (!pc.space) {
            compose_land(pc, frame, global_frame, rng);
        } else if (!compose_space(pc, frame, rng)) {
            keep.push_back(pc);
        }
    }
    // Nothing composes while the update runs, so `pending_` is still empty here [port: no re-entry].
    pending_ = std::move(keep);
}

// Land: 0x43c1b0 (the stagger draws r', descriptor order) then 0x43e5b0 (one ctor draw per descriptor), §1.6 / §4.6.1.
void MovementSystem::compose_land(const PendingComposition& pc, uint32_t frame, uint64_t global_frame, SimRng& rng) {
    std::vector<std::vector<Unit*>> forms;
    for (const std::vector<ObjectId>& f : pc.forms) {
        std::vector<Unit*> v;
        for (const ObjectId id : f)
            if (Unit* u = unit_ptr(id); u && u->pend == pc.serial) v.push_back(u);
        if (!v.empty()) forms.push_back(std::move(v));  // [port] a seed that left: the next member seeds
    }
    if (forms.empty()) return;
    // Unstaggered: F +0x1dc = 0, so the plan waits for 2 FPS < now: frame 61 when created at frame <= 60 [M].
    const uint32_t gate = global_frame <= 2u * kFormationFps ? frame + static_cast<uint32_t>(2u * kFormationFps + 1u - global_frame) : frame;
    std::vector<uint32_t> start(forms.size(), gate);
    uint32_t acc = 0;
    for (size_t i = 0; i < forms.size(); ++i) {
        const int32_t pfd = forms[i].front()->d.path_frame_delay;
        // a birth coordinator (hold_from_birth: moves false) is the team container's own formation, and no
        // vanilla container type has PathFrameDelay (CU8K_T02_T06_RE §1.3): no r'. [port] Its members' PathFrameDelay is
        // not read for it.
        if (pfd <= 0 || !pc.moves) continue;  // [port] a negative PathFrameDelay draws nothing (vanilla: 0 or 4)
        const int32_t r = rng.range_int(0, pfd);
        // F +0x1dc = now + acc + r' - 2 FPS: the first plan frame is the first frame > now + acc + r'.
        start[i] = frame + acc + static_cast<uint32_t>(r) + 1u;
        acc += static_cast<uint32_t>(pfd);
    }
    for (size_t i = 0; i < forms.size(); ++i) {
        (void)formation_ctor_draw(rng);  // the next-check timer; no land reader in the port
        for (Unit* u : forms[i]) {
            if (pc.moves) u->start_frame = start[i];  // a birth hold has no order to start
            u->pend = 0;
        }
    }
}

// Space: 0x5d58f0 (§4.6.4). Candidates in the order's unit order, a squadron's fighters as its container (key).
bool MovementSystem::compose_space(const PendingComposition& pc, uint32_t frame, SimRng& rng) {
    struct Cand {
        ObjectId key = -1;
        std::vector<std::pair<Unit*, uint32_t>> units;  // (unit, start offset)
        V2 pos;  // the object position: the seed pick and D
        // s78n t10 (TACTICAL_COMBAT §5.4.6 port spec item 4): the x / y centre and half size of the world AABB 0x3982b0.
        V2 bc;
        float ex = 0.0f, ey = 0.0f;
        uint32_t role = 0;
        float vmax = 0.0f, vmin = 0.0f;
    };
    std::vector<Cand> cands;
    // one unit's world box (SPACE_AVOIDANCE §3.1) from the host's model data - the collision bound through the
    // unit's position, yaw and Scale_Factor; no model: [P, P + 0.1]. [port] yaw only (a fighter's pitch / roll are not
    // applied). False: no host data.
    const auto unit_box = [this](const Unit& x, AvoidObstacle& o) {
        const AvoidModel* model = nullptr;
        float scale = 1.0f;
        if (!model_bound_ || !model_bound_(x.d.id, model, scale)) return false;
        o.id = x.d.id;
        o.pos = is_fighter(x) ? x.fs.b.p : F3{x.m.pos.x, x.m.pos.y, x.z};
        o.facing = dir_from_deg(x.m.yaw);
        o.scale = scale;
        o.model = model;
        avoid_place(o);
        return true;
    };
    const std::vector<ObjectId> none;
    const std::vector<ObjectId>& ids = pc.forms.empty() ? none : pc.forms[0];
    for (size_t i = 0; i < ids.size(); ++i) {
        Unit* u = unit_ptr(ids[i]);
        if (!u || u->pend != pc.serial) continue;
        const uint32_t off = i < pc.offsets.size() ? pc.offsets[i] : 0u;
        const bool squad = is_fighter(*u) && u->fs.squad >= 0 && squad_ptr(u->fs.squad) != nullptr;
        const ObjectId key = squad ? u->fs.squad : u->d.id;
        auto it = std::find_if(cands.begin(), cands.end(), [key](const Cand& c) { return c.key == key; });
        if (it != cands.end()) {
            it->units.emplace_back(u, off);
            continue;
        }
        Cand c;
        c.key = key;
        c.units.emplace_back(u, off);
        F3 p{};
        if (fobject_pos(key, p)) c.pos = {p.x, p.y};
        else c.pos = u->m.pos;
        // the world AABB 0x3982b0 (Custom_Hard extents are not read there). A ship: its model box. A squadron
        // container: the team box = the min / max union of its fighters' boxes, team index order [M: the union rule].
        // [port] without host data (no hook, or a model that does not load): the object position with the hard extents
        // (Custom_Hard_X/YExtent x Scale_Factor), else the radius; a squadron: its first fighter's.
        bool boxed = false;
        if (squad) {
            V2 lo{}, hi{};
            for (const ObjectId mid : squad_ptr(key)->members) {
                const Unit* m = unit_ptr(mid);
                if (!m) continue;
                AvoidObstacle o;
                if (!unit_box(*m, o)) {
                    boxed = false;
                    break;
                }
                const V2 l{o.box_c.x - o.box_h.x, o.box_c.y - o.box_h.y}, h{o.box_c.x + o.box_h.x, o.box_c.y + o.box_h.y};
                if (!boxed) {
                    lo = l;
                    hi = h;
                    boxed = true;
                } else {
                    lo = {std::min(lo.x, l.x), std::min(lo.y, l.y)};
                    hi = {std::max(hi.x, h.x), std::max(hi.y, h.y)};
                }
            }
            if (boxed) {
                c.bc = {(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f};
                c.ex = (hi.x - lo.x) * 0.5f;
                c.ey = (hi.y - lo.y) * 0.5f;
            }
        } else {
            AvoidObstacle o;
            boxed = unit_box(*u, o);
            if (boxed) {
                c.bc = {o.box_c.x, o.box_c.y};
                c.ex = o.box_h.x;
                c.ey = o.box_h.y;
            }
        }
        if (!boxed) {
            c.bc = c.pos;
            c.ex = u->d.hard_x > 0.0f ? u->d.hard_x : u->d.radius;
            c.ey = u->d.hard_y > 0.0f ? u->d.hard_y : u->d.radius;
        }
        // Get_Space_Layer 0x397900(seed, 0): Stationary_Space_Layer when not moving and set, else Space_Layer; a squadron
        // container (TEAM, no layer) is role 0. [port] moving = following a space path; no multi-locomotor space unit.
        if (!squad) c.role = !u->following && u->d.stationary_space_layer != 0 ? u->d.stationary_space_layer : u->d.space_layer_type;
        c.vmax = squad ? fform_unit_speed(key) : u->lp.max_speed;
        c.vmin = u->d.min_speed * mode_mult() * u->speed_factor;  // 0x3728f0: Min_Speed x the multipliers
        cands.push_back(std::move(c));
    }
    const auto finish = [&](const Cand& c, int32_t r) {
        for (const auto& [u, off] : c.units) {
            if (pc.moves || u->start_frame == kStartPending) u->start_frame = frame + off;  // [port] a superseded move starts
            u->pend = 0;
            if (is_fighter(*u)) {  // FIGHTER_FLYING §4.11: the formation's first 0x4192b0 / 0x410a60 check
                FighterFormation* f = fform_ptr(fkey(*u));
                if (f && f->next == kStartPending) f->next = frame + static_cast<uint32_t>(kFormationFps + r);
            }
        }
    };
    while (!cands.empty()) {
        size_t si = 0;
        float bd = 3.0e38f;
        for (size_t i = 0; i < cands.size(); ++i) {
            const float d = length_sq(cands[i].pos - pc.goal);
            if (d < bd) {
                bd = d;
                si = i;
            }
        }
        if (!(cands[si].vmax > 0.0f)) return false;  // no speed: the pass stops, the rest waits for the next update
        const Cand seed = std::move(cands[si]);
        cands.erase(cands.begin() + static_cast<std::ptrdiff_t>(si));
        const int32_t r = formation_ctor_draw(rng);  // 0x4f6fb0: the new formation
        finish(seed, r);
        if (seed.role != 0) continue;  // a ship with a role: one formation per ship
        // cu8l t03 (CU8K_T03_T08_T09_RE §3 item 1): a locked seed (0x39ad40) recruits nobody; candidates are not tested.
        if (eng_->movement_locked(seed.key)) continue;
        // Role 0 (fighters, squadron containers, objects without a layer): recruit in candidate order. [port] every space
        // locomotor is kind 2.
        // |cc - cs| between the box centres; the reach term keeps D = |goal - seed position|.
        const float reach = 0.33f * length(pc.goal - seed.pos);
        for (size_t i = 0; i < cands.size();) {
            const Cand& c = cands[i];
            const float dx = std::fabs(c.bc.x - seed.bc.x), dy = std::fabs(c.bc.y - seed.bc.y);
            const bool box = dx <= std::max(2.0f * seed.ex, reach) + c.ex && dy <= std::max(2.0f * seed.ey, reach) + c.ey;
            const bool ok = box && c.role == 0 && c.vmax != 0.0f && seed.vmax != 0.0f && c.vmin / seed.vmax <= 0.9f &&
                            seed.vmin / c.vmax <= 0.9f;
            if (ok) {
                finish(c, r);
                cands.erase(cands.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }
    return true;
}

bool MovementSystem::adopt(ObjectId id, SimRng& rng, int32_t* draw) {
    Unit* u = unit_ptr(id);
    if (!u || has_coordinator(id)) return false;
    u->adopted = true;  // Issue_Degenerate_Move: a move to its own position, so it holds there [port: no motion]
    const int32_t r = formation_ctor_draw(rng);
    if (draw) *draw = r;
    return true;
}

bool MovementSystem::hold_from_birth(std::span<const ObjectId> ids) {
    std::vector<ObjectId> held;
    for (const ObjectId id : ids)
        if (unit_ptr(id)) held.push_back(id);
    if (held.empty()) return false;
    const uint32_t serial = compose_register(cfg_.mode == MoveMode::Space, false, unit_ptr(held.front())->m.pos);
    PendingComposition& pc = pending_.back();
    pc.offsets.assign(held.size(), 0u);
    for (const ObjectId id : held) {
        Unit* u = unit_ptr(id);
        u->pend = serial;
        u->adopted = false;
    }
    pc.forms.assign(1, std::move(held));
    return true;
}

bool MovementSystem::stop_and_leave(ObjectId id) {
    if (!unit_ptr(id)) return false;
    const ObjectId one[] = {id};
    stop(one);
    Unit* u = unit_ptr(id);
    u->adopted = false;  // 0x426d50: it leaves every coordinator
    u->in_formation = false;
    u->formation_speed = kInf;
    u->pend = 0;
    return true;
}

bool MovementSystem::stop_and_hold(ObjectId id, SimRng& rng, int32_t* draw) {
    if (!stop_and_leave(id)) return false;
    return adopt(id, rng, draw);
}

MovementSystem::CoordinatorHold MovementSystem::coordinator_hold(ObjectId id) const {
    const Unit* u = unit_ptr(order_id(id));  // a steering member answers for its container
    // cu8l t02 [port]: "in a formation" = a member of a formation of > 1 unit, or a unit whose composed move (not waiting
    // for its composition, not an adopt's degenerate hold) is still running. A unit waiting for its composition or held
    // by an adopt is in a coordinator without a formation of its own.
    if (!u) return CoordinatorHold::None;
    if (u->adopted || u->pend != 0) return CoordinatorHold::NoFormation;
    if (u->in_formation || u->has_goal) return CoordinatorHold::Formation;
    return CoordinatorHold::None;
}

bool MovementSystem::split_from_formation(ObjectId id, SimRng& rng) {
    id = order_id(id);  // a steering member's formation is its container's
    if (coordinator_hold(id) != CoordinatorHold::Formation) return false;
    Unit* u = unit_ptr(id);
    (void)formation_ctor_draw(rng);  // 0x4f84e0: the new formation (ctor return 0x4f8518)
    u->in_formation = false;         // alone now; it keeps its current move (the copied move list)
    u->formation_speed = kInf;
    u->adopted = true;               // [port] still in the coordinator once the move ends
    return true;
}

void MovementSystem::reindex_from(size_t first) {
    for (size_t i = first; i < units_.size(); ++i) {
        const ObjectId id = columns_.id[i];
        if (id < 0 || id >= kDirectIds) continue;
        if (static_cast<size_t>(id) >= slot_by_id_.size()) slot_by_id_.resize(static_cast<size_t>(id) + 1 + slot_by_id_.size() / 2, -1);
        slot_by_id_[static_cast<size_t>(id)] = static_cast<int32_t>(i);
    }
}

void MovementSystem::set_locomotor(Unit& u, LocomotorKind kind) {
    u.d.locomotor = kind;
    columns_.locomotor[static_cast<size_t>(find(u.d.id))] = kind;
}

int32_t MovementSystem::find(ObjectId id) const {
    if (id >= 0 && id < kDirectIds) return static_cast<size_t>(id) < slot_by_id_.size() ? slot_by_id_[static_cast<size_t>(id)] : -1;
    const auto it = std::lower_bound(columns_.id.begin(), columns_.id.end(), id);
    if (it == columns_.id.end() || *it != id) return -1;
    return static_cast<int32_t>(it - columns_.id.begin());
}

void MovementSystem::configure(Unit& u) const {
    const MovementConstants& k = cfg_.constants;
    const float mult = mode_mult();
    // S10-int: host speed factor (MOVEMENT 3.4 items 4/5/7: Mod_Multiplier Speed x Engines_Disabled x (1 + list 5);
    // 0 = immobilised). Acceleration / deceleration scale with the effective speed (3.4). x 1 is exact, so a
    // factor of 1 keeps every value bit-identical.
    const float sf = u.speed_factor;
    // the normal (kind 1) values; the jetpack's airborne-kind alternates are loco_max_speed / loco_turn_rate.
    const float base = u.speed_override >= 0.0f ? u.speed_override : u.d.max_speed;  // OI abilities: Berserker +0x2a0
    u.lp.max_speed = std::max(base, 0.0f) * mult * sf;
    u.lp.turn_rate = std::max(u.d.turn_rate, 0.0f) * mult;
    u.lp.accel = u.d.accel > 0.0f ? u.d.accel * mult * sf : u.lp.max_speed;
    u.lp.decel = u.d.decel > 0.0f ? u.d.decel * mult * sf : u.lp.max_speed;
    u.lp.mask = cfg_.classes.mask(u.d.movement_class);
    u.lp.close_enough_angle = u.d.close_enough_angle > 0.0f ? u.d.close_enough_angle : k.close_enough_angle_for_move_start;
    u.lp.secondary = u.d.use_secondary_facing && u.d.locomotor == LocomotorKind::Default;  // a Walk flag
    u.lp.sec_angle = u.d.secondary_angle;
    u.lp.sec_min = u.d.secondary_min;
    u.lp.sec_max = u.d.secondary_max;
    u.lp.sec_lookahead = u.d.secondary_lookahead;
    u.slot = regions_built_ ? regions_.mask_slot(u.lp.mask) : -1;
    // REMAINING_GAPS §4.3-4.7: special locomotor parameters (getters 0x372440 / 0x3724d0 / 0x370fd0 apply the mode
    // multiplier).
    u.sp.hover_offset = u.d.hover_offset;
    u.sp.max_lift = std::max(u.d.max_lift, 0.0f) * mult;
    u.sp.roll_rate = std::max(u.d.max_rate_of_roll, 0.0f) * mult;
    u.sp.bank_turn_angle = std::fabs(u.d.bank_turn_angle);
    u.sp.min_speed = std::max(u.d.min_speed, 0.0f) * mult * sf;
    u.sp.strafe_distance = u.d.strafe_distance;
    u.sp.prepare_strafe_height = u.d.prepare_strafe_height;
    u.sp.has_pre_turn_anim = u.d.has_pre_turn_anim;
}

bool MovementSystem::add_unit(const UnitDesc& d) {
    if (find(d.id) >= 0 || d.id < 0 || static_cast<uint32_t>(d.id) == kNoEntity) return false;
    Unit u;
    u.d = d;
    configure(u);
    u.m.pos = d.pos;
    u.m.yaw = wrap_deg(d.yaw_deg);
    u.m.yaw2 = u.m.yaw;  // bkm1 t08 (MOVEMENT §3.5.3 item 3): the Walk's Initialise copies the orientation into Y2
    u.z = d.z;
    u.primary_locomotor = d.locomotor;  // S7 t06
    for (size_t k = 0; k < 3; ++k) u.tcur[k] = u.ttgt[k] = d.turret_rest[k];  // S8 t24 [port: spawn pose = rest]
    special_idle(u);
    if (d.locomotor == LocomotorKind::Fighter) {  // FIGHTER_FLYING §1.5: P, O (yaw wrap360), D = P, stored O = O
        u.fs.b.p = {d.pos.x, d.pos.y, d.z};
        u.fs.b.o.yaw = fighter_wrap360(d.yaw_deg);
        u.fs.dest = u.fs.b.p;
        u.fs.stored = u.fs.b.o;
    }
    const auto at = std::lower_bound(columns_.id.begin(), columns_.id.end(), d.id) - columns_.id.begin();
    columns_.id.insert(columns_.id.begin() + at, d.id);
    columns_.locomotor.insert(columns_.locomotor.begin() + at, d.locomotor);
    Unit* const it = &units_.insert(static_cast<size_t>(at), std::move(u));
    reindex_from(static_cast<size_t>(at));
    if (cfg_.mode == MoveMode::Land && it->d.team_container) {
        // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2.1): the team helper moves the new container (at its members' mean) by the
        // free-position search 0x440f90 [M: the mode and the container type's +0x1688 movement class; port: the ring
        // search of forced_spot with the container's class], so it can sit beside a blocked centroid.
        V2 spot;
        if (forced_spot(*it, it->m.pos, spot)) it->m.pos = spot;
    }
    if (cfg_.mode == MoveMode::Land) {
        it->prev_pos = it->m.pos;  // no displacement before the first frame
        const float r = tree_half(*it);
        const V2 p = it->m.pos;
        tree_.insert(static_cast<EntityHandle>(d.id), Aabb{{p.x - r, p.y - r, -1.0f}, {p.x + r, p.y + r, 1.0f}}, 1u);
    } else {
        park_space(*it, 0);
    }
    return true;
}

bool MovementSystem::remove_unit(ObjectId id) {
    // s78n review: a parked squad member removed for good (it died inside its garrison) gives up its team place.
    const size_t dropped = std::erase_if(parked_, [id](const LandTeamSlot& p) { return p.member == id; });
    std::erase_if(deploy_kept_, [id](const DeployKeep& k) { return k.id == id; });  // s78n t26.1 review
    const bool removed = remove_impl(id);
    // s78n t18 review: the record was a TEAM entry (a member suspended for a hero clash, or absent in a garrison - neither
    // is a steering member, so remove_impl did not rebuild): the entry list, the joint box and the container's radius
    // follow at once, as a load would rebuild them.
    if (dropped > 0) team_ix_rebuild();
    return removed;
}

bool MovementSystem::remove_impl(ObjectId id) {
    const int32_t i = find(id);
    if (i < 0) return false;
    if (cfg_.mode == MoveMode::Land) tree_.remove(static_cast<EntityHandle>(id));
    else space_.clear_track(id);
    fighter_removed(id);  // FIGHTER_FLYING: squadrons, cells, locks, targets naming it
    circled_removed(id);  // #266: flyers circling it stop circling (0x63b900 [H])
    const bool steering = units_[static_cast<size_t>(i)].anchor >= 0 || units_[static_cast<size_t>(i)].d.team_container;
    if (id >= 0 && static_cast<size_t>(id) < slot_by_id_.size()) slot_by_id_[static_cast<size_t>(id)] = -1;
    units_.erase(static_cast<size_t>(i));
    columns_.id.erase(columns_.id.begin() + i);
    columns_.locomotor.erase(columns_.locomotor.begin() + i);
    reindex_from(static_cast<size_t>(i));
    if (cfg_.mode == MoveMode::Land)
        for (Unit& m : units_)  // a removed container releases its members (set_land_team: land only)
            if (m.anchor == id) {
                m.anchor = -1;
                m.recovery = 0;
                m.start_delay = 0;
            }
    std::erase_if(parked_, [id](const LandTeamSlot& p) { return p.container == id; });  // s78n review: and its parked ones
    if (steering) team_ix_rebuild();
    return true;
}

std::vector<ObjectId> MovementSystem::unit_ids() const {
    std::vector<ObjectId> v;
    v.reserve(units_.size());
    for (const Unit& u : units_) v.push_back(u.d.id);
    return v;
}

float MovementSystem::speed_of(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u ? u->m.speed : 0.0f;
}

bool MovementSystem::has_goal_of(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    if (!u) return false;
    if (u->anchor >= 0)
        if (const Unit* k = unit_ptr(u->anchor)) return k->has_goal || u->recovery != 0;
    return u->has_goal;
}

UnitView MovementSystem::view(ObjectId id) const {
    UnitView v;
    const Unit* u = unit_ptr(id);
    if (!u) return v;
    v.id = id;
    v.pos = u->m.pos;
    v.z = u->z;
    v.yaw = u->m.yaw;
    v.yaw2 = u->m.yaw2;  // #94
    v.speed = u->m.speed;
    v.max_speed = loco_max_speed(*u);  // S10-int; the jetpack's Alternate_Max_Speed in its airborne kind
    v.has_goal = u->has_goal;
    v.steered = u->flight == Flight::Steered;
    v.arrived = u->arrived;
    v.failed = u->failed;
    v.pushed = u->pushed;  // a1k t03
    v.push_kind = u->push_kind;  // s78n t20
    v.push_flee = u->pushed && u->push_flee;
    v.form_id = u->form_id;
    v.atk_theta = u->atk_theta;  // s78n t25.2
    v.atk_rho = u->atk_rho;
    v.atk_form = u->atk_form;
    v.atk_target = u->atk_target;
    v.goal = u->goal;
    v.order_goal = order_goal(*u);
    if (u->anchor >= 0) {  // a steering member moves with its container's order (and while recovering)
        if (const Unit* k = unit_ptr(u->anchor)) {
            v.has_goal = k->has_goal || u->recovery != 0;
            v.arrived = k->arrived;
            v.failed = k->failed;
            v.goal = v.order_goal = k->goal;
        }
    }
    v.start_frame = u->start_frame;  // OI tactical
    v.formation_speed = u->formation_speed;
    v.cohesion_speed = u->cohesion_speed;  // [port] fleet cohesion
    v.cohesion_group = u->cohesion_group;  // [port] #157
    v.air_fit = u->air_fit;  // #649
    v.team_speed = u->team_cap;  // s78k t03
    v.team_coast = u->d.team_container && u->coast;  // s78n t18 review
    v.team_final_turn = u->d.team_container && u->fturn;
    v.arrival_turn = u->aturn != LocoState::None;  // s78l t02
    v.arrival_turn_ended = u->aturn_ended;
    v.form_rank = u->form_rank;
    v.coord_id = u->coord_id;
    v.near_end = u->near_end;
    v.end_z = u->m.end_z;
    v.trk_static = u->trk_static;
    v.jiggle = u->jiggle;
    v.locomotor = u->d.locomotor;  // §4.3-4.7
    v.secondary_locomotor = u->on_secondary;  // S7 t06
    v.loco_state = u->sm.state;
    v.walk_state = u->m.state;  // s78n t20
    v.anim = u->sm.anim.id;
    v.airborne = u->sm.airborne;
    attitude(id, v.roll, v.pitch);
    if (is_fighter(*u)) v.fighter_phase = u->fs.phase;
    v.deploy_state = u->deploy;  // S8 t11
    v.deploy_clip = u->dclip;
    v.walk_deployed = u->walk_deployed;  // s78n t26.1
    v.wt_clip = u->m.wt_clip;  // bkx1 t04
    v.wt_pos = u->m.wt_pos;
    v.wt_rate = u->m.wt_rate;
    v.turret_elevation = u->tcur[1];  // S8 t24
    v.turret_yaw = u->tcur[2];
    if (u->d.turret) {  // turret.hpp (-1 while not aiming)
        const bool dep = u->deploy == LocoState::WalkDeploying || u->deploy == LocoState::WalkDeployed;
        v.turret_aim = turret_aim_state(u->tcur, u->ttgt, u->taim, dep ? u->d.turret_deployed_extent : u->d.turret_extent);
    }
    return v;
}

bool MovementSystem::attitude(ObjectId id, float& roll_deg, float& pitch_deg) const {
    roll_deg = 0.0f;
    pitch_deg = 0.0f;
    const Unit* u = unit_ptr(id);
    if (!u) return false;
    if (is_fighter(*u)) {  // FIGHTER_FLYING §1.1
        roll_deg = fighter_wrap180(u->fs.b.o.roll);
        pitch_deg = fighter_wrap180(u->fs.b.o.pitch);
    } else {
        roll_deg = u->sm.lean;  // bike lean, flying roll and SimpleSpace bank (O +0x84)
        if (u->d.locomotor == LocomotorKind::Flying) pitch_deg = u->sm.pitch;  // flying pitch O +0x88 (§6.3)
        // trn1 t03 (MOVEMENT §3.6): a ground unit's terrain conform attitude (the bike lean adds to the roll)
        else if (!is_air(*u)) {
            pitch_deg = u->conform_pitch;
            roll_deg = u->conform_roll + u->sm.lean;
        }
    }
    return true;
}

std::span<const V2> MovementSystem::land_path(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    if (!u) return {};
    return u->m.path;
}

std::span<const SpaceWaypoint> MovementSystem::space_path(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    if (!u) return {};
    return u->wps;
}

uint32_t MovementSystem::mask_of(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u ? u->lp.mask : 0u;
}

void MovementSystem::update_tree(const Unit& u) {
    const float r = tree_half(u);
    tree_.update(static_cast<EntityHandle>(u.d.id),
                 Aabb{{u.m.pos.x - r, u.m.pos.y - r, -1.0f}, {u.m.pos.x + r, u.m.pos.y + r, 1.0f}});
}

// ---- s78n t18 (MOVEMENT §5.3.1 / §5.3.2): footprints and the layer-0x10 box query
V2 MovementSystem::foot_half(const Unit& u) const {
    if (u.d.team_container && u.team_boxed) return {u.team_box_hx, u.team_box_hy};
    // s78n t23 (MOVEMENT §5.3 "When the deployed pair is used", 0x371d20): the deployed pair only when its X is set (the Y
    // branch tests the X field too): X set with Y unset gives hy = 0
    if (deployed_extents(u) && u.d.hard_x_deployed > 0.0f) return {u.d.hard_x_deployed, std::max(u.d.hard_y_deployed, 0.0f)};
    if (u.d.hard_x > 0.0f || u.d.hard_y > 0.0f) return {std::max(u.d.hard_x, 0.0f), std::max(u.d.hard_y, 0.0f)};
    return {u.d.radius, u.d.radius};  // [port] no hard extents (the model-box fallback of 0x371be0 is not loaded)
}

bool MovementSystem::foot_boxed(const Unit& u) const {
    return (u.d.team_container && u.team_boxed) || u.d.hard_x > 0.0f || u.d.hard_y > 0.0f ||
           (deployed_extents(u) && u.d.hard_x_deployed > 0.0f);
}

V2 MovementSystem::collision_half(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u ? foot_half(*u) : V2{};
}

float MovementSystem::collision_half_width(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u ? half_width(*u) : 0.0f;
}

float MovementSystem::foot_radius(const Unit& u) const {
    if (foot_boxed(u)) {
        const V2 h = foot_half(u);
        return std::sqrt(h.x * h.x + h.y * h.y);
    }
    return u.d.radius;  // [port] no hard extents: the soft radius (as the push search took it)
}

FootRect MovementSystem::foot_of(const Unit& u) const { return foot_at(u, u.m.pos); }

FootRect MovementSystem::foot_at(const Unit& u, V2 p) const { return foot_at(u, p, u.m.yaw); }

FootRect MovementSystem::foot_at(const Unit& u, V2 p, float yaw) const {
    const V2 h = foot_half(u);
    return foot_boxed(u) ? foot_rect(p, yaw, h.x, h.y) : foot_circle(p, yaw, u.d.radius);  // [port] no hard extents: a circle
}

float MovementSystem::tree_half(const Unit& u) const { return std::max(std::max(foot_radius(u), u.d.radius), 1.0f); }

void MovementSystem::layer_box_query(V2 centre, float half, std::vector<uint32_t>& out) const {
    out.clear();
    // the tree holds every unit's box of at least its footprint radius (tree_half), so no layer object is missed
    const tactical::Aabb box{{centre.x - half, centre.y - half, -1.0f}, {centre.x + half, centre.y + half, 1.0f}};
    for (EntityHandle h : tree_.query_aabb(box, QueryFilter{}, qctx_)) {
        const int32_t ci = find(static_cast<ObjectId>(h));
        if (ci < 0) continue;
        const Unit& o = units_[static_cast<size_t>(ci)];
        if (!land_layer_object(o)) continue;
        const float r = foot_radius(o);
        if (std::fabs(o.m.pos.x - centre.x) < half + r && std::fabs(o.m.pos.y - centre.y) < half + r)
            out.push_back(static_cast<uint32_t>(ci));
    }
    std::sort(out.begin(), out.end());
}

void MovementSystem::park_space(Unit& u, uint32_t frame) {
    if (u.d.special_submit) {  // #1242: the stop / idle submit 0x53acf0 drops the record (0x539470)
        space_.clear_track(u.d.id);
        return;
    }
    SpaceWaypoint w;
    w.pos = u.m.pos;
    w.heading = u.turning ? u.turn_to : u.m.yaw;  // it lies as it will after its turn in place
    space_.set_track_point(u.d.id, u.d.space_layer, path_hull(u), frame, w);
}

// ---------------------------------------------------------------- tick
void MovementSystem::tick(uint32_t frame, SimRng& rng, const ParallelFor& pf) {
    const uint32_t interval = cfg_.constants.dynamic_land_quota_reset_interval;
    if (interval < 2 || frame % interval == 0) planning_.land_quota_used = 0;
    crush_.clear();
    push_kills_.clear();  // s78n t20 batch 1
    formation_attacks_.clear();  // mov1 t06
    deploy_pose_.clear();  // s78n t26.1 review
    despawned_.clear();
    fevents_.clear();
    tevents_.clear();  // the host takes them right after the tick (TacticalBattle::play_turn_clip_events)
    for (Unit& u : units_) {  // arrival_turn_ended reports this tick's ends (and drops since the last tick)
        u.aturn_ended = u.aturn_end_pending;
        u.aturn_end_pending = false;
    }
    if (!deferred_compose_) coordinator_update(frame, frame, rng);  // a host without its own step-10 call
    if (cfg_.mode == MoveMode::Land) tick_land(frame, rng, pf);  // jiggle draws (see header)
    else {
        fform_tick(frame, rng);  // the fighter formations' step (plan, arrival, 0x4192b0, 0x410a60)
        tick_space(frame, pf);
        if (cfg_.constants.should_use_space_idle_movement) idle_drift_pass(frame, rng);  // #714 (FoC: off)
    }
}

void MovementSystem::idle_drift_pass(uint32_t frame, SimRng& rng) {
    // #714 (0x420a40, MCX4_T11_T12_RE_ANSWERS B4): retail's one-block space formation whose lead is idle; [port] the
    // port's space ships move without formation objects, so each arrived, idle non-fighter ship with a locomotor is its
    // own one-ship formation. The wait's draw is taken when the ship turns idle; the drift is a move of its own (no
    // composition, as a formation's own re-path), and any other move cancels the wait.
    const MovementConstants& k = cfg_.constants;
    const float f = k.idle_movement_frames;
    constexpr float kInset = 300.0f;  // the drift point stays this far inside the map box
    const auto inset = [](float v, float lo, float hi) {  // a box narrower than 2 x kInset: its centre
        return lo + kInset <= hi - kInset ? std::clamp(v, lo + kInset, hi - kInset) : 0.5f * (lo + hi);
    };
    for (Unit& u : units_) {
        if (is_fighter(u) || u.hidden || !(u.lp.max_speed > 0.0f)) continue;
        const bool idle = u.arrived && !u.has_goal && !u.following && !u.turning;
        if (!idle) continue;
        u.idle_drift = false;  // a drift that arrived is over
        if (u.idle_due < 0) {
            u.idle_due = static_cast<int32_t>(frame) + static_cast<int32_t>(f + rng.range_float(0.0f, f / 2.0f) + 0.5f);
            continue;
        }
        if (static_cast<int32_t>(frame) < u.idle_due) continue;
        V2 dest = u.m.pos + dir_from_deg(u.m.yaw) * f;
        if (space_.has_box()) {
            dest.x = inset(dest.x, space_.box_min().x, space_.box_max().x);
            dest.y = inset(dest.y, space_.box_min().y, space_.box_max().y);
        }
        MoveOrder mo;
        mo.units = {u.d.id};
        mo.destination = dest;
        const ObjectId id = u.d.id;
        const bool internal_before = fform_internal_;
        fform_internal_ = true;  // a formation's own move: no new coordinator, no fighter formation, the wait kept
        move(mo, rng, frame);
        fform_internal_ = internal_before;
        if (Unit* w = unit_ptr(id)) {
            w->idle_due = -1;
            w->idle_drift = w->has_goal;
        }
    }
}

bool MovementSystem::set_owner(ObjectId id, int32_t owner) {
    Unit* u = unit_ptr(id);
    if (!u) return false;
    u->d.owner = owner;
    return true;
}

}  // namespace alamo::tactical::movement
