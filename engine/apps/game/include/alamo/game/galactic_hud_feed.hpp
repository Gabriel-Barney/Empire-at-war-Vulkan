// Galactic HUD presentation between ticks. The host supplies the visible map geometry and palette.
#pragma once
#include <map>
#include "alamo/game/planet_map.hpp"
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

// The planet row of a galactic planet object id (kInvalidPlanet when none).
inline PlanetIndex planet_index(const galactic::GalacticSim& g, uint32_t planet_id) {
    for (size_t i = 0; i < g.planets().size(); ++i)
        if (g.store().exists(g.planets()[i].object) && static_cast<uint32_t>(g.store().id(g.planets()[i].object)) == planet_id)
            return static_cast<PlanetIndex>(i);
    return kInvalidPlanet;
}

bool planet_map_allowed(const galactic::GalacticSim* g, uint32_t planet, int32_t me);

struct GalacticHudView {
    uint32_t selected_planet = 0;
    bool map_open = false, zoomed = false, pause_requested = false;
    std::vector<commands::EventData> paused_orders;
    std::function<void(MapMarkerSend)> send_marker;
    int32_t local_player = -1;
    uint32_t selected_fleet = 0;
    std::vector<uint32_t> selection;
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
    struct LandArt {
        int32_t alternate = -1;
        float alpha = 1.0f;
    };
    // The frame borrows storage and providers from this feed until the next fill or reset.
    LandArt fill(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown, GalacticHudView view,
                 std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f);
    uint32_t planet_id(int32_t index) const {
        const auto& planets = gal_hud_cache_.planets;
        return index >= 0 && static_cast<size_t>(index) < planets.size() ? planets[static_cast<size_t>(index)].planet : 0;
    }
    void close_map() { map_marker_sent_.clear(); }
    void reset() {
        galaxy_ = nullptr;
        view_ = {};
        gal_hud_cache_ = {};
        drag_rows_ = {};
        planet_map_markers_.clear();
        close_map();
    }
    int32_t type_ranking(uint32_t type) const;
    std::string representative_icon(std::span<const objects::ObjectHandle> units) const;

private:
    bool unit_selected(uint32_t object) const;
    void fill_planets(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown,
                      std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f);
    LandArt selected_panel(const galactic::GalacticSim* g, ui::GalacticHudFrame& f);
    void providers(ui::GalacticHudFrame& f, std::shared_ptr<const PausedProduction> paused);
    std::vector<std::string> hud_structure_icons_;  // #1068 the organiser structure row's icons (GalacticHudFrame span)
    std::vector<ui::GalacticFleetSlot> hud_garrison_;  // #1083 the close-up board's garrison (GalacticHudFrame span)
    // #455: the drag rows of one fleet for one galaxy frame (the provider runs per visible planet every build).
    struct DragRowCache {
        uint32_t fleet = 0;
        int32_t frame = -1;
        std::vector<std::pair<uint32_t, std::optional<ui::GalacticSpecialAbility>>> rows;  // planet id -> row
    };
    DragRowCache drag_rows_;
    std::optional<ui::GalacticSpecialAbility> drag_special_row(uint32_t fleet_id, uint32_t planet_id) const;
    void planet_map_feed(ui::GalacticPlanetMap& m);
    // §3.2 the UI markers and world width of a planet type's land map, read on the first open [port: retail reads every
    // planet's at boot] and kept for the session.
    const game::PlanetMapMarkers& planet_map_markers(objects::TypeIndex planet_type);
    std::map<objects::TypeIndex, game::PlanetMapMarkers> planet_map_markers_;
    struct MapMarkerSent {
        int32_t sent = -1, before = -1;  // the marker sent, the sim's marker when it was sent
    };
    std::map<uint32_t, MapMarkerSent> map_marker_sent_;  // SetMarkerID sent while the map is open, by object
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
    void planet_status(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out) const;  // ui4 t03
    void planet_icons(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out, uint32_t vis_mask,
                      std::span<const uint32_t> orbit_fleets) const;
    // Presentation-only cache for build_galactic_hud: rebuilt only when the sim tick or HUD filter/selection state changes.
    struct TypeBuildMeta {
        uint8_t listed = 0;
        uint8_t row = 1;
        uint8_t tab_space = 0;
        uint8_t tab_land = 0;
    };
    struct GalacticHudCache {
        const galactic::GalacticSim* sim = nullptr;
        int32_t frame = -1;
        int32_t local_player = -1;
        uint32_t selected_fleet = 0;
        size_t snap_planets = 0;
        bool hero_filter = false;
        bool simplified_colors = false;
        std::vector<ui::GalacticPlanetInfo> planets;
        int64_t income = 0;
        int32_t pop = 0, pop_cap = 0;
        // Cached build_options per (sim, sim_frame, local_player, planet) when unpaused, plus one-time static type flags.
        std::vector<TypeBuildMeta> type_build_meta;
        const galactic::GalacticSim* build_sim = nullptr;
        int32_t build_frame = -1;
        int32_t build_player = -1;
        uint32_t build_planet = 0;
        std::vector<ui::GalacticBuildOption> build_options;
    } gal_hud_cache_;
    mutable std::vector<std::string> corruption_planet_icons_;  // GameConstants Corruption_Planet_Icon
    mutable bool corruption_icons_loaded_ = false;
};

}  // namespace alamo::game
