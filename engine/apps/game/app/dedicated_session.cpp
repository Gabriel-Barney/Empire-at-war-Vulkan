#include "dedicated_session.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/game/galactic_panel_capture.hpp"
#include "alamo/game/story_capture.hpp"
#include "alamo/render/galactic/galactic_view_options.hpp"
#include "alamo/sim/sim_host.hpp"

namespace alamo::game {

namespace {

// The owner captures ticks and refreshes the HUD. Main only installs the immutable resources
// while the first tick is held. A campaign replaces them on each battle transition.
struct LiveBattleCapture {
    explicit LiveBattleCapture(const DedicatedSessionConfig& cfg)
        : data(cfg.data), hud_types(cfg.hud_types), audio_rules(cfg.audio_rules), shot_z_adjust(cfg.shot_z_adjust),
          audio_stream(cfg.audio_stream), notice_stream(cfg.notice_stream) {
        hud_focus->set({{}, 0, cfg.show_path_lines});
#ifdef ALAMO_DEV_TOOLS
        environment = cfg.environment;
#endif
    }

    bool begin(GameSession& session, BattleStartInfo& info, std::string& err) {
        if (!capture_battle_start(session, info, &err)) return false;
#ifdef ALAMO_DEV_TOOLS
        override_battle_environment(session, info, environment);
#endif
        local_player = info.local_player;
        audio.begin(audio_rules, info.player_factions);
        observers = BattleObservers{};  // #2044: each battle's own (victory declared, capture owners)
        if (const auto view = sim::live_battle_view(session.battle())) observers.seed_reserves(*view, local_player);
        return true;
    }

    void attach(LiveSessionHost& host, const BattleStartInfo& info, BattleCaptureResources resources) {
        auto next = std::make_unique<BattleCapture>(info, std::move(resources), data->types, hud_types,
                                                    host.session_generation(), host.mode_instance());
        std::lock_guard<std::mutex> lk(battle_mu);
        capture = std::move(next);
        hud_focus->post(nullptr);
    }

    void publish_streams(const GameSession& session) {
        auto streams = capture_battle_streams_for_session(session, data->types, local_player, audio, observers, shot_z_adjust);
        if (audio_stream) (void)audio_stream->publish(std::move(streams.audio));
        if (notice_stream) (void)notice_stream->publish(std::move(streams.notices));
    }

    const GameData* data;
#ifdef ALAMO_DEV_TOOLS
    std::string environment;
#endif
    std::span<const ui::HudTypeInfo> hud_types;
    BattleAudioRules audio_rules;
    std::function<float(objects::TypeIndex)> shot_z_adjust;
    OrderedBattleAudioStream* audio_stream;
    OrderedBattleNoticeStream* notice_stream;
    std::shared_ptr<HudFocusChannel> hud_focus = std::make_shared<HudFocusChannel>();
    std::mutex battle_mu;
    std::unique_ptr<BattleCapture> capture;
    BattleObservers observers;
    BattleAudioCapture audio;
    int32_t local_player = 0;
};

LiveSessionConfig live_config(const DedicatedSessionConfig& cfg, const std::shared_ptr<LiveBattleCapture>& st,
                              SessionKind kind) {
    const bool campaign = kind == SessionKind::Campaign;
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
    lcfg.fast_clock = cfg.fast_clock;
    lcfg.start_paused = true;
    lcfg.queue_capacity = 4;
    lcfg.max_ticks = cfg.max_ticks;
    lcfg.story_text = cfg.story_text;
    lcfg.admission_queue = cfg.admission_queue;
    lcfg.media_gate = cfg.media_gate;
    lcfg.skip_initial_capture = !campaign;
    lcfg.hold_on_battle_enter = campaign;
    lcfg.enable_campaign_poll = campaign;
    lcfg.capture_fn = [st, campaign](const GameSession& s, jobs::JobSystem& js, uint64_t seq,
                                   std::shared_ptr<const void>& out_payload, size_t& out_bytes,
                                   std::string& cap_err) -> bool {
        std::lock_guard<std::mutex> lk(st->battle_mu);
        if (!st->capture && campaign) {
            // The owner may publish the campaign before the held battle's resources arrive.
            out_payload.reset();
            out_bytes = 0;
            return true;
        }
        if (!st->capture) {
            cap_err = "DedicatedSkirmish: BattleCapture not initialized";
            return false;
        }
        const HudFocus focus = st->hud_focus->focus();
        const auto input = owner_capture_input(seq, &focus);
        auto res = std::make_shared<BattleCaptureOutput>(st->capture->capture_detached(s, js, input));
        if (!res->published || !res->snapshot) {
            cap_err = campaign ? "DedicatedCampaign: battle capture returned empty snapshot"
                               : "DedicatedSkirmish: battle capture returned empty snapshot";
            return false;
        }
        if (seq > 0) st->publish_streams(s);
        out_bytes = res->copy_bytes;
        out_payload = std::move(res);
        return true;
    };
    lcfg.hud_focus = st->hud_focus;
    lcfg.refresh_hud_fn = [st](const GameSession& s) {
        std::lock_guard<std::mutex> lk(st->battle_mu);
        if (!st->capture) return;
        const HudFocus focus = st->hud_focus->focus();
        st->hud_focus->post(st->capture->refresh_hud(s, owner_capture_input(std::nullopt, &focus)));
    };
    return lcfg;
}

}  // namespace

bool start_dedicated_live_skirmish(const DedicatedSessionConfig& cfg, DedicatedSkirmishRuntime& out, std::string* err) {
    auto st = std::make_shared<LiveBattleCapture>(cfg);
    auto info = std::make_shared<BattleStartInfo>();
    auto live = std::make_shared<LiveSessionHost>();
    LiveSessionConfig lcfg = live_config(cfg, st, SessionKind::Skirmish);
    lcfg.on_battle_ready = [st, info](GameSession& session, std::string& ready_err) {
        return st->begin(session, *info, ready_err);
    };
    if (!live->start(std::move(lcfg), err)) return false;

    out.host = live;
    out.start_info = std::make_shared<const BattleStartInfo>(std::move(*info));
    out.attach = [st, info = out.start_info](LiveSessionHost& host, BattleCaptureResources resources, std::string* attach_err) {
        st->attach(host, *info, std::move(resources));
        if (!host.owner() || !host.owner()->trigger_initial_capture(attach_err)) return false;
        host.owner()->set_tick_hold(true);  // before the run is released, so no tick slips through
        host.begin_run(profile::now_ns());
        return true;
    };
    return true;
}

namespace {

struct SharedCampaignCapture : LiveBattleCapture {
    using LiveBattleCapture::LiveBattleCapture;
    std::mutex palette_mu;
    std::optional<GalacticPaletteUpdate> palette_update;  // set on the owner, taken by drain_live_campaign_into
    const render::GalacticTypeTable* galactic_types = nullptr;
    std::vector<render::FactionColor> faction_colors;
    render::SimplifiedColors simplified_colors;
    bool simplified_requested = false;  // main thread: simplified_colors.on as last asked for
    render::CorruptionPathSettings corruption_path;
    Vec3 default_start{};
    std::vector<int32_t> route_owners;
    GalacticStartInfo galactic_start;
    std::shared_ptr<const render::GalacticSnapshot> battle_galaxy;  // DedicatedCampaignRuntime::battle_galaxy
    uint32_t preview_kind = 0, preview_planet = 0;  // #2068 owner thread: the App's special-ability preview panel

    // The story can mark a player on the very tick being published, before the App sees the reward.
    void update_palette(const GameSession& session, render::SimplifiedColors colors) {
        colors.on = use_simplified_colors(session.local_player(), colors.on, local_tutorial_player(session));
        const auto* sim = session.galaxy();
        if (!sim || colors.on == simplified_colors.on) return;
        simplified_colors = colors;
        const int32_t local = galactic_start.local_player;
        galactic_start.palette = render::make_galactic_palette(*sim, faction_colors, local, colors);
        galactic_start.view_options.simplified_colors = colors.on;
        std::lock_guard<std::mutex> lk(palette_mu);
        palette_update = GalacticPaletteUpdate{galactic_start.palette, colors, render::route_friendly_players(*sim, local)};
    }
};

}  // namespace

static bool capture_galactic_start_info(const GameSession& session, std::span<const render::FactionColor> colors,
                                      const render::SimplifiedColors& simplified,
                                      const render::CorruptionPathSettings& corruption_path, const Vec3& default_start,
                                      GalacticStartInfo& out) {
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
    auto st = std::make_shared<SharedCampaignCapture>(cfg);
    st->galactic_types = cfg.galactic_types;
    st->faction_colors = cfg.faction_colors;
    st->simplified_colors = cfg.simplified_colors;
    st->simplified_requested = cfg.simplified_colors.on;
    st->corruption_path = cfg.corruption_path;
    st->default_start = cfg.default_galactic_start;

    auto live = std::make_shared<LiveSessionHost>();
    LiveSessionConfig lcfg = live_config(cfg, st, SessionKind::Campaign);
    lcfg.save_path = cfg.save_path;
    lcfg.allow_different_data = cfg.allow_different_data;

    const auto capture_galaxy = [st](const GameSession& s, jobs::JobSystem& js) {
        st->update_palette(s, st->simplified_colors);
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
        st->simplified_colors.on = use_simplified_colors(session.local_player(), st->simplified_colors.on, local_tutorial_player(session));
        if (!capture_galactic_start_info(session, st->faction_colors, st->simplified_colors, st->corruption_path,
                                          st->default_start, st->galactic_start)) {
            ready_err = "DedicatedCampaign: failed to capture GalacticStartInfo";
            return false;
        }
        if (session.in_battle() && js && st->galactic_types) st->battle_galaxy = capture_galaxy(session, *js);
        return true;
    };
    lcfg.on_battle_enter = [st](GameSession& session, std::shared_ptr<const void>& out_start_info,
                                std::string& enter_err) -> bool {
        auto info = std::make_shared<BattleStartInfo>();
        if (!st->begin(session, *info, enter_err)) return false;
        out_start_info = std::move(info);
        return true;
    };
    lcfg.on_battle_exit = [st](const GameSession& session) {
        if (st->audio_stream || st->notice_stream) st->publish_streams(session);
        std::lock_guard<std::mutex> lk(st->battle_mu);
        st->capture.reset();
    };
    lcfg.galactic_capture_fn = [st, capture_galaxy](
        const GameSession& s, jobs::JobSystem& js, std::shared_ptr<const render::GalacticPanelSnapshot>& out_panels,
        std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string& cap_err) -> bool {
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
        out_panels = snap->panels;
        out_payload = std::move(snap);
        return true;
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

bool attach_dedicated_campaign_battle(LiveSessionHost& live, BattleCaptureResources resources, const BattleStartInfo& info,
                                      std::string* err) {
    auto* st = static_cast<SharedCampaignCapture*>(live.host_context().get());
    if (!st) {
        if (err) *err = "DedicatedCampaign: missing host capture context";
        return false;
    }
    st->attach(live, info, std::move(resources));
    live.publish_if_paused();
    return true;
}

bool set_dedicated_campaign_simplified_colors(LiveSessionHost& live, const render::SimplifiedColors& colors) {
    auto st = std::static_pointer_cast<SharedCampaignCapture>(live.host_context());
    SimOwner* owner = live.owner();
    if (!st || !owner) return false;
    if (std::exchange(st->simplified_requested, colors.on) == colors.on) return true;
    return owner->enqueue_session_op([st, colors](GameSession& session) { st->update_palette(session, colors); });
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

std::optional<GalacticPaletteUpdate> take_campaign_palette(LiveSessionHost& live) {
    auto st = std::static_pointer_cast<SharedCampaignCapture>(live.host_context());
    if (!st) return std::nullopt;
    std::lock_guard<std::mutex> lk(st->palette_mu);
    return std::exchange(st->palette_update, std::nullopt);
}

}  // namespace alamo::game
