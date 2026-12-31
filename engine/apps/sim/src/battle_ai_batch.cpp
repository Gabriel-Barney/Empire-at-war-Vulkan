#include "battle_ai_impl.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

#include "alamo/sim/reinforcement.hpp"
#include "alamo/commands/port_subtypes.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

using battle_ai_detail::le32;

void BattleAi::queue_lane_write(const lua::LaneWrite& w) {
    // the batch's player (drain order; a decodable slot): the write's owner, else 0
    cmd::Command c = lane_command(static_cast<uint16_t>(w.owner >= 0 && w.owner < static_cast<int32_t>(kMaxPlayers) ? w.owner : 0));  // uint8_t sim ids
    c.payload = cmd::ev::port_extension(lua::kLaneWriteSubtype, lua::encode_lane_write(w));
    lane_job_.batch.push_back(std::move(c));  // visible when the job is collected
}

namespace {
constexpr uint16_t kLaneGlobalSubtype = cmd::port_subtype::kLaneGlobal;  // "AG": an AI GlobalValue.Set (name, value)
void put_global(ByteWriter& w, const lua::AiGlobalValue& v) {
    w.u8(static_cast<uint8_t>(v.kind)).f64(v.number).str(v.text).u32(static_cast<uint32_t>(v.keys.size()));
    for (size_t i = 0; i < v.keys.size(); ++i) {
        put_global(w, v.keys[i]);
        put_global(w, i < v.values.size() ? v.values[i] : lua::AiGlobalValue{});
    }
}
bool get_global(ByteReader& r, lua::AiGlobalValue& v, int depth = 0) {
    const uint8_t kind = r.u8();
    if (kind > lua::AiGlobalValue::Table || depth > 64) return false;
    v.kind = static_cast<lua::AiGlobalValue::Kind>(kind);
    v.number = r.f64();
    v.text = r.str();
    uint32_t n = 0;
    if (!r.count(n, 26)) return false;
    v.keys.resize(n);
    v.values.resize(n);
    for (uint32_t i = 0; i < n; ++i)
        if (!get_global(r, v.keys[i], depth + 1) || !get_global(r, v.values[i], depth + 1)) return false;
    return r.ok();
}
bool decode_global(const cmd::EventData& ev, std::string& name, lua::AiGlobalValue& v) {
    ByteReader r(ev.bytes_view("data"));
    name = r.str();
    return get_global(r, v) && r.ok() && r.done();
}
}  // namespace

void BattleAi::queue_global_writes() {
    for (auto& [name, v] : world_->take_lane_global_writes()) {
        ByteWriter w;
        w.str(name);
        put_global(w, v);
        cmd::Command c = lane_command(0);  // no player of its own (a decodable slot)
        c.payload = cmd::ev::port_extension(kLaneGlobalSubtype, w.bytes());
        lane_job_.batch.push_back(std::move(c));
    }
}

std::vector<ai::tactical::TacticalAiWorld::GlobalWrite> BattleAi::global_overlay() const {
    std::vector<ai::tactical::TacticalAiWorld::GlobalWrite> out;
    for (const cmd::Command& c : lane_batch_) {
        if (c.payload.type() != cmd::EventType::PortExtension || c.payload.u("subtype") != kLaneGlobalSubtype) continue;
        ai::tactical::TacticalAiWorld::GlobalWrite g;
        if (decode_global(c.payload, g.first, g.second)) out.push_back(std::move(g));
    }
    return out;
}

bool BattleAi::lane_write_command(const cmd::EventData& ev) {
    return ev.type() == cmd::EventType::PortExtension && ev.u("subtype") == lua::kLaneWriteSubtype;
}

// The calls the binding makes on the critical lane (bind_objects.cpp AbilityAccess), at the battle frame of the apply.
void BattleAi::apply_lane_write(const cmd::Command& c) {
    lua::LaneWrite w;
    if (b_->finished() || !lua::decode_lane_write(c.payload.bytes_view("data"), w)) return;
    if (static_cast<uint8_t>(w.op) >= static_cast<uint8_t>(lua::LaneWriteOp::HostFirst)) return host_writes_.apply(w, mode_->primary());  // slice 4e
    const int32_t n = lua::apply_lane_write(*b_->ability_system(), b_->frame(), w, world_->object_bridge());
    if (n >= 0 && n != w.value) count_mismatch();
}

namespace {
constexpr uint16_t kLaneHostSubtype = cmd::port_subtype::kLaneHost;  // "AH": ref5 t06, an AI host write (op, player, object, path)
// kHostAddCredits (b0147): object_id carries the amount's float bits.
// kHostReleaseCredits (#634): likewise, Release_Credits_For_Tactical's amount (negative: all that is left).
constexpr uint8_t kHostUnitReleased = 1, kHostUnitLeftTaskForce = 2, kHostAddCredits = 3, kHostReleaseCredits = 4;
}  // namespace

void BattleAi::queue_host_release(uint8_t op, int32_t player, int32_t object_id, uint8_t path) {
    ByteWriter w;
    w.u8(op).i32(player).i32(object_id).u8(path);
    cmd::Command c = lane_command(static_cast<uint16_t>(player >= 0 && player < static_cast<int32_t>(kMaxPlayers) ? player : 0));
    c.payload = cmd::ev::port_extension(kLaneHostSubtype, w.bytes());
    lane_job_.batch.push_back(std::move(c));
}

void BattleAi::apply_host_release(const cmd::Command& c) {
    ByteReader r(c.payload.bytes_view("data"));
    const uint8_t op = r.u8();
    const int32_t player = r.i32();
    const int32_t id = r.i32();
    const uint8_t path = r.u8();
    if (!r.ok() || !r.done()) return;
    if (op == kHostUnitReleased && path <= static_cast<uint8_t>(at::TacticalAiHost::UnitRelease::TaskForce))
        unit_released_live(player, id, static_cast<at::TacticalAiHost::UnitRelease>(path));
    else if (op == kHostUnitLeftTaskForce)
        unit_left_task_force_live(id);
    else if (op == kHostAddCredits)
        add_credits_live(player, std::bit_cast<float>(id));
    else if (op == kHostReleaseCredits && release_credits_live_)
        release_credits_live_(player, static_cast<double>(std::bit_cast<float>(id)));
}

std::function<void(int32_t, double)> BattleAi::lane_release_credits(std::function<void(int32_t, double)> live) {
    if (!world_->ai_lane()) return live;
    release_credits_live_ = std::move(live);
    return [this](int32_t p, double amount) {
        // the transfer uses the amount as a float (CampaignBattles: static_cast<float>), so its float bits carry it unchanged
        if (lane_view()) return queue_host_release(kHostReleaseCredits, p, std::bit_cast<int32_t>(static_cast<float>(amount)), 0);
        if (release_credits_live_) release_credits_live_(p, amount);
    };
}

// ---- the AI lane's command batch ---------------------------------------------------------------------------

bool BattleAi::lane_batched(const cmd::EventData& ev) {
    using T = cmd::EventType;
    switch (ev.type()) {
        case T::MoveToPositionFacing:
        case T::MoveToObject:
        case T::Attack:
        case T::Reinforce:  // sp3 slice 4d
        case T::Retreat:  // sp3 slice 4c: every other type execute_order acts on
        case T::Production:
        case T::TacticalBuild:
        case T::SetUnitAbilityMode:
        case T::TacticalSpecialAbility:
        case T::TacticalSpecialAbilityWithDummyTarget:
        case T::SetAbilityAutofire:
        case T::Facing:  // the types execute_order now passes to TacticalBattle::apply_order
        case T::Garrison:
        case T::MoveToGarrison:
        case T::TacticalSell: return true;
        case T::PortExtension: {
            const uint32_t sub = ev.u("subtype");
            if (sub < lua::kLuaOrderSubtype || sub > lua::kLuaOrderSubtype + 0xFFu || ev.bytes_view("data").size() < lua::kLuaOrderPayloadBytes)
                return false;
            const auto order = static_cast<lua::LuaOrder>(sub - lua::kLuaOrderSubtype);
            return order == lua::LuaOrder::MoveTo || order == lua::LuaOrder::AttackMove || order == lua::LuaOrder::Guard ||
                   order == lua::LuaOrder::Stop || order == lua::LuaOrder::HyperspaceAway || order == lua::LuaOrder::CancelHyperspace;
        }
        default: return false;
    }
}

cmd::RejectReason BattleAi::predict_order(uint8_t player, const cmd::EventData& ev) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    // sp3 slice 4c: reads the lane view and the snapshot store only (#634: the captured finished flag; finished_ is set
    // on the critical lane before the AI slot of the deciding tick).
    if (lane_view() ? view_.finished : b_->finished()) return R::NotAllowed;
    const objects::ObjectStore& st = world_->view_store();
    const auto movable = [this](objects::ObjectId id) {
        const LaneView::Unit* u = view_unit(id);
        return u && u->movable;
    };
        switch (ev.type()) {
        case T::MoveToPositionFacing: {
            bool any = false;
            for (const uint32_t id : ev.ids("units"))
                for (const objects::ObjectId mid : view_team_units(player, id)) any = any || movable(mid);
            if (!any) return R::InvalidUnit;
            return std::isfinite(ev.f("x")) && std::isfinite(ev.f("y")) ? R::None : R::InvalidPosition;
        }
        case T::MoveToObject: {
            const uint32_t tw = ev.u("target");
            const objects::ObjectHandle th = tw <= 0x7FFFFFFFu ? st.find(static_cast<objects::ObjectId>(tw)) : objects::ObjectHandle{};
            if (!st.alive(th)) return R::None;  // a silent no-op when applied
            for (const uint32_t id : ev.ids("movers"))
                for (const objects::ObjectId mid : view_team_units(player, id))
                    if (mid != static_cast<objects::ObjectId>(tw) && movable(mid)) return R::None;
            return R::InvalidUnit;
        }
        case T::Attack: {
            const uint32_t tw = ev.u("target");
            const LaneView::Unit* t = tw <= 0x7FFFFFFFu ? view_unit(static_cast<objects::ObjectId>(tw)) : nullptr;
            bool team = false;
            if (!t && tw <= 0x7FFFFFFFu)
                for (const LaneView::Team& c : view_.teams)
                    if (c.id == static_cast<objects::ObjectId>(tw)) {
                        team = c.target != 0;
                        break;
                    }
            const objects::ObjectHandle th = team ? st.find(static_cast<objects::ObjectId>(tw)) : objects::ObjectHandle{};
            if (team ? !view_hostile(player, st.exists(th) ? st.owner(th) : -1) : (!t || !t->live || !view_hostile(player, t->owner)))
                return R::InvalidTarget;
            for (const uint32_t id : ev.ids("attackers"))
                if (!view_team_units(player, id).empty()) return R::None;
            return R::InvalidUnit;
        }
        case T::PortExtension: {
            const auto b = ev.bytes_view("data");
            const auto order = static_cast<lua::LuaOrder>(ev.u("subtype") - lua::kLuaOrderSubtype);
            std::vector<objects::ObjectId> ids = view_team_units(player, le32(b, 0));
            for (size_t off = lua::kLuaOrderPayloadBytes; off + 4 <= b.size(); off += 4)
                for (const objects::ObjectId mid : view_team_units(player, le32(b, off))) ids.push_back(mid);
            if (ids.empty()) return R::InvalidUnit;
            if (order == lua::LuaOrder::Stop || order == lua::LuaOrder::HyperspaceAway) return R::None;  // ref2 t06
            if (order == lua::LuaOrder::CancelHyperspace) return R::NotAllowed;  // the documented refusal
            bool any = false;
            for (const objects::ObjectId id : ids) any = any || movable(id);
            if (!any) return R::InvalidUnit;
            // An object goal: a dead target is a silent no-op, a live one gives the object's position (refusals of a
            // task-force Attack_Move by every unit are not predicted: the apply reports them, t05).
            if (le32(b, 4) != cmd::kNoObject) return R::None;
            return std::isfinite(std::bit_cast<float>(le32(b, 8))) && std::isfinite(std::bit_cast<float>(le32(b, 12))) ? R::None
                                                                                                                       : R::InvalidPosition;
        }
        // sp3 slice 4c: the rest of the batched types, from the view (the apply reports a differing answer)
        case T::Reinforce: {  // slice 4d: in the pool, room (can_reinforce, #1168 the battle's room rule), a finite point
            const auto key = static_cast<int32_t>(ev.u("unit"));
            const int32_t pi = player;  // the facts' capture (a player it did not list: no reinforcing)
            if (!facts_.can_reinforce(pi)) return R::NotAllowed;
            const std::vector<at::TacticalReinforcement> pool = facts_.reinforcement_pool(pi);
            const auto it = std::find_if(pool.begin(), pool.end(), [key](const at::TacticalReinforcement& e) { return e.key == key; });
            if (it == pool.end()) return R::NotAllowed;
            const float cap = facts_.population_cap(pi);
            if (!reinforce_room(it->population, facts_.population_used(pi), cap)) return R::QueueFull;
            return std::isfinite(ev.f("x")) && std::isfinite(ev.f("y")) ? R::None : R::InvalidPosition;
        }
        case T::Retreat:
            return static_cast<size_t>(player) < view_.retreat_ok.size() && view_.retreat_ok[player] ? R::None : R::NotAllowed;
        case T::Production: {
            if (!view_.production) return R::Unhandled;
            const uint32_t loc = ev.u("location");
            return loc == cmd::kNoObject || loc > 0x7FFFFFFFu ? R::InvalidTarget : R::None;
        }
        case T::TacticalBuild: {
            const uint32_t pw = ev.u("pad");
            if (pw == cmd::kNoObject || pw > 0x7FFFFFFFu) return R::InvalidTarget;
            // the pad checks the AI's build_pad_check runs (relation, contents, rebuild cooldown); cost and type are not
            const at::PadCheck c = facts_.build_pad_check(static_cast<int32_t>(player), static_cast<int32_t>(pw),
                                                          static_cast<int32_t>(ev.u("type_index")));
            return c == at::PadCheck::Ok ? R::None : R::NotAllowed;
        }
        case T::SetUnitAbilityMode:
        case T::TacticalSpecialAbility:
        case T::TacticalSpecialAbilityWithDummyTarget:
        case T::SetAbilityAutofire: {
            const bool users = ev.type() == T::TacticalSpecialAbility || ev.type() == T::TacticalSpecialAbilityWithDummyTarget;
            for (const uint32_t w : ev.ids(users ? "users" : "units")) {
                const objects::ObjectHandle h = w <= 0x7FFFFFFFu ? st.find(static_cast<objects::ObjectId>(w)) : objects::ObjectHandle{};
                if (st.alive(h) && st.owner(h) == static_cast<int32_t>(player)) return R::None;
            }
            return R::InvalidUnit;
        }
        // the types apply_order takes for the AI - an owned unit in the view (the apply reports a differing answer)
        case T::Facing:
        case T::Garrison:
        case T::TacticalSell: {
            std::vector<uint32_t> wire = ev.type() == T::Facing ? ev.ids("units") : std::vector<uint32_t>{ev.u(ev.type() == T::Garrison ? "unit" : "object")};
            for (const uint32_t w : wire) {
                const objects::ObjectHandle h = w <= 0x7FFFFFFFu ? st.find(static_cast<objects::ObjectId>(w)) : objects::ObjectHandle{};
                if (st.alive(h) && st.owner(h) == static_cast<int32_t>(player)) return R::None;
            }
            return R::InvalidUnit;
        }
        case T::MoveToGarrison: return R::None;
        default: return R::Unhandled;
    }
}

const BattleAi::LaneView::Unit* BattleAi::view_unit(objects::ObjectId id) const {
    const auto it = std::lower_bound(view_.units.begin(), view_.units.end(), id, [](const LaneView::Unit& u, objects::ObjectId v) { return u.id < v; });
    return it != view_.units.end() && it->id == id ? &*it : nullptr;
}

std::vector<objects::ObjectId> BattleAi::view_team_units(uint8_t player, uint32_t wire) const {  // team_units on the view
    std::vector<objects::ObjectId> out;
    if (wire == cmd::kNoObject || wire > 0x7FFFFFFFu) return out;
    const auto id = static_cast<objects::ObjectId>(wire);
    if (const LaneView::Unit* u = view_unit(id)) {
        if (u->live && u->owner == static_cast<int32_t>(player)) out.push_back(u->id);
        return out;
    }
    for (size_t c = 0; c < view_.teams.size(); ++c) {
        if (view_.teams[c].id != id || view_.teams[c].removed) continue;
        for (const LaneView::Unit& m : view_.units)
            if (m.container == c && m.live && m.owner == static_cast<int32_t>(player)) out.push_back(m.id);
        break;
    }
    return out;
}

bool BattleAi::view_hostile(uint8_t player, int32_t owner) const {  // hostile_owner (CombatSystem::is_enemy) on the view
    const size_t n = view_.retreat_ok.size();
    if (owner < 0 || static_cast<size_t>(owner) >= n || player >= n) return false;
    return view_.enemy[static_cast<size_t>(player) * n + static_cast<size_t>(owner)] != 0;
}

void BattleAi::apply_lane_batch(uint64_t frame) {
    if (lane_job_.pending && lane_job_.frame + world_->k_ai() <= frame) lane_collect();  // k_ai = 1: due before the next update
    if (lane_batch_.empty()) return;
    std::vector<cmd::Command> due, later;
    for (cmd::Command& c : lane_batch_) (c.header.scheduled_tick <= frame ? due : later).push_back(std::move(c));
    lane_batch_ = std::move(later);
    std::stable_sort(due.begin(), due.end(), [](const cmd::Command& a, const cmd::Command& b) { return cmd::drain_order_less(a.header, b.header); });
    for (const cmd::Command& c : due) {
        if (lane_write_command(c.payload)) {  // sp3 slice 4b: a binding's queued write
            apply_lane_write(c);
            count_executed(c.payload, cmd::RejectReason::None);
            continue;
        }
        if (c.payload.type() == cmd::EventType::PortExtension && c.payload.u("subtype") == kLaneGlobalSubtype) {  // slice 4e
            std::string name;
            lua::AiGlobalValue v;
            if (decode_global(c.payload, name, v)) {
                if (lua::GlobalValueStore* gv = host_->global_values()) gv->set(name, v);
            }
            count_executed(c.payload, cmd::RejectReason::None);
            continue;
        }
        if (c.payload.type() == cmd::EventType::PortExtension && c.payload.u("subtype") == kLaneHostSubtype) {  // ref5 t06
            apply_host_release(c);
            count_executed(c.payload, cmd::RejectReason::None);
            continue;
        }
        facts_.refused_record().clear();
        const bool reinforce = c.payload.type() == cmd::EventType::Reinforce;
        const auto player = static_cast<int32_t>(c.header.player);
        const size_t before = reinforce ? mode_->primary().owned_by(player).size() : 0;
        // the drop tests the AI's prediction left out (the drop searches run here, on the critical lane)
        const cmd::RejectReason r = reinforce && !lane_drop_valid(c) ? cmd::RejectReason::InvalidPosition
                                                                     : execute_order(static_cast<uint8_t>(c.header.player), c.payload);  // uint8_t ids: lossless
        if (r == cmd::RejectReason::None) order_signals(static_cast<uint8_t>(c.header.player), c.payload);
        else {
            count_mismatch();  // queued only when predicted accepted
            cmd::record_rejection(c.payload, r);
        }
        count_executed(c.payload, r);
        if (reinforce) {  // slice 4d: the AI waits for an unload record of every lane drop
            const auto key = static_cast<int32_t>(c.payload.u("unit"));
            if (r == cmd::RejectReason::None && landing_in_flight(player, key)) continue;  // the battle's signal 0x19 comes later
            ai::tactical::ReinforcementsUnloaded rec;
            rec.player = player;
            rec.key = key;
            if (r == cmd::RejectReason::None) {
                const objects::ObjectStore& st = mode_->primary();
                const auto owned = st.owned_by(player);
                for (size_t k = before; k < owned.size(); ++k)
                    if (st.active(owned[k]) && st.has_behavior(owned[k], objects::beh::Locomotor)) rec.units.push_back(st.id(owned[k]));
            }
            lane_unloaded_.push_back(std::move(rec));
        }
    }
}

// with the lane on both writes are batch commands applied at the due tick (apply_host_release).
void BattleAi::unit_released(int32_t player, int32_t object_id, ai::tactical::TacticalAiHost::UnitRelease path) {
    if (lane_view()) return queue_host_release(kHostUnitReleased, player, object_id, static_cast<uint8_t>(path));
    lane_live_read("unit_released");
    facts_.wrote();  // ref5 t07
    unit_released_live(player, object_id, path);
}

void BattleAi::unit_left_task_force(int32_t object_id) {
    if (lane_view()) {  // the batch slot of the unit's owner (the snapshot store), as unit_released's
        const objects::ObjectStore& vs = world_->view_store();
        const objects::ObjectHandle h = vs.find(static_cast<objects::ObjectId>(object_id));
        return queue_host_release(kHostUnitLeftTaskForce, vs.exists(h) ? vs.owner(h) : -1, object_id, 0);
    }
    lane_live_read("unit_left_task_force");
    facts_.wrote();  // ref5 t07
    unit_left_task_force_live(object_id);
}

void BattleAi::add_credits(int32_t player, float amount) {
    if (lane_view()) return queue_host_release(kHostAddCredits, player, std::bit_cast<int32_t>(amount), 0);
    lane_live_read("add_credits");
    facts_.wrote();  // ref5 t07
    add_credits_live(player, amount);
}

// b0147: Add_Credits 0x27f370 through the battle's credit hook (a positive amount for an AI player is multiplied by its
// Credit_Multiplier there). #222: with the AI notify on, as retail's escrow charge 0x6c2d60 and plan-end refund 0x5f6a50
// (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md Q3 [H]). Also after the battle finished: the battle-end plan release (end()) refunds the
// escrows before the campaign's credit transfer back.
void BattleAi::add_credits_live(int32_t player, float amount) {
    if (player < 0 || amount == 0.0f) return;
    b_->credits_add_notified(player, amount);
}

void BattleAi::unit_released_live(int32_t player, int32_t object_id, ai::tactical::TacticalAiHost::UnitRelease path) {
    if (b_->finished() || !b_->ability_system() || object_id < 0) return;
    const objects::ObjectStore& st = mode_->primary();
    const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(object_id));
    if (!st.alive(h) || st.owner(h) != player) return;
    alamo::tactical::abilities::AbilitySystem& ab = *b_->ability_system();
    if (!ab.has_object(object_id)) return;
    // 0x5ff610: no Active_By_Default while movement is locked (0x39ad40: the counter's shares and the forced-move term,
    // A1_READINGS §28.9; HUNT is not part of it).
    if (path == ai::tactical::TacticalAiHost::UnitRelease::TaskForce && b_->movement_locked(object_id)) return;
    ab.apply_active_by_default(object_id, b_->frame());
}

void BattleAi::unit_left_task_force_live(int32_t object_id) {
    if (b_->finished() || !b_->combat_system() || object_id < 0) return;
    if (b_->combat_system()->priority_override(object_id) >= 0) b_->combat_system()->set_priority_override(object_id, -1);
    // cu8f t04a (CU8F_T04_T06_RE §1.1 writer 3, 0x5ff610): the stickiness threshold := the type's value, the unit first,
    // then each TEAM member (store order [port: the team list]; each member's own type).
    tc::CombatSystem& cs = *b_->combat_system();
    if (cs.has_unit(object_id)) cs.reset_stickiness(object_id);
    const objects::ObjectStore& st = mode_->primary();
    const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(object_id));
    if (!st.exists(h) || !st.has_behavior(h, objects::beh::Team)) return;
    for (const objects::ObjectHandle m : st.all_objects())
        if (st.alive(m) && st.container(m) == h && cs.has_unit(st.id(m))) cs.reset_stickiness(st.id(m));
}

}  // namespace alamo::sim
