#include "bench_threaded.hpp"

#include <cmath>
#include <cstdio>
#include <sstream>

#include "alamo/core/bytes.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/sim/story_session.hpp"

namespace alamo::game {

#ifdef ALAMO_GAME_HAVE_CONTROLS
TacticalHudView build_reduced_tactical_hud_view(const GameSession& session, const ui::HudConstants& hud_consts,
                                                std::vector<uint32_t>& sel_storage) {
    TacticalHudView v;
    v.local_player = session.local_player();
    v.consts = &hud_consts;
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    v.space = !tm || tm->kind() == objects::ModeKind::Space;
    v.standalone = session.spec().kind == SessionKind::Skirmish;
    sel_storage.clear();
    for (const objects::ObjectId id : session.host().selection(static_cast<uint8_t>(v.local_player)))
        sel_storage.push_back(static_cast<uint32_t>(id));
    v.selection = sel_storage;
    return v;
}
#endif

ThreadedBenchReplay::~ThreadedBenchReplay() { owner_.join(); }

bool ThreadedBenchReplay::start(const ThreadedBenchConfig& cfg, std::string* err) {
    hud_consts_ = cfg.hud_consts;
    SimOwnerConfig sc;
    sc.data = cfg.data;
    sc.sim_js = cfg.sim_js;
    sc.save_path = cfg.save_path;
    sc.story_text = cfg.story_text;
    sc.replay = cfg.replay;
    sc.record = nullptr;  // attached after load via GameSession::record_to so record_after_load stamps load_point
    sc.crc_cadence = cfg.crc_cadence;
    sc.max_ticks = cfg.max_ticks;
    sc.realtime_pacing = true;
    sc.start_paused = true;
    sc.skip_initial_capture = true;
    sc.queue_capacity = 4;
    sc.block_when_full = false;
    sc.hold_tick = cfg.hold_tick;
    sc.hold_ms = cfg.hold_ms;

    const GameData* data = cfg.data;
    commands::CommandRecording* rec = cfg.record;
    SimOwnerHooks hooks;
    hooks.on_session_ready = [this, data, rec](GameSession& s, std::string& ready_err) -> bool {
        bool ready = false;
#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
        const auto* ai = s.battles() ? s.battles()->tactical_ai() : nullptr;
        const auto* mode = s.host().modes().top_tactical();
        ready = mode && mode->kind() == objects::ModeKind::Space && ai && ai->controls(1) && ai->controls(2) &&
                data->battle_settings.space_steering && data->battle_settings.parallel_combat &&
                data->ai && data->ai->tactical && data->ai->tactical->amortize_ai && !ai->world().ai_lane();
#else
        (void)data;
#endif
        if (!ready) {
            ready_err = "live_space requires two tactical AIs in space with live settings and the AI lane off";
            return false;
        }
        if (rec) { *rec = {}; s.record_to(rec); }
        if (s.pause_requested()) s.set_paused(false);
        if (!BattleView::capture_start_info(s, start_info_, &ready_err)) return false;
        start_frame_ = s.host().frame();
        current_frame_ = start_frame_;
        seed_ = s.spec().seed;
        crc_cadence_ = s.host().crc_cadence();
        return true;
    };

    hooks.on_after_tick = [](const GameSession& s, uint64_t, std::string& after_err) -> bool {
        if (!s.in_battle()) {
            after_err = "reduced replay: battle ended (unsupported screen transition)";
            return false;
        }
        if (s.battle_choice_pending()) {
            after_err = "reduced replay: unsupported battle prompt";
            return false;
        }
        if (const sim::StorySession* story = s.host().story()) {
            if (const lua::PresentationLog* pl = const_cast<sim::StorySession*>(story)->presentation()) {
                if (pl->state().cinematic_mode) {
                    after_err = "reduced replay: unsupported cinematic feedback";
                    return false;
                }
            }
        }
        return true;
    };

    hooks.capture_fn = [this](const GameSession& s, jobs::JobSystem& js, uint64_t seq,
                              std::shared_ptr<const void>& out_payload, size_t& out_bytes,
                              std::string& cap_err) -> bool {
        if (!capture_) {
            cap_err = "ThreadedBenchReplay: BattleCapture not initialized";
            return false;
        }
        BattleCaptureInput in;
        in.fog_reinforce = false;
        in.fog_master = true;
        in.fog_distance = true;
        in.fow_render_hidden = false;
        in.discontinuity = (seq == 0);
#ifdef ALAMO_GAME_HAVE_CONTROLS
        TacticalHudView hv;
        if (hud_consts_) {
            hv = build_reduced_tactical_hud_view(s, *hud_consts_, sel_scratch_);
            in.hud_view = &hv;
        }
#endif
        auto res = std::make_shared<BattleCaptureOutput>(capture_->capture_detached(s, js, in));
        if (!res->published || !res->snapshot) {
            cap_err = "ThreadedBenchReplay: battle capture returned empty snapshot";
            return false;
        }
        if (seq > 0) {
            std::lock_guard<std::mutex> lk(meta_mu_);
            hud_meta_.push_back(OwnerTickHudMeta{seq, res->hud_copy_ms, res->hud_alloc_bytes,
                                                 res->hud_retained_bytes, res->copy_ms});
        }
        out_bytes = res->copy_bytes;
        out_payload = std::move(res);
        return true;
    };

    return owner_.start(std::move(sc), std::move(hooks), err);
}

bool ThreadedBenchReplay::attach_view_and_capture_initial(const BattleView& bview, const GameData& data,
                                                          std::string* err) {
    BattleCaptureConfig cap_cfg;
    cap_cfg.table = bview.pinned_table();
    cap_cfg.beam_styles = bview.pinned_beam_styles();
    cap_cfg.types = &data.types;
    cap_cfg.local_player = bview.local_player();
    cap_cfg.space = bview.space();
    cap_cfg.status_bones = bview.status_bones();
    cap_cfg.target_poses = bview.target_poses();
    capture_ = std::make_unique<BattleCapture>(std::move(cap_cfg));
    return owner_.trigger_initial_capture(err);
}

uint32_t ThreadedBenchReplay::drain_into(BattleView& bview, uint64_t& last_frame_out, uint64_t& last_tick_out,
                                         uint64_t& last_completed_ns_out, uint64_t& prior_completed_ns_out,
                                         uint32_t& period_ms_out) {
    uint32_t drained_ticks = 0;
    while (auto pub = owner_.pop_publication()) {
        if (!pub->payload) continue;
        const auto res = std::static_pointer_cast<const BattleCaptureOutput>(pub->payload);
        bview.accept_published(*res);
        current_frame_ = pub->timing.sim_frame;
        if (pub->timing.sequence > 0) {
            published_ticks_ = pub->timing.tick;
            ++drained_ticks;
        }
        last_frame_out = current_frame_;
        last_tick_out = published_ticks_;
        if (res->snapshot) {
            last_completed_ns_out = res->snapshot->timing.completed_ns;
            prior_completed_ns_out = res->snapshot->timing.prior_completed_ns;
            period_ms_out = res->snapshot->timing.period_ms;
        }
    }
    return drained_ticks;
}

void ThreadedBenchReplay::record_held_camera(uint64_t frame_index, double elapsed_ms, float x, float y, float z) {
    held_samples_.push_back(HeldTickCameraSample{frame_index, current_frame_, elapsed_ms, x, y, z});
}

bool ThreadedBenchReplay::write_owner_ticks_csv(const std::string& path) const {
    const std::vector<SimOwnerTiming> timings = owner_.tick_timings();
    std::vector<OwnerTickHudMeta> meta;
    {
        std::lock_guard<std::mutex> lk(meta_mu_);
        meta = hud_meta_;
    }
    std::ostringstream out;
    out << "tick,sim_frame,start_ns,logic_end_ns,capture_end_ns,publish_end_ns,logic_ms,capture_ms,hud_copy_ms,"
           "publish_ms,total_ms,lateness_ms,copy_bytes,hud_alloc_bytes,hud_retained_bytes,held\n";
    for (size_t i = 0; i < timings.size(); ++i) {
        const SimOwnerTiming& t = timings[i];
        const OwnerTickHudMeta m = i < meta.size() ? meta[i] : OwnerTickHudMeta{};
        out << t.tick << ',' << t.sim_frame << ',' << t.start_ns << ',' << t.logic_end_ns << ','
            << t.capture_end_ns << ',' << t.publish_end_ns << ',' << t.logic_ms << ',' << t.capture_ms << ','
            << m.hud_copy_ms << ',' << t.publish_ms << ',' << t.total_ms << ',' << t.lateness_ms << ','
            << t.copy_bytes << ',' << m.hud_alloc_bytes << ',' << m.hud_retained_bytes << ','
            << (t.held ? 1 : 0) << '\n';
    }
    return write_text_file(path, out.str());
}

}  // namespace alamo::game