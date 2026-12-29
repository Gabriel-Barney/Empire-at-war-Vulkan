#pragma once

#include <array>
#include <span>

#include "alamo/commands/command.hpp"
#include "alamo/ui/command_bar.hpp"
#include "alamo/ui/hud_action.hpp"

namespace alamo::ui {

struct HudProviders;

// Ability state of a selected group: read-only S9 queries (hud_abilities.hpp group_abilities fills it from
// tactical::abilities::AbilitySystem) or any host callback.
struct HudAbility {
    uint8_t ability_type = 0;   // 1..76 (legacy docs/re/COMMANDS.md §2 TacticalSpecialAbility)
    std::string icon;           // atlas texture (e.g. "i_sa_*.tga")
    float recharge = 1.0f;      // 0..1, 1 = ready (the dial shows recharge x 100 while < 1)
    bool active = false;        // mode on (selected look)
    bool enabled = true;
    bool targeted = false;      // needs a target: a click starts the targeting mode (HudAction)
    uint8_t target_kind = 0;    // targeting.hpp TargetKind (0 = by ability_target_kind); BeginAbilityTargeting `value`
    bool autofire = false;      // autofire on (overlay shown); right click toggles
    std::string tooltip_key;    // MasterTextFile key for the tooltip ("" = the component's)
    std::string name_key;       // the ability's name key (0x43f340: Alternate_Name_Text, else TEXT_TOOLTIP_ABILITY_<n>_NAME)
};

// [port] One ability button of the selection (#586): the ability and every selected unit of
// the groups having it (sorted).
struct HudAbilityButton {
    HudAbility ability;
    std::vector<uint32_t> users;
};

// #296 cs_ability_button / cs_ability_text, the tactical special ability palette (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md
// "Ability palette"): the unit the palette is open for (0 = closed) and the pixel of the click that opened it.
struct HudAbilityPalette {
    uint32_t unit = 0;
    Vec2f click_px{};  // pixels, +Y down
};
inline constexpr float kPaletteReach = 150.0f;           // 0x2ff5a0: closed once the cursor is farther (GUI units)

class AbilityPalette {
public:
    void bind(CommandBar& bar);
    uint32_t draw(CommandBar& bar, const HudAbilityPalette& request, const HudProviders& providers,
                  Vec2f cursor_px, uint8_t faction_alt, double time);
    bool closed() const { return closed_; }
    void update(const RoutedInput& routed, std::span<const HudAbilityButton> selection, bool shift,
                std::vector<commands::EventData>& out, std::vector<HudAction>* actions);

private:
    struct RowHits {
        int32_t icon = -1, label = -1;
    };
    int32_t row_at(int32_t component) const;
    std::array<RowHits, 2> hits_;
    int32_t button_ = -1, text_ = -1, hover_ = -1;
    std::string button_name_;
    uint32_t unit_ = 0;
    std::vector<HudAbility> rows_;
    bool closed_ = false;
};

}  // namespace alamo::ui
