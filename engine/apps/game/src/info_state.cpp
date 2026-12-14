#include "alamo/game/info_state.hpp"

namespace alamo::game {

EncyclopediaSubject Encyclopedia::hover(int32_t component, EncyclopediaSubject subject, double now) {
    panel.update(component, subject.id, now);
    if (!panel.shown_object()) shown_ = {};
    else if (panel.shown_object() == subject.id) shown_ = subject;
    return shown_;
}

}  // namespace alamo::game
