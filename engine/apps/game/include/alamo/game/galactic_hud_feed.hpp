// Galactic HUD presentation between ticks. The host supplies the visible map geometry and palette.
#pragma once
#include "alamo/game/game_data.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/ui/hud_world.hpp"

namespace alamo::game {

struct GalacticHudPlanet {
    PlanetIndex row = kInvalidPlanet;
    objects::ObjectId id = objects::kNoObjectId;
    objects::TypeIndex type = objects::kNone;
    Vec3 position{};
    float radius = 0;
    ui::Rgba8 color{};
    float control = 0;
    int32_t starbase_level = 0, ground_level = 0;
    bool fogged = false, conflict = false;
};

struct GalacticHudView {
    int32_t local_player = -1;
    uint32_t selected_fleet = 0;
    bool hero_filter = false, simplified_colors = false;
    const galactic::ConflictManager* conflicts = nullptr;
    std::function<ui::Rgba8(int32_t, ui::Rgba8)> palette;
    std::function<std::string_view(objects::ObjectHandle)> name;
};

int32_t galactic_faction_icon(const galactic::GalacticSim& g, int32_t player);
bool benefits_from_corruption(const galactic::GalacticSim& g, int32_t me);

class GalacticHudFeed {
public:
    GalacticHudFeed(const GameData& data, const std::vector<ui::HudTypeInfo>& types, const ui::TextDatabase& text,
                    const ui::HudConstants& constants) : data_(data), types_(types), text_(text), hud_consts_(constants) {}
    void fill(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown, GalacticHudView view,
              std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f);
    void reset() { gal_hud_cache_ = {}; }
    int32_t type_ranking(uint32_t type) const;

private:
    const GameData& data_;
    const std::vector<ui::HudTypeInfo>& types_;
    const ui::TextDatabase& text_;
    const ui::HudConstants& hud_consts_;
    const galactic::GalacticSim* galaxy_ = nullptr;
    GalacticHudView view_;
    ui::Rgba8 color(int32_t owner, ui::Rgba8 fallback = {}) const {
        return view_.palette ? view_.palette(owner, fallback) : fallback;
    }
    std::string_view displayed_object_name(const galactic::GalacticSim& g, objects::ObjectHandle h) const {
        return view_.name ? view_.name(h) : g.object_name(h);
    }
    std::string representative_icon(std::span<const objects::ObjectHandle> units, bool hero_filter = false) const;
    void planet_status(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out) const;  // ui4 t03
    void planet_icons(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out, uint32_t vis_mask,
                      std::span<const uint32_t> orbit_fleets) const;
    // Presentation-only cache for build_galactic_hud: rebuilt only when the sim tick or HUD filter/selection state changes.
    struct GalacticHudCache {
        const galactic::GalacticSim* sim = nullptr;
        uint64_t frame = UINT64_MAX;
        int32_t local_player = -1;
        uint32_t selected_fleet = 0;
        size_t snap_planets = 0;
        bool hero_filter = false;
        bool simplified_colors = false;
        std::vector<ui::GalacticPlanetInfo> planets;
        int64_t income = 0;
        int32_t pop = 0, pop_cap = 0;
    } gal_hud_cache_;
    mutable std::vector<std::string> corruption_planet_icons_;  // GameConstants Corruption_Planet_Icon
    mutable bool corruption_icons_loaded_ = false;
};

}  // namespace alamo::game
