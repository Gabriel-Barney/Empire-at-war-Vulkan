#include "alamo/game/game_input.hpp"

namespace alamo::game {

void GameInput::route(const ui::InputFrame& raw, const ui::RouteHooks& hooks) {
    router.route(raw, hooks, routed);
    target.update(raw);
    gui_events.clear();
}

void GameInput::update_world(bool locked) {
    auto& frame = routed.world;
    // REWARDS 5.1: LOCK_CONTROLS swallows HUD and world input. Keep Esc for the pause menu [port].
    if (locked) {
        const bool esc_pressed = frame.keys_pressed.test(ui::vk::kEscape), esc_down = frame.keys_down.test(ui::vk::kEscape);
        routed.hud.clear();
        routed.hover_component = -1;
        frame.buttons_down = frame.buttons_pressed = frame.buttons_released = 0;
        frame.chord_orbit_active = false;
        frame.chord_dx = frame.chord_dy = 0;
        frame.wheel = 0.0f;
        frame.keys_down = {};
        frame.keys_pressed = {};
        frame.keys_down.set(ui::vk::kEscape, esc_down);
        frame.keys_pressed.set(ui::vk::kEscape, esc_pressed);
    }
    world.update(frame);
}

}  // namespace alamo::game
