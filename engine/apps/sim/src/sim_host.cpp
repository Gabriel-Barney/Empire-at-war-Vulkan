#include "alamo/sim/sim_host.hpp"
#include "alamo/core/crc_dump.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <limits>

#include "alamo/galactic/campaign.hpp"
#include "alamo/objects/game_object_types.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/ai_bridge.hpp"         // call_global_function / AiEventArg (GameScoring event calls)
#include "alamo/lua/object_bridge.hpp"     // the story's families for the scoring VM
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/script_remaining.hpp"  // L1 bindings: process-wide GlobalValue store
#if defined(ALAMO_LUA_PLAYERS)
#include "alamo/lua/players.hpp"
#endif
#endif

namespace alamo::sim {

namespace cmd = alamo::commands;

namespace {
bool finite(float f) { return f - f == 0.0f; }
// the process-wide CRC cadence new hosts start with (set_default_crc_cadence; alamo_game's main sets it once).
std::atomic<uint32_t> g_crc_every{1};
std::atomic<size_t> g_crc_ring{0};

// The scoring scripts' Lua GetCurrentTime() (0x5428b0, legacy docs/re/BKG1_RE_ANSWERS.md §A.2 [H] for the function; [M] that
// scoring sees it, consequence 4): the frame as a signed int to float, times the float 1/30, widened. The Service gate's
// `now` (GAME_SCORING §2 step 3) stays the float divide. [port] the host frame stands for the current mode's frame.
double scoring_lua_time(uint64_t frame) {
    return static_cast<double>(static_cast<float>(static_cast<int32_t>(frame)) * (1.0f / static_cast<float>(kSimTicksPerSecond)));
}
}  // namespace

SimHost::SimHost(const objects::GameObjectTypes& types, jobs::JobSystem& js, SimConfig cfg)
    : js_(&js),
      cfg_(cfg),
      pf_(jobs::make_parallel_for(js)),
      modes_(types, cfg.players < kMaxPlayers ? cfg.players : kMaxPlayers) {
    if (cfg_.players > kMaxPlayers) cfg_.players = kMaxPlayers;  // the guard (game_modes.hpp); start_galactic refuses above it
    selection_.resize(cfg_.players);
    controllers_.resize(cfg_.players);
    groups_.resize(cfg_.players);
    // Q6: every player may submit orders (a mod's campaign can have more than the scheduler's default 8). Only raised, so
    // sessions of up to 8 players keep their recorded scheduler config.
    if (cfg_.scheduler.max_players < cfg_.players) cfg_.scheduler.max_players = static_cast<uint16_t>(cfg_.players);
    cfg_.scheduler.first_tick = 1;  // the first drain is tick 1 (T2 runs after the frame increment)
    if (cfg_.object_scripts) {  // q6: game-object Lua scripts (object_scripts.hpp)
        object_scripts_ = std::make_unique<ObjectScriptHost>(random_);
#ifdef ALAMO_SIM_HAVE_STORY
        object_scripts_->set_global_values(&globals_.attached, &globals_.fallback);
#endif
    }
    make_pipeline(cfg_.scheduler);
    register_crc();
    crc_every_ = std::max<uint32_t>(1u, g_crc_every.load(std::memory_order_relaxed));
    crc_ring_ = g_crc_ring.load(std::memory_order_relaxed);
    make_recorder();
}

void SimHost::set_default_crc_cadence(uint32_t every, size_t ring) {
    g_crc_every.store(std::max<uint32_t>(1u, every), std::memory_order_relaxed);
    g_crc_ring.store(ring, std::memory_order_relaxed);
}

void SimHost::set_crc_cadence(uint32_t every, size_t ring) {
    crc_every_ = std::max<uint32_t>(1u, every);
    crc_ring_ = ring;
    recorder_->log().checkpoint = crc_every_ > 1 ? crc_every_ : 0;
}

void SimHost::record_crc() {
    recorder_->capture(frame_);
    std::vector<CrcRecord>& r = recorder_->log().records;
    if (crc_ring_ > 0 && r.size() > 2 * crc_ring_) {  // amortised: drop the oldest records once twice the ring is held
        r.erase(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(r.size() - crc_ring_));
        std::vector<uint64_t>& keep = recorder_->log().keep;
        keep.erase(keep.begin(), std::lower_bound(keep.begin(), keep.end(), r.front().tick));
    }
}

void SimHost::capture_crc_now() {
    CrcLog& log = recorder_->log();
    if (!log.records.empty() && log.records.back().tick == frame_) return;
    // An off-checkpoint record after the first goes on the v2 log's keep line, or CrcLog::parse rejects the saved log.
    if (log.checkpoint != 0 && !log.records.empty() && frame_ % log.checkpoint != 0) log.keep.push_back(frame_);
    record_crc();
}

CrcRecord SimHost::snapshot_crc_record() const {
    if (!recorder_) {
        CrcRecord empty;
        empty.tick = frame_;
        return empty;
    }
    return registry_.capture(frame_, pf_);
}

void SimHost::commit_crc_record(CrcRecord rec) {
    if (!recorder_) return;
    CrcLog& log = recorder_->log();
    std::vector<CrcRecord>& r = log.records;
    if (crc_ring_ > 0 && !r.empty() && rec.tick < r.front().tick) return;
    const auto it = std::lower_bound(r.begin(), r.end(), rec.tick,
                                     [](const CrcRecord& a, uint64_t tick) { return a.tick < tick; });
    if (it != r.end() && it->tick == rec.tick) return;
    if (log.systems.size() != registry_.size()) log.systems = registry_.names();
    log.parity_parts = registry_.parity_names();
    const bool first = (it == r.begin());
    auto add_keep = [&log](uint64_t tick) {
        if (log.checkpoint == 0 || tick % log.checkpoint == 0) return;
        const auto kit = std::lower_bound(log.keep.begin(), log.keep.end(), tick);
        if (kit == log.keep.end() || *kit != tick) log.keep.insert(kit, tick);
    };
    if (first && !r.empty()) add_keep(r.front().tick);
    const uint64_t tick = rec.tick;
    r.insert(it, std::move(rec));
    if (!first) add_keep(tick);
    if (crc_ring_ > 0 && r.size() > 2 * crc_ring_) {
        r.erase(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(r.size() - crc_ring_));
        std::vector<uint64_t>& keep = log.keep;
        keep.erase(keep.begin(), std::lower_bound(keep.begin(), keep.end(), r.front().tick));
    }
}

void SimHost::make_pipeline(const cmd::SchedulerConfig& cfg) {
    pipeline_ = std::make_unique<cmd::CommandPipeline>(cfg);
    pipeline_->set_handler([this](uint64_t tick, const cmd::Command& c) { return handle(tick, c); });
    pipeline_->set_crc_hook([this](const void* data, size_t size) {
        StateHasher h;
        h.bytes(data, size);
        batch_crc_ = h.digest();
    });
    if (record_) pipeline_->record_to(record_);
}

void SimHost::register_crc() {
    registry_.add("frame", [this](StateHasher& h) {
        h.u64(frame_);
        const auto depth = static_cast<uint32_t>(modes_.depth());
        h.u32(depth);
        for (uint32_t i = depth; i-- > 0;) modes_.at(i).hash(h);  // bottom -> top
#ifdef ALAMO_SIM_HAVE_STORY
        if (globals_.attached.size() != 0) globals_.attached.hash(h);  // Int-final: the session GlobalValue table, once used
#endif
    });
    registry_.add("objects", [this](StateHasher& h) {
        const auto depth = static_cast<uint32_t>(modes_.depth());
        crc_fields(h, [&](auto fields) {
            fields.item("stack", 0);
            fields.u32("depth", depth);
            for (uint32_t i = depth; i-- > 0;) {
                fields.item("mode", i);
                fields.u8("kind", static_cast<uint8_t>(modes_.at(i).kind()));
                modes_.at(i).primary().hash_state(h);
            }
        });
    });
    registry_.add("galactic.state", [this](StateHasher& h) {
        const GalacticMode* g = modes_.empty() ? nullptr : dynamic_cast<const GalacticMode*>(&modes_.at(modes_.depth() - 1));
        const galactic::GalacticSim* s = g ? g->sim() : nullptr;
        h.boolean(s != nullptr);
        if (s) s->hash_state(h);
    });
    registry_.add("spatial", [this](StateHasher& h) {
        const TacticalMode* tm = modes_.top_tactical();
        h.boolean(tm != nullptr);
        if (tm) tm->trees().hash_state([&h](const void* d, size_t n) { h.bytes(d, n); });
    });
    registry_.add("players", [this](StateHasher& h) {
        h.u32(cfg_.players);
        for (uint32_t p = 0; p < cfg_.players; ++p) {
            h.u32(static_cast<uint32_t>(selection_[p].size()));
            for (ObjectId id : selection_[p]) h.i32(id);
        }
        if (groups_used_)  // P host: control groups, once assigned
            for (uint32_t p = 0; p < cfg_.players; ++p)
                for (const std::vector<ObjectId>& g : groups_[p]) {
                    h.u32(static_cast<uint32_t>(g.size()));
                    for (ObjectId id : g) h.i32(id);
                }
    });
    registry_.add("rng", [this](StateHasher& h) { random_.hash(h); });
    registry_.add("commands", [this](StateHasher& h) { h.u64(batch_crc_); });
    if (cfg_.story_crc)
        registry_.add("story", [this](StateHasher& h) {
            h.boolean(story_ != nullptr);
            if (story_) story_->hash(h);
        });
    registry_.add_parity("objects.parity", [this] {
        const GameMode* t = modes_.top();
        return t ? t->primary().parity_crc() : 0u;
    });
    registry_.add_parity("rng.parity", [this] { return parity_rng_crc(random_.synced().state()); });
}

// ------------------------------------------------------------------------------------- mode stack
GameMode& SimHost::start_game(ModeKind kind) {
    if (modes_.empty()) {
        // New session: FrameSynchronizer reset (frame 0), synced RNG seeded, id counter reset.
        if (object_scripts_) object_scripts_->set_presentation(nullptr);  // #918: before the story's log goes
        story_.reset();
        if (session_used_) {
            frame_ = 0;
            batch_crc_ = 0;
            make_pipeline(cfg_.scheduler);
            make_recorder();
            for (auto& s : selection_) s.clear();
            for (auto& pg : groups_)  // P host: control groups
                for (auto& g : pg) g.clear();
            groups_used_ = false;
        }
        session_used_ = true;
#ifdef ALAMO_SIM_HAVE_STORY
        globals_.fallback.clear();  // L1 bindings: GlobalValue is cleared for a new game (L1_S4_REMAINING §1.5)
        globals_.attached.clear();                // Int-final: the session-wide table too
#endif
        pacing_.reset();
        last_present_ms_ = 0;
        random_.seed_session(cfg_.seed);
        // #1470: single-player Lua uses ranged Free_Random for generated fleets. Derive a separate
        // stream after replay_from has supplied the session seed. A nested battle continues both.
        random_.seed_free(cfg_.free_seed.value_or(cfg_.seed ^ 0x12345678u));
        modes_.reset_ids();
        scoring_scaffold_ = false;  // scoring_map_battle marks the new session again
    }
    const bool new_session = modes_.empty();
    if (ship_names_) ship_names_->start_game(new_session);  // Start_Game resets the name lists' cursors
    GameMode& m = modes_.push(kind);
    // --- OI objects: behaviour Initialise draws its first due frame from the synced RNG (TACTICAL_GAPS 6.4);
    //     primary store only (the secondary store is local / cosmetic) ---
    m.primary().bind_sync_rng(&random_.synced());
    // --- end OI objects ---
    if (new_session) create_scoring(m);  // before the players are set up and the plots load
    if (object_scripts_) {  // q6: scripts attach to every object the mode's primary store creates from now on
        if (new_session) {
            object_players_.reset();
            object_scripts_->set_campaign(kind == ModeKind::Galactic);
        }
        object_scripts_->mode_pushed(m);
    }
    pacing_.select_active(m.tactical());
    pacing_.set_stopped(false);
    if (story_ && m.tactical()) story_->host_event(StoryHostEvent::TacticalStarted, frame_);
    return m;
}

void SimHost::set_ship_names(std::unique_ptr<ShipNames> names) {
    ship_names_ = std::move(names);
    remove_save_participant("ship_names");
    if (!ship_names_) return;
    SaveParticipant p;
    p.name = "ship_names";
    p.write = [this](ByteWriter& w) { ship_names_->write(w); };
    p.read = [this](ByteReader& r) { return ship_names_->read(r); };
    add_save_participant(std::move(p));
}

void SimHost::set_object_script_files(const FileProvider* files) {
    if (object_scripts_) object_scripts_->set_files(files);
}

void SimHost::set_scoring_script(const FileProvider* files, std::string name) {
    scoring_files_ = files;
    scoring_name_ = std::move(name);
}

const lua::LuaVm* SimHost::scoring_vm() const {
#ifdef ALAMO_SIM_HAVE_STORY
    return scoring_vm_.get();
#else
    return nullptr;
#endif
}

// legacy docs/re/GAME_SCORING.md §1.1 / §1.2: release the old script, then a fresh unpooled state: the file's top level (require),
// Base_Definitions(), the main thread (created, not resumed). Errors are kept as messages; the session goes on without
// the script's globals.
void SimHost::create_scoring(GameMode& m) {
#ifdef ALAMO_SIM_HAVE_STORY
    scoring_vm_.reset();
    scoring_players_.reset();  // start_galactic attaches a new one
    scoring_starts_.clear();
    scoring_events_.clear();
    scoring_failed_ = false;
    scoring_seen_messages_ = scoring_seen_errors_ = 0;
    scoring_services_ = scoring_calls_ = scoring_releases_ = 0;
    if (scoring_name_.empty() || !scoring_files_) return;
    auto note = [this](std::string_view what) { scoring_note(what); };
    lua::LuaHost host;
    host.store = &m.primary();
    host.types = &m.types();
    host.rng = &random_;
    host.files = scoring_files_;
    host.campaign = m.kind() == ModeKind::Galactic;
    host.fallback_values = &globals_.fallback;
    lua::LuaVmOptions opt;
    opt.script_name = scoring_name_;
    auto vm = std::make_unique<lua::LuaVm>(host, opt);
    lua::attach_global_values(*vm, &globals_.attached);
    std::string err;
    if (!vm->require(scoring_name_, &err)) note("require: " + err);
    else if (vm->has_function("Base_Definitions") && !vm->call("Base_Definitions", &err)) note("Base_Definitions: " + err);
    vm->create_thread("main");  // missing main: no thread (§1.1 step 5)
    scoring_vm_ = std::move(vm);
    scoring_store_ = &m.primary();  // storyb t14
    scoring_collect();
#else
    (void)m;
#endif
}

void SimHost::scoring_note(std::string_view what) {
    scoring_messages_.push_back(std::to_string(frame_) + " " + scoring_name_ + ": " + std::string(what));
}

// q6 t09 (legacy docs/re/GAME_SCORING.md §2 / §3). Everything below runs on the sim thread at the fixed points listed in sim_host.hpp.
#ifdef ALAMO_SIM_HAVE_STORY
namespace {
constexpr const char* scoring_mode_name(ModeKind k) {
    return k == ModeKind::Galactic ? "Galactic" : k == ModeKind::Land ? "Land" : "Space";  // [M strings]
}
lua::AiEventArg arg_string(std::string s) {
    lua::AiEventArg a;
    a.kind = lua::AiEventArg::String;
    a.text = std::move(s);
    return a;
}
lua::AiEventArg arg_player(int32_t p) {
    lua::AiEventArg a;
    a.kind = lua::AiEventArg::Player;
    a.id = p;
    return a;
}
lua::AiEventArg arg_object(objects::ObjectHandle h) {
    lua::AiEventArg a;
    a.kind = lua::AiEventArg::Object;
    a.object = h;
    return a;
}
lua::AiEventArg arg_type(uint32_t t) {
    lua::AiEventArg a;
    a.kind = lua::AiEventArg::Type;
    a.type = t;
    return a;
}
}  // namespace
#endif

// New lines of the VM's message / error logs -> scoring_messages(); a new thread error is the exited flag.
void SimHost::scoring_collect() {
#ifdef ALAMO_SIM_HAVE_STORY
    if (!scoring_vm_) return;
    const std::vector<std::string>& msgs = scoring_vm_->messages();
    for (; scoring_seen_messages_ < msgs.size(); ++scoring_seen_messages_) scoring_note(msgs[scoring_seen_messages_]);
    const std::vector<std::string>& errs = scoring_vm_->errors();
    for (; scoring_seen_errors_ < errs.size(); ++scoring_seen_errors_) {
        scoring_note("error: " + errs[scoring_seen_errors_]);
        scoring_failed_ = true;
    }
#endif
}

void SimHost::scoring_release(std::string_view why) {
#ifdef ALAMO_SIM_HAVE_STORY
    scoring_note(std::string("released (") + std::string(why) + ")");
    scoring_vm_.reset();
    scoring_players_.reset();
    scoring_starts_.clear();
    scoring_events_.clear();
    ++scoring_releases_;
#else
    (void)why;
#endif
}

// §3: by global name; missing = skipped; protected, synchronous, not a thread. An error is the exited flag (§2 step 5).
bool SimHost::scoring_call(std::string_view function, const std::vector<lua::AiEventArg>& args) {
#ifdef ALAMO_SIM_HAVE_STORY
    if (!scoring_vm_ || !scoring_vm_->has_function(function)) return false;
    scoring_vm_->set_time(scoring_lua_time(frame_));
    scoring_vm_->set_frame(static_cast<uint32_t>(frame_));
    std::string err;
    ++scoring_calls_;
    const bool ok = lua::call_global_function(*scoring_vm_, function, args, &err);
    if (!ok) {
        scoring_note(std::string(function) + ": " + (err.empty() ? std::string("error") : err));
        scoring_failed_ = true;
    }
    scoring_collect();
    return ok;
#else
    (void)function;
    (void)args;
    return false;
#endif
}

void SimHost::scoring_mode_started(ModeKind kind, std::string map_name) {
#ifdef ALAMO_SIM_HAVE_STORY
    if (scoring_vm_) scoring_starts_.emplace_back(scoring_mode_name(kind), std::move(map_name));
#else
    (void)kind;
    (void)map_name;
#endif
}

bool SimHost::scoring_game_stat(int32_t player, std::string_view control_id, bool tactical, double& number, std::string& text,
                                bool& is_number) {
#ifdef ALAMO_SIM_HAVE_STORY
    if (!scoring_vm_ || !scoring_vm_->has_function("Get_Game_Stat_For_Control_ID")) return false;
    lua::AiEventArg t;
    t.kind = lua::AiEventArg::Boolean;
    t.boolean = tactical;
    std::string err;
    const bool ok = lua::call_global_value(*scoring_vm_, "Get_Game_Stat_For_Control_ID",
                                           {arg_player(player), arg_string(std::string(control_id)), t}, number, text, is_number, &err);
    if (!ok && !err.empty()) scoring_note("Get_Game_Stat_For_Control_ID: " + err);
    return ok;
#else
    (void)player;
    (void)control_id;
    (void)tactical;
    (void)number;
    (void)text;
    (void)is_number;
    return false;
#endif
}

void SimHost::scoring_reset_tactical_stats() {
#ifdef ALAMO_SIM_HAVE_STORY
    scoring_call("Reset_Tactical_Stats", {});
#endif
}

// mcx6 t07 (legacy docs/re/GAME_SCORING.md §9.1, sim_host.hpp): the skirmish's scaffold galaxy is hidden from the scoring script.
void SimHost::scoring_map_battle() {
    scoring_scaffold_ = true;
    scoring_starts_.erase(std::remove_if(scoring_starts_.begin(), scoring_starts_.end(),
                                         [](const std::pair<std::string, std::string>& s) { return s.first == "Galactic"; }),
                          scoring_starts_.end());
    scoring_events_.clear();
}

void SimHost::scoring_flush_starts() {
#ifdef ALAMO_SIM_HAVE_STORY
    std::vector<std::pair<std::string, std::string>> starts;
    starts.swap(scoring_starts_);
    for (auto& [mode, map] : starts) {
        if (mode == "Galactic" && map.empty()) map = scoring_campaign_.empty() ? session_.campaign : scoring_campaign_;
        scoring_call("Game_Mode_Starting_Event", {arg_string(mode), arg_string(map)});
    }
#endif
}

// §2 Service, at GameModeManager::update's "gmm.scoring" step.
void SimHost::service_scoring() {
#ifdef ALAMO_SIM_HAVE_STORY
    if (!scoring_vm_) return;
    scoring_flush_starts();
    if (!scoring_vm_) return;
    lua::LuaVm& vm = *scoring_vm_;
    double rate = 0.0;
    if (!vm.get_number("ServiceRate", rate)) return;  // no ServiceRate: no threads ever run
    const double now = static_cast<double>(static_cast<float>(frame_) / static_cast<float>(kSimTicksPerSecond));
    double last = 0.0;
    if (vm.get_number("LastService", last) && !(now - last > rate)) return;
    if (!scoring_failed_ && !vm.exit_requested()) {
        vm.set_time(scoring_lua_time(frame_));  // not `now`: the gate's divide is not the script's clock (#242)
        vm.set_frame(static_cast<uint32_t>(frame_));
        vm.service_threads();
        ++scoring_services_;
        scoring_collect();
    }
    if (scoring_failed_ || vm.exit_requested()) {
        scoring_release(scoring_failed_ ? "Lua error" : "ScriptExit");
        return;
    }
    vm.set_number("LastService", now);
#endif
}

// the neutral player of the galactic campaign (any depth: a battle sits on top of it), -1 without one.
int32_t SimHost::scoring_neutral_player() const {
    for (size_t i = 0; i < modes_.depth(); ++i)
        if (const auto* g = dynamic_cast<const GalacticMode*>(&modes_.at(i)); g && g->sim()) return g->sim()->neutral_player();
    return -1;
}

void SimHost::scoring_tactical_death(objects::ObjectStore& store, objects::ObjectHandle object, int32_t killer) {
#ifdef ALAMO_SIM_HAVE_STORY
    if (!scoring_vm_ || !store.alive(object) || !scoring_vm_->has_function("Tactical_Unit_Destroyed_Event")) return;
    const int32_t k = killer >= 0 ? killer : scoring_neutral_player();
    lua::AiEventArg obj = arg_object(object);
    lua::ObjectBridge* prev = lua::attached_object_bridge(*scoring_vm_);
    const bool other_store = &store != scoring_store_;
    if (other_store) {
        if (!scoring_battle_bridge_) scoring_battle_bridge_ = std::make_shared<lua::ObjectBridge>();
        scoring_battle_bridge_->parent_store = &store;
        if (prev) scoring_battle_bridge_->is_enemy = prev->is_enemy;
        lua::attach_object_bridge(*scoring_vm_, scoring_battle_bridge_.get());
        obj.kind = lua::AiEventArg::ParentObject;
    }
    scoring_call("Tactical_Unit_Destroyed_Event", {obj, k >= 0 ? arg_player(k) : lua::AiEventArg{}});
    if (other_store && scoring_vm_) lua::attach_object_bridge(*scoring_vm_, prev);
#else
    (void)store;
    (void)object;
    (void)killer;
#endif
}

void SimHost::scoring_tactical_production(uint32_t type, int32_t player) {
#ifdef ALAMO_SIM_HAVE_STORY
    if (scoring_vm_) scoring_call("Tactical_Production_End_Event", {arg_type(type), arg_player(player), lua::AiEventArg{}});
#else
    (void)type;
    (void)player;
#endif
}

// After T9: the galactic events the story drained this tick (stream order).
void SimHost::scoring_deliver_events() {
#ifdef ALAMO_SIM_HAVE_STORY
    if (scoring_scaffold_) scoring_events_.clear();  // a skirmish's scaffold galaxy raises nothing
    if (scoring_events_.empty()) return;
    std::vector<galactic::GalacticEvent> events;
    events.swap(scoring_events_);
    GalacticMode* g = galactic_mode();
    const galactic::GalacticSim* gs = g ? g->sim() : nullptr;
    if (!gs) return;
    const objects::ObjectStore& st = gs->store();
    using K = galactic::GalacticEventKind;
    auto planet_object = [gs](PlanetIndex p) {
        return p < gs->planets().size() ? gs->planets()[p].object : objects::ObjectHandle{};
    };
    auto player_or_neutral = [gs](int32_t p) {
        return p >= 0 && static_cast<size_t>(p) < gs->players().size() ? p : gs->neutral_player();
    };
    auto object_of = [&st](int32_t id) { return id > 0 ? st.find(static_cast<ObjectId>(id)) : objects::ObjectHandle{}; };
    for (const galactic::GalacticEvent& e : events) {
        if (!scoring_vm_) return;
        switch (e.kind) {
            case K::PlanetOwnerChanged:
                if (e.player != e.other_player)
                    scoring_call("Galactic_Planet_Faction_Change", {arg_object(planet_object(e.planet)),
                                                                    arg_player(player_or_neutral(e.player)),
                                                                    arg_player(player_or_neutral(e.other_player))});
                break;
            case K::ProductionBegin:
                scoring_call("Galactic_Production_Begin_Event", {arg_object(planet_object(e.planet)), arg_type(e.type)});
                break;
            case K::ProductionCanceled:
                // #325 [H]: every ProductionCanceled, voiced or silent. The Lua event comes from the planet signal 3
                // (listener 0x486970 case 3), which the queue wipes raise as well as the cancels: the whole-queue wipe
                // 0x403490 (owner change 0x3fb040, battle end 0x2bff60), the service's drops (0x402840) and the
                // re-evaluation (0x402490 / 0x402660). Only the voice line is limited to the cancels (cancel_voiced).
                scoring_call("Galactic_Production_Canceled_Event", {arg_object(planet_object(e.planet)), arg_type(e.type)});
                break;
            case K::ProductionCompleted: {
                objects::ObjectHandle h = object_of(e.object);
                if (st.alive(h)) {
                    const objects::ObjectHandle team = st.container(h);
                    if (st.alive(team)) h = team;
                }
                scoring_call("Galactic_Production_End_Event",
                             {arg_object(planet_object(e.planet)), st.alive(h) ? arg_object(h) : arg_type(e.type)});
                break;
            }
            case K::StarbaseLevelChanged: {  // planet signal 0x26 (old type, new type; nil when absent)
                const auto type_or_nil = [](int64_t t) {
                    lua::AiEventArg a;
                    if (t >= 0 && t < static_cast<int64_t>(UINT32_MAX)) a = arg_type(static_cast<uint32_t>(t));
                    return a;
                };
                scoring_call("Galactic_Starbase_Level_Change",
                             {arg_object(planet_object(e.planet)), type_or_nil(e.other_player),
                              type_or_nil(e.value > 0 && e.type != galactic::kNoIndex ? static_cast<int64_t>(e.type) : -1)});
                break;
            }
            default: break;
        }
    }
#endif
}

lua::GlobalValueStore* SimHost::global_values() {  // Int-final
#ifdef ALAMO_SIM_HAVE_STORY
    return &globals_.attached;
#else
    return nullptr;
#endif
}

lua::GlobalValueStore* SimHost::fallback_values() {
#ifdef ALAMO_SIM_HAVE_STORY
    return &globals_.fallback;
#else
    return nullptr;
#endif
}

bool SimHost::story_supported() {
#ifdef ALAMO_SIM_HAVE_STORY
    return true;
#else
    return false;
#endif
}

bool SimHost::start_story(const StoryStart& start, std::vector<std::string>* diagnostics) {
    GalacticMode* g = galactic_mode();
    if (!g || !g->sim() || !story_supported()) {
        if (diagnostics) diagnostics->push_back(story_supported() ? "story: no galactic campaign running"
                                                                  : "story: built without engine/lua");
        return false;
    }
    auto s = std::make_unique<StorySession>(*g->sim(), g->primary(), g->types(), random_);
    s->set_command_pipeline(pipeline_.get());  // orders issued while the scripts load
    s->set_lua_gc_parallel_for(pf_);            // scheduled Lua collections on the host's job system
    s->set_switch_control_hook(switch_control_);  // q6: before the plots load (sim_host.hpp)
    s->set_text_lookup(story_text_lookup_);        // Lua Add_Dialog_Text text, before the plots load
    g->sim()->set_emit_events(true);
    StoryStart st = start;  // Int-final: the session-wide GlobalValue table for every plot VM
    if (!st.global_values) st.global_values = global_values();
    if (!st.fallback_values) st.fallback_values = fallback_values();
    if (!s->start(st, diagnostics)) {
        g->sim()->set_emit_events(false);
        return false;
    }
    story_ = std::move(s);
#ifdef ALAMO_SIM_HAVE_STORY
    // the scoring VM reaches the session's players, objects and presentation like the plot scripts, and gets the
    // galactic events every T9 drain takes from the stream (delivered after T9).
    if (scoring_vm_) {
#if defined(ALAMO_LUA_PLAYERS)
        lua::attach_player_world(*scoring_vm_, story_->player_world());
#endif
        lua::attach_object_bridge(*scoring_vm_, story_->object_bridge());
        lua::attach_presentation(*scoring_vm_, story_->presentation());
    }
    scoring_players_.reset();  // the story's world replaces the scoring VM's own
    if (object_scripts_) {     // q6: the galactic objects' scripts get the story's world and object bridge
#if defined(ALAMO_LUA_PLAYERS)
        object_scripts_->set_player_world(g->primary(), story_->player_world());
#endif
        object_scripts_->set_bridge(g->primary(), story_->object_bridge());
        object_scripts_->set_presentation(story_->presentation());  // #918: every store's scripts reach the presenter
    }
    if (lua::ObjectBridge* ob = story_->object_bridge())  // Get_Name on galactic objects
        ob->ship_name = [this, st = &g->primary()](objects::ObjectHandle h) { return ship_name_of(*st, h); };
    story_->set_scoring_tap([this](const std::vector<galactic::GalacticEvent>& events) {
        if (scoring_vm_) scoring_events_.insert(scoring_events_.end(), events.begin(), events.end());
    });
#endif
    return true;
}

GalacticMode* SimHost::galactic_mode() {
    return modes_.empty() ? nullptr : dynamic_cast<GalacticMode*>(&modes_.at(modes_.depth() - 1));
}

galactic::GalacticSim* SimHost::start_galactic(const galactic::GalacticRules& rules, const galactic::GalacticSetup& setup,
                                               std::vector<std::string>* diagnostics) {
    if (setup.players.size() > cfg_.players) {
        if (diagnostics)
            diagnostics->push_back("limit_hit: galactic setup has " + std::to_string(setup.players.size()) + " players, the session " +
                                   std::to_string(cfg_.players) + " (SimConfig::players: size it with session_players; guard " +
                                   std::to_string(kMaxPlayers) + ", game_modes.hpp)");
        return nullptr;
    }
    auto& mode = static_cast<GalacticMode&>(start_game(ModeKind::Galactic));
    auto sim = std::make_unique<galactic::GalacticSim>(rules, mode.primary(), random_.synced());
    sim->set_parallel_for(pf_);
    if (!sim->start(setup, diagnostics)) {
        end_game_mode();
        return nullptr;
    }
    mode.attach_sim(std::move(sim));
#ifdef ALAMO_SIM_HAVE_STORY
    {   // storyb t14 (legacy docs/re/GAME_SCORING.md §3): the death and neutralized signals reach the scoring script while the objects live.
        galactic::GalacticSim::ScoringHooks hooks;
        hooks.destroyed = [this](objects::ObjectHandle h) {  // not from a skirmish's scaffold galaxy
            if (scoring_vm_ && !scoring_scaffold_)
                scoring_call("Galactic_Unit_Destroyed_Event", {arg_object(h), arg_player(scoring_neutral_player())});
        };
        hooks.neutralized = [this](uint32_t hero_type, objects::ObjectHandle neutralizer) {
            if (scoring_vm_ && !scoring_scaffold_) scoring_call("Galactic_Neutralized_Event", {arg_type(hero_type), arg_object(neutralizer)});
        };
        mode.sim()->set_scoring_hooks(std::move(hooks));
    }
#endif
#if defined(ALAMO_SIM_HAVE_STORY) && defined(ALAMO_LUA_PLAYERS)
    // q6 t03 (legacy docs/re/GAME_SCORING.md §3, the PlayerWrapper arguments; TR's plugins call Find_Player / Get_Name): until a story
    // session gives it the story's world, the scoring VM gets a player world of its own over the campaign's players. [port]
    // Not hashed: with a GalacticSim the facts it serves (credits, relations, tech locks) are the sim's, which the sim
    // hashes; only Lua-only flags a scoring script might set live here (the story session's world hashes those).
    if (scoring_vm_ && !story_) {
        scoring_players_ = std::make_shared<lua::LuaPlayerWorld>();
        scoring_players_->attach_galactic(mode.sim());
        lua::attach_player_world(*scoring_vm_, scoring_players_.get());
    }
#endif
#if defined(ALAMO_SIM_HAVE_STORY) && defined(ALAMO_LUA_PLAYERS)
    // q6 object scripts: the galactic objects' scripts (attached while the sim set the galaxy up) and the battle hosts'
    // tactical scripts without a story session reach the campaign's players through a world of their own [port].
    if (object_scripts_ && !story_) {
        object_players_ = std::make_shared<lua::LuaPlayerWorld>();
        object_players_->attach_galactic(mode.sim());
        object_scripts_->set_player_world(mode.primary(), object_players_.get());
    }
#endif
    scoring_mode_started(ModeKind::Galactic, {});  // map = the campaign name, resolved at delivery
    return mode.sim();
}

bool SimHost::end_game_mode() {
#ifdef ALAMO_SIM_HAVE_STORY
    if (scoring_vm_ && modes_.top()) {  // Game_Mode_Ending_Event before the mode's shutdown (§3, signal 0x24)
        scoring_flush_starts();          // a mode set up and ended within one frame still started first
        // not for a skirmish's scaffold galaxy (scoring_map_battle)
        if (!(scoring_scaffold_ && modes_.top()->kind() == ModeKind::Galactic))
            scoring_call("Game_Mode_Ending_Event", {arg_string(scoring_mode_name(modes_.top()->kind()))});
    }
    if (modes_.depth() <= 1) {  // before the store its wrappers point into
        scoring_vm_.reset();
        scoring_players_.reset();  // after the VM that points to it
    }
#endif
    if (object_scripts_ && modes_.top()) {  // q6: the mode's object scripts go before its store
        object_scripts_->mode_popping(*modes_.top());
        if (modes_.depth() <= 1) object_players_.reset();
    }
    if (story_) {
        if (modes_.depth() <= 1) {  // the galactic mode (bottom) ends: the story with it
            if (object_scripts_) object_scripts_->set_presentation(nullptr);  // #918: pooled instances keep a host
            story_.reset();
        }
        else if (modes_.top() && modes_.top()->tactical()) story_->host_event(StoryHostEvent::TacticalEnded, frame_);
    }
    if (!modes_.pop()) return false;
    if (modes_.empty()) pacing_.set_stopped(true);
    else pacing_.select_active(modes_.top()->tactical());
    return true;
}

// ------------------------------------------------------------------------------------------- loop
bool SimHost::tick_once() {
    if (modes_.empty()) return false;
    if (recorder_->log().records.empty()) recorder_->capture(frame_);  // initial state (after load)
    // T1 Begin_Tick.
    ++frame_;
    const GameMode* top_mode = modes_.top();
    const profile::Mode tick_mode = !top_mode                                   ? profile::Mode::Unknown
                                  : top_mode->kind() == ModeKind::Galactic      ? profile::Mode::Galactic
                                  : top_mode->kind() == ModeKind::Space         ? profile::Mode::SpaceBattle
                                  : top_mode->kind() == ModeKind::Land          ? profile::Mode::LandBattle
                                                                                : profile::Mode::Unknown;
    profile::begin_tick(frame_, tick_mode);  // wall-clock profiler; nothing below reads it
    step("T1.begin_tick");
    // T2 scheduled commands due this frame (handler runs inside, in drain order).
    batch_crc_ = 0;
    if (before_commands_) before_commands_(*this);  // AI lane batches due this frame, before the players' commands
    pipeline_->begin_tick(frame_);
    step("T2.commands");
    // T4 TreeCull: rebuild dirty spatial trees.
    if (TacticalMode* tm = modes_.top_tactical()) tm->trees().maintain(sim_time(), pf_);
    step("T4.treecull");
    // T5 GameModeManager::Update (only the top mode ticks).
    ModeTickContext ctx;
    ctx.global_frame = frame_;
    ctx.random = &random_;
    ctx.pf = &pf_;
    ctx.players = cfg_.players;
    ctx.trace = trace_;
#ifdef ALAMO_SIM_HAVE_STORY
    if (scoring_vm_) ctx.scoring = [this] { service_scoring(); };  // legacy docs/re/GAME_SCORING.md §2
#endif
    if (object_scripts_) ctx.object_scripts = [this](GameMode& m) { object_scripts_->service(m); };  // q6
    modes_.update(ctx);
    if (ship_names_) {  // the top mode's new SELECTABLE objects get their names (the synced state is read, not drawn)
        const objects::ObjectStore* parent = modes_.depth() > 1 ? &modes_.at(1).primary() : nullptr;
        ship_names_->service(modes_.top()->primary(), parent, random_.synced().state());
    }
    step("T5.gmm_update");
    if (after_mode_update_) {  // S10: tactical battle of a galactic conflict (campaign_battles.hpp)
        after_mode_update_(*this);
        step("T5.battles");
    }
    if (object_anim_) {  // S10-int: sim-owned animation (sim_anim.hpp)
        object_anim_(*this);
        step("T5.anim");
    }
    if (TacticalMode* tm = tactical(); tm && modes_.top() == tm) tm->mark_step_deaths();  // storyb t17
    // T6 scene animations [stub].
    // T7 PlayerList update in player index order (AI controllers issue orders here).
    static const char* const kPlayerZone[] = {"T7.p0", "T7.p1", "T7.p2", "T7.p3", "T7.p4", "T7.p5", "T7.p6", "T7.p7", "T7.p8+"};
    for (uint32_t p = 0; p < cfg_.players; ++p) {
        if (controllers_[p]) controllers_[p](*this, static_cast<uint8_t>(p), frame_);
        profile::lap(kPlayerZone[p < 8 ? p : 8]);  // per-player AI / controller time
    }
    step("T7.players");
    // --- P4 host (owner: game host agent): presentation tap before the story drains the galactic events ---
    if (before_story_) before_story_(*this);
    // --- end P4 host ---
    // T8 global Lua [stub]. T9 story (S4): story time = galactic mode time (GALACTIC_ECONOMY 8) = the T9 time argument
    // (float)(mode frame) x seconds-per-frame (legacy docs/re/STORY.md 4.7 / 7.3), a pure function of the synced frame count.
    if (story_) {
        const GalacticMode* g = galactic_mode();
        const double mode_seconds = StorySession::t9_seconds(g ? g->frame() : frame_);
        story_->set_command_pipeline(pipeline_.get());  // script orders: execute_direct at this frame
        story_->service(frame_, mode_seconds, g != nullptr && modes_.top() == g);  // #51 t05: galactic plots on top only
        step("T9.story");
    }
#ifdef ALAMO_SIM_HAVE_STORY
    if (scoring_vm_) {  // GameScoring galactic event calls (the events this T9 drained, stream order)
        scoring_deliver_events();
        step("T9.scoring");
    }
#endif
    // --- OI host (owner: game host agent): pacing / parity inputs from this tick's presentation state ---
    if (after_story_) after_story_(*this);
    // --- end OI host ---
    // T10 tutorial, T11 campaign end [stubs].
    // T12 Post_Tick.
    modes_.post_tick();
    step("T12.post_tick");
    // T13 End_Tick: events, frame CRC.
    pipeline_->events().deliver();
    if (crc_every_ <= 1 || frame_ % crc_every_ == 0) record_crc();  // checkpoint ticks only when the cadence is > 1
    step("T13.end_tick");
    profile::end_tick();
    return true;
}

uint64_t SimHost::run_fast(uint64_t ticks) {
    uint64_t n = 0;
    while (n < ticks && tick_once()) ++n;
    return n;
}

bool SimHost::loop_iteration(uint32_t now_ms) {
    pacing_.set_stopped(modes_.empty());
    // [port] no per-frame mode update (vtable +0xb8, R1 d = 0.03 per tick): no mode overrides it.
    return pacing_.pace(now_ms) && tick_once();
}

uint64_t SimHost::run_realtime(uint64_t ticks, const std::function<uint32_t()>& now_ms,
                               const std::function<void(uint32_t)>& sleep_ms, uint32_t fps_cap,
                               const std::function<void()>& after_tick) {
    uint64_t done = 0;
    while (done < ticks && !modes_.empty()) {
        if (loop_iteration(now_ms())) {
            ++done;
            if (after_tick) after_tick();
        }
        const uint32_t t = now_ms();
        const uint32_t delay = present_delay_ms(last_present_ms_, t, fps_cap);
        last_present_ms_ = t;
        if (delay) sleep_ms(delay);
    }
    return done;
}

// --------------------------------------------------------------------------------------- commands
cmd::SubmitResult SimHost::submit(uint8_t player, cmd::EventData ev) {
    return pipeline_->submit(player, cmd::CommandSource::Player, std::move(ev));
}

cmd::RejectReason SimHost::execute_direct(uint8_t player, cmd::CommandSource source, const cmd::EventData& ev) {
    return pipeline_->execute_direct(frame_, player, source, ev);
}

void SimHost::record_to(cmd::CommandRecording* rec) {
    record_ = rec;
    if (rec) rec->seed = cfg_.seed;
    pipeline_->record_to(rec);
}

void SimHost::replay_from(const cmd::CommandRecording* rec) {
    if (!rec) {
        pipeline_->replay_from(nullptr);
        return;
    }
    cfg_.seed = static_cast<uint32_t>(rec->seed);
    cfg_.scheduler = rec->config;
    make_pipeline(rec->config);
    pipeline_->replay_from(rec);
}

uint32_t SimHost::wire_id(ObjectHandle h) const {
    const GameMode* t = modes_.top();
    if (!t || !t->primary().exists(h)) return cmd::kNoObject;
    return static_cast<uint32_t>(t->primary().id(h));
}

ObjectHandle SimHost::resolve(uint32_t wire) const {
    const GameMode* t = modes_.top();
    if (!t || wire == cmd::kNoObject || wire > static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) return {};
    const ObjectHandle h = t->primary().find(static_cast<ObjectId>(wire));
    return t->primary().active(h) ? h : ObjectHandle{};  // dying / removing objects (death clones) are not targets
}

std::vector<ObjectHandle> SimHost::owned_units(uint8_t player, const std::vector<uint32_t>& ids) const {
    std::vector<ObjectHandle> out;
    const GameMode* t = modes_.top();
    if (!t) return out;
    for (uint32_t id : ids) {
        const ObjectHandle h = resolve(id);
        if (!h || t->primary().owner(h) != static_cast<int32_t>(player)) continue;
        if (std::find(out.begin(), out.end(), h) == out.end()) out.push_back(h);
    }
    return out;
}

cmd::RejectReason SimHost::handle(uint64_t tick, const cmd::Command& c) {
    // the wire carries 13-bit ids; the sim's are uint8_t (kMaxPlayers guard, 0..255): a larger id is refused here.
    if (c.header.player >= kMaxPlayers) {
        ++rejected_;
        return cmd::RejectReason::InvalidPlayer;
    }
    const auto player = static_cast<uint8_t>(c.header.player);
    GameMode* top = modes_.top();
    GalacticMode* g = top && !top->tactical() ? static_cast<GalacticMode*>(top) : nullptr;
    // --- P host (owner: game host agent): port-only events (PortExtension 63) the game host consumes itself, in any mode ---
    if (port_hook_ && c.payload.type() == cmd::EventType::PortExtension) {
        const cmd::RejectReason pr = port_hook_(*this, player, c.payload);
        if (pr != cmd::RejectReason::Unhandled) {
            if (pr == cmd::RejectReason::None) ++applied_;
            else ++rejected_;
            return pr;
        }
    }
    // --- end P host ---
    cmd::RejectReason r = (g && g->sim()) ? g->sim()->handle_command(tick, c) : apply(player, c.payload);
    if (r == cmd::RejectReason::Unhandled && g && g->sim() && galactic_cmd_) r = galactic_cmd_(*this, player, c.payload);  // Int-final
    // --- P4 host (owner: game host agent): an original event no system handled (e.g. Withdrawl 49) goes to the port hook ---
    if (r == cmd::RejectReason::Unhandled && port_hook_ && c.payload.type() != cmd::EventType::PortExtension)
        r = port_hook_(*this, player, c.payload);
    // --- end P4 host ---
    if (r == cmd::RejectReason::None) ++applied_;
    else ++rejected_;
    return r;
}

bool SimHost::select_all_candidate(const objects::ObjectStore& store, ObjectHandle h) {
    static const objects::BehaviorTypeId kExcluded[] = {
        objects::behavior_type_id("DUMMY_GROUND_STRUCTURE"), objects::behavior_type_id("DUMMY_STAR_BASE"),
        objects::behavior_type_id("DUMMY_ORBITAL_STRUCTURE"), objects::behavior_type_id("PROXIMITY_MINE")};
    return store.active(h) && store.has_behavior(h, objects::beh::Selectable) &&
           std::ranges::none_of(kExcluded, [&](objects::BehaviorTypeId b) { return store.has_behavior(h, b); }) &&
           !store.exists(store.container(h));  // a parent (store link: contained / transported)
}

void SimHost::station_replaced(ObjectId old_station, ObjectId new_station) {
    for (uint32_t p = 0; p < cfg_.players; ++p) {
        std::vector<ObjectId>& sel = selection_[p];
        if (std::find(sel.begin(), sel.end(), old_station) != sel.end() &&
            std::find(sel.begin(), sel.end(), new_station) == sel.end())
            sel.push_back(new_station);
        for (std::vector<ObjectId>& g : groups_[p])
            if (std::find(g.begin(), g.end(), old_station) != g.end() && std::find(g.begin(), g.end(), new_station) == g.end())
                g.insert(std::lower_bound(g.begin(), g.end(), new_station), new_station);
    }
}

cmd::RejectReason SimHost::apply(uint8_t player, const cmd::EventData& ev) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    GameMode* top = modes_.top();
    if (!top) return R::NotAllowed;
    if (player >= cfg_.players) return R::InvalidPlayer;
    objects::ObjectStore& store = top->primary();
    TacticalMode* tm = modes_.top_tactical();
    std::vector<ObjectId>& sel = selection_[player];
    auto selection_ids = [&sel] {
        std::vector<uint32_t> v;
        v.reserve(sel.size());
        for (ObjectId id : sel) v.push_back(static_cast<uint32_t>(id));
        return v;
    };
    auto order_all = [&](const std::vector<ObjectHandle>& units, UnitOrder o, bool need_locomotor) {
        uint32_t n = 0;
        for (ObjectHandle h : units) {
            if (need_locomotor && !tm->movable(h)) continue;
            tm->set_order(store.id(h), o);
            ++n;
        }
        return n;
    };
    // --- P host (owner: game host agent): human unit orders into the running battle (set_order_hook) ---
    if (tm && order_hook_) {
        const T t = ev.type();
        if (t == T::MoveToPosition || t == T::MoveToPositionFacing || t == T::MoveToRay || t == T::MoveToRayFacing || t == T::Facing ||
            t == T::MoveToObject || t == T::Attack || t == T::Escort || t == T::StopMovement || t == T::Retreat || t == T::Reinforce) {
            const R r = order_hook_(*this, player, ev, sel);
            if (r == R::None) story_order_feed(player, ev, sel);  // S4: STORY_COMMAND_UNIT / STORY_GUARD_UNIT
            if (r != R::Unhandled) return r;
        }
    }
    if (tm && ev.type() == T::ControlGroup) {  // control groups (sim_host.hpp control_group)
        std::vector<ObjectId>& grp = groups_[player][ev.u("group") % 10u];
        if (ev.u("assign") != 0) {
            if (ev.u("add") == 0) grp.clear();
            for (const ObjectId id : sel)
                if (std::find(grp.begin(), grp.end(), id) == grp.end()) grp.push_back(id);
            std::sort(grp.begin(), grp.end());
            groups_used_ = true;
            return R::None;
        }
        std::vector<uint32_t> wire;
        for (const ObjectId id : grp) wire.push_back(static_cast<uint32_t>(id));
        sel.clear();
        for (ObjectHandle h : owned_units(player, wire)) sel.push_back(store.id(h));
        grp = sel;  // dead / lost members leave the group
        return sel.empty() ? R::InvalidUnit : R::None;
    }
    // --- end P host ---
    switch (ev.type()) {
        case T::Select: {
            const auto& ids = ev.ids("ids");
            sel.clear();
            for (ObjectHandle h : owned_units(player, ids)) sel.push_back(store.id(h));
            return (!ids.empty() && sel.empty()) ? R::InvalidUnit : R::None;
        }
        case T::SelectAll: {
            // q6 (COMMANDS §2.4.1): replace the selection with the issuer's SELECTABLE objects in owner-list order, without
            // base structures, star bases, orbital structures, mines and objects with a parent; no category filter, no cap.
            sel.clear();
            std::vector<ObjectId> members;
            auto add = [&sel](ObjectId id) {
                if (std::find(sel.begin(), sel.end(), id) == sel.end()) sel.push_back(id);  // already selected: nothing
            };
            for (ObjectHandle h : store.owned_by(player)) {
                if (!select_all_candidate(store, h)) continue;
                members.clear();
                if (select_all_hook_ && !select_all_hook_(*this, player, h, members)) continue;
                add(store.id(h));
                for (const ObjectId m : members) add(m);  // a TEAM container: + its members
            }
            return R::None;
        }
        case T::MoveToPosition: {
            if (!tm) return R::NotAllowed;
            const float x = ev.f("x"), y = ev.f("y"), z = ev.f("z");
            const tactical::Aabb& b = tm->bounds();
            if (!finite(x) || !finite(y) || !finite(z) || x < b.min.x || x > b.max.x || y < b.min.y || y > b.max.y)
                return R::InvalidPosition;
            UnitOrder o;
            o.kind = OrderKind::Move;
            o.player = player;
            o.issued_frame = frame_;
            o.goal = {x, y, z};
            return order_all(owned_units(player, selection_ids()), o, true) ? R::None : R::InvalidUnit;
        }
        case T::MoveToObject: {
            if (!tm) return R::NotAllowed;
            const ObjectHandle target = resolve(ev.u("target"));
            if (!target) return R::InvalidTarget;
            const auto& movers = ev.ids("movers");
            UnitOrder o;
            o.kind = OrderKind::MoveToObject;
            o.player = player;
            o.issued_frame = frame_;
            o.target = store.id(target);
            return order_all(owned_units(player, movers.empty() ? selection_ids() : movers), o, true) ? R::None
                                                                                                       : R::InvalidUnit;
        }
        case T::Attack: {
            if (!tm) return R::NotAllowed;
            const ObjectHandle target = resolve(ev.u("target"));
            if (!target || store.owner(target) == static_cast<int32_t>(player)) return R::InvalidTarget;
            const auto& attackers = ev.ids("attackers");
            UnitOrder o;
            o.kind = OrderKind::Attack;
            o.player = player;
            o.issued_frame = frame_;
            o.target = store.id(target);
            return order_all(owned_units(player, attackers.empty() ? selection_ids() : attackers), o, false)
                       ? R::None
                       : R::InvalidUnit;
        }
        case T::StopMovement: {
            if (!tm) return R::NotAllowed;
            const auto units = owned_units(player, selection_ids());
            for (ObjectHandle h : units) tm->clear_order(store.id(h));
            return units.empty() ? R::InvalidUnit : R::None;
        }
        default: return (tm && tactical_cmd_) ? tactical_cmd_(*this, player, ev) : R::Unhandled;  // S10-int
    }
}

// --- S4 (owner: S4 agent): order-hook story feed (sim_host.hpp story_order_feed) ---
void SimHost::story_order_feed(uint8_t player, const cmd::EventData& ev, const std::vector<ObjectId>& selection) {
    using T = cmd::EventType;
    StorySession* s = story_.get();
    TacticalMode* tm = modes_.top_tactical();
    const T t = ev.type();
    if (!s || !tm || !s->battle_attached() || s->tactical_player() != static_cast<int32_t>(player)) return;
    if (t != T::MoveToPosition && t != T::MoveToPositionFacing && t != T::MoveToRay && t != T::MoveToRayFacing && t != T::Escort) return;
    const bool ray = t == T::MoveToRay || t == T::MoveToRayFacing;  // P1: the plane point b is the destination
    const objects::ObjectStore& st = tm->primary();
    std::vector<ObjectId> units;
    if (t == T::MoveToPositionFacing && !ev.ids("units").empty()) {
        for (const uint32_t w : ev.ids("units"))
            if (w != cmd::kNoObject && w <= 0x7FFFFFFFu) units.push_back(static_cast<ObjectId>(w));
    } else {
        units = selection;
    }
    ObjectId target = objects::kNoObjectId;
    if (t == T::Escort) {
        const ObjectHandle th = resolve(ev.u("target"));
        if (!th) return;
        target = st.id(th);
    }
    std::vector<ObjectId> done;
    for (const ObjectId id : units) {
        const ObjectHandle h = st.find(id);
        if (!st.active(h) || st.owner(h) != static_cast<int32_t>(player) || id == target) continue;
        if (std::find(done.begin(), done.end(), id) != done.end()) continue;
        done.push_back(id);
        TacticalStoryNotification n;
        n.object = id;
        if (t == T::Escort) {
            n.kind = TacticalStoryEvent::UnitGuarding;
            n.other = target;
        } else {
            n.kind = TacticalStoryEvent::UnitCommanded;
            n.has_position = true;
            const float z = ev.f(ray ? "bz" : "z");
            n.x = ev.f(ray ? "bx" : "x");
            n.y = ev.f(ray ? "by" : "y");
            n.z = finite(z) ? z : st.position(h).z;
        }
        s->notify_tactical(n);
    }
}
// --- end S4 ---

}  // namespace alamo::sim
