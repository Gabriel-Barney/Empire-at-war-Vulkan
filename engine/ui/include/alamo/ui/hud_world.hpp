// P2 world-space UI (legacy docs/re/UI.md §1.2-1.5): selection brackets, health / shield / power bars, control-group
// numbers and fly-text are 2D quads placed by projecting a world point through the gameplay camera, drawn in
// the HUD layers after the post chain and a depth clear, at a constant size in canvas units (they never shrink
// with distance). The selection circle is the only true 3D primitive: WorldHud only lists SelectionBlob
// records; alamo_ui_draw turns them into a terrain shadow blob (land) or a flat BlobStencilMasked quad
// instance in the Transparent bucket (space).
//
// Read-only with respect to the sim: inputs are HudUnit records copied from the render snapshot
// (hud_sim_bridge.hpp) and the synced selection; nothing here writes sim state or emits commands.
//
// [port] choices (legacy docs/re/UI.md leaves them open, §6): bracket pieces centred on the left / right edge of the object's
// projected bounding sphere (radius x GUI_Bounds_Scale, at least 6 px) at the sphere centre's height; bars
// centred above the bounds, health then shield then power, Health_Bar_Spacing (2) pixels apart; Smooth_Bar fills
// clip the full-level overlay to the fraction, otherwise overlay level round(fraction * Max_Bar_Level); bars and
// brackets shown for selected or hovered units; hostile units' brackets tinted red; control-group number at the
// health bar's centre + st_control_group Text_Offset (canvas units, +Y up: (0, -32) is below the bar, #1058); GUI_Bracket_Size -1 from CategoryMask (see
// derive_bracket_classes); fly-text rises 20 px/s for 2 s.
// Bars keep a fixed size: GameConstants Health_Bar_Scale / Land_Health_Bar_Scale / Min_Health_Bar_Scale (defaults 20, 20,
// 0) are only written by the GameConstants constructor and never read (legacy docs/re/STRATEGIC_GAPS.md §7.2 [H]), so the
// port does not parse them.
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/ui/hud_canvas.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo::objects {
class GameObjectTypes;
}

namespace alamo::ui {

class FontCache;

enum class BracketSize : uint8_t { Small = 0, Medium = 1, Large = 2 };

// Per GameObjectType HUD fields (GameObjectTypes -> build_hud_type_table, or filled by tests).
struct HudTypeInfo {
    std::string name;
    int32_t gui_bracket_size = -1;        // GUI_Bracket_Size (0 small, 1 medium, 2 large, -1 derive)
    bool hide_health_bar = false;         // GUI_Hide_Health_Bar
    float bounds_scale = 1.0f;            // GUI_Bounds_Scale
    float select_box_scale = 0.0f;        // Select_Box_Scale (> 0: selection circle)
    float select_box_z_adjust = 0.0f;     // Select_Box_Z_Adjust
    float scale = 1.0f;                   // Scale_Factor
    std::string selection_blob_material;  // Selection_Blob_Material_Name ("" = faction default)
    // #731 Highlight_Blob_Material_Name (+0x348, resolved by the type fix-up 0x377500 [H]): the always-on ring of an own
    // hero (FoC Highlight_Rebel_ / _Empire_ / _Underworld_Hero). "" = none.
    std::string highlight_blob_material;
    bool has_shields = false;             // Shield_Points > 0
    bool is_hero = false;                 // Is_Named_Hero
    bool generic_hero = false;            // Is_Generic_Hero (#1059: the land grab bar's hero test)
    bool show_hero_head = false;          // Show_Hero_Head (#1548: non-hero command ships / flagships)
    // #2282 (0x31af30 [H]): the battle's hero bar gives this hero a glow: it has an <Abilities> entry that is on by itself in
    // that mode (Combat_Automatic, or Space_Automatic / Ground_Automatic). Set for the types with a portrait there.
    bool space_glow = false, land_glow = false;
    // #1148: a member of a space squadron (GameObjectTypes::squadron_member: a fighter / bomber in a Squadron's Squadron_Units).
    // Its world unit icon stands for the squadron, above it with the squadron's bar; any other ship's icon sits on its hull.
    bool squadron_member = false;
    // [port] class for GUI_Bracket_Size -1 (legacy docs/re/UI.md §1.4 [M]; derive_bracket_classes: land Infantry -> small,
    // Structure -> large, else medium; space Fighter / Bomber (the two lowest category bits) -> small, Capital / Super / Structure -> large,
    // else medium).
    BracketSize land_class = BracketSize::Medium, space_class = BracketSize::Medium;
    std::string icon_name;                // Icon_Name (selection panel portrait)
    // #2282 the selection's cards: Is_Homogeneous (a team is one card, default Yes) and the first two Unit_Abilities_Data entries (0: none).
    bool homogeneous = true;
    uint8_t ability_slots[2] = {0, 0};
    // Radar (legacy docs/re/UI.md §1.7 per-type tags): Radar_Icon_Name (atlas texture, "" = the radar_blip dot), Radar_Icon_Size (x y in
    // the radar's logical space, -1..1 across the radar: canvas size = size x radar size / 2 [port]), Is_Visible_On_Radar /
    // Is_Visible_On_Enemy_Radar (below). mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q12): Radar_Show_Facing (default
    // Yes) turns an icon blip with the unit's yaw (radar_show_facing), Radar_Rotate_Icon turns its texture a quarter turn
    // clockwise inside the quad (radar_rotate).
    std::string radar_icon;
    Vec2f radar_icon_size{0.0f, 0.0f};
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "GameObjectType.Radar_Icon_Scale_Land family", blip builders 0x35b4d0 / 0x35c000):
    // the blip icon size multiplier in land / space mode (absent = 1). [port] applied to Radar_Icon_Name icons; the
    // vanilla 80 / 200 values sit on team / fleet containers, which the port's radar does not draw.
    float radar_scale_land = 1.0f, radar_scale_space = 1.0f;
    // mcx4 t14 (same answer, registration GameModeClass vf87 0x362580): Radar_Register_As_Foreground_Object - the blip
    // goes on the radar's foreground layer, drawn above the other blips.
    bool radar_foreground = false;
    // #726 (0x29c040 / 0x2ad280 [H]): Not_Really_Selectable - the player cannot select it and it has no cursor action
    // (vanilla: Proximity_Mine, Eclipse_Super_Star_Destroyer).
    bool not_really_selectable = false;
    // #726 (blip builder 0x35b4d0 [H]): Radar_Clip_To_Visible_Region - the blip is clamped into the radar region shrunk by
    // 400 world units instead of dropped when the object sits outside it (the off-map Death_Star_Planet_Destruction).
    bool radar_clip = false;
    bool radar_show_facing = true, radar_rotate = false;  // Radar_Show_Facing / Radar_Rotate_Icon
    // #1238 (blip builder 0x35b4d0 [H]): Radar_Range_Icon_Name, a translucent disc of a range over the blip. A BASE_SHIELD
    // type's range is Base_Shield_Radius while its shield is on (HudUnit::shield_on), drawn only with a range icon; else a
    // REINFORCEMENT_POINT type's is Reinforcement_Enabling_Radius while active (radar_range_radius). radar_model_blip: the type
    // has SPACE_OBSTACLE, retail's model-box blip [M], which also gets the range when the type has no Radar_Icon_Name.
    std::string radar_range_icon;
    float base_shield_range = 0.0f, reinforce_range = 0.0f;
    bool radar_model_blip = false;
    // #1021 (GameObjectType ctor 0x367250 -> 0x367100 [H]): build_hud_type_table reads an absent Is_Visible_On_Radar as No and
    // an absent Is_Visible_On_Enemy_Radar as Yes (the struct default stays true for hand-built test types).
    bool visible_on_radar = true, visible_on_enemy_radar = true;
    // #1021 (blip filter 0x35b4d0 [H]): an Is_Asteroid_Field / Is_Ion_Storm / Is_Nebula type has no blip (the radar paints
    // those fields as discs instead).
    bool radar_field = false;
    // q6 t19 (OBJECT_SCRIPTS §10.3, radar filter 0x35b4d0): Visible_On_Radar_When_Fogged - a Lua-hidden unit keeps its blip.
    bool visible_on_radar_when_fogged = false;
};
BracketSize bracket_size(const HudTypeInfo& t, bool land);

// Default class of a type whose GUI_Bracket_Size is -1, from its CategoryMask tokens (GameObjectCategoryType names,
// legacy docs/re/OBJECT_TYPES.md §9.1.1: Fighter Bomber Transport Corvette Frigate Capital Super Infantry Vehicle Air Structure Wall ...).
// legacy docs/re/UI.md §1.4 only says the original switches on the category (switch [H], category meaning [M]); this is the rule the
// shipped GUI_Bracket_Size values agree with (legacy docs/re/UI.md §1.4 "P2 data check"): explicit Corvette / Vehicle 1, Capital 2,
// Structure mostly 2, Infantry mostly 0; Transport and Wall are nearly always explicit 0 (36 of 39, 16 of 21), so the
// default rarely matters for them. Tokens match case-insensitively.
struct BracketClasses {
    BracketSize land = BracketSize::Medium, space = BracketSize::Medium;
};
BracketClasses derive_bracket_classes(std::span<const std::string_view> category_tokens);
// One entry per TypeIndex.
std::vector<HudTypeInfo> build_hud_type_table(const objects::GameObjectTypes& types);

// A unit as the HUD sees it this frame (copied from the snapshot; ascending id).
struct HudUnit {
    uint32_t id = 0;
    uint32_t type = 0;  // TypeIndex into the HudTypeInfo table
    int32_t owner = -1;
    Vec3 position{};
    float radius = 0.0f;    // world bounding radius (model sphere x scale); <= 0: 10 [port]
    float health = 1.0f;    // fraction
    float shield = -1.0f;   // fraction, < 0 = no shield bar
    float power = -1.0f;    // fraction, < 0 = no power bar
    int8_t control_group = -1;  // 0..9, -1 none
    bool selected = false, hovered = false;
    // [port: Gabriel, original screenshots] world unit icon: the type's Icon_Name in a square frame (own units gold,
    // hostile blue) above the unit with a thin health bar under it, drawn whether selected or not. The original shows one
    // per fighter / bomber squadron; the host flags one member per squadron (assign_unit_icons), which also gives the
    // marker's anchor and bar: the squadron's centre and its live members' mean health (icon_anchored false: the unit's own).
    bool unit_icon = false;
    bool icon_anchored = false;
    bool icon_fogged = false;  // no member of the squadron is seen: the marker of another player's is not drawn (0x311ab0 [H])
    Vec3 icon_anchor{};
    float icon_health = 1.0f;
    Rgba8 team_color{255, 255, 255, 255};  // the owner's colour (radar blips, unit icons)
    float yaw_deg = 0.0f;  // the facing's angle from world +X, counter-clockwise, degrees (radar icon turn)
    // R5 sensor jamming (ABILITY_VISUALS 3, radar filter 0x35b4d0): Is_Jammed this tick. The radar drops the blip of a unit that is
    // hostile to the local player and jammed; the owner's and allies' radar still shows it.
    bool jammed = false;
    // R5 stealth (ABILITY_VISUALS 1.4, same filter): the object is Is_Stealthed and hostile to the local player. The radar drops
    // its blip; the world HUD hides its health bars and the hard-point reticles skip it (filter_hardpoints).
    bool stealthed = false;
    // q6 t19 (OBJECT_SCRIPTS §10.3, same filter): Lua Hide(true) (render::SnapshotObject::script_hidden). The radar drops
    // its blip for every viewer unless the type has Visible_On_Radar_When_Fogged.
    bool script_hidden = false;
    // map1 t01 (radar filter 0x35b4d0): hidden from the local player by the fog (render::kSnapFogHidden: HIDE_WHEN_FOGGED
    // not visible, or a hostile Is_Stealthed object). The radar drops its blip unless Visible_On_Radar_When_Fogged; the
    // world HUD drops its status record (0x31de70 [H]).
    bool fog_hidden = false;
    // #1069 (same filter: retail tests the render object's hidden flag, 0x264cb0 [H]): the renderer keeps this fog-hidden
    // object drawn as a fog ghost (Initial_State_ / Last_State_Visible_Under_FOW; render::SimInstanceBuilder::has_ghost).
    // Its blip stays [M].
    bool fog_ghost = false;
    // map1 t01 (same filter, obj +0x3A7): inside a garrison / transport (render::kSnapContained). No blip, whoever owns it.
    bool contained = false;
    // #1069 (0x35b4d0 [H]): an In_Background object (render::kSnapBackground): its radar icon stays white.
    bool background = false;
    // #1238: a BASE_SHIELD object whose shield is on (sim::BattleReadView::base_shield_on); its radar range disc shows.
    bool shield_on = false;
    // #1081 (the selection add 0x2bd360 [H] selects a member as its TEAM container): the team container this unit is a
    // member of (id, 0 for none; type; position). The container has no model, so it is no HudUnit of its own; a selected
    // member's selection blob is the container's when the container's type has Select_Box_Scale (one blob per squad).
    uint32_t team = 0;
    uint32_t team_type = 0;
    Vec3 team_position{};
    // [port: Gabriel 2026-12-04] #157 (docs/DECISIONS.md "Fleet and ship names"): the local player's own name for the
    // galactic unit this object came from ("" = none; host feed for selected own units). A named unit gets its own
    // selection portrait, whose tooltip is the name.
    std::u32string name;
    // #475 (TACTICAL_COMMANDBAR_COMPONENTS.md "Overhead status record", 0x31de70 [H]; sim TacticalBattle::unit_hud_status):
    // the status icons of a selected / hovered unit. `bribed`: converted by a Tactical_Bribe (obj +0x3cc); `bomb`: a remote
    // bomb is stuck to it (obj +0x328 > 0); `garrison_flag`: a spawned / skirmish start-force unit (obj +0x3a2 & 2);
    // `garrison_slots` / `garrison_used`: Num_Garrison_Slots of a garrison holder and the slots its occupants take.
    bool bribed = false, bomb = false, garrison_flag = false;
    uint8_t garrison_slots = 0, garrison_used = 0;
    // #476 (same record, st_ability_icon, 0x2e7fd0 [H]): the icon of the unit's ability in slot 0 / 1 when that ability is
    // active ("" = none or not active): its Alternate_Icon_Name, else the per-type default (ui::ability_icon).
    std::string ability_icon[2];
    // #296 lt_weather_icon (0x2f9950 / 0x31de70 [H]): the weather texture while the unit's weather modifiers are below the
    // GameConstants thresholds ("" = none): "i_pa" + the current WeatherModifiers Icon_Name less its first 14 characters.
    std::string weather_icon;
    // #296 surface_mod_icon (0x31de70 [H]): the Status_Icon_Name of the SurfaceFX surface the unit stands on ("" = none),
    // drawn left of the health bar.
    std::string surface_icon;
    // #1121 (the record anchor 0x2e7fd0 [H]): the drawn model's box in the world: its centre and its three half axes (the
    // box's local X / Y / Z half extents through the object's transform x Scale_Factor). has_box false: no model loaded (the
    // record then stacks above the bounding sphere [port]).
    bool has_box = false;
    Vec3 box_center{};
    Vec3 box_axes[3]{};
};

// #296 lt_weather_icon (0x2f9950 gate, texture 0x31de70 [H]): the texture for a unit whose weather accuracy or sight
// modifier is below its GameConstants threshold, "" otherwise. `icon_name` = the current WeatherModifiers Icon_Name (""
// without weather): "i_pa" (0x85d670) + the name less its first 14 characters (i_encyclopedia_weather_rain.tga ->
// i_pa_weather_rain.tga).
std::string weather_status_icon(std::string_view icon_name, float accuracy, float sight, float min_accuracy, float min_sight);

// One live unit and the unit standing for its squadron / company (itself when alone): TacticalBattle::icon_links.
struct UnitIconLink {
    uint32_t unit = 0, squad = 0;
};
// QA U7: one marker per squadron. Clears every unit_icon, then flags the first listed member of each `squad` present in
// `units`, anchored at the centre of its members present in `units` with their mean health. Units without a link get none.
void assign_unit_icons(std::span<HudUnit> units, std::span<const UnitIconLink> links);
// #1059 (0x3120c0 / 0x312b90 [H]): in land, retail's only world icon with a type picture is the grab bar of a hero
// (Is_Named_Hero / Is_Generic_Hero: HudTypeInfo::is_hero / generic_hero) inside a transport or garrison. An ordinary unit or squad, or
// a hero standing in the open, gets no unit icon, selected or not. Space keeps the host's squadron markers.
bool land_unit_icon(const HudUnit& u, const HudTypeInfo& t);
// #1548: in space, only fighter/bomber squadrons (squadron_member) and command/hero ships (Is_Named_Hero /
// Is_Generic_Hero / Show_Hero_Head) get a battlefield portrait icon. Ordinary ships get none, selected or not.
bool space_unit_icon(const HudTypeInfo& t);

struct SelectionBlob {
    uint32_t id = 0;
    Vec3 center{};
    float radius = 0.0f;   // blob half-size (selection_blob_radius)
    bool land = false;     // land: terrain shadow blob; space: flat blob
    std::string material;  // ShadowBlobMaterials.xml name
    float alpha = 1.0f;    // [port] fade (Instance LIGHT_SCALE.w); < 1 for the fleet group move preview (#179)
    // #731 the owner faction's Selection_Blob_RGBA (0x3c1f90 / 0x3c19c0 [H]: copied to the land ground blob's colour,
    // +0xb8, and the space blob's, +0x11c). Land: terrain::ShadowBlob::color (the 0x12ff60 vertex rules). Space: carried,
    // not drawn [L: how the space blob uses +0x11c is not read].
    Rgba8 color{255, 255, 255, 255};
    bool highlight = false;  // #731: an own hero's Highlight_Blob_Material_Name ring, not a selection circle
};
// Half-size of a type's selection circle. s = Select_Box_Scale x Scale_Factor (0x3c2710 [H]: nothing else multiplies it).
// Land: the terrain shadow blob is s wide (0x12f570 [H]: the quad's axes are scaled by s and centred, pos +- s/2), so the
// half-size is s / 2 (#1019). Space: the same (#1121: 0x3c2710 sizes the Space_Selection_Blob through 0x13a460, which
// scales and centres the unit quad as 0x12f570 does [H]).
float selection_blob_radius(const HudTypeInfo& t, bool land);

// #731 the land reinforcement-point region rings (ReinforcementPointBehavior vf6 0x53d860 [H], docs/re/REINFORCE_REGION.md):
// a point whose type has Reinforcement_Region_Blob_Name is shown while it is allied to the local player (0x39a230) and
// either the reinforcement list i_main_reinforce is open (0x2f9c30) or the local player is placing a reinforcement (the
// held object 0x3400b0, [M]). On show: a ground blob of that material at the object, 2 x Reinforcement_Enabling_Radius
// wide, white (0x38cd10), and a Continuous_Smooth_Pulse light effect (0x3a8bd0 mode 5) of colour 2, 2, 2 lasting 3 s
// (0x140a436b8 / 0x40400000). On hide: the effect is cleared (mode 0) and the blob freed (0x3a5630). Land only.
struct ReinforceRegionPoint {
    uint32_t id = 0;
    Vec3 position{};
    std::string material;  // Reinforcement_Region_Blob_Name ("" = none: never shown)
    float radius = 0.0f;   // Reinforcement_Enabling_Radius
    bool allied = false;   // allied to (or owned by) the local player
};
struct ReinforceRegionStep {
    std::vector<SelectionBlob> blobs;       // the shown points' rings (land ground blobs)
    std::vector<uint32_t> start, stop;      // points whose light effect starts / is cleared this frame
};
inline constexpr float kReinforceRegionPulseColor = 2.0f;     // DAT_140a436b8 (2, 2, 2, 0) [H]
inline constexpr float kReinforceRegionPulseSeconds = 3.0f;   // 0x40400000 [H]
class ReinforceRegions {
public:
    // One frame: `points` this frame's live points (any order). Not land: nothing shown, every shown point stops.
    ReinforceRegionStep update(std::span<const ReinforceRegionPoint> points, bool land, bool list_open, bool placing);
    void clear() { shown_.clear(); }

private:
    std::vector<uint32_t> shown_;  // ascending
};

struct WorldHudContext {
    const HudCanvas* canvas = nullptr;
    View view;              // gameplay camera of the current mode (picking.hpp make_view)
    bool land = false;
    int32_t local_player = 0;
    std::function<bool(int32_t owner)> hostile;          // default: owner >= 0 && owner != local_player
    // Faction default selection material (Faction XML Land_ / Space_Mode_Selection_Blob_Material_Name; heroes
    // Selection_<faction>_Hero) for an owner. Null [port]: no material name (no built-in faction name; the
    // land blob then takes the material table's first entry, the space blob model does not read it). `garrison`: the
    // selected object (a squad: its member) has the spawned / start-force flag (obj +0x3a2 & 0x12, 0x3c1f90 [H]); on land
    // retail then takes the faction's Land_Mode_Garrison_Selection_Blob_Material_Name (0x33e4d0 [H], #1081); space
    // ignores it (0x33e6f0).
    std::function<std::string(int32_t owner, bool land, bool hero, bool garrison)> selection_material;
    // #731 the owner faction's Selection_Blob_RGBA (0x3c1f90 / 0x3c19c0 [H]; retail takes the player colour instead in a
    // network game only). Null or an unknown owner: white [port].
    std::function<Rgba8(int32_t owner)> selection_color;
    bool interface_hidden = false;  // byte 0x140b3069b: nothing world-anchored is drawn
    bool overview = false;          // an overview level of the camera (HUD +0x26a0 > 0): only the screen HUD is hidden
    bool targeting_active = false;  // modal targeting controller: selection circles hidden
    bool cinematic = false;         // cinematic flag: selection circles hidden
    float health_bar_spacing_px = 2.0f;  // GameConstants Health_Bar_Spacing
    // #1057 GameConstants Team_Healthbar_Offset (0x2e7fd0 [H]): a team container's status record sits this far x the
    // container type's GUI_Bounds_Scale up the camera from the container (world units).
    float team_healthbar_offset = 20.0f;
    std::optional<Vec2f> icon_cursor;  // canvas position over a squadron portrait, separate from world picking
    // [port] unit icons (HudUnit::unit_icon): frame side in canvas units, fallback colours. #1148 (retail captures
    // retail-422-space-squad-icons-bars-zoom / -fighters-selected-zoom / -byss-enemy-hover-zoom [M]): an own or allied unit's
    // frame is blue, a hostile one's red, and a selected unit's gold.
    float unit_icon_size = 20.0f;
    Rgba8 unit_icon_own{60, 140, 255, 255}, unit_icon_hostile{230, 40, 30, 255}, unit_icon_selected{255, 212, 33, 255};
};

struct FlyText {
    Vec3 anchor{};
    std::u32string text;
    Rgba8 color{255, 255, 0, 255};  // generic_flytext Text_Color
    Vec2f offset_px{};              // pixel offset from the projected anchor (+Y down)
    float age = 0.0f, lifetime = 2.0f;
    float rise_px_per_s = 20.0f;
};
class FlyTextList {
public:
    void add(FlyText t) { items_.push_back(std::move(t)); }
    void update(float dt);  // ages entries, drops expired ones (order kept)
    std::span<const FlyText> items() const { return items_; }
    void clear() { items_.clear(); }

private:
    std::vector<FlyText> items_;
};

// Projected screen bounds of a unit (pixels, +Y down).
struct UnitScreenBounds {
    bool visible = false;
    float cx = 0, cy = 0, radius_px = 0;
};
UnitScreenBounds unit_screen_bounds(const View& v, const HudUnit& u, const HudTypeInfo& t);
// #1121 (0x2e7fd0 [H]): the overhead record's anchor for a unit with a model box (HudUnit::has_box): the box's world centre
// + camera-up x lift x GUI_Bounds_Scale, lift = the box's largest extent along camera-up when GUI_Bounds_Scale is 1, else
// its half-diagonal. The bars are centred there (cx, cy, radius_px 0); visible only when the point is on screen, as
// retail hides the whole record otherwise. False without a box.
bool record_anchor(const View& v, const HudUnit& u, const HudTypeInfo& t, UnitScreenBounds& out);
// Where a unit's world icon sits (canvas units, its centre): a squadron member's centred above the unit's (or, icon_anchored,
// the squadron's) screen bounds, clear of the health bars; #1825: any other unit's 0.048 of the screen's height below its
// position (0x3120c0 [H]). False when off screen; a unit without an icon gets the place an icon would have.
bool unit_icon_centre(const WorldHudContext& ctx, const HudCanvas& cv, const HudUnit& u, const HudTypeInfo& t, float size, Vec2f& centre);

// Hover pick for world tooltips / the encyclopedia pop-up and the hard-point reticles (playtest: "tooltip picking by
// bounding sphere"): the unit whose bounding sphere (HudUnit::position, radius; <= 0: 10 [port] as the brackets) the
// pixel's ray enters first, ties by id (pick_spheres). Units with owner < 0 are skipped when `skip_neutral`. Returns the
// index into `units`.
std::optional<size_t> pick_hud_unit(std::span<const HudUnit> units, const View& view, int32_t px, int32_t py,
                                    bool skip_neutral = false);

struct WorldHudStats {
    uint32_t unit_icons = 0, brackets = 0, bars = 0, group_numbers = 0, flytexts = 0, offscreen = 0, blobs = 0;
    uint32_t team_records = 0;  // #1057: land squads' records (one per TEAM container)
    uint32_t box_records = 0;   // #1121: records on a model box's anchor (record_anchor)
    uint32_t status_icons = 0;  // #475: bribed / remote bomb / garrison flag / garrison slot quads
    uint32_t ability_icons = 0;  // #476: st_ability_icon quads
    uint32_t weather_icons = 0;  // #296: lt_weather_icon quads
    uint32_t highlight_blobs = 0;  // #731: own heroes' Highlight_Blob_Material_Name rings
};

class WorldHud {
public:
    // Resolves the st_* / generic_flytext components (missing ones draw with [port] fallbacks).
    void bind(const ComponentTable& table);
    // Appends this frame's world-anchored quads / text to `dl` and lists the selection circles.
    void build(const WorldHudContext& ctx, std::span<const HudUnit> units, std::span<const HudTypeInfo> types,
               const TextureAtlas& atlas, FontCache& fonts, HudDrawList& dl, std::vector<SelectionBlob>* blobs,
               const FlyTextList* flytext = nullptr);
    const WorldHudStats& stats() const { return stats_; }

private:
    // The health bar as drawn: centre and size in pixels (+Y down); `valid` false when no health bar was drawn. Also `top`:
    // the pixel y of the top edge of the whole bar stack (health, shield, power), for the ability icon above it.
    struct BarBox {
        bool valid = false;
        float cx = 0, cy = 0, w = 0, h = 0;
        float top = 0;
    };
    // `centred` (#1057, a team record): the health bar is centred on (b.cx, b.cy) instead of stacking up from the bounds.
    BarBox bars(const WorldHudContext& ctx, const HudUnit& u, BracketSize sz, const UnitScreenBounds& b,
                const TextureAtlas& atlas, HudDrawList& dl, bool centred = false);
    void group_number(const CommandBarComponent* c, int8_t group, Vec2f anchor, const HudCanvas& cv, FontCache& fonts, HudDrawList& dl);
    // #1057: the overhead status record (bars, status / ability / weather icons, control-group number) of `u` at `b`.
    void status_record(const WorldHudContext& ctx, const HudUnit& u, const HudTypeInfo& t, const UnitScreenBounds& b, bool centred,
                       bool hostile, bool stealth_hidden, const TextureAtlas& atlas, FontCache& fonts, HudDrawList& dl);
    void status_icons(const HudUnit& u, bool allied, const BarBox& bar, const HudCanvas& cv, const TextureAtlas& atlas,
                      HudDrawList& dl);
    void ability_icons(const HudUnit& u, bool allied, const BarBox& bar, const HudCanvas& cv, const TextureAtlas& atlas,
                       HudDrawList& dl);
    const ComponentTable* table_ = nullptr;
    int32_t bracket_[3] = {-1, -1, -1}, health_[3] = {-1, -1, -1}, shield_[3] = {-1, -1, -1};
    int32_t power_ = -1, group_ = -1, flytext_ = -1;
    int32_t bribed_ = -1, bomb_ = -1, garrison_flag_ = -1, garrison_slot_ = -1;  // #475
    int32_t grab_bar_ = -1;
    int32_t ability_icon_ = -1;  // #476 st_ability_icon
    int32_t weather_icon_ = -1;  // #296 lt_weather_icon
    int32_t surface_icon_ = -1;  // #296 surface_mod_icon
    WorldHudStats stats_;
};

}  // namespace alamo::ui
