#include "alamo/game/external_hologram.hpp"

#include "alamo/core/ascii.hpp"

namespace alamo::game {

bool ExternalHologram::offer(std::string_view speech, std::string_view bink) {
    speech = ascii_trim(speech);
    bink = ascii_trim(bink);
    if (!speech_.empty() || !bink_.empty() || !running_.empty() || speech.empty() || bink.empty()) return false;
    speech_ = std::string(speech);
    bink_ = std::string(bink);
    return true;
}

ExternalHologram::Action ExternalHologram::update(std::string_view current, bool running_alive, bool modal) {
    using K = Action::Kind;
    Action out;
    if (!running_.empty() && !running_alive) {  // 1: the line ended - the Bink stops, all is cleared
        out = {K::Stop, running_, bink_};
        reset();
        return out;
    }
    if (modal || speech_.empty() || bink_.empty()) return out;
    const bool other_running = !running_.empty() && !ascii_iequals(running_, speech_);
    if ((!current.empty() && !ascii_iequals(current, speech_)) || other_running) {  // 2: another line is active
        out = {K::Abort, speech_, bink_};
        speech_.clear();
        bink_.clear();
        return out;
    }
    if (running_.empty()) {
        running_ = speech_;
        out = {K::Start, speech_, bink_};
    }
    return out;
}

void ExternalHologram::reset() {
    speech_.clear();
    bink_.clear();
    running_.clear();
}

}  // namespace alamo::game
