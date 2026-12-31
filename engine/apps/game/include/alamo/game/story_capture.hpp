#pragma once

#include "alamo/game/galactic_feedback.hpp"
#include "alamo/game/story_feedback.hpp"
#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_script.hpp"

namespace alamo::game {

bool local_tutorial_player(const GameSession& session);

// #468 (0x33e340 [H]): the option or SET_TUTORIAL_PLAYER, only with a local player.
inline bool use_simplified_colors(int32_t local_player, bool option, bool tutorial_player) {
    return local_player >= 0 && (option || tutorial_player);
}

// Immutable story/presentation state snapshot captured on the thread running the session.
struct LiveStoryState {
    bool in_battle = false;
    bool story_running = false;
    bool tutorial_player = false;
    bool has_tactical_story = false;
    bool esc_goes_to_story = false;
    bool zoom_gate_allowed = true;
    bool controls_locked = false;
    bool cinematic_mode = false;
    bool cinematic_camera = false;
    // #2068: the local player's story planet highlights (Add_Planet_Highlight) and unnamed radar blips, object ids
    std::vector<int32_t> story_highlights;
    bool session_paused = false;
    bool pause_requested = false;  // #2034: GameSession::pause_requested (the HUD pause state, toggle_pause)
    bool fast_forward = false;     // #2034: GameSession::fast_forward (the requested fast mode)
    bool galaxy_paused = false;    // #2061: GalacticSim::paused (the battle banner's Vote, the player's or a story's pause), 0x2be640
    uint64_t host_frame = 0;
    uint64_t battle_frame = 0;
    uint64_t galactic_day = 0;
    // #2068: countdown and place facts (App::build_countdown_column, battle_place).
    struct BuildTimer {
        int32_t type = -1;  // the queue head's type (Build_Countdown_Timer)
        float remaining = 0.0f;
    };
    std::vector<BuildTimer> build_timers;  // planet order, each planet's ground queue first
    int32_t retreat_player = -1;           // TacticalBattle::retreating_player
    float retreat_seconds = -1.0f;
    bool retreat_land = false;
    std::string retreat_faction_label;  // the faction's Land_ / Space_Retreat_Countdown_Text_ID
    std::string retreat_faction_rgba;   // ... _Color_RGBA
    std::string skirmish_map_planet;    // GameSession::skirmish_map_planet
};

// Pure-value delta batch of story rewards, Lua presentation events, dialog loads/entries, and particle requests
// captured strictly on the simulation owner thread and drained by App on the main thread.
// #2067: a Lua cinematic sound the owner resolved on its battle (App::script_cinematic_event's, inline): a
// Cinematic_Hyperspace_In arrival due this tick (GameAudioHost::cinematic_arrival) or a Play_Cinematic_Engine_Flyby
// (cinematic_engine_flyby).
struct CinematicSoundFact {
    bool flyby = false;
    uint64_t object = 0;
    int32_t owner = -1;  // arrival: the object's owner
    int32_t type = -1;   // flyby: the object's type
    Vec3 position{};
};

struct LiveStoryBatch {
    bool stop_advisor = false;
    std::vector<CopiedStoryReward> rewards;
    GalacticFeedbackBatch galactic_feedback;  // #2041: App::galactic_feedback's facts, every owner tick
    std::vector<lua::PresentationEvent> lua_events;
    std::vector<lua::ParticleEffectRequest> particle_effects;
    std::vector<std::string> dialog_loads;
    std::vector<CopiedStoryDialogEntry> dialog_entries;
    std::vector<std::string> lua_messages;  // #2036: StorySession::lua_messages() since the last batch ([story lua])
    std::vector<CinematicSoundFact> cinematic_sounds;  // #2067

    bool empty() const noexcept {
        return !stop_advisor && rewards.empty() && galactic_feedback.empty() && lua_events.empty() && particle_effects.empty() &&
               dialog_loads.empty() && dialog_entries.empty() && lua_messages.empty() && cinematic_sounds.empty();
    }

    void append(LiveStoryBatch&& other) {
        if (other.stop_advisor) stop_advisor = true;
        auto move_into = [](auto& dst, auto& src) {
            if (src.empty()) return;
            dst.reserve(dst.size() + src.size());
            for (auto& item : src) dst.push_back(std::move(item));
            src.clear();
        };
        move_into(rewards, other.rewards);
        galactic_feedback.append(std::move(other.galactic_feedback));
        move_into(lua_events, other.lua_events);
        move_into(particle_effects, other.particle_effects);
        move_into(dialog_loads, other.dialog_loads);
        move_into(dialog_entries, other.dialog_entries);
        move_into(lua_messages, other.lua_messages);
        move_into(cinematic_sounds, other.cinematic_sounds);
    }
};

// One per session. Capture at entry (before the first tick of a loaded game), then after
// every tick. State replaces the previous sample. Batches accumulate until the UI drains them.
class StoryCapture {
public:
    // Live battle benchmarks report script errors without rendering story effects.
    void append_messages(const GameSession& session, LiveStoryBatch& batch);
    LiveStoryBatch capture(const GameSession& session, const StoryTextLookup& text_lookup, LiveStoryState& state,
                           bool restored_presentation = false);

private:
    StoryPlayback playback;
    uint64_t battle_seq = 0;
    bool prev_in_battle = false;
    uint32_t next_event_seq = 0;
    uint32_t next_particle_seq = 0;
    std::vector<size_t> dialog_load_cursors;
    const void* last_dialog_tactical = nullptr;
    size_t tactical_dialog_load_cursor = 0;
    size_t dialog_log_cursor = 0;
    uint64_t lua_message_cursor = 0;
};

}  // namespace alamo::game
