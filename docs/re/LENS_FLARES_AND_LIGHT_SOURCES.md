# Lens flares and light sources

Settles the `Flare` rows and the three `TacticalCamera` light rows of the tag ledger (#730). Source: the retail FoC
decompile (`corruption__StarWarsG.exe__07daeeaec9d1`); addresses are RVAs. It extends
legacy docs/re/MCX4_PRES_RE_ANSWERS_2.md "Flare rows" and legacy docs/re/MCX4_PRES_RE_ANSWERS_3.md Q8.

## 1. Lens flares

### Loading [H]

- `LensFlareTypeManager::System_Initialize` (0x4b250) loads `Data\XML\LensFlares.xml` through 0x482d30. Each
  `<LensFlare Name>` becomes an `alLensFlare` (ctor 0x7ab650), registered as a render-object prototype in the model
  manager (0x142ee0).
- `Parse_Database_Entry` (0x4831a0) reads each `<Flare>` into a 0x20-byte record that starts from fresh defaults:

| Tag | Offset | Default |
|---|---|---|
| `Diffuse` | +0x00 | 1, 1, 1 |
| `Radius` | +0x0c | 10 |
| `Fraction` | +0x10 | 0.5 |
| `Slot_X` | +0x14 | 0 |
| `Slot_Y` | +0x18 | 0 |
| `Num_Slots` | +0x1c | 4 |

### Who places one [H]

- No XML tag names a flare. An ALO proxy does: the proxy loader (0x12b920) asks the model manager for the proxy's
  name (0x142d70 → 0x1440f0, case-insensitive), which returns a clone of the registered flare.
- In FoC only the star domes `W_STARS_LOW`, `_MEDIUM`, `_HIGH`, `_CINE` and `_CINE_LUA` carry one (`LENSFLARE0`), so
  flares show in space tactical and in cinematics, never in galactic.
- The light's position is the proxy bone's world position, not the environment's sun angles.

### Drawing [H unless marked]

- One `alLensFlareTask` per frame in bucket 8 (Transparent) of the background scene, with its camera (near 10)
  [M: the scene is the dome's]. It is drawn after the dome, planets and nebulae and before the depth clear and the
  main scene, so ships draw over it.
- Effect `Engine\PrimAdditive` (ONE / ONE, no Z write, cull none), Z test ALWAYS, texture `lensflare.tga` (stage-0
  WRAP), world-space PrimVert quads.
- Placement (0x7abdd0): the light and the screen centre are unprojected onto the near plane; the quad centre is
  lerp(light, centre, `Fraction`) pushed one unit along the view direction. 0 is at the light, 1 at the screen centre.
- Size: ±`Radius` along the camera's right and up there, so `Radius` is world units at depth near + 1.
- Atlas: a `Num_Slots` × `Num_Slots` grid of the texture; the flare uses cell (`Slot_X`, `Slot_Y`), v down.
- Colour: `Diffuse` × intensity. The alpha byte is garbage, which the additive blend ignores [M].
- Visibility: c = cos(view direction, direction to the light), T = 0.5. Below T the intensity is cut to 0 at once;
  otherwise the visibility is smoothstep((c − T) / (1 − T)), times (4 − blocked) / 4 from four ray tests within one
  unit of the light into the background scene [M: what they hit].
- Fade (0x7abd10): the intensity rises to the visibility at once and falls to it by 2 × dt per update [M: dt].
- No option toggles flares [M].

### Port

`engine/render/include/alamo/render/lens_flares.hpp`. Differences: no ray tests (the port has no background-scene
ray query, so flares are never occluded); Z test LESSEQUAL, which passes the same way at near + 1.

## 2. Light sources

### Loading [H]

0x4b250 also loads `Data\XML\LightSources.xml` (0x488ec0): one `alLightSource` per `<LightSource Name>` (ctor
0x14a0b0), parsed by 0x489340 from the nine-entry descriptor table at 0x140a40570.

| Tag | Default | Lands at |
|---|---|---|
| `Intensity` | 1 | +0xfc |
| `Diffuse` | 1, 1, 1 | +0xf0 |
| `Radius` | 40 | +0x100 |
| `Falloff_Start` | 20 | +0x104 |
| `Auto_Destruct_Time` | 1 | +0x118 |
| `Auto_Destruct_Fade_Time` | 1 | +0x11c |
| `Blob_Radius` | 0 | +0x128 |
| `Blob_Color` | 1, 1, 1 | never copied (retail-unused) |
| `Blob_Intensity` | 1 | never copied (retail-unused) |

The field-table export filed `Intensity`, `Diffuse` and `Radius` under `TacticalCamera`
(`XML_FIELD_TABLE_SEGMENTS.md`).

### Who creates one [H]

- By name (0x488e00), from two type fields: `Explosion_Light_Source_Name` (0x29f810 clones the light at a spawn) and
  `Muzzle_Light_Source_Name` (0x54cb00 copies it onto the model's `<Muzzle_Bone>_NN_LIGHT` lights). No FoC type sets
  either.
- From a model: the ALO loader (0x142170) makes an `alLightSource` of each 0x1300 chunk (0x14b300: name in 0x1301; type,
  colour, intensity, radius, falloff start, hotspot and falloff angle in 0x1302) and the connections (0x12b920) attach it
  to its bone. Type 0 is a point light, 1 directional, 2 a spot. 7 FoC and 36 base-game models carry some.

### The dynamic-lights flag [H]

0x140a12504 gates the explosion light and the lights folded into objects. It is `DynamicLighting` of the active
`GraphicDetails.xml` setting (0x25d8e0), `No` in every stock setting. No player option sets it. Thrawn's Revenge, Fall
of the Republic and Revan's Revenge set `Yes` for their two highest settings.

### What a live light does [H]

- Objects: Intensity × Diffuse × the fade, folded into each object's light set (0x12be50 → 0x14af00); linear falloff,
  full up to `Falloff_Start`, zero at `Radius`. The distance is from the light to the object's origin, so a light reaches
  its whole model or none of it.
- With the flag on, only `EV_BIKE` and `RV_T2BTANK` of the stock models have a light in reach of their own origin. The
  others sit where the artist's scene left them, outside their radius.
- Terrain: no light term, only a blob of `Blob_Radius` when it is above 0 (0x14b660) [M: additive].
- Auto-destruct (0x14ac20): removed after `Auto_Destruct_Time`, fading over the last `Auto_Destruct_Fade_Time`; a time
  of 0 never destructs.

### Port

`engine/render/include/alamo/render/light_sources.hpp` can read the file and has the falloff and fade, but only its test
calls it. The model loader counts 0x1300 chunks for the connection indices and drops them. Nothing draws a light: with the
stock `DynamicLighting` retail draws none either. A mod that turns it on loses the lights in reach: a known gap,
which the load report does not list because `DynamicLighting` is an out-of-scope row (`docs/MODS.md`, graphic detail levels).
