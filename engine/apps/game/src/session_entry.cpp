#include "alamo/game/game_session.hpp"

#include <utility>

namespace alamo::game {

bool enter_game_session(GameSession& session, commands::CommandRecording& recording, const commands::CommandRecording* replay,
                        std::function<bool(std::string_view, std::string&)> lookup, std::vector<std::string>& diagnostics) {
    if (lookup) session.set_story_text_lookup(std::move(lookup));
    if (replay) recording = *replay;
    else recording = {};
    if (!session.loaded()) return session.start(&diagnostics, nullptr, &recording);
    if (!replay) session.record_to(&recording);
    return true;
}

}  // namespace alamo::game
