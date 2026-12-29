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

namespace {

// A battle tick as the dedicated sessions capture it.
struct OwnerBattleInput {
    HudFocus focus;
    BattleCaptureInput in;
    explicit OwnerBattleInput(const HudFocusChannel& channel) : focus(channel.focus()) {
        in.fog_reinforce = false;
        in.fog_master = true;
        in.fog_distance = true;
        in.fow_render_hidden = false;
        in.capture_full_hud = true;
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
#ifdef ALAMO_GAME_HAVE_CONTROLS
        std::span<const ui::HudTypeInfo> hud_types;
#endif
        std::function<float(objects::TypeIndex)> shot_z_adjust;
        OrderedBattleAudioStream* audio_stream = nullptr;
        OrderedBattleNoticeStream* notice_stream = nullptr;
        BattleView::StartInfo start_info;
    };
    auto st = std::make_shared<SharedCaptureState>();
    st->data = cfg.data;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    st->hud_types = cfg.hud_types;
#endif
    st->hud_focus->set({{}, 0, cfg.show_path_lines});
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
        OwnerBattleInput tick(*st->hud_focus);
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
        if (st->capture) st->hud_focus->post(st->capture->refresh_hud(s, OwnerBattleInput(*st->hud_focus).in));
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
#endif
        st->capture = std::make_unique<BattleCapture>(std::move(cap_cfg));
        if (!host.owner() || !host.owner()->trigger_initial_capture(attach_err)) return false;
        host.owner()->set_tick_hold(true);  // before the run is released, so no tick slips through
        host.begin_run(profile::now_ns());
        return true;
    };
    return true;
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
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::span<const ui::HudTypeInfo> hud_types;
#endif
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
#ifdef ALAMO_GAME_HAVE_CONTROLS
    st->hud_types = cfg.hud_types;
#endif
    st->hud_focus->set({{}, 0, cfg.show_path_lines});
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
        OwnerBattleInput tick(*st->hud_focus);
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
            st->hud_focus->post(st->battle_capture->refresh_hud(s, OwnerBattleInput(*st->hud_focus).in));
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

}  // namespace alamo::game
