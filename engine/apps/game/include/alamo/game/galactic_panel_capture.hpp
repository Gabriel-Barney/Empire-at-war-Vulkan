// #1935 (18a): Owner-side capture of GameSession galactic UI state into an immutable
// render::GalacticPanelSnapshot. Presentation code reads only the published snapshot.
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <cstdint>
#include <functional>
#include <span>

#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
#include "alamo/ui/hud_world.hpp"

namespace alamo::game {

#ifdef ALAMO_DEV_TOOLS
// Process-wide diagnostic for detecting redundant panel builds, including discarded copies.
uint64_t galactic_panel_capture_count();
#endif

struct GalacticSessionCaptureInputs {
    const GameData* data = nullptr;
    std::span<const ui::HudTypeInfo> hud_types;
    bool simplified_colors = false;
    uint32_t preview_kind = 0;
    uint32_t preview_planet_id = 0;
    std::function<bool(int32_t owner, bool text, render::GalacticRgba8& out)> faction_color;
    std::function<bool(render::GalacticRgba8& out)> corrupt_side_color;
};

// Captures the active GalacticSim and session prompt/dialog state into `out`.
// Returns false and clears `out` when the session has no galactic sim.
bool capture_galactic_session_panels(const GameSession& session, const GalacticSessionCaptureInputs& in,
                                     render::GalacticPanelSnapshot& out);

}  // namespace alamo::game
#endif
