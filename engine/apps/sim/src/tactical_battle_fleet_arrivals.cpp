#include "alamo/tactical/combat/combat_system.hpp"
#include "tactical_battle_host_internal.hpp"
#include "tactical_battle_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

// cu8l t03 (CU8K_T03_T08_T09_RE §1.3): the cull-box half extents. [M] The type's model bounds (Space_Model_Name, else the
// other models) x Scale_Factor in the object's frame - hx along the facing (the model's -Y nose), hy across it; [port]
// without model data the movement radius both ways.
mv::fleet::HalfBox TacticalBattle::fleet_box(uint32_t type) const {
    mv::fleet::HalfBox b;
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return b;
    const float sf = types.scale_factor(type);
    if (const BattleCatalog::ModelInfo* mi = catalog_->model_info(type, true, true); mi && mi->has_bounds) {
        b.hx = 0.5f * (mi->max[1] - mi->min[1]) * sf;
        b.hy = 0.5f * (mi->max[0] - mi->min[0]) * sf;
        return b;
    }
    const mv::UnitDesc d = mv::unit_desc_from_type(types, type);
    b.hx = b.hy = d.radius;
    return b;
}

// Squadron_Offsets (type +0x998): one local (x, y, z) per member in team order.
std::vector<mv::F3> bo3split::squadron_offsets(const objects::GameObjectTypes& types, uint32_t type) {
    std::vector<mv::F3> out;
    if (type >= types.size()) return out;
    const auto tokens = types.get(type, objects::tags::Squadron_Offsets);
    const auto value = [&](size_t i) {
        return static_cast<float>(std::strtod(std::string(ascii_trim(tokens[i])).c_str(), nullptr));
    };
    for (size_t i = 0; i + 1 < tokens.size(); i += 3)
        out.push_back({value(i), value(i + 1), i + 2 < tokens.size() ? value(i + 2) : 0.0f});
    return out;
}

std::vector<mv::V2> TacticalBattle::fleet_offsets(uint32_t type) const {
    std::vector<mv::V2> out;
    for (const mv::F3 offset : squadron_offsets(catalog_->types(), type)) out.push_back({offset.x, offset.y});
    return out;
}

// cu8l t03 (CU8K_T03_T08_T09_RE §1.2 - §1.8, §4 items 2 / 3): per anchor (the side's markers in order) its group's
// registered objects in registration order - team members skipped, a container classed by its first member - laid out by
// mv::fleet::place_group; then per placed object in placement order: orientation := the marker's, teleport to the new
// position (own z), leave its coordinator and adopt (one int(1, FPS) when the predicate admits it: mv_adopt with leave),
// and a TEAM container's members to container + Rot(yaw) . offset with the marker's orientation (no draw).
void TacticalBattle::bt_fleet_placement(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg,
                                        const std::vector<size_t>& markers) {
    objects::ObjectStore& st = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    for (size_t a = 0; a < markers.size(); ++a) {
        const MapMarker& mk = bt_.markers[markers[a]];
        std::vector<mv::fleet::FleetObject> objs;
        std::vector<FleetEntry> refs;
        std::vector<std::vector<uint32_t>> members;  // per object: the live members (units_ indices), member order
        for (const FleetEntry& e : reg) {
            if (e.group != a) continue;
            mv::fleet::FleetObject o;
            std::vector<uint32_t> mem;
            if (e.unit != 0xFFFFFFFFu) {
                const Unit& u = units_[e.unit];
                if (u.container != 0xFFFFFFFFu || !u.alive || !st.alive(u.h)) continue;  // 0x39b1a0: team members skipped
                o.ship_class = types.get(u.type, objects::tags::Ship_Class);
                o.box = fleet_box(u.type);
            } else {
                const Container& ct = teams_.containers[e.container];
                if (ct.removed || !st.alive(ct.h)) continue;
                for (uint32_t k = 0; k < units_.size(); ++k)
                    if (units_[k].container == e.container && units_[k].alive && st.alive(units_[k].h)) mem.push_back(k);
                if (mem.empty()) continue;
                o.team = true;
                o.ship_class = types.get(units_[mem.front()].type, objects::tags::Ship_Class);  // 0x4ec820: the first member's
                for (const uint32_t k : mem) o.members.push_back(fleet_box(units_[k].type));
                o.offsets_team = fleet_offsets(ct.type);          // team +0x50: Create_Team_Type, else the company type
                o.offsets_company = fleet_offsets(ct.squad_type); // team +0x58: the company type
                o.units_team = ct.type < types.size() ? static_cast<uint32_t>(types.get(ct.type, objects::tags::Squadron_Units).size()) : 0u;
                o.units_company =
                    ct.squad_type < types.size() ? static_cast<uint32_t>(types.get(ct.squad_type, objects::tags::Squadron_Units).size()) : 0u;
            }
            objs.push_back(std::move(o));
            refs.push_back(e);
            members.push_back(std::move(mem));
        }
        if (objs.empty()) continue;
        Vec3 face = mk.facing;
        if (face.x == 0.0f && face.y == 0.0f) face = Vec3{1.0f, 0.0f, 0.0f};
        const float yaw = mv::norm_deg(mv::heading_deg(mv::V2{face.x, face.y}));  // the anchor's yaw (+0x8c) [M: 0..360]
        const std::vector<mv::fleet::Placed> placed = mv::fleet::place_group(objs, mv::V2{mk.pos.x, mk.pos.y}, yaw);
        for (const mv::fleet::Placed& p : placed) {
            const FleetEntry& e = refs[p.index];
            if (e.unit != 0xFFFFFFFFu) {
                const Unit& u = units_[e.unit];
                const Vec3 at{p.pos.x, p.pos.y, st.position(u.h).z};
                (void)teleport(mode, u.id, at, face);
                ++stats_.fleet_placed;
                if (mv_adopt(mode, u.h, rng, true)) ++stats_.fleet_adopts;
                continue;
            }
            const Container& ct = teams_.containers[e.container];
            st.set_position(ct.h, Vec3{p.pos.x, p.pos.y, st.position(ct.h).z});
            st.set_facing(ct.h, face);
            ++stats_.fleet_placed;
            if (mv_adopt(mode, ct.h, rng, true)) ++stats_.fleet_adopts;
            const std::vector<uint32_t>& mem = members[p.index];
            for (size_t j = 0; j < mem.size() && j < p.members.size(); ++j) {
                const Unit& m = units_[mem[j]];
                (void)teleport(mode, m.id, Vec3{p.members[j].x, p.members[j].y, st.position(m.h).z}, face);
            }
        }
        bt_.used = true;
    }
}

// cu8l t03 (CU8K_T03_T08_T09_RE §1.9, §4 items 4 / 5): after every group is placed, per registration entry in registration
// order (placed or not), the object's LOCOMOTOR vf82(0): TeamLocomotor 0x62f800 (a TEAM container) leaves its coordinator
// and takes the movement lock - the first +1 splits and adopts: one int(1, FPS) - and calls every member's vf82 (Fighter
// 0x5cb020 / SimpleSpace: the hyperspace arrival, no draw); SimpleSpace 0x6251d0 (a ship) leaves its coordinator and
// starts the arrival (state 5, lock +1 [port: from here]), no draw; Fighter 0x5cb020: the arrival, no lock, no draw;
// Starship / Fleet / plain: nothing. The arrivals then run in arrival_service.
void TacticalBattle::bt_fleet_arrival(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg) {
    const objects::ObjectStore& st = mode.primary();
    auto token_is = [this](uint32_t type, std::string_view want) { return ascii_iequals(mv_locomotor_token(type), want); };
    auto has_rec = [this](objects::ObjectId id, uint32_t container) {
        return std::any_of(deployment_.arrivals.begin(), deployment_.arrivals.end(),
                           [&](const ArrivalRec& r) { return r.id == id && r.container == container; });
    };
    // A unit's vf82(0): SimpleSpace / Fighter start the arrival; a ship outside a team composes at its finish.
    auto arrive = [&](const Unit& u) {
        if (!u.alive || u.retreated || !st.alive(u.h)) return;
        const bool ship = token_is(u.type, "SIMPLE_SPACE_LOCOMOTOR");
        if (!ship && !token_is(u.type, "FIGHTER_LOCOMOTOR")) return;
        if (ship && movement_ && u.movable) (void)movement_->stop_and_leave(u.id);  // suspend, leave the coordinator
        if (has_rec(u.id, 0xFFFFFFFFu)) return;
        ArrivalRec r;
        r.id = u.id;
        r.timer = ArrivalRec::kState5;
        r.composes = ship && u.container == 0xFFFFFFFFu;
        deployment_.arrivals.push_back(r);
        ++stats_.fleet_arrivals;
    };
    for (const FleetEntry& e : reg) {
        if (e.unit != 0xFFFFFFFFu) {
            arrive(units_[e.unit]);
            continue;
        }
        const Container& ct = teams_.containers[e.container];
        if (ct.removed || !st.alive(ct.h) || !token_is(static_cast<uint32_t>(st.type(ct.h)), "TEAM_LOCOMOTOR")) continue;
        // 0x62f800: leave; lock 0 -> 1 (0x3a8e50): split from any formation and adopt (the container is outside the
        // movement system: one draw when the predicate admits it).
        if (mv_adopt(mode, ct.h, rng, true)) ++stats_.fleet_lock_adopts;
        if (!has_rec(ct.id, e.container)) {
            ArrivalRec r;
            r.id = ct.id;
            r.container = e.container;
            r.composes = true;
            deployment_.arrivals.push_back(r);
        }
        for (const Unit& m : units_)
            if (m.container == e.container) arrive(m);
    }
    // Serviced in object order (ascending id): units first, then the containers.
    std::stable_sort(deployment_.arrivals.begin(), deployment_.arrivals.end(), [](const ArrivalRec& x, const ArrivalRec& y) {
        const bool cx = x.container != 0xFFFFFFFFu, cy = y.container != 0xFFFFFFFFu;
        return cx != cy ? !cx : x.id < y.id;
    });
}

namespace {
auto find_unit_arrival(std::vector<ReinforcementArrival>& arrivals, objects::ObjectId id) {
    return std::find_if(arrivals.begin(), arrivals.end(), [id](const ReinforcementArrival& r) {
        return r.id == id && r.container == 0xFFFFFFFFu;
    });
}

void release_arrival_shield(tc::CombatSystem* combat, const ReinforcementArrival& r) {
    if (r.hide35 && r.timer < 35 && combat && combat->has_unit(r.id))
        combat->set_flag(r.id, tc::kUnitInvulnerable, false);
}
}  // namespace

// 0x574b90: restore the destination synchronously and queue the reinforcement signal.
// Before the first fleet service the ship is still at the placed destination.
bool TacticalBattle::cancel_hyperspace(TacticalMode& mode, objects::ObjectId id) {
    if (finished_ || !space_ || l1_.jumps.departing(id)) return false;
    auto& arrivals = deployment_.arrivals;
    const auto it = find_unit_arrival(arrivals, id);
    if (it == arrivals.end()) return false;
    const Unit* u = unit_by_id(id);
    const auto& st = mode.primary();
    if (!u || !u->alive || u->retreated || !st.alive(u->h)) return false;
    const ArrivalRec r = *it;
    arrivals.erase(it);
    if (r.started) (void)teleport(mode, id, r.target, st.facing(u->h));
    release_arrival_shield(combat_.get(), r);
    if (r.reinforce >= 0 && std::none_of(arrivals.begin(), arrivals.end(), [&](const ArrivalRec& other) {
            return other.reinforce == r.reinforce;
        }))
        deployment_.cancelled_reinforcements.push_back(static_cast<uint32_t>(r.reinforce));
    return true;
}

bool TacticalBattle::cinematic_arrival(objects::ObjectId id) const {
    return std::any_of(deployment_.arrivals.begin(), deployment_.arrivals.end(),
                       [id](const ArrivalRec& r) { return r.id == id && r.cinematic; });
}

// State 0x2c starts at the current transform. TR Multilayer explicitly cancels and teleports first.
bool TacticalBattle::cinematic_hyperspace_in(TacticalMode& mode, objects::ObjectId id, int32_t delay) {
    if (finished_ || !space_ || l1_.jumps.departing(id)) return false;
    const Unit* u = unit_by_id(id);
    if (!u || !u->alive || u->retreated || !u->movable || !mode.primary().alive(u->h) ||
        !catalog_->types().get(u->type, objects::tags::Hyperspace)) return false;
    const std::string_view loco = mv_locomotor_token(u->type);
    const bool ship = ascii_iequals(loco, "SIMPLE_SPACE_LOCOMOTOR");
    if (!ship && !ascii_iequals(loco, "FIGHTER_LOCOMOTOR")) return false;
    if (movement_) (void)movement_->stop_and_leave(id);
    auto& arrivals = deployment_.arrivals;
    auto it = find_unit_arrival(arrivals, id);
    if (it == arrivals.end()) {
        it = arrivals.emplace(arrivals.end());
        it->id = id;
        it->composes = ship && u->container == 0xFFFFFFFFu;
    }
    // An entry requested without a prior cancel reuses its waiter, but drops the ordinary hide and shield.
    release_arrival_shield(combat_.get(), *it);
    it->hide35 = false;
    it->reveal_suspended = false;
    it->cinematic = true;
    it->timer = 25 - std::max(0, delay);
    it->start([&] { arrival_start(mode, *it); });
    return true;
}

bool TacticalBattle::arrival_locked(objects::ObjectId key) const {
    for (const ArrivalRec& r : deployment_.arrivals)
        if (r.id == key && (r.container != 0xFFFFFFFFu || r.composes)) return true;
    return false;
}

// the arrival timers (L1_S4_REMAINING §3.4 "Hyperspace in", CU8K_T03_T08_T09_RE §1.9 "What follows") and, #1171, the
// motion (docs/re/HYPERSPACE_IN.md [H]). [port] f (the camera's distance to the arrival line between the min / max of all
// arrivals, a presentation input) is 0.5, the value for equal distances. The hyperspace hold (P9 = 2) freezes the timers
// after the first frame's draw (0x626c80: it returns before the + 1). A ship outside a team finishes with a new coordinator holding where it is (hold_from_birth: one space
// composition at this tick's step 10; [port] an order the unit took meanwhile keeps running); a squadron container once
// none of its members' records is left (finished or gone): the same for its live members (one composition).
void TacticalBattle::arrival_service(TacticalMode& mode, SimRng& rng) {
    // Unit scripts may cancel before the tick clears last frame's events. Deliver once, after the clear.
    for (uint32_t participant : deployment_.cancelled_reinforcements) space_reinforce_arrived(participant);
    deployment_.cancelled_reinforcements.clear();
    if (deployment_.arrivals.empty()) return;
    const objects::ObjectStore& st = mode.primary();
    const bool held = arrival_held();
    std::vector<ArrivalRec> keep;
    keep.reserve(deployment_.arrivals.size());
    std::vector<objects::ObjectId> one;
    std::vector<uint32_t> finished;  // reinforcement participants whose unit finished its arrival this tick
    for (ArrivalRec& r : deployment_.arrivals) {
        if (r.container != 0xFFFFFFFFu) {
            keep.push_back(r);
            continue;
        }
        const Unit* u = unit_by_id(r.id);
        if (!u || !u->alive || u->retreated || !st.alive(u->h)) {
            if (r.hide35 && combat_ && combat_->has_unit(r.id)) combat_->set_flag(r.id, tc::kUnitInvulnerable, false);
            if (r.reinforce >= 0) finished.push_back(static_cast<uint32_t>(r.reinforce));
            continue;
        }
        const auto step = r.advance(held, [&] { return rng.range_int(1, 4); }, [&] { arrival_start(mode, r); });
        if (step == ArrivalRec::Step::Wait) {
            keep.push_back(r);
            continue;
        }
        if (step == ArrivalRec::Step::Finish) {
            // 0x624dc0: on the target, shown, invulnerability cleared, then the new coordinator.
            if (r.hide35 && combat_ && combat_->has_unit(r.id)) combat_->set_flag(r.id, tc::kUnitInvulnerable, false);
            (void)teleport(mode, r.id, r.target, st.facing(u->h));
            if (r.composes && movement_ && u->movable) {
                one.assign(1, r.id);
                if (movement_->hold_from_birth(one)) ++stats_.fleet_arrival_ends;
            }
            if (r.reinforce >= 0) finished.push_back(static_cast<uint32_t>(r.reinforce));
            continue;
        }
        // #1547 (docs/re/HYPERSPACE_IN.md, 0x626c80 [H]): at frame 35 a SimpleSpace reinforcement drops out of
        // hyperspace and clears its arrival INVULNERABLE flag (effect 0x4b).
        if (r.timer == 35 && r.hide35 && combat_ && combat_->has_unit(u->id))
            combat_->set_flag(u->id, tc::kUnitInvulnerable, false);
        // 0x6269f0: cinematics and fighters sound at 45. Ordinary SimpleSpace uses 35.
        const bool late_sound = r.cinematic || ascii_iequals(mv_locomotor_token(u->type), "FIGHTER_LOCOMOTOR");
        const int32_t sfx_frame = late_sound ? 45 : 35;
        if (r.timer == sfx_frame)
            records_.hyperspace_sfx_.push_back({HyperspaceSfx::Kind::Arrive, u->id, u->type, st.owner(u->h), st.position(u->h)});
        // #1171: position += dir x speed[timer] (0x14049d400; 0 below 25).
        if (const float v = hyperspace_in_speed(r.timer); v > 0.0f) {
            const Vec3 p = st.position(u->h);
            (void)teleport(mode, r.id, Vec3{p.x + r.dir.x * v, p.y + r.dir.y * v, p.z + r.dir.z * v}, st.facing(u->h));
        }
        keep.push_back(r);
    }
    deployment_.arrivals.swap(keep);
    keep.clear();
    for (const uint32_t p : finished) space_reinforce_arrived(p);
    for (const ArrivalRec& r : deployment_.arrivals) {
        if (r.container == 0xFFFFFFFFu) {
            keep.push_back(r);
            continue;
        }
        bool waiting = false, any = false;
        std::vector<objects::ObjectId> live;
        for (const Unit& m : units_) {
            if (m.container != r.container || !m.alive || m.retreated) continue;
            any = true;
            if (m.movable) live.push_back(m.id);
            for (const ArrivalRec& x : deployment_.arrivals)
                waiting = waiting || (x.container == 0xFFFFFFFFu && x.id == m.id);
        }
        if (waiting) {
            keep.push_back(r);
            continue;
        }
        if (any && movement_ && !live.empty() && movement_->hold_from_birth(live)) ++stats_.fleet_arrival_ends;  // 0x630390: lock -1, new coordinator
    }
    deployment_.arrivals.swap(keep);
}

// aitac t05 (AI_TACTICAL §7.4.1 [H]): a space reinforcement (0x2bf2d0) calls the new unit's locomotor vf82(1): the
// hyperspace arrival from state 4 with the timer at 0 (no draw, unlike the start fleet's vf82(0)); the ship leaves its
// coordinator (movement-locked) until the finish at the 150th update gives it a new one holding its position, and the
// finish raises signal 0x19 for the AI's reinforce block (a squadron: from its container after the last fighter).
// The 0x19 record names every unit of the participant once none of its arrivals is left (LandingUnload with no landing object).
void TacticalBattle::space_reinforce_arrivals(TacticalMode& mode, size_t first, uint32_t participant) {
    bool any = false;
    std::vector<uint32_t> seen_containers;
    for (size_t k = first; k < units_.size(); ++k) {
        const Unit& u = units_[k];
        const std::string_view loco = mv_locomotor_token(u.type);
        const bool ship = ascii_iequals(loco, "SIMPLE_SPACE_LOCOMOTOR");
        if (!ship && !ascii_iequals(loco, "FIGHTER_LOCOMOTOR")) continue;
        if (ship && movement_ && u.movable) (void)movement_->stop_and_leave(u.id);
        // #1547 (docs/re/HYPERSPACE_IN.md, 0x6251d0 [H]): SimpleSpace reinforcement starts INVULNERABLE until timer 35.
        if (ship && combat_ && combat_->has_unit(u.id)) combat_->set_flag(u.id, tc::kUnitInvulnerable, true);
        if (u.container != 0xFFFFFFFFu && u.container < teams_.containers.size() &&
            std::find(seen_containers.begin(), seen_containers.end(), u.container) == seen_containers.end()) {
            seen_containers.push_back(u.container);
            ArrivalRec cr;
            cr.id = teams_.containers[u.container].id;
            cr.container = u.container;
            cr.composes = true;
            deployment_.arrivals.push_back(cr);
        }
        ArrivalRec r;
        r.id = u.id;
        r.timer = 0;
        r.composes = ship && u.container == 0xFFFFFFFFu;
        r.reinforce = static_cast<int32_t>(participant);
        r.hide35 = ship;  // vf82(1) +0x2b2 (SimpleSpace); a fighter's 0x6269f0 has no such branch
        r.start([&] { arrival_start(mode, r); });  // vf82(1): at once
        deployment_.arrivals.push_back(r);
        any = true;
    }
    if (!any) {  // nothing arrives through the state machine: the arrival SFX and 0x19 record at once
        const objects::ObjectStore& st = mode.primary();
        for (size_t k = first; k < units_.size(); ++k) {
            const Unit& u = units_[k];
            if (st.alive(u.h))
                records_.hyperspace_sfx_.push_back({HyperspaceSfx::Kind::Arrive, u.id, u.type, st.owner(u.h), st.position(u.h)});
        }
        space_reinforce_arrived(participant);
    }
}

// #1171 (0x49b680 [H]): 0 to frame 24, 750 to 34, 750 - 741.875 ease(i / 10) to 44, 8.125 to 119, then
// 8.125 - 8.125 ease(i / 30) to 149; ease(x) = 4/3 x to 0.5, else 2/3 + (x - x^2 / 2 - 0.375) 8/3. float as retail.
namespace {
struct HyperspaceInTable {
    float speed[150] = {};
    float distance = 0.0f;
    HyperspaceInTable() {
        auto ease = [](float x) {
            if (x > 0.5f) return 0.6666667f + ((((x - (x * x) / 2.0f) - 0.5f) + 0.125f) * 1.3333334f) / 0.5f;
            return x * 1.3333334f;
        };
        for (int i = 25; i < 35; ++i) speed[i] = 750.0f;
        float s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
        for (int i = 1; i <= 10; ++i) s1 += speed[34 + i] = 750.0f - ease(static_cast<float>(i) / 10.0f) * 741.875f;
        for (int i = 45; i < 120; ++i) s2 += speed[i] = 8.125f;
        for (int i = 1; i <= 30; ++i) s3 += speed[119 + i] = 8.125f - ease(static_cast<float>(i) / 30.0f) * 8.125f;
        distance = s1 + 7500.0f + s2 + s3;
    }
};
const HyperspaceInTable& hyperspace_in_table() {
    static const HyperspaceInTable t;
    return t;
}
}  // namespace

float TacticalBattle::hyperspace_in_speed(int32_t timer) {
    return timer >= 0 && timer < 150 ? hyperspace_in_table().speed[timer] : 0.0f;
}

float TacticalBattle::hyperspace_in_distance() { return hyperspace_in_table().distance; }

// #1171 (vf82(1) 0x6251d0 / state 5 0x627590, vf 0x2a0 0x42c1c0 [H]): target = where the ship is, dir = (1, 0, 0) turned
// by its yaw, the ship moved to target - D dir.
void TacticalBattle::arrival_start(TacticalMode& mode, ArrivalRec& r) {
    const objects::ObjectStore& st = mode.primary();
    const Unit* u = unit_by_id(r.id);
    if (!u || !st.alive(u->h)) return;
    const Vec3 f = st.facing(u->h);
    const Vec3 p = st.position(u->h);
    const float len = dmath::sqrt(f.x * f.x + f.y * f.y);
    r.target = p;
    r.dir = len > 0.0f ? Vec3{f.x / len, f.y / len, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    const float d = hyperspace_in_distance();
    (void)teleport(mode, r.id, Vec3{p.x - d * r.dir.x, p.y - d * r.dir.y, p.z - d * r.dir.z}, f);
}

bool TacticalBattle::arrival_hidden(objects::ObjectId id) const {
    if (!space_) return false;
    for (const ArrivalRec& r : deployment_.arrivals) {
        if (r.container != 0xFFFFFFFFu || r.id != id) continue;
        if (!r.started || r.timer < 25 || (!r.cinematic && arrival_held())) return true;
        if (r.hide35) return r.timer < 35;
        if (!l1_.battle_mode()) return false;
        const objects::ObjectStore& st = l1_.battle_mode()->primary();
        const objects::ObjectHandle h = st.find(id);
        if (!st.alive(h)) return false;
        const Vec3 p = st.position(h);
        const float dx = p.x - r.target.x, dy = p.y - r.target.y, dz = p.z - r.target.z;
        return dx * dx + dy * dy + dz * dz >= 7000.0f * 7000.0f;
    }
    return false;
}

bool TacticalBattle::arrival_reveal_suspended(objects::ObjectId id) const {
    for (const ArrivalRec& r : deployment_.arrivals)
        if (r.id == id) return r.reveal_suspended;
    return false;
}

void TacticalBattle::space_reinforce_arrived(uint32_t participant) {
    for (const ArrivalRec& r : deployment_.arrivals)
        if (r.reinforce == static_cast<int32_t>(participant)) return;
    if (participant >= parts_.size()) return;
    const Participant& p = parts_[participant];
    LandingUnload rec;
    rec.galactic_id = p.galactic_id;
    rec.owner = p.owner;
    rec.carried_type = p.type;
    for (const Unit& u : units_)
        if (u.participant == participant && u.alive && !u.retreated) rec.units.push_back(u.id);
    records_.landings_unloaded_.push_back(std::move(rec));
}

}  // namespace alamo::sim
