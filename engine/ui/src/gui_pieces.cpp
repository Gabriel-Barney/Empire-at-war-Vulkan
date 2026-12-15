#include "alamo/ui/gui_dialog.hpp"

#include <algorithm>

namespace alamo::ui {

static bool image_quad(HudDrawList& dl, uint32_t layer, const GuiImage& img, GuiRect r, Rgba8 color = {255, 255, 255, 255}) {
    if (!img.valid || r.width() <= 0 || r.height() <= 0) return false;
    HudQuad q;
    q.min = r.min;
    q.max = r.max;
    q.uv0 = img.uv0;
    q.uv1 = img.uv1;
    q.color = color;
    q.page = img.page;
    dl.add(layer, HudList::Alpha, q);
    return true;
}

bool GuiManager::quad(HudDrawList& dl, uint32_t layer, std::string_view tex, GuiRect r, Rgba8 color) const {
    return image_quad(dl, layer, image(tex), r, color);
}

void GuiManager::three_piece(HudDrawList& dl, uint32_t layer, const GuiDialog& d, std::string_view control,
                             std::string_view left, std::string_view middle, std::string_view right, GuiRect r) const {
    const std::string_view dn = d.name();
    const GuiImage li = image(skin_->texture(dn, control, left)), ri = image(skin_->texture(dn, control, right));
    // [port] a stand-alone (non-atlas) middle texture whose size is not a power of two covers the rect grown to the
    // next power of two from its top-left corner, as the original's D3D upload rescales such textures. Evidence:
    // IDC_MENU_PETRO_LOGO (118 x 118 control, i_button_petro.dds 118 x 118) matches the logo painted in
    // MenuBack_overlay only at 128 x 128 (mean error 8 vs 61 at 118; the 118 quad showed the wordmark twice).
    if (const GuiImage mi = image(skin_->texture(dn, control, middle)); mi.valid && mi.page >= kHudPageImageBase) {
        auto grow = [](float s) {
            if (s <= 0.0f) return 1.0f;
            float p = 1.0f;
            while (p < s) p *= 2.0f;
            return p / s;
        };
        const float gx = grow(mi.size.x), gy = grow(mi.size.y);
        r.max.x = r.min.x + r.width() * gx;
        r.min.y = r.max.y - r.height() * gy;
    }
    const float h = r.height();
    float lw = li.valid && li.size.y > 0 ? li.size.x * h / li.size.y : 0.0f;
    float rw = ri.valid && ri.size.y > 0 ? ri.size.x * h / ri.size.y : 0.0f;
    if (lw + rw > r.width() && lw + rw > 0) {
        const float s = r.width() / (lw + rw);
        lw *= s;
        rw *= s;
    }
    quad(dl, layer, skin_->texture(dn, control, left), {r.min, {r.min.x + lw, r.max.y}});
    quad(dl, layer, skin_->texture(dn, control, right), {{r.max.x - rw, r.min.y}, r.max});
    const float x0 = r.min.x + lw, x1 = r.max.x - rw;
    if (x1 > x0) quad(dl, layer, skin_->texture(dn, control, middle), {{x0, r.min.y}, {x1, r.max.y}});
}

void GuiManager::progress_bar(HudDrawList& dl, uint32_t layer, const GuiDialog& d, std::string_view control, GuiRect r,
                              float fraction) const {
    const auto piece = [&](std::string_view key) { return image(skin_->texture(d.name(), control, key)); };
    const GuiImage off = piece("Progress_Bar_Middle_Off");
    if (!off.valid || off.size.x <= 0.0f) {
        if (style_.fallback_art) {
            fill(dl, layer, r, {30, 34, 42, 230});
            fill(dl, layer, {{r.min.x + 1, r.min.y + 1}, {r.min.x + 1 + (r.width() - 2) * fraction, r.max.y - 1}}, {80, 170, 255, 255});
        }
        return;
    }
    // #1782: FoC 0x1f2360 anchors both caps to the control top. The right cap sets the tile height.
    const GuiImage left = piece("Progress_Bar_Left"), right = piece("Progress_Bar_Right");
    const float top = r.max.y;
    const float x0 = r.min.x + left.size.x * d.stretch_x(), x1 = r.max.x - right.size.x * d.stretch_x();
    const float bottom = top - (right.valid ? right.size.y : off.size.y);
    image_quad(dl, layer, left, {{r.min.x, top - left.size.y}, {x0, top}});
    image_quad(dl, layer, right, {{x1, bottom}, r.max});
    if (x1 <= x0) return;
    // 0x1f2ba0 rounds to whole lit tiles. The last tile ends flush against the right cap.
    const int count = std::max(1, static_cast<int>((x1 - x0) / canvas_.units_per_pixel_x / off.size.x));
    const GuiImage on = piece("Progress_Bar_Middle_On");
    const int lit = on.valid ? static_cast<int>(fraction * static_cast<float>(count) + 0.5f) : 0;
    const float width = (x1 - x0) / static_cast<float>(count);
    float x = x0;
    for (int i = 0; i < count; ++i) {
        const float next = i + 1 == count ? x1 : x0 + width * static_cast<float>(i + 1);
        image_quad(dl, layer, i < lit ? on : off, {{x, bottom}, {next, top}});
        x = next;
    }
}

}  // namespace alamo::ui
