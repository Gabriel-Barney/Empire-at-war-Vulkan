# User bound box (#1237)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [L] guess, [port] a port choice. Read by lane-b, 2026-12-06 run.

## Fields

`GameObjectType` `User_Bound_Min` and `User_Bound_Max` are 3-vectors, defaulting to (0, 0, 0).

## Readers [H]

- Both model create (0x3a4820) and model swap (0x3be4b0) test the type's `User_Bound_Min`.
- When it is not (0, 0, 0), they call 0x12db90 with (min, max). That sets the render model's bound box override, replacing the box computed from the meshes.
- The overridden box is the one the model's culling and distance tests use, so a type can be kept visible, or faded, by a box larger or smaller than its geometry.
- [M] Only the min is tested. A type that sets just the max is ignored.

## Port

- `SnapshotTypeTable` reads both vectors. `has_user_bounds` is set when the min is not zero.
- `SimInstanceBuilder` copies the box to `Instance::user_bounds`.
- `renderer_draw.cpp` uses that box in place of the model's bounds for the frustum, fade-distance and LOD tests.

Test: `render/tests/test_render_r5.cpp` (`test_stealth_builder`).
