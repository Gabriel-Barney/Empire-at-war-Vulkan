#include "tactical_battle_host_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

namespace {

// #1344 retail's normal table 0x231e70 [H] (TacticalBattle::ttm_normal_z): the Halton radical inverse of 0x241830 (float
// digits over a float denominator), entries 0..254 from index 0, entry 255 straight up.
const std::array<std::array<float, 3>, 256>& ttm_normal_table() {
    static const std::array<std::array<float, 3>, 256> table = [] {
        const auto halton = [](uint32_t index, uint32_t base) {
            float sum = 0.0f, denom = static_cast<float>(base);
            for (uint32_t i = index; i != 0;) {
                const uint32_t digit = i % base;
                i /= base;
                sum = sum + static_cast<float>(digit) / denom;
                denom = denom * static_cast<float>(base);
            }
            return sum;
        };
        std::array<std::array<float, 3>, 256> t{};
        for (uint32_t k = 0; k < 255; ++k) {
            const float u = halton(k, 2), v = halton(k, 3);
            const float a = u * 6.2831855f;
            const float r = std::sqrt(1.0f - v);
            t[k] = {r * dmath::cos(a), r * dmath::sin(a), std::sqrt(v)};
        }
        t[255] = {0.0f, 0.0f, 1.0f};
        return t;
    }();
    return table;
}

// #1344 0x1341e0's point -> grid index [H]: cvttss2si, minus 1 when negative and inexact (floor); 0x80000000 (out of int
// range, NaN) is kept, then the clamp to [0, n - 1].
int32_t ttm_grid_index(float f, int32_t n) {
    int32_t g = INT32_MIN;
    if (f > -2147483648.0f && f < 2147483648.0f) g = static_cast<int32_t>(std::floor(f));
    return g < 0 ? 0 : (g > n - 1 ? n - 1 : g);
}

}  // namespace

float TacticalBattle::ttm_normal_z(const terrain::Terrain& t, int32_t x, int32_t y) {
    // 0x135b80 [H], the float operations in retail's order (s = terrain +0x9c, 20; H = raw height x +0xa4).
    const float s = terrain::kVertexSpacing;
    const auto h = [&t](int32_t cx, int32_t cy) { return t.height_at(cx, cy); };
    const auto span = [s](int32_t hi, int32_t lo) {
        const float d = static_cast<float>(hi) * s - static_cast<float>(lo) * s;
        return d + d;
    };
    const float a = span(y, y - 1), b = span(x + 1, x - 1), c = span(x, x - 1), d = span(y + 1, y - 1);
    float gx = h(x + 1, y) - h(x + 1, y - 1);
    gx = gx + gx + (h(x + 1, y - 1) - h(x - 1, y - 1));
    gx = gx + (h(x + 1, y + 1) - h(x - 1, y + 1));
    float gy = h(x, y + 1) - h(x - 1, y + 1);
    gy = gy + gy + (h(x - 1, y + 1) - h(x - 1, y - 1));
    gy = gy + (h(x + 1, y + 1) - h(x + 1, y - 1));
    std::array<float, 3> n{gy * a - d * gx, c * gx - gy * b, d * b - c * a};
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);  // 0x139800
    if (0.0f < len) {
        const float inv = 1.0f / len;
        n = {n[0] * inv, n[1] * inv, n[2] * inv};
    }
    // 0x231de0: the largest dot product, the first on ties.
    const auto& table = ttm_normal_table();
    uint32_t best = 0;
    float best_dot = -3.4028235e+38f;
    for (uint32_t k = 0; k < 256; ++k) {
        const float dot = n[0] * table[k][0] + n[1] * table[k][1] + n[2] * table[k][2];
        if (dot > best_dot) {
            best_dot = dot;
            best = k;
        }
    }
    return table[best][2];
}

uint32_t TacticalBattle::ttm_stamp(terrain::Terrain* t, const TtmRect& r, SimRng& rng, int32_t resurface_rand, float tolerance,
                                   uint8_t material, bool enabled) {
    const size_t cells = t ? static_cast<size_t>(t->width) * t->height : 0;
    const bool grid = t && t->width > 0 && t->height > 0 && t->heights.size() == cells && t->material.size() == cells;
    const int32_t w = grid ? static_cast<int32_t>(t->width) : 0, hgt = grid ? static_cast<int32_t>(t->height) : 0;
    const float inv = 1.0f / terrain::kVertexSpacing;  // terrain +0xa0 (0x132000)
    uint32_t steps = 0;
    if (!(0.0f <= r.x_extent)) return 0;
    for (float i = 0.0f; i <= r.x_extent; i = i + 10.0f)
        for (float j = 0.0f; 0.0f <= r.y_extent && j <= r.y_extent; j = j + 10.0f) {
            ++steps;
            if (ttm_cell_draw(rng, resurface_rand) <= 1 || !enabled || !grid) continue;
            const float lx = i + r.x0, ly = j + r.y0;
            const int32_t gx = ttm_grid_index(((lx * r.cos_a - ly * r.sin_a) + r.cx) * inv, w);
            const int32_t gy = ttm_grid_index(inv * ((ly * r.cos_a + lx * r.sin_a) + r.cy), hgt);
            if (!ttm_flat_enough(ttm_normal_z(*t, gx, gy), tolerance)) continue;
            t->material[static_cast<size_t>(gy) * t->width + static_cast<size_t>(gx)] = material;
        }
    return steps;
}

void TacticalBattle::bt_ttm_stamp(const objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id, SimRng& rng) {
    // #498: TerrainTextureModificationBehaviorClass vf10 (0x624310 [H]) after the base initialise: the texture stamp 0x1341e0
    // walks its rectangle in 10-unit steps (x, then y, both from 0 to the extent inclusive, float accumulation) and makes
    // one synced Get_Int(1, N) per cell (0x1ffb40), N = GameConstants Terrain_Resurface_Rand (#734 [H]; ttm_cell_draw).
    // The values pick the repainted cells (#1344 ttm_stamp); the trace's runs (196 = 14 x 14, 225 = 15 x 15) show one LCG step per cell with
    // FoC's N = 2.
    static const objects::BehaviorTypeId kTtm = objects::behavior_type_id("TERRAIN_TEXTURE_MODIFICATION");
    if (id != kTtm || kTtm == objects::kNoBehavior || !catalog_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = st.type(h);
    if (t >= types.size()) return;
    const int32_t resurface_rand = catalog_->terrain_resurface_rand();
    // #1344 the repaint (ttm_stamp): the battle's own terrain copy (map_state_.map.terrain; the game host hands it to the renderer
    // before the first upload), FoC Tolerance .03, the type's material byte and Terrain_Texture_Modifier_Square (+0xda).
    // ledger: consumes GameConstants.Terrain_Resurface_Tolerance
    const float tolerance = catalog_->terrain_resurface_tolerance();
    const auto material_byte = static_cast<uint8_t>(types.get(t, objects::tags::Terrain_Texture_Modifier_Material));
    const bool enabled = types.get(t, objects::tags::Terrain_Texture_Modifier_Square);
    terrain::Terrain* grid = map_state_.map.terrain.present ? &map_state_.map.terrain : nullptr;
    const auto stamp = [&](const TtmRect& r) {
        map_state_.map_stats.ttm_draws += ttm_stamp(grid, r, rng, resurface_rand, tolerance, material_byte, enabled);
    };
    // The own stamp: (width + 80) x (height + 80), the obstacle size getters 0x372d80 / 0x372ce0 [H]: Obstacle_Width /
    // _Height; a zero one is 2 x |the land model's box half extent| x Scale_Factor - width from the box's +0x10 (half y),
    // height from +0xc (half x). The box is ModelClass vf +0x58 (0x264920 -> the render object's cached box 0x12dc60:
    // centre, half extents; half 1 without a render object), 0 without a model. [M] its contents are the port's
    // collision-mesh box (avoid_model bound_c / bound_h, as space_avoid): on _MP_LAND_ENDOR it gives retail's runs exactly
    // (W_Pedistal 196, EB_TLTower 225), the render-geometry box (model_half_extents) does not (210, 288). No
    // Obstacle_Proxy_Type here (the getters read the object's own type).
    float w = types.get(t, objects::tags::Obstacle_Width), hgt = types.get(t, objects::tags::Obstacle_Height);
    if (w == 0.0f || hgt == 0.0f) {
        const mv::AvoidModel* model = catalog_->avoid_model(static_cast<uint32_t>(t), false);
        const float scale = types.scale_factor(t);
        if (w == 0.0f) w = model ? 2.0f * std::fabs(model->bound_h.y) * scale : 0.0f;
        if (hgt == 0.0f) hgt = model ? 2.0f * std::fabs(model->bound_h.x) * scale : 0.0f;
    }
    // #1344 the start: Obstacle_X_Offset / _Y_Offset - 40 (0x372e20 / 0x372ec0 [H]); a zero one is -|box half y| x
    // Scale_Factor (X) / -|box half x| x Scale_Factor (Y), the same box halves as the zero width / height (0 without a
    // model). The angle: the object's yaw (+0x8c x 0.017453292 [H]); the port keeps it as the facing (sin yaw, -cos yaw)
    // of the placement's yaw (yaw_facing), so cos = -facing.y and sin = facing.x.
    float xo = types.get(t, objects::tags::Obstacle_X_Offset), yo = types.get(t, objects::tags::Obstacle_Y_Offset);
    if (xo == 0.0f || yo == 0.0f) {
        const mv::AvoidModel* model = catalog_->avoid_model(static_cast<uint32_t>(t), false);
        const float scale = types.scale_factor(t);
        if (xo == 0.0f) xo = model ? -std::fabs(model->bound_h.y) * scale : 0.0f;
        if (yo == 0.0f) yo = model ? -std::fabs(model->bound_h.x) * scale : 0.0f;
    }
    const Vec3 p = st.position(h), face = st.facing(h);
    TtmRect own;
    own.cx = p.x;
    own.cy = p.y;
    own.cos_a = -face.y;
    own.sin_a = face.x;
    own.x0 = xo - 40.0f;
    own.y0 = yo - 40.0f;
    own.x_extent = w + 80.0f;
    own.y_extent = hgt + 80.0f;
    stamp(own);
    // The join stamps (Terrain_Texture_Modifier_Join_Distance > 0 [H]): every object with the behaviour within the join
    // distance (the query 0x2a9ff0; [M] its radius test taken as the XY distance <= join and its order as the store's - the
    // count is retail's, the order picks which steps repaint) of the same Terrain_Texture_Modifier_Material: one stamp centred between the two, max(|dx|, 60) x
    // max(|dy|, 60). The object itself is not in the store lists yet, so only earlier ones are found.
    const float join = types.get(t, objects::tags::Terrain_Texture_Modifier_Join_Distance);
    if (!(join > 0.0f)) return;
    const int32_t material = types.get(t, objects::tags::Terrain_Texture_Modifier_Material);
    for (const objects::ObjectHandle o : st.all_objects()) {
        if (!st.alive(o) || o == h || !st.has_behavior(o, kTtm)) continue;
        const objects::TypeIndex ot = st.type(o);
        if (ot >= types.size() || types.get(ot, objects::tags::Terrain_Texture_Modifier_Material) != material) continue;
        const Vec3 q = st.position(o);
        const float dx = q.x - p.x, dy = q.y - p.y;
        if (dx * dx + dy * dy > join * join) continue;
        TtmRect js;  // angle 0, centred between the two, start -extent / 2 (0x624310 [H])
        js.cx = p.x + dx * 0.5f;
        js.cy = dy * 0.5f + p.y;
        js.x_extent = std::max(std::fabs(dx), 60.0f);
        js.y_extent = std::max(std::fabs(dy), 60.0f);
        js.x0 = js.x_extent * -0.5f;
        js.y0 = js.y_extent * -0.5f;
        stamp(js);
    }
}

void TacticalBattle::bt_shield_stamps(const TacticalMode& mode) {
    if (space_ || !movement_) return;
    static const objects::BehaviorTypeId kBaseShield = objects::behavior_type_id("BASE_SHIELD");
    if (kBaseShield == objects::kNoBehavior) return;
    const objects::ObjectStore& st = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    mv::PassabilityGrid& grid = movement_->grid();
    // tru1 t02 (TRU1_A_RE_ANSWERS A1, Set_State 0x56b540): the disc is stamped while the shield is on.
    auto on = [&](objects::ObjectId id) { return !combat_ || !combat_->has_unit(id) || combat_->base_shield_active(id); };
    // Gone or off: unstamp (ascending id).
    std::erase_if(bt_.shields, [&](objects::ObjectId id) {
        if (st.alive(st.find(id)) && on(id)) return false;
        grid.unstamp_secondary(id);
        return true;
    });
    // New: the store's object list order, inserted sorted.
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.active(h) || !st.has_behavior(h, kBaseShield)) continue;
        const float r = types.get(st.type(h), objects::tags::Base_Shield_Radius);
        // MOVEMENT §1.1 step 3: the occupant's SecondaryOccupationPassability (+0x1694; shipped "Shield" on the 740-radius
        // generators) over the shield radius [inferred footprint]. Types without the field are no secondary occupants.
        const auto bits = static_cast<uint32_t>(types.get(st.type(h), objects::tags::SecondaryOccupationPassability));
        if (!(r > 0.0f) || bits == 0) continue;
        const objects::ObjectId id = st.id(h);
        if (!on(id)) continue;
        const auto it = std::lower_bound(bt_.shields.begin(), bt_.shields.end(), id);
        if (it != bt_.shields.end() && *it == id) continue;
        const Vec3 c = st.position(h);
        grid.stamp_secondary_circle(id, mv::V2{c.x, c.y}, r, bits);
        bt_.shields.insert(it, id);
    }
}

}  // namespace alamo::sim
