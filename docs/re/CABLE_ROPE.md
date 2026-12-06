# Cable_Ability rope (#1294 slice 6)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [L] guess, [port] a port choice. Read by agent-732, 2026-12-06.

The Snowspeeder's tow cable is an `al3DCable` render object: a Verlet particle chain attached to the user's model. The
simulation side of the ability (states 3 / 4 / 5, the trip and the hold) is in `tactical/abilities` (r3g t04, #44); this
page covers the rope and the five rows it reads.

## Fields (CableAttackAbilityClass, constructor 0x6f22f0 [H])

| Tag | Offset | Default | FoC `Cable` (GROUNDVEHICLES.XML) | Read by |
|---|---|---|---|---|
| `Drop_Phase_Duration` | +0x184 | 180 | 110 | 0x6f3180 |
| `Pull_Phase_Duration` | +0x188 | 180 | 140 | 0x6f3180 |
| `Paralyze_Phase_Duration` | +0x18c | 70 | 300 | 0x6f3800 |
| `Cable_Length_Fraction` | +0x190 | 0.5 | 0.62 | 0x6f3180 → 0x7b0180 |
| `Cable_End_Speed_Fraction` | +0x194 | 0.5 | 2.0 | 0x6f2490 |
| `Cable_Width` | +0x198 | 5.0 | 2.5 | 0x6f34d0 → rope +0x148 (strip +0x28) |
| `Cable_Fadeout_Time` | +0x19c | 5 | 5 | never read |
| `Cable_Texture_Name` | +0x1a0 | `W_Cable.tga` | `W_Cable.tga` | 0x6f34d0 → 0x7b43b0 |
| `Cable_Render_Mode` | +0x1c0 | 2 | `ALPHA` | 0x6f34d0 → rope +0x150 (strip +0x30) |

`Cable_Render_Mode`'s converter (0x4b) gives the Engine prim mode: 0x7b4200 passes strip +0x30 to the draw 0x1805b0, whose
0x182ac0 picks 0 `Engine\PrimOpaque`, 1 `Engine\PrimAdditive`, 2 `Engine\PrimAlpha`, 3 `Engine\PrimModulate`, ... [H]
(the order the materials are loaded in). That the names are the prim mode names (`ADDITIVE`, `ALPHA`, ...) is [M]: the
default 2 is `ALPHA`, FoC's value.

## The rope (al3DCable 0x7afc90 .. 0x7b1de0) [H]

- **Particle** (0x48 bytes): position, previous position, acceleration, a pinned byte (+0x24). **Link**
  (`DistanceConstraintClass`, 0x7b3080): two particles and a rest length; each unpinned end moves half the error.
- **Add a point** (0x7b0180): nothing when the point is closer than 5 to the last one; else a new particle, linked to the
  last with rest = their distance × the fraction argument.
- **Update** (0x7b1800, the render object's update with the frame time): age += dt; every particle's acceleration = the
  rope's gravity; Verlet `x' = x + (x - prev) × 0.99 + a dt²` on the unpinned ones (0x7b2200); then 4 times: every link,
  then every collision body against every unpinned particle.
- **Ground plane** (`PlaneCollisionBodyClass`, 0x7afbc0): normal (0, 0, 1) at the target's z + 20 when the cable starts;
  a particle at or under it goes to 0.5 under it.
- **Colour** (strip update 0x7b3740): white (the rope's start colour) to (0, 0, 0, 0) by age / fade while fade > 0; white
  while it is 0. Once faded, a rope marked fading (+0x288) is removed.
- **Draw**: the lightning bolts' strip (0x7b3300 / 0x7b3bf0 / 0x7b4200) over the particles, only with more than two
  (0x7b3b90). 0x7b3bf0 writes the along coordinate (tiling × s, the tiling 1 with repeat 0) into tu and 1 / 0 across into
  tv; `W_Cable.tga` (64 × 64) is an opaque band across V.

## The ability's services

- **Start** (0x6f34d0): a particle at the user, pinned; width, texture, render mode copied in; the target's `Cablebox`
  box and the ground plane added and gravity set to -10 (0x6f3b80 with its last argument 1; DAT_140a44a90 = -10.0 in the
  binary); the end pulled once (0x6f2490).
- **End pull** (0x6f2490): moves a particle towards the target in XY (its z kept) by at most
  `max speed × 0.2 × Cable_End_Speed_Fraction`, the max speed being the user's effective one (0x370f00). For the far
  particle while wrapping, half that step, sideways: the unit vector 0.9 across the line to the target plus 0.1 along it,
  on the side +0x154 names.
- **Drop / pull** (0x6f3180, state 3): counter + 1; the box updated; the end pulled. While counter < Drop: a point at the
  user (fraction `Cable_Length_Fraction`, pinned), the previous one unpinned (never particle 0). Until Drop + Pull: the
  last particle pinned at the user, particle 0 pinned. At Drop + Pull: the last particle unpinned, state 4. The first
  service records +0x154: 1 when the target is right of the user's heading (the locomotor's direction × 100).
- **Wrap** (0x6f3800, state 4): the end pulled, the last particle pulled round the target; past 30 services the fade is
  set to 70, then the hold (state 5) or the trip (state 6: fading, the plane removed).
- **Hold** (0x6f2d50 state 5): both pulls each service until the counter runs out.
- **Lost**: the user stops circling while dropping (0x6f2a30: fading, both ends unpinned, the bodies removed; the fade
  stays 0) or the target is gone (fade 35, the plane removed).

## Port

`render/src/cables.cpp` (`CableRope`, `cable_chase`, `cable_side`, `CableAnimator`), drawn by the beams renderer
(`beams_draw.cpp`, `Engine\PrimAlpha` for every mode but `ADDITIVE`):

- The fields are read per special by `BeamStyleTable::build`. The snapshot lists a kind-27 beam per applied cable with
  its state and counter (`AppliedSpecialView`) and the user's `UnitView::max_speed`.
- [port] The rope steps once per sim tick with dt = 1/30 s, after that tick's service; retail updates it per frame.
- [port] The target's `Cablebox` collision box is not modelled: the rope does not wrap round the walker's model.
- [port] A cable that ends while dropping fades over 35 s (0x6f2a30 would leave it unfaded); one that ends after the wrap
  fades over 70 s with both ends free.
- The lightning bolts use the same strip, but the port's `lightning_strip` puts the along coordinate in V
  (docs/re/LIGHTNING_TEXTURE.md, [M]); 0x7b3bf0 writes it into tu, so that choice looks swapped. The cable passes
  `u_along`.

Tests: `render/tests/test_render_beams.cpp` (`test_cables`, and the GPU part draws a rope).
