#pragma once

#include <string>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {
class BattleReadView;
}
namespace alamo::render {
struct SimSnapshot;
class SnapshotTypeTable;
}
namespace alamo::ui {
class FontCache;
class HudDrawList;
struct HudCanvas;
}

namespace alamo::game {

struct PublishedPickView;
struct InspectorDetails {
    const PublishedPickView* picks = nullptr;
    std::string ai = "none", script = "none";
};

// Captured between ticks by the simulation owner. Only the copied rows cross to the display.
struct InspectorPanel {
    objects::ObjectId id = 0;
    std::vector<std::string> rows;
};

InspectorPanel capture_inspector(const sim::BattleReadView& view, const render::SimSnapshot& snap,
                                 const render::SnapshotTypeTable& types, objects::ObjectId id, const InspectorDetails& details = {});
void draw_inspector(ui::HudDrawList& dl, const ui::HudCanvas& canvas, ui::FontCache& fonts, const InspectorPanel& panel, bool left);

}  // namespace alamo::game
