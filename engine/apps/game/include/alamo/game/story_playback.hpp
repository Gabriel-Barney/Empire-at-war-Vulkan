#pragma once

#include "alamo/game/sim_gate.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace alamo::lua {
struct StoryFired;
class StoryModel;
}

namespace alamo::game {

// Borrowed events are consumed before the next sim tick. No presentation cursors enter the save or the sim.
class StoryPlayback {
public:
    using Screen = SimGateInput::Screen;
    struct ModeChange {
        bool reset_effects = false;
        bool unlock = false;
        bool clear_text = false;
    };
    ModeChange mode(Screen screen, uint64_t battle, const void* session);

    // RestoredBattleStart (#2286): the presentation of a save with a battle at its start, whose own rewards it never showed.
    enum class Start { Fresh, LegacySave, Restored, RestoredBattleStart };
    static Start start(bool loading, bool restored, bool battle_at_start) {
        if (!loading) return Start::Fresh;
        if (!restored) return Start::LegacySave;
        return battle_at_start ? Start::RestoredBattleStart : Start::Restored;
    }
    struct Plot {
        std::span<const lua::StoryFired> fired;
        bool presented = true;
    };
    struct Rewards {
        std::vector<const lua::StoryFired*> lasting;
        std::vector<const lua::StoryFired*> galactic;
        bool stop_advisor = false;
        std::span<const lua::StoryFired> tactical;
    };
    void reset_session();
    void reset_rewards();
    Rewards consume(std::span<const Plot> plots, Plot tactical, const lua::StoryModel* model, uint64_t battle, Start start);

    // Sequence numbers can have gaps when Lua drops old events. Count-based logs can instead shrink on reset.
    bool next_event(uint32_t sequence);
    bool next_effect(uint32_t sequence);
    bool gui_changed(size_t events);
    size_t first_gui_call(size_t count);
    size_t first_message(size_t count);
    uint32_t& audio_cursor() { return audio_; }
    size_t& dialog_cursor() { return dialogs_; }

private:
    Screen screen_ = Screen::Menu;
    const void* session_ = nullptr;
    uint64_t mode_battle_ = 0;
    bool first_ = true;
    std::vector<size_t> plots_;
    const lua::StoryModel* tactical_ = nullptr;
    uint64_t tactical_battle_ = 0;
    size_t tactical_cursor_ = 0;
    size_t dialogs_ = 0, messages_ = 0, gui_events_ = 0, gui_calls_ = 0;
    uint32_t events_ = 0, audio_ = 0, effects_ = 0;
};

}  // namespace alamo::game
