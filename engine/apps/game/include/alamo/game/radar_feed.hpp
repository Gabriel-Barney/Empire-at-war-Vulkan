// P host (alamo_game): radar feeds - what the tactical radar shows besides the unit blips and the fog (legacy docs/re/UI.md §1.7,
// RadarMap.xml). Presentation only: reads the battle's const state, writes engine/ui's RadarEvents / field list; nothing
// here feeds the sim or its CRC.
//   radar_asteroid_fields  Space_Asteroid_Field_Color / _Border_Color discs: the battle's SpaceFieldIndex fields that are
//                          Is_Asteroid_Field, Is_Nebula or Is_Ion_Storm (#1021, the radar field list 0x362580 [H]; all
//                          three in the asteroid colours): #1069 ellipses from the object's model box (RadarFieldBoxFn),
//                          else [port] a disc of Space_Obstacle_Radius. Is_Impassable_Asteroid props are not fields.
//   RadarFeed::deaths      DEFAULT_UNIT_DIE (TACTICAL_GAPS §1.9: "a local-visibility presentation event"): one
//                          Default_Unit_Die ping at the dying unit's position when the local player sees it. [port] only
//                          types that show on the radar (Is_Visible_On_Radar).
//   RadarFeed::capture_points
//                          L1_S4_REMAINING §4.2: a capture point whose progress leaves 0 towards a controller other
//                          than its owner plays the type's Begin_Control_Transition_Radar_Event (vanilla
//                          DEFAULT_CONTROL_POINT_TRANSITION) at the point, local player sees it only. End_Control_
//                          Transition_Radar_Event has no traced call site (not played).
//   radar_land_terrain     #69 t04 (MAP1_RADAR_TERRAIN_RE "Per-texel rule"): the land battle's passability picture from
//                          the movement grid's EFFECTIVE cell flags - the map's 0x10A (or legacy 0x104) bits OR the object
//                          footprints, Obstacle on the cells outside the playable box - and the map's water surface.
//   RadarFeed::blips       Lua Add_Radar_Blip(object, name) / Remove_Radar_Blip(name): persistent named markers that follow
//                          the object ([port] visual: gold ring; the original's blip art is not traced).
//   RadarFeed::gravity     #69 t06 (legacy docs/re/TRU1_GRAVITY_FIELD.md §1.2 [H], 0x61c700): a gravity control generator
//                          that comes under base power raises Interdict_Activated at itself (0x355ca0); one that loses
//                          it removes the event it holds (0x358630). Every player's radar: the doc traces no visibility
//                          test on the raise (only the SFX is the local player's) [M]. [port] a held event whose
//                          generator is gone (dead, or removed) is removed too; after reset() (a new battle or a load)
//                          the generators already under power raise theirs.
// Not fed here: the base-under-attack radar ping (no RADARMAP.XML entry; #479: GameAudioHost::take_base_attack_pings ->
// RadarEvents::ping, docs/re/RADAR_BLIPS_AND_BOX.md §3), Default_Beacon_Placement (multiplayer beacons, out of scope), Galactic_Build_Complete_Planet_Ping (galactic radar).
// Needs engine/ui's alamo_ui_hud (ALAMO_GAME_HAVE_CONTROLS).
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "alamo/objects/game_object_types_fwd.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/abilities/space_fields.hpp"
#include "alamo/tactical/movement/passability.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/hud_world.hpp"

namespace alamo {
namespace lua {
class StoryModel;
}
}  // namespace alamo

namespace alamo::sim {
class BattleReadView;
class TacticalBattle;
class LiveBattleReadView;
}

namespace alamo::game {

// #1069 (docs/re/RADAR_BLIPS_AND_BOX.md "Space radar field size"): a field object's position and its model box's X / Y
// HALF extents, unscaled (retail: the ModelClass box, alHModel +0x114 / +0x118 [H]; the port: the drawn model's bind-pose
// bounds [M]). False when the object or its model is unknown.
using RadarFieldBoxFn = std::function<bool(int32_t id, float& x, float& y, float& hx, float& hy)>;
// Asteroid fields of a space battle for ui::RadarFieldPaint (insertion order). With `box`, a field it knows is the ellipse
// at its position with semi-axes 0.5 x those half extents (0x268fb0 [H], no Scale_Factor); otherwise the disc of
// Space_Obstacle_Radius at the field centre [port].
std::vector<ui::RadarField> radar_asteroid_fields(std::span<const tactical::abilities::SpaceField> fields, const RadarFieldBoxFn& box = {});
// The land picture (ui::radar_terrain_rgba, `size` x `size` over the world box) of a map and its battle's movement grid;
// empty when the map has no passability chunk (neither 0x10A nor 0x104).
// #320: `camera_box` (min x, min y, max x, max y; null = none) blacks out the texels outside it (ui::RadarTerrainSource).
std::vector<uint8_t> radar_land_terrain(const terrain::MapData& map, const tactical::movement::PassabilityGrid& grid,
                                        const ui::PassabilityPalette& palette, uint32_t size, float min_x, float min_y, float max_x,
                                        float max_y, const std::array<float, 4>* camera_box = nullptr);
// #1934: pre-baked land passability overload (zero live TacticalBattle / PassabilityGrid read).
std::vector<uint8_t> radar_land_terrain(const terrain::MapData& map, std::span<const uint32_t> effective, uint32_t gw, uint32_t gh,
                                        const ui::PassabilityPalette& palette, uint32_t size, float min_x, float min_y, float max_x,
                                        float max_y, const std::array<float, 4>* camera_box = nullptr);

struct RadarDeathNote {
    float x = 0, y = 0;
    bool visible = true;           // the local player sees the unit (not fogged / stealthed)
    bool visible_on_radar = true;  // the type's Is_Visible_On_Radar
};
struct RadarCapturePointNote {
    objects::ObjectId id = objects::kNoObjectId;
    int32_t owner = -1, pending = -1;
    float progress = 0.0f;
    float x = 0, y = 0;
    bool visible = true;
    std::string begin_event;  // the point type's Begin_Control_Transition_Radar_Event ("" = none)
};
struct RadarGravityNote {
    objects::ObjectId generator = objects::kNoObjectId;
    bool on = false;  // came under base power (true) or lost it
    float x = 0, y = 0;
};
struct RadarBlipNote {
    std::string name;
    float x = 0, y = 0;
    bool valid = true;  // the object is alive (a dead object's blip is kept at its last place until removed)
};
struct RadarCaptureOwnerNote {
    objects::ObjectId id = objects::kNoObjectId;
    int32_t owner = -1;
    float x = 0, y = 0;
    std::string end_event;  // End_Control_Transition_Radar_Event
};

// #1934: immutable per-tick radar delta batch captured on the simulation owner.
struct PublishedRadarTickBatch {
    std::vector<RadarDeathNote> deaths;
    bool capture_points_enabled = false;
    std::vector<RadarCapturePointNote> capture_points;
    std::vector<RadarCaptureOwnerNote> capture_owners;
    std::vector<RadarGravityNote> gravity;
    std::vector<RadarBlipNote> blips;

    size_t retained_bytes() const;
};

// Owner-side capture of per-tick radar deltas (deaths, capture points, gravity, story blips).
PublishedRadarTickBatch capture_radar_tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                           const objects::GameObjectTypes& types, std::span<const ui::HudTypeInfo> hud_types,
                                           int32_t local_player, const lua::StoryModel* story, bool& gravity_synced,
                                           std::vector<objects::ObjectId>& gravity_held);

class RadarFeed {
public:
    void reset();
    // Default_Unit_Die pings for this tick's deaths.
    void deaths(std::span<const RadarDeathNote> notes, const ui::RadarSettings& settings, ui::RadarEvents& events, const std::string& event = "Default_Unit_Die");
    // Begin_Control_Transition pings (edge: progress left 0 towards another controller than the owner).
    void capture_points(std::span<const RadarCapturePointNote> points, const ui::RadarSettings& settings, ui::RadarEvents& events);
    // Story blips: markers of the notes (upsert), markers no longer listed are removed.
    void blips(std::span<const RadarBlipNote> notes, ui::RadarEvents& events);
    // Interdict_Activated: power-on adds the event at the generator and holds its id; power-off removes the held event.
    void gravity(std::span<const RadarGravityNote> changes, const ui::RadarSettings& settings, ui::RadarEvents& events);
    bool holds_gravity_event(objects::ObjectId generator) const { return gravity_events_.count(generator) != 0; }

    // One battle tick from the battle's const state (builds the notes above). `story` = the tactical story model (null:
    // none); `types` = ui::build_hud_type_table (Is_Visible_On_Radar).
    void battle_tick(const sim::TacticalBattle& battle, const objects::ObjectStore& store, const objects::GameObjectTypes& types,
                     std::span<const ui::HudTypeInfo> hud_types, int32_t local_player, const lua::StoryModel* story,
                     const ui::RadarSettings& settings, ui::RadarEvents& events);
    // #1934: consumes an immutable PublishedRadarTickBatch captured on the simulation owner (zero live sim reads).
    void battle_tick(const PublishedRadarTickBatch& batch, const ui::RadarSettings& settings, ui::RadarEvents& events);

    uint64_t death_pings() const { return death_pings_; }
    uint64_t transition_pings() const { return transition_pings_; }

private:
    std::map<objects::ObjectId, float> progress_;  // capture point -> progress at the last tick (ordered: lookups only)
    std::map<objects::ObjectId, uint32_t> gravity_events_;  // generator -> its Interdict_Activated (obj +0x200; ordered)
    bool gravity_synced_ = false;  // the generators already powered at the battle's start were read
    // This tick's power changes as notes (plus, after reset(), every powered generator; plus the gone generators' offs).
    std::vector<RadarGravityNote> gravity_notes(const sim::LiveBattleReadView& rv, const objects::ObjectStore& store);
    uint64_t death_pings_ = 0, transition_pings_ = 0;
};

struct BattleRadar {
    RadarFeed feed;
    std::vector<ui::RadarField> fields;
    std::vector<uint8_t> terrain;  // land passability, RGBA, row 0 = south
    bool fields_built = false, terrain_built = false;
    uint32_t fields_size = 0;  // the painted field layer's size, 0 = not painted yet
    bool painted = false;

    bool take_update(bool have_fog, uint64_t uploads);

private:
    uint64_t fog_uploads_ = ~uint64_t{0};
};

// The HUD texture cache compares generations across battles. Keep the image with the display,
// but only expose it once this battle has painted its own map.
struct RadarDisplay {
    static constexpr uint32_t terrain_size = 128;
    ui::RadarSettings settings;

    void paint(BattleRadar& radar, ui::RadarFieldPaint box, std::span<const uint8_t> visibility,
               uint32_t width, uint32_t height, bool space);
    // The field layer at the radar's size on screen (#2247); painted again only when that size changes.
    void paint_fields(BattleRadar& radar, ui::RadarFieldPaint box, uint32_t size);
    ui::RadarPictures pictures(const BattleRadar& radar) const {
        return {radar.painted ? &image_ : nullptr, radar.fields_size ? &fields_ : nullptr};
    }

private:
    ui::RadarImage image_, fields_;
};

}  // namespace alamo::game
#endif
