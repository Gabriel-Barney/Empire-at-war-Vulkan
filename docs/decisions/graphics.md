# Graphics

Graphics options, upscalers, textures, terrain and shadows. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Graphics and display

Gabriel, 2026-10-28 (later rows dated). Port features beyond the original. Presentation only, never read by the sim;
marked `[port: Gabriel]` in code. Most are settings on the Display or
Graphics page. Three have no setting: refresh-rate interpolation is always on in live play and real-time benchmarks,
galactic Hor+ always applies above 4:3, and the frame is always drawn in 16 bits per channel and dithered for display.

- **Refresh-rate aware:** views interpolate between the last two sim snapshots (render alpha from tick timing), so
  motion is smooth at any refresh rate instead of stepping at 30 Hz.
- **V-sync mode:** FIFO (standard) or Mailbox (low latency); V-sync off asks for Immediate and falls back to
  Mailbox, then FIFO. Mailbox falls back to FIFO where the device lacks it, and the Display dialog shows the mode in use.
- **Frame rate cap:** Off, the display's refresh rate, or a custom 20 to 500 fps; works with V-sync on. With V-sync (FIFO) a
  cap at or above the refresh rate is left to the display (2026-12-25, #2009): a second clock at the same rate drifts against
  it and shows frames twice.
- **Anti-aliasing list** (2026-11-13): the original's D3D9 back-buffer MSAA was never ported; the list is one exclusive
  choice of Off, SMAA, TAA, MSAA 2x, MSAA 4x, MSAA 8x, one fixed level each. The renderer keeps `RecordOptions::taa`,
  `smaa` and `msaa` independent so they can stack through options and `alamo_render` flags. TAA uses Halton(2,3)
  jitter, depth reprojection with per-object motion vectors (`Instance::motion_id`), and depth-based disocclusion
  rejection; skeleton animation is not in the motion vectors. Alpha-tested foliage gets no MSAA smoothing.
- **Ambient occlusion:** half-resolution GTAO from depth, land battles only, off by default, one checkbox and no quality
  levels. It replaced the 12-tap spiral SSAO on 2026-12-29 (#1997, decided in an unattended run, pending Gabriel's review
  of the comparison): clearer contact under units and at building bases for about the same GPU time (4K: a tenth more
  for the pass). Numbers and limits are in `docs/research/ambient-occlusion-recommendation-2026-12-04.md`.
- **Anisotropic filtering:** Off, 2x, 4x, 8x, 16x (clamped to the device) for every linear-filtered world texture.
- **Render Scale:** 50, 60, 67, 75, 85 or 100 % of the window's pixels for the 3D scene; HUD and dialogs stay native
  (profile key `render_scale`).
- **Upscaler lists:** Upscaler (Off, AMD FSR, Intel XeSS; key `upscaler`) and Upscaler Quality (Native AA, Quality,
  Balanced, Performance, Ultra Perf., each with its ratio; key `upscale_quality`), apart from Anti-aliasing. While
  Upscaler is Off, Upscaler Quality is greyed out; while an upscaler is on, Anti-aliasing and Render Scale are.
- **Detail lists** (Gabriel, 2026-12-01, recording the code): the original's seven 0 to 100 detail sliders are lists
  of named levels on the Graphics page. Particle, Mesh, Shader and Environment have Low, Medium, High and Ultra; Water
  and Texture have Low, Medium and High; Shadow has Off, Low, Medium and High, retail's ShadowDetail 0 to 3 (2026-12-03,
  #1023: retail's slider has four positions). A Detail Level list (Low, Medium, High, Ultra, Custom)
  sets all seven, and a mix that matches no level shows as Custom. The profile keeps the 0 to 100 values.
- **Display Mode list** (2026-11-13): replaces "Run in window". **Fullscreen** switches the monitor to the picked mode
  and takes exclusive Vulkan full screen (`VK_EXT_full_screen_exclusive`; alt-tab minimizes and restores the desktop
  resolution; without the extension a frameless window over the switched monitor). **Borderless fullscreen** keeps the
  desktop resolution. **Windowed** is a framed window. Profile key `window_mode=fullscreen|borderless|windowed` (old
  `windowed=0|1` still loads).
- **UI scale** (2026-11-13): 100 % to 500 %; at scale s one HUD canvas unit is s x 1440 / 768 physical pixels, so 100 %
  is the original's size on a 1440p screen. Past the original's fit-the-screen size only text keeps growing (at most
  4 / 3). The game starts at 100 % whatever Windows' display scale is; scripted, smoke and benchmark runs keep the
  original fitted UI. Profile key `ui_scale`.
- **The F11 overlay moves** (recommended option of #2011, 2026-12-25, pending Gabriel's review): Ctrl+F11 takes the
  frame-time overlay round the four corners and the top and bottom centre, clear of the command bar, the minimap, the
  objectives and the hero portraits. The capture badge and toast go with it. Profile key `overlay_anchor` (default
  `top_right`).
- **The scene is 16 bits per channel** (decided during the unattended run of #1955, 2026-12-29, pending Gabriel's review):
  the world, its post chain and the HUD are drawn in `R16G16B16A16_UNORM`, and one last pass (`Renderer::draw_output`)
  writes the frame to the image shown through the Gamma setting, with up to 0.45 of a step of that image's format of fixed
  per-pixel noise (`engine/materials/shaders/dither.hlsli`). Long dark ramps no longer show contour lines, and an exact
  8-bit level at gamma 1 is unchanged. This replaces the dithered background scene of #2005 (2026-12-25), which stays for a
  device that cannot draw into the format: its scene is `RGBA8` as before. Steps in the source textures stay, as in retail.
- **UNORM, not the `RGBA16F` that #1955 names:** the original's 8-bit target clamps to 0..1 after every blend and every
  MSAA resolve. Clamping in the shaders does not restore that for a float target: additive stacks add up past 1 inside a
  pass, and later alpha blends and resolves average the excess in. On the busy space battles that made pixels up to 75 of
  255 brighter than the 8-bit scene; UNORM stayed within 5, which is the 8-bit scene's own accumulated rounding. Single
  pixels move further where a later pass amplifies that rounding, with either format: under heat haze (up to 23) and at
  thin edges with SMAA, TAA, FSR or XeSS. To reverse the choice, change `pick_scene_color_format`; tone mapping or HDR
  output would need float.
- **10-bit output, on a monitor that takes it** (decided during the same run, pending Gabriel's review): the swapchain
  is `A2B10G10R10_UNORM_PACK32` with `SRGB_NONLINEAR` when the surface offers it and Windows does not drive the window's
  monitor at fewer than 10 bits per channel; else 8 bits as before. A surface offers 10 bits on an 8-bit monitor too, where
  the last two bits, and with them the 10-bit noise, would be cut off and the contour lines would return. A window moved to
  another monitor keeps its format until its swapchain is next replaced (a resize, a display setting). Screenshots stay
  8 bits. No setting: the picture is the same apart from the finer steps.
- **Galactic map Hor+** (2026-11-13): the original's galactic horizontal FOV, atan(0.5), is taken as the 4:3 value;
  wider windows keep 4:3's vertical FOV with no aspect cap. The tactical camera keeps the original's Hor+ rule capped at
  16:9.
- **Removed options** (2026-11-13): Auto Detect (thresholds were a guess) and Hardware Mouse (the game always draws its
  own cursor). Old `hardware_mouse=` lines are ignored.
- **Aspect as base FoC, Widescreen ticked by default** (Gabriel, 2026-12-08: "match base foc with the widescreen box
  checked"; replaces the 2026-11-13 removal of Widescreen): the Display dialog's Widescreen box is on by default and the
  game renders at the window's own shape. Unticked, it renders a 4:3 frame at the window's height and stretches it across
  the whole window, as retail does (no bars, `docs/evidence/ui-retail-2026-12-03/retail-1095-4x3-*`). Profile key
  `widescreen` (default 1). Scripted, smoke and benchmark runs render at the window's shape.
- **Dialogs stretch as retail's** (Gabriel, 2026-12-08; reverses "Dialogs keep their shape", 2026-12-03): on a canvas
  wider than 4:3 every GUI dialog's x and widths are stretched by (canvas aspect) / (4:3), with or without Widescreen,
  as retail draws its 1024 x 768 dialog space across the screen (`retail-1034-video-dialog`: a 16:9 Video box about
  1.33 x its resource width). Glyphs are not stretched (`GuiDialog::stretch_x`).

## FSR upscaling

Gabriel, 2026-11-13 ("Approve FidelityFX SDK"), lifting the tier-3 pause for this one feature.

AMD FidelityFX / FSR SDK 2.4.0 is an approved dependency. Only the Vulkan upscaler is used: the C API headers and the two
AMD-signed DLLs `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll` from the v2.4.0 release commit
(`7539ae8b`), pinned by SHA-256 in `toolchain\11_fidelityfx.cmd` (MIT). The DLLs are loaded at run time and copied
beside the exes (`alamo_render_copy_ffx`); without the headers the renderer builds without FSR. A missing DLL, a device
or driver without FSR, or a failed context creation turns FSR off, and the frame is drawn at full resolution with TAA.
The runtime picks FSR 4.1 (ML) where the GPU supports it and FSR 3.1 otherwise. FSR replaces the TAA resolve for its
frames and reuses TAA's jitter and motion bookkeeping. Presentation only, never read by the sim.

## XeSS upscaling

Gabriel, 2026-11-13 ("Approve, start XeSS"), lifting the tier-3 pause for this one feature, as for FSR.

Intel XeSS SDK 3.0.2 is an approved dependency. Only XeSS Super Resolution on Vulkan is used (no frame generation, no
XeLL): the headers `xess.h` / `xess_vk.h` and the Intel-signed `libxess.dll` from the v3.0.2 release commit
(`8fe81bdb`), pinned by SHA-256 in `toolchain\13_xess.cmd`. Binary-only under the Intel Simplified Software License:
the unmodified DLL may be redistributed with its notice (copied beside the exes as `intel_xess_license.txt`); no reverse
engineering or modification. Loaded at run time; any failure turns XeSS off and the frame falls back to TAA.
`rhi::ContextDesc::upscaler_features` also enables `VK_EXT_mutable_descriptor_type` for it. XeSS is one choice in the
Upscaler list; its five quality levels show as Native AA (1x), Quality (1.7x), Balanced (2x), Performance (2.3x) and
Ultra Perf. (3x); the render size is the
runtime's `xessGetOptimalInputResolution`. `[port]` choices: the same inputs and jitter sequence as FSR, and the
display-referred colour passed as LDR input (exposure 1), since the frame graph has no HDR scene colour.

## Effects always draw their best technique

Recommended option of #1152, taken in an unattended run (2026-12-05).

Every `.fx` effect draws its highest-LOD technique (`DX9`, or no `LOD` annotation), whatever Shader Detail and Water
Detail are set to: `materials::pick_best_technique` is `[port]`. Retail's `EffectClass::SelectTechnique` (0x1aead0,
`docs/re/PLAYTEST3_UI_ANSWERS.md` §3 [H]) skips techniques whose `LOD` (FIXEDFUNCTION 0, DX8 1, DX8ATI 2, DX9 3) is
above Shader Detail or whose `WaterDetail` annotation is above Water Detail, so at lower settings it draws the DX8 or
fixed-function techniques. Shader Detail and Water Detail keep their other retail effects in the port: the water clamp
and the shadow and soft-shadow gates.

Why: the lower techniques are there for DX8-era and fixed-function hardware. Every GPU the port runs on runs the DX9
technique, and the lower techniques would go through translation and fixed-function paths that no test covers, for a
speed-up the port does not need. Switching would also mean reloading every material when the option changes.

Revisit if a low-end preset needs the cheaper techniques for speed.

## The main view draws layered terrain at every distance

Outcome of #1954 (2026-12-24), pending Gabriel's review.

The land main view keeps one draw per (patch, texture layer), without a distance LOD. The baked patch textures stay for
the water views and the tactical overview, where the original uses them.

Why, on an RX 9070 XT at 1440p:

- **Baked textures beyond a distance** save 0.026 ms (Kamino) to 0.081 ms (Endor) of a 1.5 ms frame even with every patch
  switched. They hold 128 texels over 620 units, without normal or specular detail. Switched beyond 600 units they show at
  the default zoom; beyond 1500 no default view reaches them, and on low cameras distant hills still wash out; beyond 3000
  they save 1 to 14 of 77 to 281 draws.
- **One splat shader for all layers** can save no more than that. A visible patch has 7 to 14 layers, but each
  covers only part of it: 1.6 to 1.7 layers over any spot on average (drawn triangles over patch triangles). One shader
  that samples every layer would read far more textures than the passes do. This option was not built.
- **Geometry LOD** has little to win: a default view draws 12,700 to 20,000 terrain triangles. Drawing patches front to back
  changed nothing measurable.

Revisit if terrain costs clearly more on a weaker GPU, or if a view far beyond the default zoom becomes normal play.

## Shadow volumes and silhouettes keep clear of their own surface

Outcome of #2117 (2026-12-25), pending Gabriel's review.

A stencil shadow volume starts on the surface of its caster, and an occlusion silhouette is the unit drawn again. Both are
compared with the depth of that surface, so a rounding difference decides whether a unit shades or tints itself.

- **Positions are relative to the camera** in the built-in mesh shaders and in every world-view-projection matrix.
- **Shadow volumes sit further back** than the original's offset of 0.001 near: 8 steps of a float depth buffer more,
  and a quarter of the depth slope.
- **Silhouettes sit closer** by about 1% of the distance. The original has no such offset.

Why: a mod map with a near clip of 1 has the camera thousands of units from the origin. One float step there is as
large as the original's offset, and whole rocks went dark for single frames.

## Every texture gets a full mip chain

Recommended option of #2000, taken in an unattended run (2026-12-25), pending Gabriel's review.

A DDS that ships one level, or a chain that stops early, is completed on load in every format, block-compressed and float
included (`generate_mips`, `engine/assets/src/texture.cpp`). Retail loads its 2D textures through D3DX the same way, with a
full chain asked for and a box filter. `[port]` Four of its some 45 call sites ask for one level (the blob textures, a
background and one material list); the port completes those too, which only softens them at a distance. A block-compressed level is decoded, filtered and encoded again in the same format, so
video memory stays compressed; D3DX's own block encoder is not reproduced, so those levels are not bit-identical to it. A
file whose full chain would pass the texture size limit keeps its own levels.

It matters most for mods: 139 of the 722 DDS files in Forces of Corruption are block-compressed with one level, and 1,160 of
5,681 in Thrawn's Revenge. No file in either game or the 18 mods installed here is a float DDS. Loading the Thrawn's Revenge
land battle took 0.15 to 0.26 s longer, and the video memory counter did not move.

## No depth pre-pass, no size cull and no DX10 textures

Outcome of #2001, taken in an unattended run (2026-12-25), pending Gabriel's review. The scenes and numbers are on the issue.

- **Depth pre-pass: no.** Drawing the opaque and terrain passes again over their own finished depth, the best a pre-pass can
  do, shaded as many fragments and saved at most 0.02 ms of GPU time in a 200 v 200 fleet battle and two land battles.
- **Culling instances under 2 pixels: no.** They are 14 % of the instances in the fleet battle, nearly all distant fighters,
  and none on land. Leaving them out saved about 0.1 ms and the fighters would vanish.
- **DX10-header DDS (BC7 and others): still refused**, as retail's D3DX refuses them. Retail ships none; three of the 18
  mods hold 13 between them, which retail shows as missing too.
