# Camera system audit (2026-12-04)

Audit of the camera code against the Tactical 360 proposal (revised v2 of 2026-12-04, not yet in the repository) and `docs/DECISIONS.md "Camera and controls"`, made
to fill the roadmap box **CAM Camera system** (`roadmap:CAM`). Source state: branch `feat/tactical-camera-rework` at
`3abda4a8` ("Add opt-in Tactical 360 camera mode ...").

## What the camera system is

| Part | Where | Notes |
| --- | --- | --- |
| Tactical camera controller | `engine/ui/src/camera.cpp`, `engine/ui/include/alamo/ui/camera.hpp` | `TacticalCameraController`: Current Controls (retail-derived) and the opt-in Tactical 360 mode (quaternion pose, grab-pan, continuous strategic zoom, selection follow, chord orbit). 1975 lines after the rework, about 1150 of them new. |
| Galactic camera controller | same files | `GalacticCameraController`: unchanged by the rework. |
| Render camera | `engine/render/src/camera.cpp`, `engine/render/include/alamo/render/camera.hpp` | View / projection from `CameraParams`. |
| Gesture routing | `engine/ui/src/hud_input.cpp`, `engine/ui/include/alamo/ui/hud_input.hpp` | Chord promotion and `ChordDraining` beside the pointer router. |
| Cursor capture | `engine/rhi/src/window.cpp` | Relative mouse deltas, cursor lock, `WM_ACTIVATEAPP` release. |
| Radar footprint | `engine/ui/src/hud_radar.cpp` | `tactical_radar_footprint`: clipped ground polygon, heading indicator fallback. |
| Battle / cinematic camera | `engine/apps/game/include/alamo/game/battle_cam.hpp`, `engine/apps/game/app/app_cinematic.cpp` | Movie mode, `SavedCamera` save / restore around cinematics, `Ctrl + Space` key-up swallow. |
| Story camera | `engine/apps/game/src/story_camera.cpp`, `engine/apps/game/app/app_story_camera.cpp` | Lua camera calls; `Zoom_Camera` now goes through `set_distance_target`. |
| Options | `engine/apps/game/app/options_pages.cpp`, `engine/ui/src/gui_menus.cpp` | Camera and Controls dialog; profile keys `tactical_camera_mode`, `chord_orbit`. |
| Tests | `engine/ui/tests/test_camera_rework.cpp` (`alamo_ui_camera_rework_tests`), `engine/apps/game/tests/test_battle_cam.cpp`, `engine/apps/game/tests/test_story_camera.cpp` | Synthetic only; no retail or Vulkan suite entry. |

## Against the proposal

Landed and covered by synthetic tests: the Current Controls baseline (step 1), the quaternion pose with pole continuity
(`drag_up_sign`), grab-pan with grazing-ray fallback, screen-coherent keyboard / edge pan, the land spring arm and
`bound_delta()` fade, radar footprint clipping and the heading indicator, continuous strategic zoom with overview
hysteresis, `Zoom_Camera` through `set_distance_target`, `Ctrl + Space` / ScrollLock follow, the MovieMode key-up
swallow, `ease_reset` / `ease_home` (gated: Current Controls still calls `reset()` / `home()`), chord promotion and
draining with command-emission asserts, cursor lock and focus-loss release, and the two options.

## Findings

1. **Not landed.** The rework is one local commit on `feat/tactical-camera-rework`, not pushed and with no pull request,
   so the `landing` check has not run on it. Nothing records a `dev.cmd check` or a `dev.cmd suite retail` / `vulkan`
   run for it.
2. **No recorded decision.** The proposal asks for a named exception to `docs/DECISIONS.md "Current focus: parity tiers 1
   and 2 only"`, Current Controls as the rollout default, and confirmation of full roll on land. None is in
   `docs/DECISIONS.md` yet, yet the code is a tier-3 port feature.
3. **Unmodified `[` / `]` roll defaults reach Current Controls.** `engine/ui/src/hotkeys.cpp` adds them as secondary roll
   bindings whenever the player kept the default roll binding, in either mode. The proposal made them conditional on
   "checking saved-profile migration"; no test covers loading an older profile or a profile whose player bound `[` / `]`
   elsewhere.
4. **No simulation CRC guard for the new mode.** The proposal's rollout asks for unchanged CRCs from identical commands
   with Tactical 360 on. Command emission is asserted in `test_camera_rework.cpp`, but no replay fixture runs with the
   mode on.
5. **Playtests outstanding.** Step 4 makes `LMB + RMB` the Tactical 360 default only after a Windows playtest of rapid
   selection, orders and fleet facing; the land / space views (poles, terrain clearance, radar, story and cinematic
   handoffs) need by-eye checks too. Neither has evidence.
6. **`engine/ui/src/camera.cpp` holds two camera modes and the galactic camera.** Tactical 360 is about 1150 lines
   interleaved with the retail-derived path through `if (tactical360())` branches. A separate module behind the same
   controller interface would keep the retail path readable and testable on its own.
7. **Classic Retail is unclaimed.** The proposal reserves the name for a preset verified against retail across gestures,
   zoom, overview and reset. No such preset or retail evidence exists; Current Controls carries port changes (WASD,
   free rotation).
8. **Deferred scope is not tracked.** Galactic camera changes, manual space altitude (`target.z`), alternate 6-DoF
   trackball orbit styles and HUD compass / pivot overlays were deferred to after tactical playtesting, with no issue.
9. **Default for new profiles is undecided** (the proposal's last open decision), and waits on finding 5.

Related camera work in other boxes: #730 (tag ledger: lens flares, light sources and the tactical camera light,
`roadmap:MCX2`).
