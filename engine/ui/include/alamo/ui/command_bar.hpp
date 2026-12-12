#pragma once

#include "alamo/ui/hud_buttons.hpp"

namespace alamo::ui {

struct ShellVisibility {
    uint32_t component = 0;
    bool visible = false;
};

// Common component pass. Panels reserve dynamic components and submit their own geometry around this pass.
class CommandBar {
public:
    enum class Mode { Tactical, Galactic };
    explicit CommandBar(Mode mode) : mode_(mode) {}
    void bind(const ComponentTable& table, const TextureAtlas& atlas, FontCache& fonts, const TextDatabase* text);
    void resize(uint32_t width, uint32_t height);
    void clear_frame();
    void set_shell(int32_t component, bool visible);
    void update_layout();
    uint32_t draw_components(int32_t faction_alt, double time, bool bones_only = false, int32_t separate_caption = -1);
    bool draw_tooltip(double time, Vec2f cursor_px, int32_t faction_alt);
    HudLayout& layout() { return layout_; }
    const HudLayout& layout() const { return layout_; }
    void set_constants(const HudConstants& constants) { constants_ = constants; }
    void set_tooltip_config(const TooltipConfig& c) { tooltip_cfg_ = c; }
    const HudCanvas& canvas() const { return canvas_; }
    const std::vector<HudHitBox>& hit_boxes() const { return hits_; }
    const HudButtons& buttons() const { return buttons_; }
    HudButtons& buttons() { return buttons_; }
    const TooltipState& tooltip() const { return tooltip_; }
    const HudDrawList& draw_list() const { return dl_; }
    int32_t hit_test(int32_t px, int32_t py) const { return topmost_hit(hits_, canvas_, px, py); }

protected:
    void hit(int32_t component, uint32_t layer, Vec2f center, Vec2f size, uint32_t slot = 0,
             const ComponentPlacement* from = nullptr);
    Vec2f component_size(uint32_t component, const ComponentPlacement& p) const;
    int32_t font_of(int32_t component, float fallback_points = 0.0f) const;
    std::vector<ShellVisibility> shell_vis_;
    HudConstants constants_;
    const ComponentTable* table_ = nullptr;
    const TextureAtlas* atlas_ = nullptr;
    FontCache* fonts_ = nullptr;
    const TextDatabase* text_ = nullptr;
    HudCanvas canvas_ = HudCanvas::make(1024, 768);
    HudLayout layout_;
    HudButtons buttons_;
    TooltipState tooltip_;
    TooltipConfig tooltip_cfg_;
    HudDrawList dl_;
    std::vector<HudHitBox> hits_;
    std::vector<uint8_t> dynamic_;

private:
    Mode mode_;
};

}  // namespace alamo::ui
