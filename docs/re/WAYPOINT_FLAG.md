# Waypoint flag model (#1247)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [L] guess, [port] a port choice. Read by lane-b, 2026-12-06 run.

## GameConstants

| Tag | FoC XML | Meaning |
|---|---|---|
| `WaypointFlagModelName` | `w_waypoint_beacon.alo` | the model placed at each waypoint of a unit's waypoint line |

## Reader: the HUD waypoint draw (0x3e240) [H]

The waypoint lines and flags have the same gate: the HUD draws them only while `FUN_14020e290` or the flag at 0x140b29fc4 is set. Otherwise the scroll at +0x920 resets and nothing is drawn.

1. The flag model is loaded once, from the GameConstants string at 0x140b158d0, through 0x25ec10. The result is cached at HUD +0x918; when the load fails, nothing is drawn.
2. For each selected unit's waypoint list (0x41b940 fills the points), the segments are walked from the last point back to the first. For each segment:
   - 0x3e9e0 draws the line piece (render/waypoint_lines.hpp);
   - a render object is made from the cached model (its vf +0x20). Its transform is identity rotation, scale 1, translated to the segment's later point (vf +0x28), and the object is added to the scene (scene vf +0x28) and to the HUD list at +0x900.
3. Every point gets a flag except the first, which is the unit's own position.
4. The next frame's 0x3e8b0, called first in 0x3e240, clears the previous frame's list.

The point heights are the waypoint list's own. [port] The port's line points are lifted 1 unit above the terrain on land (0x3e9e0), so each flag is placed that lift lower: on the ground.

## Port

- `render::waypoint_flag_transforms(line, drop, out)` returns the flags' transforms.
- `BattleView` reads `WaypointFlagModelName` at start. `set_waypoint_lines` collects the flag transforms. `prepare` adds one model instance per flag through `StreamedSimModels::named_model`, which streams the model like a `Model_To_Attach`.

Test: `render/tests/test_render_beams.cpp`.
