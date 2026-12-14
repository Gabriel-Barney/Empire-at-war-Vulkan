#include "alamo/ui/galactic_hud.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/ui/hud_font.hpp"

namespace alamo::ui {

// 0x31d750 clones tutorial_text_back for the plate and tutorial_text for each line.
// TR hides the plate and moves the text 33 units below its resource bar.
StoryTextLook story_text_look(const ComponentTable& table, FontCache& fonts, const HudCanvas& canvas) {
    StoryTextLook look;
    if (const auto* back = table.get("tutorial_text_back")) {
        if (back->has_size && back->size.x > 0) look.back_width = back->size.x;
        if (!back->blank_texture.empty() && !back->blank_texture.front().empty()) look.back_texture = back->blank_texture.front();
        if (back->has_color) look.back_color = back->color;
    }
    const auto* text = table.get("tutorial_text");
    look.style.font = text ? fonts.component_font(text->font_name, text->font_point_size, FontUse::Text, canvas.font_height())
                           : fonts.font("EmpireAtWar-Medium", 6.0f, canvas.font_height());
    look.style.outline = true;
    if (text) {
        if (text->has_size && text->size.y > 0) look.line_step = text->size.y;
        look.text_offset = text->text_offset;
        // The 1440p TR briefing breaks at the unscaled width. Apply Scale only when drawing each row.
        if (text->scale > 0) look.style.scale = text->scale;
    }
    // #1597: retail advances by whole pixels per row. At 1440p ten 11-unit
    // advances span 210 pixels, including blank lines in the planet details.
    const float px = canvas.units_per_pixel_y;
    look.line_step = std::max(1.0f, std::round(look.line_step / px)) * px;
    return look;
}

uint32_t add_galactic_screen_text(HudDrawList& dl, FontCache& fonts, const HudCanvas& canvas, std::span<const GalacticScreenText> lines,
                                  Vec2f first, const StoryTextLook& look, float width) {
    HudTextStyle st = look.style;
    if (st.font < 0) return 0;
    const float wrap = wrap_width_px(canvas, width);
    uint32_t rows = 0;
    for (const GalacticScreenText& l : lines) {
        if (l.text.empty() || l.alpha == 0) continue;
        st.color = l.color;
        st.color.a = static_cast<uint8_t>((l.color.a * l.alpha + 127) / 255);
        st.outline_color = {0, 0, 0, l.alpha};
        for (const auto& row : wrap_text(fonts, st.font, l.text, wrap)) {
            add_text(dl, kScreenTextLayer, HudList::Text, fonts, canvas, row, first, st);
            first.y -= look.line_step;
            ++rows;
        }
    }
    return rows;
}

// Standalone HUD without the host's story overlay starts at the top of the transmission column.
void GalacticHud::build_screen_text(const GalacticHudFrame& f) {
    if (f.screen_text.empty() || !fonts_) return;
    const Vec2f corner = canvas_.corners[0];
    const StoryTextLook look = story_text_look(*table_, *fonts_, canvas_);
    const Vec2f first{corner.x + 5.0f + look.text_offset.x, corner.y - 10.0f + look.text_offset.y};
    stats_.screen_text_lines = add_galactic_screen_text(dl_, *fonts_, canvas_, f.screen_text, first, look,
                                                       std::trunc(look.back_width) - 9.0f);
}

}  // namespace alamo::ui
