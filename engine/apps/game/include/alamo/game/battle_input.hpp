#pragma once

#include "alamo/game/game_controls.hpp"
#include "alamo/game/setup_drag.hpp"
#include "alamo/ui/tactical_hud.hpp"
#include "alamo/game/tactical_targeting.hpp"
#include "alamo/ui/orders.hpp"

namespace alamo::game {

struct BattleInputFrame {
    const ui::InputState& mouse;
    const ui::InputState& ability_input;
    const ui::Bindings& bindings;
    const ui::OrderContext& orders;
    const TargetingContext& context;
    const TargetingInput& pointer;
    bool hud_press = false;
};

struct ReticleHit {
    uint32_t ship = 0, index = 0;
    uint8_t kind = 0;
    bool enemy = false, repairable = false;
};

// Host samples the live scene lazily. Inactive picks and idle frames need no object or reticle queries.
struct BattleInputQueries {
    TargetingQueries target;
    bool setup = false;
    std::function<std::optional<SetupDrag>(uint32_t)> grab;
    std::function<bool(uint32_t)> alive, sell, palette;
    std::function<bool(uint32_t, float, float)> clear;
    std::function<std::optional<ReticleHit>()> reticle;
};

struct BattleInputResult {
    TargetingResult pick;
    std::vector<commands::EventData> commands;
    std::vector<uint8_t> voice;
    std::vector<ui::MoveAck> acks;
    std::optional<uint32_t> sell;  // zero closes the previous offer
    uint32_t palette = 0;
    std::optional<ReticleHit> reticle;
    bool repair = false;
};

// Some key actions change the scene before the next consumer (notably FORCE_CLICK_GUI).
struct BattleHudFrame {
    const ui::InputState& input;
    const ui::RoutedInput& routed;
    const ui::HotkeyTable& bindings;
    const std::vector<ui::HotkeyEvent>& keys;
    double now;
    std::function<void()> tactical_keys;
    std::function<bool()> wings_enabled;
    std::function<void(const WingHotkeyTrigger&)> select_wing;
    std::function<void(uint16_t)> host_key;
    std::function<void()> forced_clicks;
};

struct HudInputRange {
    size_t commands_begin, actions_begin;
    bool sold = false;
};

// The translator retains selection. Camera and fleet presentation consume the world pass before the HUD pass.
class BattleInput {
public:
    BattleInputResult route(const BattleInputFrame& frame, const BattleInputQueries& queries,
                            TacticalTargeting& targeting, ui::OrderTranslator& orders);
    static HudInputRange finish(const BattleHudFrame& frame, ui::OrderTranslator& orders, ui::TacticalHud& hud,
                                std::vector<commands::EventData>& commands, std::vector<ui::HudAction>& actions);
    uint32_t dragged() const { return drag_ ? drag_->unit : 0; }
    bool valid() const { return valid_; }

private:
    bool setup_drag(const BattleInputFrame& frame, const BattleInputQueries& queries, BattleInputResult& result);
    std::optional<SetupDrag> drag_;
    bool valid_ = false;
};

#ifdef ALAMO_GAME_HAVE_UI
// #1934: populates OrderContext and BattleInputQueries strictly from an immutable PublishedPickView + displayed poses
// (zero live TacticalMode / TacticalBattle reads on presentation).
void populate_published_battle_input(std::shared_ptr<const PublishedPickView> pv,
                                     std::shared_ptr<const std::vector<DisplayedPose>> poses,
                                     const tactical::Ray& cursor_ray, bool space, int32_t local_player,
                                     std::function<bool(float, float)> fog_visible,
                                     std::function<bool(float, float, uint32_t)> passable_at,
                                     ui::OrderContext& ctx, BattleInputQueries& reads);
#endif

}  // namespace alamo::game
