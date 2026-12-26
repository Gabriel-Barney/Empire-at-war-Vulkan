#pragma once
#include <map>
#include <set>

#include "alamo/game/session_spec.hpp"
#include "alamo/ui/gui_info_screens.hpp"
#include "alamo/ui/gui_screens.hpp"
#include "alamo/ui/hud_panels.hpp"
#include "alamo/ui/hud_world.hpp"

namespace alamo::galactic {
class GalacticSim;
}
namespace alamo::render {
struct GalacticPanelSnapshot;
}

namespace alamo::game {
class GameSession;

struct EncyclopediaSubject {
    uint32_t id = 0;
    objects::TypeIndex type = objects::kNone;
    int32_t price = -1;  // #1137 the build pad's price
};

struct Encyclopedia {
    ui::EncyclopediaPanel panel;

    // The panel owns the countdown. Keep the shown object's data until its fade ends or a new subject wins.
    EncyclopediaSubject hover(int32_t component, EncyclopediaSubject subject, double now);

private:
    EncyclopediaSubject shown_;
};

struct SkirmishPurchase {
    SessionSpec spec{};
    ui::BuyUnitsState list{};
    std::map<std::string, uint32_t> bought{};  // type -> count
};

// Window lifetime. Both sets of dialogs bind to the same GUI manager.
struct InfoState {
    ui::GameScreens screens;
    ui::InfoScreens dialogs;
    SkirmishPurchase purchase;
    ui::TooltipConfig config;
    std::set<int32_t> story_flashed;  // components whose runtime flash the presenter set
    std::vector<ui::HudModelDraw> story_arrows;  // this frame's story arrows, taken by the frame's HUD pass
    uint64_t encyclopedia_shown = 0;
};

// Holocron pages from the galactic sim. The data chart needs a history: sample() once per frame on the galactic map
// (one sample per galactic day per charted player - holocron_chart_players: Rebel, Empire, Underworld - credits, combat
// power, planets owned).
class Holocron {
public:
    void sample(const galactic::GalacticSim& g);
    void sample(const render::GalacticPanelSnapshot& snap);
    // Conflict results (ConflictManager log) and the local plot set's story dialogs, newest first.
    // the story dialog log, then `advisor_rows` (droid_log_rows of the advisor lines shown so far).
    // `advisor_colors`: one colour per advisor row (shorter: the skin's colours).
    ui::DroidLogInfo droid_log(const GameSession& s, const GameData& d, const ui::TextDatabase& text,
                               std::span<const std::u32string> advisor_rows, std::span<const ui::Rgba8> advisor_colors = {}) const;
    ui::DroidLogInfo droid_log(const render::GalacticPanelSnapshot& snap, const GameData& d, const ui::TextDatabase& text,
                               std::span<const std::u32string> advisor_rows, std::span<const ui::Rgba8> advisor_colors = {}) const;
    ui::DataChartInfo chart(const galactic::GalacticSim& g, const GameData& d, const ui::TextDatabase& text) const;
    ui::DataChartInfo chart(const render::GalacticPanelSnapshot& snap, const GameData& d, const ui::TextDatabase& text) const;
    // Tech tree of the player's faction (Underworld: the black-market tree): researched = Tech_Level <= the player's,
    // available = one above, locked = higher; types without a tech level are researched.
    ui::TechTreeInfo tech_tree(const galactic::GalacticSim& g, const GameData& d, std::span<const ui::HudTypeInfo> hud_types,
                               int32_t player, bool space) const;
    ui::TechTreeInfo tech_tree(const render::GalacticPanelSnapshot& snap, const GameData& d,
                               std::span<const ui::HudTypeInfo> hud_types, int32_t player, bool space) const;
    // Production / fleets / economy rows of the player's planets (planet row order).
    ui::SummaryInfo summary(const galactic::GalacticSim& g, const GameData& d, const ui::TextDatabase& text,
                            std::span<const ui::HudTypeInfo> hud_types, int32_t player) const;
    ui::SummaryInfo summary(const render::GalacticPanelSnapshot& snap, const GameData& d, const ui::TextDatabase& text,
                            std::span<const ui::HudTypeInfo> hud_types, int32_t player) const;
    size_t samples() const { return days_.size(); }

private:
    std::vector<int32_t> days_;
    std::vector<int32_t> players_;                  // sampled players (first sample's order)
    std::vector<std::vector<float>> econ_, mil_, planets_;  // [player slot][sample]
};

}  // namespace alamo::game
