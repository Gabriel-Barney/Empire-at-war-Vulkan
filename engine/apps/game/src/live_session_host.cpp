#include "alamo/game/live_session_host.hpp"

#include <algorithm>
#include <deque>
#include <mutex>
#include <utility>

#include "alamo/core/profile.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/galactic/victory.hpp"
#include "alamo/game/galactic_hud_feed.hpp"
#include "alamo/game/galactic_panel_capture.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/game_info.hpp"
#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/sim_host.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/sim/story_session.hpp"
#endif

namespace alamo::game {

namespace {

std::string resolve_winner_faction(const GameSession& session, int32_t winner) {
    if (winner < 0) return {};
    const galactic::GalacticSim* g = session.galaxy();
    if (!g || static_cast<size_t>(winner) >= g->players().size()) return {};
    const uint32_t fi = g->players()[static_cast<size_t>(winner)].faction;
    return fi < g->rules().factions.size() ? g->rules().factions[fi].name : std::string();
}

}  // namespace

BattleEndFacts capture_battle_end_facts(const GameSession& session, int32_t me) {
    BattleEndFacts f;
    const sim::CampaignBattles* cb = session.battles();
    if (!cb) return f;
    const galactic::GalacticSim* g = session.galaxy();
    const sim::CampaignBattles::LastBattleEnd& end = cb->last_battle_end();
    if (end.valid) {
        f.valid = true;
        f.winner = end.winner;
        f.attacker = end.attacker;
        f.defender = end.defender;
        f.frames = end.frames;
        f.local_bounty = end.bounty_of(me);
        const int32_t other = end.winner == me ? (end.winner == end.attacker ? end.defender : end.attacker) : end.winner;
        f.music_faction = resolve_winner_faction(session, other);
    }
    for (const sim::BattleHostState::RemovalRecord& r : cb->last_battle_losses()) {
        f.losses.push_back({r.owner, r.object_type});
        if (g && is_named_hero(*g, r.object_type) &&
            std::find(f.named_hero_types.begin(), f.named_hero_types.end(), r.object_type) == f.named_hero_types.end())
            f.named_hero_types.push_back(r.object_type);
    }
    f.local_benefits_from_corruption = g && benefits_from_corruption(*g, me);
    return f;
}

namespace {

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
        end.skipped_dialog = b->linked_presentation().last_battle_skipped_dialog;
        end.battle_log = b->log();
        end.ai_log = b->ai_log();
    }
    end.facts = capture_battle_end_facts(session, local_player);
    return end;
}

bool write_battle_autosave_on_owner(GameSession& session, uint64_t gen, const std::string& saves_dir,
                                    const std::string& session_title, int64_t autosave_time, bool& out_ok,
                                    std::string& out_path, std::string& out_err) {
    out_ok = false;
    out_path.clear();
    out_err.clear();
    if (saves_dir.empty() || !session.in_battle() || !session.check_save().empty()) return false;
    SaveCheckpointRequest req;
    req.session_generation = gen;
    req.mode_instance = session.active_mode_instance();
    req.name = kAutoSaveName;
    req.title = session_title;
    req.saved_at = autosave_time;
    req.dir = saves_dir;
    req.autosave = true;
    SaveCheckpointResult cp = capture_save_checkpoint(session, req);
    if (!cp.ok) {
        out_err = std::move(cp.err);
        return false;
    }
    GamePresentationSaveData pres{};
    std::string path;
    std::string werr;
    if (!write_checkpoint_file(cp, pres, saves_dir, kAutoSaveName, &path, &werr)) {
        out_err = std::move(werr);
        return false;
    }
    if (cp.has_pending_crc) session.commit_saved_crc(std::move(cp.pending_crc));
    out_ok = true;
    out_path = std::move(path);
    return true;
}

std::shared_ptr<const render::GalacticPanelSnapshot> capture_galactic_panels_on_owner(const GameSession& session,
                                                                                      const GameData* data) {
    auto out = std::make_shared<render::GalacticPanelSnapshot>();
#ifdef ALAMO_GAME_HAVE_CONTROLS
    GalacticSessionCaptureInputs in;
    in.data = data;
    if (!capture_galactic_session_panels(session, in, *out)) return nullptr;
    return out;
#else
    const galactic::GalacticSim* g = session.galaxy();
    if (!g) return nullptr;
    render::GalacticPanelCaptureContext ctx;
    ctx.tick = session.host().frame();
    ctx.local_player = session.local_player();
    ctx.battle_choice_pending = session.battle_choice_pending();
    ctx.conflicts = session.battles() ? &session.battles()->conflicts() : nullptr;
    ctx.object_types = data ? &data->types : nullptr;
    render::build_galactic_panel_snapshot(*g, ctx, *out);
    return out;
#endif
}

LiveBattleEnterSnapshot build_battle_enter(const GameSession& session, uint64_t mode_instance, bool from_save,
                                           bool autosave_ok, const std::string& autosave_path,
                                           std::shared_ptr<const void> start_info) {
    LiveBattleEnterSnapshot enter;
    enter.active = true;
    enter.mode_instance = mode_instance;
    enter.frame = session.host().frame();
    enter.from_save = from_save;
    enter.autosave_written = autosave_ok;
    enter.autosave_path = autosave_path;
    enter.start_info = std::move(start_info);
    if (const sim::TacticalMode* tm = session.host().modes().top_tactical()) {
        enter.space = (tm->kind() == objects::ModeKind::Space);
    }
    if (const auto b = sim::live_battle_view(session.battle())) {
        enter.battle_frame = b->frame();
        if (const auto* req = b->battle_request()) {
            enter.planet = req->info.planet;
            enter.map = req->map;
            enter.linked = req->linked;
            enter.story_map = req->story_map;
            if (const auto* cb = session.battles(); cb && req->linked) {
                enter.presentation_a = cb->linked_presentation().presentation_a;
                enter.presentation_b = cb->linked_presentation().presentation_b;
            }
        }
    }
#ifdef ALAMO_SIM_HAVE_STORY
    if (const sim::StorySession* story = session.host().story()) {
        enter.battle_plots = story->tactical_plots_file();
    }
#endif
    return enter;
}

std::optional<LiveCampaignEndSnapshot> check_campaign_end_on_owner(GameSession& session, int32_t local_player,
                                                                   uint64_t mode_instance) {
    if (session.spec().kind != SessionKind::Campaign || session.in_battle()) return std::nullopt;
    const galactic::GalacticSim* g = session.galaxy();
    if (!g) return std::nullopt;

    bool have_load_campaign = false;
    std::string lc_name;
    int32_t lc_side = -1;
    int32_t lc_diff = 1;
#ifdef ALAMO_SIM_HAVE_STORY
    if (sim::StorySession* story = session.host().story()) {
        if (std::optional<sim::StoryLoadCampaign> lc = story->take_load_campaign()) {
            have_load_campaign = true;
            lc_name = std::move(lc->name);
            lc_side = lc->side;
            lc_diff = lc->difficulty;
        }
    }
#endif
    const int32_t outcome = galactic::victory_outcome(*g, local_player);
    if (outcome == 0 && !have_load_campaign) return std::nullopt;

    LiveCampaignEndSnapshot end;
    end.ended = (outcome != 0);
    end.victory = (outcome > 0);
    end.outcome = outcome;
    const galactic::VictoryResult vr = galactic::check_victory(*g);
    end.winner = vr.winner;
    end.how = static_cast<uint8_t>(vr.how);
    end.frame = session.host().frame();
    end.mode_instance = mode_instance;
    end.winner_faction = resolve_winner_faction(session, vr.winner);
    end.load_campaign_pending = have_load_campaign;
    end.load_campaign_name = std::move(lc_name);
    end.load_campaign_side = lc_side;
    end.load_campaign_difficulty = lc_diff;

    sim::SimHost& host = session.host();
    double v = 0.0;
    std::string t;
    bool num = false;
    auto read_stat = [&](const char* id, double& dst) {
        if (host.scoring_game_stat(local_player, id, false, v, t, num) && num) {
            dst = v;
            return true;
        }
        return false;
    };
    end.scoring_ok = read_stat("IDC_MILITARY_EFFICIENCY_STATIC", end.military) &&
                     read_stat("IDC_CONQUEST_EFFICIENCY_STATIC", end.conquest) &&
                     read_stat("IDC_KILL_EFFICIENCY_STATIC", end.kill);
    if (end.scoring_ok && host.scoring_game_stat(local_player, "IDC_TITLE_STATIC", false, v, t, num) && !num) {
        end.title_key = std::move(t);
    }
    return end;
}

}  // namespace

struct LiveSessionHost::OwnerStoryCursors {
    StoryPlayback playback;
    uint64_t battle_seq = 0;
    bool prev_in_battle = false;
    size_t lua_event_cursor = 0;
    size_t particle_cursor = 0;
    std::vector<size_t> dialog_load_cursors;
    const void* last_dialog_tactical = nullptr;
    size_t tactical_dialog_load_cursor = 0;
    size_t dialog_log_cursor = 0;
    size_t lua_message_cursor = 0;
    size_t corruption_speech_seen = 0;  // #2041: capture_galactic_feedback's CampaignBattles::corruption_speech position
    uint64_t cinematic_mode = 0;        // #2067: the battle mode instance ScriptCinematics belongs to
};

#ifdef ALAMO_SIM_HAVE_STORY
namespace {
// #2067: what App::script_cinematic_event / lua_presentation do inline, on the owner's battle: this tick's
// Cinematic_Hyperspace_In calls go to the session's ScriptCinematics (the capture's hides read it), and the arrival
// sounds due now and the engine flybys go to the App as facts. A new battle (mode instance) starts with none.
void run_script_cinematics(GameSession& session, uint64_t& cinematic_mode, const std::vector<lua::PresentationEvent>& events,
                           std::vector<CinematicSoundFact>& out) {
    const auto b = sim::live_battle_view(session.battle());
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    if (!b || !tm) return;
    ScriptCinematics& sc = session.script_cinematics();
    if (const uint64_t mode = session.active_mode_instance(); mode != cinematic_mode) {
        cinematic_mode = mode;
        sc.reset();
    }
    const objects::ObjectStore& st = tm->primary();
    using Op = lua::PresentationOp;
    using Kind = lua::PresentationArg::Kind;
    for (const lua::PresentationEvent& e : events) {
        if (e.op == Op::ObjectCinematicHyperspaceIn) {
            if (b->is_space() && e.args.size() >= 2 && e.args[0].kind == Kind::Object && e.args[1].kind == Kind::Number)
                sc.hyperspace_in(e.args[0].id, static_cast<int32_t>(e.args[1].number), b->frame());
        } else if (e.op == Op::ObjectPlayCinematicEngineFlyby && !e.args.empty() && e.args[0].kind == Kind::Object) {
            const objects::ObjectHandle h = st.find(e.args[0].id);
            if (st.alive(h))
                out.push_back({true, static_cast<uint64_t>(e.args[0].id), -1, static_cast<int32_t>(st.type(h)), st.position(h)});
        }
    }
    std::vector<objects::ObjectId> due;
    sc.take_arrival_sfx(b->frame(), due);
    for (const objects::ObjectId id : due) {
        const objects::ObjectHandle h = st.find(id);
        if (st.alive(h)) out.push_back({false, static_cast<uint64_t>(id), st.owner(h), -1, st.position(h)});
    }
}
}  // namespace
#endif

void LiveSessionHost::capture_story_delta_on_owner(const GameSession& session, const StoryTextLookup& text_lookup,
                                                   bool loaded_presentation_present, OwnerStoryCursors& cursors,
                                                   LiveStoryState& out_state, LiveStoryBatch& out_batch,
                                                   std::vector<HolocronRecord>& out_holocron,
                                                   bool& out_holocron_valid) {
    out_state = LiveStoryState{};
    out_state.session_paused = session.paused();
    out_state.pause_requested = session.pause_requested();
    out_state.fast_forward = session.fast_forward();
    out_state.galaxy_paused = session.galaxy() && session.galaxy()->paused();
    out_state.host_frame = session.host().frame();
    const bool in_battle = session.in_battle();
    if (in_battle && !cursors.prev_in_battle) ++cursors.battle_seq;
    cursors.prev_in_battle = in_battle;
    const galactic::GalacticSim* g = session.galaxy();
    if (const auto b = sim::live_battle_view(session.battle())) {
        out_state.battle_frame = b->frame();
        // #2068: the countdown column's retreat timer (App::build_countdown_column)
        const int32_t rp = b->retreating_player();
        const float left = b->retreat_seconds_left();
        if (g && rp >= 0 && left >= 0.0f && static_cast<size_t>(rp) < g->players().size()) {
            const uint32_t fi = g->players()[static_cast<size_t>(rp)].faction;
            if (fi < g->rules().factions.size()) {
                const galactic::FactionRules& fr = g->rules().factions[fi];
                out_state.retreat_player = rp;
                out_state.retreat_seconds = left;
                out_state.retreat_land = !b->is_space();
                out_state.retreat_faction_label =
                    std::string(fr.xml_text(out_state.retreat_land ? "Land_Retreat_Countdown_Text_ID" : "Space_Retreat_Countdown_Text_ID"));
                out_state.retreat_faction_rgba =
                    std::string(fr.xml_text(out_state.retreat_land ? "Land_Retreat_Countdown_Color_RGBA" : "Space_Retreat_Countdown_Color_RGBA"));
            }
        }
    }
    if (g) {
        out_state.galactic_day = static_cast<uint64_t>(g->galactic_day());
        for (const galactic::PlanetState& p : g->planets())  // #2068: the countdown column's build timers
            for (const auto& q : p.queue) {
                if (q.empty()) continue;
                const galactic::BuildEntry& e = q.front();
                if (e.type >= g->rules().types.size() || !g->rules().types[e.type].build_countdown_timer) continue;
                out_state.build_timers.push_back(
                    {static_cast<int32_t>(e.type), galactic::econ::timer_remaining_seconds(e.start, e.duration, g->frame())});
            }
    }
    out_state.skirmish_map_planet = session.skirmish_map_planet();

    out_batch = LiveStoryBatch{};
    const sim::TacticalMode* tm = in_battle ? session.host().modes().top_tactical() : nullptr;
    const uint8_t tac_mode = (!in_battle || (tm && tm->kind() == objects::ModeKind::Space)) ? uint8_t{1} : uint8_t{2};
    out_holocron_valid = false;

#ifdef ALAMO_SIM_HAVE_STORY
    const sim::StorySession* story = session.host().story();
    if (!story) return;
    out_state.story_running = true;
    const lua::StoryModel* tac = story->tactical_model();
    out_state.has_tactical_story = tac != nullptr;
    out_state.esc_goes_to_story = story->esc_goes_to_story();
    out_state.zoom_gate_allowed = story->gui_event_allowed(4);
    for (size_t set = 0; set < story->plot_set_count(); ++set) {  // #2068: App::build_story_pointers' highlights
        if (story->plot_set_player(set) != session.local_player()) continue;
        for (const lua::StoryHighlight& hl : story->model(set).highlights()) out_state.story_highlights.push_back(hl.object_id);
        for (const lua::StoryBlip& b : story->model(set).blips())
            if (b.name.empty()) out_state.story_highlights.push_back(b.object_id);
    }
    {  // #2036: the story's Lua warnings and script errors, printed by App::story_lua_log as inline play does
        const std::vector<std::string>& msgs = story->lua_messages();
        if (cursors.lua_message_cursor > msgs.size()) cursors.lua_message_cursor = 0;
        out_batch.lua_messages.assign(msgs.begin() + static_cast<ptrdiff_t>(cursors.lua_message_cursor), msgs.end());
        cursors.lua_message_cursor = msgs.size();
    }

    // 1. PresentationLog delta events + particles + current PresentationState flags.
    if (const lua::PresentationLog* log = story->presentation()) {
        const lua::PresentationState& ps = log->state();
        out_state.controls_locked = ps.controls_locked;
        out_state.cinematic_mode = ps.cinematic_mode;
        out_state.cinematic_camera = ps.camera == lua::CameraMode::Cinematic;

        const auto& evs = log->events();
        if (cursors.lua_event_cursor > evs.size()) cursors.lua_event_cursor = 0;
        if (cursors.lua_event_cursor < evs.size()) {
            out_batch.lua_events.assign(evs.begin() + static_cast<ptrdiff_t>(cursors.lua_event_cursor), evs.end());
            cursors.lua_event_cursor = evs.size();
        }
        const auto& fx = log->particle_effects();
        if (cursors.particle_cursor > fx.size()) cursors.particle_cursor = 0;
        if (cursors.particle_cursor < fx.size()) {
            out_batch.particle_effects.assign(fx.begin() + static_cast<ptrdiff_t>(cursors.particle_cursor), fx.end());
            cursors.particle_cursor = fx.size();
        }
    }

    // 2. Fired StoryRewards delta (using StoryPlayback for exact inline parity on fresh vs loaded saves).
    std::vector<StoryPlayback::Plot> plots;
    plots.reserve(story->plot_set_count());
    for (size_t set = 0; set < story->plot_set_count(); ++set) {
        plots.push_back({story->model(set).fired(), story_plot_presented(story->plot_set_player(set))});
    }
    StoryPlayback::Plot tactical{};
    if (tac) tactical = {tac->fired(), story_plot_presented(story->tactical_player())};
    const auto start = StoryPlayback::start(session.loaded(), session.loaded() && loaded_presentation_present);
    const auto pending = cursors.playback.consume(plots, tactical, tac, cursors.battle_seq, start);
    out_batch.stop_advisor = pending.stop_advisor;
    for (const lua::StoryFired* f : pending.lasting) {
        out_batch.rewards.push_back(capture_story_reward_copy(*f, 0, text_lookup, false, true, false));
    }
    for (const lua::StoryFired* f : pending.galactic) {
        out_batch.rewards.push_back(capture_story_reward_copy(*f, 0, text_lookup, false, false, false));
    }
    for (const lua::StoryFired& f : pending.tactical) {
        out_batch.rewards.push_back(capture_story_reward_copy(f, tac_mode, text_lookup, false, false, true));
    }

    // 3. Dialog script load requests delta.
    auto drain_loads = [&](const lua::StoryModel& m, size_t& cursor) {
        const std::vector<std::string>& names = m.dialog_loads();
        if (cursor > names.size()) cursor = 0;
        for (; cursor < names.size(); ++cursor) out_batch.dialog_loads.push_back(names[cursor]);
    };
    cursors.dialog_load_cursors.resize(story->plot_set_count(), 0);
    for (size_t set = 0; set < story->plot_set_count(); ++set) {
        drain_loads(story->model(set), cursors.dialog_load_cursors[set]);
    }
    if (tac != cursors.last_dialog_tactical) {
        cursors.last_dialog_tactical = tac;
        cursors.tactical_dialog_load_cursor = 0;
    }
    if (tac) drain_loads(*tac, cursors.tactical_dialog_load_cursor);

    // 4. StoryDialog log entries delta + Holocron records snapshot.
    if (const lua::StoryHolocron* holo = story->holocron()) {
        const auto& dlog = holo->log();
        if (cursors.dialog_log_cursor > dlog.size()) cursors.dialog_log_cursor = 0;
        for (; cursors.dialog_log_cursor < dlog.size(); ++cursors.dialog_log_cursor) {
            out_batch.dialog_entries.push_back(copy_story_dialog_entry(*holo, dlog[cursors.dialog_log_cursor]));
        }
        out_holocron = copy_holocron_records(*holo);
        out_holocron_valid = true;
    }
#else
    (void)text_lookup;
    (void)loaded_presentation_present;
    (void)tac_mode;
    (void)out_holocron;
#endif
}

struct LiveSessionHost::State {
    mutable std::mutex mu;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    int32_t local_player = 0;
    bool in_battle = false;
    LoadedSessionSnapshot snapshot;
    bool autosave_written = false;
    std::string autosave_path;
    std::string autosave_error;
    bool loaded_different_data = false;
    size_t last_conflict_log_size = 0;
    std::optional<LiveBattleEnterSnapshot> battle_enter;
    std::optional<LiveBattleEnterSnapshot> pending_battle_enter;
    std::optional<LiveBattleEndSnapshot> battle_end;
    std::deque<LiveAutoResolveSnapshot> auto_resolves;
    std::optional<LiveCampaignEndSnapshot> campaign_end;
    LiveStoryState story_state;
    LiveStoryBatch pending_story;
    std::vector<HolocronRecord> holocron_records;
    std::optional<std::vector<uint8_t>> loaded_presentation;
    std::shared_ptr<OwnerStoryCursors> active_story_cursors;
    std::optional<LoadedSessionSnapshot> staged_replace_snapshot;
    size_t staged_replace_log_size = 0;
    std::shared_ptr<const render::GalacticPanelSnapshot> staged_replace_panels;
    std::optional<LiveBattleEnterSnapshot> staged_replace_enter;
    LiveStoryState staged_replace_story_state;
    LiveStoryBatch staged_replace_story_batch;
    std::vector<HolocronRecord> staged_replace_holocron;
    std::optional<std::vector<uint8_t>> staged_replace_loaded_presentation;
    std::shared_ptr<OwnerStoryCursors> staged_replace_story_cursors;
    std::shared_ptr<const render::GalacticPanelSnapshot> latest_galactic_panels;
    std::shared_ptr<const SimOwnerPublication> step_pub;
    uint64_t step_seq = 0;
    SimOwner* active_owner = nullptr;  // guarded by mu; cleared before join returns
};

LiveSessionHost::LiveSessionHost() : state_(std::make_shared<State>()) {}

LiveSessionHost::~LiveSessionHost() { stop_and_join(); }

void LiveSessionHost::record_battle_end_on_owner(const GameSession& session, uint64_t my_gen, uint64_t battle_mode,
                                                 bool hold_owner) {
    SimOwner* to_hold = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->session_generation != my_gen || state_->battle_end.has_value()) return;
        state_->battle_end = capture_battle_end(session, state_->local_player,
                                                battle_mode != 0 ? battle_mode : state_->mode_instance,
                                                state_->autosave_written, state_->autosave_path);
        if (hold_owner) to_hold = state_->active_owner;
    }
    if (to_hold) to_hold->set_tick_hold(true);
}

bool LiveSessionHost::handle_post_tick_on_owner(GameSession& session, uint64_t my_gen, bool was_in_battle,
                                                uint64_t prev_mode, const LiveSessionConfig& cfg,
                                                OwnerStoryCursors& cursors, std::string& err) {
    int32_t local_player = 0;
    size_t seen_log = 0;
    bool have_campaign_end = false;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->session_generation != my_gen) return true;
        local_player = state_->local_player;
        seen_log = state_->last_conflict_log_size;
        have_campaign_end = state_->campaign_end.has_value();
    }

    // Always capture owner-side story presentation, Lua GUI, dialog, and holocron deltas before mode transitions.
    {
        LiveStoryState story_st;
        LiveStoryBatch story_batch;
        std::vector<HolocronRecord> holo_recs;
        bool holo_valid = false;
        capture_story_delta_on_owner(session, cfg.story_text, false, cursors, story_st, story_batch, holo_recs, holo_valid);
        story_batch.galactic_feedback = capture_galactic_feedback(session, local_player, cursors.corruption_speech_seen);
#ifdef ALAMO_SIM_HAVE_STORY
        run_script_cinematics(session, cursors.cinematic_mode, story_batch.lua_events, story_batch.cinematic_sounds);
#endif
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->session_generation == my_gen) {
            state_->story_state = story_st;
            if (!story_batch.empty()) state_->pending_story.append(std::move(story_batch));
            if (holo_valid) state_->holocron_records = std::move(holo_recs);
        }
    }

    const bool now_in_battle = session.in_battle();
    const uint64_t now_mode = session.active_mode_instance();

    // 1. Galaxy -> Battle transition on the SAME SimOwner (never restarts SimOwner).
    if (!was_in_battle && now_in_battle) {
        bool as_ok = false;
        std::string as_path;
        std::string as_err;
        if (!cfg.saves_dir.empty()) {
            (void)write_battle_autosave_on_owner(session, my_gen, cfg.saves_dir, cfg.session_title, cfg.autosave_time,
                                                 as_ok, as_path, as_err);
        }
        std::shared_ptr<const void> start_info;
        if (cfg.on_battle_enter && !cfg.on_battle_enter(session, start_info, err)) {
            return false;
        }
        LiveBattleEnterSnapshot enter = build_battle_enter(session, now_mode, false, as_ok, as_path, std::move(start_info));
        SimOwner* to_hold = nullptr;
        {
            std::lock_guard<std::mutex> lk(state_->mu);
            if (state_->session_generation != my_gen) return true;
            state_->mode_instance = now_mode;
            state_->in_battle = true;
            state_->autosave_written = as_ok;
            state_->autosave_path = as_path;
            state_->autosave_error = as_err;
            state_->battle_end.reset();
            state_->battle_enter = enter;
            state_->pending_battle_enter = std::move(enter);
            if (cfg.hold_on_battle_enter) to_hold = state_->active_owner;
        }
        if (to_hold) to_hold->set_tick_hold(true);
        return true;
    }

    // 2. Battle -> Galaxy transition on the SAME SimOwner.
    if (was_in_battle && !now_in_battle) {
        if (cfg.on_battle_exit) cfg.on_battle_exit(session);
        const sim::CampaignBattles* cb = session.battles();
        const bool skipped = cb && cb->linked_presentation().last_battle_skipped_dialog;
        {
            std::lock_guard<std::mutex> lk(state_->mu);
            if (state_->session_generation != my_gen) return true;
            state_->mode_instance = now_mode;
            state_->in_battle = false;
            state_->battle_enter.reset();
            state_->pending_battle_enter.reset();
            if (cb) state_->last_conflict_log_size = cb->conflicts().log().size();
        }
        const bool hold_owner = !(session.spec().kind == SessionKind::Campaign && skipped);
        record_battle_end_on_owner(session, my_gen, prev_mode, hold_owner);
        if (session.spec().kind == SessionKind::Campaign && skipped) {
            sim::StoryUiNotification n;
            n.kind = sim::StoryUiEvent::Generic;
            n.player = local_player;
            n.name = "battle_end_closed";
            (void)session.notify_story_ui(n);
        }
        return true;
    }

    // 3. Skirmish ended while still on battle screen.
    if (session.spec().kind == SessionKind::Skirmish && (!now_in_battle || session.skirmish_over())) {
        record_battle_end_on_owner(session, my_gen, now_mode, true);
        return true;
    }

    // 4. Campaign galactic steady-state: update mode_instance, auto-resolve results, and campaign end / LOAD_CAMPAIGN.
    if (session.spec().kind == SessionKind::Campaign && !now_in_battle) {
        std::vector<LiveAutoResolveSnapshot> new_auto;
        size_t updated_log_size = seen_log;
        if (const sim::CampaignBattles* cb = session.battles()) {
            const auto& log = cb->conflicts().log();
            updated_log_size = log.size();
            for (size_t i = seen_log; i < log.size(); ++i) {
                if (log[i].how == 1) {
                    new_auto.push_back(LiveAutoResolveSnapshot{true, session.host().frame(), now_mode, log[i]});
                }
            }
        }
        std::optional<LiveCampaignEndSnapshot> camp_end;
        if (!have_campaign_end) {
            camp_end = check_campaign_end_on_owner(session, local_player, now_mode);
        }
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->session_generation != my_gen) return true;
        state_->mode_instance = now_mode;
        state_->in_battle = false;
        state_->last_conflict_log_size = updated_log_size;
        for (auto& ar : new_auto) {
            if (state_->auto_resolves.size() < 64) state_->auto_resolves.push_back(std::move(ar));
        }
        if (camp_end && !state_->campaign_end.has_value()) {
            state_->campaign_end = std::move(camp_end);
        }
    }
    return true;
}

SimOwnerHooks LiveSessionHost::make_hooks(uint64_t gen, bool from_save, const LiveSessionConfig& cfg,
                                          std::shared_ptr<LoadedSessionSnapshot> staged_snap,
                                          std::shared_ptr<bool> staged_autosave_ok,
                                          std::shared_ptr<std::string> staged_autosave_path,
                                          std::shared_ptr<std::string> staged_autosave_err,
                                          bool run_skirmish_fast_run) {
    SimOwnerHooks hooks;
    const LiveSessionConfig cfg_copy = cfg;
    std::shared_ptr<State> st = state_;
    auto cursors = std::make_shared<OwnerStoryCursors>();

    hooks.on_session_ready = [st, gen, from_save, cfg_copy, run_skirmish_fast_run, staged_snap, staged_autosave_ok,
                              staged_autosave_path, staged_autosave_err, cursors](GameSession& session,
                                                                                  std::string& ready_err) -> bool {
        session.set_presentation_events(true);
        // A new game, or a started save from before playthroughs (a replacement's config still names the outgoing game's).
        if ((!session.loaded() || staged_snap) && session.playthrough().empty() && !cfg_copy.playthrough.empty())
            session.set_playthrough(cfg_copy.playthrough, cfg_copy.playthrough_started);
        if (!session.loaded() && cfg_copy.fleet_cohesion) session.set_fleet_cohesion(true);

        // Hidden skirmish galaxy fast-run until the tactical battle is pushed (strictly on the owner thread).
        // Campaign sessions skip this completely and begin directly on the galactic map (or restored battle).
        if (run_skirmish_fast_run && !session.loaded() && session.spec().kind == SessionKind::Skirmish &&
            !session.in_battle()) {
            bool entered = false;
            for (uint32_t i = 0; i < cfg_copy.fast_run_max_ticks; ++i) {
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
        // Skipped when restoring directly into a battle from save (#913).
        bool as_ok = false;
        std::string as_path;
        std::string as_err;
        if (!from_save && !cfg_copy.saves_dir.empty() && session.in_battle()) {
            (void)write_battle_autosave_on_owner(session, gen, cfg_copy.saves_dir, cfg_copy.session_title,
                                                 cfg_copy.autosave_time, as_ok, as_path, as_err);
            if (staged_autosave_ok) *staged_autosave_ok = as_ok;
            if (staged_autosave_path) *staged_autosave_path = as_path;
            if (staged_autosave_err) *staged_autosave_err = as_err;
        }

        const LoadedSessionSnapshot ready_snap = extract_loaded_session_snapshot(session);
        std::shared_ptr<const render::GalacticPanelSnapshot> initial_panels;
        if (!session.in_battle()) {
            initial_panels = capture_galactic_panels_on_owner(session, cfg_copy.data);
        }
        std::optional<LiveBattleEnterSnapshot> initial_enter;
        if (session.in_battle() && session.spec().kind == SessionKind::Campaign) {
            std::shared_ptr<const void> si;
            if (cfg_copy.on_battle_enter && !cfg_copy.on_battle_enter(session, si, ready_err)) return false;
            initial_enter = build_battle_enter(session, ready_snap.mode_instance, from_save, as_ok, as_path, std::move(si));
        }

        if (cfg_copy.on_battle_ready && !cfg_copy.on_battle_ready(session, ready_err)) {
            return false;
        }
        std::optional<std::vector<uint8_t>> initial_loaded_pres = ready_snap.loaded_presentation;  // taken by the snapshot
        LiveStoryState initial_story_state;
        LiveStoryBatch initial_story_batch;
        std::vector<HolocronRecord> initial_holocron;
        bool initial_holo_valid = false;
        capture_story_delta_on_owner(session, cfg_copy.story_text, initial_loaded_pres.has_value(), *cursors,
                                     initial_story_state, initial_story_batch, initial_holocron, initial_holo_valid);

        const size_t initial_log_size = session.battles() ? session.battles()->conflicts().log().size() : 0;
        if (staged_snap) *staged_snap = ready_snap;
        if (staged_snap != nullptr) {
            std::lock_guard<std::mutex> lk(st->mu);
            st->session_generation = gen;
            st->mode_instance = ready_snap.mode_instance;
            st->local_player = ready_snap.local_player;
            st->in_battle = ready_snap.in_battle;
            st->snapshot = ready_snap;
            st->autosave_written = as_ok;
            st->autosave_path = as_path;
            st->autosave_error = as_err;
            st->loaded_different_data = ready_snap.loaded_with_different_data;
            st->last_conflict_log_size = initial_log_size;
            st->latest_galactic_panels = initial_panels;
            st->story_state = initial_story_state;
            st->pending_story = std::move(initial_story_batch);
            st->holocron_records = initial_holo_valid ? std::move(initial_holocron) : std::vector<HolocronRecord>{};
            st->loaded_presentation = std::move(initial_loaded_pres);
            st->active_story_cursors = cursors;
            if (initial_enter) {
                st->battle_enter = initial_enter;
                st->pending_battle_enter = initial_enter;
            }
        } else {
            // Replacement save candidate succeeded on_battle_ready: stash initial panels/log_size/enter/story only when
            // committed by replace_from_save(); never overwrite active outgoing session state before promotion!
            std::lock_guard<std::mutex> lk(st->mu);
            st->staged_replace_snapshot = ready_snap;
            st->staged_replace_log_size = initial_log_size;
            st->staged_replace_panels = initial_panels;
            st->staged_replace_enter = initial_enter;
            st->staged_replace_story_state = initial_story_state;
            st->staged_replace_story_batch = std::move(initial_story_batch);
            st->staged_replace_holocron =
                initial_holo_valid ? std::move(initial_holocron) : std::vector<HolocronRecord>{};
            st->staged_replace_loaded_presentation = std::move(initial_loaded_pres);
            st->staged_replace_story_cursors = cursors;
        }
        return true;
    };

    hooks.on_owner_post_tick = [this, gen, cfg_copy, cursors](GameSession& session, uint64_t /*tick*/,
                                                              bool was_in_battle, uint64_t prev_mode,
                                                              std::string& post_err) -> bool {
        return handle_post_tick_on_owner(session, gen, was_in_battle, prev_mode, cfg_copy, *cursors, post_err);
    };

    hooks.capture_fn = [st, gen, cfg_copy](const GameSession& session, jobs::JobSystem& js, uint64_t seq,
                                           std::shared_ptr<const void>& out_payload, size_t& out_bytes,
                                           std::string& cap_err) -> bool {
        if (session.in_battle()) {
            if (cfg_copy.capture_fn) {
                return cfg_copy.capture_fn(session, js, seq, out_payload, out_bytes, cap_err);
            }
            out_payload.reset();
            out_bytes = 0;
            return true;
        }
        // Galactic capture: always refresh immutable GalacticPanelSnapshot for copied-data HUD/tests.
        std::shared_ptr<const render::GalacticPanelSnapshot> panels =
            capture_galactic_panels_on_owner(session, cfg_copy.data);
        if (panels) {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->session_generation == gen) st->latest_galactic_panels = panels;
        }
        if (cfg_copy.galactic_capture_fn) {
            return cfg_copy.galactic_capture_fn(session, js, seq, out_payload, out_bytes, cap_err);
        }
        out_payload = std::move(panels);
        out_bytes = out_payload ? sizeof(render::GalacticPanelSnapshot) : 0;
        return true;
    };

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
    const bool want_campaign_poll =
        cfg.enable_campaign_poll || (cfg.spec.kind == SessionKind::Campaign && cfg.realtime_pacing);

    auto owner = std::make_unique<SimOwner>();
    std::unique_ptr<CampaignPollChannel> poll_ch;
    if (want_campaign_poll) {
        const size_t cap = cfg.campaign_poll_capacity == 0 ? CampaignPollChannel::kDefaultCapacity : cfg.campaign_poll_capacity;
        poll_ch = std::make_unique<CampaignPollChannel>(cap, cfg.campaign_poll_fps_cap);
        poll_ch->set_wake_callback([owner_raw = owner.get()] { owner_raw->wake(); });
    }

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
    owner_cfg.allow_isolated_profile = cfg.allow_isolated_profile;
    owner_cfg.keep_tick_timings = cfg.keep_tick_timings;
    owner_cfg.start_paused = cfg.start_paused || cfg.hold_on_battle_enter;  // released below, after hold_for_battle_enter
    owner_cfg.skip_initial_capture = cfg.skip_initial_capture;
    owner_cfg.queue_capacity = cfg.queue_capacity == 0 ? 1 : cfg.queue_capacity;
    owner_cfg.media_gate = cfg.media_gate;
    owner_cfg.campaign_poll = poll_ch.get();
    owner_cfg.session_generation = gen;
    owner_cfg.mode_instance = 0;  // always follow session->active_mode_instance() dynamically across transitions

    auto staged_snap = std::make_shared<LoadedSessionSnapshot>();
    auto staged_autosave_ok = std::make_shared<bool>(false);
    auto staged_autosave_path = std::make_shared<std::string>();
    auto staged_autosave_err = std::make_shared<std::string>();

    SimOwnerHooks hooks =
        make_hooks(gen, from_save, cfg, staged_snap, staged_autosave_ok, staged_autosave_path, staged_autosave_err,
                   !from_save && cfg.spec.kind == SessionKind::Skirmish);

    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->session_generation = gen;
        state_->mode_instance = 0;
        state_->local_player = 0;
        state_->in_battle = false;
        state_->snapshot = {};
        state_->autosave_written = false;
        state_->autosave_path.clear();
        state_->autosave_error.clear();
        state_->loaded_different_data = false;
        state_->last_conflict_log_size = 0;
        state_->battle_enter.reset();
        state_->pending_battle_enter.reset();
        state_->battle_end.reset();
        state_->auto_resolves.clear();
        state_->campaign_end.reset();
        state_->story_state = LiveStoryState{};
        state_->pending_story = LiveStoryBatch{};
        state_->holocron_records.clear();
        state_->loaded_presentation.reset();
        state_->active_story_cursors.reset();
        state_->latest_galactic_panels.reset();
        state_->step_pub.reset();
        state_->step_seq = 0;
        state_->active_owner = owner.get();
    }

    std::string start_err;
    if (!owner->start(std::move(owner_cfg), std::move(hooks), &start_err)) {
        const bool diff_data = owner->loaded_different_data();
        if (poll_ch) poll_ch->set_wake_callback({});
        owner->join();
        owner.reset();
        poll_ch.reset();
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
    campaign_poll_ = std::move(poll_ch);
    owner_ = std::move(owner);
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->loaded_different_data = owner_->loaded_different_data();
        state_->active_owner = owner_.get();
        if (from_save) cfg_.spec = state_->snapshot.spec;
    }
    hold_for_battle_enter();
    if (cfg_.hold_on_battle_enter && !cfg_.start_paused) owner_->begin_run();
    return true;
}

bool LiveSessionHost::wake_controls() {
    if (!owner_ || !cfg_.admission_queue) return false;
    CommandAdmissionQueue* queue = cfg_.admission_queue;
    const LiveSessionConfig cfg_copy = cfg_;
    std::shared_ptr<State> st = state_;

    auto op = [this, st, queue, cfg_copy](GameSession& session) {
        uint64_t active_gen = 0;
        {
            std::lock_guard<std::mutex> lk(st->mu);
            active_gen = st->session_generation;
        }
        if (active_gen == 0) return;

        const bool was_in_battle = session.in_battle();
        const uint64_t live_mode = session.active_mode_instance();
        const AdmissionDrainSummary summary = queue->drain_on_owner(session, active_gen, live_mode);
        {  // #2034: the controls' pause / fast state reaches the HUD without waiting for a tick
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->session_generation == active_gen) {
                st->story_state.session_paused = session.paused();
                st->story_state.pause_requested = session.pause_requested();
                st->story_state.fast_forward = session.fast_forward();
            }
        }
        // #2033: a control that changed the galactic panels while no tick runs (paused) publishes them now.
        // #2068: so does an order placed while paused (the panels' paused orders).
        const bool refresh = (summary.galactic_panels_dirty || summary.commands_scheduled > 0) && session.paused() &&
                             !session.in_battle();
        const bool stepped = summary.single_step_requested && session.single_step_tick();
        if (!stepped && !refresh) return;

        std::shared_ptr<OwnerStoryCursors> cursors;
        {
            std::lock_guard<std::mutex> lk(st->mu);
            cursors = st->active_story_cursors;
        }
        if (stepped && cursors) {
            std::string post_err;
            (void)handle_post_tick_on_owner(session, active_gen, was_in_battle, live_mode, cfg_copy, *cursors,
                                            post_err);
        }

        publish_between_ticks_on_owner(session, active_gen,
                                       session.in_battle() != was_in_battle || session.active_mode_instance() != live_mode,
                                       cfg_copy);
    };
    return owner_->enqueue_session_op(std::move(op));
}

// A publication outside the owner's tick loop (a single step, or a refresh while paused): take_step_publication.
void LiveSessionHost::publish_between_ticks_on_owner(GameSession& session, uint64_t my_gen, bool discontinuity,
                                                     const LiveSessionConfig& cfg) {
    if (!cfg.sim_js) return;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->session_generation != my_gen) return;
        seq = ++state_->step_seq;
    }
    const int64_t t_start = profile::now_ns();
    std::shared_ptr<const void> payload;
    size_t cap_bytes = 0;
    std::string cap_err;
    bool captured = false;
    if (session.in_battle() && cfg.capture_fn) {
        captured = cfg.capture_fn(session, *cfg.sim_js, seq, payload, cap_bytes, cap_err);
    } else if (!session.in_battle()) {
        auto panels = capture_galactic_panels_on_owner(session, cfg.data);
        if (panels) {
            std::lock_guard<std::mutex> lk(state_->mu);
            if (state_->session_generation == my_gen) state_->latest_galactic_panels = panels;
        }
        if (cfg.galactic_capture_fn) {
            captured = cfg.galactic_capture_fn(session, *cfg.sim_js, seq, payload, cap_bytes, cap_err);
        } else {
            payload = std::move(panels);
            cap_bytes = payload ? sizeof(render::GalacticPanelSnapshot) : 0;
            captured = payload != nullptr;
        }
    }
    if (captured) {
        auto pub = std::make_shared<SimOwnerPublication>();
        pub->payload = std::move(payload);
        pub->in_battle = session.in_battle();
        pub->mode_instance = session.active_mode_instance();
        pub->discontinuity = discontinuity;
        pub->timing.sequence = seq;
        pub->timing.tick = seq;
        pub->timing.sim_frame = session.host().frame();
        pub->timing.start_ns = t_start;
        pub->timing.logic_end_ns = t_start;
        pub->timing.capture_end_ns = profile::now_ns();
        pub->timing.copy_bytes = cap_bytes;
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->session_generation == my_gen) {
            state_->step_pub = std::move(pub);
        }
    }
}

void LiveSessionHost::publish_if_paused() {
    if (!owner_) return;
    const uint64_t gen = session_generation();
    (void)owner_->enqueue_session_op([this, gen, cfg_copy = cfg_](GameSession& session) {
        if (session.paused()) publish_between_ticks_on_owner(session, gen, false, cfg_copy);
    });
}

void LiveSessionHost::begin_run(int64_t t0_ns) {
    if (owner_) owner_->begin_run(t0_ns);
}

bool LiveSessionHost::take_owner_stop(std::string* why) {
    if (stop_reported_ == owner_.get() || !owner_stopped(why)) return false;
    stop_reported_ = owner_.get();
    return true;
}

bool LiveSessionHost::owner_stopped(std::string* why) const {
    if (!owner_ || owner_->running()) return false;
    if (why) {
        *why = owner_->error();
        if (why->empty()) *why = owner_->stop_requested() ? "the owner was stopped" : "the owner left its tick loop";
    }
    return true;
}

bool LiveSessionHost::post_campaign_begin(uint64_t frame_id, uint32_t now_ms) {
    if (!campaign_poll_) return false;
    uint64_t gen = 0;
    uint64_t mode = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        gen = state_->session_generation;
        mode = state_->mode_instance;
    }
    return campaign_poll_->post_begin(gen, static_cast<uint32_t>(mode), frame_id, now_ms);
}

bool LiveSessionHost::post_campaign_after_present(uint64_t frame_id, uint32_t now_ms) {
    if (!campaign_poll_) return false;
    uint64_t gen = 0;
    uint64_t mode = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        gen = state_->session_generation;
        mode = state_->mode_instance;
    }
    return campaign_poll_->post_after_present(gen, static_cast<uint32_t>(mode), frame_id, now_ms);
}

bool LiveSessionHost::post_campaign_reset(uint64_t frame_id, uint32_t now_ms) {
    if (!campaign_poll_) return false;
    uint64_t gen = 0;
    uint64_t mode = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        gen = state_->session_generation;
        mode = state_->mode_instance;
    }
    return campaign_poll_->post_reset(gen, static_cast<uint32_t>(mode), frame_id, now_ms);
}

CampaignPollStats LiveSessionHost::campaign_poll_stats() const {
    return campaign_poll_ ? campaign_poll_->stats() : CampaignPollStats{};
}

std::vector<CampaignPollTraceEntry> LiveSessionHost::campaign_poll_trace() const {
    return campaign_poll_ ? campaign_poll_->trace() : std::vector<CampaignPollTraceEntry>{};
}

void LiveSessionHost::set_campaign_poll_trace(bool enabled) {
    if (campaign_poll_) campaign_poll_->enable_trace(enabled);
}

std::optional<LiveBattleEnterSnapshot> LiveSessionHost::take_battle_enter() {
    std::lock_guard<std::mutex> lk(state_->mu);
    std::optional<LiveBattleEnterSnapshot> out = std::move(state_->pending_battle_enter);
    state_->pending_battle_enter.reset();
    return out;
}

std::optional<LiveBattleEnterSnapshot> LiveSessionHost::battle_enter() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->battle_enter;
}

void LiveSessionHost::set_gate_hold(bool held) {
    if (!owner_ || (gate_hold_owner_ == owner_.get() && gate_hold_ == held)) return;
    gate_hold_owner_ = owner_.get();
    gate_hold_ = held;
    owner_->set_gate_hold(held);
}

bool LiveSessionHost::resume_after_battle_enter() {
    if (!owner_) return false;
    owner_->set_tick_hold(false);
    owner_->wake();
    return true;
}

std::optional<LiveAutoResolveSnapshot> LiveSessionHost::take_auto_resolve() {
    std::lock_guard<std::mutex> lk(state_->mu);
    if (state_->auto_resolves.empty()) return std::nullopt;
    LiveAutoResolveSnapshot out = std::move(state_->auto_resolves.front());
    state_->auto_resolves.pop_front();
    return out;
}

std::optional<LiveCampaignEndSnapshot> LiveSessionHost::campaign_end() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->campaign_end;
}

std::shared_ptr<const render::GalacticPanelSnapshot> LiveSessionHost::latest_galactic_panels() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->latest_galactic_panels;
}

bool LiveSessionHost::resume_galaxy_after_battle_end() {
    if (!owner_) return false;
    uint64_t gen = 0;
    uint64_t mode = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->battle_end.reset();
        gen = state_->session_generation;
        mode = state_->mode_instance;
    }
    if (campaign_poll_) {
        campaign_poll_->set_active_epoch(gen, static_cast<uint32_t>(mode));
    }
    owner_->set_tick_hold(false);
    owner_->wake();
    return true;
}

bool LiveSessionHost::in_battle() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->in_battle;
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

    std::unique_ptr<CampaignPollChannel> cand_poll;
    if (cfg_.enable_campaign_poll || cfg_.spec.kind == SessionKind::Campaign || campaign_poll_ != nullptr) {
        const size_t cap = cfg_.campaign_poll_capacity == 0 ? CampaignPollChannel::kDefaultCapacity : cfg_.campaign_poll_capacity;
        cand_poll = std::make_unique<CampaignPollChannel>(cap, cfg_.campaign_poll_fps_cap);
    }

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
    cand_cfg.allow_isolated_profile = cfg_.allow_isolated_profile;
    cand_cfg.keep_tick_timings = cfg_.keep_tick_timings;
    // Keep candidate paused until state_ and coordinator_ are promoted, eliminating any pre-promotion tick race.
    cand_cfg.start_paused = true;
    cand_cfg.skip_initial_capture = cfg_.skip_initial_capture;
    cand_cfg.queue_capacity = cfg_.queue_capacity == 0 ? 1 : cfg_.queue_capacity;
    cand_cfg.media_gate = cfg_.media_gate;
    cand_cfg.campaign_poll = cand_poll.get();
    cand_cfg.session_generation = next_gen;
    cand_cfg.mode_instance = 0;  // dynamic mode_instance tracking across campaign transitions

    SimOwnerHooks cand_hooks = make_hooks(next_gen, true, cfg_, nullptr, nullptr, nullptr, nullptr, false);

    if (campaign_poll_) campaign_poll_->set_wake_callback({});
    if (!restore_replacement_session(owner_, std::move(cand_cfg), std::move(cand_hooks), out_snap, out_different_data,
                                     out_err, park_timeout_ms)) {
        if (campaign_poll_ && owner_) {
            campaign_poll_->set_wake_callback([owner_raw = owner_.get()] { owner_raw->wake(); });
        }
        return false;
    }
    {  // on_session_ready took the save's presentation and overlay: its snapshot holds them, the swap's later one does not
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->staged_replace_snapshot) out_snap = std::move(*state_->staged_replace_snapshot);
        state_->staged_replace_snapshot.reset();
    }

    // Retire outgoing coordinator probes/checkpoints and publish new state BEFORE releasing tick 1.
    coordinator_.cancel_all();
    // #2072: the outgoing session's gates end with it, so a wait on one reports the generation retired.
    if (cfg_.media_gate) cfg_.media_gate->retire_mode(next_gen, out_snap.mode_instance);
    campaign_poll_ = std::move(cand_poll);
    if (campaign_poll_ && owner_) {
        campaign_poll_->set_wake_callback([owner_raw = owner_.get()] { owner_raw->wake(); });
        campaign_poll_->set_active_epoch(next_gen, static_cast<uint32_t>(out_snap.mode_instance));
    }
    cfg_.save_path = saved_path;
    cfg_.from_save = true;
    cfg_.spec = out_snap.spec;
    cfg_.session_generation = next_gen;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->session_generation = next_gen;
        state_->mode_instance = out_snap.mode_instance;
        state_->local_player = out_snap.local_player;
        state_->in_battle = out_snap.in_battle;
        state_->snapshot = out_snap;
        state_->autosave_written = false;
        state_->autosave_path.clear();
        state_->autosave_error.clear();
        state_->loaded_different_data = out_snap.loaded_with_different_data;
        // #2041: the candidate's on_battle_ready staged these; promote them with the rest (a save taken in a battle
        // comes back through battle_enter, the conflict log resumes past the restored entries).
        state_->last_conflict_log_size = state_->staged_replace_log_size;
        state_->staged_replace_log_size = 0;
        state_->latest_galactic_panels = std::move(state_->staged_replace_panels);
        state_->staged_replace_panels.reset();
        state_->battle_enter = state_->staged_replace_enter;
        state_->pending_battle_enter = std::move(state_->staged_replace_enter);
        state_->staged_replace_enter.reset();
        state_->story_state = state_->staged_replace_story_state;
        state_->pending_story = std::move(state_->staged_replace_story_batch);
        state_->staged_replace_story_batch = LiveStoryBatch{};
        state_->holocron_records = std::move(state_->staged_replace_holocron);
        state_->loaded_presentation = std::move(state_->staged_replace_loaded_presentation);
        state_->staged_replace_loaded_presentation.reset();
        state_->active_story_cursors = std::move(state_->staged_replace_story_cursors);
        state_->battle_end.reset();
        state_->auto_resolves.clear();
        state_->campaign_end.reset();
        state_->step_pub.reset();
        state_->step_seq = 0;
        state_->active_owner = owner_.get();
    }
    hold_for_battle_enter();
    if (!cfg_.start_paused && owner_) {
        owner_->begin_run();
    }
    return true;
}

// A campaign save taken in a battle starts in it: its first tick waits for the host's battle view as a battle entered
// from the galaxy does (resume_after_battle_enter), so no tick runs uncaptured.
void LiveSessionHost::hold_for_battle_enter() {
    if (cfg_.hold_on_battle_enter && owner_ && battle_enter()) owner_->set_tick_hold(true);
}

std::shared_ptr<const SimOwnerPublication> LiveSessionHost::take_step_publication() {
    std::lock_guard<std::mutex> lk(state_->mu);
    std::shared_ptr<const SimOwnerPublication> out = std::move(state_->step_pub);
    state_->step_pub.reset();
    return out;
}

LiveStoryState LiveSessionHost::story_state() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->story_state;
}

LiveStoryBatch LiveSessionHost::drain_story_batch() {
    std::lock_guard<std::mutex> lk(state_->mu);
    LiveStoryBatch out;
    std::swap(out, state_->pending_story);
    return out;
}

std::vector<HolocronRecord> LiveSessionHost::holocron_records() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->holocron_records;
}

bool LiveSessionHost::mark_holocron_read(size_t index) {
    if (!owner_) return false;
    std::shared_ptr<State> st = state_;
    const uint64_t expected_gen = session_generation();
    if (expected_gen == 0) return false;
    return owner_->enqueue_session_op([st, expected_gen, index](GameSession& session) {
#ifdef ALAMO_SIM_HAVE_STORY
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->session_generation != expected_gen) return;
        }
        if (sim::StorySession* story = session.host().story()) {
            story->mark_holocron_read(index);
            if (const lua::StoryHolocron* holo = story->holocron()) {
                std::vector<HolocronRecord> recs = copy_holocron_records(*holo);
                std::lock_guard<std::mutex> lk(st->mu);
                if (st->session_generation == expected_gen) st->holocron_records = std::move(recs);
            }
        }
#else
        (void)session;
        (void)st;
        (void)expected_gen;
        (void)index;
#endif
    });
}

std::optional<std::vector<uint8_t>> LiveSessionHost::take_loaded_presentation() {
    std::lock_guard<std::mutex> lk(state_->mu);
    std::optional<std::vector<uint8_t>> out = std::move(state_->loaded_presentation);
    state_->loaded_presentation.reset();
    return out;
}

std::optional<LiveBattleEndSnapshot> LiveSessionHost::battle_end() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->battle_end;
}

void LiveSessionHost::stop_and_join() {
    if (campaign_poll_) campaign_poll_->set_wake_callback({});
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
    campaign_poll_.reset();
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
