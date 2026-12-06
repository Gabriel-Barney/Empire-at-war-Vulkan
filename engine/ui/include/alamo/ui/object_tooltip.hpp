// alamo_ui - the tactical simple object tooltip (#1249, docs/re/OBJECT_TOOLTIP.md). StarWarsG.exe x64 [H]:
//   * 0x2ee40 (the world mouse-over, tactical land and space only: mode vf +0xf8 is 0) builds it for the hovered object,
//     whoever owns it, beside the encyclopedia pop-up (0x2e2910, its own delay) - no delay of its own, no option. Skipped
//     over the GUI and for an object the local player cannot see (fog / stealth).
//   * 0x39d8f0 (via 0x3b1580): line 1 "TypeName - NN%" (+ " - " TEXT_FLAGSHIP on a flagship) in the normal font, then the
//     garrison and the transport contents (0x39e140), one line per type in the small font: TEXT_CONTAINS + name, + " x %d"
//     when more than one. A hovered hard point: its Tooltip_Text + " - NN%" and a health bar row (0x39d6c0).
//   * 0x3b1a60 the fonts: Tool_Tip_Font_* (normal) and Tool_Tip_Small_Font_* (small), bold / italic off.
//   * the panel (0x3b1b50, every frame): padding 0.0035 of the screen per side, back (15, 25, 45, 240), outline
//     (51, 113, 190, 200) 0.0014 thick, text (51, 113, 190, 255); at the cursor + 32 px down, kept inside 0.98 of the
//     screen; no wrapping. The bar: 0.1 of the screen wide, 0.4 x the small line height tall, centred in a small-line row
//     below the text, green (24, 168, 42) for the health, dark red (112, 0, 0) for the rest.
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "alamo/ui/hud_canvas.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/hud_font.hpp"

namespace alamo::ui {

inline constexpr Rgba8 kObjectTooltipBack{15, 25, 45, 240};
inline constexpr Rgba8 kObjectTooltipEdge{51, 113, 190, 200};
inline constexpr Rgba8 kObjectTooltipText{51, 113, 190, 255};
inline constexpr Rgba8 kObjectTooltipBarFill{24, 168, 42, 255};
inline constexpr Rgba8 kObjectTooltipBarBack{112, 0, 0, 255};
inline constexpr float kObjectTooltipPad = 0.0035f;      // of the screen width / height, per side
inline constexpr float kObjectTooltipEdgeWidth = 0.0014f;  // of the screen width / height
inline constexpr float kObjectTooltipBarWidth = 0.1f;     // of the screen width
inline constexpr float kObjectTooltipBarHeight = 0.4f;    // x the small font's line height
inline constexpr float kObjectTooltipCursorDrop = 32.0f;  // pixels below the cursor
inline constexpr float kObjectTooltipScreenLimit = 0.98f;  // the panel's far edges stay inside this much of the screen
inline constexpr uint32_t kObjectTooltipLayer = 10;  // [port] the component tooltip's default layer

// One kind of object inside the hovered one (garrison first, then transport; first-seen order).
struct ObjectTooltipContent {
    std::u32string name;
    uint32_t count = 1;
};
struct ObjectTooltipInfo {
    std::u32string name;     // the type's display name, or a hard point's Tooltip_Text
    float health = 1.0f;     // fraction
    bool flagship = false;
    bool hardpoint = false;  // a hovered hard point: a health bar row, no contents
    std::vector<ObjectTooltipContent> contents;
};
// The localized words (MasterTextFile TEXT_FLAGSHIP / TEXT_CONTAINS; the host looks them up).
struct ObjectTooltipWords {
    std::u32string flagship = U"Flagship";
    std::u32string contains = U"Contains: ";
};
struct ObjectTooltipLine {
    std::u32string text;
    bool small = false;
};
// The text lines of 0x39d8f0, in order. The health percent is the fraction x 100 truncated, clamped to 0..100.
std::vector<ObjectTooltipLine> object_tooltip_lines(const ObjectTooltipInfo& info, const ObjectTooltipWords& words);
// Groups `names` (one per contained object, in order) into one entry per distinct name, in first-seen order.
std::vector<ObjectTooltipContent> group_tooltip_contents(std::span<const std::u32string> names);

// The panel in screen pixels (top-left origin, +Y down).
struct ObjectTooltipLayout {
    float x = 0, y = 0, width = 0, height = 0;  // the back
    float pad_x = 0, pad_y = 0, edge_x = 0, edge_y = 0;
    std::vector<float> line_top;  // each text line's top edge
    bool bar = false;
    float bar_x = 0, bar_y = 0, bar_width = 0, bar_height = 0;
};
// `widths` / `heights`: each line's text width and line height in pixels; `small_height` the small font's line height
// (the bar row). Lines stack with no gap; the bar row follows; the panel's top-left is the cursor + 32 px down, moved back
// so that its right / bottom edge stays inside 0.98 of the screen (and not past the left / top edge).
ObjectTooltipLayout layout_object_tooltip(std::span<const float> widths, std::span<const float> heights, bool bar,
                                          float small_height, float screen_w, float screen_h, float cursor_x, float cursor_y);

// Draws the tooltip on `layer` (fonts: FontUse::Tooltip / TooltipSmall). Nothing for no lines.
void draw_object_tooltip(HudDrawList& dl, uint32_t layer, FontCache& fonts, const HudCanvas& canvas,
                         std::span<const ObjectTooltipLine> lines, bool bar, float health, Vec2f cursor_px);

}  // namespace alamo::ui
