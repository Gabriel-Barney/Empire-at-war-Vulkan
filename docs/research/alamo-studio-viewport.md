# Alamo Studio viewport integration

**Date** — 2026-12-13

**Recommendation** — Start with one Win32 window, one Vulkan swapchain and a dockable Scene panel. Keep Dear ImGui in the Studio executable. This is a source review. The integration and its performance remain untested.

## Frame ownership

Follow the [render application's frame loop](../../engine/render/app/main.cpp) for acquisition, minimization, resize, submission and presentation. Use two destinations in the same frame.

1. Render the scene at the panel's drawable pixel extent, skipping zero sizes. Give [Renderer::render](../../engine/render/include/alamo/render/renderer.hpp) a Studio-owned, single-sample image matching the renderer color format, with transfer destination and sampled usage. Set `PassTarget::color_after` to [`ImageState::ShaderRead`](../../engine/rhi/src/sync.cpp). The [frame graph](../../engine/render/src/renderer_graph.cpp) copies the finished scene into this image and applies the requested final state. It owns the scene depth buffer internally.
2. Show that image in the Scene panel and record ImGui draw data into a dynamic rendering pass on the acquired swapchain image. Transition that image to present. A panel resize changes the scene extent independently of the native window. The [RHI context](../../engine/rhi/include/alamo/rhi/context.hpp) already requires Vulkan 1.3 and dynamic rendering.

Use one scene image and texture registration per [frame slot](../../engine/rhi/include/alamo/rhi/frame.hpp). Replace a resized slot's registration and image only after `begin_frame()` has waited for its previous use. This avoids overwriting an image another frame still samples. Keep registrations out of the resettable frame descriptor pools.

## Backend constraints

- Pin a [docking release](https://github.com/ocornut/imgui/wiki/Docking) and build its matching core and backends. Enable `DockingEnable` and submit `DockSpaceOverViewport()` before the panels. Leave [multi-viewports](https://github.com/ocornut/imgui/wiki/Multi-Viewports) disabled initially. Detached OS windows require additional platform rendering and change the coordinate system.
- [Window](../../engine/rhi/include/alamo/rhi/window.hpp) exposes an HWND, but its [message procedure](../../engine/rhi/src/window.cpp) dispatches directly to engine input handling and manages capture. Add an optional native message callback for the [Win32 backend](https://github.com/ocornut/imgui/blob/docking/backends/imgui_impl_win32.h). Always forward input to ImGui. Respect [capture flags](https://github.com/ocornut/imgui/blob/docking/docs/FAQ.md#q-how-can-i-tell-whether-to-dispatch-mousekeyboard-to-dear-imgui-or-my-application) for underlying controls. Implement camera drags as Scene item interactions, converting positions relative to the displayed image and preserving drag ownership until release or focus loss.
- With the [RHI's prototype-free dispatch](../../engine/rhi/include/alamo/rhi/vk.hpp), load backend functions through the context's `vkGetInstanceProcAddr` before initialization. Set API 1.3, `UseDynamicRendering`, the main pipeline's swapchain format and actual image count. The [reviewed Vulkan header](https://github.com/ocornut/imgui/blob/docking/backends/imgui_impl_vulkan.h) supports an internal descriptor pool via `DescriptorPoolSize` and registers sampled images with `AddTexture(view, layout)`. Check these signatures against the chosen tag.
- The [Vulkan backend's texture update](https://github.com/ocornut/imgui/blob/docking/backends/imgui_impl_vulkan.cpp) directly submits and waits on its queue. Serialize those calls with the [graphics queue mutex](../../engine/rhi/include/alamo/rhi/context.hpp), including when transfer aliases graphics. Release the lock before normal RHI submission. Measure font updates separately because queue waits can stall rendering.

## First verification

Test panel-to-image coordinates, zero extents and input ownership without a GPU. Model a hidden-window smoke test on [alamo_render_app_sync](../../engine/render/CMakeLists.txt) with synchronization validation. Exercise two frames in flight, alternate panel sizes, trigger a font upload during asset loading and recreate the swapchain. Check sampled output and validation errors. Register the GPU case in [the Vulkan suite](../../tests/test_suites.txt).
