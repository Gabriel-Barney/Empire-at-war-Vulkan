# Galactic corruption lines (#1215)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [L] guess, [port] a port choice. Read by lane-c (2026-12-05 run, notes on issue #1215) and ported by lane-b.

## GameConstants

| Tag | Retail default (ctor 0x2c91c0) | FoC XML | Meaning |
|---|---|---|---|
| `Corruption_Line_Radius` | 10.0 | 12.5 | radius of the spawn tube at both ends |
| `Corruption_Line_Start_End_Offset` | 25.0 | 18.0 | gap kept clear at each planet |
| `Corruption_Line_Grow_Seconds` | 5.0 | 7.0 | time for a new line to grow complete |

Their only reader is 0x3fbfe0 [H] (asm 0x3fc372, 0x3fc4a2, 0x3fc4ca). It is called from the galactic planet render update 0x3fe1b0.

## Which planet pairs get a line (0x3ff230) [H]

One `Corruption_Particle_Line_Name` particle per pair of A* neighbours that are both corrupted. A* neighbours are planets joined by a trade route, or within `MaximumFleetMovementDistance` (the graph 0x3ef2d0).

The builder runs on events, not every frame: a corruption is applied, removed, finishes its transition, or a game loads. When either end's corruption type returns to -1, the line goes. The observable pair set in normal play is [M].

The line's origin end is the planet that corrupted later. [port] The port takes the lower planet row, since the tube is symmetric end to end.

[port] The port also hides a line when either end is fogged, or when the trade route linking the pair is hidden. Retail tests no fog here [H].

## Placement and growth (0x3fbfe0) [H]

When a line is created (fraction -1), and after a load fix-up (the dirty byte), it is placed from d = target - owner:

- local Z (column 2 of the 3x4) = d / |d|;
- the X / Y columns are any orthonormal basis around it;
- the origin = owner + dir x `Start_End_Offset`;
- the length = |d| - 2 x `Start_End_Offset`, not clamped.

Every frame, `0x172df0(system, fraction, Radius, length)` overrides each emitter's private spawn-shape copy (made by 0x1619b0): kind 5, +0x28 radius, +0x30 length, +0x34 fraction. The fraction then grows by 1 / (fps x `Grow_Seconds`), capped at 1. The fraction is render data and is not saved: after a load every line grows again from 0.

## Spawn shape kind 5 (0x1a5260 case 5) [H]

It uses the cylinder fields (radius +0x28, surface byte +0x2c, height +0x30) and the fraction in point.x (+0x34). The fraction defaults to 1 and is never read from the file.

```
angle = U * 2 pi
s     = U * fraction / 2;  if U < 0.5: s = 1 - s
rmax  = (2s - 1)^2 * radius          # full radius at both ends, 0 in the middle
r     = surface ? rmax : U * rmax    # linear, not sqrt
pos   = (-r sin(angle), r cos(angle), s * length)
```

The line therefore grows from both ends toward the middle and is complete at fraction 1. The culling reach is kind 4's: sqrt(radius² + length²) (0x1a59e0).

## Port

- `render/particles`:
  - `shape_kind5_sample` (particle_data) mirrors the sampler, and `particles.hlsl` `sample_shape` has the same kind-5 branch.
  - `ParticleWorld::set_line_shape` / `ProxyAttachments::set_effect_line_shape` is the 0x172df0 override. It is carried to the GPU in the update record's colour slot, flag `kELineShape`.
  - `bounds()` adds the tube's reach.
- `render/galactic`:
  - `galactic_corruption_effects` places the lines.
  - `GalacticCorruptionLineGrowth` keeps the per-line fraction, advanced on the galactic view's wall-time step (`dt / Grow_Seconds`).
- Aside (not changed): retail kinds 3 and 4 also scale the radius by a plain uniform draw, where the port uses cbrt / sqrt.
