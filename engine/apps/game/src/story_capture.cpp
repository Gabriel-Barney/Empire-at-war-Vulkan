#include "alamo/game/story_capture.hpp"

#include <algorithm>

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/game/game_info.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/story_session.hpp"

namespace alamo::game {

namespace {
// A reset can shrink a log. In that case all remaining entries belong to the new log.
template <class T>
void append_unread(const std::vector<T>& log, size_t& cursor, std::vector<T>& out) {
    if (cursor > log.size()) cursor = 0;
    out.insert(out.end(), log.begin() + static_cast<ptrdiff_t>(cursor), log.end());
    cursor = log.size();
}
}  // namespace

bool local_tutorial_player(const GameSession& session) {
    const auto* story = session.host().story();
    if (!story || session.local_player() < 0) return false;
    const auto& marked = story->tutorial().marked_players;
    return std::find(marked.begin(), marked.end(), session.local_player()) != marked.end();
}

void StoryCapture::append_messages(const GameSession& session, LiveStoryBatch& batch) {
    const auto* story = session.host().story();
    if (!story) return;
    const auto& msgs = story->lua_messages();
    const uint64_t base = story->lua_messages_dropped();
    const uint64_t total = base + static_cast<uint64_t>(msgs.size());
    if (lua_message_cursor > total) lua_message_cursor = base;
    const uint64_t start = std::max(lua_message_cursor, base);
    const size_t offset = static_cast<size_t>(start - base);
    batch.lua_messages.insert(batch.lua_messages.end(), msgs.begin() + static_cast<ptrdiff_t>(offset), msgs.end());
    lua_message_cursor = total;
}

LiveStoryBatch StoryCapture::capture(const GameSession& session, const StoryTextLookup& text_lookup, LiveStoryState& out_state,
                                     bool restored_presentation) {
    out_state = LiveStoryState{};
    out_state.session_paused = session.paused();
    out_state.pause_requested = session.pause_requested();
    out_state.fast_forward = session.fast_forward();
    out_state.galaxy_paused = session.galaxy() && session.galaxy()->paused();
    out_state.host_frame = session.host().frame();
    const bool in_battle = session.in_battle();
    out_state.in_battle = in_battle;
    if (in_battle && !prev_in_battle) ++battle_seq;
    prev_in_battle = in_battle;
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
                // ledger: consumes Faction.Land_Retreat_Countdown_Text_ID
                // ledger: consumes Faction.Space_Retreat_Countdown_Text_ID
                out_state.retreat_faction_label =
                    std::string(fr.xml_text(out_state.retreat_land ? "Land_Retreat_Countdown_Text_ID" : "Space_Retreat_Countdown_Text_ID"));
                // ledger: consumes Faction.Land_Retreat_Countdown_Color_RGBA
                // ledger: consumes Faction.Space_Retreat_Countdown_Color_RGBA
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
                // ledger: consumes GameObjectType.Build_Countdown_Timer
                if (e.type >= g->rules().types.size() || !g->rules().types[e.type].build_countdown_timer) continue;
                out_state.build_timers.push_back(
                    {static_cast<int32_t>(e.type), galactic::econ::timer_remaining_seconds(e.start, e.duration, g->frame())});
            }
    }
    out_state.skirmish_map_planet = session.skirmish_map_planet();

    LiveStoryBatch out_batch;
    const sim::TacticalMode* tm = in_battle ? session.host().modes().top_tactical() : nullptr;
    const uint8_t tac_mode = (!in_battle || (tm && tm->kind() == objects::ModeKind::Space)) ? uint8_t{1} : uint8_t{2};

    const sim::StorySession* story = session.host().story();
    if (!story) return out_batch;
    out_state.story_running = true;
    out_state.tutorial_player = local_tutorial_player(session);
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
    append_messages(session, out_batch);

    // 1. PresentationLog delta events + particles + current PresentationState flags.
    if (const lua::PresentationLog* log = story->presentation()) {
        const lua::PresentationState& ps = log->state();
        out_state.controls_locked = ps.controls_locked;
        out_state.cinematic_mode = ps.cinematic_mode;
        out_state.cinematic_camera = ps.camera == lua::CameraMode::Cinematic;

        const uint32_t log_next = log->next_seq();
        if (log_next < next_event_seq) next_event_seq = 0;
        for (const lua::PresentationEvent& e : log->events()) {
            if (e.seq < next_event_seq) continue;
            out_batch.lua_events.push_back(e);
            next_event_seq = e.seq + 1;
        }
        if (log_next < next_particle_seq) next_particle_seq = 0;
        for (const lua::ParticleEffectRequest& r : log->particle_effects()) {
            if (r.seq < next_particle_seq) continue;
            out_batch.particle_effects.push_back(r);
            next_particle_seq = r.seq + 1;
        }
    }

    // 2. Fired StoryRewards delta (using StoryPlayback for exact inline parity on fresh vs loaded saves).
    std::vector<StoryPlayback::Plot> plots;
    plots.reserve(story->plot_set_count());
    for (size_t set = 0; set < story->plot_set_count(); ++set) {
        plots.push_back({story->model(set).fired(), story_plot_presented(story->plot_set_player(set)),
                         story->model(set).fired_dropped()});
    }
    StoryPlayback::Plot tactical{};
    if (tac) tactical = {tac->fired(), story_plot_presented(story->tactical_player()), tac->fired_dropped()};
    const auto start = StoryPlayback::start(session.loaded(), restored_presentation, session.battle_at_start());
    const auto pending = playback.consume(plots, tactical, tac, battle_seq, start);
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
    dialog_load_cursors.resize(story->plot_set_count(), 0);
    for (size_t set = 0; set < story->plot_set_count(); ++set) {
        append_unread(story->model(set).dialog_loads(), dialog_load_cursors[set], out_batch.dialog_loads);
    }
    if (tac != last_dialog_tactical) {
        last_dialog_tactical = tac;
        tactical_dialog_load_cursor = 0;
    }
    if (tac) append_unread(tac->dialog_loads(), tactical_dialog_load_cursor, out_batch.dialog_loads);

    // 4. The holocron log holds every player's dialogs in firing order (GALACTIC_DIALOGS §2.8).
    if (const lua::StoryHolocron* holo = story->holocron()) {
        const auto& dlog = holo->log();
        if (dialog_log_cursor > dlog.size()) dialog_log_cursor = 0;
        for (; dialog_log_cursor < dlog.size(); ++dialog_log_cursor) {
            out_batch.dialog_entries.push_back(copy_story_dialog_entry(*holo, dlog[dialog_log_cursor]));
        }
    }
    return out_batch;
}

}  // namespace alamo::game
