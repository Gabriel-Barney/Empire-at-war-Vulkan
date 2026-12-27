#pragma once
#include <optional>

#include <array>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "alamo/game/command_admission.hpp"
#include "alamo/game/galactic_hud_feed.hpp"
#include "alamo/game/galactic_pick.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
#include "alamo/ui/hud_panels.hpp"
#include "alamo/ui/orders.hpp"
#include "alamo/ui/rename_prompt.hpp"

namespace alamo::game {

// P4 host: rows of the FoC galactic special panels for an open dialog (GameSession::special_dialog), from the GalacticSim
// getters (galactic special_systems.hpp; legacy docs/re/P4_SIM_SYSTEMS.md). `kind` = galactic::kSpecial*; `hero_id` = the dialog's
// buyer / saboteur / defiler / hacker (0: none, e.g. a preview).
//   black market  bm_offers in item-table order (max 5 shown): name / description / icon from BlackMarketItems.xml, price,
//                 enabled = affordable and not purchased [port], tech icon by the item's faction (0 Rebel, 1 Empire)
//   sabotage      sabotage_targets rows (cost >= 1), enabled = affordable
//   corruption    corruption_choices (slot order): cost, the requirement rows "n/m" of corruption_requirements (missions,
//                 units, planets) and the mission map line, enabled = all four checks (P4 5.2: the dialog's rule)
//   hack          hack_find_super_weapon target, Hack_Super_Weapon_Cost, enabled = a target and the credits
struct SpecialPanelData {
    std::u32string title, subtitle, hero;
    std::vector<ui::BlackMarketItem> market;
    std::u32string market_tech, market_slots, market_purchased;  // the black market's static labels (#318)
    std::vector<ui::SabotageTarget> sabotage;
    std::u32string sabotage_building, sabotage_description;  // the sabotage shell's texts (#318)
    std::vector<ui::CorruptionOption> corruption;
    std::u32string corruption_requirement;  // TEXT_CORRUPTION_REQUIREMENT (#318)
    uint32_t hack_target = 0;
    std::u32string hack_cost;
    std::vector<std::u32string> hack_lines;
    bool hack_enabled = false;
};

// Diagnostic totals span every session in a smoke run.
struct GalacticHudTotals {
    uint64_t hidden_moves_dropped = 0, reveal_sfx = 0;
    uint64_t special_sfx = 0, special_msgs = 0, activations = 0;
    uint64_t announcements = 0, build_refusals = 0;
};

// The galactic session keeps its panels through tactical battles. Only the hero bar
// is drawn in both modes. The renderer owns the shell models and their uploads.
class GalacticPanels {
public:
    static std::vector<commands::EventData> world_orders(ui::OrderTranslator& orders, const GalacticPick& pick);
    enum class DragCue { None, Start, Drop };
    DragCue drag_cue(bool active, bool issued_order);

    std::span<const PlanetIndex> drag_route(const galactic::GalacticSim& galaxy, int32_t player, uint32_t fleet,
                                            uint32_t target, PlanetIndex row);
    std::span<const PlanetIndex> drag_route(const render::GalacticPanelSnapshot& snap, uint32_t fleet,
                                            uint32_t target, PlanetIndex row);
    void clear_route() { route_fleet_ = 0; }

    void pending_rename(uint32_t id, uint64_t tick, std::string name);
    // #1915 (06): correlated rename timing backed by scheduler acknowledgements (replaces optimistic frame guesses).
    void pending_rename_request(RequestId req_id, uint32_t id, std::string name);
    void on_rename_ack(const AdmissionAck& ack);
    void expire_renames(uint64_t frame);
    std::string_view displayed_object_name(const galactic::GalacticSim& galaxy, objects::ObjectHandle object) const;
    std::optional<std::string_view> pending_name(uint32_t object_id) const;
    std::string_view displayed_object_name(uint32_t object_id, std::string_view fallback_name) const;

    std::array<ui::HudPanel*, 6> all() { return {&heroes, &enemy_heroes, &market, &sabotage, &corruption, &hack}; }
    bool special_open() const { return market.open() || sabotage.open() || corruption.open() || hack.open(); }
    void build_special(const ui::PanelFrame& frame, uint32_t kind, uint32_t planet_id, const SpecialPanelData& data);

    std::unique_ptr<GalacticHudFeed> feed;  // bound to the loaded UI when the session starts
    ui::RenamePrompt rename;
    ui::HeroPanel heroes, enemy_heroes;  // enemy_heroes: battles only
    std::vector<std::pair<uint32_t, objects::TypeIndex>> hero_types;  // object -> type for the hover pop-up
    size_t galactic_hero_count = 0;
    ui::BlackMarketPanel market;
    ui::SabotagePanel sabotage;
    ui::CorruptionPanel corruption;
    ui::HackPanel hack;
    std::vector<ui::EncyclopediaEntry> corrupt_tips;
    uint32_t preview = 0, preview_planet = 0;  // smoke's black-market preview, no sim dialog
    uint64_t special_shown = 0;  // frame of the Neutralize / Slice dialog on screen
    uint32_t tooltip_fleet = 0;

private:
    bool dragging_ = false;
    uint32_t route_fleet_ = 0, route_target_ = 0;
    std::vector<PlanetIndex> route_;
    struct PendingRename {
        RequestId request_id = kNoRequestId;
        bool scheduled = true;  // false while awaiting scheduler ack
        uint64_t tick = 0;
        std::string name;
    };
    std::map<uint32_t, PendingRename> pending_renames_;
};

}  // namespace alamo::game
