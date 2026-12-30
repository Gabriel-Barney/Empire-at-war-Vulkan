# Ambient occlusion recommendation

December 4, 2026 · Empire at War Vulkan

## Outcome (December 29, 2026)

**GTAO replaced the spiral SSAO (#1997).** The comparison this note asked for ran on retail land maps. It was decided in an unattended run and awaits Gabriel's review of the captures. The sections below are the note as written on December 4 and describe the renderer before the change.

The pass kept its place, its half resolution and its two RG16F targets: two slices of four steps a side, a 6-texel blur that follows the surface, and the same upsample.

**Picture.** Endor, Corellia and Dagobah, four cameras each, with AA off, SMAA, TAA and MSAA 4x at the default strength. GTAO darkens the ground clearly under tracks, feet and building bases, where the spiral leaves a faint wide smudge, and it keeps silhouettes sharp. Neither shows noise with a still camera. Leaves stay as they were. GTAO darkens about twice as much in all at the same strength setting.

**Stability.** Frame-to-frame change of the AO on Endor, less the change of a many-sample version at the same cameras, as rms of the brightness factor:

| Camera, AA off | Spiral | GTAO | Spiral / its darkening | GTAO / its darkening |
| --- | --- | --- | --- | --- |
| Orbit | 0.0035 | 0.0068 | 0.068 | 0.061 |
| Zoom | 0.0037 | 0.0087 | 0.070 | 0.075 |

GTAO therefore moves more in absolute terms and about as much for the shading it adds. Moving its noise with the TAA frame index made a still camera less steady (0.0051 against 0.0045), so the noise stays still.

**Cost.** Radeon RX 9070 XT, medians with [lowest..highest] run, variants interleaved, validation off, no other game or render test running. A Corellia skirmish in the game at 1920x1080, Ultra detail, 6 runs of 600 frames each:

| AA | `ao` spiral, ms | `ao` GTAO, ms | GPU frame off, ms | GPU frame spiral, ms | GPU frame GTAO, ms |
| --- | --- | --- | --- | --- | --- |
| Off | 0.156 [0.155..0.156] | 0.154 [0.153..0.154] | 1.322 [1.319..1.328] | 1.479 [1.474..1.486] | 1.477 [1.474..1.484] |
| TAA | 0.156 [0.155..0.159] | 0.154 [0.154..0.156] | 1.490 [1.485..1.508] | 1.648 [1.642..1.671] | 1.645 [1.643..1.664] |
| MSAA 4x | 0.175 [0.175..0.176] | 0.178 [0.177..0.178] | 2.444 [2.435..2.451] | 2.632 [2.626..2.643] | 2.635 [2.632..2.646] |

Closer cameras cost GTAO more: up to 9 % more than the spiral for the pass at 1080p, and 12 % more at 3840x2160 (0.65 against 0.57 ms with AA off, about 0.07 ms a frame).

**Not measured:** the low-end Vulkan target. Only the one GPU was available, so the effect on the 16.7 ms budget there is an inference from the pass costing about what the spiral did.

## Decision

**Keep the existing half-resolution, depth-only screen-space ambient occlusion (SSAO). If land battles need better contact shading, compare a half-resolution Ground Truth Ambient Occlusion (GTAO) pass based on Intel’s XeGTAO reference.** This recommendation comes from reviewing the renderer and the published algorithms. The candidates have yet to be compared on the game's maps or target GPUs. [Renderer decision](../DECISIONS.md#L299) · [Activision GTAO paper](https://www.activision.com/cdn/research/PracticalRealtimeStrategiesTRfinal.pdf) · [Intel XeGTAO reference](https://github.com/GameTechDev/XeGTAO#resolution-and-sampling)

## Fit with the renderer

The current option is off by default and uses existing scene depth to reconstruct view-space positions and normals. A 12-tap spiral estimates occlusion at half resolution in each dimension, followed by depth-aware blur and upsampling. The pass multiplies opaque scene color after the stencil-shadow darken and before water and transparent rendering. It reads sample-zero resolved depth under MSAA. This keeps the work inside the existing land-battle pass, which works independently of TAA. [Shader](../../engine/render/shaders/ssao.hlsl) · [Frame graph](../../engine/render/src/renderer_graph.cpp#L934) · [Renderer options](../../engine/render/include/alamo/render/renderer.hpp#L280)

The scene-color multiply dims both direct and indirect light already in the opaque image. A different estimator can improve the shape of contact shading, while ambient-only modulation would require a different lighting integration. This favors a short radius and restrained strength, especially over existing stencil shadows and on sunlit terrain. [AO composite](../../engine/render/shaders/ssao.hlsl#L115) · [Activision GTAO paper, sections 1–2](https://www.activision.com/cdn/research/PracticalRealtimeStrategiesTRfinal.pdf)

Intel has ended maintenance of XeGTAO. Its MIT-licensed shader code and implementation notes remain available as a reference for a Vulkan adaptation. [XeGTAO repository](https://github.com/GameTechDev/XeGTAO#discontinuation-of-project)

## Alternatives

| Method | Fit |
| --- | --- |
| **GTAO using XeGTAO as a reference** | Horizon sampling estimates cosine-weighted visibility from the same scene depth. Intel documents depth-derived normals and spatial denoising, with temporal noise when TAA is available. The original paper used half resolution with temporal reprojection, and Intel’s sample defaults to full resolution and ships DirectX 12 integration. A half-resolution Vulkan version would be a project adaptation. Start with scalar visibility at the present pass location and use spatial filtering so the effect works across existing AA choices. Thin foreground geometry can still over-occlude with a single depth layer. [Activision paper](https://www.activision.com/cdn/research/PracticalRealtimeStrategiesTRfinal.pdf) · [XeGTAO integration and sampling](https://github.com/GameTechDev/XeGTAO#implementation-and-integration-overview) |
| **AMD FidelityFX CACAO** | A viable Vulkan compute implementation with depth-derived normals and a downsampled mode. The integration manages deinterleaved depth and normal textures, and the highest-quality adaptive path adds an importance map and extra sampling. Consider it if a ready Vulkan backend or its quality modes matter enough to justify the extra resources. [AMD overview](https://gpuopen.com/fidelityfx-cacao/) · [AMD integration manual](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/combined-adaptive-compute-ambient-occlusion/#the-technique) |
| **NVIDIA HBAO+** | NVIDIA's package targets DirectX 11 and 12 and always evaluates at full resolution. Its optional second depth layer addresses foreground halos but would introduce another scene input. [NVIDIA HBAO+ README](https://github.com/NVIDIAGameWorks/HBAOPlus/blob/master/README.md) |
| **Vulkan ray-query AO** | Ray queries can include occluders absent from the screen depth, at the cost of extension coverage and building and updating scene acceleration structures. The renderer’s present Vulkan requirements and depth-only AO path make this a broader renderer project. [Khronos Vulkan ray tracing guide](https://docs.vulkan.org/guide/latest/extensions/ray_tracing.html) · [Project RHI](../../README.md#architecture) |

## What would justify a switch

Compare AO off, current SSAO and half-resolution GTAO on the same retail land camera paths. Look at unit-to-ground contact, sunlit terrain, thin foliage, screen-edge halos and stability while orbiting or zooming. Include AA off, TAA and at least one supported MSAA mode. Use the existing `ao` GPU timestamp alongside total frame GPU time at matching render resolution. Switch if GTAO clearly improves contact shading or stability with an acceptable measured cost on the low-end Vulkan target. The existing tests cover sky and AO-off invariants, projection reconstruction, and the MSAA resolve path on Endor. [GPU AO test](../../engine/render/tests/test_render_gpu.cpp#L111) · [Projection tests](../../engine/render/tests/test_render.cpp#L277) · [Endor MSAA test](../../engine/render/tests/test_render_taa.cpp#L404) · [AO timing](../../engine/render/app/main.cpp#L1322)
