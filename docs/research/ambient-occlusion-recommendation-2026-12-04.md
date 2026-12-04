# Ambient occlusion recommendation

December 4, 2026 · Empire at War Vulkan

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
