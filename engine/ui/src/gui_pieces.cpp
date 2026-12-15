#include "alamo/ui/gui_dialog.hpp"

#include <algorithm>

namespace alamo::ui {

bool GuiManager::quad(HudDrawList& dl, uint32_t layer, std::string_view tex, GuiRect r, Rgba8 color) const {
    const GuiImage img = image(tex);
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

void GuiManager::three_piece(HudDrawList& dl, uint32_t layer, const GuiDialog& d, std::string_view control,
                             std::string_view left, std::string_view middle, std::string_view right, GuiRect r,
                             float fraction) const {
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
    const float xm = x0 + (x1 - x0) * std::clamp(fraction, 0.0f, 1.0f);
    if (xm > x0) quad(dl, layer, skin_->texture(dn, control, middle), {{x0, r.min.y}, {xm, r.max.y}});
}

}  // namespace alamo::ui
