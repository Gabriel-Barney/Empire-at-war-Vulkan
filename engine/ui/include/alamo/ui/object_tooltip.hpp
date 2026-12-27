// alamo_ui - the simple tooltip of a hovered hard point (#1249, docs/re/OBJECT_TOOLTIP.md). StarWarsG.exe x64 [H]:
//   * 0x2ee40 (the world mouse-over, tactical land and space only: mode vf +0xf8 is 0) builds it beside the encyclopedia
//     pop-up (0x2e2910, its own delay), with no delay of its own and no option. 0x3b1580 takes no object without a hovered
//     hard point. Skipped over the GUI and for an object the local player cannot see (fog / stealth).
//   * 0x39d8f0: the hard point's Tooltip_Text + " - NN%" in the normal font and a health bar row (0x39d6c0).
//   * 0x3b1a60 the fonts: Tool_Tip_Font_* (normal) and Tool_Tip_Small_Font_* (the bar row's height), bold / italic off.
//   * the panel (0x3b1b50, every frame): padding 0.0035 of the screen per side, back (15, 25, 45, 240), outline
//     (51, 113, 190, 200) 0.0014 thick, text (51, 113, 190, 255); at the cursor + 32 px down, kept inside 0.98 of the
//     screen; no wrapping. The bar: 0.1 of the screen wide, 0.4 x the small line height tall, centred in a small-line row
//     below the text, green (24, 168, 42) for the health, dark red (112, 0, 0) for the rest.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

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

// `name` + " - NN%". The health percent is the fraction x 100 truncated, clamped to 0..100.
std::u32string hardpoint_tooltip_text(std::u32string_view name, float health);

// The panel in screen pixels (top-left origin, +Y down).
struct ObjectTooltipLayout {
    float x = 0, y = 0, width = 0, height = 0;  // the back
    float pad_x = 0, pad_y = 0, edge_x = 0, edge_y = 0;
    float text_y = 0;  // the text line's top edge
    float bar_x = 0, bar_y = 0, bar_width = 0, bar_height = 0;
};
// `text_width` / `text_height` the text line in pixels; `small_height` the small font's line height (the bar row below it).
// The panel's top-left is the cursor + 32 px down, moved back so that its right / bottom edge stays inside 0.98 of the
// screen (and not past the left / top edge).
ObjectTooltipLayout layout_object_tooltip(float text_width, float text_height, float small_height, float screen_w, float screen_h,
                                          float cursor_x, float cursor_y);

// Draws the tooltip on `layer` (fonts: FontUse::Tooltip / TooltipSmall). Nothing for no text.
void draw_object_tooltip(HudDrawList& dl, uint32_t layer, FontCache& fonts, const HudCanvas& canvas, std::u32string_view text,
                         float health, Vec2f cursor_px);

}  // namespace alamo::ui
