#include "alamo/ui/hud_radar.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "alamo/core/ascii.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"

namespace alamo::ui {

namespace {

// Trimmed (data::trim), then ASCII upper case.
std::string upper(std::string_view s) { return ascii_upper(data::trim(s)); }

Rgba8 color(std::string_view text, Rgba8 fallback) {
    float v[4] = {static_cast<float>(fallback.r), static_cast<float>(fallback.g), static_cast<float>(fallback.b),
                  static_cast<float>(fallback.a)};
    std::string t(text);
    std::replace(t.begin(), t.end(), ',', ' ');
    if (data::parse_floats(t, v, 4) < 3) return fallback;
    auto c = [](float f) { return static_cast<uint8_t>(std::lround(std::clamp(f, 0.0f, 255.0f))); };
    return {c(v[0]), c(v[1]), c(v[2]), c(v[3])};
}

constexpr const char* kPassNames[kPassabilityCount] = {"PASSABILITY_STEEP",    "PASSABILITY_WATER",
                                                       "PASSABILITY_WALL",     "PASSABILITY_OBSTACLE",
                                                       "PASSABILITY_CLEAR",    "PASSABILITY_IMPASSABLE",
                                                       "PASSABILITY_INFANTRYONLY"};

}  // namespace

// modc t30 (docs/re/xml_field_tables.md, "Elements read outside the descriptor tables", loader 0x359390 / walker 0x3572c0):
// the original walks the whole file. It checks no element path (the root and the RadarMapEvents / RadarMapSettings
// containers are not compared), descends into every child, and at any depth treats Passability_Color_Settings, Color and
// Radar_Map_Event specially; every other element with text is a RadarMapClass table field. Two pieces of state carry from
// one element to the next: the selected passability block and the current radar event, whose Event_* values pass
// through one scratch record that is never reset, so a field one event leaves out keeps the previous event's value.
namespace {

constexpr const char* kBiomeBlocks[] = {"TEMPERATE", "ARCTIC", "DESERT", "FOREST", "SWAMP", "VOLCANIC", "URBAN", "SPACE"};
constexpr int32_t kAllBlocks = 8;  // any other name: a write goes to every terrain block (vanilla "Default")

struct RadarWalk {
    RadarSettings& out;
    int32_t block = -1;          // selected Passability_Color_Settings block, -1 none; kept when its element ends
    std::string event;           // current Radar_Map_Event key (upper case; an empty name is a key too)
    bool has_event = false;
    RadarEventType scratch{};    // the Event_* scratch values ([port] start at the record defaults)
    explicit RadarWalk(RadarSettings& s) : out(s) {
        scratch.scale = 0.0125f;
        scratch.duration = 2.0f;
    }

    static std::string name_attr(const data::XmlNode& n) { return upper(n.attribute("name", n.attribute("Name"))); }

    void pass_color(const data::XmlNode& n, size_t cls) {
        const Rgba8 fallback = out.palette(block == kAllBlocks ? "DEFAULT" : kBiomeBlocks[static_cast<size_t>(block)])[cls];
        const Rgba8 c = color(n.text_trimmed(), fallback);
        auto write = [&](const std::string& key) {
            auto it = out.palettes.find(key);
            if (it == out.palettes.end()) it = out.palettes.emplace(key, out.palette(key)).first;
            it->second[cls] = c;
        };
        if (block == kAllBlocks) {
            write("DEFAULT");
            for (const char* b : kBiomeBlocks) write(b);
        } else {
            write(kBiomeBlocks[static_cast<size_t>(block)]);
        }
    }

    void field(std::string_view tag, std::string_view text) {
        if (ascii_iequals(text, "TBD")) return;  // the original only warns
        RadarEventType* cur = nullptr;
        if (has_event)
            if (auto it = out.events.find(event); it != out.events.end()) cur = &it->second;
        if (ascii_iequals(tag, "Event_Model_Name")) {
            if (cur) cur->model = std::string(text);
            return;
        }
        bool ev = true;
        if (ascii_iequals(tag, "Event_Model_Scale")) scratch.scale = data::parse_float_or(text, scratch.scale);
        else if (ascii_iequals(tag, "Event_Duration")) scratch.duration = data::parse_float_or(text, scratch.duration);
        else if (ascii_iequals(tag, "Event_Single_Instance")) scratch.single_instance = data::parse_bool_or(text, false);
        else if (ascii_iequals(tag, "Event_Persistent")) scratch.persistent = data::parse_bool_or(text, false);
        else ev = false;
        if (ev) {
            if (cur) {  // all four scratch values, not only the one just read
                cur->scale = scratch.scale;
                cur->duration = scratch.duration;
                cur->single_instance = scratch.single_instance;
                cur->persistent = scratch.persistent;
            }
            return;
        }
        // ledger: consumes RadarMapSettings.Use_Event_System
        if (ascii_iequals(tag, "Use_Event_System")) out.use_event_system = data::parse_bool_or(text, out.use_event_system);
        // ledger: consumes RadarMapSettings.Land_Is_Guide_Rectangle
        // ledger: consumes RadarMapSettings.Space_Is_Guide_Rectangle
        else if (ascii_iequals(tag, "Land_Is_Guide_Rectangle"))
            out.land_guide_rectangle = data::parse_bool_or(text, out.land_guide_rectangle);
        else if (ascii_iequals(tag, "Space_Is_Guide_Rectangle"))
            out.space_guide_rectangle = data::parse_bool_or(text, out.space_guide_rectangle);
        else if (ascii_iequals(tag, "Space_Backdrop_Texture_Name")) out.space_backdrop = std::string(text);
        else if (ascii_iequals(tag, "Land_Backdrop_Texture_Name")) out.land_backdrop = std::string(text);
        else if (ascii_iequals(tag, "Space_FOW_Color")) out.space_fow = color(text, out.space_fow);
        else if (ascii_iequals(tag, "Land_FOW_Color")) out.land_fow = color(text, out.land_fow);
        else if (ascii_iequals(tag, "Space_Asteroid_Field_Color")) out.space_asteroid = color(text, out.space_asteroid);
        else if (ascii_iequals(tag, "Space_Asteroid_Field_Border_Color"))
            out.space_asteroid_border = color(text, out.space_asteroid_border);
        // other table fields (the commented-out positions, category colours) are not used by the port's radar
    }

    void walk(const data::XmlNode& parent) {
        for (data::XmlNode c = parent.first_child(); c; c = c.next_sibling()) {
            const std::string_view tag = c.name();
            if (ascii_iequals(tag, "Passability_Color_Settings")) {
                const std::string b = name_attr(c);
                block = kAllBlocks;
                for (int32_t i = 0; i < kAllBlocks; ++i)
                    if (b == kBiomeBlocks[i]) block = i;
                has_event = false;
            } else if (ascii_iequals(tag, "Color")) {
                const std::string cn = name_attr(c);
                for (size_t i = 0; i < kPassabilityCount; ++i)
                    if (cn == kPassNames[i]) {
                        if (block >= 0) pass_color(c, i);  // no block selected: "Unprocessed entry"
                        has_event = false;
                    }
                // #1069: the terrain category colour SPACE is the space radar's base fill (0x2696f0 [H]); the others
                // (DEFAULT, GRASS, ...) are read by the original, not used by the port's radar
                if (cn == "SPACE") out.space_fill = color(c.text_trimmed(), out.space_fill);
            } else if (ascii_iequals(tag, "Radar_Map_Event")) {
                const std::string key = name_attr(c);
                RadarEventType t;  // the record defaults: scale 0.0125, duration 2.0, both flags false
                t.name = std::string(data::trim(c.attribute("name", c.attribute("Name"))));
                t.scale = 0.0125f;
                t.duration = 2.0f;
                out.events[key] = std::move(t);
                event = key;
                has_event = true;
            } else if (const std::string_view text = data::trim(c.text()); !text.empty() && c.child_count() == 0) {
                field(tag, text);
            }
            if (c.child_count() > 0) walk(c);
        }
    }
};

}  // namespace

bool RadarSettings::parse(const data::XmlNode& root) {
    if (!root) return false;
    RadarWalk w(*this);
    w.walk(root);
    return true;
}

bool RadarSettings::load(const FileProvider& files, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!files.read("Data\\XML\\RadarMap.xml", bytes)) {
        if (error) *error = "RadarMap.xml not found";
        return false;
    }
    const data::XmlDocument doc = data::XmlDocument::parse(bytes, "RadarMap.xml");
    if (!doc.ok()) {
        if (error) *error = "RadarMap.xml: no root";
        return false;
    }
    return parse(doc.root());
}

const RadarEventType* RadarSettings::event(std::string_view name) const {
    const auto it = events.find(upper(name));
    return it == events.end() ? nullptr : &it->second;
}

PassabilityPalette RadarSettings::palette(std::string_view biome) const {
    auto it = palettes.find(upper(biome));
    if (it == palettes.end()) it = palettes.find("DEFAULT");
    if (it != palettes.end()) return it->second;
    PassabilityPalette p;
    for (size_t i = 0; i < kPassabilityCount; ++i) {
        const auto g = static_cast<uint8_t>(96 + 20 * i);
        p[i] = Rgba8{g, g, g, 255};
    }
    return p;
}

std::vector<uint8_t> passability_rgba(std::span<const uint8_t> classes, const PassabilityPalette& palette) {
    std::vector<uint8_t> out(classes.size() * 4);
    for (size_t i = 0; i < classes.size(); ++i) {
        const Rgba8 c = palette[std::min<size_t>(classes[i], kPassabilityCount - 1)];
        out[i * 4 + 0] = c.r;
        out[i * 4 + 1] = c.g;
        out[i * 4 + 2] = c.b;
        out[i * 4 + 3] = c.a;
    }
    return out;
}

std::string_view radar_biome(uint32_t index) {
    return index < std::size(kBiomeBlocks) ? std::string_view(kBiomeBlocks[index]) : std::string_view();
}

Passability radar_cell_class(uint32_t bits, bool water_surface) {
    if (water_surface || (bits & 0x20u) != 0) return Passability::Water;
    if ((bits & 0x2u) != 0) return Passability::Steep;
    if ((bits & 0x4u) != 0) return Passability::Obstacle;
    if ((bits & 0x80u) != 0) return Passability::InfantryOnly;
    if ((bits & 0x100u) != 0) return Passability::Impassable;
    if ((bits & 0x18u) != 0) return Passability::Wall;
    return Passability::Clear;
}

std::vector<uint8_t> radar_terrain_rgba(const RadarTerrainSource& src, const PassabilityPalette& palette, uint32_t size, float min_x,
                                        float min_y, float max_x, float max_y) {
    size = std::max<uint32_t>(size, 1);
    std::vector<uint8_t> out(static_cast<size_t>(size) * size * 4, 0);
    if (src.gw == 0 || src.gh == 0 || src.cells.size() < static_cast<size_t>(src.gw) * src.gh || src.cell <= 0.0f) return out;
    const float w = max_x - min_x, h = max_y - min_y;
    const float lo_x = min_x + 0.001f, hi_x = std::max(lo_x, max_x - 10.0f - 0.001f);
    const float lo_y = min_y + 0.001f, hi_y = std::max(lo_y, max_y - 10.0f - 0.001f);
    const float half = 0.5f * src.cell;
    for (uint32_t row = 0; row < size; ++row)
        for (uint32_t col = 0; col < size; ++col) {
            const float ux = min_x + w * static_cast<float>(col) / static_cast<float>(size);
            const float uy = min_y + h * static_cast<float>(row + 1) / static_cast<float>(size);
            const float x = std::clamp(ux, lo_x, hi_x), y = std::clamp(uy, lo_y, hi_y);
            if (x + half < 0.0f || y + half < 0.0f) continue;
            const auto cx = static_cast<uint32_t>((x + half) / src.cell), cy = static_cast<uint32_t>((y + half) / src.cell);
            if (cx >= src.gw || cy >= src.gh) continue;  // outside the grid: transparent
            uint8_t* px = &out[(static_cast<size_t>(row) * size + col) * 4];
            // #320 (0x359bc1 [H]): outside the camera box (the unclamped point): opaque black.
            if (src.has_box && (src.box_hx != 0.0f || src.box_hy != 0.0f) &&
                (std::fabs(ux - src.box_cx) > src.box_hx || std::fabs(uy - src.box_cy) > src.box_hy)) {
                px[3] = 255;
                continue;
            }
            const uint32_t bits = src.cells[static_cast<size_t>(cy) * src.gw + cx];
            const Rgba8 c = palette[static_cast<size_t>(radar_cell_class(bits, src.water && src.water(x, y)))];
            px[0] = c.r;
            px[1] = c.g;
            px[2] = c.b;
            px[3] = c.a;
        }
    return out;
}

RadarFieldPaint radar_square_box(float min_x, float min_y, float max_x, float max_y) {
    const float cx = 0.5f * (min_x + max_x), cy = 0.5f * (min_y + max_y);
    const float half = 0.5f * std::max(max_x - min_x, max_y - min_y);
    RadarFieldPaint b;
    b.min_x = cx - half;
    b.min_y = cy - half;
    b.max_x = cx + half;
    b.max_y = cy + half;
    return b;
}

std::vector<uint8_t> radar_field_layer(const RadarFieldPaint& fields, uint32_t size) {
    size = std::max<uint32_t>(size, 1);
    const size_t n = static_cast<size_t>(size) * size;
    std::vector<uint8_t> out(n * 4, 0);
    const float span_x = fields.max_x - fields.min_x, span_y = fields.max_y - fields.min_y;
    if (fields.fields.empty() || !(span_x > 0.0f) || !(span_y > 0.0f)) return out;
    // Fill mask A: the texel centre inside a field's ellipse (#1069; a disc without semi-axes).
    const auto inside = [](const RadarField& fl, float wx, float wy) {
        if (fl.rx > 0.0f && fl.ry > 0.0f) {
            const float dx = (wx - fl.x) / fl.rx, dy = (wy - fl.y) / fl.ry;
            return dx * dx + dy * dy <= 1.0f;
        }
        return std::hypot(wx - fl.x, wy - fl.y) <= fl.radius;
    };
    std::vector<uint8_t> a(n, 0);
    for (uint32_t y = 0; y < size; ++y)
        for (uint32_t x = 0; x < size; ++x) {
            const float wx = fields.min_x + (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * span_x;
            const float wy = fields.min_y + (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * span_y;
            for (const RadarField& fl : fields.fields)
                if (inside(fl, wx, wy)) {
                    a[static_cast<size_t>(y) * size + x] = 255;
                    break;
                }
        }
    // Border mask B: the edge filter (0x7d4880: a change of more than 85 from the left or the up neighbour) on A, OR'd with
    // the same filter on A flipped vertically (the down neighbour). [M] a texel on the image edge compares with itself.
    const auto at = [&](const std::vector<uint8_t>& m, int64_t x, int64_t y) {
        x = std::clamp<int64_t>(x, 0, size - 1);
        y = std::clamp<int64_t>(y, 0, size - 1);
        return static_cast<int>(m[static_cast<size_t>(y) * size + static_cast<size_t>(x)]);
    };
    std::vector<uint8_t> b(n, 0);
    for (int64_t y = 0; y < size; ++y)
        for (int64_t x = 0; x < size; ++x) {
            const int c = at(a, x, y);
            if (std::abs(c - at(a, x - 1, y)) > 85 || std::abs(c - at(a, x, y - 1)) > 85 || std::abs(c - at(a, x, y + 1)) > 85)
                b[static_cast<size_t>(y) * size + static_cast<size_t>(x)] = 255;
        }
    // Both masks blurred with the 3 x 3 [1 2 1] kernel (0x7d4d20), edges clamped.
    const auto blur = [&](const std::vector<uint8_t>& m) {
        static constexpr int k[3] = {1, 2, 1};
        std::vector<uint8_t> r(n, 0);
        for (int64_t y = 0; y < size; ++y)
            for (int64_t x = 0; x < size; ++x) {
                int sum = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) sum += k[dy + 1] * k[dx + 1] * at(m, x + dx, y + dy);
                r[static_cast<size_t>(y) * size + static_cast<size_t>(x)] = static_cast<uint8_t>((sum + 8) / 16);
            }
        return r;
    };
    const std::vector<uint8_t> fa = blur(a), fb = blur(b);
    for (size_t i = 0; i < n; ++i) {
        const int f = fa[i], e = fb[i];
        if (f == 0 && e == 0) continue;
        const Rgba8 fc = fields.fill, bc = fields.border;
        uint8_t* o = &out[i * 4];
        if (e == 0) {
            o[0] = fc.r, o[1] = fc.g, o[2] = fc.b, o[3] = static_cast<uint8_t>(fc.a * f / 255);
        } else if (f == 0) {
            o[0] = bc.r, o[1] = bc.g, o[2] = bc.b, o[3] = static_cast<uint8_t>(bc.a * e / 255);
        } else {  // lerp(border, fill, f / 255) on every channel
            const auto lerp = [f](int from, int to) { return static_cast<uint8_t>(from + (to - from) * f / 255); };
            o[0] = lerp(bc.r, fc.r), o[1] = lerp(bc.g, fc.g), o[2] = lerp(bc.b, fc.b), o[3] = lerp(bc.a, fc.a);
        }
    }
    return out;
}

void RadarImage::build(uint32_t size, std::span<const uint8_t> terrain, uint32_t tw, uint32_t th,
                       std::span<const uint8_t> vis, uint32_t fw, uint32_t fh, Rgba8 fow, const RadarFieldPaint& fields) {
    size = std::max<uint32_t>(size, 1);
    std::vector<uint8_t> px(static_cast<size_t>(size) * size * 4, 0);
    const bool has_terrain = tw && th && terrain.size() >= static_cast<size_t>(tw) * th * 4;
    const bool has_fog = fw && fh && vis.size() >= static_cast<size_t>(fw) * fh;
    const float span_x = fields.max_x - fields.min_x, span_y = fields.max_y - fields.min_y;
    // #1021: the field layer (0x268fb0 [H]), composited over the fog.
    if (fields.fields.empty()) {
        field_layer_.clear();
        layer_fields_.clear();
        layer_size_ = 0;
    } else {
        const auto same_field = [](const RadarField& a, const RadarField& b) {
            return a.x == b.x && a.y == b.y && a.radius == b.radius && a.rx == b.rx && a.ry == b.ry;
        };
        const auto same_rgba = [](Rgba8 a, Rgba8 b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
        const bool same = layer_size_ == size && layer_box_[0] == fields.min_x && layer_box_[1] == fields.min_y &&
                          layer_box_[2] == fields.max_x && layer_box_[3] == fields.max_y && same_rgba(layer_fill_, fields.fill) &&
                          same_rgba(layer_border_, fields.border) &&
                          std::equal(layer_fields_.begin(), layer_fields_.end(), fields.fields.begin(), fields.fields.end(), same_field);
        if (!same) {
            field_layer_ = radar_field_layer(fields, size);
            layer_fields_.assign(fields.fields.begin(), fields.fields.end());
            layer_box_[0] = fields.min_x, layer_box_[1] = fields.min_y, layer_box_[2] = fields.max_x, layer_box_[3] = fields.max_y;
            layer_fill_ = fields.fill;
            layer_border_ = fields.border;
            layer_size_ = size;
        }
    }
    const std::vector<uint8_t>& field_layer = field_layer_;
    for (uint32_t y = 0; y < size; ++y)
        for (uint32_t x = 0; x < size; ++x) {
            uint8_t* o = &px[(static_cast<size_t>(y) * size + x) * 4];
            float c[4] = {0, 0, 0, 0};
            if (has_terrain) {
                const uint32_t sx = std::min(tw - 1, static_cast<uint32_t>((static_cast<uint64_t>(x) * tw) / size));
                const uint32_t sy = std::min(th - 1, static_cast<uint32_t>((static_cast<uint64_t>(y) * th) / size));
                const uint8_t* s = &terrain[(static_cast<size_t>(sy) * tw + sx) * 4];
                for (int k = 0; k < 4; ++k) c[k] = static_cast<float>(s[k]);
            }
            uint32_t sx = 0, sy = 0;
            bool fog_here = has_fog;
            if (has_fog && fields.fog_box && span_x > 0.0f && span_y > 0.0f && fields.fog_max_x > fields.fog_min_x &&
                fields.fog_max_y > fields.fog_min_y) {
                // #320: the fog grid covers the playable box only; sample it by the pixel's world point. #1143: fog row 0 is
                // the box's max-y edge, so fy counts down from fog_max_y.
                const float wx = fields.min_x + (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * span_x;
                const float wy = fields.min_y + (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * span_y;
                const float fx = (wx - fields.fog_min_x) / (fields.fog_max_x - fields.fog_min_x);
                const float fy = (fields.fog_max_y - wy) / (fields.fog_max_y - fields.fog_min_y);
                fog_here = fx >= 0.0f && fx < 1.0f && fy >= 0.0f && fy < 1.0f;
                if (fog_here) {
                    sx = std::min(fw - 1, static_cast<uint32_t>(fx * static_cast<float>(fw)));
                    sy = std::min(fh - 1, static_cast<uint32_t>(fy * static_cast<float>(fh)));
                }
            } else if (has_fog) {  // #1143: pixel row y (from min y) reads fog row size - 1 - y (fog row 0 = max y)
                sx = std::min(fw - 1, static_cast<uint32_t>((static_cast<uint64_t>(x) * fw) / size));
                sy = std::min(fh - 1, static_cast<uint32_t>((static_cast<uint64_t>(size - 1 - y) * fh) / size));
            }
            if (fog_here) {
                const float v = static_cast<float>(vis[static_cast<size_t>(sy) * fw + sx]) / 255.0f;
                const float a = static_cast<float>(fow.a) / 255.0f * (1.0f - v);
                const float fc[3] = {static_cast<float>(fow.r), static_cast<float>(fow.g), static_cast<float>(fow.b)};
                if (has_terrain) {
                    for (int k = 0; k < 3; ++k) c[k] = c[k] + (fc[k] - c[k]) * a;
                } else {  // space: the fog itself is the picture (over the radar's base fill)
                    for (int k = 0; k < 3; ++k) c[k] = fc[k];
                    c[3] = 255.0f * a;
                }
            }
            if (!field_layer.empty()) {  // #1021: the field layer over the fog (straight alpha "over")
                const uint8_t* s = &field_layer[(static_cast<size_t>(y) * size + x) * 4];
                const float sa = static_cast<float>(s[3]) / 255.0f, da = c[3] / 255.0f;
                const float oa = sa + da * (1.0f - sa);
                if (oa > 0.0f && sa > 0.0f) {
                    for (int k = 0; k < 3; ++k) c[k] = (static_cast<float>(s[k]) * sa + c[k] * da * (1.0f - sa)) / oa;
                    c[3] = 255.0f * oa;
                }
            }
            for (int k = 0; k < 4; ++k) o[k] = static_cast<uint8_t>(std::lround(std::clamp(c[k], 0.0f, 255.0f)));
        }
    // Image rows run top (map max y) -> bottom (map min y): flip so row 0 = north (texture v = 0 at the top).
    std::vector<uint8_t> flipped(px.size());
    const size_t row = static_cast<size_t>(size) * 4;
    for (uint32_t y = 0; y < size; ++y)
        std::copy_n(&px[static_cast<size_t>(size - 1 - y) * row], row, &flipped[static_cast<size_t>(y) * row]);
    const bool changed = flipped != px_ || w_ != size;
    px_ = std::move(flipped);
    w_ = h_ = size;
    if (changed) ++generation_;
}

uint32_t RadarEvents::add(const RadarSettings& s, std::string_view type, float x, float y) {
    // #727 0x355e00 [H]: the add is gated on Use_Event_System (+0x51d). [port] (tier 1: docs/SIMULATION.md "Parity
    // tiers") its second gate, the global DAT_140b155c4, is not modelled: what sets it is not traced [M], a known gap
    // tracked on #727 (docs/re/RADAR_BLIPS_AND_BOX.md "Use_Event_System and the guide rectangle").
    if (!s.use_event_system) return 0;
    const RadarEventType* t = s.event(type);
    if (t && t->single_instance)
        items_.erase(std::remove_if(items_.begin(), items_.end(),
                                    [&](const RadarEvent& e) { return !e.marker && upper(e.type) == upper(t->name); }),
                     items_.end());
    RadarEvent e;
    e.type = t ? t->name : std::string(type);
    e.x = x;
    e.y = y;
    e.duration = t ? t->duration : 1.0f;
    e.persistent = t && t->persistent;
    e.id = next_++;
    items_.push_back(std::move(e));
    return items_.back().id;
}

void RadarEvents::remove(uint32_t id) {
    items_.erase(std::remove_if(items_.begin(), items_.end(), [&](const RadarEvent& e) { return e.id == id; }), items_.end());
}

uint32_t RadarEvents::set_marker(std::string_view name, float x, float y) {
    const std::string key = upper(name);
    for (RadarEvent& e : items_)
        if (e.marker && !e.type.empty() && upper(e.type) == key) {
            e.x = x;
            e.y = y;
            return e.id;
        }
    RadarEvent e;
    e.type = std::string(data::trim(name));
    e.x = x;
    e.y = y;
    e.persistent = true;
    e.marker = true;
    e.id = next_++;
    items_.push_back(std::move(e));
    return items_.back().id;
}

uint32_t RadarEvents::ping(float x, float y, float seconds) {
    RadarEvent e;
    e.x = x;
    e.y = y;
    e.duration = seconds;
    e.marker = true;  // drawn and pulsing as a story blip; `type` stays empty
    e.id = next_++;
    items_.push_back(std::move(e));
    return items_.back().id;
}

bool RadarEvents::remove_marker(std::string_view name) {
    const std::string key = upper(name);
    const size_t before = items_.size();
    items_.erase(std::remove_if(items_.begin(), items_.end(),
                                [&](const RadarEvent& e) { return e.marker && !e.type.empty() && upper(e.type) == key; }),
                 items_.end());
    return items_.size() != before;
}

std::vector<std::string> RadarEvents::marker_names() const {
    std::vector<std::string> out;
    for (const RadarEvent& e : items_)
        if (e.marker && !e.type.empty()) out.push_back(e.type);  // #479: pings are unnamed
    return out;
}

void RadarEvents::update(float dt) {
    for (RadarEvent& e : items_) {
        e.age += dt;
        if (!e.marker) continue;
        // #320 (0x315c40 [H]): the pulse falls to 0 and rises to 255 at 1024 per second, reflecting at each end.
        if (!e.rising) {
            e.pulse = std::clamp(e.pulse - 1024.0f * dt, -255.0f, 255.0f);
            if (e.pulse <= 0.0f) {
                e.rising = true;
                e.pulse = -e.pulse;
            }
        } else {
            e.pulse = std::clamp(e.pulse + 1024.0f * dt, -255.0f, 255.0f);
            if (e.pulse >= 255.0f) e.rising = false;
        }
    }
    items_.erase(std::remove_if(items_.begin(), items_.end(),
                                [](const RadarEvent& e) { return !e.persistent && e.age >= e.duration; }),
                 items_.end());
}

Vec2f RadarView::to_canvas(float wx, float wy) const {
    const float nx = (wx - min_x) / (max_x - min_x), ny = (wy - min_y) / (max_y - min_y);
    return {center.x + (nx - 0.5f) * size.x, center.y + (ny - 0.5f) * size.y};
}

bool RadarView::inside(Vec2f p) const {
    return std::fabs(p.x - center.x) <= 0.5f * size.x && std::fabs(p.y - center.y) <= 0.5f * size.y;
}

Vec2f RadarView::to_world(Vec2f p) const {
    const float nx = std::clamp((p.x - center.x) / size.x + 0.5f, 0.0f, 1.0f);
    const float ny = std::clamp((p.y - center.y) / size.y + 0.5f, 0.0f, 1.0f);
    return {min_x + nx * (max_x - min_x), min_y + ny * (max_y - min_y)};
}

std::array<Vec2f, 4> camera_footprint(const View& v, float ground_z) {
    const float w = static_cast<float>(v.width), h = static_cast<float>(v.height);
    const float corners[4][2] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
    std::array<Vec2f, 4> out{};
    for (int i = 0; i < 4; ++i) {
        const tactical::Ray r = screen_ray(v, corners[i][0], corners[i][1]);
        Vec3 hit;
        if (ray_plane_z(r, ground_z, hit)) {
            out[static_cast<size_t>(i)] = {hit.x, hit.y};
        } else {  // above the horizon: the far end of the ray, projected down
            const Vec3 far = v.eye + view_dir(v, corners[i][0], corners[i][1]) * v.zfar;
            out[static_cast<size_t>(i)] = {far.x, far.y};
        }
    }
    return out;
}

void radar_guide_rectangle(RadarFootprint& fp) {
    if (!fp.has_polygon || fp.count == 0) return;
    float x0 = fp.verts[0].x, x1 = x0, y0 = fp.verts[0].y, y1 = y0;
    for (uint32_t i = 1; i < fp.count; ++i) {
        x0 = std::min(x0, fp.verts[i].x);
        x1 = std::max(x1, fp.verts[i].x);
        y0 = std::min(y0, fp.verts[i].y);
        y1 = std::max(y1, fp.verts[i].y);
    }
    fp.verts = {Vec2f{x0, y0}, Vec2f{x1, y0}, Vec2f{x1, y1}, Vec2f{x0, y1}, Vec2f{}};
    fp.count = 4;
}

RadarFootprint tactical_radar_footprint(const View& v, float ground_z, Vec3 pivot_world, float max_extent) {
    RadarFootprint out;
    out.pivot = {pivot_world.x, pivot_world.y};
    // Stable horizontal heading for fallback indicator: prefer true look heading (matches inverted & rolled views),
    // falling back to screen-right perpendicular only near straight up/down.
    const float flen = std::hypot(v.forward.x, v.forward.y);
    if (flen > 0.1f) {
        out.heading = {v.forward.x / flen, v.forward.y / flen};
    } else {
        const float rlen = std::hypot(v.right.x, v.right.y);
        if (rlen > 0.1f) {
            const float rx = v.right.x / rlen, ry = v.right.y / rlen;
            out.heading = {-ry, rx};
        } else {
            out.heading = {0.0f, 1.0f};
        }
    }

    const float dz = ground_z - v.eye.z;
    if (std::fabs(dz) < 1e-3f) return out;  // eye on plane: no usable ground quad

    const float max_ray = max_extent > 0.0f ? std::min(v.zfar, max_extent) : v.zfar;
    if (!(max_ray > 1.0f)) return out;

    const float w = static_cast<float>(v.width), h = static_cast<float>(v.height);
    const float thresh = dz / max_ray;
    const bool above = dz < 0.0f;

    // Linear half-plane value in screen space: >= 0 means ray hits z = ground_z in front of eye within max_ray.
    auto eval_s = [&](float sx, float sy) -> float {
        const Vec3 d = view_dir(v, sx, sy);
        return above ? (thresh - d.z) : (d.z - thresh);
    };

    struct ScreenPt {
        float x, y, s;
    };
    std::array<ScreenPt, 4> in_poly{{
        {0.0f, 0.0f, eval_s(0.0f, 0.0f)},
        {w, 0.0f, eval_s(w, 0.0f)},
        {w, h, eval_s(w, h)},
        {0.0f, h, eval_s(0.0f, h)},
    }};

    // Sutherland-Hodgman clip of screen rectangle against s >= 0 (yields 0, 3, 4, or 5 vertices)
    std::array<ScreenPt, 8> clipped{};
    size_t n = 0;
    for (size_t i = 0; i < 4; ++i) {
        const ScreenPt& a = in_poly[i];
        const ScreenPt& b = in_poly[(i + 1) % 4];
        const bool a_in = a.s >= 0.0f;
        const bool b_in = b.s >= 0.0f;
        if (a_in && b_in) {
            clipped[n++] = b;
        } else if (a_in && !b_in) {
            const float denom = a.s - b.s;
            const float u = std::fabs(denom) > 1e-12f ? std::clamp(a.s / denom, 0.0f, 1.0f) : 0.0f;
            clipped[n++] = {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, 0.0f};
        } else if (!a_in && b_in) {
            const float denom = a.s - b.s;
            const float u = std::fabs(denom) > 1e-12f ? std::clamp(a.s / denom, 0.0f, 1.0f) : 0.0f;
            clipped[n++] = {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, 0.0f};
            clipped[n++] = b;
        }
    }
    if (n < 3) return out;

    // Project clipped screen vertices onto z = ground_z and deduplicate near-coincident points
    std::array<Vec2f, 5> world{};
    uint32_t wn = 0;
    for (size_t i = 0; i < n && wn < 5; ++i) {
        const Vec3 d = view_dir(v, clipped[i].x, clipped[i].y);
        if (std::fabs(d.z) < 1e-7f) continue;
        const float t = std::clamp(dz / d.z, 0.0f, max_ray);
        const Vec2f p{v.eye.x + d.x * t, v.eye.y + d.y * t};
        if (wn > 0 && std::hypot(p.x - world[wn - 1].x, p.y - world[wn - 1].y) < 1e-2f) continue;
        world[wn++] = p;
    }
    if (wn > 1 && std::hypot(world[wn - 1].x - world[0].x, world[wn - 1].y - world[0].y) < 1e-2f) --wn;
    if (wn < 3) return out;

    // Enforce consistent CCW winding and reject degenerate slivers
    double area2 = 0.0;
    for (uint32_t i = 0; i < wn; ++i) {
        const Vec2f& a = world[i];
        const Vec2f& b = world[(i + 1) % wn];
        area2 += static_cast<double>(a.x) * static_cast<double>(b.y) - static_cast<double>(b.x) * static_cast<double>(a.y);
    }
    if (std::fabs(area2) < 1e-2) return out;
    if (area2 < 0.0) {
        for (uint32_t i = 0; i < wn / 2; ++i) std::swap(world[i], world[wn - 1 - i]);
    }
    out.has_polygon = true;
    out.count = wn;
    out.verts = world;
    return out;
}

}  // namespace alamo::ui
