// #2011 Where the F11 overlay sits.
#include "overlay_anchor.hpp"

#include <algorithm>

namespace alamo::game {

const char* overlay_anchor_name(OverlayAnchor a) {
    switch (a) {
    case OverlayAnchor::TopRight: return "top_right";
    case OverlayAnchor::BottomRight: return "bottom_right";
    case OverlayAnchor::BottomCentre: return "bottom_centre";
    case OverlayAnchor::BottomLeft: return "bottom_left";
    case OverlayAnchor::TopLeft: return "top_left";
    case OverlayAnchor::TopCentre: return "top_centre";
    }
    return "top_right";
}

std::optional<OverlayAnchor> parse_overlay_anchor(std::string_view name) {
    for (const OverlayAnchor a : kOverlayAnchors)
        if (name == overlay_anchor_name(a)) return a;
    return std::nullopt;
}

OverlayAnchor next_overlay_anchor(OverlayAnchor a) {
    return kOverlayAnchors[(static_cast<size_t>(a) + 1) % kOverlayAnchors.size()];
}

PixelRect place_overlay(OverlayAnchor a, float view_w, float view_h, float w, float h, std::span<const PixelRect> hud) {
    const bool top = a == OverlayAnchor::TopRight || a == OverlayAnchor::TopLeft || a == OverlayAnchor::TopCentre;
    const bool left = a == OverlayAnchor::TopLeft || a == OverlayAnchor::BottomLeft;
    const bool right = a == OverlayAnchor::TopRight || a == OverlayAnchor::BottomRight;
    float x = left ? kOverlayMargin : right ? view_w - w - kOverlayMargin : 0.5f * (view_w - w);
    x = std::max(std::min(x, view_w - w), 0.0f);
    float y = top ? kOverlayMargin : view_h - h - kOverlayMargin;
    for (const PixelRect& box : hud) {
        if (box.x1 <= x || box.x0 >= x + w || (0.5f * (box.y0 + box.y1) < 0.5f * view_h) != top) continue;
        y = top ? std::max(y, box.y1 + kOverlayMargin) : std::min(y, box.y0 - kOverlayMargin - h);
    }
    y = std::max(std::min(y, view_h - h), 0.0f);
    return {x, y, x + w, y + h};
}

}  // namespace alamo::game
