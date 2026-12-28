#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "alamo/ui/hud_markers.hpp"

namespace alamo::sim {
class BattleReadView;
}

namespace alamo::game {

struct alignas(8) DebugLayers {
    bool paths = false, targets = false, ranges = false, slots = false, fog = false;
    bool any() const { return paths || targets || ranges || slots || fog; }
};

// Built on the simulation owner. Only world coordinates and owned values cross to the display.
struct DebugDraw {
    struct Circle {
        ui::Vec3 center;
        float radius;
        ui::Rgba8 color;
    };
    struct Label {
        ui::Vec3 at;
        std::string text;
        ui::Rgba8 color;
    };
    struct FogCell {
        ui::Vec3 center;
        uint8_t state;
    };

    std::vector<ui::HudWaypointLine> lines;
    std::vector<Circle> circles;
    std::vector<Label> labels;
    std::vector<FogCell> cells;
    float cell_width = 0, cell_height = 0;
};

DebugDraw build_debug_draw(const sim::BattleReadView& battle, int32_t local_player, DebugLayers layers);
void draw_debug(const DebugDraw& draw, const ui::CameraParams& camera, ui::HudDrawList& dl,
                const ui::HudCanvas& canvas, ui::FontCache& fonts);

}  // namespace alamo::game
