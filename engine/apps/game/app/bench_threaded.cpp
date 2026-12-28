#include "bench_threaded.hpp"
#include "alamo/render/galactic/galactic_view_options.hpp"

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
    audio_rules_ = cfg.audio_rules;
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
                s, data_->types, start_info_.local_player, owner_audio_, owner_observers_, shot_z_adjust_);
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
#ifdef ALAMO_DEV_TOOLS
    cap_cfg.debug = bview.debug;
#endif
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
    owner_audio_.begin(audio_rules_, start_info_.player_factions);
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

namespace {

// A battle tick as the dedicated sessions capture it.
struct OwnerBattleInput {
    HudFocus focus;
    BattleCaptureInput in;
    OwnerBattleInput(const HudFocusChannel& channel, bool show_path_lines) : focus(channel.focus()) {
        in.fog_reinforce = false;
        in.fog_master = true;
        in.fog_distance = true;
        in.fow_render_hidden = false;
        in.capture_full_hud = true;
        in.show_path_lines = show_path_lines;
        in.hud_focus = &focus;
    }
    OwnerBattleInput(const OwnerBattleInput&) = delete;
};

}  // namespace

bool start_dedicated_live_skirmish(const DedicatedSkirmishConfig& cfg, DedicatedSkirmishRuntime& out, std::string* err) {
    struct SharedCaptureState {
        std::shared_ptr<HudFocusChannel> hud_focus = std::make_shared<HudFocusChannel>();
        std::unique_ptr<BattleCapture> capture;
        BattleObservers observers;
        BattleAudioCapture audio;
        BattleAudioRules audio_rules;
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
    st->audio_rules = cfg.audio_rules;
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
        st->audio.begin(st->audio_rules, st->start_info.player_factions);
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
        OwnerBattleInput tick(*st->hud_focus, st->show_path_lines);
        tick.in.discontinuity = (seq == 0);
        auto res = std::make_shared<BattleCaptureOutput>(st->capture->capture_detached(s, js, tick.in));
        if (!res->published || !res->snapshot) {
            cap_err = "DedicatedSkirmish: battle capture returned empty snapshot";
            return false;
        }
        if (seq > 0 && st->data) {
            BattleStreamsCaptureResult sc_res = capture_battle_streams_for_session(
                s, st->data->types, st->start_info.local_player, st->audio, st->observers, st->shot_z_adjust);
            if (st->audio_stream) (void)st->audio_stream->publish(std::move(sc_res.audio));
            if (st->notice_stream) (void)st->notice_stream->publish(std::move(sc_res.notices));
        }
        out_bytes = res->copy_bytes;
        out_payload = std::move(res);
        return true;
    };
    lcfg.hud_focus = st->hud_focus;
    lcfg.refresh_hud_fn = [st](const GameSession& s) {
        if (st->capture) st->hud_focus->post(st->capture->refresh_hud(s, OwnerBattleInput(*st->hud_focus, st->show_path_lines).in));
    };
    if (!live->start(std::move(lcfg), err)) return false;

    out.host = live;
    out.start_info = std::make_shared<const BattleView::StartInfo>(st->start_info);
    out.attach = [st](LiveSessionHost& host, const BattleView& bview, std::string* attach_err) -> bool {
        BattleCaptureConfig cap_cfg;
#ifdef ALAMO_DEV_TOOLS
        cap_cfg.debug = bview.debug;
#endif
        cap_cfg.table = bview.pinned_table();
        cap_cfg.beam_styles = bview.pinned_beam_styles();
        cap_cfg.types = st->data ? &st->data->types : nullptr;
        cap_cfg.local_player = bview.local_player();
        cap_cfg.space = bview.space();
        cap_cfg.standalone = st->start_info.standalone;
        cap_cfg.fleet_groups_option = st->start_info.fleet_groups_option;
        cap_cfg.faction_icon = st->start_info.faction_icon;
        cap_cfg.generation = host.session_generation();
        cap_cfg.mode_instance = host.mode_instance();
        cap_cfg.status_bones = bview.status_bones();
        cap_cfg.target_poses = bview.target_poses();
#ifdef ALAMO_GAME_HAVE_CONTROLS
        cap_cfg.hud_types = st->hud_types;
        cap_cfg.hud_consts = st->hud_consts;
#endif
        st->capture = std::make_unique<BattleCapture>(std::move(cap_cfg));
        if (!host.owner() || !host.owner()->trigger_initial_capture(attach_err)) return false;
        host.owner()->set_tick_hold(true);  // before the run is released, so no tick slips through
        host.begin_run(profile::now_ns());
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

namespace {

struct SharedCampaignCapture {
    std::shared_ptr<HudFocusChannel> hud_focus = std::make_shared<HudFocusChannel>();
    std::mutex palette_mu;
    std::optional<GalacticView::PaletteUpdate> palette_update;  // set on the owner, taken by drain_live_campaign_into
    std::mutex battle_mu;
    std::unique_ptr<BattleCapture> battle_capture;
    BattleObservers observers;
    BattleAudioCapture audio;
    BattleAudioRules audio_rules;
    int32_t battle_local_player = 0;
    const GameData* data = nullptr;
    const ui::HudConstants* hud_consts = nullptr;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::span<const ui::HudTypeInfo> hud_types;
#endif
    bool show_path_lines = false;
    const render::GalacticTypeTable* galactic_types = nullptr;
    std::vector<render::FactionColor> faction_colors;
    render::SimplifiedColors simplified_colors;
    bool simplified_requested = false;  // main thread: simplified_colors.on as last asked for
    render::CorruptionPathSettings corruption_path;
    Vec3 default_start{};
    std::vector<int32_t> route_owners;
    GalacticView::StartInfo galactic_start;
    std::shared_ptr<const render::GalacticSnapshot> battle_galaxy;  // DedicatedCampaignRuntime::battle_galaxy
    std::function<float(objects::TypeIndex)> shot_z_adjust;
    OrderedBattleAudioStream* audio_stream = nullptr;
    OrderedBattleNoticeStream* notice_stream = nullptr;
    uint32_t preview_kind = 0, preview_planet = 0;  // #2068 owner thread: the App's special-ability preview panel
};

}  // namespace

static bool capture_galactic_start_info(const GameSession& session, std::span<const render::FactionColor> colors,
                                      const render::SimplifiedColors& simplified,
                                      const render::CorruptionPathSettings& corruption_path, const Vec3& default_start,
                                      GalacticView::StartInfo& out) {
    const galactic::GalacticSim* sim = session.galaxy();
    if (!sim) return false;
    out = {};
    out.local_player = session.local_player();
    if (out.local_player >= 0 && static_cast<size_t>(out.local_player) < sim->players().size()) {
        const uint32_t f = sim->players()[static_cast<size_t>(out.local_player)].faction;
        if (f < sim->rules().factions.size()) out.local_faction = sim->rules().factions[f].name;
    }
    out.palette = render::make_galactic_palette(*sim, colors, out.local_player, simplified);
    out.view_options = render::galactic_view_options(*sim);
    out.view_options.viewpoint = out.local_player;
    out.view_options.friendly = render::route_friendly_players(*sim, out.local_player);
    out.view_options.corruption_path = corruption_path;
    out.view_options.simplified_colors = simplified.on;
    out.view_options.rings = false;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (size_t i = 0; i < sim->map().planets.size(); ++i) {
        if (!(sim->map().planets.flags[i] & kPlanetHasPlanetBehavior)) continue;
        const Vec3& p = sim->map().planets.position[i];
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
    }
    if (x0 > x1) x0 = y0 = x1 = y1 = 0;
    out.bounds = {x0, y0, x1, y1};
    out.start_look_at = {default_start.x, default_start.y, 0.0f};
    const PlanetIndex home = sim->home_planet(out.local_player);
    if (home != kInvalidPlanet && home < sim->planets().size() && sim->planets()[home].is_planet) {
        const Vec3& hp = sim->planets()[home].position;
        out.start_look_at = {hp.x, hp.y, 0.0f};
    }
    return true;
}

static std::shared_ptr<const render::GalacticSnapshot> capture_galactic_detached(
    const GameSession& session, jobs::JobSystem& js, const render::GalacticTypeTable& types,
    const render::GalacticPalette& palette, std::span<const render::FactionColor> colors,
    const render::SimplifiedColors& simplified, int32_t local_player, std::vector<int32_t>& route_owners,
    const GalacticSessionCaptureInputs& in) {
    auto snap = std::make_shared<render::GalacticSnapshot>();
    if (!render::capture_galactic_snapshot(session.host(), types, palette, *snap, jobs::make_parallel_for(js)))
        return nullptr;
    if (const galactic::GalacticSim* g = render::find_galactic_sim(session.host())) {
        render::apply_galactic_fog(*g, local_player, *snap);
        render::apply_galactic_route_owners(*g, local_player, *snap, route_owners);
        GalacticSessionCaptureInputs local_in = in;
        local_in.simplified_colors = simplified.on;
        const auto simple = simplified.on ? render::simplified_owner_colors(*g, local_player, simplified)
                                          : std::vector<std::optional<materials::float4>>{};
        auto to8 = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
        auto resolve_color = [colors, simplified, g, &simple, to8](int32_t owner, bool text,
                                                                   render::GalacticRgba8& out) -> bool {
            const galactic::GalacticRules& rules = g->rules();
            uint32_t fi = rules.neutral_faction();
            if (owner >= 0 && static_cast<size_t>(owner) < g->players().size())
                fi = g->players()[static_cast<size_t>(owner)].faction;
            if (fi >= rules.factions.size()) return false;
            materials::float4 c;
            const std::string_view name = rules.factions[fi].name;
            if (!(text ? render::faction_text_color(colors, name, c) : render::faction_map_color(colors, name, c)))
                return false;
            if (!text && owner >= 0 && simplified.on && static_cast<size_t>(owner) < simple.size() &&
                simple[static_cast<size_t>(owner)])
                c = *simple[static_cast<size_t>(owner)];
            out = {to8(c.x), to8(c.y), to8(c.z), 255};
            return true;
        };
        if (!local_in.faction_color) local_in.faction_color = resolve_color;
        if (!local_in.corrupt_side_color) {
            local_in.corrupt_side_color = [colors, g, &resolve_color, to8](render::GalacticRgba8& out) -> bool {
                const std::string_view side = g->rules().constants.corrupt_side_name;
                for (size_t p = 0; p < g->players().size(); ++p)
                    if (const uint32_t f = g->players()[p].faction;
                        f < g->rules().factions.size() && ascii_iequals(g->rules().factions[f].name, side))
                        return resolve_color(static_cast<int32_t>(p), false, out);
                materials::float4 c;
                if (!render::faction_map_color(colors, side, c)) return false;
                out = {to8(c.x), to8(c.y), to8(c.z), 255};
                return true;
            };
        }
        auto panels = std::make_shared<render::GalacticPanelSnapshot>();
        if (capture_galactic_session_panels(session, local_in, *panels)) snap->panels = std::move(panels);
    }
    return snap;
}

bool start_dedicated_live_campaign(const DedicatedCampaignConfig& cfg, DedicatedCampaignRuntime& out, std::string* err) {
    auto st = std::make_shared<SharedCampaignCapture>();
    st->data = cfg.data;
    st->hud_consts = cfg.hud_consts;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    st->hud_types = cfg.hud_types;
#endif
    st->show_path_lines = cfg.show_path_lines;
    st->galactic_types = cfg.galactic_types;
    st->faction_colors = cfg.faction_colors;
    st->simplified_colors = cfg.simplified_colors;
    st->simplified_requested = cfg.simplified_colors.on;
    st->corruption_path = cfg.corruption_path;
    st->default_start = cfg.default_galactic_start;
    st->shot_z_adjust = cfg.shot_z_adjust;
    st->audio_rules = cfg.audio_rules;
    st->audio_stream = cfg.audio_stream;
    st->notice_stream = cfg.notice_stream;

    auto live = std::make_shared<LiveSessionHost>();
    LiveSessionConfig lcfg;
    lcfg.data = cfg.data;
    lcfg.sim_js = cfg.sim_js;
    lcfg.spec = cfg.spec;
    lcfg.save_path = cfg.save_path;
    lcfg.allow_different_data = cfg.allow_different_data;
    lcfg.saves_dir = cfg.saves_dir;
    lcfg.session_title = cfg.session_title;
    lcfg.playthrough = cfg.playthrough;
    lcfg.playthrough_started = cfg.playthrough_started;
    lcfg.autosave_time = cfg.autosave_time;
    lcfg.fleet_cohesion = cfg.fleet_cohesion;
    lcfg.session_generation = cfg.session_generation;
    lcfg.realtime_pacing = true;
    lcfg.enable_campaign_poll = true;
    lcfg.hold_on_battle_enter = true;
    lcfg.start_paused = true;
    lcfg.skip_initial_capture = false;
    lcfg.queue_capacity = 4;
    lcfg.story_text = cfg.story_text;
    lcfg.admission_queue = cfg.admission_queue;
    lcfg.media_gate = cfg.media_gate;

    const auto capture_galaxy = [st](const GameSession& s, jobs::JobSystem& js) {
        GalacticSessionCaptureInputs in;
        in.data = st->data;
        in.preview_kind = st->preview_kind;
        in.preview_planet_id = st->preview_planet;
#ifdef ALAMO_GAME_HAVE_CONTROLS
        in.hud_types = st->hud_types;
#endif
        return capture_galactic_detached(s, js, *st->galactic_types, st->galactic_start.palette, st->faction_colors,
                                         st->simplified_colors, st->galactic_start.local_player, st->route_owners, in);
    };
    lcfg.on_battle_ready = [st, capture_galaxy, js = cfg.sim_js](GameSession& session, std::string& ready_err) -> bool {
        if (!capture_galactic_start_info(session, st->faction_colors, st->simplified_colors, st->corruption_path,
                                              st->default_start, st->galactic_start)) {
            ready_err = "DedicatedCampaign: failed to capture GalacticView::StartInfo";
            return false;
        }
        if (session.in_battle() && js && st->galactic_types) st->battle_galaxy = capture_galaxy(session, *js);
        return true;
    };
    lcfg.on_battle_enter = [st](GameSession& session, std::shared_ptr<const void>& out_start_info,
                                std::string& enter_err) -> bool {
        auto info = std::make_shared<BattleView::StartInfo>();
        if (!BattleView::capture_start_info(session, *info, &enter_err)) return false;
        st->battle_local_player = info->local_player;
        st->audio.begin(st->audio_rules, info->player_factions);
        st->observers = BattleObservers{};  // #2044: each battle's own (victory declared, capture owners)
        if (const auto view = sim::live_battle_view(session.battle()))
            st->observers.seed_reserves(*view, info->local_player);
        out_start_info = std::move(info);
        return true;
    };
    lcfg.on_battle_exit = [st](const GameSession& session) {
        if (st->data && (st->audio_stream || st->notice_stream)) {
            BattleStreamsCaptureResult sc_res = capture_battle_streams_for_session(
                session, st->data->types, st->battle_local_player, st->audio, st->observers, st->shot_z_adjust);
            if (st->audio_stream) (void)st->audio_stream->publish(std::move(sc_res.audio));
            if (st->notice_stream) (void)st->notice_stream->publish(std::move(sc_res.notices));
        }
        std::lock_guard<std::mutex> lk(st->battle_mu);
        st->battle_capture.reset();
    };
    lcfg.galactic_capture_fn = [st, capture_galaxy](const GameSession& s, jobs::JobSystem& js, uint64_t /*seq*/,
                                                    std::shared_ptr<const void>& out_payload, size_t& out_bytes,
                                                    std::string& cap_err) -> bool {
        if (!st->galactic_types) {
            cap_err = "DedicatedCampaign: GalacticTypeTable missing";
            return false;
        }
        auto snap = capture_galaxy(s, js);
        if (!snap) {
            cap_err = "DedicatedCampaign: galactic snapshot capture returned null";
            return false;
        }
        out_bytes = sizeof(render::GalacticSnapshot);
        out_payload = std::move(snap);
        return true;
    };
    lcfg.capture_fn = [st](const GameSession& s, jobs::JobSystem& js, uint64_t seq,
                           std::shared_ptr<const void>& out_payload, size_t& out_bytes,
                           std::string& cap_err) -> bool {
        std::lock_guard<std::mutex> lk(st->battle_mu);
        if (!st->battle_capture) {
            // Waiting for main to attach BattleView tables while tick-held on battle enter.
            out_payload.reset();
            out_bytes = 0;
            return true;
        }
        OwnerBattleInput tick(*st->hud_focus, st->show_path_lines);
        tick.in.discontinuity = (seq == 0);
        auto res = std::make_shared<BattleCaptureOutput>(st->battle_capture->capture_detached(s, js, tick.in));
        if (!res->published || !res->snapshot) {
            cap_err = "DedicatedCampaign: battle capture returned empty snapshot";
            return false;
        }
        if (seq > 0 && st->data) {
            BattleStreamsCaptureResult sc_res = capture_battle_streams_for_session(
                s, st->data->types, st->battle_local_player, st->audio, st->observers, st->shot_z_adjust);
            if (st->audio_stream) (void)st->audio_stream->publish(std::move(sc_res.audio));
            if (st->notice_stream) (void)st->notice_stream->publish(std::move(sc_res.notices));
        }
        out_bytes = res->copy_bytes;
        out_payload = std::move(res);
        return true;
    };

    lcfg.hud_focus = st->hud_focus;
    lcfg.refresh_hud_fn = [st](const GameSession& s) {
        std::lock_guard<std::mutex> lk(st->battle_mu);
        if (st->battle_capture)
            st->hud_focus->post(st->battle_capture->refresh_hud(s, OwnerBattleInput(*st->hud_focus, st->show_path_lines).in));
    };
    const bool started = live->start(std::move(lcfg), err);
    out.different_data = live->loaded_different_data();
    if (!started) return false;
    live->set_host_context(st);

    out.host = live;
    out.galactic_start = st->galactic_start;
    out.battle_galaxy = std::move(st->battle_galaxy);
    return true;
}

bool attach_dedicated_campaign_battle(LiveSessionHost& live, const BattleView& bview, const BattleView::StartInfo& info,
                                      std::string* err) {
    auto* st = static_cast<SharedCampaignCapture*>(live.host_context().get());
    if (!st) {
        if (err) *err = "DedicatedCampaign: missing host capture context";
        return false;
    }
    BattleCaptureConfig cap_cfg;
#ifdef ALAMO_DEV_TOOLS
    cap_cfg.debug = bview.debug;
#endif
    cap_cfg.table = bview.pinned_table();
    cap_cfg.beam_styles = bview.pinned_beam_styles();
    cap_cfg.types = st->data ? &st->data->types : nullptr;
    cap_cfg.local_player = bview.local_player();
    cap_cfg.space = bview.space();
    cap_cfg.standalone = info.standalone;
    cap_cfg.fleet_groups_option = info.fleet_groups_option;
    cap_cfg.faction_icon = info.faction_icon;
    cap_cfg.generation = live.session_generation();
    cap_cfg.mode_instance = live.mode_instance();
    cap_cfg.status_bones = bview.status_bones();
    cap_cfg.target_poses = bview.target_poses();
#ifdef ALAMO_GAME_HAVE_CONTROLS
    cap_cfg.hud_types = st->hud_types;
    cap_cfg.hud_consts = st->hud_consts;
#endif
    {
        std::lock_guard<std::mutex> lk(st->battle_mu);
        st->battle_capture = std::make_unique<BattleCapture>(std::move(cap_cfg));
        st->hud_focus->post(nullptr);
    }
    live.publish_if_paused();
    return true;
}

bool set_dedicated_campaign_simplified_colors(LiveSessionHost& live, const render::SimplifiedColors& colors) {
    auto st = std::static_pointer_cast<SharedCampaignCapture>(live.host_context());
    SimOwner* owner = live.owner();
    if (!st || !owner) return false;
    if (std::exchange(st->simplified_requested, colors.on) == colors.on) return true;
    return owner->enqueue_session_op([st, colors](GameSession& session) {
        // Owner thread: the capture hooks read these on this thread too.
        st->simplified_colors = colors;
        const galactic::GalacticSim* sim = session.galaxy();
        if (!sim) return;
        std::lock_guard<std::mutex> lk(st->palette_mu);
        const int32_t local = st->galactic_start.local_player;
        st->galactic_start.palette = render::make_galactic_palette(*sim, st->faction_colors, local, colors);
        st->galactic_start.view_options.simplified_colors = colors.on;
        st->palette_update = GalacticView::PaletteUpdate{st->galactic_start.palette, colors,
                                                         render::route_friendly_players(*sim, local)};
    });
}

bool set_dedicated_campaign_preview(LiveSessionHost& live, uint32_t kind, uint32_t planet) {
    auto st = std::static_pointer_cast<SharedCampaignCapture>(live.host_context());
    SimOwner* owner = live.owner();
    if (!st || !owner) return false;
    return owner->enqueue_session_op([st, kind, planet](GameSession&) {
        st->preview_kind = kind;  // read by the galactic capture hook on this thread
        st->preview_planet = planet;
    });
}

uint32_t drain_live_campaign_into(LiveSessionHost& live, GalacticView& gview, BattleView& bview, bool& out_discontinuity) {
    uint32_t drained = 0;
    out_discontinuity = false;
    if (auto st = std::static_pointer_cast<SharedCampaignCapture>(live.host_context())) {
        std::optional<GalacticView::PaletteUpdate> u;
        {
            std::lock_guard<std::mutex> lk(st->palette_mu);
            u.swap(st->palette_update);
        }
        if (u) gview.apply_palette(std::move(*u));
    }
    auto accept = [&](const std::shared_ptr<const SimOwnerPublication>& pub) {
        if (!pub) return;
        if (pub->discontinuity) out_discontinuity = true;
        if (!pub->payload) return;
        if (pub->in_battle) {
            const auto res = std::static_pointer_cast<const BattleCaptureOutput>(pub->payload);
            bview.accept_published(*res);
        } else {
            const auto snap = std::static_pointer_cast<const render::GalacticSnapshot>(pub->payload);
            gview.accept_published(snap, pub->discontinuity);
        }
        if (pub->timing.sequence > 0) ++drained;
    };
    if (SimOwner* owner = live.owner()) {
        while (auto pub = owner->pop_publication()) accept(pub);
    }
    if (auto step_pub = live.take_step_publication()) accept(step_pub);
    return drained;
}

}  // namespace alamo::game
