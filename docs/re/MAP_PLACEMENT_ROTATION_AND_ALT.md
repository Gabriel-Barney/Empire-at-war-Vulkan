# Map placement rotation and the mini 0x2B ALT index

Retail FoC x64 `StarWarsG.exe`, read in the disassembly with capstone (#335, 2026-12-04). It answers the two #70 items
left for daytime review: t04 (full Euler placements) and t05 (placement mini 0x2B). Tiers: **[H]** read directly,
**[M]** inferred with good support, **[L]** guess. The port is `terrain::placement_transform`
(`engine/terrain/src/placement.cpp`), `TacticalBattle::map_placement_pose` (`sim::MapPlacementPose`;
`engine/apps/sim/src/tactical_battle_bt.cpp`, `tactical_battle_part3.cpp`), and `render::apply_battle_placements` with
`render::object_transform` (`engine/render/src/sim_snapshot.cpp`).

## t04: the object matrix `0x3ac530` [H]

The map reader `0x39ce40` keeps the placement's mini 05 angles. `0x3ac530` reads them from `obj +0x90` (x), `+0x94` (y)
and `+0x98` (z), in degrees. It builds the object matrix at `obj +0x248`. That matrix is 3x4, row major, with the
translation in column 3 (`+0x254 / +0x264 / +0x274` = position `+0x78..+0x80`). The steps are:

1. The matrix starts as identity.
2. `0x480f0(M, z)` multiplies on the right by `Rz(z)`. It updates columns 0 and 1: `c0' = c c0 + s c1`, `c1' = c c1 - s c0`.
3. An inline step multiplies on the right by `Ry(y)`. It updates columns 0 and 2: `c0' = c c0 - s c2`, `c2' = c c2 + s c0`.
4. `0x2cf8d0(M, x)` multiplies on the right by `Rx(x)`. It updates columns 1 and 2: `c1' = c c1 + s c2`, `c2' = c c2 - s c1`.
5. `0x480f0(M, 90)` multiplies on the right by a fixed `Rz(90 degrees)`. The constant is the float at `0x8007ec`.

Each angle is converted with `deg x pi x 2 / 360`. For an angle with a zero or denormal exponent, `sin` is the angle
itself and `cos` is 1.0.

The result is `M = Rz(z) Ry(y) Rx(x) Rz(90)`. Then `0x266340` receives the position and the yaw `z` alone. That call
goes to the locomotor body (`obj +0x2a0`), which is why it gets no pitch or roll.

The trailing `Rz(90)` sits on the model side and is the same for every object. Models are authored nose along -Y, so it turns
the nose onto the object's x axis: an object at yaw `z` points along `(cos z, sin z)` **[H]** (#2240). An earlier version of this
document assumed that the term drops out. Then the port drew and simulated every map placement 90 degrees off, on space and land
maps. Pictures of both games and the way neighbouring wall pieces line up on 115 stock land maps showed the error.

The size getters follow the same frame **[H]**. `Obstacle_Width` and `Obstacle_X_Offset` (`0x372d80`, `0x372e20`) fall back to the
y half extent of the model's box, `Obstacle_Height` and `Obstacle_Y_Offset` (`0x372ce0`, `0x372ec0`) to its x half extent. The
footprint stamper `0x4f88b0` turns that rectangle by the yaw `+0x8c` alone, and its ray tests the model through the full matrix.

The sky domes are objects too: `0x3bc1c0` (land) and `0x4d98c0` (space) create them at the rotation (first angle, 0, second angle).

Port:

- A placement's facing is `(cos z, sin z)`, as that of every other object. `terrain::placement_transform` is the whole retail
  matrix, with `rotation_deg = {x, y, z}`.
- `TacticalBattle` keeps each map object's x and y angles and its mini 0x2B value in `map_poses_` (saved since state
  version 31). An object with a locomotor gets no tilt: retail hands the locomotor body the yaw alone **[M]**.
- `render::apply_battle_placements` copies the angles to `SnapshotObject::tilt_x / tilt_y` (corpses keep 0), and
  `render::object_transform` turns the object about its own axes by `Ry(tilt_y) Rx(tilt_x)` before the model's nose is put on x.
- Tilt axes (#2240): `Prop_Urban_Tunnel_B` pieces with an x or y angle, stock land maps, each against its nearest piece of the
  same type and angles. 84 pieces continue along the long axis (model x) that this matrix gives, none along the axis that
  `Rz Ry Rx` gives; the other 224 have no neighbour in line with either.

## t05: mini 0x2B and `obj +0x300` [H]

In `0x39ce40`, case 0x2b (`0x39d180`) reads 4 bytes into `obj +0x300`. Object creation zeroes `+0x300` (`0x398bfd`).
A sweep of every `+0x300` access in `.text` finds only one reader of the object field: the damage-state recompute
`0x3ac290`. The other hits belong to other structures, or are block copies from `+0x2f0` to `+0x30c`.

`0x3ac290`:

- Returns at once when the type has no `Land_Damage_Thresholds` (count `T +0xeb8` = 0) or the object has no model.
  `+0x300` then keeps the map value, and nothing reads it.
- Otherwise it computes `alt`, starting at 0. It walks every threshold `k` in list order: health fraction <= `T+0xeb0[k]`
  sets `alt = Land_Damage_Alternates[k]` (`T +0xec8`).
- If `alt` is not below the model's ALT count + 1, it returns.
- If `alt != obj +0x300`, it stores `alt` in `+0x300`. Then, unless `Land_Damage_SFX[alt]` (`T +0xed8`, 32-byte strings)
  is "NULL", it plays that SFX on the object (`0x2d50e0`).
- In every case it writes `alt` to the model instance (`model +0xc4`). That is the drawn ALT.

The map-load finish `0x3a0930` calls `0x3ac290` for each object (at `0x3a0a98`), after the health multiply.

Conclusions:

- The drawn ALT never comes from mini 0x2B. A type with thresholds is redrawn from health at load. A type without
  thresholds never has `model +0xc4` written by this path.
- The port's per-frame `damage_alt_index` from health already matches what is drawn. **t05 is not visual.** The port
  keeps the value in `sim::MapPlacementPose::alt` and does not draw it (`render::apply_battle_placements`).
- Visual check (2026-12-04, `_MP_LAND_CORELLIA`): the bunker pad at (1243, 3028) has `0x2B = 0`. Drawing the map value
  shows the intact bunker; the health ALT, which retail draws, shows the ruin, like the pads with `0x2B = 3`.
- The only effect of mini 0x2B is the previous stage of the load-time recompute. When the stage from the initial health
  differs from the map value, retail plays `Land_Damage_SFX[alt]` at map load. For example, a full-health object with
  `0x2B = 3` and an `alt 0` entry that is not NULL plays it.
- The port has no load-time damage SFX (`GameAudioHost` plays stage changes from damage events only). This is an audio
  gap and is left as a follow-up **[M]**: whether a sound started during the map load is audible was not read.
- The port's stage is the threshold index `k`. Retail's stage is the alternate value `Land_Damage_Alternates[k]`, and
  it indexes `Land_Damage_SFX` by that value **[H]**. The two agree only when the alternates are 0, 1, 2 in order.
