#include "alamo/game/live_session_host.hpp"

#include <mutex>
#include <utility>

#include "alamo/core/profile.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/sim_host.hpp"

namespace alamo::game {

namespace {

std::string resolve_winner_faction(const GameSession& session, int32_t winner) {
    if (winner < 0) return {};
    const galactic::GalacticSim* g = session.galaxy();
    if (!g || static_cast<size_t>(winner) >= g->players().size()) return {};
    const uint32_t fi = g->players()[static_cast<size_t>(winner)].faction;
    return fi < g->rules().factions.size() ? g->rules().factions[fi].name : std::string();
}

LiveBattleEndSnapshot capture_battle_end(const GameSession& session, int32_t local_player, uint64_t battle_mode,
                                         bool autosave_written, const std::string& autosave_path) {
    LiveBattleEndSnapshot end;
    end.ended = true;
    end.final_frame = session.host().frame();
    end.mode_instance = battle_mode != 0 ? battle_mode : session.active_mode_instance();
    end.skirmish_over = session.skirmish_over();
    end.autosave_written = autosave_written;
    end.autosave_path = autosave_path;
    if (const sim::CampaignBattles* b = session.battles()) {
        const auto& le = b->last_battle_end();
        if (le.valid) {
            end.victory = (le.winner == local_player);
            end.winner_faction = resolve_winner_faction(session, le.winner);
        }
        end.battle_log = b->log();
        end.ai_log = b->ai_log();
    }
    return end;
}

}  // namespace

struct LiveSessionHost::State {
    mutable std::mutex mu;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    int32_t local_player = 0;
    LoadedSessionSnapshot snapshot;
    bool autosave_written = false;
    std::string autosave_path;
    std::string autosave_error;
    bool loaded_different_data = false;
    std::optional<LiveBattleEndSnapshot> battle_end;
    std::shared_ptr<const SimOwnerPublication> step_pub;
    uint64_t step_seq = 0;
    SimOwner* active_owner = nullptr;  // guarded by mu; cleared before join returns
};

LiveSessionHost::LiveSessionHost() : state_(std::make_shared<State>()) {}

LiveSessionHost::~LiveSessionHost() { stop_and_join(); }

void LiveSessionHost::record_battle_end_on_owner(const GameSession& session, uint64_t my_gen) {
    SimOwner* to_hold = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->session_generation != my_gen || state_->battle_end.has_value()) return;
        state_->battle_end = capture_battle_end(session, state_->local_player, state_->mode_instance,
                                                state_->autosave_written, state_->autosave_path);
        to_hold = state_->active_owner;
    }
    // Hold the owner cleanly after this tick's final publication so the hidden galaxy does not spin after battle end.
    if (to_hold) to_hold->set_tick_hold(true);
}

SimOwnerHooks LiveSessionHost::make_hooks(uint64_t gen, bool from_save, const LiveSessionConfig& cfg,
                                          std::shared_ptr<LoadedSessionSnapshot> staged_snap,
                                          std::shared_ptr<bool> staged_autosave_ok,
                                          std::shared_ptr<std::string> staged_autosave_path,
                                          std::shared_ptr<std::string> staged_autosave_err,
                                          bool run_skirmish_fast_run) {
    SimOwnerHooks hooks;
    const std::string saves_dir = cfg.saves_dir;
    const std::string session_title = cfg.session_title;
    const std::string playthrough = cfg.playthrough;
    const int64_t playthrough_started = cfg.playthrough_started;
    const int64_t autosave_time = cfg.autosave_time;
    const bool fleet_cohesion = cfg.fleet_cohesion;
    const uint32_t fast_run_max_ticks = cfg.fast_run_max_ticks;
    auto on_battle_ready = cfg.on_battle_ready;
    auto capture_fn = cfg.capture_fn;
    std::shared_ptr<State> st = state_;

    hooks.on_session_ready = [st, gen, from_save, saves_dir, session_title, playthrough, playthrough_started,
                              autosave_time, fleet_cohesion, fast_run_max_ticks, run_skirmish_fast_run,
                              on_battle_ready = std::move(on_battle_ready), staged_snap, staged_autosave_ok,
                              staged_autosave_path,
                              staged_autosave_err](GameSession& session, std::string& ready_err) -> bool {
        session.set_presentation_events(true);
        if (!session.loaded()) {
            if (!playthrough.empty()) session.set_playthrough(playthrough, playthrough_started);
            if (fleet_cohesion) session.set_fleet_cohesion(true);
        }

        // Hidden skirmish galaxy fast-run until the tactical battle is pushed (strictly on the owner thread).
        if (run_skirmish_fast_run && !session.loaded() && session.spec().kind == SessionKind::Skirmish &&
            !session.in_battle()) {
            bool entered = false;
            for (uint32_t i = 0; i < fast_run_max_ticks; ++i) {
                if (session.in_battle()) {
                    entered = true;
                    break;
                }
                if (!session.tick()) break;
                if (session.in_battle()) {
                    entered = true;
                    break;
                }
            }
            if (!entered && !session.in_battle()) {
                ready_err = "LiveSessionHost: skirmish battle did not start within fast_run_max_ticks";
                return false;
            }
        }

        // Retail battle-entry [AutoSave] strictly on the owner thread before the first player order.
        if (!from_save && !saves_dir.empty() && session.in_battle()) {
            SaveCheckpointRequest req;
            req.session_generation = gen;
            req.mode_instance = session.active_mode_instance();
            req.name = kAutoSaveName;
            req.title = session_title;
            req.saved_at = autosave_time;
            req.dir = saves_dir;
            req.autosave = true;
            SaveCheckpointResult cp = capture_save_checkpoint(session, req);
            if (cp.ok) {
                GamePresentationSaveData pres{};
                std::string out_path;
                std::string write_err;
                if (write_checkpoint_file(cp, pres, saves_dir, kAutoSaveName, &out_path, &write_err)) {
                    if (cp.has_pending_crc) session.commit_saved_crc(std::move(cp.pending_crc));
                    if (staged_autosave_ok) *staged_autosave_ok = true;
                    if (staged_autosave_path) *staged_autosave_path = std::move(out_path);
                } else if (staged_autosave_err) {
                    *staged_autosave_err = std::move(write_err);
                }
            } else if (staged_autosave_err) {
                *staged_autosave_err = std::move(cp.err);
            }
        }

        if (staged_snap) {
            const LoadedSessionSnapshot ready_snap = extract_loaded_session_snapshot(session);
            *staged_snap = ready_snap;
            std::lock_guard<std::mutex> lk(st->mu);
            st->session_generation = gen;
            st->mode_instance = ready_snap.mode_instance;
            st->local_player = ready_snap.local_player;
            st->snapshot = ready_snap;
            if (staged_autosave_ok) st->autosave_written = *staged_autosave_ok;
            if (staged_autosave_path) st->autosave_path = *staged_autosave_path;
            if (staged_autosave_err) st->autosave_error = *staged_autosave_err;
            st->loaded_different_data = ready_snap.loaded_with_different_data;
        }
        if (on_battle_ready && !on_battle_ready(session, ready_err)) {
            return false;
        }
        return true;
    };

    hooks.on_after_tick = [this, st, gen](const GameSession& session, uint64_t /*tick*/,
                                          std::string& /*err*/) -> bool {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->session_generation != gen) return true;
        }
        if (!session.in_battle() || session.skirmish_over()) {
            record_battle_end_on_owner(session, gen);
        }
        return true;
    };

    if (capture_fn) {
        hooks.capture_fn = std::move(capture_fn);
    }
    return hooks;
}

bool LiveSessionHost::start(LiveSessionConfig cfg, std::string* err) {
    stop_and_join();
    if (!cfg.data || !cfg.sim_js) {
        if (err) *err = "LiveSessionHost: data and sim_js are required";
        return false;
    }

    const uint64_t gen = (cfg.session_generation > high_water_gen_) ? cfg.session_generation : (high_water_gen_ + 1);
    high_water_gen_ = gen;
    cfg.session_generation = gen;
    const bool from_save = cfg.from_save || !cfg.save_path.empty();

    SimOwnerConfig owner_cfg;
    owner_cfg.data = cfg.data;
    owner_cfg.sim_js = cfg.sim_js;
    owner_cfg.spec = cfg.spec;
    owner_cfg.save_path = cfg.save_path;
    owner_cfg.allow_different_data = cfg.allow_different_data;
    owner_cfg.story_text = cfg.story_text;
    owner_cfg.replay = cfg.replay;
    owner_cfg.record = cfg.record;
    owner_cfg.crc_cadence = cfg.crc_cadence;
    owner_cfg.max_ticks = cfg.max_ticks;
    owner_cfg.realtime_pacing = cfg.realtime_pacing;
    owner_cfg.start_paused = cfg.start_paused;
    owner_cfg.skip_initial_capture = cfg.skip_initial_capture;
    owner_cfg.queue_capacity = cfg.queue_capacity == 0 ? 1 : cfg.queue_capacity;
    owner_cfg.media_gate = cfg.media_gate;
    owner_cfg.session_generation = gen;

    auto staged_snap = std::make_shared<LoadedSessionSnapshot>();
    auto staged_autosave_ok = std::make_shared<bool>(false);
    auto staged_autosave_path = std::make_shared<std::string>();
    auto staged_autosave_err = std::make_shared<std::string>();

    SimOwnerHooks hooks =
        make_hooks(gen, from_save, cfg, staged_snap, staged_autosave_ok, staged_autosave_path, staged_autosave_err,
                   !from_save);

    auto owner = std::make_unique<SimOwner>();
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->session_generation = gen;
        state_->mode_instance = 0;
        state_->local_player = 0;
        state_->snapshot = {};
        state_->autosave_written = false;
        state_->autosave_path.clear();
        state_->autosave_error.clear();
        state_->loaded_different_data = false;
        state_->battle_end.reset();
        state_->step_pub.reset();
        state_->step_seq = 0;
        state_->active_owner = owner.get();
    }

    std::string start_err;
    if (!owner->start(std::move(owner_cfg), std::move(hooks), &start_err)) {
        const bool diff_data = owner->loaded_different_data();
        owner->join();
        owner.reset();
        {
            std::lock_guard<std::mutex> lk(state_->mu);
            state_->active_owner = nullptr;
            state_->session_generation = 0;
            state_->loaded_different_data = diff_data;
        }
        if (err) *err = std::move(start_err);
        return false;
    }

    cfg_ = std::move(cfg);
    owner_ = std::move(owner);
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->loaded_different_data = owner_->loaded_different_data();
        state_->active_owner = owner_.get();
    }
    return true;
}

bool LiveSessionHost::wake_controls() {
    if (!owner_ || !cfg_.admission_queue) return false;
    CommandAdmissionQueue* queue = cfg_.admission_queue;
    jobs::JobSystem* sim_js = cfg_.sim_js;
    auto capture_fn = cfg_.capture_fn;
    std::shared_ptr<State> st = state_;

    auto op = [this, st, queue, sim_js, capture_fn = std::move(capture_fn)](GameSession& session) {
        uint64_t active_gen = 0;
        {
            std::lock_guard<std::mutex> lk(st->mu);
            active_gen = st->session_generation;
        }
        if (active_gen == 0) return;

        const uint64_t live_mode = session.active_mode_instance();
        const AdmissionDrainSummary summary = queue->drain_on_owner(session, active_gen, live_mode);
        if (!summary.single_step_requested) return;

        if (!session.single_step_tick()) return;

        const uint64_t stepped_frame = session.host().frame();
        if (!session.in_battle() || session.skirmish_over()) {
            record_battle_end_on_owner(session, active_gen);
        }

        if (capture_fn && sim_js) {
            uint64_t seq = 0;
            {
                std::lock_guard<std::mutex> lk(st->mu);
                if (st->session_generation != active_gen) return;
                seq = ++st->step_seq;
            }
            const int64_t t_start = profile::now_ns();
            std::shared_ptr<const void> payload;
            size_t cap_bytes = 0;
            std::string cap_err;
            if (capture_fn(session, *sim_js, seq, payload, cap_bytes, cap_err)) {
                auto pub = std::make_shared<SimOwnerPublication>();
                pub->payload = std::move(payload);
                pub->timing.sequence = seq;
                pub->timing.tick = seq;
                pub->timing.sim_frame = stepped_frame;
                pub->timing.start_ns = t_start;
                pub->timing.logic_end_ns = t_start;
                pub->timing.capture_end_ns = profile::now_ns();
                pub->timing.copy_bytes = cap_bytes;
                std::lock_guard<std::mutex> lk(st->mu);
                if (st->session_generation == active_gen) {
                    st->step_pub = std::move(pub);
                }
            }
        }
    };
    return owner_->enqueue_session_op(std::move(op));
}

void LiveSessionHost::begin_run(int64_t t0_ns) {
    if (owner_) owner_->begin_run(t0_ns);
}

bool LiveSessionHost::request_save_eligibility(uint64_t dialog_instance) {
    if (!owner_) return false;
    uint64_t gen = 0;
    uint64_t mode = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        gen = state_->session_generation;
        mode = state_->mode_instance;
    }
    return coordinator_.begin_eligibility_probe(*owner_, gen, mode, dialog_instance);
}

std::optional<SaveEligibilityResult> LiveSessionHost::poll_save_eligibility() {
    return coordinator_.poll_eligibility();
}

void LiveSessionHost::cancel_save_eligibility(uint64_t dialog_instance) {
    coordinator_.cancel_eligibility_probe(dialog_instance);
}

bool LiveSessionHost::request_save(SaveCheckpointRequest req) {
    if (!owner_) return false;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (req.session_generation == 0) req.session_generation = state_->session_generation;
        if (req.mode_instance == 0) req.mode_instance = state_->mode_instance;
    }
    return coordinator_.request_save_checkpoint(*owner_, std::move(req));
}

std::optional<SaveCheckpointResult> LiveSessionHost::poll_save_checkpoint() {
    return coordinator_.poll_save_checkpoint();
}

bool LiveSessionHost::commit_saved_crc(CrcRecord rec, uint64_t session_generation) {
    if (!owner_) return false;
    uint64_t gen = session_generation;
    if (gen == 0) {
        std::lock_guard<std::mutex> lk(state_->mu);
        gen = state_->session_generation;
    }
    return coordinator_.commit_saved_crc(*owner_, gen, std::move(rec));
}

bool LiveSessionHost::replace_from_save(std::string save_path, bool allow_different_data,
                                        LoadedSessionSnapshot& out_snap, bool* out_different_data,
                                        std::string* out_err, uint32_t park_timeout_ms) {
    if (!cfg_.data || !cfg_.sim_js) {
        if (out_err) *out_err = "LiveSessionHost: data and sim_js are required";
        return false;
    }

    const uint64_t next_gen = ++high_water_gen_;
    const std::string saved_path = save_path;

    SimOwnerConfig cand_cfg;
    cand_cfg.data = cfg_.data;
    cand_cfg.sim_js = cfg_.sim_js;
    cand_cfg.save_path = std::move(save_path);
    cand_cfg.allow_different_data = allow_different_data;
    cand_cfg.story_text = cfg_.story_text;
    cand_cfg.replay = cfg_.replay;
    cand_cfg.record = cfg_.record;
    cand_cfg.crc_cadence = cfg_.crc_cadence;
    cand_cfg.max_ticks = cfg_.max_ticks;
    cand_cfg.realtime_pacing = cfg_.realtime_pacing;
    // Keep candidate paused until state_ and coordinator_ are promoted, eliminating any pre-promotion tick race.
    cand_cfg.start_paused = true;
    cand_cfg.skip_initial_capture = cfg_.skip_initial_capture;
    cand_cfg.queue_capacity = cfg_.queue_capacity == 0 ? 1 : cfg_.queue_capacity;
    cand_cfg.media_gate = cfg_.media_gate;
    cand_cfg.session_generation = next_gen;

    SimOwnerHooks cand_hooks = make_hooks(next_gen, true, cfg_, nullptr, nullptr, nullptr, nullptr, false);

    if (!restore_replacement_session(owner_, std::move(cand_cfg), std::move(cand_hooks), out_snap, out_different_data,
                                     out_err, park_timeout_ms)) {
        return false;
    }

    // Retire outgoing coordinator probes/checkpoints and publish new state BEFORE releasing tick 1.
    coordinator_.cancel_all();
    cfg_.save_path = saved_path;
    cfg_.from_save = true;
    cfg_.spec = out_snap.spec;
    cfg_.session_generation = next_gen;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->session_generation = next_gen;
        state_->mode_instance = out_snap.mode_instance;
        state_->local_player = out_snap.local_player;
        state_->snapshot = out_snap;
        state_->autosave_written = false;
        state_->autosave_path.clear();
        state_->autosave_error.clear();
        state_->loaded_different_data = out_snap.loaded_with_different_data;
        state_->battle_end.reset();
        state_->step_pub.reset();
        state_->step_seq = 0;
        state_->active_owner = owner_.get();
    }
    if (!cfg_.start_paused && owner_) {
        owner_->begin_run();
    }
    return true;
}

std::shared_ptr<const SimOwnerPublication> LiveSessionHost::take_step_publication() {
    std::lock_guard<std::mutex> lk(state_->mu);
    std::shared_ptr<const SimOwnerPublication> out = std::move(state_->step_pub);
    state_->step_pub.reset();
    return out;
}

std::optional<LiveBattleEndSnapshot> LiveSessionHost::battle_end() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->battle_end;
}

void LiveSessionHost::stop_and_join() {
    if (cfg_.admission_queue) cfg_.admission_queue->request_cancel();
    if (cfg_.media_gate) cfg_.media_gate->request_cancel();
    coordinator_.cancel_all();
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->active_owner = nullptr;
    }
    if (owner_) {
        owner_->request_stop();
        owner_->join();
        owner_.reset();
    }
}

uint64_t LiveSessionHost::session_generation() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->session_generation;
}

uint64_t LiveSessionHost::mode_instance() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->mode_instance;
}

LoadedSessionSnapshot LiveSessionHost::snapshot() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->snapshot;
}

bool LiveSessionHost::autosave_written() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->autosave_written;
}

std::string LiveSessionHost::autosave_path() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->autosave_path;
}

std::string LiveSessionHost::autosave_error() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->autosave_error;
}

bool LiveSessionHost::loaded_different_data() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->loaded_different_data;
}

}  // namespace alamo::game
