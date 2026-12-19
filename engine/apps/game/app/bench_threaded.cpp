#include "bench_threaded.hpp"

#include <cmath>
#include <cstdio>
#include <sstream>

#include "alamo/core/bytes.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_model.hpp"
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
    data_ = cfg.data;
    hud_consts_ = cfg.hud_consts;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    hud_types_ = cfg.hud_types;
#endif
    reduced_ = cfg.reduced;
    land_ = cfg.land;
    show_path_lines_ = cfg.show_path_lines;
    record_event_log_ = cfg.record_event_log;
    shot_z_adjust_ = cfg.shot_z_adjust;
    audio_stream_ = cfg.audio_stream;
    notice_stream_ = cfg.notice_stream;
    owner_observers_ = BattleObservers{};
    drained_audio_cursor_ = 0;
    drained_notice_cursor_ = 0;
    {
        std::lock_guard<std::mutex> lk(meta_mu_);
        hud_meta_.clear();
        pending_ticks_.clear();
    }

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
    sc.allow_isolated_profile = cfg.profile;

    const GameData* data = cfg.data;
    commands::CommandRecording* rec = cfg.record;
    const bool expect_lane = cfg.ai_lane;
    const bool expect_land = cfg.land;
    const char* label = expect_land ? "live_land" : "live_space";
    SimOwnerHooks hooks;
    hooks.on_session_ready = [this, data, rec, expect_lane, expect_land, label](GameSession& s, std::string& ready_err) -> bool {
        bool ready = false;
#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
        const auto* ai = s.battles() ? s.battles()->tactical_ai() : nullptr;
        const auto* mode = s.host().modes().top_tactical();
        if (expect_land) {
            ready = mode && mode->kind() == objects::ModeKind::Land && ai && ai->controls(1) &&
                    data->battle_settings.parallel_combat &&
                    data->ai && data->ai->tactical && data->ai->tactical->amortize_ai &&
                    ai->world().ai_lane() == expect_lane;
        } else {
            ready = mode && mode->kind() == objects::ModeKind::Space && ai && ai->controls(1) && ai->controls(2) &&
                    data->battle_settings.space_steering && data->battle_settings.parallel_combat &&
                    data->ai && data->ai->tactical && data->ai->tactical->amortize_ai &&
                    ai->world().ai_lane() == expect_lane;
        }
        if (ai) ai_lane_ = ai->world().ai_lane();
#else
        (void)data;
        (void)expect_lane;
        (void)expect_land;
#endif
        if (!ready) {
            ready_err = std::string(label) + (expect_land ? " requires tactical AI on land with live settings and the AI lane "
                                                          : " requires two tactical AIs in space with live settings and the AI lane ") +
                        (expect_lane ? "on" : "off");
            return false;
        }
        s.set_presentation_events(!reduced_);
        if (rec) {
            *rec = {};
            s.record_to(rec);
        }
        if (s.pause_requested()) s.set_paused(false);
        if (!BattleView::capture_start_info(s, start_info_, &ready_err)) return false;
        current_frame_ = s.host().frame();
        seed_ = s.spec().seed;
        crc_cadence_ = s.host().crc_cadence();
        initial_pres_events_ = 0;
        initial_holocron_entries_ = 0;
#ifdef ALAMO_SIM_HAVE_STORY
        if (const sim::StorySession* story = s.host().story()) {
            if (const lua::PresentationLog* pl = const_cast<sim::StorySession*>(story)->presentation())
                initial_pres_events_ = pl->events().size();
            if (const lua::StoryHolocron* h = story->holocron())
                initial_holocron_entries_ = h->entries().size();
        }
#endif
        return true;
    };

    hooks.on_after_tick = [this, label](const GameSession& s, uint64_t, std::string& after_err) -> bool {
        if (!s.in_battle()) {
            after_err = std::string(label) + " dedicated replay: battle ended (unsupported screen transition)";
            return false;
        }
        if (s.battle_choice_pending()) {
            after_err = std::string(label) + " dedicated replay: unsupported battle prompt";
            return false;
        }
        if (s.pause_requested()) {
            after_err = std::string(label) + " dedicated replay: unsupported story or session pause";
            return false;
        }
        if (s.special_dialog() != nullptr) {
            after_err = std::string(label) + " dedicated replay: unsupported special dialog";
            return false;
        }
#ifdef ALAMO_SIM_HAVE_STORY
        if (const sim::StorySession* story = s.host().story()) {
            if (const lua::StoryHolocron* h = story->holocron(); h && h->entries().size() > initial_holocron_entries_) {
                after_err = std::string(label) + " dedicated replay: unsupported story summary or holocron popup";
                return false;
            }
            if (const lua::PresentationLog* pl = const_cast<sim::StorySession*>(story)->presentation()) {
                if (pl->state().cinematic_mode) {
                    after_err = std::string(label) + " dedicated replay: unsupported cinematic feedback";
                    return false;
                }
                const auto& evs = pl->events();
                for (size_t i = initial_pres_events_; i < evs.size(); ++i) {
                    const lua::PresentationOp op = evs[i].op;
                    if (op == lua::PresentationOp::PlayBinkMovie) {
                        after_err = std::string(label) + " dedicated replay: unsupported movie playback";
                        return false;
                    }
                    if (op == lua::PresentationOp::ActivateRetryDialog) {
                        after_err = std::string(label) + " dedicated replay: unsupported retry box";
                        return false;
                    }
                    if (op == lua::PresentationOp::GameMessage) {
                        after_err = std::string(label) + " dedicated replay: unsupported story dialog or message";
                        return false;
                    }
                }
                initial_pres_events_ = evs.size();
            }
        }
#endif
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
        in.capture_full_hud = !reduced_;
        in.show_path_lines = show_path_lines_;
#ifdef ALAMO_GAME_HAVE_CONTROLS
        TacticalHudView hv;
        if (reduced_ && hud_consts_) {
            hv = build_reduced_tactical_hud_view(s, *hud_consts_, sel_scratch_);
            in.hud_view = &hv;
        }
#endif
        auto res = std::make_shared<BattleCaptureOutput>(capture_->capture_detached(s, js, in));
        if (!res->published || !res->snapshot) {
            cap_err = "ThreadedBenchReplay: battle capture returned empty snapshot";
            return false;
        }

        double audio_ms = 0.0;
        double notice_ms = 0.0;
        uint64_t audio_cur = 0;
        uint64_t notice_cur = 0;
        size_t stream_retained = 0;

        if (seq > 0 && !reduced_ && data_) {
            BattleStreamsCaptureResult sc_res = capture_battle_streams_for_session(
                s, data_->types, start_info_.local_player, owner_observers_, shot_z_adjust_);
            audio_ms = sc_res.audio_copy_ms;
            notice_ms = sc_res.notice_copy_ms;
            if (audio_stream_) {
                audio_cur = audio_stream_->publish(std::move(sc_res.audio));
                stream_retained += audio_stream_->retained_bytes();
            }
            if (notice_stream_) {
                (void)notice_stream_->publish(std::move(sc_res.notices), &notice_cur);
                stream_retained += notice_stream_->retained_bytes();
            }
        }

        if (seq > 0) {
            std::lock_guard<std::mutex> lk(meta_mu_);
            const size_t total_retained = res->copy_bytes + res->hud_retained_bytes + stream_retained;
            hud_meta_.push_back(OwnerTickHudMeta{
                res->hud_copy_ms, res->hud_alloc_bytes, res->hud_retained_bytes, audio_ms, notice_ms, total_retained});
            PendingDrainedTick pt;
            pt.seq = seq;
            pt.sim_frame = res->tick;
            pt.snapshot_digest = res->snapshot_digest;
            pt.hud_digest = res->hud_digest;
            pt.audio_cursor = audio_cur;
            pt.notice_cursor = notice_cur;
            // Delivered via pending_ticks_ so bounded snapshot drops during presentation stalls never lose transient events.
            pt.transients = std::move(res->events);
            res->events.clear();
            constexpr size_t kMaxPendingTicks = 512;
            while (pending_ticks_.size() >= kMaxPendingTicks) pending_ticks_.pop_front();
            pending_ticks_.push_back(std::move(pt));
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
    cap_cfg.standalone = start_info_.standalone;
    cap_cfg.fleet_groups_option = start_info_.fleet_groups_option;
    cap_cfg.faction_icon = start_info_.faction_icon;
    cap_cfg.status_bones = bview.status_bones();
    cap_cfg.target_poses = bview.target_poses();
#ifdef ALAMO_GAME_HAVE_CONTROLS
    cap_cfg.hud_types = hud_types_;
    cap_cfg.hud_consts = hud_consts_;
#endif
    capture_ = std::make_unique<BattleCapture>(std::move(cap_cfg));
    return owner_.trigger_initial_capture(err);
}

uint32_t ThreadedBenchReplay::drain_into(BattleView& bview,
                                         std::vector<BenchReplayRuntime::PendingTick>* out_pending,
                                         bool drain_all_remaining) {
    std::vector<std::shared_ptr<const SimOwnerPublication>> pubs;
    while (auto pub = owner_.pop_publication()) {
        if (pub->payload) pubs.push_back(std::move(pub));
    }
    if (pubs.empty() && !drain_all_remaining) return 0;

    const uint64_t max_seq = drain_all_remaining ? UINT64_MAX : pubs.back()->timing.sequence;
    std::vector<PendingDrainedTick> drained_meta;
    if (max_seq > 0) {
        std::lock_guard<std::mutex> lk(meta_mu_);
        while (!pending_ticks_.empty() && pending_ticks_.front().seq <= max_seq) {
            drained_meta.push_back(std::move(pending_ticks_.front()));
            pending_ticks_.pop_front();
        }
    }

    std::vector<render::SnapshotEvent> transients;
    for (PendingDrainedTick& pt : drained_meta) {
        if (pt.audio_cursor > drained_audio_cursor_) drained_audio_cursor_ = pt.audio_cursor;
        if (pt.notice_cursor > drained_notice_cursor_) drained_notice_cursor_ = pt.notice_cursor;
        if (record_event_log_ && out_pending) {
            uint32_t t_count = 0;
            uint64_t t_digest = 0;
            deterministic_transient_summary_from_events(pt.sim_frame, pt.transients, t_count, t_digest);
            out_pending->push_back(BenchReplayRuntime::PendingTick{
                pt.seq, pt.sim_frame, pt.snapshot_digest, pt.hud_digest, t_count, t_digest,
                pt.audio_cursor, pt.notice_cursor});
        }
        if (!pt.transients.empty()) {
            transients.insert(transients.end(), std::make_move_iterator(pt.transients.begin()),
                              std::make_move_iterator(pt.transients.end()));
        }
    }

    uint32_t drained_ticks = 0;
    for (size_t i = 0; i < pubs.size(); ++i) {
        const auto& pub = pubs[i];
        const auto res = std::static_pointer_cast<const BattleCaptureOutput>(pub->payload);
        if (i + 1 == pubs.size() && !transients.empty()) {
            BattleCaptureOutput merged = *res;
            merged.events.insert(merged.events.begin(), transients.begin(), transients.end());
            bview.accept_published(merged);
        } else {
            bview.accept_published(*res);
        }
        current_frame_ = pub->timing.sim_frame;
        if (pub->timing.sequence > 0) {
            published_ticks_ = pub->timing.tick;
            ++drained_ticks;
        }
    }
    return drained_ticks;
}

void ThreadedBenchReplay::record_held_camera(uint64_t frame_index, float x, float y, float z) {
    held_samples_.push_back(HeldTickCameraSample{frame_index, x, y, z});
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
           "publish_ms,total_ms,lateness_ms,copy_bytes,hud_alloc_bytes,hud_retained_bytes,held,"
           "audio_copy_ms,notice_copy_ms,retained_bytes,queue_depth\n";
    for (size_t i = 0; i < timings.size(); ++i) {
        const SimOwnerTiming& t = timings[i];
        const OwnerTickHudMeta m = i < meta.size() ? meta[i] : OwnerTickHudMeta{};
        out << t.tick << ',' << t.sim_frame << ',' << t.start_ns << ',' << t.logic_end_ns << ','
            << t.capture_end_ns << ',' << t.publish_end_ns << ',' << t.logic_ms << ',' << t.capture_ms << ','
            << m.hud_copy_ms << ',' << t.publish_ms << ',' << t.total_ms << ',' << t.lateness_ms << ','
            << t.copy_bytes << ',' << m.hud_alloc_bytes << ',' << m.hud_retained_bytes << ','
            << (t.held ? 1 : 0) << ',' << m.audio_copy_ms << ',' << m.notice_copy_ms << ','
            << m.retained_bytes << ',' << t.queue_depth << '\n';
    }
    return write_text_file(path, out.str());
}

bool start_dedicated_live_skirmish(const DedicatedSkirmishConfig& cfg, DedicatedSkirmishRuntime& out, std::string* err) {
    struct SharedCaptureState {
        std::unique_ptr<BattleCapture> capture;
        BattleObservers observers;
        const GameData* data = nullptr;
        const ui::HudConstants* hud_consts = nullptr;
#ifdef ALAMO_GAME_HAVE_CONTROLS
        std::span<const ui::HudTypeInfo> hud_types;
#endif
        bool show_path_lines = false;
        std::function<float(objects::TypeIndex)> shot_z_adjust;
        OrderedBattleAudioStream* audio_stream = nullptr;
        OrderedBattleNoticeStream* notice_stream = nullptr;
        BattleView::StartInfo start_info;
    };
    auto st = std::make_shared<SharedCaptureState>();
    st->data = cfg.data;
    st->hud_consts = cfg.hud_consts;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    st->hud_types = cfg.hud_types;
#endif
    st->show_path_lines = cfg.show_path_lines;
    st->shot_z_adjust = cfg.shot_z_adjust;
    st->audio_stream = cfg.audio_stream;
    st->notice_stream = cfg.notice_stream;

    auto live = std::make_shared<LiveSessionHost>();
    LiveSessionConfig lcfg;
    lcfg.data = cfg.data;
    lcfg.sim_js = cfg.sim_js;
    lcfg.spec = cfg.spec;
    lcfg.saves_dir = cfg.saves_dir;
    lcfg.session_title = cfg.session_title;
    lcfg.playthrough = cfg.playthrough;
    lcfg.playthrough_started = cfg.playthrough_started;
    lcfg.autosave_time = cfg.autosave_time;
    lcfg.fleet_cohesion = cfg.fleet_cohesion;
    lcfg.session_generation = cfg.session_generation;
    lcfg.realtime_pacing = true;
    lcfg.start_paused = true;
    lcfg.skip_initial_capture = true;
    lcfg.queue_capacity = 4;
    lcfg.story_text = cfg.story_text;
    lcfg.admission_queue = cfg.admission_queue;
    lcfg.media_gate = cfg.media_gate;
    lcfg.on_battle_ready = [st](GameSession& session, std::string& ready_err) -> bool {
        if (!BattleView::capture_start_info(session, st->start_info, &ready_err)) return false;
        if (const auto view = sim::live_battle_view(session.battle()))
            st->observers.seed_reserves(*view, st->start_info.local_player);
        return true;
    };
    lcfg.capture_fn = [st](const GameSession& s, jobs::JobSystem& js, uint64_t seq,
                           std::shared_ptr<const void>& out_payload, size_t& out_bytes,
                           std::string& cap_err) -> bool {
        if (!st->capture) {
            cap_err = "DedicatedSkirmish: BattleCapture not initialized";
            return false;
        }
        BattleCaptureInput in;
        in.fog_reinforce = false;
        in.fog_master = true;
        in.fog_distance = true;
        in.fow_render_hidden = false;
        in.discontinuity = (seq == 0);
        in.capture_full_hud = true;
        in.show_path_lines = st->show_path_lines;
        auto res = std::make_shared<BattleCaptureOutput>(st->capture->capture_detached(s, js, in));
        if (!res->published || !res->snapshot) {
            cap_err = "DedicatedSkirmish: battle capture returned empty snapshot";
            return false;
        }
        if (seq > 0 && st->data) {
            BattleStreamsCaptureResult sc_res = capture_battle_streams_for_session(
                s, st->data->types, st->start_info.local_player, st->observers, st->shot_z_adjust);
            if (st->audio_stream) (void)st->audio_stream->publish(std::move(sc_res.audio));
            if (st->notice_stream) (void)st->notice_stream->publish(std::move(sc_res.notices));
        }
        out_bytes = res->copy_bytes;
        out_payload = std::move(res);
        return true;
    };
    if (!live->start(std::move(lcfg), err)) return false;

    out.host = live;
    out.start_info = st->start_info;
    out.attach_and_begin = [live, st](const BattleView& bview, std::string* attach_err) -> bool {
        BattleCaptureConfig cap_cfg;
        cap_cfg.table = bview.pinned_table();
        cap_cfg.beam_styles = bview.pinned_beam_styles();
        cap_cfg.types = st->data ? &st->data->types : nullptr;
        cap_cfg.local_player = bview.local_player();
        cap_cfg.space = bview.space();
        cap_cfg.standalone = st->start_info.standalone;
        cap_cfg.fleet_groups_option = st->start_info.fleet_groups_option;
        cap_cfg.faction_icon = st->start_info.faction_icon;
        cap_cfg.generation = live->session_generation();
        cap_cfg.mode_instance = live->mode_instance();
        cap_cfg.status_bones = bview.status_bones();
        cap_cfg.target_poses = bview.target_poses();
#ifdef ALAMO_GAME_HAVE_CONTROLS
        cap_cfg.hud_types = st->hud_types;
        cap_cfg.hud_consts = st->hud_consts;
#endif
        st->capture = std::make_unique<BattleCapture>(std::move(cap_cfg));
        if (!live->owner() || !live->owner()->trigger_initial_capture(attach_err)) return false;
        live->begin_run(profile::now_ns());
        return true;
    };
    return true;
}

uint32_t drain_live_skirmish_into(LiveSessionHost& live, BattleView& bview) {
    uint32_t drained = 0;
    if (SimOwner* owner = live.owner()) {
        while (auto pub = owner->pop_publication()) {
            if (!pub->payload) continue;
            const auto res = std::static_pointer_cast<const BattleCaptureOutput>(pub->payload);
            bview.accept_published(*res);
            if (pub->timing.sequence > 0) ++drained;
        }
    }
    if (auto step_pub = live.take_step_publication()) {
        if (step_pub->payload) {
            const auto res = std::static_pointer_cast<const BattleCaptureOutput>(step_pub->payload);
            bview.accept_published(*res);
            ++drained;
        }
    }
    return drained;
}

}  // namespace alamo::game
