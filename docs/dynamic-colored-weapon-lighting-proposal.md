# Design proposal — Dynamic colored weapon lighting

**Add an opt-in weapon lighting pass for space battles.** Start with a green turbolaser that briefly lights the hull around its firing hardpoint, casts a moving patch of green across nearby ships or station structures, and flashes at the point of impact. The effect should be readable from the normal tactical camera and stay local during a full broadside.

## What players would see

| Light | Behavior |
| --- | --- |
| **Muzzle flash** | A short pulse at the firing hardpoint lights nearby armor and turret surfaces. Offset the light slightly along the firing direction so it sits outside the hull. |
| **Traveling bolt** | A small point light follows the same interpolated world position as the visible bolt. Surfaces brighten as it passes and return smoothly to their original lighting. |
| **Impact flash** | A short pulse at a confirmed hit lights the surface around the strike. A projectile that expires or disappears produces no impact flash. |

All three use the weapon’s color. The muzzle and impact can be brighter than the traveling bolt, with independent reach and intensity. The bolt’s existing glow still does the work of making the shot itself bright.

## Renderer integration

**Build the first version as an additive pass over selected opaque hull materials.** The Vulkan renderer already draws procedural lasers as transparent geometry and carries live projectiles with stable IDs and interpolated positions. Use those positions to build moving lights in the presentation layer. Add muzzle flashes from the firing event and impacts from confirmed hit events as those sources are wired in. The existing bombardment flash feeds scene-wide lighting, while this feature needs a world position and a finite radius for each light. [Projectile snapshots](../engine/render/include/alamo/render/sim_snapshot.hpp#L363) · [Laser rendering](../engine/render/include/alamo/render/lasers.hpp#L1) · [Bombardment lighting](../engine/render/include/alamo/render/bombard_flash.hpp#L1)

The weapon lighting module takes a list of point lights with a stable ID, position, linear RGB color, radius, and intensity. It selects lights that overlap each supported mesh’s bounds and redraws only affected meshes. Run the pass after stencil shadow darkening and before transparent effects and bloom. Match the opaque draw’s depth and sample coverage, leave depth and alpha untouched, and add a diffuse contribution based on the surface normal, base texture, and distance to the light. Fade smoothly to zero at the outer radius. [Battle render order](../engine/render/src/renderer_graph.cpp#L877) · [Vulkan blending](https://docs.vulkan.org/spec/latest/chapters/framebuffer.html)

The first technical check is whether the receiver draw can reproduce the original opaque draw’s position, skinning, and sample coverage. A mismatch can produce holes or bright edges as the camera moves. Prove that on one known hull material before adding more. Camera depth hides surfaces behind foreground geometry. The initial lights are unshadowed, so a light can still reach a visible surface through an intervening structure. Short radii limit where that shows up.

## Settings, mods, and performance

- **Player setting.** Add **Weapon Lighting** under advanced video options, off by default. When off, skip the light upload and pass. Keep light state in presentation so combat, saves, and replay data are unaffected.
- **Mod tuning.** Use optional profiles keyed by projectile type. A profile sets color, radius, and intensity per light type, plus duration for the two flashes. Ship a small set of stock profiles and let mods supply their own. Use an explicit color when the visible color comes from a texture. The existing procedural beam path can use a white vertex tint even when the bolt looks colored on screen. [Laser color handling](../engine/render/include/alamo/render/lasers.hpp#L41)
- **Fleet-battle budget.** Prototype with up to **32 active lights per view and four per receiver draw**. Treat those as starting caps. Rank by estimated visible contribution, break ties by stable ID, and retain comparable lights across frames to reduce flicker when volleys exceed the cap. Track CPU selection time, GPU pass time, and how often lights are dropped.

## First milestone and acceptance

Start with **one green turbolaser profile, one capital ship, and one nearby station**. Implement the traveling light first to prove that the pass can light both meshes and track the bolt while the camera pans. Then add muzzle and impact pulses and repeat the test in a fleet battle.

- From the tactical camera, a shot produces a visible, localized patch of color on the ship and nearby station, including when bloom is disabled.
- A confirmed hit flashes once. An expired projectile produces no flash, and disallowed or hidden effects reveal no information through lighting.
- Hull edges stay clean under MSAA, and flashes fade without conspicuous trails under TAA, FSR, and XeSS.
- An off-versus-on fleet capture reports frame times and light-budget drops. The disabled path matches the existing render in a controlled comparison.

The proposal assumes a **space-first rollout with selected opaque materials**. The rendering approach and light caps are prototype choices. The two results that should determine whether to expand coverage are clean depth matching on retail hulls and acceptable frame cost during a dense broadside.
