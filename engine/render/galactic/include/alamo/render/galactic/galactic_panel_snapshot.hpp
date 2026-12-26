// #1935 (18a): Immutable per-panel galactic UI snapshot split by panel.
// Captured from a completed galactic tick through GalacticSim's const interface only, with zero raw
// GalacticSim* / ObjectStore* / ConflictManager* pointers retained after capture.
#pragma once
#include <array>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/commands/events.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/fleet_path.hpp"
#include "alamo/galactic/planet_graph.hpp"
#include "alamo/galactic/special_systems.hpp"

namespace alamo::objects {
class GameObjectTypes;
}

namespace alamo::render {

struct GalacticRgba8 {
    uint8_t r = 255, g = 255, b = 255, a = 255;
    friend bool operator==(const GalacticRgba8&, const GalacticRgba8&) = default;
};

// Bitmask helpers for GalacticSim::PlanetInfo visibility queries.
constexpr uint32_t planet_info_bit(galactic::GalacticSim::PlanetInfo info) {
    return 1u << static_cast<uint32_t>(info);
}

// ------------------------------------------------------------------------------- 1. Diplomacy & colours
struct GalacticDiplomacySnap {
    struct PlayerEntry {
        int32_t player = -1;
        uint32_t faction = galactic::kNoIndex;
        std::string faction_name;
        std::string faction_text_id;
        int32_t faction_icon = -1;  // 0..4 (galactic_faction_emblem)
        int32_t tech_level = 0;
        bool human = false;
        bool neutral = false;
        bool playable = false;
        bool benefits_from_corruption = false;
        bool sabotage_tutorial = false;
        bool has_map_color = false;
        bool has_text_color = false;
        GalacticRgba8 map_color{};   // simplified-adjusted <Color>
        GalacticRgba8 text_color{};  // <Display_Font_Color> (never simplified)
    };

    int32_t local_player = -1;
    uint32_t neutral_faction = galactic::kNoIndex;
    bool simplified_colors = false;
    bool has_neutral_map_color = false;
    bool has_neutral_text_color = false;
    GalacticRgba8 neutral_map_color{128, 128, 128, 255};
    GalacticRgba8 neutral_text_color{255, 255, 255, 255};
    GalacticRgba8 corrupt_side_color{255, 255, 255, 255};
    std::vector<PlayerEntry> players;
    std::vector<uint8_t> relations;  // players.size() x players.size() of galactic::Relation

    const PlayerEntry* find_player(int32_t p) const {
        return p >= 0 && static_cast<size_t>(p) < players.size() ? &players[static_cast<size_t>(p)] : nullptr;
    }
    galactic::Relation relation(int32_t a, int32_t b) const;
    bool allied(int32_t a, int32_t b) const { return a >= 0 && b >= 0 && relation(a, b) == galactic::Relation::Ally; }
    int32_t faction_icon(int32_t p) const {
        const PlayerEntry* pe = find_player(p);
        return pe ? pe->faction_icon : -1;
    }
    bool benefits_from_corruption(int32_t p) const {
        const PlayerEntry* pe = find_player(p);
        return pe && pe->benefits_from_corruption;
    }
    GalacticRgba8 map_color_of(int32_t owner, GalacticRgba8 fallback = {}) const;
    GalacticRgba8 text_color_of(int32_t owner, GalacticRgba8 fallback = {}) const;
};

// ------------------------------------------------------------------------------- 2. Economy & top bar
struct GalacticEconomySnap {
    struct PlayerChartStats {
        int32_t player = -1;
        float credits = 0.0f;
        float combat_power = 0.0f;
        int32_t planets_owned = 0;
    };

    int32_t galactic_day = 0;
    float local_credits = 0.0f;
    int64_t net_income_preview = 0;
    double base_income = 0.0;
    double trade_income = 0.0;
    double mining_income = 0.0;
    int32_t pop_used = 0;
    int32_t pop_cap = 0;
    int32_t pop_room = 0;
    bool pop_capped = false;
    bool pays_as_you_go = false;
    bool local_human = false;
    int32_t max_build_queue = 5;
    int32_t max_ground_forces_on_planet = 10;
    int32_t tech_level = 0;
    float fiscal_cycle_fraction = -1.0f;
    std::vector<PlayerChartStats> chart_stats;
};

// ------------------------------------------------------------------------------- 3. Planet info & map panel
struct GalacticPlanetPanelSnap {
    struct StructureEntry {
        uint32_t id = 0;
        uint32_t handle_slot = 0;
        uint32_t handle_gen = 0;
        uint32_t type = galactic::kNoIndex;
        int32_t owner = -1;
        int32_t marker = -1;
        bool ground = false;  // a ground building; false: the orbital family
    };
    struct SurfaceUnitEntry {
        uint32_t id = 0;
        uint32_t handle_slot = 0;
        uint32_t handle_gen = 0;
        uint32_t type = galactic::kNoIndex;
        int32_t owner = -1;
        int32_t marker = -1;
        bool hidden = false;
        bool named_hero = false;
        float ai_combat_power = 0.0f;
        float tactical_health = 0.0f;
        int32_t ranking = 0;
    };
    struct CorruptionChoiceSnap {
        int8_t type = -1;
        float credit_cost = 0.0f;
        int32_t required_mission = -1;
        uint32_t required_unit_type = galactic::kNoIndex;
        int32_t mission_have = 0;
        int32_t mission_need = 0;
        int32_t units_have = 0;
        int32_t units_need = 0;
        int32_t planets_have = 0;
        int32_t planets_need = 0;
        bool tactical = false;
        bool tactical_space = false;
        bool all_met = false;
        std::string tactical_map;
        std::string mission_briefing;
    };
    struct PlanetCorruptionSnap {
        int8_t type = galactic::kCorruptionNone;
        bool corrupted = false;
        bool removing = false;
        bool transition_active = false;
        float transition_fraction = 1.0f;
        int32_t sabotage_count = 0;
        std::vector<CorruptionChoiceSnap> choices;
    };
    struct PlanetIncomeSnap {
        int32_t base_value = 0;
        int32_t destroyed_credit_value = 0;
        int64_t net_preview = 0;
        double trade = 0.0;
        double mining = 0.0;
        double other = 0.0;
    };
    struct PlanetEntry {
        PlanetIndex row = kInvalidPlanet;
        uint32_t id = 0;
        uint32_t handle_slot = 0;
        uint32_t handle_gen = 0;
        uint32_t type = galactic::kNoIndex;
        Vec3 position{};
        std::string row_name;
        bool is_planet = false;
        bool revealed_raw = false;
        bool hidden = false;
        bool destroyed = false;
        bool in_battle = false;
        bool surface_accessible = false;
        bool no_abilities_gate = false;
        int32_t owner = -1;
        int32_t map_owner = -1;
        int32_t orbit_controller = -1;
        uint32_t info_mask = 0;
        int32_t starbase_level = 0;
        int32_t ground_base_level = 0;
        int32_t space_max = 0;
        int32_t ground_max = 0;
        int32_t ground_structure_slots = -1;
        int32_t orbital_structure_slots = -1;
        int32_t surface_forces = 0;
        int32_t siphon_player = galactic::kNoPlayer;
        int32_t siphon_until = 0;
        PlanetIncomeSnap income;
        PlanetCorruptionSnap corruption;
        std::vector<StructureEntry> structures;
        std::vector<SurfaceUnitEntry> surface;
        std::vector<uint32_t> upgrade_types;
        std::vector<uint32_t> orbit_fleet_ids;  // live orbit fleet ids in GalacticSim::planets()[row].orbit order

        int32_t ground_structure_count() const {
            return static_cast<int32_t>(std::ranges::count_if(structures, &StructureEntry::ground));
        }
        bool can_see(galactic::GalacticSim::PlanetInfo info) const {
            return (info_mask & planet_info_bit(info)) != 0;
        }
    };

    std::vector<PlanetEntry> planets;  // row order

    const PlanetEntry* at(PlanetIndex row) const { return row < planets.size() ? &planets[row] : nullptr; }
    PlanetIndex find_row(uint32_t planet_id) const;
    const PlanetEntry* find_planet(uint32_t planet_id) const;
    int32_t marker_of(PlanetIndex row, uint32_t object_id) const;
};

// ------------------------------------------------------------------------------- 4. Fleet & land organizer panel
struct GalacticFleetPanelSnap {
    struct MemberEntry {
        uint32_t id = 0;
        uint32_t handle_slot = 0;
        uint32_t handle_gen = 0;
        uint32_t type = galactic::kNoIndex;
        int32_t owner = -1;
        std::string name;
        bool hidden = false;
        bool pathfinder = false;
        bool ground_unit = false;
        bool named_hero = false;
        bool tactical_super_weapon = false;
        float tactical_health = 0.0f;
        int32_t ranking = 0;
        int32_t activated_ability_kind = -1;
        std::string activated_ability_label;
    };
    struct FleetEntry {
        uint32_t id = 0;
        uint32_t index = 0xFFFFFFFFu;
        uint32_t handle_slot = 0;
        uint32_t handle_gen = 0;
        uint32_t type = galactic::kNoIndex;
        int32_t owner = -1;
        PlanetIndex planet = kInvalidPlanet;
        int8_t slot = -1;
        bool moving = false;
        std::string name;
        int32_t emblem = -1;
        bool all_stealth = false;
        bool fleet_hidden = false;
        bool raid = false;
        bool merged_slot0_raid = false;
        bool can_jump = false;
        std::vector<MemberEntry> members;
    };

    std::vector<FleetEntry> fleets;  // GalacticSim live fleet order

    const FleetEntry* find_fleet(uint32_t fleet_id) const;
    const FleetEntry* find_fleet_containing(uint32_t member_id) const;
};

// ------------------------------------------------------------------------------- 5. Build options & queues panel
struct GalacticQueuePanelSnap {
    struct QueueItemSnap {
        uint32_t type = 0;
        int32_t player = -1;
        int32_t start = 0;
        int32_t duration = 0;
        float remaining = 0.0f;
        float build_time = 0.0f;
        float cost = 0.0f;
    };
    struct BuildOptionSnap {
        uint32_t type = 0;
        int32_t cost = 0;
        int32_t base_cost = 0;
        commands::RejectReason reject = commands::RejectReason::None;
        uint32_t queued = 0;
        int8_t queue_kind = -1;  // 0 = ground, 1 = space, -1 = none
        bool structure = false;
        bool space = false;
        bool production_disabled = false;
    };
    struct PlanetQueueSnap {
        PlanetIndex row = kInvalidPlanet;
        int32_t ground_family_count = 0;
        int32_t orbital_family_count = 0;
        std::vector<QueueItemSnap> ground_queue;  // queue 0
        std::vector<QueueItemSnap> space_queue;   // queue 1
        std::vector<BuildOptionSnap> options;
    };

    std::vector<PlanetQueueSnap> planets;  // row order
};

// ------------------------------------------------------------------------------- 6. Hero bar panel
struct GalacticHeroPanelSnap {
    struct HeroEntrySnap {
        uint32_t object = 0;
        uint32_t type = galactic::kNoIndex;
        uint32_t bar_type = galactic::kNoIndex;
        std::string bar_type_name;
        uint32_t planet = commands::kNoObject;
        uint32_t container = commands::kNoObject;
        float respawn = 1.0f;
        int32_t ranking = 0;
        bool on_map = true;
    };

    uint32_t home_planet_id = 0;
    PlanetIndex home_planet_row = kInvalidPlanet;
    std::vector<HeroEntrySnap> heroes;
};

// ------------------------------------------------------------------------------- 7. Advisor, prompts & gates panel
struct GalacticAdvisorPromptSnap {
    struct BattleForceSnap {
        std::string icon;
        std::string faction_commander_icon;
        bool hero = false;
        uint32_t units = 0;
        uint32_t stacks = 0;
        // #2068: the side's units (type, object id), the auto-resolve end dialog's rows and lost heroes in dedicated play
        struct Member {
            int32_t type = -1;
            uint32_t id = 0;
        };
        std::vector<Member> members;
    };
    struct ConflictPromptSnap {
        bool pending = false;
        bool linked = false;
        bool land = false;
        bool story_locked = false;
        PlanetIndex planet = kInvalidPlanet;
        int32_t attacker = -1;
        int32_t defender = -1;
        std::string linked_map;
        BattleForceSnap left;
        BattleForceSnap right;
    };
    struct StoryGatesSnap {
        bool fleet_combine = true;
        bool combat_cinematic = false;
        bool sim_paused = false;
        bool campaign_victory_movie = true;
        std::vector<uint8_t> planet_flags;  // galactic::StoryGates::planet

        bool has(PlanetIndex p, uint8_t bit) const {
            return p < planet_flags.size() && (planet_flags[p] & bit) != 0;
        }
    };

    ConflictPromptSnap prompt;
    int32_t victory_outcome = 0;
    int32_t victory_winner = -1;
    uint8_t victory_how = 0;
    bool linked_banner_up = false;
    std::vector<galactic::ConflictLogEntry> conflict_log;
    StoryGatesSnap story_gates;
};

// ------------------------------------------------------------------------------- 8. Action availability & special dialogs
struct GalacticActionAvailabilitySnap {
    struct BlackMarketOfferSnap {
        uint32_t item = 0;
        float price = 0.0f;
        bool purchased = false;
        uint32_t faction = galactic::kNoIndex;
        uint32_t name_crc = 0;
        std::string name;
    };
    struct SabotageTargetSnap {
        uint32_t object = 0;
        uint32_t type = galactic::kNoIndex;
        int32_t cost = 0;
    };
    struct SpecialDialogSnap {
        bool open = false;
        uint32_t kind = 0;
        uint64_t frame = 0;
        PlanetIndex planet = kInvalidPlanet;
        uint32_t planet_id = 0;
        uint32_t hero_id = 0;
        uint32_t hero_type = galactic::kNoIndex;
        float respawn_seconds = 0.0f;
        std::vector<BlackMarketOfferSnap> black_market;
        std::vector<SabotageTargetSnap> sabotage;
        uint32_t hack_target = 0;
        uint32_t hack_target_type = galactic::kNoIndex;
        float hack_cost = 0.0f;
        std::vector<galactic::SliceEntry> slice;
        std::vector<galactic::NeutralizeCandidate> neutralize;
    };

    galactic::PlanetGraph graph;
    galactic::PlayerView player_view;       // sim.player_view(local_player, false)
    galactic::PlayerView drag_player_view;  // sim.player_view(local_player, true)
    SpecialDialogSnap special_dialog;
};

// ------------------------------------------------------------------------------- Aggregate immutable panel snapshot
// #1840: an object the local player may sell (GalacticSim::sell_offer).
struct GalacticSaleSnap {
    uint32_t id = 0;
    uint32_t type = galactic::kNoIndex;
    int32_t refund = 0;
    bool in_production = false;
};

struct GalacticPanelSnapshot {
    uint64_t tick = 0;
    int32_t mode_frame = 0;
    int32_t local_player = -1;
    GalacticDiplomacySnap diplomacy;
    GalacticEconomySnap economy;
    GalacticPlanetPanelSnap planets;
    GalacticFleetPanelSnap fleets;
    GalacticQueuePanelSnap queues;
    GalacticHeroPanelSnap heroes;
    GalacticAdvisorPromptSnap advisor;
    GalacticActionAvailabilitySnap actions;
    std::vector<commands::EventData> paused_orders;  // the local player's orders that wait for the unpause, drain order
    std::vector<GalacticSaleSnap> sales;  // planet order (structures, surface), then the fleets' units

    const GalacticSaleSnap* find_sale(uint32_t object_id) const;

    // Lookup any object's type across fleets, fleet members, planet surfaces, structures, and planets.
    uint32_t find_object_type(uint32_t object_id) const;
    uint64_t digest() const;
};

// Capture inputs supplied by the host / test harness when building a GalacticPanelSnapshot.
struct GalacticPanelCaptureContext {
    struct SpecialDialogInput {
        bool open = false;
        uint32_t kind = 0;
        uint64_t frame = 0;
        PlanetIndex planet = kInvalidPlanet;
        uint32_t planet_id = 0;
        uint32_t hero_id = 0;
        float respawn_seconds = 0.0f;
        std::span<const galactic::NeutralizeCandidate> neutralize_rows;
        std::span<const galactic::SliceEntry> slice_rows;
    };
    struct LinkedBannerInput {
        bool up = false;
        bool pending = false;  // it waits for Begin: planet, land and map hold its record
        PlanetIndex planet = kInvalidPlanet;
        bool land = false;
        std::string map;
    };

    uint64_t tick = 0;
    int32_t local_player = -1;
    bool simplified_colors = false;
    bool battle_choice_pending = false;
    uint32_t ships_per_stack = 5;
    uint32_t preview_kind = 0;
    uint32_t preview_planet_id = 0;
    const galactic::ConflictManager* conflicts = nullptr;
    const objects::GameObjectTypes* object_types = nullptr;
    std::function<std::string(uint32_t type)> type_icon;
    std::function<int32_t(uint32_t type)> type_ranking;
    std::function<float(uint32_t type)> type_tactical_health;
    std::function<bool(int32_t owner, bool text, GalacticRgba8& out)> faction_color;
    std::function<bool(GalacticRgba8& out)> corrupt_side_color;
    std::function<bool(PlanetIndex planet, bool land)> autoresolve_locked;
    SpecialDialogInput special_dialog;
    LinkedBannerInput linked_banner;
};

// Builds `out` from a GalacticSim (const access only). Zero raw sim pointers remain in `out`.
void build_galactic_panel_snapshot(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                                   GalacticPanelSnapshot& out);

// Pure snapshot helpers (no GalacticSim access).
int32_t galactic_panel_faction_emblem(std::string_view faction, const galactic::EconomyConstants& constants);
bool galactic_can_jump(std::span<const uint32_t> unit_types, const galactic::GalacticRules& rules);
std::vector<PlanetIndex> galactic_panel_drag_route(const GalacticPanelSnapshot& snap, uint32_t fleet_id,
                                                   PlanetIndex target);

}  // namespace alamo::render
