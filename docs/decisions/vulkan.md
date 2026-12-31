# Vulkan and shaders

Loading Vulkan, optional extensions, device loss, shader translation and frame captures. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Vulkan frame captures

Gabriel, 2026-12-28 (#2200).

GFXReconstruct (MIT) captures and replays the port's Vulkan frames. `tools\gfxreconstruct.cmd` builds one pinned commit
from source into `toolchain\gfxreconstruct`. It is an optional development tool: no build or test needs it and it never
ships. The steps are in `docs/DEVELOPMENT.md` "Capture a Vulkan frame".

- **Nsight Graphics** was the first choice, but its release notes require an NVIDIA driver and the development machine
  has an AMD card.
- **RenderDoc** stays out of scope.
- GFXReconstruct has no window for browsing a frame. Its replay writes the frame as an image, lists every call and dumps
  the render targets, buffers and descriptors of the draws you name.

## Retail shaders are translated at run time

Gabriel, 2026-12-01, recording what the code has done since before the 2026-11-21 migration; runtime DXC was approved
2026-10-26.

The port has no closed list of effects: every effect is looked up by name through the VFS, mod folders first. A
fixed-function pass uses a built-in program. So does a programmable pass whose effect name is in the built-in table
(`engine/materials/src/programs.cpp`, the most used base-game effects), even when a mod supplies that effect file.
Built-in programs are compiled at build time by `dxc.exe`. Any other pass with a supported vertex and pixel shader pair
(shader model 1 to 3; a model-3 stage needs both stages at model 3) is translated: `shaderxlat` to HLSL, then runtime
DXC to SPIR-V, on background jobs where the job system has workers, and cached on disk. `dxcompiler.dll` and
`dxil.dll` are loaded at run time and copied beside the exe; nothing links against them. Effect selection, fallbacks
and unsupported cases are in `docs/MODS.md`.

Why: the game and its mods ship effects as compiled bytecode, so hand-written shaders alone cover only a fixed part of
the base game.

## Vulkan is loaded at run time

Gabriel, 2026-12-01, recording what the code has done since before the 2026-11-21 migration.

No target links the Vulkan loader. The Vulkan headers are built with `VK_NO_PROTOTYPES`, the renderer resolves its entry
points when it starts, and VMA is given its functions at run time. (`alamo_headless` links DXGI, only to report the GPU
name and driver in benchmark results.)

Why: headless runs, tools and tests that draw nothing do not need a graphics backend to start.

## GPU device loss: save, say so, exit

Recommended options of #1959 (2026-12-25), pending Gabriel's review.

When the driver reports `VK_ERROR_DEVICE_LOST`, `alamo_game` writes a recovery save, writes a report beside the crash
minidumps, tells the player and ends.

- **The first report sticks.** Every Vulkan call that can report the loss goes through `rhi::DeviceLoss`
  (`engine/rhi/include/alamo/rhi/device_loss.hpp`). After it nothing is submitted, acquired or presented.
- **The process ends with 0xE0475055** (`game::kGpuLostExitCode`, "GPU" in ASCII), which the Command Center shows as
  "GPU device lost" and its mod bisect counts as a crash. It ends through `crash::end_process`, not the normal teardown:
  a driver that lost its device may hang or crash there and replace the code. Smoke, hidden and benchmark runs skip the
  message box and return the same code.
- **The recovery save is an ordinary save** under the manual save's rules, named "Recovery - <date and time>". It never
  replaces a save, and nothing removes old ones. A game that cannot be saved at that moment is not saved, and the message
  gives the reason. A benchmark and the menu's demo battle are not saved.

- **The report names the pass the GPU stopped in.** Every frame writes breadcrumbs (`rhi::Breadcrumbs`,
  `engine/rhi/include/alamo/rhi/breadcrumbs.hpp`): two words in host memory for each GPU pass, written when it begins and
  when it ends. `<app>_<time>_<pid>_gpu.txt` lists them for the frames in flight, with the effects noted in the open
  pass (materials by name, particles as one entry, HUD quads not at all),
  the driver's `VK_EXT_device_fault` details where the device offers them, the mods and the last log lines. The vendor's
  own dump goes beside it as `_gpu.bin`.
- **No recovery in place (#1964).** The game does not rebuild the device and carry on. That would mean tearing down and
  refilling the allocator, swapchain, uploads, pipelines, streamed models, particles, upscalers and HUD, all to save the
  player one restart, and the recovery save usually keeps the game. How often a device is lost in practice is not known yet.
  Revisit if the reports show one driver or one mod losing the device again and again.

`alamo_game --inject-device-lost FRAME` loses the device on purpose, without the driver noticing. `--hang-gpu FRAME` makes
that frame's HUD pass wait for ever, so the driver really resets; run it by hand only, because every program using the GPU
sees the reset.

## Optional Vulkan extensions fall back

Gabriel's issue #1945; the choices within it were taken in an unattended run (2026-12-25), pending Gabriel's review.

An extension beyond Vulkan 1.3 is optional: the engine enables it when the device offers it and otherwise keeps the path it
had. `ContextDesc::hidden_extensions` hides one so that a test can run the other path. Why: what drivers offer differs by
vendor, and Vulkan 1.3 stays the minimum.

- `VK_EXT_memory_budget`: `Context::memory_budget` gives use and budget per heap, start-up logs them for video memory, and
  VMA sizes its blocks by them. A heap's size alone does not say how much of it other programs hold.
- `VK_EXT_swapchain_maintenance1`, or its promoted `VK_KHR_` name (what AMD's 26.11.2 driver offers): each present signals a
  fence, so replacing a swapchain waits for those (at most 1 s, then the old path) and destroys its semaphores. The 1.3.296 validation layer does not know the KHR
  name, so with validation on a device that has only that one keeps the retirement path.
- `VK_EXT_depth_bias_control`: a D3D9 depth bias means the same offset at every depth, on a driver with its float or forced
  UNORM representation (exactly the D3D9 value where it also has `depthBiasExact`). Without it a D32F depth buffer gives the
  full offset only from depth 0.5 on, and an eighth of it at 0.1 (measured on an RX 9070 XT, whose driver lacks the
  extension; the path with it has not run on hardware yet).
- Not adopted: `VK_KHR_present_id` and `VK_KHR_present_wait`. Their successors `VK_KHR_present_id2` and
  `VK_KHR_present_wait2` already time presents, and nothing else needs to wait for one. Nor is the present mode switched
  without a new swapchain: it changes only when the player changes the setting.
