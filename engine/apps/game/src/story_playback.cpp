#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_present.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/story_model.hpp"
#endif

#include <algorithm>
#include <utility>

namespace alamo::game {

StoryPlayback::ModeChange StoryPlayback::mode(Screen screen, uint64_t battle, const void* session) {
    ModeChange change;
    if (screen != screen_ || battle != mode_battle_) {
        change.reset_effects = true;
        change.unlock = screen_ == Screen::Battle;
        const auto tactical = [](Screen s) { return s == Screen::BattleLoad || s == Screen::Battle; };
        // 0x28fda0 / 0x28f320: crossing the tactical boundary clears HUD text. A load keeps its restored text.
        change.clear_text = session && session == session_ &&
                            ((screen_ == Screen::Galactic && tactical(screen)) || (tactical(screen_) && screen == Screen::Galactic));
        screen_ = screen;
        mode_battle_ = battle;
    }
    session_ = session;
    return change;
}

void StoryPlayback::reset_rewards() {
    first_ = true;
    plots_.clear();
    tactical_ = nullptr;
    tactical_cursor_ = 0;
}

void StoryPlayback::reset_session() {
    reset_rewards();
    session_ = nullptr;
    dialogs_ = messages_ = gui_events_ = gui_calls_ = 0;
    events_ = audio_ = effects_ = 0;
}

#ifdef ALAMO_SIM_HAVE_STORY
StoryPlayback::Rewards StoryPlayback::consume(std::span<const Plot> plots, Plot tactical, const lua::StoryModel* model,
                                               uint64_t battle, Start start) {
    Rewards out;
    plots_.resize(plots.size());
    for (size_t i = 0; i < plots.size(); ++i) {
        const auto& [fired, presented] = plots[i];
        if (first_) {
            plots_[i] = story_first_reward(start != Start::Fresh, fired.size());
            if (presented && start == Start::LegacySave)
                for (const auto& event : fired)
                    if (StoryPresenter::is_lasting_reward(event.reward_type)) out.lasting.push_back(&event);
        }
        if (presented)
            for (const auto& event : fired.subspan(std::min(plots_[i], fired.size()))) out.galactic.push_back(&event);
        plots_[i] = fired.size();
    }
    std::stable_sort(out.lasting.begin(), out.lasting.end(), [](auto a, auto b) { return a->frame < b->frame; });

    // A new battle can reuse the old model's address. Restored presenters already contain the tactical rewards.
    if (model != tactical_ || battle != tactical_battle_) {
        out.stop_advisor = tactical_ != nullptr;
        tactical_ = model;
        tactical_battle_ = battle;
        tactical_cursor_ = 0;
    }
    if (first_ && start == Start::Restored) tactical_cursor_ = tactical.fired.size();
    if (model && tactical.presented) {
        out.tactical = tactical.fired.subspan(std::min(tactical_cursor_, tactical.fired.size()));
        tactical_cursor_ = tactical.fired.size();
    }
    first_ = false;
    return out;
}
#endif

namespace {
bool advance(uint32_t sequence, uint32_t& cursor) {
    if (sequence < cursor) return false;
    cursor = sequence + 1;
    return true;
}

size_t first_unread(size_t count, size_t& cursor) {
    const size_t old = std::exchange(cursor, count);
    return old > count ? 0 : old;
}
}  // namespace

bool StoryPlayback::next_event(uint32_t sequence) { return advance(sequence, events_); }
bool StoryPlayback::next_effect(uint32_t sequence) { return advance(sequence, effects_); }
bool StoryPlayback::gui_changed(size_t events) { return std::exchange(gui_events_, events) != events; }
size_t StoryPlayback::first_gui_call(size_t count) { return first_unread(count, gui_calls_); }
size_t StoryPlayback::first_message(size_t count) { return first_unread(count, messages_); }

}  // namespace alamo::game
