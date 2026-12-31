#include "tactical_ai_impl.hpp"

#include <format>

#include "alamo/core/visual_log.hpp"

namespace alamo::ai::tactical {

namespace {
constexpr uint32_t kNoWireObject = 0x3FFFFFu;        // commands::kNoObject

// EnumConversionClass<HardPointType> (TACTICAL_COMBAT §2.4, refixf t06 [H]): the short names only, value = index; 11 has
// no name. Lookups trim and upper-case the token (case-insensitive); a HARD_POINT_* token does not resolve.
const char* kHardPointTypeNames[] = {
    "ENGINE",         "SHIELD_GENERATOR", "GRAVITY_WELL",      "FIGHTER_BAY",        "TRACTOR_BEAM",
    "WEAPON_LASER",   "WEAPON_MISSILE",   "WEAPON_TORPEDO",    "WEAPON_ION_CANNON",  "WEAPON_MASS_DRIVER",
    "WEAPON_SPECIAL", "",                 "DUMMY_ART",
};

void put_u32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

// a threat tolerance as the Lua MoveTo order's argument word (float bits; BattleAi reads 0 as "no threshold", so a
// tolerance of +0.0 is sent as the smallest positive float [port]) and its decision-log suffix.
uint32_t threat_bits(float t) { return t == 0.0f ? 1u : std::bit_cast<uint32_t>(t); }
std::string threat_text(float t) {
    char b[48];
    std::snprintf(b, sizeof b, " threat %g", static_cast<double>(t));
    return b;
}

}  // namespace

std::optional<cmd::EventData> tf_group_order_event(uint32_t subtype, std::span<const uint32_t> units, int32_t target, float x, float y,
                                                   float z, uint32_t arg) {
    if (units.size() > kTfGroupOrderMaxUnits) return std::nullopt;  // #143: refused, never cut
    const Vec3f p{x, y, z};
    cmd::EventData ev(cmd::EventType::PortExtension);
    ev.set("subtype", subtype);
    const size_t n = units.size();
    std::vector<uint8_t> b(lua::kLuaOrderPayloadBytes + 4 * (n > 0 ? n - 1 : 0), 0);
    put_u32(b.data() + 0, n > 0 ? units[0] : kNoWireObject);
    put_u32(b.data() + 4, target < 0 ? kNoWireObject : static_cast<uint32_t>(target));
    put_u32(b.data() + 8, std::bit_cast<uint32_t>(p.x));
    put_u32(b.data() + 12, std::bit_cast<uint32_t>(p.y));
    put_u32(b.data() + 16, std::bit_cast<uint32_t>(p.z));
    put_u32(b.data() + 20, arg);
    for (size_t i = 1; i < n; ++i) put_u32(b.data() + lua::kLuaOrderPayloadBytes + 4 * (i - 1), units[i]);
    ev.set_bytes("data", std::span<const uint8_t>(b.data(), b.size()));
    return ev;
}

// ================================================================ mcx6 t06: attack positioning, Release_Reinforcements
// legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning and Release_Reinforcements (mcx6 Q11)".

// 0x6eaa80 after the binding's checks: the task force's unit list in list order; each object with UNIT_AI gets the flag
// (0x4f6450, data pack +0x38). Land Add_Force / removal never touch it, so a later member does not get it and a released
// one keeps it. [port] A space world never sets it (the space binding is retail's no-op 0x17d070), so the clear of the
// space Add_Force / removal (0x6e4e30 / 0x6e8aa0) has nothing to clear and is not modelled. Retail does not null-check a
// list entry's object; the port skips one that is gone.
void TacticalAiWorld::Impl::tf_enable_attack_positioning(int32_t tf, bool on) {
    TfRec* t = tf_rec(tf);
    if (!t) return;
    for (const ObjectHandle u : t->units) {
        if (!store.alive(u)) continue;
        const int32_t id = id_of(u);
        const PerceptionObject* o = object(id);
        if (!o || !o->has_unit_ai) continue;
        auto it = attack_pos.find(id);
        if (it == attack_pos.end()) {
            if (!on) continue;  // the constructor's values already (flag 0)
            AttackPositioning rec;
            const TacticalAiObject* f = fact(id);
            rec.next = f ? f->attack_position_stamp : 0;  // +0x34 as the host drew it at creation
            it = attack_pos.emplace(id, rec).first;
        }
        it->second.flag = on;
    }
    decide(t->player, [&] { return "tf " + t->name + (on ? " attack positioning on" : " attack positioning off"); });
}

// 0x6e8a70 -> 0x6c24e0(PP): PP = the task force's plan's goal's PotentialPlan; only an accepted (PP +0x100, `reserved`)
// tactical PP acts. Every reinforcement-pool slot that holds this PP is freed (free store vf +0xf0, store +0x88); the PP's
// picks (+0x120) stay. The next Commit takes back the slots still free (reserve_pp), so another plan's solve can take
// them only in between. Arguments ignored, nothing returned.
void TacticalAiWorld::Impl::tf_release_reinforcements(int32_t tf) {
    const TfRec* t = tf_rec(tf);
    if (!t) return;
    const auto pi = plans.find(t->plan);
    if (pi == plans.end() || pi->second.pp < 0) return;
    const int32_t handle = pi->second.pp;
    const auto it = pps.find(handle);
    if (it == pps.end() || !it->second.reserved) return;
    std::vector<int32_t>& lr = it->second.lua_released;
    uint32_t n = 0;
    for (auto r = pool_reserved.begin(); r != pool_reserved.end();) {
        if (r->second != handle) {
            ++r;
            continue;
        }
        if (!std::binary_search(lr.begin(), lr.end(), r->first)) lr.insert(std::upper_bound(lr.begin(), lr.end(), r->first), r->first);
        r = pool_reserved.erase(r);
        ++n;
    }
    decide(t->player, [&] { return "tf " + t->name + " release reinforcements: pp " + std::to_string(handle) + " frees " + std::to_string(n) +
                          " pool slot(s)"; });
}

namespace {
constexpr uint32_t kAttackPositionFrames = 150;  // 0x4f6470: +0x34 := now + 150 (5 s at 30 fps) [H]
constexpr float kAttackPositionPullStep = 30.0f;  // 0x4f48a0: 30 units per step [M]
// limit: guard pull-back walk steps (loop bound)
constexpr int kAttackPositionMaxSteps = 4096;     // [port] a bound for the pull-back walks

// One step of `s` from p toward `to` (2-D, z kept); false when p reached `to` (it is set to `to`).
bool step_toward(Vec3f& p, const Vec3f& to, float s) {
    const float dx = to.x - p.x, dy = to.y - p.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (!(len > s)) {
        p.x = to.x;
        p.y = to.y;
        return false;
    }
    p.x += dx / len * s;
    p.y += dy / len * s;
    return true;
}
}  // namespace

// 0x4f5390 (+ the land terrain check 0x4f48a0). T = the formation target point (the hard point's world position when the
// attack names one); d = min(T's 2-D extent, half the unit's max attack range). Only with a threat grid (else `pos`
// keeps its old value): pos = the centre of the lowest-threat d x d square around T (attack_position_square, threat_grid.hpp).
// Land mode, [M] / [port] (legacy docs/re/LUA_API.md gives the shape, not the walk): while the terrain line test pos -> T fails, pos moves
// 30 units toward T (at most to T); then while the line test unit -> pos fails, pos moves 30 units back toward the unit
// (at most to the unit). Keep_Moving_In_Battle's corner variant is not modelled (unset in FoC).
void TacticalAiWorld::Impl::attack_position(const PerceptionObject& o, const TacticalAiObject& f, Vec3f& pos) {
    const TacticalPerceptionGrid& g = perc.grid();
    if (!g.valid()) return;
    const Vec3f tp = f.formation_target_point;
    pos = attack_position_square(g, w, o.owner, tp, std::min(f.formation_target_extent, 0.5f * o.max_attack_range)).centre;
    if (cfg.mode != TacticalMode::Land) return;
    for (int i = 0; i < kAttackPositionMaxSteps && !battle().attack_position_line_clear(o.id, pos, tp); ++i)
        if (!step_toward(pos, tp, kAttackPositionPullStep)) break;
    for (int i = 0; i < kAttackPositionMaxSteps && !battle().attack_position_line_clear(o.id, o.position, pos); ++i)
        if (!step_toward(pos, o.position, kAttackPositionPullStep)) break;
    pos.z = 0.0f;
}

// The UNIT_AI service's attack-positioning part (0x4f6070 -> 0x4f6470), tactical modes, for every object whose flag is set
// [port: ascending object id, after the threat-grid service of the same AI frame; retail runs it in each object's own
// service]. Needs: a locomotor, a formation attack target, not both the unit and the target TEAM containers. Before frame
// +0x34 nothing; when due: +0x24 := 0, +0x34 := now + 150, a new position (attack_position); when the unit is at least R
// from it (2-D, R = the max attack range of the representative type, a TEAM container's lead member's) it leaves its
// formation and walks there (+0x24 := 1). [port] The detach (0x424850) and the pushed position block (0x41fd30) are one
// MoveToPositionFacing order for the unit alone through the AI pipeline (a TEAM container: its live members): the port has
// no block stack, so the move replaces the formation's attack block instead of sitting above it; the unit then fires
// through its own targeting (legacy docs/re/LUA_API.md "Net effect"). The +0x24 attack branch needs Keep_Moving_In_Battle (unset in FoC):
// not modelled.
void TacticalAiWorld::Impl::attack_positioning_step() {
    struct Move {
        int32_t id, owner, target;
        Vec3f pos;
    };
    std::vector<Move> moves;
    for (auto& [id, rec] : attack_pos) {
        if (!rec.flag) continue;
        const PerceptionObject* o = object(id);
        const TacticalAiObject* f = fact(id);
        if (!o || !f || !o->alive || !o->has_unit_ai || !o->mobile || f->formation_target < 0) continue;
        const TacticalAiObject* tgt = fact(f->formation_target);
        if (f->free_store.is_team && tgt && tgt->free_store.is_team) continue;
        if (static_cast<int32_t>(mode_frame - static_cast<uint32_t>(rec.next)) < 0) continue;
        rec.moving = false;
        rec.next = static_cast<int32_t>(mode_frame + kAttackPositionFrames);
        attack_position(*o, *f, rec.pos);
        const float dx = rec.pos.x - o->position.x, dy = rec.pos.y - o->position.y;
        if (!(std::sqrt(dx * dx + dy * dy) >= o->max_attack_range) || o->owner < 0) continue;
        rec.moving = true;
        moves.push_back({id, o->owner, f->formation_target, rec.pos});
    }
    for (const Move& m : moves) {  // after the walk: an order's callbacks never see the map half-updated
        cmd::EventData ev(cmd::EventType::MoveToPositionFacing);
        ev.set_f("x", m.pos.x).set_f("y", m.pos.y).set_f("z", m.pos.z).set_ids("units", std::vector<uint32_t>{static_cast<uint32_t>(m.id)});
        order(m.owner, ev, [&m] {
            char buf[128];
            std::snprintf(buf, sizeof buf, "attack position unit %d target %d -> (%.1f, %.1f)", m.id, m.target, static_cast<double>(m.pos.x),
                          static_cast<double>(m.pos.y));
            return std::string(buf);
        });
    }
}

bool TacticalAiWorld::attack_positioning(int32_t object_id) const {
    const auto it = impl_->attack_pos.find(object_id);
    return it != impl_->attack_pos.end() && it->second.flag;
}
void TacticalAiWorld::attack_positioning_ids(std::vector<int32_t>& out) const {
    out.clear();
    for (const auto& [id, e] : impl_->attack_pos)  // ordered map: ascending ids
        if (e.flag) out.push_back(id);
}

// ================================================================ tactical orders (§7.3)

std::vector<uint32_t> TacticalAiWorld::Impl::movable_ids(const TfRec& t) {
    std::vector<uint32_t> ids;
    for (const ObjectHandle u : t.units)
        if (movable(u)) ids.push_back(static_cast<uint32_t>(id_of(u)));
    return ids;
}

int32_t TacticalAiWorld::Impl::issue_move(TfRec& t, AiTacticalOrder kind, const Vec3f& dest, int32_t target_object,
                                          std::optional<float> threat) {
    const std::vector<uint32_t> ids = movable_ids(t);
    const char* what = kind == AiTacticalOrder::AttackMove ? "attack-move" : kind == AiTacticalOrder::GuardTarget ? "guard" : "move";
    auto where = [&] {  // decision log only
        char buf[200];
        if (const PerceptionObject* to = target_object >= 0 ? object(target_object) : nullptr)
            std::snprintf(buf, sizeof buf, " %zu units -> (%.0f, %.0f) obj %d %s/p%d", ids.size(), static_cast<double>(dest.x),
                          static_cast<double>(dest.y), target_object, type_name(to->type).c_str(), to->owner);
        else
            std::snprintf(buf, sizeof buf, " %zu units -> (%.0f, %.0f)", ids.size(), static_cast<double>(dest.x), static_cast<double>(dest.y));
        return std::string("tf ") + t.name + " " + what + buf;
    };
    if (ids.empty()) return new_status(t.plan, t.id, StatusKind::Failed);
    bool any = false;
    if (kind == AiTacticalOrder::MoveTo && threat) {
        any = group_order(t.player, lua::LuaOrder::MoveTo, ids, -1, dest, threat_bits(*threat),
                          [&] { return where() + threat_text(*threat); }) == cmd::RejectReason::None;
    } else if (kind == AiTacticalOrder::MoveTo) {
        cmd::EventData ev(cmd::EventType::MoveToPositionFacing);
        ev.set_f("x", dest.x).set_f("y", dest.y).set_f("z", dest.z).set_ids("units", ids);
        any = order(t.player, ev, where) == cmd::RejectReason::None;
    } else {
        // refixf t06 (MOVEMENT §6.3 [H], AI_TACTICAL §7.3): one group order for the whole task force (header). Before, one
        // order per unit, which the battle host merged again.
        const lua::LuaOrder lo = kind == AiTacticalOrder::GuardTarget ? lua::LuaOrder::Guard : lua::LuaOrder::AttackMove;
        // refixf t06 (TACTICAL_COMBAT §2.8 A): a task-force Attack_Move on an object issues Order_Attack to every unit at
        // order time (the host drops refusing units). The follow re-orders below carry arg 0 [port: re-aim not repeated].
        const uint32_t arg = lo == lua::LuaOrder::AttackMove && target_object >= 0 ? kTfAttackMoveIssueAttack : 0u;
        any = group_order(t.player, lo, ids, target_object, dest, arg, where) == cmd::RejectReason::None;
    }
    if (!any) return new_status(t.plan, t.id, StatusKind::Failed);
    supersede(t.id);
    const int32_t id = new_status(t.plan, t.id, kind == AiTacticalOrder::GuardTarget ? StatusKind::Guard : StatusKind::Move);
    statuses[id].dest = dest;
    statuses[id].target = target_object;
    if (const ObjectHandle th = target_object >= 0 ? store.find(target_object) : ObjectHandle{}; store.alive(th))
        statuses[id].target_owner = store.owner(th);  // q6: the 0x1a owner-change stand-in compares against this
    {
        // q6 t19 (§33.2.2): all-units list = the TF units at the order; pending = the moved units, without those whose
        // attack order the host refused (they stay in the all-units list). a position move / guard keeps the
        // lists too (signal 0xb of a unit takes it out: land 0x73ce80 §33.2, space 0x739890 §33.2.3).
        StatusRec& s = statuses[id];
        const std::vector<int32_t> refused = target_object >= 0 ? battle().attack_order_refused() : std::vector<int32_t>{};
        for (const ObjectHandle u : t.units) s.members.push_back(id_of(u));
        for (const uint32_t m : ids)
            if (std::find(refused.begin(), refused.end(), static_cast<int32_t>(m)) == refused.end())
                s.pending.push_back(static_cast<int32_t>(m));
        ALAMO_VISUAL_LOG(
            if (target_object >= 0) {
                const auto plan = plans.find(t.plan);
                auto text = std::format("{} {} #{} for plan {}", t.name, what, target_object, t.plan);
                if (plan != plans.end() && plan->second.goal_type < defs.goals.size())
                    text += " " + defs.goals[plan->second.goal_type].name;
                for (const auto member : s.pending) {
                    const auto unit = store.find(member);
                    if (!store.alive(unit)) continue;
                    const auto p = pos_of(unit);
                    visual_log::line(member, "target", {p.x, p.y, p.z}, {dest.x, dest.y, dest.z}, text, static_cast<uint64_t>(now));
                }
            });
    }
    return id;
}

// --- L1 final ---
int32_t TacticalAiWorld::Impl::unit_explore_area(int32_t script, ObjectHandle unit, int32_t target) {
    if (!store.alive(unit) || store.owner(unit) < 0) return -1;
    return explore_status(script, -1, unit, {unit}, target);  // aitac t07
}

// aitac t07 (L1_S4_REMAINING §2.3.1 [H]): ExploreAreaBlockStatus creation 0x6b02d0 - the unit list (init 0x6b0320: the TF's
// units or the object; movement-locked units skipped; each listed unit gets signal 0xb, so older statuses drop it), the
// start frame, then one pick at once. [port] A TEAM container is listed itself (the coordinator test 0x425e30 is not
// modelled: the battle's group move takes containers).
int32_t TacticalAiWorld::Impl::explore_status(int32_t plan, int32_t tf, ObjectHandle unit, std::vector<ObjectHandle> units,
                                               int32_t target) {
    const int32_t id = new_status(plan, tf, StatusKind::Explore);
    StatusRec& s = statuses[id];
    s.unit = tf < 0 ? unit : ObjectHandle{};
    s.target = target;
    s.plan_frame = static_cast<uint32_t>(w.frame);
    for (const ObjectHandle u : units) {
        if (!store.alive(u) || !movable(u) || battle().movement_locked(id_of(u))) continue;
        if (!cfg.ai_lane) movement_block_signal(id_of(u), -1);  // 0x220ed0 on each listed unit (older statuses drop it)
        statuses[id].members.push_back(id_of(u));
    }
    explore_pick(statuses[id]);
    return id;
}

// Pick 0x6b06f0: no unit / owner / target -> finished; a point -> one group move of the listed units there (pick again
// cleared); none -> finished.
void TacticalAiWorld::Impl::explore_pick(StatusRec& s) {
    s.lists = false;
    const int32_t player = s.members.empty() ? -1 : store.owner(store.find(s.members.front()));
    Vec3f p;
    if (player < 0 || !explore_point(player, s.target, s.plan_frame, p)) {
        s.finished = true;
        s.result = lua::AiStatusResult::True;
        return;
    }
    std::vector<uint32_t> ids;
    for (const int32_t m : s.members) ids.push_back(static_cast<uint32_t>(m));
    cmd::EventData ev(cmd::EventType::MoveToPositionFacing);
    ev.set_f("x", p.x).set_f("y", p.y).set_f("z", p.z).set_ids("units", ids);
    (void)order(player, ev, [&] { return std::string("explore area to (") + std::to_string(static_cast<int32_t>(p.x)) + ", " +
                                         std::to_string(static_cast<int32_t>(p.y)) + ")"; });
    s.dest = p;
    s.last_order = now;
    s.direction = 0;  // not seen moving yet (the arrival test above)
}

// The pickers 0x6558b0 (rectangle) / 0x655be0 (land zone) [H]: the candidate cells are fogged for `player` (force 1), and
// on land not Steep / Obstacle / Water (0x26); the oldest last-seen stamp strictly below the start frame wins, ties to the
// first in scan order (rows top to bottom, columns left to right; a zone in its +0x90 order). No draw.
bool TacticalAiWorld::Impl::explore_point(int32_t player, int32_t target, uint32_t start, Vec3f& out) {
    const TacticalPerceptionGrid& g = perc.grid();
    if (!g.valid() || target < 0) return false;
    const Slot* sl = slot_of(target);
    if (!sl || !sl->alive) return false;
    const bool land = cfg.mode == TacticalMode::Land;
    std::vector<uint32_t> cells;
    if (land && !sl->t.is_unit() && sl->t.zone >= 0) {
        const std::span<const uint32_t> z = perc.zone_threat_cells(sl->t.zone);
        cells.assign(z.begin(), z.end());
    } else {
        const Vec3f c = slot_position(*sl);
        float half = 0.0f;
        if (sl->t.is_unit()) {
            const PerceptionObject* o = object(sl->t.object_id);
            if (!o) return false;
            half = o->max_attack_range;
        } else {
            half = 0.5f * (land ? cfg.constants.land_region_size : cfg.constants.space_region_size);
        }
        g.rect_cells({c.x - half, c.y - half, c.x + half, c.y + half}, cells);
    }
    int64_t best = static_cast<int64_t>(start);
    bool found = false;
    for (const uint32_t cell : cells) {
        const auto col = static_cast<int32_t>(cell % static_cast<uint32_t>(g.nx()));
        const auto row = static_cast<int32_t>(cell / static_cast<uint32_t>(g.nx()));
        const Vec3f cc = g.cell_center(col, row);
        if (cc.x < cfg.map.min_x || cc.x > cfg.map.max_x || cc.y < cfg.map.min_y || cc.y > cfg.map.max_y) continue;
        if (!w.point_fogged || !w.point_fogged(player, cc.x, cc.y)) continue;
        if (land && w.point_explore_blocked && w.point_explore_blocked(cc.x, cc.y)) continue;
        const int64_t stamp = g.last_seen(player, cell);
        if (stamp < best) {
            best = stamp;
            out = Vec3f{cc.x, cc.y, 0.0f};
            found = true;
        }
    }
    return found;
}
// --- end L1 final ---

int32_t TacticalAiWorld::Impl::tf_tactical_order(int32_t tf, lua::AiTacticalOrder order_kind, const lua::AiArg& dest,
                                                  const lua::AiPoint& point, double number, bool) {
    ALAMO_PROFILE_SCOPE("tac.tf_order");
    TfRec* t = tf_rec(tf);
    if (order_kind == AiTacticalOrder::GuardTarget) {  // #442 diagnostic
        if (t) note_tf_guard(*t);
        guard_diag.caller.clear();
    }
    if (!t) return -1;
    prune_tf(*t);
    if (order_kind == AiTacticalOrder::FireSpecialWeapon) return new_status(t->plan, tf, StatusKind::Done);  // [port] no special weapons
    if (order_kind == AiTacticalOrder::ExploreArea) {  // aitac t07 (§2.3.1): the TF's units explore the AI target's area
        int32_t target = dest.target;
        if (target < 0 && dest.object) {  // a game object: the player's unit target of that object
            if (PlayerAi* pa = player_ai(t->player))
                for (size_t i = 0; i < pa->slots.size() && target < 0; ++i)
                    if (pa->slots[i].alive && pa->slots[i].t.is_unit() && pa->slots[i].t.object_id == id_of(dest.object))
                        target = (t->player << kSlotBits) | static_cast<int32_t>(i);
        }
        if (target < 0) return -1;
        supersede(t->id);
        return explore_status(t->plan, tf, {}, t->units, target);
    }
    int32_t target_object = -1;
    Vec3f p;
    if (order_kind == AiTacticalOrder::GuardTarget && dest.task_force >= 0) {
        // A task-force target: guard ONE random unit of it, Get_Int(0, n - 1), no draw for n = 1 (§7.3).
        TfRec* g = tf_rec(dest.task_force);
        if (!g) return -1;
        prune_tf(*g);
        if (g->units.empty()) return -1;
        const auto n = static_cast<int32_t>(g->units.size());
        const int32_t k = n >= 2 ? rng.synced().range_int(0, n - 1) : 0;
        const ObjectHandle u = g->units[static_cast<size_t>(k)];
        target_object = id_of(u);
        p = pos_of(u);
    } else {
        if (!arg_position(dest, point, p)) return -1;
        if (dest.object) target_object = id_of(dest.object);
        else if (dest.target >= 0)
            if (const Slot* s = slot_of(dest.target); s && s->t.is_unit()) target_object = s->t.object_id;
    }
    const AiTacticalOrder k = order_kind == AiTacticalOrder::PrepareAmbush ? AiTacticalOrder::MoveTo : order_kind;
    if (k != AiTacticalOrder::GuardTarget && k != AiTacticalOrder::AttackMove) target_object = -1;
    // S7 t33 (AI_TACTICAL §7.3 table, Move_To(dest [, threatTolerance [, useZonePath]]) 0x6ec410 / §7.3.1): the tolerance goes
    // with the group move (Coordinator::Move_To threat tolerance, MOVEMENT REMAINING_GAPS §4.2). The binding passes -1 when
    // the argument is absent [port: a negative tolerance is read as absent]. Land only: the space Move_To (0x6e7940) reads an
    // optional speed / collision-avoidance argument instead.
    if (order_kind == AiTacticalOrder::MoveTo && cfg.mode == TacticalMode::Land && number >= 0.0)
        return issue_move(*t, k, p, target_object, static_cast<float>(number));
    return issue_move(*t, k, p, target_object);
}

// ---- Prepare_Ambush (AI_TACTICAL §7.3.1) ----

float land_ambush_step(float land_fow_reveal_range, float weather_sight_factor, float max_attack_range) {
    const float sight = land_fow_reveal_range * weather_sight_factor;  // 0x3722a0
    return sight > 0.0f ? sight : max_attack_range;                     // <= 0: 0x3749d0
}

// Ambush point (0x73a140): P = target + minDist x u on the chosen side, walked further out along u in steps of the target
// type's Space_FOW_Reveal_Range (<= 0: AI_SpaceEvaluatorRegionSize) until the enemy force of `player` in the step x step
// square around P (threat grid, all categories, x AI_SpaceAreaThreatScaleFactor) is <= the tolerance; no point once P
// leaves the map box on an axis. Land (0x6ec8b0, S7 t27 AI_TACTICAL §7.3.3 item 5): step = the land sight range 0x3722a0
// of the target's company type (0x3973b0: its team container's type, else its own) = Land_FOW_Reveal_Range x the weather
// Sight_Range_Modifier of its Weather_Category (host sight_weather_factor), else the target type's max attack range; both
// <= 0 -> the first point, no threat / box test (`*no_walk` set). The land threat is not scaled [M: the land call passes no
// AI_SpaceAreaThreatScaleFactor]. [port] The yaw's sin / cos are the target's facing vector normalised (XY); a zero facing
// counts as yaw 0. [port] At most 4096 steps.
bool TacticalAiWorld::Impl::ambush_point(const StatusRec& s, int32_t player, Vec3f& out, bool* no_walk) const {
    if (no_walk) *no_walk = false;
    const ObjectHandle h = store.find(s.target);
    if (!store.alive(h) || s.direction < 0 || s.direction > 3) return false;
    const Vec3 f = store.facing(h);
    float c = 1.0f, sn = 0.0f;
    if (const float len = std::sqrt(f.x * f.x + f.y * f.y); len > 0.0f) {
        c = f.x / len;
        sn = f.y / len;
    }
    Vec3f u;
    switch (s.direction) {
        case 0: u = {c, sn, 0.0f}; break;     // front
        case 1: u = {-sn, c, 0.0f}; break;    // left
        case 2: u = {sn, -c, 0.0f}; break;    // right
        default: u = {-c, -sn, -0.0f}; break;  // back
    }
    const bool land = cfg.mode == TacticalMode::Land;
    objects::TypeIndex ty = store.type(h);
    if (land)
        if (const ObjectHandle team = store.container(h); team && store.exists(team)) ty = store.type(team);  // company type
    float step = 0.0f;
    if (types && ty != objects::kNone) {
        const auto& col = land ? types->columns().land_fow_reveal_range : types->columns().space_fow_reveal_range;
        if (static_cast<size_t>(ty) < col.size()) step = col[static_cast<size_t>(ty)];
    }
    if (land) {
        const PerceptionObject* o = object(s.target);
        const float weather = ty != objects::kNone ? battle().sight_weather_factor(static_cast<int32_t>(ty), s.target) : 1.0f;
        step = land_ambush_step(step, weather, o ? o->max_attack_range : 0.0f);
    } else if (step <= 0.0f) {
        step = cfg.constants.space_region_size;
    }
    const Vec3f t = pos_of(h);
    Vec3f p{t.x + s.min_dist * u.x, t.y + s.min_dist * u.y, t.z + s.min_dist * u.z};
    if (land && step <= 0.0f) {
        out = p;
        if (no_walk) *no_walk = true;
        return true;
    }
    const float scale = land ? 1.0f : cfg.constants.space_area_threat_scale;
    std::vector<uint32_t> cells;
    for (int k = 0; k < 4096; ++k) {
        if (p.x < cfg.map.min_x || p.x > cfg.map.max_x || p.y < cfg.map.min_y || p.y > cfg.map.max_y) return false;
        GridQuery q;
        q.self = player;
        q.ally = false;
        const float half = step * 0.5f;
        perc.grid().rect_cells({p.x - half, p.y - half, p.x + half, p.y + half}, cells);
        const float threat = perc.grid().cells_force(w, cells, q) * scale;
        if (threat <= s.threat) {
            out = p;
            return true;
        }
        p.x += step * u.x;
        p.y += step * u.y;
        p.z += step * u.z;
    }
    return false;
}

// plan(first) (0x73b180): the point, then (first) the member list = the task force's units (member order) that exist, are
// not movement-locked and can move [port: the coordinator admission and type byte +0x1e]; the moving list = the member
// list's units that can still move; one plain group move to P with them. No point -> finished, result false. Nobody to
// move -> stays unfinished (the next re-plan tries again).
void TacticalAiWorld::Impl::ambush_plan(StatusRec& s, bool first) {
    s.plan_frame = mode_frame;
    TfRec* t = tf_rec(s.tf);
    Vec3f p;
    if (!t || !ambush_point(s, t->player, p)) {
        s.finished = true;
        s.result = lua::AiStatusResult::False;
        decide(t ? t->player : -1, [&] { return "tf " + (t ? t->name : std::string("?")) + " ambush: no point"; });
        return;
    }
    s.dest = p;
    if (first) {
        s.lists = true;
        s.members.clear();
        for (const ObjectHandle u : t->units)
            if (unit_ok(u, t->player) && !store.dying(u) && movable(u) && !battle().movement_locked(id_of(u))) s.members.push_back(id_of(u));
    }
    s.moving.clear();
    std::vector<uint32_t> ids;
    for (const int32_t id : s.members) {
        const ObjectHandle u = store.find(id);
        if (!unit_ok(u, t->player) || !movable(u)) continue;
        s.moving.push_back(id);
        ids.push_back(static_cast<uint32_t>(id));
    }
    if (ids.empty()) return;
    // Coordinator::Move_To {kind 1 = P, threat tolerance = +0x58}: S7 t27 the group move carries the tolerance (the Lua
    // MoveTo group order: one formation move with the movement threshold T).
    const std::optional<cmd::RejectReason> r =
        group_order(t->player, lua::LuaOrder::MoveTo, ids, -1, p, threat_bits(s.threat), [&] {
            char buf[96];
            std::snprintf(buf, sizeof buf, " %zu units -> (%.0f, %.0f)", ids.size(), static_cast<double>(p.x), static_cast<double>(p.y));
            return "tf " + t->name + (first ? " ambush on " : " ambush re-plan on ") + std::to_string(s.target) + buf + threat_text(s.threat);
        });
    if (!r) {  // #143: the guard refused the move - the ambush fails (as with no point), it does not finish as reached
        s.finished = true;
        s.result = lua::AiStatusResult::False;
        return;
    }
    s.last_order = now;
}

int32_t TacticalAiWorld::Impl::tf_prepare_ambush(int32_t tf, const lua::AiArg& target, int direction, double min_dist, double threat,
                                                 bool, std::string* name) {
    TfRec* t = tf_rec(tf);
    if (!t) return -1;
    prune_tf(*t);
    ObjectHandle h = target.object;
    if (!h && target.target >= 0) {
        const Slot* sl = slot_of(target.target);
        if (!sl || !sl->alive) return lua::AiTacticalScriptHost::kAmbushTargetDead;
        if (!sl->t.is_unit()) {
            if (name) *name = sl->t.name;
            return lua::AiTacticalScriptHost::kAmbushTargetRegion;
        }
        h = store.find(sl->t.object_id);
    }
    if (!store.alive(h) || store.dying(h)) return lua::AiTacticalScriptHost::kAmbushTargetDead;
    StatusRec probe;
    probe.target = id_of(h);
    probe.direction = static_cast<int8_t>(direction);
    probe.min_dist = static_cast<float>(min_dist);
    probe.threat = static_cast<float>(threat);
    if (cfg.mode == TacticalMode::Land) {
        // Land (0x6ec8b0): the walk once, then an ordinary movement block to P; nil without a point or when the block is
        // already finished (no unit to move) - S7 t27 (§7.3.3 item 5): without a walk (step <= 0) the block is returned
        // even when already finished. The move carries the tolerance (move parameter +0x54) in both cases.
        Vec3f p;
        bool no_walk = false;
        if (!ambush_point(probe, t->player, p, &no_walk)) return -1;
        const int32_t id = issue_move(*t, AiTacticalOrder::MoveTo, p, -1, probe.threat);
        if (statuses[id].finished && !no_walk) {
            statuses.erase(id);
            return -1;
        }
        return id;
    }
    const int32_t id = new_status(t->plan, tf, StatusKind::Ambush);
    StatusRec& s = statuses[id];
    s.target = probe.target;
    s.direction = probe.direction;
    s.min_dist = probe.min_dist;
    s.threat = probe.threat;
    ambush_plan(s, true);
    return id;
}

int32_t TacticalAiWorld::Impl::tf_member_of(int32_t object_id) const {
    const ObjectHandle unit = store.find(object_id);
    if (!store.exists(unit)) return -1;
    const ObjectHandle team = store.container(unit);
    for (const auto& [id, t] : tfs)  // ascending TF id; a unit is held by at most one TF
        for (const ObjectHandle u : t.units)
            if (u == unit || (team && u == team)) return id;
    return -1;
}

// S7 t15 A1 (MOVEMENT §3.1.1 step 6): the task-force Activate_Ability's AbilityBlockStatus - one count per unit that
// activated (members, task-force order), finished when each raised signal 0x29 or died / was removed; nobody activated ->
// finished at once. Units whose activation failed get Unit_Ability_Finished queued at once. Result nil [M].
int32_t TacticalAiWorld::Impl::tf_activate_ability_units(int32_t tf, std::string_view, bool, const lua::AiArg&,
                                                         const std::vector<std::pair<ObjectHandle, bool>>& units) {
    TfRec* t = tf_rec(tf);
    if (!t) return -1;
    const int32_t id = new_status(t->plan, tf, StatusKind::Ability);
    std::vector<lua::AiEventArg> failed;
    for (const auto& [u, ok] : units) {
        if (!store.alive(u)) continue;
        if (ok) {
            statuses[id].members.push_back(id_of(u));
        } else {
            lua::AiEventArg a;
            a.kind = lua::AiEventArg::Object;
            a.object = u;
            failed.push_back(a);
        }
    }
    StatusRec& s = statuses[id];
    if (s.members.empty()) s.finished = true;
    decide(t->player, [&] { return "tf " + t->name + " activate ability: " + std::to_string(s.members.size()) + " activated, " +
                          std::to_string(failed.size()) + " failed"; });
    const TfRec copy = *t;
    for (const lua::AiEventArg& a : failed) tf_event(copy, "Unit_Ability_Finished", {a}, true);
    return id;
}

void TacticalAiWorld::Impl::ability_block_signal(int32_t oid, int32_t team_id) {
    for (auto& [sid, s] : statuses) {
        if (s.kind != StatusKind::Ability || s.finished) continue;
        auto it = std::find(s.members.begin(), s.members.end(), oid);
        if (it == s.members.end() && team_id >= 0) it = std::find(s.members.begin(), s.members.end(), team_id);
        if (it == s.members.end()) continue;
        s.members.erase(it);
        if (s.members.empty()) s.finished = true;
    }
}

void TacticalAiWorld::Impl::order_signal(int32_t oid) {
    const ObjectHandle h = store.find(oid);
    bridge.order_replaced(oid);
    const ObjectHandle team = store.exists(h) ? store.container(h) : ObjectHandle{};
    const int32_t team_id = team ? id_of(team) : -1;
    if (team_id >= 0 && team_id != oid) bridge.order_replaced(team_id);
    ability_block_signal(oid, team_id);
    // [port] not with the AI lane (it applies its orders after the update).
    if (!cfg.ai_lane) movement_block_signal(oid, team_id);
}

// aitac t05 (A1_READINGS §33.2, handler 0x73ce80; §33.3) - signal 0xb ("a new order replaces this unit's order") on the
// objects a task force's movement / guard block listens to:
//   * the block's object (the guarded or attacked object) got a new order: the block finishes, Result nil;
//   * one of its units got an order that is not a task-force order of this AI (a unit-level Lua order, an ability,
//     Turn_To_Face, a garrison enter / exit, a human or story order): the unit leaves the all-units and pending lists, and
//     the block finishes (Result nil) once its all-units list is empty. A task-force order of this AI finishes every older
//     block of the task force itself (supersede), so its own 0xb are not counted twice.
void TacticalAiWorld::Impl::movement_block_signal(int32_t oid, int32_t team_id) {
    const auto gone = [oid, team_id](int32_t m) { return m == oid || (team_id >= 0 && m == team_id); };
    for (auto& [id, s] : statuses) {
        if (s.kind == StatusKind::Explore) {  // 0xb takes the unit out; the status does not finish here
            if (!s.finished && !in_world_order) std::erase_if(s.members, gone);  // its own moves raise 0xb too [port: collect 0]
            continue;
        }
        if (s.finished || s.tf < 0 || (s.kind != StatusKind::Move && s.kind != StatusKind::Guard)) continue;
        const TfRec* t = tf_rec(s.tf);
        // the object's 0xb: land only - the space block (0x739890) listens on its object for 0x1a / 0x10 only
        // (A1_READINGS §33.2.3)
        if (s.target >= 0 && s.target == oid && cfg.mode == TacticalMode::Land) {
            if (t) block_end_log(s, *t, "target given a new order");
            s.finished = true;
            s.result = lua::AiStatusResult::Nil;
            continue;
        }
        if (in_world_order || s.members.empty()) continue;
        const size_t before = s.members.size();
        std::erase_if(s.members, gone);
        if (s.members.size() == before) continue;
        std::erase_if(s.pending, gone);
        if (s.members.empty()) {
            if (t && s.target >= 0) block_end_log(s, *t, "every unit given another order");
            s.finished = true;
            s.result = lua::AiStatusResult::Nil;
        }
    }
}

// S7 t15 A1: the host's signal 0x29 list (its order). Each id feeds the scripts' object bridge (blocking
// GameObjectWrapper.Activate_Ability, the team container too), decrements the ability statuses that wait on the unit (or
// its team) once, and - unless the unit is dying (obj +0x3a0 bit 0x02) - raises plan event 19 Unit_Ability_Finished(tf,
// member) on the task force holding it.
void TacticalAiWorld::Impl::ability_signals(const std::vector<int32_t>& ids) {
    for (const int32_t oid : ids) {
        const ObjectHandle h = store.find(oid);
        bridge.ability_finished(oid);
        const ObjectHandle team = store.exists(h) ? store.container(h) : ObjectHandle{};
        const int32_t team_id = team ? id_of(team) : -1;
        if (team_id >= 0 && team_id != oid) bridge.ability_finished(team_id);
        ability_block_signal(oid, team_id);
        if (!store.alive(h) || store.dying(h)) continue;
        const int32_t tf = tf_member_of(oid);
        const TfRec* t = tf >= 0 ? tf_rec(tf) : nullptr;
        if (!t) continue;
        lua::AiEventArg a;
        a.kind = lua::AiEventArg::Object;
        a.object = std::find(t->units.begin(), t->units.end(), h) != t->units.end() ? h : team;
        decide(t->player, [&] { return "event Unit_Ability_Finished (tf " + t->name + ")"; });
        const TfRec copy = *t;
        tf_event(copy, "Unit_Ability_Finished", {a});
    }
}

// Pop (0x4105a0) raises 0x2A for a diversion on completion or replacement. The bridge
// already records the diversion goal for Is_On_Diversion and publishes it to the AI lane.
void TacticalAiWorld::Impl::diversion_signals() {
    if (!bridge.script_hooks || !bridge.script_hooks->move_goal) return;
    const bool land = cfg.mode == TacticalMode::Land;
    std::vector<ObjectHandle> ended, done, active_teams, pending_teams;
    for (const auto& lock : bridge.script_lock_facts()) {
        if (lock.diversion == lua::Diversion::None) continue;
        const ObjectHandle unit = store.find(lock.id);
        if (!store.alive(unit) || store.dying(unit)) continue;
        const ObjectHandle team = land ? store.container(unit) : ObjectHandle{};
        Vec3 goal;
        if (lock.diversion == lua::Diversion::Pending) {  // the AI lane has yet to apply it
            if (team) pending_teams.push_back(team);
        } else if (bridge.script_hooks->move_goal(unit, goal) && goal.x == lock.goal.x && goal.y == lock.goal.y && goal.z == lock.goal.z) {
            if (team) active_teams.push_back(team);
        } else {
            ended.push_back(unit);
        }
    }
    for (const ObjectHandle unit : ended) {
        const ObjectHandle team = land ? store.container(unit) : ObjectHandle{};
        // Keep the mark: if the battle refuses the pending order, this end is still the team's to report.
        if (team && std::find(pending_teams.begin(), pending_teams.end(), team) != pending_teams.end()) continue;
        bridge.remaining_state(store.id(unit)).diversion = lua::Diversion::None;
        const ObjectHandle holder = team ? team : unit;
        if (std::find(done.begin(), done.end(), holder) == done.end()) done.push_back(holder);
    }
    // 0x6ed230: a land team signals once when the last member leaves diversion.
    // 0x6e8370: space listens only on the held unit and queues the callback.
    for (ObjectHandle unit : done) {
        if (std::find(active_teams.begin(), active_teams.end(), unit) != active_teams.end()) continue;
        const TfRec* t = tf_rec(tf_member_of(store.id(unit)));
        if (!t || std::find(t->units.begin(), t->units.end(), unit) == t->units.end()) continue;
        lua::AiEventArg arg;
        arg.kind = lua::AiEventArg::Object;
        arg.object = unit;
        const TfRec copy = *t;
        tf_event(copy, "Unit_Diversion_Finished", {arg}, !land);
    }
}

// S7 t21 / S7 t15 A1 - the statuses' object signals, every AI frame after refresh (ascending status id):
//   * ability: a pending unit that died / was removed (0xb / 0x10) no longer counts;
//   * ambush (§7.3.1 signals 0x73ab80): the target dying -> result true, finished; a member dying / removed / leaving the
//     task force -> out of both lists, either list empty -> finished, result = member list not empty; a moving unit whose
//     movement finished (signal 10 [port: idle after the order frame]) -> out of the moving list, Unit_Move_Finished(unit)
//     on the task force, the list empty -> result true, finished. A status of an ended plan finishes.
void TacticalAiWorld::Impl::status_signals() {
    auto gone = [this](int32_t id, int32_t player) {
        const ObjectHandle h = store.find(id);
        return !unit_ok(h, player) || store.dying(h);
    };
    std::vector<std::pair<int32_t, ObjectHandle>> move_done;  // (tf, unit)
    for (auto& [sid, s] : statuses) {
        if (s.finished || (s.kind != StatusKind::Ambush && s.kind != StatusKind::Ability)) continue;
        if (plans.find(s.plan) == plans.end()) {
            s.finished = true;
            continue;
        }
        const TfRec* t = tf_rec(s.tf);
        const int32_t player = t ? t->player : -1;
        if (s.kind == StatusKind::Ability) {
            // S7 t26 (§7.3.3 item 2): signal 0x10 (death / removal) ends the unit's count; an owner change (0x1a) does not.
            s.members.erase(std::remove_if(s.members.begin(), s.members.end(),
                                           [&](int32_t id) {
                                               const ObjectHandle h = store.find(id);
                                               return !store.alive(h) || store.dying(h);
                                           }),
                            s.members.end());
            if (s.members.empty()) s.finished = true;
            continue;
        }
        if (!s.lists) continue;
        if (s.target >= 0 && (!store.alive(store.find(s.target)) || store.dying(store.find(s.target)))) {
            s.target = -1;
            s.finished = true;
            s.result = lua::AiStatusResult::True;
            continue;
        }
        bool lost = false;
        for (size_t i = 0; i < s.members.size();) {
            const int32_t id = s.members[i];
            if (!gone(id, player) && t && std::find(t->units.begin(), t->units.end(), store.find(id)) != t->units.end()) {
                ++i;
                continue;
            }
            s.members.erase(s.members.begin() + static_cast<std::ptrdiff_t>(i));
            s.moving.erase(std::remove(s.moving.begin(), s.moving.end(), id), s.moving.end());
            lost = true;
        }
        if (lost && (s.members.empty() || s.moving.empty())) {
            s.finished = true;
            s.result = s.members.empty() ? lua::AiStatusResult::False : lua::AiStatusResult::True;
            continue;
        }
        if (now <= s.last_order || s.moving.empty()) continue;
        for (size_t i = 0; i < s.moving.size();) {
            const TacticalAiObject* f = fact(s.moving[i]);
            if (f && f->moving) {
                ++i;
                continue;
            }
            move_done.emplace_back(s.tf, store.find(s.moving[i]));
            s.moving.erase(s.moving.begin() + static_cast<std::ptrdiff_t>(i));
            if (s.moving.empty()) {
                s.finished = true;
                s.result = lua::AiStatusResult::True;
            }
        }
    }
    for (const auto& [tf, u] : move_done)
        if (const TfRec* t = tf_rec(tf)) {
            lua::AiEventArg a;
            a.kind = lua::AiEventArg::Object;
            a.object = u;
            const TfRec copy = *t;
            tf_event(copy, "Unit_Move_Finished", {a});
        }
}

int32_t TacticalAiWorld::Impl::tf_attack_target(int32_t tf, const lua::AiArg& target, std::string_view hardpoint) {
    TfRec* t = tf_rec(tf);
    if (logging() && t && guard_diag.caller == "Escort") escort_run(*t);  // #442 diagnostic: an Escort loop's attack
    guard_diag.caller.clear();
    if (!t) return -1;
    prune_tf(*t);
    ObjectHandle h = target.object;
    if (!h && target.target >= 0) h = target_object(target.target);
    if (!store.alive(h)) return -1;
    uint32_t ref2 = 0;  // [port encoding] 1 + HardPointType, 0 = no ordered hard point
    if (cfg.mode == TacticalMode::Space && !hardpoint.empty()) {
        if (hardpoint == "Random") {  // TACTICAL_COMBAT §2.4 [H]: the exact-case literal, one synced draw
            const int32_t k = rng.synced().range_int(0, 13);  // 13 = any (§7.3, §10)
            ref2 = k >= 13 ? 0u : static_cast<uint32_t>(k + 1);
        } else {
            // refixf t06 (TACTICAL_COMBAT §2.4 [H]): the HardPointType converter, short names only, trimmed, case-insensitive.
            std::string_view n = hardpoint;
            while (!n.empty() && (n.front() == ' ' || n.front() == '\t')) n.remove_prefix(1);
            while (!n.empty() && (n.back() == ' ' || n.back() == '\t')) n.remove_suffix(1);
            for (uint32_t i = 0; i < std::size(kHardPointTypeNames); ++i)
                if (*kHardPointTypeNames[i] && ai_iequal(n, kHardPointTypeNames[i])) ref2 = i + 1;
            // The original raises "Unrecognized hard point type" (a 2-argument call parses the string as the avoidance
            // SpaceCollisionType instead) [port: counted and ignored; the order targets the object with no hard point].
            if (ref2 == 0) stat("Attack_Target: unrecognized hard point type");
        }
    }
    std::vector<uint32_t> ids;
    for (const ObjectHandle u : t->units) ids.push_back(static_cast<uint32_t>(id_of(u)));
    if (ids.empty()) return new_status(t->plan, tf, StatusKind::Failed);
    cmd::EventData ev(cmd::EventType::Attack);
    ev.set("target", static_cast<uint32_t>(id_of(h))).set("ref2", ref2).set_ids("attackers", ids);
    if (order(t->player, ev, [&] { return "tf " + t->name + " attack " + std::to_string(id_of(h)) + (ref2 ? " hp " + std::to_string(ref2 - 1) : ""); }) !=
        cmd::RejectReason::None)
        return new_status(t->plan, tf, StatusKind::Failed);
    supersede(tf);
    const int32_t id = new_status(t->plan, tf, StatusKind::AttackTarget);
    statuses[id].target = id_of(h);
    return id;
}

// land TF.Reinforce placement (header comments of reinforce_points / reinforce_ring / reinforce_place).
std::vector<ReinforcePoint> reinforce_points(const PerceptionWorld& w, const std::vector<TacticalAiObject>& facts, int32_t player,
                                             const Vec3f& dest, const ReinforcePointRank& rank) {
    std::vector<ReinforcePoint> out;
    for (size_t i = 0; i < w.objects.size() && i < facts.size(); ++i) {
        const PerceptionObject& o = w.objects[i];
        const float r = facts[i].applies.reinforcement_enabling_radius;
        if (!o.alive || r <= 0.0f || o.owner < 0 || !(o.owner == player || w.allied(player, o.owner))) continue;
        float key = 0.0f;
        if (rank) {
            if (!rank(o.position, key)) continue;
        } else {
            const float dx = o.position.x - dest.x, dy = o.position.y - dest.y;
            key = std::sqrt(dx * dx + dy * dy);
        }
        out.push_back({o.position, r, key});
    }
    std::stable_sort(out.begin(), out.end(), [](const ReinforcePoint& a, const ReinforcePoint& b) { return a.key < b.key; });
    return out;
}

std::vector<Vec3f> reinforce_ring(const ReinforcePoint& point) {
    std::vector<Vec3f> out;
    const float half = point.radius * 0.5f;
    for (float theta = 0.0f; theta < 6.2831855f; theta += 0.7853982f) {
        float s = 0.0f, c = 1.0f;
        dmath::sincos(theta, s, c);
        out.push_back({point.position.x + half * c, point.position.y + half * s, point.position.z});
    }
    return out;
}

bool reinforce_place(const std::vector<ReinforcePoint>& points, std::vector<TacticalReinforcement>& pending, float remaining,
                     const ReinforceIsNull& is_null, const ReinforceLand& land) {
    // The working list is pending[0, top); popped entries are marked (erase: placed or null) and removed at the end.
    std::vector<uint8_t> erase(pending.size(), 0);
    size_t top = pending.size();
    bool all_placed = true;
    auto pop_trailing = [&] {
        while (top > 0) {
            const TacticalReinforcement& r = pending[top - 1];
            const bool null_unit = is_null && is_null(r);
            if (!null_unit && r.population <= remaining) break;
            erase[top - 1] = null_unit ? 1 : 0;
            --top;
            all_placed = false;
        }
    };
    pop_trailing();  // [port] (header comment)
    for (const ReinforcePoint& pt : points) {
        for (const Vec3f& spot : reinforce_ring(pt)) {
            if (top == 0 || remaining < 1.0f) break;
            const TacticalReinforcement r = pending[top - 1];  // a copy: `land` runs host code
            if (!land(r, spot)) continue;
            remaining -= r.population;
            erase[top - 1] = 1;
            --top;
            pop_trailing();
        }
        if (top == 0 || remaining < 1.0f) break;
    }
    const bool ok = all_placed && top == 0;
    size_t k = 0;
    for (size_t i = 0; i < pending.size(); ++i)
        if (!erase[i]) pending[k++] = pending[i];
    pending.resize(k);
    return ok;
}

int32_t TacticalAiWorld::Impl::tf_reinforce(int32_t tf, const lua::AiArg& target, const lua::AiPoint& point, double max_wait) {
    TfRec* t = tf_rec(tf);
    if (!t) return -1;
    if (t->pending.empty()) return -2;
    if (cfg.mode == TacticalMode::Space) {
        // SpaceReinforceBlockStatus (0x6e8620 / init 0x7235c0, AI_TACTICAL §7.4 [H]): the target T is the centre
        // of a ring search (z := 0), not a drop point; the units are placed by the status's IsFinished, one per Lua poll
        // (space_reinforce_poll). Optional max wait in seconds -> timeout frame. R = 1000 when T lies inside a non-allied
        // Reinforcement_Prevention_Radius, else 0. In a skirmish (0x28afb0) the player needs a live allied
        // DUMMY_STAR_BASE, else the call is refused with nil (-3: "Rule Change: ..." message, no status).
        Vec3f p;
        if (!arg_position(target, point, p)) return -1;
        if (!battle().space_reinforce_base_alive(t->player)) {
            decide(t->player, [&] { return "tf " + t->name + " Reinforce refused: no allied starbase (skirmish)"; });
            return -3;
        }
        p.z = 0.0f;
        const int32_t id = new_status(t->plan, tf, StatusKind::SpaceReinforce);
        StatusRec& s = statuses[id];
        s.dest = p;
        s.timeout = max_wait >= 0.0 ? now + frames_trunc(static_cast<double>(kFramesPerSecond) * max_wait) : -1;
        s.prevent = battle().space_prevention_hit(t->player, p);
        s.ring = s.prevent ? 1000.0f : 0.0f;
        return id;
    }
    // S10 AI land reinforcement: "can reinforce" 0x2b03e0 = the battle allows it (host) and room for one unit
    // (AI_GALACTIC_3 §3.3: (int)(1.0 + 0.5) <= cap - used); otherwise an immediately-failing ReinforceBlockStatus.
    const float cap = battle().population_cap(t->player);
    const float remaining = cap - std::max(battle().population_used(t->player), 0.0f);
    if (!battle().can_reinforce(t->player) || (cap >= 0.0f && remaining < 1.0f)) return new_status(t->plan, tf, StatusKind::Failed);
    Vec3f p;
    if (!arg_position(target, point, p)) return -1;
    // land TF.Reinforce placement (0x6eaf60, AI_TACTICAL §7.4, A1_READINGS §25.3 / §30.7 [H]). The destination
    // zone: a region target's zone, else the zone at the position. Points in a zone outside the destination's flood set
    // at the TF goal's Reachability are dropped; the rest are keyed (float) by the slot-7 path cost from their zone at
    // that level (a failed path = 1e18, sorted last); a point without a zone keys by its 2-D distance (the original's
    // mixed keys). A destination without a zone keeps the 2-D keys. The units land on the 8-spot rings at r/2 around the
    // points in key order (reinforce_place), not moved toward the target.
    ReinforcePointRank rank;
    if (cfg.mode == TacticalMode::Land && zones.size() > 0) {
        int32_t dest = -1;
        if (!point.present && target.target >= 0)
            if (const Slot* s = slot_of(target.target); s && !s->t.is_unit() && s->t.has_reachability()) dest = s->t.zone;
        if (dest < 0) dest = zone_at(p);
        const auto pi = plans.find(t->plan);
        PlayerAi* pa = player_ai(t->player);
        if (dest >= 0 && pi != plans.end() && pi->second.goal_type < defs.goals.size() && pa) {
            const Reachability lvl = defs.goals[pi->second.goal_type].reachability;
            const std::vector<uint32_t>& set = pa->flood_set(dest, lvl);
            const Vec3f to = p;
            rank = [this, pa, dest, lvl, &set, to](const Vec3f& at, float& key) {
                const int32_t z = zone_at(at);
                if (z < 0) {
                    const float dx = at.x - to.x, dy = at.y - to.y;
                    key = std::sqrt(dx * dx + dy * dy);
                    return true;
                }
                if (std::find(set.begin(), set.end(), static_cast<uint32_t>(z)) == set.end()) return false;
                key = static_cast<float>(zone_reachability_cost(pa->zone_paths(), z, dest, lvl, cfg.constants));
                return true;
            };
        }
    }
    std::vector<ReinforcePoint> points;
    if (cfg.constants.use_reinforcement_points) {
        points = reinforce_points(w, facts, t->player, p, rank);
        if (points.empty()) {
            stat("Reinforce: no allied reinforcement point");
            return new_status(t->plan, tf, StatusKind::Failed);
        }
    } else {
        points.push_back({p, 0.0f, 0.0f});  // [port] without Use_Reinforcement_Points: every spot is the target itself
    }
    // Campaign (galactic parent): the galactic pool (units in orbit); skirmish: the tactical pool - both come from
    // the host's reinforcement_pool. A2 tactical (AI_GALACTIC_3 §3.4): the remaining cap (cap - max(used, 0)) is read
    // ONCE; each drop the host accepts takes its population off that one reading (§30.7 step 4), so the loop never
    // issues a drop the host's per-order cap rule refuses. A pending entry is null when it has no type or left the
    // host's pool (it can never land: dropped from the TF, like the space poll).
    const std::vector<TacticalReinforcement> pool = battle().reinforcement_pool(t->player);
    auto is_null = [&pool](const TacticalReinforcement& r) {
        return r.type < 0 || std::none_of(pool.begin(), pool.end(), [&r](const TacticalReinforcement& e) { return e.key == r.key; });
    };
    uint32_t spawned = 0;
    std::vector<std::pair<int32_t, int32_t>> in_flight;  // (key, type) of the timed landings this call issued
    auto land = [&](const TacticalReinforcement& r, const Vec3f& spot) {
        // a1g t04 follow-up: the mode's drop validity (TacticalAiHost::land_drop_ok); a refused spot is not ordered.
        if (!battle().land_drop_ok(t->player, r.key, spot)) {
            stat("Reinforce: land spot refused");
            return false;
        }
        const size_t before = store.owned_by(t->player).size();
        cmd::EventData ev(cmd::EventType::Reinforce);
        ev.set("unit", static_cast<uint32_t>(r.key)).set_f("x", spot.x).set_f("y", spot.y).set_f("z", spot.z);
        if (order(t->player, ev, [&] {
                char at[48];
                std::snprintf(at, sizeof at, " at (%.0f, %.0f)", static_cast<double>(spot.x), static_cast<double>(spot.y));
                return std::string(cfg.campaign ? "campaign" : "skirmish") + " reinforce " + type_name(r.type) + at + " (tf " + t->name + ")";
            }) != cmd::RejectReason::None)
            return false;
        // a1j t01 (A1_READINGS §36): the company is inside a landing object that unloads it over the next seconds; the
        // status listens for its signal 0x19 (in-flight count + 1) and the units join the TF then (0x6a1440).
        // sp3 slice 4d: with the AI lane every accepted drop waits so - the order is applied k_ai ticks later and the host
        // reports its units (or none, when the apply refused it) as an unload record.
        if (cfg.ai_lane || battle().reinforce_in_flight(t->player, r.key)) {
            in_flight.emplace_back(r.key, r.type);
            return true;
        }
        const auto owned = store.owned_by(t->player);
        for (size_t k = before; k < owned.size(); ++k)
            if (store.active(owned[k]) && store.has_behavior(owned[k], objects::beh::Locomotor)) {
                t->units.push_back(owned[k]);
                ++spawned;
                reinforce_joined(*t, id_of(owned[k]), r.type);
            }
        return true;
    };
    const bool placed_all = reinforce_place(points, t->pending, cap >= 0.0f ? remaining : HUGE_VALF, is_null, land);
    if (in_flight.empty()) return new_status(t->plan, tf, placed_all ? StatusKind::Done : StatusKind::Failed);
    // ReinforceBlockStatus init 0x6a1120 / IsFinished 0x6a11d0 / Result 0x6a1a50 (A1_READINGS §36): unfinished
    // while a landing is in flight; Result = every pending unit placed (0x6eaf60's return, kept at the order). While it
    // waits the plan is not goal-system removable (+0x44 = the plan's flag, then cleared); the last landing restores it.
    const int32_t id = new_status(t->plan, tf, StatusKind::Reinforce);
    StatusRec& s = statuses[id];
    s.landings = std::move(in_flight);
    s.result = placed_all ? lua::AiStatusResult::True : lua::AiStatusResult::False;
    if (const auto pit = plans.find(t->plan); pit != plans.end()) {
        s.saved_removable = !pit->second.non_removable;
        pit->second.non_removable = true;
    }
    return id;
}

// the ReinforceBlockStatus signal handler 0x6a1440 (A1_READINGS §32.1 / §36) for each signal 0x19 record of the
// tick, in order. The status that issued the landing of `key` for `player` drops it from its in-flight list; when its owner
// is a live task force each unloaded unit in list order joins it (Add_Force, land 0x6e9240: off the free store) and its
// plan's PP (0x6bf3d0). When the list empties the status finishes with the Result set at the order and the plan's
// removable flag is restored (IsFinished 0x6a11d0). [port] The members stand for their team: the port's task forces hold
// members (the original adds the TEAM container once); only units the untimed scan would take join (alive, the player's,
// with a locomotor), and a unit another task force already holds stays there. A record no status waits for is ignored.
void TacticalAiWorld::Impl::reinforcements_unloaded(const std::vector<ReinforcementsUnloaded>& recs) {
    for (const ReinforcementsUnloaded& rec : recs) {
        StatusRec* s = nullptr;
        size_t at = 0;
        for (auto& [id, st] : statuses) {
            if ((st.kind != StatusKind::Reinforce && st.kind != StatusKind::SpaceReinforce) || st.finished ||
                script_player(st.plan) != rec.player)
                continue;  // sp3 slice 4d: a space status waits for its lane drops too
            const auto it = std::find_if(st.landings.begin(), st.landings.end(), [&rec](const std::pair<int32_t, int32_t>& e) { return e.first == rec.key; });
            if (it == st.landings.end()) continue;
            s = &st;
            at = static_cast<size_t>(it - st.landings.begin());
            break;
        }
        if (!s) continue;
        const int32_t type = s->landings[at].second;
        s->landings.erase(s->landings.begin() + static_cast<std::ptrdiff_t>(at));
        if (TfRec* t = tf_rec(s->tf)) {
            PlayerAi* pa = player_ai(t->player);
            for (const int32_t oid : rec.units) {
                const ObjectHandle h = store.find(oid);
                if (!unit_ok(h, t->player) || !store.has_behavior(h, objects::beh::Locomotor) || tf_owns(h)) continue;
                if (pa) pa->fs.remove(oid);
                t->units.push_back(h);
                reinforce_joined(*t, oid, type);
            }
            decide(t->player, [&] { return "tf " + t->name + ": reinforcements unloaded " + type_name(type) + " (" + std::to_string(rec.units.size()) +
                                  " units, " + std::to_string(s->landings.size()) + " in flight)"; });
        }
        if (s->landings.empty() && s->kind == StatusKind::Reinforce) {  // a space status finishes in its poll
            s->finished = true;
            if (const auto pit = plans.find(s->plan); pit != plans.end()) pit->second.non_removable = !s->saved_removable;
        }
    }
}

bool reinforce_join_pp(std::vector<TacticalPpPick>& picks, int32_t unit, int32_t type, int32_t tf, TacticalPpPick* filled) {
    for (TacticalPpPick& k : picks)
        if (k.source != PpSource::FreeStore && k.type == type) {
            if (filled) *filled = k;
            k.source = PpSource::FreeStore;
            k.ref = unit;
            return true;
        }
    TacticalPpPick k;
    k.type = type;
    k.source = PpSource::FreeStore;
    k.ref = unit;
    k.tf = tf;
    k.contrast_entry = kPickNotSelected;  // appended to PP +0x108 with no selection entry: the re-test skips it [M]
    picks.push_back(k);
    return false;
}

// SpaceReinforceBlockStatus IsFinished (vf19 0x7236f0 -> placement 0x722e80, AI_TACTICAL §7.4 [H]): one placement
// attempt per Lua poll, then the finish test.
//   1. The TF's LAST pending entry [port: the TF list itself, not a copy taken at creation; a pool entry that left the
//      host's pool is dropped].
//   2. Population room for its type (0x2b03e0: can_reinforce and pop <= cap - max(used, 0)); none -> nothing this poll.
//   3. u = (-cos θ, -sin θ), θ = the player's entry facing. Up to 10 tries (1 with R = 0): P = T + R u clamped into the
//      playable box, z = 0, tested with the host's space_drop_ok; a failure rotates u by +36°.
//   4. All failed -> R += 500 (the next poll tries the next ring). Pass -> the Reinforce event at P (the host spawns the
//      unit), the entry is popped, its spawned objects join the TF, R resets (1000 inside a prevention radius, else 0).
// Finished = timed out (0 <= timeout <= now) or (no pending entry left and none in flight); result = every entry placed.
// a drop whose units are still arriving (host reinforce_in_flight) is in flight (status landings, +0x78) until
// the host's 0x19 record (reinforcements_unloaded), when its units join the TF.
void TacticalAiWorld::Impl::space_reinforce_poll(StatusRec& s) {
    TfRec* t = tf_rec(s.tf);
    auto done = [&s](bool ok) {
        s.finished = true;
        s.result = ok ? lua::AiStatusResult::True : lua::AiStatusResult::False;
    };
    if (!t) return done(false);
    if (!t->pending.empty()) {
        const TacticalReinforcement r = t->pending.back();
        const std::vector<TacticalReinforcement> pool = battle().reinforcement_pool(t->player);
        const bool in_pool = std::any_of(pool.begin(), pool.end(), [&r](const TacticalReinforcement& e) { return e.key == r.key; });
        if (r.type < 0 || !in_pool) {
            t->pending.pop_back();  // step 1: no type -> pop it, stop for this call
            stat("Reinforce (space): pending entry dropped");
        } else {
            const float cap = battle().population_cap(t->player);
            const bool room = battle().can_reinforce(t->player) &&
                              (cap < 0.0f || r.population <= cap - std::max(battle().population_used(t->player), 0.0f));
            if (room) {
                SpaceDropFrame f;
                if (!battle().space_drop_frame(t->player, f)) f = SpaceDropFrame{};
                double sn = 0.0, cs = 1.0;
                dmath::sincos(static_cast<double>(f.entry_facing_deg) * (dmath::kPi / 180.0), sn, cs);
                float ux = static_cast<float>(-cs), uy = static_cast<float>(-sn);
                double s36 = 0.0, c36 = 1.0;
                dmath::sincos(36.0 * (dmath::kPi / 180.0), s36, c36);
                const auto cos36 = static_cast<float>(c36), sin36 = static_cast<float>(s36);
                const int tries = s.ring == 0.0f ? 1 : 10;
                bool placed = false;
                for (int k = 0; k < tries && !placed; ++k) {
                    Vec3f p{s.dest.x + s.ring * ux, s.dest.y + s.ring * uy, 0.0f};
                    if (f.has_box) {
                        p.x = std::clamp(p.x, f.min_x, f.max_x);
                        p.y = std::clamp(p.y, f.min_y, f.max_y);
                    }
                    if (battle().space_drop_ok(t->player, r.key, p, f.entry_facing_deg, cfg.constants.space_reinforcement_collision_check_distance)) {
                        const size_t before = store.owned_by(t->player).size();
                        cmd::EventData ev(cmd::EventType::Reinforce);
                        ev.set("unit", static_cast<uint32_t>(r.key)).set_f("x", p.x).set_f("y", p.y).set_f("z", p.z);
                        if (order(t->player, ev, [&] { return std::string(cfg.campaign ? "campaign" : "skirmish") + " reinforce " + type_name(r.type) +
                                                     " (tf " + t->name + ")"; }) == cmd::RejectReason::None) {
                            placed = true;
                            t->pending.pop_back();
                            // sp3 slice 4d: with the AI lane the units join at their unload record (applied k_ai later);
                            // aitac t05 (AI_TACTICAL §7.4.1): so do units still in their hyperspace arrival (signal 0x19,
                            // in-flight count +0x78)
                            if (cfg.ai_lane || battle().reinforce_in_flight(t->player, r.key)) {
                                s.landings.emplace_back(r.key, r.type);
                            } else {
                                const auto owned = store.owned_by(t->player);
                                for (size_t i = before; i < owned.size(); ++i)
                                    if (store.active(owned[i]) && store.has_behavior(owned[i], objects::beh::Locomotor)) t->units.push_back(owned[i]);
                            }
                            s.ring = s.prevent ? 1000.0f : 0.0f;
                            break;
                        }
                    }
                    const float nx = ux * cos36 - uy * sin36;
                    const float ny = ux * sin36 + uy * cos36;
                    ux = nx;
                    uy = ny;
                }
                if (!placed) s.ring = s.ring + 500.0f;
            }
        }
    }
    const bool timed_out = s.timeout >= 0 && s.timeout <= now;
    // sp3 slice 4d: with the AI lane the status also waits for its drops' unload records (empty otherwise)
    if (timed_out || (t->pending.empty() && s.landings.empty())) done(t->pending.empty());
}

int32_t TacticalAiWorld::Impl::tf_build_all(int32_t tf) {
    TfRec* t = tf_rec(tf);
    if (t && t->reservations.empty()) claim_pads(*t);
    if (!t || t->reservations.empty()) return -1;
    uint32_t issued = 0;
    for (const auto& [pad, type] : t->reservations) {
        // The three refusals (§7.5), each logged.
        const PadCheck c = battle().build_pad_check(t->player, pad, type);
        if (c != PadCheck::Ok) {
            static const char* why[] = {"", "pad is no longer friendly / visible", "pad may be occupied or enemies may be too close",
                                        "rebuild cooldown active"};
            decide(t->player, [&] { return "build " + type_name(type) + " on pad " + std::to_string(pad) + " refused: " + why[static_cast<int>(c)]; });
            continue;
        }
        pp_draw_escrow(*t, type, pad);  // b0147: 0x6c1e80 after the checks, before the build (a failed build: host refund)
        cmd::EventData ev(cmd::EventType::TacticalBuild);
        ev.set("pad", static_cast<uint32_t>(pad)).set("type_index", static_cast<uint32_t>(type)).set("player", static_cast<uint32_t>(t->player));
        if (order(t->player, ev, [&] { return "build " + type_name(type) + " on pad " + std::to_string(pad); }) == cmd::RejectReason::None) ++issued;
    }
    return new_status(t->plan, tf, issued > 0 ? StatusKind::Done : StatusKind::Failed);
}

int32_t TacticalAiWorld::Impl::tf_build(int32_t tf, std::string_view type_name_in, const lua::AiArg& pad) {
    TfRec* t = tf_rec(tf);
    if (!t) return -1;
    int32_t type = -1;
    for (size_t k = 0; k < w.types.size() && type < 0; ++k)
        if (ai_iequal(w.types[k].name, type_name_in)) type = static_cast<int32_t>(k);
    if (type < 0) return -1;
    int32_t pad_id = pad.object ? id_of(pad.object) : -1;
    if (pad_id < 0 && t->reservations.empty()) claim_pads(*t);
    if (pad_id < 0)
        for (const auto& [p, ty] : t->reservations)
            if (ty == type) pad_id = p;
    if (pad_id < 0) return -1;
    const std::vector<std::pair<int32_t, int32_t>> saved = t->reservations;
    t->reservations = {{pad_id, type}};
    const int32_t s = tf_build_all(tf);
    if (TfRec* again = tf_rec(tf)) again->reservations = saved;
    return s;
}

}  // namespace alamo::ai::tactical
