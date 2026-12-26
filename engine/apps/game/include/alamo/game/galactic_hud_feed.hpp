// Galactic HUD presentation between ticks. The host supplies the visible map geometry and an immutable
// render::GalacticPanelSnapshot; GalacticHudFeed never borrows GalacticSim* across HUD builds or provider lambdas.
#pragma once
#include <map>
#include <memory>
#include "alamo/game/planet_map.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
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
bool planet_map_allowed(const render::GalacticPanelSnapshot* snap, uint32_t planet, int32_t me);

struct GalacticHudView {
    uint32_t selected_planet = 0;
    bool map_open = false, zoomed = false, pause_requested = false;
    std::vector<commands::EventData> paused_orders;
    std::function<void(MapMarkerSend)> send_marker;
    int32_t local_player = -1;
    uint32_t selected_fleet = 0;
    std::vector<uint32_t> selection;
    bool hero_filter = false, simplified_colors = false;
    const galactic::ConflictManager* conflicts = nullptr;  // compatibility wrapper only (unused in fill_from_snapshot)
    std::function<ui::Rgba8(int32_t, ui::Rgba8)> palette;
    std::function<std::string_view(uint32_t, std::string_view)> name;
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
    struct RepUnit {
        uint32_t type = galactic::kNoIndex;
        bool named_hero = false;
        float tactical_health = 0.0f;
        int32_t ranking = 0;
    };
    // Presents the galactic HUD strictly from an immutable copied GalacticPanelSnapshot.
    LandArt fill_from_snapshot(std::shared_ptr<const render::GalacticPanelSnapshot> snap,
                               std::span<const GalacticHudPlanet> shown, GalacticHudView view,
                               std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f);
    // Compatibility wrapper: captures a GalacticPanelSnapshot once from `g` and delegates to fill_from_snapshot.
    LandArt fill(const galactic::GalacticSim* g, std::span<const GalacticHudPlanet> shown, GalacticHudView view,
                 std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f);
    uint32_t planet_id(int32_t index) const {
        const auto& planets = gal_hud_cache_.planets;
        return index >= 0 && static_cast<size_t>(index) < planets.size() ? planets[static_cast<size_t>(index)].planet : 0;
    }
    void close_map() { map_marker_sent_.clear(); }
    void reset() {
        snapshot_.reset();
        view_ = {};
        gal_hud_cache_ = {};
        drag_rows_ = {};
        planet_map_markers_.clear();
        close_map();
    }
    int32_t type_ranking(uint32_t type) const;
    std::string representative_icon(std::span<const RepUnit> units) const;

private:
    bool unit_selected(uint32_t object) const;
    void fill_planets(const render::GalacticPanelSnapshot* snap, std::span<const GalacticHudPlanet> shown,
                      std::vector<ui::GalacticPlanetInfo>& planets, ui::GalacticHudFrame& f);
    LandArt selected_panel(const render::GalacticPanelSnapshot* snap, ui::GalacticHudFrame& f);
    void providers(ui::GalacticHudFrame& f, std::shared_ptr<const PausedProduction> paused);
    std::u32string type_label(objects::TypeIndex type, std::string_view fallback) const;  // the localized Text_ID
    struct PausedSales {  // paused_sales of the last frame's snapshot and orders
        std::shared_ptr<const render::GalacticPanelSnapshot> of;
        size_t orders = 0;
        std::shared_ptr<const render::GalacticPanelSnapshot> after;
    };
    PausedSales sales_;
    std::vector<uint32_t> hud_structure_objects_;  // #1840 their object ids
    std::vector<std::string> hud_structure_icons_;  // #1068 the organiser structure row's icons (GalacticHudFrame span)
    std::vector<ui::GalacticFleetSlot> hud_garrison_;  // #1083 the close-up board's garrison (GalacticHudFrame span)
    // #455: the drag rows of one fleet for one snapshot (the provider runs per visible planet every build).
    struct DragRowCache {
        uint32_t fleet = 0;
        int32_t frame = -1;
        std::weak_ptr<const render::GalacticPanelSnapshot> snap;
        std::vector<std::pair<uint32_t, std::optional<ui::GalacticSpecialAbility>>> rows;  // planet id -> row
    };
    DragRowCache drag_rows_;
    std::optional<ui::GalacticSpecialAbility> drag_special_row(const render::GalacticPanelSnapshot& snap,
                                                               uint32_t fleet_id, uint32_t planet_id) const;
    void planet_map_feed(const render::GalacticPanelSnapshot& snap, ui::GalacticPlanetMap& m);
    // §3.2 the UI markers and world width of a planet type's land map, read on the first open and kept for the session.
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
    std::shared_ptr<const render::GalacticPanelSnapshot> snapshot_;
    GalacticHudView view_;
    ui::Rgba8 color(const render::GalacticPanelSnapshot* snap, int32_t owner, ui::Rgba8 fallback = {}) const {
        if (view_.palette) return view_.palette(owner, fallback);
        if (snap) {
            const render::GalacticRgba8 c = snap->diplomacy.map_color_of(owner, {fallback.r, fallback.g, fallback.b, fallback.a});
            return {c.r, c.g, c.b, c.a};
        }
        return fallback;
    }
    std::string_view displayed_object_name(uint32_t object_id, std::string_view snap_name) const {
        return view_.name ? view_.name(object_id, snap_name) : snap_name;
    }
    void planet_status(const render::GalacticPanelSnapshot& snap, PlanetIndex row, ui::GalacticPlanetInfo& out) const;
    void planet_icons(const render::GalacticPanelSnapshot& snap, PlanetIndex row, ui::GalacticPlanetInfo& out,
                      std::span<const size_t> orbit_fleets) const;
    // Presentation-only cache for build_galactic_hud: keyed on immutable snapshot identity and HUD filter/selection state.
    struct TypeBuildMeta {
        uint8_t listed = 0;
        uint8_t row = 1;
        uint8_t tab_space = 0;
        uint8_t tab_land = 0;
    };
    struct GalacticHudCache {
        std::weak_ptr<const render::GalacticPanelSnapshot> snap;
        int32_t frame = -1;
        int32_t local_player = -1;
        uint32_t selected_fleet = 0;
        size_t snap_planets = 0;
        bool hero_filter = false;
        bool simplified_colors = false;
        std::vector<ui::GalacticPlanetInfo> planets;
        int64_t income = 0;
        int32_t pop = 0, pop_cap = 0;
        // Cached build_options per (snap, frame, local_player, planet) when unpaused, plus one-time static type flags.
        std::vector<TypeBuildMeta> type_build_meta;
        std::weak_ptr<const render::GalacticPanelSnapshot> build_snap;
        int32_t build_frame = -1;
        int32_t build_player = -1;
        uint32_t build_planet = 0;
        std::vector<ui::GalacticBuildOption> build_options;
    } gal_hud_cache_;
    mutable std::vector<std::string> corruption_planet_icons_;  // GameConstants Corruption_Planet_Icon
    mutable bool corruption_icons_loaded_ = false;
};

}  // namespace alamo::game
