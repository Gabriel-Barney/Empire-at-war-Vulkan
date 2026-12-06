# The reinforcement-point region rings (#731)

Retail FoC x64 `StarWarsG.exe`, read 2026-12-05 / 06 (lane-b #731). RVAs from image base 0x140000000.
**[H]** read and cross-checked, **[M]** read with one inferred link.

## When a ring shows

`ReinforcementPointBehavior` vf6 `0x53d860` runs per reinforcement point. Its blob exists when the object's ground blob
record (+0x1a8, its +8) is set.

- **Shown [H]** while the point is allied to the local player (`0x39a230(obj, local, 0)`, the same relation test as the
  land drop radius, `0x2823c0`) and either:
  - the reinforcement list `i_main_reinforce` (component 0x218) is shown (`0x2f9c30` on the HUD, docs/re/TACTICAL_HOTKEYS.md); or
  - the input owner's held object (mode +0x30) belongs to the local player (+0x1c == local). The same field is the
    "held object" of `0x3400b0` (+0x1c != -1), which blocks the reinforcement list while a reinforcement is held, so this
    is the local player placing a reinforcement **[M]**.
- **Land only [H].** The ground blob builder `0x38cd10` and the free `0x3a5630` act in mode 1 (land) only.

## On show [H]

- Light effect: `0x3a8bd0(obj, 5)` (Continuous_Smooth_Pulse), colour `0x3a8b70(obj, &DAT_140a436b8)`, duration
  `0x3a8ba0(obj, 3.0)` (`0x1408007d8` = 3.0), started `0x39f2a0`. `DAT_140a436b8` is 2.0, 2.0, 2.0, 0.0 in `.data`; it has
  one reference (this LEA) and no writer, so it is a constant. The model's colour multiplier pulses between 2 and 1.
- Ring: `0x427410` resolves GameObjectType `Reinforcement_Region_Blob_Name` (+0x1e00) in the blob registry `0x140b2f170`;
  `0x38cd10` makes a terrain blob at the object with that material, side 2 x `Reinforcement_Enabling_Radius` (+0x1e20),
  white.

## On hide [H]

`0x3a8bd0(obj, 0)` clears the light effect and `0x3a5630` frees the blob.

## FoC data

MARKERS.XML: the four reinforcement-point markers use `Reinforcement_Point_Radius_Overlay` (`i_circle01.tga`, ALPHA).

## Port

`ui::ReinforceRegions` (hud_world.hpp) decides the rings and the start / stop of the effect each frame; the game host
feeds it the battle snapshot's objects and draws the rings as land selection blobs.
