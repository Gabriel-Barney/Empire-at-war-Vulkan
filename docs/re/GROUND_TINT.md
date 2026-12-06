# The ground colour tints (#731)

Retail FoC x64 `StarWarsG.exe`, read 2026-12-06 (lane-b #731). RVAs from image base 0x140000000.
**[H]** read and cross-checked, **[M]** read with one inferred link.

## The step [H]

`SurfaceFXBehavior` step `0x5ee820(behaviour, object, surface)` (from `0x5efe50`) compares the surface under the object
with the one it saw last (behaviour +0xc). It works in blocks, one per tint, in this order: good 12, high 13, slow 14 /
water 4, damage 15 / lava 8, infantry 16. Each block is "if the last surface is mine: leave it; else if the new surface
is mine: enter it". `keep` below is the surface status icon's keep set, mask 0xf150 (4, 6, 8, 12, 13, 14, 15).

- **Leave.** When the new surface is outside `keep` and the object's running light effect is mode 5, the effect is
  cleared (`0x3a8bd0(obj, 0)`).
- **Enter**, when the object has the behaviour's state (+0xf0):
  - good 12: object not converted (`+0x3a2 & 4` clear) and the surface's Defense or Damage mod != 0;
  - high 13: not converted and the FOW-reveal or fire-range mod != 0;
  - slow 14 / water 4: Speed_Mod != 0;
  - damage 15 / lava 8: Terrain_Damage > 0;
  - infantry 16: the surface has a Status_Icon_Name.
  Each then calls `0x5f0330(tint)` with GameConstants `Good_` / `High_` / `Slow_` / `Lava_` / `Infantry_Ground_Color_Tint`
  (+0x115c / +0x117c / +0x118c / +0x119c / +0x11ac).
- **Stay** (same surface): when no light effect runs (record +8 == 0), the same tests without the converted flag start the
  tint again.

`0x5f0330(behaviour, object, colour)`: `0x3a8bd0(obj, 5)` (Continuous_Smooth_Pulse), colour `0x3a8b70`, duration
`0x3a8ba0(obj, 1.0)`, start `0x39f2a0`. Mode 5 never ends by itself: the model colour pulses towards the tint once a
second until a leave clears it or another effect replaces it.

The same tests pick the surface status icon (`surface_status_icon`, docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md).
`Retreat_Color_Tint` (+0x116c) is not read here.

## Scale [M]

GameConstants keeps each tint as four floats. FoC writes bytes (`0, 255, 0`). The port divides by 255, as it does for
the other colour lists of this field type; the loader's own scaling is not read.

## FoC data

`0,255,0` / `0,0,255` / `255,255,0` / `255,0,0` / `0,255,255`. About 80 infantry types carry SurfaceFX entries with
good / high / slow / damage / infantry settings.

## Port

`ui::ground_tint_step` (ui/ground_tint.hpp) is the per-unit decision. The game host runs it every tick for each object
whose type names SurfaceFX, from the battle's surface status (`BattleReadView::unit_hud_status`).
