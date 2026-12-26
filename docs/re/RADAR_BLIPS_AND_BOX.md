# Radar story blips, the camera-box blackout and the under-attack ping

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export and the disassembly (#320, 2026-11-24). Tiers: **[H]** read
directly, **[M]** inferred with good support, **[L]** guess. Addresses are image offsets from 0x140000000.

Follow-up: the under-attack ping and End_Control_Transition, #479.


All addresses are RVAs (image base 0x140000000). HUD = global 0x140b27f60, radar map = 0x140b2bcb0 (its +0 qword is the
radar render object, "R" below).

## 1. Lua Add_Radar_Blip art

**Answer [H]:** retail does not draw a model or a ring. It draws a CommandBarComponents.xml component, `radar_blip`
(component index 0x20f), on the radar, and that component pulses.

- Registration 0x5483fd: vtable 0x8934a0, call slot 10 = 0x6a6ac0 (Remove_Radar_Blip: vtable 0x893540, call 0x6a8bb0).
- 0x6a6ac0, tactical branch: `Add_Radar_Blip(where, name)`. Parameter 1 is any position source (0x4990b0). The object is
  kept only when parameter 1 is a game-object wrapper (0xa43b18); a plain position leaves it null. The id is the CRC32
  of `name` (0x215a30). Call: `0x2de700(HUD, pos, duration -1.0, id, 0, object)`.
  Galactic branch (mode 0): `Add_Radar_Blip(planet)` gives `0x3d01d0(HUD, planet, 1, -1.0)`, which flashes the
  planet's label component (vtable +0x120 with (1, 1, 0.5, 3)). There is no radar quad in galactic mode.
- 0x2de700 creates one record of 0x28 bytes in the HUD +0x2228 array:
  - component instance = `0x34b350(0x347b50(0x20f))`, the `radar_blip` component;
  - +8 the object; +0x10 the duration; +0x14 v = 255.0; +0x18 direction = 0; +0x1c the id;
  - +0x20 the persistent flag, set when the duration is exactly -1.
  - Placement 0x2fccb0: the world point goes through R's world box (0x268f80) into the radar component's screen rect
    (0x2f60a0), then sets the component position (0x352650). The blip is on the radar, not at the unit on screen.
- Art: `<CommandBarComponent Name="radar_blip">` in config.meg CommandBarComponents.xml:
  - Type Button, `Icon_Texture_Name i_radar_focus.tga`, Scale 1.0, Base_Layer 5, No_Shell, no Size, no Color;
  - the MT_CommandBar.mtd entry for `I_RADAR_FOCUS.TGA` is 30x30 at (1625, 226).
  - So the size is 30x30 atlas px times the scale below [M: the size pipeline is the port's `component_art_size`].
- **Pulse [H], 0x315c40, every HUD update (0x301c69, dt in seconds as the radar events use it):**
  - non-persistent records lose dt from their duration; a record whose duration reaches 0 is freed;
  - v ping-pongs between 0 and 255 at 1024/s:
    - falling: `v = clamp(v - 1024 dt, -255, 255)`, and when v <= 0 the direction turns rising and v = -v;
    - rising: `v = clamp(v + 1024 dt, ...)`, and when v >= 255 the direction turns falling;
  - the component (getter 0x34c290 = comp +0x148) gets alpha byte +0x38 = (int)v, and scale +0x30 = v / 512 + 0.5;
  - +0x38 is the alpha: the colour setter 0x351930 writes r/g/b to comp +0x181..+0x183 and a to +0x180. +0x30 is the
    size multiplier (size / 2 * scale, e.g. 0x655440).
  - Period about 0.5 s. The alpha swings 255 to 0 and back, and the size swings 1.0x to 0.5x.
  - The start is 255 and falling.
- The position follows the object every frame (object +0x78/+0x7c). Nothing tests visibility or fog.
- **Removal:**
  - Remove_Radar_Blip (0x6a8bb0) runs `0x2ff240(HUD, crc)` and removes only the first record with that id.
  - Add does not upsert: a second Add of the same name adds a second record.
  - When the game object is removed from the object manager, 0x2a6a00 (at 0x2a6da1) calls 0x2e9d60, which drops every
    record that holds it [M: 0x2a6a00 is the object-removal path].

**Port today:**
- engine/apps/game/include/alamo/game/radar_feed.hpp:18-19 marks the gold ring as a `[port]` stand-in.
- engine/ui/src/tactical_hud.cpp:826-836 draws a 1 s gold ring plus a dot.
- engine/ui/src/hud_radar.cpp:324 `RadarEvents::set_marker` upserts by name, and a dead object's blip is kept.

**Change:**
- `RadarEvent` gains `float v = 255; bool rising = false;`. `RadarEvents::update(dt)` steps the rule above for every
  event that has `marker` set.
- tactical_hud.cpp:829 drops the ring. It draws `add_atlas_quad(dl_, layer_of(radar_blip), Alpha, *atlas_,
  "i_radar_focus.tga", c, component_art_size(radar_blip) * (v / 512 + 0.5), 1.0, Rgba8{255, 255, 255, (uint8_t)v})`,
  with the tint white [M].
- Optional [H]: drop the upsert (append, remove the first match), and drop the blip when the object is removed instead
  of keeping it.
- Test (alamo_ui_hud_tests):
  - a marker after update(0.125) has v = 127 and is falling;
  - a further update(0.25) takes v to 127 - 256 = -129, which reflects to v = 129, rising;
  - the draw uses i_radar_focus.tga at 30 * (v / 512 + 0.5) and alpha (int)v.

## 2. Blackout outside the camera box

**Answer [H]:**
- The test reads R's box, not the camera directly (0x359bc1..0x359bec): centre R+0x88/+0x8c, half extents
  R+0x94/+0x98 (and +0x9c).
- A texel is opaque black (0xff000000) when the half extents are non-zero and the texel's unclamped world point has
  `|x - cx| > hx || |y - cy| > hy`.
- The order is: cell outside grid (transparent) first, then this test, then water and the class rule.
- R's box is filled by the land activation 0x3b7af0 through mode vtable slot 0x2b0 = 0x35f140, before the picture
  build 0x358b00 runs:
  - 0x2cea10 returns camera +0x10F and copies camera +0x110..+0x124 and +0x128..+0x13c;
  - 0x26a640 stores those blocks at R+0x70 and R+0x88;
  - **when +0x10F is 0, 0x35f140 zeroes the half extents first, so nothing is black.**
- With +0x10F set, 0x35f140 also makes R's world rect (0x26a570, R+0x60..+0x6c) a square: centre (cx, cy), half side
  max(hx, hy).
  - That rect is what 0x268f80 / 0x26af80 map through, so radar events and story blips use it [H] (unit blips use it
    too [M]);
  - so on a non-square map the radar shows black strips beside the playable box.
- **Where +0x10F is set:** only 0x2d0350 writes it (= 1), copying (A, B) into camera +0x110 / +0x128. Its callers:
  - 0x3b9653, the land map loader 0x3b8cd0, called with B = land mode +0x418 (centre) / +0x424 (half);
  - 0x4d8694, the space loader, which builds no picture.
- In 0x3b8cd0, B comes from **.ted chunk 0x103 mini-chunks 05 and 06**, two vec3 corners: centre = midpoint, half =
  |difference| / 2.
  - The same box marks cells outside it Obstacle (0x59f110).
  - B is computed only when both corners are non-zero.
  - The 0x2d0350 call itself is unconditional when the mode has a camera, so on land +0x10F is always 1.
  - The box is not chunk 0x10C and not a camera XML. The tested box is the look-at box (+0x128 / +0x134), which equals
    the land playable box.

**Port today:**
- engine/ui/include/alamo/ui/hud_radar.hpp:117 has the `[port] Not applied` note.
- engine/apps/game/app/app_screens.cpp:751 `radar_world_box` and engine/apps/game/app/app_hud.cpp:905-908 use the
  playable rect as is.

**Change:**
- `RadarTerrainSource` gains `bool box = false; float box_cx, box_cy, box_hx, box_hy;`.
- In `radar_terrain_rgba`, after the in-grid check, an outside-box texel (unclamped point, strict `>`) gets {0, 0, 0, 255}.
- `radar_land_terrain` passes the land playable box (`MapData::playable_box`, 0x103 05/06).
- Land `radar_world_box()` and `hf.map_min/max` become the square around the playable box. Space stays as is: no
  picture, and its R rect also goes through 0x35f140, but that is out of scope here [M].
- Tests:
  - (hud) a grid in-range texel outside the box is opaque black; one inside keeps its class colour; an off-grid texel
    stays transparent even outside the box;
  - (game) playable 0..200 x 0..100 gives a world box of [0, 200] x [-50, 150].

## 3. Under-attack ping

**Answer [H]: yes. Retail pings the radar when a local (or allied community-property) base object is attacked.** It
does not use a RADARMAP.XML event.

- The RADARMAP event API is 0x355ca0 (by object, name string) and 0x355b80 (by position). Both reach the core 0x355e00
  with the CRC of the upper-cased name. Every caller:
  - 0x41aa2: GameConstants GUI_Movement_Click / Double_Click / Attack_Movement_Click_Radar_Event_Name
    (0x140b15a10/a30/a50 = +0x210/+0x230/+0x250);
  - 0x3a2585 and 0x61c830: Interdict_Activated;
  - 0x402be5: Galactic_Build_Complete_Planet_Ping;
  - 0x4367e5: the spawned beacon type's Beacon_Radar_Map_Event_Name (+0x1798);
  - 0x501bee: Begin_Control_Transition_Radar_Event (+0x1758);
  - **0x500f30: End_Control_Transition_Radar_Event (+0x1778).** It plays in 0x500e30, the capture-point owner change,
    when the local player is allied with the old or the new owner (0x2823e0, relation 0 [M]). The port now raises it
    from app_hud.cpp when a capture point changes hands (mcx4 t14; checked for #479).
  - 0x58cf16: DEFAULT_UNIT_DIE.
  - None of these is on an attack path.
- The under-attack ping goes through the **HUD blip record 0x2de700**, not a RADARMAP event. Land 0x3ba180 (call
  0x3ba394) and space 0x4d8ae0 (call 0x4d8cf4) handle the combat notification (attacker, victim). This is
  legacy docs/re/AUDIO.md 9.8; its "size 4.0" is wrong, the 4.0 is the duration. The rule:
  - the mode countdown (land +0x414, space +0x3c4) is 0, and the attacker is hostile to the victim's owner (0x39a4e0);
  - the victim is a base object: land behaviour slot +0x391 DUMMY_GROUND_STRUCTURE or +0x394
    DUMMY_LAND_BASE_LEVEL_COMPONENT; space +0x38e DUMMY_STAR_BASE or +0x392 DUMMY_ORBITAL_STRUCTURE;
  - the owner is the local player, or an ally with type +0x27 (Is_Community_Property);
  - then the countdown = FPS * Audio `Delay_Between_{Land,Space}_Base_Attack_Announcement_Seconds` (0x140b30324 /
    0x140b30320 = Audio +0x1c4 / +0x1c0, vanilla 60);
  - **if** the local faction has `SFXEvent_{Land,Space}_Base_Under_Attack_Announcement` (+0x6e0 / +0x6d0), it plays
    (0x2d5290) **and** runs `0x2de700(HUD, victim pos, 4.0, id 0xffffffff, 0, object null)`.
- The result is the same pulsing `radar_blip` (i_radar_focus.tga) as part 1, at the victim's position at hit time. It is
  fixed (it does not follow) and lasts 4.0 s.

**Port (#479):**
- `GameAudio::combat` returns true when the announcement fired: cooldown passed, then the faction tag present. The
  cooldown restarts either way, as retail sets the countdown before the tag test.
- `GameAudioHost::combat` then queues the victim position. The app takes the queue after it plays the tick's batch and calls
  `RadarEvents::ping(x, y, 4.0)`: an unnamed, non-persistent marker that pulses like a story blip.
- Tests: alamo_game_audio_host_tests and alamo_ui_hud_tests.
- [port] The ping rides on the audio host. A build or run without audio (GameAudioHost inactive) gets no ping; retail
  pings whether or not the sound can play.


## Open

- The default RGB tint of `radar_blip`: the XML has no Color, white assumed [M].
- The exact canvas size of a Size-less Button (30x30 from the atlas) [M].
- The defaults of land mode +0x418/+0x424 when a map lacks 0x103 corners [L]. The vanilla maps have them.
- The meaning of diplomacy relation 0 in 0x2823e0: settled by #1069 below. The test is player +0x370[other] == 0, where
  0 is friendly, 1 enemy and 2 neutral (TACTICAL_COMBAT §2.10) [H].

## Use_Event_System and the guide rectangle (#727)

- **`Use_Event_System`** (RadarMapSettings +0x51d, FoC `Yes`) [H]:
  - the constructor `0x355650` sets it to 1;
  - the event add `0x355e00(radar, type_id, position, ...)` places an event only when `DAT_140b155c4` is 0 and this flag
    is set. What `DAT_140b155c4` is (set to 1 by `0x22f10`, cleared by `0x16fa0` / `0x22bf0` / `0x22d80`) is not traced [M];
  - the story blips and the under-attack ping use the `radar_blip` component (sections 1 and 3), not this add.
  - Port: `RadarSettings::use_event_system`; `RadarEvents::add` places nothing when it is off.
- **`Space_Is_Guide_Rectangle` / `Land_Is_Guide_Rectangle`** (+0xc0 / +0x130, FoC `No` for both) [H] (#1252):
  - read by the camera-box draw `0x358ea0`: land mode uses +0x130, space mode +0xc0;
  - the Ghidra decompile drops a block here. The disassembly (0x35925c-0x3592f9) shows what happens with the flag set:
    the draw takes the min and max over the four ground-projected corners and rewrites them as the axis-aligned
    bounding rectangle: (min x, max y), (max x, max y), (min x, min y), (max x, min y). The zeroed z of corners 0 and 3
    is part of that rewrite;
  - in `0x26a310` the third float is the corner's height. It feeds only the centroid z (+0x4b0, no reader found [M]),
    and the box draw `0x26b700` uses only x and y [H];
  - Port: `RadarSettings::land_guide_rectangle` / `space_guide_rectangle`. With the flag set, `radar_guide_rectangle`
    boxes the `tactical_radar_footprint` polygon. With it clear, which is FoC's case, the footprint is drawn as before.

## Space radar field size and the neutral pads (#1069)

Read with capstone on retail FoC x64 `StarWarsG.exe` (2026-12-03). Checked against The Maw skirmish map
(`_MP_SPACE_THEMAW.TED`) and the retail capture `docs/evidence/ui-retail-2026-12-02/retail-space-radar-asteroids-zoom.jpg`.

**Field disc size [H].** The semi-axes are 0.5 x the model box's HALF extents, without Scale_Factor. That is a quarter
of the box's full extent.
- The field list 0x362580 handles each Is_Asteroid_Field / Is_Ion_Storm / Is_Nebula object (type +0x54 / +0x57 /
  +0x56):
  - it calls ModelClass (obj +0x2a0) vtable +0x60 (0x264a10), which reads the alHModel box (0x12c660, +0x108..+0x11c);
  - it copies the 6 floats to record +0x10..+0x24 of a kind-3 record of 0x54 bytes (0x356410 copies it as is).
- The box is (centre xyz, half extents xyz). 0x12e313 writes +0x108 = (min + max) x 0.5 and +0x114 = |max - min| x 0.5.
  The min / max run over the model's sub-objects in its current bone pose.
- The draw 0x268fb0 takes semi-axis x = |record +0x1c| x 0.5 and semi-axis y = |record +0x20| x 0.5 (the constant at
  0x8007c0 = 0.5), in world units through the radar's world rect, then rasterises with FUN_1407d5cc0.
- Scale_Factor (type +0x658) is not applied to a field. The other branch of 0x362580 (kind 0, type +0x3e) does multiply
  by it, so the box itself is unscaled.
- The port before this fix: semi-axis = the half extent x Scale_Factor, twice retail's on The Maw.
- [M] The port's box is the bind-pose bounds of the default-drawn meshes (`GpuModel::drawn_bounds`); retail's is the
  current-pose box over every sub-object.

**The four extra dots [H].** On The Maw they are the four neutral `Defense_Satellite_Laser_Pad` build pads at about
(+-1500, +-1500).
- The pads have `Is_Visible_On_Radar` and no `Radar_Icon_Name` (type +0x16f8, length +0x1708 = 0).
- In the blip draw 0x35b4d0 such a blip is the `Radar_Blip_Size` dot (type +0x1d5c, default 2.0 from 0x368b74):
  0x359a90 -> 0x26add0 writes 1 or 2 x 2 texels into the radar's locked texture (R +0x470).
- Retail drops them because they are fogged. 0x35b4d0 skips an object whose render object is hidden (0x264cb0: render
  +0x30 bit 0) unless the type has `Visible_On_Radar_When_Fogged` (+0xdf).
- HIDE_WHEN_FOGGED hides the pads' render object in the fog. FOW_Object_Hidden 0x35f470:
  - needs HIDE_WHEN_FOGGED (obj +0x34b) or TEAM (+0x348);
  - exempts an object with REVEAL (+0x34a) only when it is allied with the viewer: 0x39a230 -> 0x2823e0, player
    +0x370[other] == 0;
  - the Is_Neutral player is relation 2 (TACTICAL_COMBAT §2.10), so neutral REVEAL objects hide in the fog.
- RevealObject 0x35d1b0 uses the same 0x39a230 test, so a neutral REVEAL object reveals nothing for anyone.
- The port's fog relation table was `is_enemy ? 1 : 0`, which made relation 2 allied. The neutral pads and sensor pods
  therefore never hid and kept their blips. The table is now `relation == 0 ? 0 : 1`.
- The skirmish mining pads (`Mineral_Extractor_Pad`) keep their icons in the retail capture although they are fogged too.
  [M] Their type has `Initial_State_Visible_Under_FOW` / `Last_State_Visible_Under_FOW`, so their render object stays
  drawn as the fog's last state. The port keeps the blip of a fog-hidden object the renderer draws as a fog ghost.
- `N_Remote_Sensor_Pod` (neutral, REVEAL, HIDE_WHEN_FOGGED) has no blip in the capture either. It sits inside the left
  and right fields.

## The dark disc at The Maw: the radar fog's rows (#1143)

Read from the captures `docs/evidence/ui-retail-2026-12-03/retail-1069-maw-radar-1080p-zoom.jpg` and
`port-1069-maw-radar-after-1138-zoom.jpg`, and from the port's code (2026-12-03). The retail fog layer's code is not read.

- **What the disc is [M].** The local player's seen area. In space the radar's base is the opaque SPACE terrain colour
  (0x2696f0, #1069), and the fog lays the lighter `Space_FOW_Color` (25, 66, 120, 100) over the fogged cells. The cells
  the player sees keep the darker base, so at the battle start retail shows one dark disc around the player's fleet and
  station. It is not a black hole: the port draws no black-hole object on the radar, and its disc comes from the fog
  alone.
- **Why the port showed it at the bottom-left [H].** `terrain::FowGrid` and `FogRenderer::processed` keep row 0 at the
  box's max-y edge. `ui::RadarImage::build` read the fog with row 0 at min y, so the seen area was mirrored north to
  south. Its centre in the port capture is the mirror of the player's base. Land radars had the same flip.
- **Why the port showed none before #1138 [M].** The neutral REVEAL objects then revealed for every player and cleared
  the fog over the whole map, so no cell got the fog colour.
- The fix: `RadarImage::build` takes the fog in the FowGrid order, on the space path and the land path (`fog_box`).
