// Immutable presentation facts captured on the simulation owner before a view attaches.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/game/game_session.hpp"
#include "alamo/render/galactic/galactic_snapshot.hpp"
#include "alamo/render/galactic/galactic_view.hpp"
#include "alamo/tactical/abilities/space_fields.hpp"
#include "alamo/tactical/movement/passability.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/hud_buttons.hpp"

namespace alamo::sim {
class BattleReadView;
}

namespace alamo::game {

struct GalacticStartInfo {
    render::GalacticPalette palette;
    render::GalacticViewOptions view_options;
    int32_t local_player = 0;
    std::string local_faction;
    ui::CameraBox bounds{};
    Vec3 start_look_at{};
};

struct GalacticPaletteUpdate {
    render::GalacticPalette palette;
    render::SimplifiedColors simplified;
    std::vector<uint8_t> friendly;
};

struct BattleStartInfo {
    struct SpaceFieldObj {
        int32_t id = 0;
        objects::TypeIndex type = objects::kNone;
        float x = 0.0f, y = 0.0f;
    };
    struct LandPassabilitySnapshot {
        uint32_t width = 0, height = 0;
        std::vector<uint32_t> effective;
        bool passable_world(float x, float y, uint32_t mask) const {
            if (effective.empty() || width == 0 || height == 0) return true;
            const int32_t cx = tactical::movement::world_to_cell(x);
            const int32_t cy = tactical::movement::world_to_cell(y);
            const uint32_t cell =
                (cx >= 0 && cy >= 0 && static_cast<uint32_t>(cx) < width && static_cast<uint32_t>(cy) < height)
                    ? effective[static_cast<size_t>(cy) * width + static_cast<size_t>(cx)]
                    : tactical::movement::kOutOfRangeCell;
            return tactical::movement::passable(cell, mask);
        }
    };
    int32_t local_player = 0;
    bool space = true;
    bool standalone = false;
    bool linked = false;
    objects::ObjectId entry_ship = objects::kNoObjectId;
    void capture_entry_camera(const sim::BattleReadView& view);
    bool skirmish_rules = false;  // a campaign battle that starts under the story reward SKIRMISH_RULES (owner colours only)
    bool faction_hulls = false;  // menu demos and campaign battles without SKIRMISH_RULES
    bool fleet_groups_option = false;
    uint32_t terrain_env_count = 0;
    uint32_t terrain_type = 0;
    uint32_t env_wanted = 0;
#ifdef ALAMO_DEV_TOOLS
    std::string environment_error;
#endif
    std::string map;
    std::string skirmish_map;
    std::string local_faction;
    int32_t faction_icon = 3;
    uint32_t battle_planet_type = galactic::kNoIndex;
    std::string battle_planet_map_name;
    std::vector<std::string> player_factions;
    std::vector<uint8_t> skirmish_colors;
    std::vector<uint32_t> owner_factions;
    uint32_t neutral_faction = UINT32_MAX;
    ui::Rgba8 radar_neutral_color{128, 128, 128, 255};
    ui::Rgba8 local_drag_color{255, 255, 255, 255};
    std::vector<ui::Rgba8> selection_colors;
    std::vector<std::string> space_selection_blobs;
    std::vector<std::string> land_selection_blobs;
    std::vector<std::string> land_garrison_selection_blobs;
    std::vector<tactical::abilities::SpaceField> space_fields;
    std::vector<SpaceFieldObj> space_field_objects;
    std::vector<uint8_t> land_terrain_material;
    LandPassabilitySnapshot land_passability;
    tactical::Aabb bounds{};
    Vec3 start_look_at{};
};

bool capture_battle_start(const GameSession& session, BattleStartInfo& out, std::string* err = nullptr);
#ifdef ALAMO_DEV_TOOLS
void override_battle_environment(GameSession& session, BattleStartInfo& info, std::string_view selector);
#endif

}  // namespace alamo::game
