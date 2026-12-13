// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // trl2 t01 (TRL2_A_RE_ANSWERS Q1, 0x2a1eb0 step 4 pass 0 [H]): campaign space battle - each live ground structure of the
    // battle planet whose type sets Is_Special_Weapon_In_Space (and is no orbital structure) puts its own type into the
    // battle for the planet owner at the first DUMMY_SPECIAL_WEAPON_SOURCE object, registered with the L1 systems; one per
    // (owner, Special_Weapon_Index). Returns the number spawned.
    uint32_t bt_ground_special_weapons(TacticalMode& mode);
    // #725 (0x293d60 from the skirmish start 0xeed80, Load_Map 0x56480 [H]): a skirmish space map gives each slot player
    // whose faction Is_Playable its faction's Standalone_Space_Maps_Special_Weapon_A, then _B, at the first
    // DUMMY_SPECIAL_WEAPON_SOURCE object (else the map origin), when the type's Special_Weapon_Index >= 0. Returns the count.
    uint32_t bt_standalone_space_weapons(TacticalMode& mode);
    void bt_ttm_stamp(const objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id, SimRng& rng);  // #498
public:
    // #734 one cell of the terrain-texture stamp 0x1341e0 [H]: n = Get_Int(1, Terrain_Resurface_Rand) from the synced
    // stream (0x1ffb40, SimRng::range_int: no draw when the bounds are equal, rejection steps when the range + 1 is not a
    // power of two). A step with n > 1 is a repaint candidate (ttm_stamp).
    static int32_t ttm_cell_draw(SimRng& rng, int32_t resurface_rand) { return rng.range_int(1, resurface_rand); }
    // #1344 the stamp's slope test (0x1341e0 [H]): a candidate cell is repainted only when its normal's z >= 1 - Tolerance
    // (FoC .03: within about 14 degrees of flat).
    static bool ttm_flat_enough(float normal_z, float tolerance) { return normal_z >= 1.0f - tolerance; }
    // #1344 the rectangle of one stamp call (0x624310 -> 0x1341e0 [H]). A step (i, j), i = 0, 10, .. <= x_extent (outer),
    // j = 0, 10, .. <= y_extent (inner), float accumulation, is the local point (i + x0, j + y0), rotated by the angle
    // and moved to the centre: x = (lx cos - ly sin) + cx, y = (ly cos + lx sin) + cy.
    //   own stamp: the object's x, y (+0x78 / +0x7c), its yaw (+0x8c, degrees x 0.017453292), extents (Obstacle_Width + 80,
    //     Obstacle_Height + 80) and start (Obstacle_X_Offset - 40, Obstacle_Y_Offset - 40); a zero offset is
    //     -|box half y| x Scale_Factor (X, 0x372e20) / -|box half x| x Scale_Factor (Y, 0x372ec0), the halves the zero
    //     width / height take (bt_ttm_stamp).
    //   join stamp: angle 0, centre the midpoint, extents max(|dx|, 60) x max(|dy|, 60), start -extent / 2.
    struct TtmRect {
        float cx = 0.0f, cy = 0.0f;
        float cos_a = 1.0f, sin_a = 0.0f;
        float x0 = 0.0f, y0 = 0.0f;
        float x_extent = 0.0f, y_extent = 0.0f;
    };
    // #1344 TERRAIN_TEXTURE_MODIFICATION's terrain repaint, 0x1341e0 [H]. Per step: n = ttm_cell_draw (always, keeping the
    // synced stream in step); when n > 1 and `enabled` (the type's Terrain_Texture_Modifier_Square, +0xda, default on):
    // the grid vertex (floor(x / 20), floor(y / 20)), each clamped to the grid (an out-of-int value clamps to 0, as
    // cvttss2si's 0x80000000 does), and when ttm_flat_enough(ttm_normal_z(vertex), tolerance) its texture byte
    // (terrain +0x20, 4 bytes per vertex, byte +2: Terrain::material) becomes `material`. Retail's byte is the one
    // 0x133b10 / Terrain::cell_surface_type reads, so the repaint is sim state (the cover test and SurfaceFX read it).
    // Without a terrain grid (`t` null or empty) only the draws are made. Returns the steps.
    static uint32_t ttm_stamp(terrain::Terrain* t, const TtmRect& r, SimRng& rng, int32_t resurface_rand, float tolerance,
                              uint8_t material, bool enabled);
    // #1344 the z of a grid vertex's quantised normal: the byte terrain +0x50 (0x137bf0: 0x135b80's normal, quantised by
    // 0x231de0 to the table entry with the largest dot product, first on ties) read back through the table 0x231da0
    // (0x231e70: entries 0..254 Halton base 2 / base 3 from index 0, (sqrt(1 - v) cos 2 pi u, sqrt(1 - v) sin 2 pi u,
    // sqrt v), entry 255 (0, 0, 1)) [H]. 0x135b80's gradients are retail's, including their mixed-up terms:
    //   gx = 2 (H(x+1, y) - H(x+1, y-1)) + (H(x+1, y-1) - H(x-1, y-1)) + (H(x+1, y+1) - H(x-1, y+1))
    //   gy = 2 (H(x, y+1) - H(x-1, y+1)) + (H(x-1, y+1) - H(x-1, y-1)) + (H(x+1, y+1) - H(x+1, y-1))
    //   n = (2s gy - 4s gx, 2s gx - 4s gy, 12 s^2) normalised, s = 20, H clamped to the grid.
    // [M] the table is built with dmath's sin / cos (retail: the CRT's), so a near tie can quantise differently.
    static float ttm_normal_z(const terrain::Terrain& t, int32_t x, int32_t y);
private:
