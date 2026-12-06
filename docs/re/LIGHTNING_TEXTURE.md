# Lightning texture repeat and scroll (#732)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [L] guess, [port] a port choice. Read by lane-b, 2026-12-06 run.

## Fields

| Tag | Record offset | Setter | FoC XML |
|---|---|---|---|
| `Texture_Scroll` | +0xe8 | 0x7b4450 | 0 everywhere except `Kessel_Mouse_Droid_Hack` (50) |
| `Texture_Repeat` | +0xec | 0x7b44b0 | 0 everywhere except `Kessel_Mouse_Droid_Hack` (1) |

## Where they are read [H]

- **Bolt creation (0x7dd1dc).** Copies the effect record's repeat and scroll into the bolt's strip, at strip +0x150 and +0x154.
- **Strip vertex build (0x7b3bf0).** V along the bolt runs from 0 to a tiling factor:
  - the tiling factor is the bolt's length / repeat;
  - when repeat is 0, the factor is 1, so the texture is stretched once over the bolt.
- **Strip update (0x7b3740).** The texture offset along the bolt is frac(scroll × t). t is the bolt's age.
  - That t is the bolt's age is [M]. The axis, along the bolt (V), is also [M]: the same coordinate the tiling uses.

## Port

`render/src/beams.cpp`:

- `LightningStyle::texture_repeat` and `texture_scroll` are parsed from the effect record.
- `lightning_strip(..., repeat, v_offset)` sets V = s × tiling + v_offset, where s runs 0..1 over the points and tiling = arc length / repeat (1 when repeat ≤ 0).
- `lightning_scroll_offset(scroll, age)` = frac(scroll × age).

Tests: `render/tests/test_render_beams.cpp`.
