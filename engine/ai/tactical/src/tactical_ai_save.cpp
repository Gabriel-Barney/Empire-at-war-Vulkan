#include "tactical_ai_impl.hpp"
#include "tactical_save_io.hpp"

namespace alamo::ai::tactical {
namespace io = save_io;

// The records' CRC fields come from their field lists (tactical_ai_records.hpp); the order of the blocks
// below is the CRC's own (the save's differs).
void TacticalAiWorld::hash(StateHasher& h) const {
    const Impl& w = *impl_;
    io::RecordHasher hr(h, &w.store);
    // A map of records: count, then each id and the record's CRC fields.
    auto records = [&](const auto& map) {
        h.u32(static_cast<uint32_t>(map.size()));
        for (const auto& [id, rec] : map) {
            h.i32(id);
            visit(hr, rec);
        }
    };
    h.u32(static_cast<uint32_t>(w.ai.size()));
    for (const auto& a : w.ai) {
        ALAMO_PROFILE_SCOPE("crc.ai.players");
        h.boolean(a != nullptr);
        if (!a) continue;
        a->ctx.hash(h);
        hr.list(a->slots, io::In::Both, io::kSlotBytes, io::visit_each);
        a->fs.hash(h);
        a->sched.hash(h);
        if (!a->pending_units.ids.empty() || !a->pending_plans.ids.empty()) {
            visit(hr, a->pending_units);
            visit(hr, a->pending_plans);
        }
        hr.list(a->bonuses, io::In::Both, io::kBonusBytes, io::visit_each);  // the count
        if (a->paths_built) {  // land path finder (TACTICAL_GAPS §6.1): cadence + all-pairs matrices
            h.i32(a->next_recompute);
            a->paths.hash(h);
            if (a->path_job.in_flight()) h.i64(a->path_job.ready_frame());  // OPT2 t02 (nothing extra in the original timing)
        }
    }
    {
        ALAMO_PROFILE_SCOPE("crc.ai.perception");
        w.perc.hash(h);
    }
    {
        ALAMO_PROFILE_SCOPE("crc.ai.records");  // plans, task forces, PPs, reservations, statuses, globals
        records(w.plans);
        records(w.tfs);
        records(w.pps);  // A2 tactical: PotentialPlans and reservations
        for (const auto* m : {&w.pool_reserved, &w.pad_reserved}) {
            h.u32(static_cast<uint32_t>(m->size()));
            for (const auto& [k, v] : *m) {
                h.i32(k);
                h.i32(v);
            }
        }
        records(w.statuses);
        h.u32(static_cast<uint32_t>(w.globals.size()));
        for (const auto& [k, v] : w.globals) {
            h.str(k);
            lua::hash_global_value(h, v);  // L1 final: same bytes for non-table values
        }
    }
    {
        ALAMO_PROFILE_SCOPE("crc.ai.bridge");
        w.bridge.hash(h);
    }
    h.u64(w.orders);
    h.u64(w.rejected);
    if (!w.attack_pos.empty()) {  // only once a land Enable_Attack_Positioning ran (base FoC never calls it)
        h.u8(0xA7);
        records(w.attack_pos);
    }
    if (w.cfg.ai_lane) {  // the AI-owned stream is AI state (both instances: the free one drives AI decisions too)
        h.u32(w.cfg.k_ai);
        w.own_rng.synced().hash(h);
        w.own_rng.free().hash(h);
    }
}

void TacticalAiWorld::register_crc(CrcRegistry& registry, const std::string& name) const {
    registry.add(name, [this](StateHasher& h) { hash(h); });
}

// ================================================================ N1 save / load (tactical_ai.hpp)

namespace {

// Lane off / lane on pairs: 14 / 15 add the pad_occupied fact (b0416); 16 / 17 the PP contrast entries, layer flags and
// re-test byte (skai t15); 18 / 19 the attack-positioning records and the PPs' Lua-released pool keys (mcx6 t06); 20 / 21
// the PPs' escrow block (b0147: net cost, escrow, TacticalBuild picks) and a pending solve's net cost; 22 / 23 the script
// block (#911: the Prevent_AI_Usage pending ids, each AI player's Set_Difficulty level); 24 / 25 the pending
// free-store and plan service snapshots (#1654). Only the current pair is read
// (docs/DECISIONS.md "Save versions: only the current one until 1.0"; #960); both are current writes.
constexpr uint32_t kTacticalAiLaneSaveVersion = 25;  // plus the AI-lane block (k_ai, the AI-owned GameRandom)
constexpr uint32_t kTacticalAiSaveVersion = 24;  // 2: six space free-store facts; 3: re-projection stamp; 4: flood sets;
                                                 // 5: refixf t06 space reinforcement status fields; 6: a1g t01 PP+0x100,
                                                 // entry +0x30 moved into the free store; 7: S7 t20/t21/t15 A1 (no had_units /
                                                 // no_units_sent; ambush / ability status fields); 8: a1j t01 land
                                                 // reinforcement status (landings in flight, saved removable flag); 9: OPT3
                                                 // t04 the in-flight background land path recompute; 10: OPT2 t10
                                                 // the pending slot-10 solves (plans + results); 11: q6 object
                                                 // Attack_Move block (target owner, arrived unit count); 12: q6 t19
                                                 // 0x5680b0 fact, hero-clash byte, block pending list
// Between updates a snapshot is either empty or partway through an ascending ID list, on a batch boundary.
bool valid_service(const PendingService& s, uint32_t batch) {
    if (s.ids.empty()) return s.cursor == 0 && s.batch == 0;
    if (s.batch != batch || s.cursor == 0 || s.cursor >= s.ids.size() || s.cursor % batch != 0) return false;
    int32_t last = 0;
    for (const int32_t id : s.ids) {
        if (id <= last) return false;
        last = id;
    }
    return true;
}

// limit: guard save decode: nested AI global value depth, refuses
constexpr int kMaxGlobalDepth = 32;
// Lower bounds of one record (count checks only).
constexpr size_t kPlanBytes = 4 + 4 + 4 + 4 + 4 + 4 + 4 + 4 + 3 + 4 + 1;
constexpr size_t kTfBytes = 4 + 4 + 4 + 4 + 4 + 1 + 4 + 4 + 4 + 4 + 4;
constexpr size_t kStatusBytes = 4 + 4 + 4 + 1 + 1 + 1 + 8 + 8 + 12 + 4 + 12 + 8 + 4 + 1 + 1 + 4 + 4 + 4 + 1 + 4 + 4 + 4 + 1;


void put_value(ByteWriter& w, const lua::AiGlobalValue& v) {
    w.u8(static_cast<uint8_t>(v.kind));
    w.f64(v.number);
    w.str(v.text);
    if (v.kind == lua::AiGlobalValue::Table) {
        io::put_count(w, v.keys.size());
        for (size_t i = 0; i < v.keys.size(); ++i) {
            put_value(w, v.keys[i]);
            put_value(w, i < v.values.size() ? v.values[i] : lua::AiGlobalValue{});
        }
    }
}

bool get_value(ByteReader& r, lua::AiGlobalValue& v, int depth) {
    const uint8_t kind = r.u8();
    if (kind > lua::AiGlobalValue::Table || depth > kMaxGlobalDepth) r.fail();
    v.kind = static_cast<lua::AiGlobalValue::Kind>(kind);
    v.number = r.f64();
    v.text = r.str();
    v.keys.clear();
    v.values.clear();
    if (r.ok() && v.kind == lua::AiGlobalValue::Table) {
        const uint32_t n = io::count(r, 26);
        v.keys.resize(n);
        v.values.resize(n);
        for (uint32_t i = 0; i < n && r.ok(); ++i)
            if (!get_value(r, v.keys[i], depth + 1) || !get_value(r, v.values[i], depth + 1)) return false;
    }
    return r.ok();
}

void put_int_map(ByteWriter& w, const std::map<int32_t, int32_t>& m) {
    io::put_count(w, m.size());
    for (const auto& [k, v] : m) {
        w.i32(k);
        w.i32(v);
    }
}

bool get_int_map(ByteReader& r, std::map<int32_t, int32_t>& out) {
    std::map<int32_t, int32_t> m;
    const uint32_t n = io::count(r, 8);
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        const int32_t k = r.i32();
        const int32_t v = r.i32();
        if (!r.ok() || (!m.empty() && m.rbegin()->first >= k)) return io::bad(r);
        m.emplace_hint(m.end(), k, v);
    }
    if (!r.ok()) return false;
    out = std::move(m);
    return true;
}

// Every AI VM carries this world's four host pointers (registry light userdata; prepare() / instantiate attach them).
// LuaVm::read keeps the blank VM's attachments, so this normally changes nothing; only pointers that differ are
// re-attached (attach_ai_host also rewrites the script id, which the restored Lua state already holds).
void rebind_vm(TacticalAiWorld::Impl& m, lua::LuaVm& vm, int32_t script_id) {
    if (lua::player_world(vm) != &m.world) lua::attach_player_world(vm, &m.world);
    if (lua::attached_object_bridge(vm) != &m.bridge) lua::attach_object_bridge(vm, &m.bridge);
    if (lua::ai_host(vm) != static_cast<lua::AiScriptHost*>(&m)) lua::attach_ai_host(vm, &m, script_id);
    if (lua::ai_tactical_host(vm) != static_cast<lua::AiTacticalScriptHost*>(&m)) lua::attach_ai_tactical_host(vm, &m);
}

}  // namespace

void TacticalAiWorld::write(ByteWriter& w) const {
    const Impl& m = *impl_;
    // The records' fields come from their field lists (tactical_ai_records.hpp).
    io::SaveWriter out(w, &m.store);
    // an AI-lane world writes version 15 with its lane block; with the lane off the bytes are version 14's.
    w.u32(m.cfg.ai_lane ? kTacticalAiLaneSaveVersion : kTacticalAiSaveVersion);
    if (m.cfg.ai_lane) {
        w.u32(m.cfg.k_ai);
        m.own_rng.write(w);
    }
    // ---- shape ----
    io::put_count(w, m.ai.size());
    for (const auto& a : m.ai) w.boolean(a != nullptr);
    io::put_count(w, m.library.plans.size());
    io::put_count(w, m.runtime->plan_count());
    w.u8(static_cast<uint8_t>(m.cfg.mode));
    // ---- counters ----
    w.i64(m.now);
    w.u32(m.mode_frame);
    w.i32(m.current_plan);
    for (const int32_t c : {m.next_plan, m.next_tf, m.next_status, m.next_pp}) w.i32(c);
    w.u64(m.orders);
    w.u64(m.rejected);
    m.gate.write(w);
    // ---- the last update's snapshot ----
    m.w.write(w);
    out.list(m.facts, io::In::Save, io::kFactBytes, io::visit_each);
    io::put_count(w, m.prev.size());
    for (const auto& [id, owner] : m.prev) {
        w.i32(id);
        w.i32(owner);
    }
    // ---- shared perception (length-prefixed: read in place as the last fallible step) ----
    {
        ByteWriter pw;
        m.perc.write(pw);
        io::put_count(w, pw.size());
        w.raw(pw.bytes());
    }
    // ---- Lua world, object bridge, GlobalValue map, '#' reseed names ----
    m.world.write(w);
    m.bridge.write(w);
    io::put_count(w, m.globals.size());
    for (const auto& [k, v] : m.globals) {
        w.str(k);
        put_value(w, v);
    }
    io::put_count(w, m.handle_name_crc.size());
    for (const auto& [h, c] : m.handle_name_crc) {
        w.i32(h);
        w.u32(c);
    }
    // ---- AI players ----
    for (const auto& a : m.ai) {
        if (!a) continue;
        const PlayerAi& p = *a;
        p.list.write(w);
        out.list(p.slots, io::In::Both, io::kSlotBytes, io::visit_each);
        p.ctx.write(w);
        p.fs.write(w);
        p.sched.write(w);
        w.boolean(p.fs_vm != nullptr);
        if (p.fs_vm) lua::write_vm_image(w, *p.fs_vm);
        out.list(p.bonuses, io::In::Both, io::kBonusBytes, io::visit_each);
        io::put_count(w, p.floods.size());
        for (const auto& [key, f] : p.floods) {
            w.i32(key.first);
            w.u8(key.second);
            w.u32(f.stamp);
            io::put_vec(w, f.zones);
        }
        w.boolean(p.paths_built);
        w.i32(p.next_recompute);
        if (p.paths_built) p.paths.write(w);
        w.boolean(p.path_job.in_flight());  // 8: OPT3 t04, the in-flight background path recompute
        if (p.path_job.in_flight()) {
            w.i64(p.path_job.kick_frame());
            w.i64(p.path_job.ready_frame());
            io::put_vec(w, p.path_pend);
        }
        // 10: OPT2 t10, the pending slot-10 solves. Their job is pure, so the save waits for it and writes the results
        // (smaller than the inputs); the loaded run applies them on the goal system's saved ready frame.
        const bool pending = p.ctx.goals.accept_pending();
        w.boolean(pending);
        if (pending) {
            p.fetch_pp();
            io::put_vec(w, p.pp_plans);
            out.list(p.pp_out, io::In::Save, io::kPpResultBytes, io::visit_each);
        }
    }
    // A map of records: count, then each id and the record's saved fields.
    auto records = [&](const auto& map, auto&& after) {
        io::put_count(w, map.size());
        for (const auto& [id, rec] : map) {
            w.i32(id);
            visit(out, rec);
            after(rec);
        }
    };
    auto nothing = [](const auto&) {};
    // ---- plans (each followed by its VM) ----
    records(m.plans, [&](const PlanInstance& pi) {
        w.boolean(pi.vm != nullptr);
        if (pi.vm) lua::write_vm_image(w, *pi.vm);
    });
    records(m.tfs, nothing);       // ---- task forces ----
    records(m.statuses, nothing);  // ---- blocking statuses ----
    records(m.pps, nothing);       // ---- PotentialPlans + reservations ----
    put_int_map(w, m.pool_reserved);
    put_int_map(w, m.pad_reserved);
    // ---- opportunity-fire subscriptions (AiScriptHost's lists; task-force ids are < next_tf) ----
    std::vector<int32_t> subscribed;
    for (int32_t t = 0; t < m.next_tf; ++t)
        if (const std::vector<int32_t>* s = m.opportunity_fire_subscriptions(t); s && !s->empty()) subscribed.push_back(t);
    io::put_count(w, subscribed.size());
    for (const int32_t t : subscribed) {
        w.i32(t);
        io::put_vec(w, *m.opportunity_fire_subscriptions(t));
    }
    // ---- plan runtime pools (a still-pristine VM by digest), created counter, Script_ evaluators ----
    const PlanScriptRuntime& rt = *m.runtime;
    for (uint32_t p = 0; p < rt.plan_count(); ++p) {
        const auto& pool = rt.pool(p);
        io::put_count(w, pool.size());
        for (const auto& vm : pool) {
            const bool pristine = vm.get() == rt.pristine(p);
            w.boolean(pristine);
            if (pristine)
                w.u64(rt.pristine_digest(p));
            else
                lua::write_vm_image(w, *vm);
        }
    }
    w.u64(static_cast<uint64_t>(rt.vms_created()));
    const auto& evals = m.scripts.loaded_vms();
    io::put_count(w, evals.size());
    for (const auto& [key, e] : evals) {
        w.str(key);
        w.str(e.name);
        lua::write_vm_image(w, *e.vm);
    }
    io::put_count(w, m.scripts.missing().size());
    for (const std::string& s : m.scripts.missing()) w.str(s);
    // ---- mcx6 t06 (version 18 / 19): attack-positioning records (ascending id), PPs with Lua-released pool keys ----
    records(m.attack_pos, nothing);
    uint32_t released = 0;
    for (const auto& [id, pp] : m.pps) released += pp.lua_released.empty() ? 0u : 1u;
    io::put_count(w, released);
    for (const auto& [id, pp] : m.pps)
        if (!pp.lua_released.empty()) {
            w.i32(id);
            io::put_vec(w, pp.lua_released);
        }
    // ---- b0147 (version 20 / 21): PPs with a net cost, an escrow or TacticalBuild picks (ascending id) ----
    uint32_t held = 0;
    for (const auto& [id, pp] : m.pps) held += pp.net != 0.0f || pp.escrow != 0.0f || !pp.buys.empty() ? 1u : 0u;
    io::put_count(w, held);
    for (const auto& [id, pp] : m.pps)
        if (pp.net != 0.0f || pp.escrow != 0.0f || !pp.buys.empty()) {
            w.i32(id);
            w.f32(pp.net);
            w.f32(pp.escrow);
            io::put_count(w, pp.buys.size());
            for (const auto& [type, pad] : pp.buys) w.i32(type).i32(pad);
        }
    // ---- #911 (version 22 / 23): Prevent_AI_Usage ids not perceived yet (ascending), each AI player's difficulty ----
    io::put_vec(w, m.unadmit_pending);
    for (const auto& a : m.ai)
        if (a) w.i32(a->difficulty);
    for (const auto& a : m.ai) {
        if (!a) continue;
        visit(out, a->pending_units);
        visit(out, a->pending_plans);
    }
}

bool TacticalAiWorld::read(ByteReader& r) {
    Impl& m = *impl_;
    // the snapshot store is refreshed from the restored battle store (battle.ai is read last), so the saved
    // handles resolve against it; it is not saved state (every publish() copies it again).
    if (m.snap_store) *m.snap_store = *m.live_store;
    const size_t lib = m.library.plans.size();
    const size_t goal_types = m.defs.goals.size();
    const auto mi = static_cast<size_t>(ai_mode_of(m.cfg.mode));
    // The lane-on version (its lane block follows) loads only into an AI-lane world; the lane-off version also loads into
    // an AI-lane world, which then keeps its configured k_ai and its stream from the start seeds (the bench and harness
    // saves).
    const uint32_t version = r.u32();
    const bool current = m.cfg.ai_lane ? save_version_current("battle.ai (TacticalAiWorld)", version, {kTacticalAiSaveVersion, kTacticalAiLaneSaveVersion})
                                       : save_version_current("battle.ai (TacticalAiWorld)", version, {kTacticalAiSaveVersion});
    if (!r.ok() || !current) return io::bad(r);
    const bool lane_image = version == kTacticalAiLaneSaveVersion;
    // The records' fields come from their field lists (tactical_ai_records.hpp).
    io::SaveReader in(r, &m.store);
    uint32_t saved_k_ai = m.cfg.k_ai;
    GameRandom saved_lane_rng = m.own_rng;
    if (lane_image) {
        saved_k_ai = r.u32();
        if (!r.ok() || saved_k_ai == 0 || !saved_lane_rng.read(r)) return io::bad(r);
    }
    // ---- shape: the loader rebuilt the same session ----
    if (r.u32() != m.ai.size() || !r.ok()) return io::bad(r);
    for (const auto& a : m.ai)
        if (r.boolean() != (a != nullptr) || !r.ok()) return io::bad(r);
    if (r.u32() != lib || r.u32() != m.runtime->plan_count() || r.u8() != static_cast<uint8_t>(m.cfg.mode) || !r.ok())
        return io::bad(r);
    auto valid_ai = [&m](int32_t p) { return m.player_ai(p) != nullptr; };
    // ---- counters ----
    const int64_t saved_now = r.i64();
    const uint32_t saved_mode_frame = r.u32();
    const int32_t saved_current_plan = r.i32();
    std::array<int32_t, 4> next{};
    for (int32_t& c : next) c = r.i32();
    const uint64_t saved_orders = r.u64(), saved_rejected = r.u64();
    if (!r.ok() || next[0] < 1 || next[1] < 0 || next[2] < 0 || next[3] < 0) return io::bad(r);
    AiEnableGate new_gate = m.gate;
    if (!new_gate.read(r)) return false;
    // ---- the last update's snapshot ----
    PerceptionWorld new_w;
    uint32_t type_count = 0;
    uint64_t types_digest = 0;
    if (!new_w.read(r, type_count, types_digest)) return false;
    if (!m.w.types.empty() && !io::saved_types_match(type_count, types_digest, m.w.types.size(), m.w.types_digest()))  // #144
        return io::bad(r);
    std::vector<TacticalAiObject> new_facts;
    in.list(new_facts, io::In::Save, io::kFactBytes, io::visit_each);
    if (!r.ok() || new_facts.size() != new_w.objects.size()) return io::bad(r);  // facts[i] belongs to objects[i]
    std::vector<std::pair<int32_t, int32_t>> new_prev(io::count(r, 8));
    for (size_t i = 0; i < new_prev.size(); ++i) {
        new_prev[i].first = r.i32();
        new_prev[i].second = r.i32();
        if (i > 0 && new_prev[i - 1].first >= new_prev[i].first) r.fail();  // ascending ids (binary searched)
    }
    const std::span<const uint8_t> perc_image = lua::take_vm_image(r);
    if (!r.ok()) return false;
    // ---- Lua world, object bridge, GlobalValue map, '#' reseed names ----
    lua::LuaPlayerWorld new_world = m.world;
    if (!new_world.read(r)) return false;
    lua::ObjectBridge new_bridge = m.bridge;
    if (!new_bridge.read(r)) return false;
    std::map<std::string, lua::AiGlobalValue> new_globals;
    {
        const uint32_t n = io::count(r, 17);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            std::string k = r.str();
            lua::AiGlobalValue v;
            if (!get_value(r, v, 0)) return false;
            if (!new_globals.empty() && !(new_globals.rbegin()->first < k)) return io::bad(r);
            new_globals.emplace_hint(new_globals.end(), std::move(k), std::move(v));
        }
    }
    std::map<int32_t, uint32_t> new_names;
    {
        const uint32_t n = io::count(r, 8);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            const int32_t h = r.i32();
            const uint32_t c = r.u32();
            if (!r.ok() || (!new_names.empty() && new_names.rbegin()->first >= h)) return io::bad(r);
            new_names.emplace_hint(new_names.end(), h, c);
        }
    }
    if (!r.ok()) return false;
    // ---- AI players ----
    struct StagedPlayer {
        TacticalTargetList list{TacticalMode::Land};
        std::vector<Slot> slots;
        AiContext ctx{AiMode::Land};
        TacticalFreeStore fs;
        FreeStoreSchedule sched;
        PendingService pending_units, pending_plans;
        bool has_fs = false;
        std::unique_ptr<lua::LuaVm> fs_vm;
        std::vector<PendingBonus> bonuses;
        std::map<std::pair<int32_t, uint8_t>, PlayerAi::FloodSet> floods;
        bool paths_built = false;
        int32_t next_recompute = 0;
        ZoneGraph paths;
        bool path_in_flight = false;  // OPT3 t04
        int64_t path_kick = 0, path_ready = 0;
        std::vector<uint32_t> path_pend;
        bool pp_pending = false;  // OPT2 t10
        std::vector<uint32_t> pp_plans;
        std::vector<TacticalPpResult> pp_out;
    };
    std::vector<StagedPlayer> staged(m.ai.size());
    for (size_t i = 0; i < m.ai.size(); ++i) {
        if (!m.ai[i]) continue;
        PlayerAi& pa = *m.ai[i];
        StagedPlayer& sp = staged[i];
        sp.list = pa.list;
        if (!sp.list.read(r)) return false;
        in.list(sp.slots, io::In::Both, io::kSlotBytes, io::visit_each);
        if (!r.ok()) return false;
        sp.ctx = pa.ctx;
        if (!sp.ctx.read(r)) return false;
        for (const auto* v : {&sp.ctx.goals.active(), &sp.ctx.goals.proposed()})
            for (const auto& cat : *v)
                for (const Goal& g : cat)
                    if (g.target < -1 || (g.target >= 0 && static_cast<size_t>(g.target) >= sp.slots.size()) ||
                        (g.plan != kAiNone && g.plan >= lib))
                        return io::bad(r);
        if (!sp.fs.read(r) || !sp.sched.read(r)) return false;
        sp.has_fs = r.boolean();
        if (!r.ok()) return false;
        if (sp.has_fs) {
            const std::span<const uint8_t> img = lua::take_vm_image(r);
            if (!r.ok()) return false;
            sp.fs_vm = m.runtime->blank_vm(pa.type->free_store_script[mi]);
            if (!lua::restore_vm_image(img, *sp.fs_vm)) return io::bad(r);
            rebind_vm(m, *sp.fs_vm, kFreeStoreScriptBase + pa.player);
        }
        in.list(sp.bonuses, io::In::Both, io::kBonusBytes, io::visit_each);
        for (const PendingBonus& b : sp.bonuses)
            if (b.goal_type >= goal_types) r.fail();
        const uint32_t nf = io::count(r, 4 + 1 + 4 + 4);
        for (uint32_t k = 0; k < nf && r.ok(); ++k) {
            const int32_t zone = r.i32();
            const uint8_t level = r.u8();
            PlayerAi::FloodSet f;
            f.stamp = r.u32();
            if (!io::get_vec(r, f.zones)) return false;
            for (const uint32_t z : f.zones)
                if (z >= m.zones.size()) return io::bad(r);
            if (zone < 0 || static_cast<uint32_t>(zone) >= m.zones.size() || level > static_cast<uint8_t>(Reachability::AnyThreat))
                return io::bad(r);
            sp.floods[{zone, level}] = std::move(f);
        }
        sp.paths_built = r.boolean();
        sp.next_recompute = r.i32();
        if (!r.ok()) return false;
        if (sp.paths_built) {
            sp.paths = m.zones;  // the player's graph is a copy of the battle's, re-weighted by its threat
            if (!sp.paths.read(r)) return false;
        }
        sp.path_in_flight = r.boolean();
        if (sp.path_in_flight) {
            sp.path_kick = r.i64();
            sp.path_ready = r.i64();
            if (!io::get_vec(r, sp.path_pend)) return false;
            if (!sp.paths_built || sp.path_ready < sp.path_kick || sp.path_pend.size() != m.zones.size()) return io::bad(r);
        }
        sp.pp_pending = r.boolean();
        if (sp.pp_pending) {
            if (!io::get_vec(r, sp.pp_plans)) return false;
            in.list(sp.pp_out, io::In::Save, io::kPpResultBytes, io::visit_each);
            for (const uint32_t pl : sp.pp_plans)
                if (pl >= m.library.plans.size()) return io::bad(r);
            if (!r.ok() || sp.pp_out.size() != sp.pp_plans.size() || !sp.ctx.goals.accept_pending()) return io::bad(r);
        } else if (sp.ctx.goals.accept_pending()) {
            return io::bad(r);
        }
    }
    // ---- plans ----
    std::map<int32_t, PlanInstance> new_plans;
    {
        const uint32_t n = io::count(r, kPlanBytes);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            PlanInstance pi;
            pi.id = r.i32();
            visit(in, pi);
            const bool has_vm = r.boolean();
            if (!r.ok() || !has_vm || !valid_ai(pi.player) || pi.plan >= lib || pi.plan >= m.runtime->plan_count() ||
                pi.goal_type >= goal_types || pi.id < 1 || pi.id >= next[0] || pi.slot < -1 ||
                (pi.slot >= 0 && static_cast<size_t>(pi.slot) >= staged[static_cast<size_t>(pi.player)].slots.size()) ||
                (!new_plans.empty() && new_plans.rbegin()->first >= pi.id))
                return io::bad(r);
            const std::span<const uint8_t> img = lua::take_vm_image(r);
            if (!r.ok()) return false;
            pi.vm = m.runtime->blank_vm(m.runtime->plan_name(pi.plan));
            if (!lua::restore_vm_image(img, *pi.vm)) return io::bad(r);
            rebind_vm(m, *pi.vm, pi.id);
            const int32_t id = pi.id;
            new_plans.emplace_hint(new_plans.end(), id, std::move(pi));
        }
    }
    // ---- task forces ----
    std::map<int32_t, TfRec> new_tfs;
    {
        const uint32_t n = io::count(r, kTfBytes);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            TfRec t;
            t.id = r.i32();
            visit(in, t);
            if (!r.ok() || !valid_ai(t.player) || t.id < 0 || t.id >= next[1] || (!new_tfs.empty() && new_tfs.rbegin()->first >= t.id))
                return io::bad(r);
            if (const auto pit = new_plans.find(t.plan);
                pit != new_plans.end() && t.def >= m.library.plans[pit->second.plan].task_forces.size())
                return io::bad(r);
            const int32_t id = t.id;
            new_tfs.emplace_hint(new_tfs.end(), id, std::move(t));
        }
    }
    // ---- blocking statuses ----
    std::map<int32_t, StatusRec> new_statuses;
    {
        const uint32_t n = io::count(r, kStatusBytes);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            StatusRec s;
            s.id = r.i32();
            visit(in, s);
            if (!r.ok() || s.id < 0 || s.id >= next[2] || (!new_statuses.empty() && new_statuses.rbegin()->first >= s.id))
                return io::bad(r);
            const int32_t id = s.id;
            new_statuses.emplace_hint(new_statuses.end(), id, s);
        }
    }
    // ---- PotentialPlans + reservations ----
    std::map<int32_t, TacPpRec> new_pps;
    {
        const uint32_t n = io::count(r, 16);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            const int32_t id = r.i32();
            TacPpRec pp;
            visit(in, pp);
            if (!r.ok() || !valid_ai(pp.player) || (pp.plan != kAiNone && pp.plan >= lib) || id < 0 || id >= next[3] ||
                (!new_pps.empty() && new_pps.rbegin()->first >= id))
                return io::bad(r);
            new_pps.emplace_hint(new_pps.end(), id, std::move(pp));
        }
    }
    std::map<int32_t, int32_t> new_pool_reserved, new_pad_reserved;
    if (!r.ok() || !get_int_map(r, new_pool_reserved) || !get_int_map(r, new_pad_reserved))
        return false;
    // ---- opportunity-fire subscriptions ----
    std::vector<std::pair<int32_t, std::vector<int32_t>>> new_subs(io::count(r, 8));
    for (size_t i = 0; i < new_subs.size(); ++i) {
        new_subs[i].first = r.i32();
        if (!r.ok() || !io::get_vec(r, new_subs[i].second)) return false;
        std::vector<int32_t> sorted = new_subs[i].second;
        std::sort(sorted.begin(), sorted.end());
        if (new_subs[i].first < 0 || new_subs[i].first >= next[1] || (i > 0 && new_subs[i - 1].first >= new_subs[i].first) ||
            sorted.empty() || std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
            return io::bad(r);  // ascending task forces, non-empty lists of distinct types (add refuses duplicates)
    }
    // ---- plan runtime pools, created counter, Script_ evaluators ----
    std::vector<std::vector<std::unique_ptr<lua::LuaVm>>> pools(m.runtime->plan_count());
    std::vector<std::unique_ptr<lua::LuaVm>> legacy(pools.size());  // pre-mcx6 pristine VMs (legacy_pristine)
    for (uint32_t p = 0; p < pools.size(); ++p) {
        const uint32_t n = io::count(r, 5);
        bool pristine_named = false;
        for (uint32_t k = 0; k < n && r.ok(); ++k) {
            if (r.boolean()) {  // this session's own pristine VM of the plan (restore_pools keeps it at this slot)
                const uint64_t digest = r.u64();
                if (!r.ok() || pristine_named || !m.runtime->pristine(p)) return io::bad(r);
                pristine_named = true;
                if (m.runtime->pristine_digest(p) != digest) {  // a pre-mcx6 save: its pristine VM had the old require
                    legacy[p] = m.runtime->legacy_pristine(p, m.defs, digest);
                    if (!legacy[p]) return io::bad(r);
                }
                pools[p].push_back(nullptr);
                continue;
            }
            const std::span<const uint8_t> img = lua::take_vm_image(r);
            if (!r.ok()) return false;
            std::unique_ptr<lua::LuaVm> vm = m.runtime->blank_vm(m.runtime->plan_name(p));
            if (!lua::restore_vm_image(img, *vm)) return io::bad(r);
            rebind_vm(m, *vm, -1);
            pools[p].push_back(std::move(vm));
        }
    }
    const uint64_t created = r.u64();
    std::map<std::string, ScriptEvaluators::Loaded> evals;
    {
        const uint32_t n = io::count(r, 12);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            std::string key = r.str();
            ScriptEvaluators::Loaded e;
            e.name = r.str();
            const std::span<const uint8_t> img = lua::take_vm_image(r);
            if (!r.ok() || key != ai_upper_copy(e.name) || (!evals.empty() && !(evals.rbegin()->first < key))) return io::bad(r);
            e.vm = m.runtime->blank_vm(e.name);
            if (!lua::restore_vm_image(img, *e.vm)) return io::bad(r);
            rebind_vm(m, *e.vm, -1);
            evals.emplace_hint(evals.end(), std::move(key), std::move(e));
        }
    }
    std::set<std::string> missing;
    {
        const uint32_t n = io::count(r, 4);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            std::string s = r.str();
            if (!r.ok() || (!missing.empty() && !(*missing.rbegin() < s))) return io::bad(r);
            missing.emplace_hint(missing.end(), std::move(s));
        }
    }
    if (!r.ok()) return false;
    // ---- attack-positioning records, Lua-released pool keys ----
    std::map<int32_t, AttackPositioning> new_attack_pos;
    {
        const uint32_t n = io::count(r, 4 + 1 + 4 + 1 + 12);
        for (uint32_t i = 0; i < n && r.ok(); ++i) {
            const int32_t id = r.i32();
            AttackPositioning a;
            visit(in, a);
            if (!r.ok() || (!new_attack_pos.empty() && new_attack_pos.rbegin()->first >= id)) return io::bad(r);
            new_attack_pos.emplace_hint(new_attack_pos.end(), id, a);
        }
        const uint32_t np = io::count(r, 8);
        int32_t last = -1;
        for (uint32_t i = 0; i < np && r.ok(); ++i) {
            const int32_t id = r.i32();
            std::vector<int32_t> keys;
            if (!r.ok() || !io::get_vec(r, keys)) return false;
            const auto pit = new_pps.find(id);
            if (id <= last || pit == new_pps.end() || keys.empty() || !std::is_sorted(keys.begin(), keys.end()) ||
                std::adjacent_find(keys.begin(), keys.end()) != keys.end())
                return io::bad(r);
            last = id;
            pit->second.lua_released = std::move(keys);
        }
        if (!r.ok()) return false;
    }
    // ---- b0147: the PPs' escrow block ----
    {
        const uint32_t ne = io::count(r, 4 + 4 + 4 + 4);
        int32_t last = -1;
        for (uint32_t i = 0; i < ne && r.ok(); ++i) {
            const int32_t id = r.i32();
            const float net = r.f32(), escrow = r.f32();
            std::vector<std::pair<int32_t, int32_t>> buys(io::count(r, 8));
            for (auto& [type, pad] : buys) {
                type = io::get_type<int32_t>(r);  // #144
                pad = r.i32();
            }
            const auto pit = new_pps.find(id);
            const bool picks_ok = std::all_of(buys.begin(), buys.end(), [](const auto& b) { return b.first >= 0 && b.second >= -1; });
            if (!r.ok() || id <= last || pit == new_pps.end() || !(escrow >= 0.0f) || !picks_ok || (net == 0.0f && escrow == 0.0f && buys.empty()))
                return io::bad(r);
            last = id;
            pit->second.net = net;
            pit->second.escrow = escrow;
            pit->second.buys = std::move(buys);
        }
        if (!r.ok()) return false;
    }
    // ---- #911: the script block ----
    std::vector<int32_t> new_unadmit;
    std::vector<int32_t> new_difficulty(m.ai.size(), -1);  // -1: a slot with no AI player
    {
        if (!io::get_vec(r, new_unadmit)) return false;
        for (size_t i = 1; i < new_unadmit.size(); ++i)
            if (new_unadmit[i - 1] >= new_unadmit[i]) return io::bad(r);  // ascending ids (binary searched)
        for (size_t i = 0; i < m.ai.size(); ++i) {
            if (!m.ai[i]) continue;
            new_difficulty[i] = r.i32();
            if (!r.ok() || new_difficulty[i] < 0 || new_difficulty[i] > 2) return io::bad(r);
        }
    }
    // IDs are looked up at dispatch, not relinked to handles. Removed units and ended plans still occupy their slots.
    for (size_t i = 0; i < m.ai.size(); ++i) {
        if (!m.ai[i]) continue;
        StagedPlayer& sp = staged[i];
        auto& units = sp.pending_units;
        auto& plans = sp.pending_plans;
        visit(in, units);
        visit(in, plans);
        if (!r.ok() || !valid_service(units, unit_batch(units.ids.size())) ||
            !valid_service(plans, plan_batch(plans.ids.size(), sp.ctx.planning_clock)))
            return io::bad(r);
        if (!units.ids.empty() && (!sp.has_fs || units.ids.size() <= kUnslicedUnitLimit ||
                                  std::binary_search(units.ids.begin(), units.ids.end(), objects::kNoObjectId)))
            return io::bad(r);
        for (const int32_t id : plans.ids) {
            const auto it = new_plans.find(id);
            if (id >= next[0] || (it != new_plans.end() && it->second.player != m.ai[i]->player)) return io::bad(r);
        }
    }
    // ---- the shared perception: validated on a probe built like the constructor's, then read in place ----
    {
        TacticalPerception probe;
        probe.init(m.cfg.mode, m.cfg.constants, m.cfg.map, static_cast<uint32_t>(std::max<size_t>(m.cfg.lua_players.size(), 1)),
                   m.cfg.zones);
        ByteReader pr(perc_image);
        if (!probe.read(pr) || !pr.done()) return io::bad(r);
        ByteReader pr2(perc_image);
        if (!m.perc.read(pr2)) return io::bad(r);  // same bytes, same geometry: cannot fail after the probe
    }

    // ---- commit ----
    for (auto& a : m.ai)
        if (a) a->accept_cancel();  // a running solve reads the types moved below (#2154)
    m.now = saved_now;
    m.mode_frame = saved_mode_frame;
    m.current_plan = saved_current_plan;
    const int32_t old_next_tf = m.next_tf;
    m.next_plan = next[0];
    m.next_tf = next[1];
    m.next_status = next[2];
    m.next_pp = next[3];
    m.orders = saved_orders;
    m.rejected = saved_rejected;
    m.gate = new_gate;
    // The PerceptionWorld: everything but this world's types and host callbacks (relink() completes them).
    new_w.types = std::move(m.w.types);
    new_w.object_fogged = std::move(m.w.object_fogged);
    new_w.point_fogged = std::move(m.w.point_fogged);
    new_w.point_blocked = std::move(m.w.point_blocked);
    new_w.inside_shield = std::move(m.w.inside_shield);
    new_w.in_active_base_shield = std::move(m.w.in_active_base_shield);
    new_w.parent_rep_type = std::move(m.w.parent_rep_type);
    new_w.zone_hint = std::move(m.w.zone_hint);
    new_w.nearby_open_pads = std::move(m.w.nearby_open_pads);
    new_w.pad_accepts = std::move(m.w.pad_accepts);
    new_w.hard_points = std::move(m.w.hard_points);
    m.w = std::move(new_w);
    m.relink_types = m.w.types.empty() && type_count > 0;
    m.saved_type_count = type_count;
    m.saved_types_digest = types_digest;
    m.saved_types_remapped = objects::active_type_remap() != nullptr;  // #144: relink() checks nothing then
    m.facts = std::move(new_facts);
    m.prev = std::move(new_prev);
    m.world = std::move(new_world);
    m.bridge = std::move(new_bridge);
    m.globals = std::move(new_globals);
    m.handle_name_crc = std::move(new_names);
    for (size_t i = 0; i < m.ai.size(); ++i) {
        if (!m.ai[i]) continue;
        PlayerAi& pa = *m.ai[i];
        StagedPlayer& sp = staged[i];
        pa.list = std::move(sp.list);
        pa.slots = std::move(sp.slots);
        pa.ctx = std::move(sp.ctx);
        pa.fs = std::move(sp.fs);
        pa.sched = sp.sched;
        pa.pending_units = std::move(sp.pending_units);
        pa.pending_plans = std::move(sp.pending_plans);
        if (sp.has_fs)
            pa.fs_vm = std::move(sp.fs_vm);
        else
            pa.fs_vm.reset();
        pa.bonuses = std::move(sp.bonuses);
        pa.floods = std::move(sp.floods);
        pa.paths_built = sp.paths_built;
        pa.next_recompute = sp.next_recompute;
        pa.path_job.cancel();
        pa.paths = sp.paths_built ? std::move(sp.paths) : ZoneGraph{};
        pa.path_pend = std::move(sp.path_pend);
        if (sp.path_in_flight) pa.start_paths_job(sp.path_kick, sp.path_ready, {});  // again, inline
        pa.pp_plans = std::move(sp.pp_plans);
        pa.pp_out = std::move(sp.pp_out);  // the saved results stand in for the solves
        pa.pp_out_ready = sp.pp_pending;
        // #911: after the goal system (its sleep frames are not saved); a world already at the level keeps its values
        if (new_difficulty[i] >= 0 && new_difficulty[i] != pa.difficulty) m.apply_difficulty(pa, new_difficulty[i]);
    }
    m.unadmit_pending = std::move(new_unadmit);
    m.plans = std::move(new_plans);  // the replaced plan VMs are destroyed (not pooled)
    m.tfs = std::move(new_tfs);
    m.statuses = std::move(new_statuses);
    m.pps = std::move(new_pps);
    m.pool_reserved = std::move(new_pool_reserved);
    m.pad_reserved = std::move(new_pad_reserved);
    m.attack_pos = std::move(new_attack_pos);  // mcx6 t06
    for (int32_t t = 0; t < std::max(old_next_tf, m.next_tf); ++t)  // the reader's own lists, then the saved ones
        if (const std::vector<int32_t>* s = m.opportunity_fire_subscriptions(t); s && !s->empty()) m.tf_opportunity_fire_subscription(t, 2, 0);
    for (const auto& [t, list] : new_subs)
        for (const int32_t hp : list) m.tf_opportunity_fire_subscription(t, 0, hp);
    m.runtime->restore_pools(std::move(pools), static_cast<size_t>(created), std::move(legacy));
    m.scripts.restore(std::move(evals), std::move(missing));
    if (m.cfg.ai_lane) {  // the saved k_ai and stream position
        m.cfg.k_ai = saved_k_ai;
        m.own_rng = saved_lane_rng;
    }
    return true;
}

bool TacticalAiWorld::relink() {
    Impl& m = *impl_;
    if (!m.relink_types) return true;
    PerceptionWorld scratch;
    std::vector<TacticalAiObject> f;
    m.host.fill(scratch, f);
    if (!m.saved_types_remapped && (scratch.types.size() != m.saved_type_count || scratch.types_digest() != m.saved_types_digest))
        return false;
    m.w.types = std::move(scratch.types);
    m.w.story = scratch.story;
    // The callbacks the host installs with the types (its fill() sets them up when the world has no types yet).
    auto take = [](auto& mine, auto& theirs) {
        if (!mine && theirs) mine = std::move(theirs);
    };
    take(m.w.object_fogged, scratch.object_fogged);
    take(m.w.point_fogged, scratch.point_fogged);
    take(m.w.point_blocked, scratch.point_blocked);
    take(m.w.inside_shield, scratch.inside_shield);
    take(m.w.in_active_base_shield, scratch.in_active_base_shield);
    take(m.w.parent_rep_type, scratch.parent_rep_type);
    take(m.w.zone_hint, scratch.zone_hint);
    take(m.w.nearby_open_pads, scratch.nearby_open_pads);
    take(m.w.pad_accepts, scratch.pad_accepts);
    take(m.w.hard_points, scratch.hard_points);
    m.relink_types = false;
    return true;
}

}  // namespace alamo::ai::tactical
