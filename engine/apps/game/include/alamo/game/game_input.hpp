#pragma once

#include "alamo/game/world_pick.hpp"
#include "alamo/ui/hotkeys.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/mouse_cursor.hpp"

namespace alamo::game {

// Window lifetime. Menus and gameplay share button capture, hotkeys and cursor animations.
// Targeting reads raw clicks even when the router keeps them out of the world frame.
struct GameInput {
    ui::InputState world, target;
    ui::InputRouter router;
    ui::RoutedInput routed;
    std::vector<ui::GuiEvent> gui_events;
    ui::HotkeyDispatcher hotkeys;
    ui::CursorTable cursor_table;
    ui::MouseCursor cursor;
    bool cursor_ok = false;
    std::vector<MouseSphere> pick_spheres;  // per type

    void route(const ui::InputFrame& raw, const ui::RouteHooks& hooks);
    void update_world(bool locked);  // after dialogs have handled their input
};

}  // namespace alamo::game
