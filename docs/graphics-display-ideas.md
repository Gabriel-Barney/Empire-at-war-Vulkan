# Graphics and display ideas

Draft list, 2026-12-17. Not filed as issues yet. Each item that lands needs a row under `docs/DECISIONS.md`
"Graphics and display"; new SDKs need a row under "Approved third-party dependencies".

## First pass (from the code survey)

### Foundations

1. **HDR scene colour.** The frame graph has no HDR scene colour (`docs/DECISIONS.md` "XeSS upscaling"); everything
   is 8-bit display-referred and FSR runs in non-linear sRGB mode with auto-exposure (`engine/render/src/fsr.hpp:10`).
   An RGBA16F target with a final tonemap gives the upscalers linear input, stops bloom clipping, and enables HDR
   output. The default tonemap must match retail (check with `eaw-retail-ab`).
2. **Skinned motion vectors.** Skeleton animation is not in the motion vectors, so TAA / FSR / XeSS smear infantry,
   walkers and other animated models. Needs the previous frame's bone palette.
3. **HDR display output.** The swapchain only takes `VK_COLOR_SPACE_SRGB_NONLINEAR_KHR`
   (`engine/rhi/src/swapchain.cpp:175`). HDR10 / scRGB output with paper-white and peak-nits settings. Depends on 1.

### Display and latency

4. **Lower input latency.** The game always draws its own cursor, so frame latency is cursor latency.
   `VK_KHR_present_wait` / `present_id` pacing for the frame cap; then NVIDIA Reflex / AMD Anti-Lag 2 (dependency
   approval).
5. **DLSS.** NVIDIA users get FSR 3.1, not an ML upscaler. Jitter, motion vectors and the Upscaler list exist;
   mostly SDK and licence approval. After 2.
6. **Ultrawide.** Tactical Hor+ is capped at 16:9; an uncapped option for 21:9 / 32:9 reopens "Tactical camera v1
   scope".

### Smoothness

7. **First-use pipelines.** Retail shaders are translated at run time and pipelines compile on background jobs; a
   draw is skipped until its pipeline is ready (`engine/render/src/pipelines.cpp:699-718`), so the cost is pop-in
   rather than hitches. `VK_EXT_graphics_pipeline_library` or load-time warm-up (see the expanded list, I1-I2).
8. **GPU-driven drawing for big fleets** (indirect / multi-draw), only if profiling says draw-call CPU cost matters.

### Port-only extras

9. **Photo mode:** free camera, no HUD, supersampled high-resolution capture (`png.cpp` exists).
10. **Accessibility:** colour-blind filters for faction and selection colours, brightness calibration on the gamma
    pass.

### Ruled out already

Alpha-to-coverage for foliage (#123, not planned) and frame generation (XeSS approved without it; refresh-rate
interpolation already covers most of it).

## Expanded list (code audit + online research, 2026-12-17)

Sources: a read-only audit of `engine/render`, `engine/rhi`, `engine/ui`, `engine/video` and the game app, and three
web research passes (rendering techniques, display and presentation, Vulkan infrastructure). Effort is S / M / L / XL.
Claims marked *(verify)* came from web research about late-2026 driver or SDK state and were not checked by hand.
Paths are relative to `engine/`.

Ranking idea: **P** = parity gap (retail does it, the port doesn't), **F** = foundation other items need,
**E** = optional enhancement over retail (off or "Retail" by default), **Q** = quality of life / robustness.

### A. Parity gaps found in the audit (retail does these; the port doesn't)

| # | Item | Gap | Effort |
|---|------|-----|--------|
| A1 | **Soft depth sprites** (particle blend modes 4/5/6) | "Not reproduced (open item)" at `render/particles/include/alamo/render/particles/particle_gpu.hpp:15`. Smoke and explosions show hard lines where they cut terrain and hulls. Needs scene depth bound as a texture in the particle pass. | S-M |
| A2 | **Lens flare occlusion** | Retail scales flare intensity by four ray tests into the background scene; the port never occludes (`render/include/alamo/render/lens_flares.hpp:16`). A depth-sampled visibility test would match it. | S |
| A3 | **FakeMotionBlur and Wipe frame modes** | Retail frame-effect modes are unused (`render/include/alamo/render/frame_fade.hpp:3-6`). | S |
| A4 | **LightSources (mods)** | `LightSources.xml` is parsed and draws nothing (`light_sources.hpp:13`); no stock FoC type uses it, mods can. Lands naturally on C4's light list. | M |
| A5 | **Bink 2 video** | Unsupported (`video/src/bink_header.cpp:41`); mod-facing honour gap. | L |
| A6 | **Draped jam blobs** | Flat, not draped on terrain (`jam_fx.hpp:14`). | S |

### B. Colour pipeline and HDR (foundation)

| # | Item | Notes | Effort |
|---|------|-------|--------|
| B1 | **F: Float scene colour (RGBA16F)** | Scene, SceneTexture and bloom chain are 8-bit UNORM today (`apps/game/app/game_render.hpp:67`, `render/src/renderer_graph.cpp:66-71`); lighting is in gamma space. Keep retail's gamma-space maths by default so the SDR look does not move; the float target removes clipping and gives linear upscaler input. | M-L |
| B2 | **F: Tonemap pass with a "Retail" default** | "Retail" = clamp (identical to today). Options: Khronos PBR Neutral (closest to retail midtones), AgX, Tony McMapface. Avoid fitted ACES 1.x as a default (hue shifts on saturated lasers). <0.1 ms. | S |
| B3 | **E: Physically based bloom** (CoD:AW 13-tap down / tent up) | Retail SceneBloom is a ¼-size bright-pass with 4 ping-pongs (`renderer_graph.cpp:1150-1194`); clips on emissives. Keep retail bloom as default; offer the new one with a strength matched to retail. 0.2-0.5 ms. | S-M |
| B4 | **E: HDR display output** | scRGB (FP16, linear) or HDR10 (PQ); peak nits from DXGI `IDXGIOutput6::GetDesc1`, SDR white from `DISPLAYCONFIG_SDR_WHITE_LEVEL`. Composite the HUD in linear at a user "UI brightness"; never blend in PQ. Settings: HDR on/off, peak, paper white, UI brightness, calibration patterns. Re-query on display change. Auto HDR does not cover Vulkan reliably, so native HDR is the way. | L |
| B5 | **E: 3D LUT colour grading** | One pass, identity by default; carries per-theatre looks, presets and the colour-blind filters (G2). | S |
| B6 | **E: Auto exposure** | Low priority: pumps with a zooming RTS camera. Only with a narrow clamp. | S |
| B7 | **Q: Expose hidden tuning** | TAA sharpen, FSR sharpness, AO strength / radius and bloom strength exist in `alamo_render` but not in game options (`apps/game/app/game_display.cpp:671-702`). | S |

### C. Lighting, shadows and effects

| # | Item | Notes | Effort |
|---|------|-------|--------|
| C1 | **F: Skinned motion vectors** | Movers are redrawn rigidly into the velocity target (`render/shaders/taa_velocity.hlsl`); keep last frame's bone palette. Fixes TAA/FSR/XeSS smear on infantry and walkers, and DLSS needs it. | M |
| C2 | **Q: Lasers, beams and transparent meshes in the reactive mask; an FSR transparency-composition mask** | Only the scene hook draws the reactive mask today (`renderer_graph.cpp:1236-1237`). Cuts ghosting on the most common space-battle effect. | S-M |
| C3 | **E: XeGTAO** (MIT) | Replaces the half-res land-only SSAO; extendable to ship hulls in space. ~0.5 ms at 1080p. | M |
| C4 | **E: Clustered (forward+) transient lights** | The biggest look gap in space combat: no point or local lights at all (sun + 2 fills + SH). Explosions, lasers, muzzle flashes and engine glows could light hulls and terrain. Put the light loop in a separate additive pass first rather than the translated retail shaders. Also hosts A4. | L |
| C5 | **E: Screen-space contact shadows** (Bend Studio method, public code) | Grounds infantry, hardpoints and greebles on top of stencil shadows; only adds shadow. 0.3-0.6 ms. | S-M |
| C6 | **E: Shadow maps as an option over stencil volumes** | Land cascades plus one sun map in space, PCF / PCSS. Stencil volumes are hard-edged, sun-only, off in galactic and the space background (`renderer_core.hpp:522`). RBDOOM-3-BFG offers both and saw acne / vanishing shadows on unauthored maps. 1-3 ms. | L |
| C7 | **E: Improved heat haze and refraction** | SceneHeat exists (`renderer_graph.cpp:1101-1146`); extend to shockwaves, shield impacts and engine exhaust. | M |
| C8 | **E: Starfield and nebula upgrade** | Space backdrops are static retail domes. HDR point stars with magnitude and parallax over the retail sky; baked nebula volumes. Needs B1. | M |
| C9 | **E: Volumetric fog / god rays** (froxels) | Fog is linear vertex distance fog only (`lighting.hpp:46-49`). Land weather and nebula maps. 0.5-1.5 ms. | L |
| C10 | **E: Water upgrades** | Reflection and refraction re-render the whole scene twice a frame into small 8-bit targets (`render/src/world.cpp:359`). Depth-based shoreline fade and foam; consider SSR. | M |
| C11 | **E: Projected decals on hulls** | Terrain decal atlas exists (`surface_fx.hpp`); ships get no scorch marks. | M |
| C12 | **E: CAS sharpening for the TAA path** | RCAS already comes with FSR. | S |
| C13 | **E: Film effects** (grain, vignette, chromatic aberration) | Off by default. | S |
| C14 | **E: Octahedral impostors** | Only authored `_LOD`/`_ALT` levels (`lod.hpp`); helps huge mod fleets (Thrawn's Revenge) and fighter swarms. | L |
| C15 | **E: Ray-query shadows / AO for ships** (high-end tier) | Ships are rigid and few, the cheapest RT target. Device-side AS builds only. Defer; not the art direction. | L-XL |

Not recommended: weighted blended OIT (changes retail blending), SSR on terrain (little value at RTS angles), PBR
retrofit (XL, changes the whole look), ReSTIR and DDGI, shipping AI-upscaled textures (the art is not ours; a
loose-texture override loader is enough).

### D. Upscaling and frame generation

| # | Item | Notes | Effort |
|---|------|-------|--------|
| D1 | **DLSS Super Resolution via Streamline** | NVIDIA users get FSR 3.1 today. Needs C1 and an RTX SDK licence approval. | M |
| D2 | **Upscaler hygiene** | Mip bias = log2(render/display) − ~1 on scene materials only; jitter phase count tied to the ratio; an exposure input once B1 exists. | S |
| D3 | **Frame generation** (FSR FG from the already-approved FidelityFX SDK 2.4, then DLSS FG) | Reopens "ruled out". Only for GPU-bound 4K / high-refresh battles, after E1, E2 and B1; needs a HUD-less colour and UI buffer. XeSS FG is DX12-only *(verify)*. | L |

### E. Presentation, pacing and latency

| # | Item | Notes | Effort |
|---|------|-------|--------|
| E1 | **F: Display-timed pacing** — `present_id2` / `present_wait2`, VRR auto cap at refresh − 3 | The cap is a CPU waitable timer (`apps/game/app/game_display.cpp:355`) blind to the display. Research reports NVIDIA's "layered on DXGI" Vulkan present path (used for HDR) does not block in FIFO, which a CPU-timed loop mis-paces *(verify)*. | S-M |
| E2 | **Hardware cursor option** | The game always draws its own cursor, so cursor latency = frame latency. A Win32 colour cursor (`CreateIconIndirect`) moves at display rate; rebuild per DPI / UI scale. Also a prerequisite for frame generation. | M |
| E3 | **`VK_KHR_swapchain_maintenance1`** | Present fences for safe teardown, present-mode switch without recreate, scaled resize. | S |
| E4 | **`VK_KHR_present_mode_fifo_latest_ready`** as "low-latency V-sync" | Tear-free, drops stale frames. | S |
| E5 | **Reflex (`VK_NV_low_latency2`) and Anti-Lag 2 (`VK_AMD_anti_lag`, MIT)** | Direct extensions, no heavy SDK. Reflex is required for DLSS FG. | S-M each |
| E6 | **Display-change robustness** | Per-monitor DPI v2 + `WM_DPICHANGED`, monitor picker for fullscreen, refresh-rate detection (feeds E1), hot-plug, re-query HDR on change. | M |
| E7 | **Ultrawide Hor+ and HUD safe area** | Tactical Hor+ is capped at 16:9; anchor the HUD to a centred, user-adjustable safe area for 21:9 / 32:9. | M |
| E8 | **Fewer full-frame copies** | SceneTexture copy, stretch_rect, gamma scratch and a linear blit to the swapchain each frame (`apps/game/app/app_frame.cpp:535-562`). Fold gamma into the final blit or the tonemap pass. | S-M |

Watch list: `VK_EXT_present_timing` on Windows drivers, Reflex 2 Frame Warp on Vulkan, Auto HDR for Vulkan.

### F. HUD, video and text

| # | Item | Notes | Effort |
|---|------|-------|--------|
| F1 | **SDF / MSDF text** | Fonts are GDI-rasterised per size into coverage pages (`ui/include/alamo/ui/hud_font.hpp`); crisp text at any UI scale and in HDR. | M |
| F2 | **GPU YUV conversion for video** | Bink decode converts YUV on the CPU and uploads RGBA every frame (`video/src/yuv.cpp`, `ui/src/hud_renderer.cpp:327-372`). | S-M |
| F3 | **HUD art at high UI scale** | Atlases are bilinear-upscaled; a sharper filter or mip-aware magnification for 200-500 % scales. | S |

### G. Accessibility and capture

| # | Item | Notes | Effort |
|---|------|-------|--------|
| G1 | **Selectable faction / selection / health colours** plus shape cues | Preferred over full-screen filters (Xbox Accessibility Guideline 103). | M |
| G2 | **Colour-blind filters** (daltonization) | Via B5's LUT. | S |
| G3 | **Brightness / gamma calibration screen** | On the existing gamma pass; reused by B4's HDR calibration. | S |
| G4 | **Flash and shake reduction** | Explosions, lightning SH flashes, bombardment flashes (XAG 118). | S-M |
| G5 | **Text scale independent of UI scale; high-contrast HUD** | XAG 101 / 102. | M |
| G6 | **Photo mode** | Paused sim, free camera, HUD off, supersampled / tiled capture. | M |
| G7 | **HDR screenshots** | JXR via WIC or PNG with `cICP`, always with a tonemapped SDR copy. After B4. | S |

### H. Texture and memory

| # | Item | Notes | Effort |
|---|------|-------|--------|
| H1 | **VMA budget, priority and ReBAR** | No `VK_EXT_memory_budget` use, only `vmaCalculateStatistics` (`rhi/src/memory.cpp:274`). Allocator flags plus host-visible VRAM for per-frame buffers. | S |
| H2 | **Texture Detail that saves VRAM** | It only clamps sampler `min_lod` (`render/src/convert.cpp:110`); skip loading the top mips instead. | S-M |
| H3 | **Native BC4/BC5 sampling; DX10 DDS (BC6H/BC7) loading** | BC4/5 are software-decoded, DX10 DDS is refused (`assets/include/alamo/assets/texture.hpp`). Matters for HD mod textures. | M |
| H4 | **Loose texture override loader** | Lets players use their own HD packs without the port shipping assets. | S |
| H5 | **GPU mip generation** (single-pass downsampler) | For render targets and the bloom chain; BC textures keep shipped mips. | S |

### I. Vulkan infrastructure

| # | Item | Notes | Effort |
|---|------|-------|--------|
| I1 | **`VK_EXT_graphics_pipeline_library` fast-link + background optimised link** | Draws are skipped until a pipeline finishes compiling (`render/src/pipelines.cpp:699-718`), so first sight of an effect can pop in. DXVK's D3D9 path solves the same problem this way. Needs a fallback where GPL is missing *(verify AMD / Intel Windows coverage)*. | M |
| I2 | **Pipeline key log + load-screen warm-up; `VK_KHR_pipeline_binary` per-pipeline cache** | Extends the `builtin-pso-warm` branch to translated retail shaders. | S-M |
| I3 | **GPU crash diagnostics** | `vkCmdBeginDebugUtilsLabelEXT` is loaded but never called (`rhi/include/alamo/rhi/vk.hpp:44`); device-lost is only logged in uploads. Pass labels, `VK_EXT_device_fault`, breadcrumbs (`VK_NV_device_diagnostic_checkpoints` / `VK_AMD_buffer_marker`), Aftermath and Radeon GPU Detective hooks. | S-M |
| I4 | **Multi-draw indirect + compute frustum culling + persistent instance data** | Today: CPU AABB culling, instanced runs, parallel secondary buffers (`render/src/renderer_draw.cpp:545`). Only if profiling shows submission cost matters in big battles. | M |
| I5 | **Vulkan 1.4 baseline** | Push descriptors, maintenance5/6, dynamic rendering local read (helps A1), line rasterization (lasers), host image copy. Weigh against RDNA1/2 Windows support. | S-M |
| I6 | **Synchronization validation + GPU-assisted validation lane; Tracy GPU zones** | Per-thread secondary recording makes hazards likelier. | S |
| I7 | **FLIP golden-image tests** (NVlabs, BSD-3) | Perceptual diffs with per-scene thresholds; protects the retail look during B and C work. | S-M |
| I8 | **Async compute** for particles, bloom and upscalers; transient attachment aliasing | One graphics queue today (`rhi/src/context.cpp:417`); particles run on the primary command buffer. | M |
| I9 | **VRS** on backdrop and post passes | 5-15 % on fill-bound scenes; watch interaction with TAA / upscalers. | M |
| I10 | **Descriptor heap migration** (watch) | `VK_EXT_descriptor_heap` replaces descriptor buffers; wait for the KHR version and stable AMD / Blackwell drivers *(verify)*. The bindless table is right for now. | M |

Not recommended now: mesh shaders, device-generated commands, sparse residency, GDeflate, BC7 transcoding of DXT
assets, hi-Z occlusion (few occluders in space). GPU particles already exist (compute update / spawn / sort,
`render/particles/shaders/particles.hlsl`).

### Suggested order

1. **Parity first:** A1 soft particles, A2 flare occlusion, C2 reactive mask coverage, A3 frame modes.
2. **Foundations:** I3 crash diagnostics and I7 FLIP goldens (cheap, protect everything after), E1 + E3 pacing,
   B1 + B2 float colour with a Retail tonemap, C1 skinned motion vectors, I1 + I2 pipelines.
3. **Biggest visible wins:** B3 bloom, C4 transient lights, C3 XeGTAO, C5 contact shadows, E2 hardware cursor.
4. **Display:** B4 HDR output, E5 Reflex / Anti-Lag, E6 display changes, E7 ultrawide, D1 DLSS.
5. **Breadth:** accessibility (G), HUD text (F1), photo mode (G6), C6 shadow maps, C8 starfield, C9 volumetrics.
