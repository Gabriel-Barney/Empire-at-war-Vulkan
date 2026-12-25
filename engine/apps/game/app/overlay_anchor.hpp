// [port] #2011 (docs/DECISIONS.md "Graphics and display") Where the F11 overlay sits: a corner or the top / bottom centre of the game view, clear of the HUD at that edge.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace alamo::game {

// In Ctrl+F11 order: clockwise from the default.
enum class OverlayAnchor : uint8_t { TopRight, BottomRight, BottomCentre, BottomLeft, TopLeft, TopCentre };
inline constexpr std::array kOverlayAnchors = {OverlayAnchor::TopRight,   OverlayAnchor::BottomRight, OverlayAnchor::BottomCentre,
                                               OverlayAnchor::BottomLeft, OverlayAnchor::TopLeft,     OverlayAnchor::TopCentre};

// "top_right", ... : the "overlay_anchor" value in video_options.txt.
const char* overlay_anchor_name(OverlayAnchor a);
std::optional<OverlayAnchor> parse_overlay_anchor(std::string_view name);
OverlayAnchor next_overlay_anchor(OverlayAnchor a);

struct PixelRect {  // top-left origin
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
};

// The place of a w x h panel in a view of view_w x view_h pixels: kOverlayMargin from its edges and, where a `hud` box in
// the panel's columns lies in the same half of the view, that far past the box. Staying inside the view comes first.
inline constexpr float kOverlayMargin = 8.0f;
PixelRect place_overlay(OverlayAnchor a, float view_w, float view_h, float w, float h, std::span<const PixelRect> hud = {});

}  // namespace alamo::game
