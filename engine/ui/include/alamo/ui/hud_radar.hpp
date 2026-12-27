// P2 stage 2: the tactical radar / minimap (legacy docs/re/UI.md §1.7, RadarMap.xml).
//   * RadarSettings: RadarMap.xml - map events (Event_Model_Name / _Scale / _Duration / Single_Instance /
//     Persistent), space / land backdrop textures, FOW colours (space 25,66,120,100; land 10,10,10,100) and the
//     per-biome passability colours (Default first, then e.g. Temperate);
//   * RadarImage: the dynamic radar picture (HUD texture page kHudPageRadar): a terrain background (host
//     RGBA, or passability classes coloured with the biome palette) with the fog-of-war mask composited over
//     it: out = lerp(background, FOW colour, FOW alpha x (1 - visibility / 255)) per pixel (visibility grid from
//     the host, nearest sample) [port compositing rule]; regenerated only when its inputs change (generation);
//   * RadarEvents: pings (Default_Click on move orders, Default_Unit_Die, Default_Control_Point_Transition, ...) with the
//     event's duration; [port] drawn as an expanding, fading ring of radar-focus quads (the original draws the
//     I_minimap_*.alo event models through an ortho camera - the ring is the stand-in until P4 loads them);
//   * RadarView: map box <-> radar rectangle mapping (world +X right, +Y up on the radar), the camera footprint
//     outline, and click handling: left press / drag on the radar = camera jump request (world x, y), right click
//     = move order for the selection at that point (MoveToPosition, [port]) + a Default_Click ping.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo {
class FileProvider;
}

namespace alamo::ui {

struct RadarEventType {
    std::string name, model;
    float scale = 0.001f;
    float duration = 1.0f;  // seconds (<= 0 with persistent: until removed)
    bool single_instance = false, persistent = false;
};

// Passability classes in RadarMap.xml colour-name order.
enum class Passability : uint8_t { Steep = 0, Water, Wall, Obstacle, Clear, Impassable, InfantryOnly, Count };
inline constexpr size_t kPassabilityCount = static_cast<size_t>(Passability::Count);
using PassabilityPalette = std::array<Rgba8, kPassabilityCount>;

struct RadarSettings {
    std::map<std::string, RadarEventType> events;  // by upper-case name
    std::string space_backdrop = "i_radar_map_grid.tga", land_backdrop = "i_radar_map_grid.tga";
    Rgba8 space_fow{25, 66, 120, 100}, land_fow{10, 10, 10, 100};
    Rgba8 space_asteroid{103, 130, 139, 127}, space_asteroid_border{174, 171, 200, 127};
    // #1069 (the radar base layer R+0xc8, 0x2696f0 [H]; its use in space [M]): with no terrain every texel is the terrain
    // category colour <Color name="space"> (FoC 12, 30, 51, 255, opaque); the fog is laid over it.
    Rgba8 space_fill{12, 30, 51, 255};
    std::map<std::string, PassabilityPalette> palettes;  // by upper-case biome name ("DEFAULT", "TEMPERATE", ...)
    // #727 Use_Event_System (docs/re/RADAR_BLIPS_AND_BOX.md "Use_Event_System"): false = RadarEvents::add places no
    // event. The constructor sets it (0x355650 [H]); FoC Yes.
    bool use_event_system = true;
    // #1252 Land_ / Space_Is_Guide_Rectangle (camera box 0x358ea0, RadarMapSettings +0x130 / +0xc0 [H]): the radar camera box
    // is the axis-aligned bounding rectangle of the ground footprint instead of the footprint itself. FoC No / No.
    bool land_guide_rectangle = false, space_guide_rectangle = false;

    bool parse(const data::XmlNode& root);
    bool load(const FileProvider& files, std::string* error = nullptr);  // Data\XML\RadarMap.xml
    const RadarEventType* event(std::string_view name) const;
    // Biome palette (missing colours / biomes fall back to Default, then to a grey ramp).
    PassabilityPalette palette(std::string_view biome) const;
};

// Space asteroid fields on the radar (RadarMap.xml Space_Asteroid_Field_Color / _Border_Color, legacy docs/re/UI.md §1.7): discs in
// world units; the host lists the map's fields. #1021 (0x268fb0 [H]): retail paints them into their own layer, drawn after
// the fog (the fog never covers a field) - see radar_field_layer.
// #1069 (0x268fb0 / FUN_1407d5cc0 [H math; the box source M]): retail's field is an axis-aligned ellipse at the object's
// position with semi-axes (rx, ry) = 0.5 x the model box's half extents (game::radar_asteroid_fields). Without them (rx
// or ry <= 0) a disc of `radius`.
struct RadarField {
    float x = 0, y = 0, radius = 0;
    float rx = 0, ry = 0;
};
struct RadarFieldPaint {
    std::span<const RadarField> fields;
    float min_x = -5000, min_y = -5000, max_x = 5000, max_y = 5000;  // the radar's world box (RadarView)
    Rgba8 fill{103, 130, 139, 127}, border{174, 171, 200, 127};
    // #320: the fog grid's world box when it differs from the radar rect (land: the playable box inside the square rect);
    // the fog is then sampled by world position and pixels outside the box get none. Unset: the grid spans the image.
    bool fog_box = false;
    float fog_min_x = 0, fog_min_y = 0, fog_max_x = 0, fog_max_y = 0;
};

// #1021 (0x268fb0 [H]): the field layer, `size` x `size` straight-alpha RGBA in RadarImage's world convention before its
// flip (row 0 = min y). Fill mask A = texel centres inside a disc; border mask B = A's edges (0x7d4880: a change of more
// than 85 from the left or up neighbour, OR'd with the same on A flipped vertically); both blurred with the 3 x 3
// [1 2 1] kernel (0x7d4d20) into f and b; per texel: neither = transparent, f only = fill colour with alpha fill.a f / 255,
// b only = border colour with alpha border.a b / 255, both = lerp(border, fill, f / 255) on every channel. So a field is a
// translucent disc with a soft, lighter 1 - 2 texel fringe. `size` is the radar's size in screen pixels, as in retail
// (0x358cd0 [H]: ceil(screen size x the rect's share of it), #2247): on a coarser grid the fringes close the gaps between fields.
std::vector<uint8_t> radar_field_layer(const RadarFieldPaint& fields, uint32_t size);

// The radar's dynamic pictures, bottom to top; each on its own page, null = not drawn.
struct RadarPictures {
    const class RadarImage* map = nullptr;     // kHudPageRadar: terrain and fog of war
    const class RadarImage* fields = nullptr;  // kHudPageRadarFields: the field layer
};

class RadarImage {
public:
    // Background: `terrain_rgba` (w x h x 4, any size: sampled nearest; row 0 = the map's min y (south) edge) or empty
    // (transparent - space). Fog: `visibility` fw x fh bytes (0 = fogged .. 255 = visible), empty = no fog, in the
    // terrain::FowGrid order (FogRenderer::processed): row 0 = the max y (north) edge (#1143). Column 0 = min x in both.
    // Output `size` x `size`, row 0 = north (texture top).
    // `fields`: the field layer (radar_field_layer), composited over the background and the fog.
    void build(uint32_t size, std::span<const uint8_t> terrain_rgba, uint32_t tw, uint32_t th,
               std::span<const uint8_t> visibility, uint32_t fw, uint32_t fh, Rgba8 fow_color,
               const RadarFieldPaint& fields = {});
    uint32_t width() const { return w_; }
    uint32_t height() const { return h_; }
    std::span<const uint8_t> rgba() const { return px_; }
    uint64_t generation() const { return generation_; }
    bool empty() const { return px_.empty(); }

private:
    std::vector<uint8_t> px_;
    uint32_t w_ = 0, h_ = 0;
    uint64_t generation_ = 0;
};
// Passability classes (w x h, values Passability) -> RGBA with a palette.
std::vector<uint8_t> passability_rgba(std::span<const uint8_t> classes, const PassabilityPalette& palette);

// map1 t02 (legacy docs/re/MAP1_RADAR_TERRAIN_RE.md): the land radar's terrain picture.
// RadarMap.xml block of a map's environment index (.ted map info mini 0x06, MapInfo::counts[4]): 0..7 = TEMPERATE, ARCTIC,
// DESERT, FOREST, SWAMP, VOLCANIC, URBAN, SPACE; any other value: "" (no block: no picture) [H].
std::string_view radar_biome(uint32_t index);
// One cell's class from its effective CellPassabilityType bits (.ted 0x10A: Clear 0x1, Steep 0x2, Obstacle 0x4, RebelWall 0x8,
// EmpireWall 0x10, Water 0x20, Shield 0x40, InfantryOnly 0x80, Impassable 0x100) [H]: water first (the Water bit, or the water
// surface at or above the terrain there), then Steep > Obstacle > InfantryOnly > Impassable > either wall > Clear (Shield alone
// and an empty cell are Clear). No height shading; the alpha is the colour's.
Passability radar_cell_class(uint32_t bits, bool water_surface);
struct RadarTerrainSource {
    // Per-cell EFFECTIVE bits, row-major (y * gw + x); cell index = (coord + 10) / 20 [H]: the static map bits OR the
    // footprints of the objects on the cell, Obstacle on the cells outside the playable box (#69 t04: the battle's
    // tactical::movement::PassabilityGrid::effective_values, whose box test is the cell centre [M]; game::radar_land_terrain).
    std::span<const uint32_t> cells;
    uint32_t gw = 0, gh = 0;
    float cell = 20.0f;
    std::function<bool(float, float)> water;  // water surface at or above the terrain at (x, y); null = no water
    // #320 (docs/re/RADAR_BLIPS_AND_BOX.md, 0x359bc1 [H]): the land camera box (the playable box, .ted 0x103 05 / 06): a texel
    // whose unclamped world point is outside it is opaque black. Without a box nothing is black.
    bool has_box = false;
    float box_cx = 0, box_cy = 0, box_hx = 0, box_hy = 0;
};
// #320 (0x35f140 [H]): with the land camera box, the radar's world rect is the square about the box's centre with the half
// side max(half width, half height); on a non-square map the strips beside the box are black.
RadarFieldPaint radar_square_box(float min_x, float min_y, float max_x, float max_y);
// `size` x `size` RGBA over the world box [min, max], RadarImage's terrain convention (row 0 = min y, column 0 = min x).
// Retail's texel (x, t) samples world (min_x + w x / W, max_y - h t / H) with t = 0 the max-Y row [H]; in RadarImage rows
// row r = H - 1 - t samples min_y + h (r + 1) / H. The point is clamped into [min + 0.001, max - 10 - 0.001]; a texel whose
// cell is outside the grid is transparent [H]; then, with `src.has_box`, a texel outside the box is opaque black [H] (#320).
std::vector<uint8_t> radar_terrain_rgba(const RadarTerrainSource& src, const PassabilityPalette& palette, uint32_t size, float min_x,
                                        float min_y, float max_x, float max_y);

struct RadarEvent {
    std::string type;  // RadarEventType name
    float x = 0, y = 0;
    float age = 0, duration = 1.0f;
    bool persistent = false;
    bool marker = false;  // a story blip (RadarEvents::set_marker): `type` is the Lua blip name
    uint32_t id = 0;
    // #320 (docs/re/RADAR_BLIPS_AND_BOX.md, 0x315c40 [H]): a story blip's pulse, 0..255, ping-ponging at 1024 per second
    // from 255 falling. The radar_blip art (i_radar_focus.tga) draws with alpha = pulse and scale = pulse / 512 + 0.5.
    float pulse = 255.0f;
    bool rising = false;
};
class RadarEvents {
public:
    // Adds an event of a RadarMap.xml type (unknown types: 1 s); single-instance types replace their previous
    // ping. Returns its id, or 0 (no event) when the settings' use_event_system is off (0x355e00 [H]).
    uint32_t add(const RadarSettings& s, std::string_view type, float x, float y);
    void remove(uint32_t id);
    // Lua Add_Radar_Blip(object, name) / Remove_Radar_Blip(name) (legacy docs/re/UI.md §1.7; #320: the radar_blip component's
    // pulsing i_radar_focus.tga): a persistent named marker that follows the object. [port] Upsert by case-insensitive name
    // (retail appends a record per Add); the age and pulse are kept on a move.
    uint32_t set_marker(std::string_view name, float x, float y);
    bool remove_marker(std::string_view name);
    // #479 (docs/re/RADAR_BLIPS_AND_BOX.md §3, 0x2de700 [H]): the base-under-attack ping - the story blips' pulsing radar_blip,
    // fixed at (x, y) for `seconds`, unnamed (not in marker_names, not reachable by name).
    uint32_t ping(float x, float y, float seconds);
    std::vector<std::string> marker_names() const;
    void update(float dt);
    std::span<const RadarEvent> items() const { return items_; }
    void clear() { items_.clear(); }

private:
    std::vector<RadarEvent> items_;
    uint32_t next_ = 1;
};

// Radar rectangle on the canvas <-> the map's world box.
struct RadarView {
    Vec2f center{}, size{171, 175};  // canvas units
    uint32_t pixels = 0;             // the longer side on screen; 0 before the radar was first laid out
    float min_x = -5000, min_y = -5000, max_x = 5000, max_y = 5000;
    bool valid() const { return max_x > min_x && max_y > min_y && size.x > 0 && size.y > 0; }
    Vec2f to_canvas(float wx, float wy) const;
    bool inside(Vec2f canvas_point) const;
    // Canvas point -> world (x, y); clamped to the map box.
    Vec2f to_world(Vec2f canvas_point) const;
};
// World ground footprint of the camera (the four screen corners projected on the plane z = ground_z; corners
// whose ray misses the plane are pushed to the far clip). Order: top-left, top-right, bottom-right, bottom-left.
std::array<Vec2f, 4> camera_footprint(const View& view, float ground_z);

// [port] Horizon-clipped radar footprint with consistent CCW winding across shallow, rolled, and inverted views.
// When no usable ground quad exists (e.g. looking upward in space), has_polygon is false and pivot + heading
// provide a small heading indicator at the camera pivot.
struct RadarFootprint {
    bool has_polygon = false;
    std::array<Vec2f, 5> verts{};
    uint32_t count = 0;
    Vec2f pivot{};
    Vec2f heading{0.0f, 1.0f};
};
RadarFootprint tactical_radar_footprint(const View& view, float ground_z, Vec3 pivot_world, float max_extent = 0.0f);
// #1252 the guide rectangle (0x358ea0 asm 0x35925c-0x3592f9 [H]): a footprint polygon becomes its axis-aligned bounding
// rectangle, (min x, min y), (max x, min y), (max x, max y), (min x, max y) (counter-clockwise, as the footprint). No
// polygon: unchanged.
void radar_guide_rectangle(RadarFootprint& fp);

}  // namespace alamo::ui
