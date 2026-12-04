# Tactical camera rework

**Revised proposal (v2) for review**

Make it easier to move between close combat and a tactical overview, keep a battlefield point locked under the mouse while panning, and orbit smoothly in full 360 degrees around a pivot or moving formation — while keeping Empire at War's selection and order gestures completely dependable during combat.

This first release covers tactical land and space battles. Galactic camera changes, manual space altitude (`target.z`) controls, alternate 6-DoF trackball orbit styles, and HUD compass/pivot overlays stay deferred until after tactical playtesting.

## Proposed controls

Target control layout for the new **Tactical 360** mode:

| Input | Proposed behavior in the new tactical mode |
| --- | --- |
| LMB click, double-click, or drag | Existing selection behavior, including same-type double-click selection and box selection. |
| RMB click, double-click, or drag | Existing orders, sell/ability palette clicks, and formation/fleet-group facing drag. |
| LMB + RMB drag | **Target default orbit gesture** (horizontal drag yaws around world up; vertical drag pitches around the camera's right axis). Landed and validated in step 4 before becoming the default in the new mode. |
| Ctrl + MMB drag | Always-available alternate orbit gesture (used as the initial orbit gesture during steps 2–3 before chord orbit is turned on by default). |
| MMB drag | 1:1 ground-locked grab-pan: grabs the battlefield point under the pointer and moves it with the mouse. A single unmoved MMB click has no camera action. |
| Alt + MMB drag (or Alt + LMB + RMB drag) | Smooth analog roll around the camera's view axis. |
| Wheel and existing zoom keys | Continuous multiplicative tactical zoom across normal range and overview levels. Wheel zoom-in anchors to the pointer where possible; zoom-out pulls back around the pivot. |
| WASD and enabled edge scroll | Screen-coherent pan on the tactical plane. WASD retains its camera-only rule with any modifier. |
| Arrow keys and roll bindings | Keep arrow yaw/pitch and Numpad 4 / 6 for roll. Add unmodified `[` / `]` as primary TKL-friendly roll defaults (exact-modifier `None`, avoiding `Shift+[` and `Alt+[/]` ability slots) after checking saved-profile migration. |
| Ctrl + Space | Frame the current selection's 3D bounds and smoothly follow it until the player pans or explicitly moves the camera target. |
| ScrollLock (`CameraTether`) | Enters the same smooth pan-to-release follow on the current selection (without forcing a distance re-frame). |
| Backslash (`\`) or Numpad 5 | Smoothly level the horizon (zeros roll and un-inverts), keeping the pivot, zoom, and last meaningful heading near vertical. |
| End (`CameraReset`) | Ease orientation, zoom, and FOV back to defaults while **keeping the current pivot**. |
| Home (`CameraHome`) | Ease orientation, zoom, and FOV back to defaults **and** return the pivot to the map's saved home position. |
| Insert (`TacticalOverview`) | Cycle through the overview levels defined for the current camera. |

Keep the existing behavior as the rollout default under **Current Controls**, and offer **Tactical 360** as an opt-in mode in **Camera and Controls**. Reserve the name **Classic Retail** strictly for a preset verified against retail across gestures, zoom, overview, and reset. Switching modes preserves saved key bindings and clearly shows the active mode; any explicit player binding or preference takes precedence over a new default. Keep all port camera options in **Camera and Controls** (retail's **Gameplay Options** dialog takes no port controls). Under **Current Controls**, retail's `Both Mouse Buttons Rotate` checkbox in Gameplay Options keeps its existing behavior; under **Tactical 360**, the Camera and Controls chord-orbit setting owns `LMB + RMB` orbit cleanly so the two dialogs never conflict.

## Orientation, 360-degree scope, and script handoffs

Use a unit quaternion for orientation in **Tactical 360**, derive an orthonormal `(right, forward, up)` basis directly from it, and pass the resolved pose through `CameraParams` to rendering, picking, and radar.

- **Full 360-degree scope:**
  - **Space:** Full unconstrained yaw, pitch (smoothly crossing both zenith and nadir), and roll.
  - **Land:** Full 360-degree yaw and roll, with free pitch constrained only where needed to keep the eye clear of terrain (see *Land clearance* below).
- **Pole continuity:** Capture `drag_up_sign` from `cam_up.z >= 0` at the start of an orbit drag and hold it for that drag so sweeping across a pole cannot reverse horizontal steering mid-drag; the next drag while inverted automatically matches screen direction.
- **Easing:** Keep mouse orbit and grab-pan direct and responsive (with an optional smoothing knob), and use critically damped easing for selection focus, `Backslash` horizon leveling, `End`, `Home`, and discrete overview jumps. Strategic zoom-out preserves orientation by default (auto-level on zoom-out can be evaluated as an opt-in preference after playtesting).
- **Cinematic, story, and HUD interoperability:**
  - Preserve story/cinematic camera ownership, scripted moves, and transitions back to player control.
  - Add an explicit `set_distance_target(float)` path for scripted `Zoom_Camera` (`engine/apps/game/app/app_story_camera.cpp`) so multiplicative interactive zoom never alters non-snapped Lua zoom calls.
  - Define exact quaternion contracts for `yaw_deg()` / `set_yaw_deg()` (used by `Rotate_Camera_By`, `Rotate_Camera_To`, and attract mode), `pitch_yaw_at_defaults()` / `reset_pitch_yaw()` (used by the `b_camera_t` HUD button), and `SavedCamera` (`engine/apps/game/include/alamo/game/battle_fx.hpp`), ensuring the controller remains value-copyable and that `restore()` clears transient drag, follow, and cursor-capture state.

## Gesture ownership, chord latch, and Windows capture

Place chord ownership beside the existing pointer router (`engine/ui/include/alamo/ui/hud_input.hpp`). Treat Win32 raw relative mouse input and cursor capture/clipping as `engine/rhi` Window responsibilities, and gesture state as a UI responsibility.

- **Chord promotion (`LMB + RMB`):** A chord may claim both buttons when both presses belong to `PointerTarget::World` and the first button's gesture is still pending. Already-committed actions (including a double-press move order) keep their existing timing, and active targeting modes, HUD gestures, or modal dialogs keep their own input.
- **Zero-leak cancellation and draining:** On promotion to orbit, explicitly cancel any pending drag-select box or right-drag facing / fleet-group preview. Route relative deltas to the camera and consume both buttons through `ChordDraining` until **both** buttons have been released. A canceled press must never emit a click, completed drag, sell/ability palette open, or double press downstream.
- **Cursor lock and drawn cursor:** While orbit-dragging or roll-dragging, capture relative Win32 mouse deltas, hide/pin both the OS cursor and the engine's drawn `MouseCursor` (`engine/apps/game/app/app_screens.cpp`), and restore cursor position cleanly on release, window focus loss (`WM_ACTIVATEAPP`), or screen change.
- **`Ctrl + Space` vs. `MovieMode` (`Space`) key-up:** Because `MovieMode` triggers on unmodified `Space` key-up (`engine/apps/game/app/app_cinematic.cpp`), releasing `Ctrl` slightly before `Space` would otherwise launch Movie Mode. Record when `Space` was consumed by `Ctrl + Space` on press and swallow its matching key-up from `BattleCam::movie_key_up`.

## Pan, zoom, terrain, and radar

- **Grab-pan (`MMB`):** Raycast the initial pointer hit onto the tactical plane (`z = target.z`) in space or the visible terrain surface on land. Hold that world point under the pointer each frame by correcting the displayed pivot while projection and map bounds allow it. If the ray misses or grazes the surface near the horizon, fall back smoothly to distance-scaled camera-relative pan and re-anchor once a valid hit returns. Clamp cleanly at map bounds without accumulating hidden offset that later snaps the camera.
- **Keyboard and edge pan:** Resolve movement against the displayed camera basis projected onto the tactical plane. Near degenerate projections (looking straight down/up or rolled near 90°), carry a stable horizontal heading and blend smoothly as projection recovers. Verify zero control reversals or discontinuities across inverted, rolled, and near-vertical views.
- **Continuous strategic zoom:** Use multiplicative distance steps in **Tactical 360**, deriving min/max range and overview thresholds from loaded `TacticalCameras.xml` data (including mods). Smoothly interpolate FOV and automatic pitch through overview transitions, and apply hysteresis to `overview_level()` so HUD icons and overlays stay stable near a threshold. Do **not** trigger retail's `FrameEffectAlpha` cross-fade (`overview_changes()`) during smooth continuous scroll traversal; reserve it for discrete `Insert` jumps and **Current Controls**. On wheel zoom-in, correct the displayed pivot over the zoom transition to keep the original pointer hit anchored where feasible; at bounds or without a valid hit, zoom around the pivot. While following a selection, zoom around the followed selection and keep the follow active.
- **Land clearance and view bounds:** Keep the pivot anchored on the terrain (`Location_Follows_Terrain`). If the desired eye violates `Min_Height_Above_Terrain`, shorten the effective camera arm to the nearest clear position along it; if even the minimum arm length intersects terrain, constrain the displayed orbit to a clear pose while keeping the pivot grounded, and smoothly restore the requested arm length as clearance returns. Smoothly fade `bound_delta()`'s frustum margin `m` to `0` across near-horizontal and near-vertical pitches so crossing `0°` or `90°` never snaps the pivot (`engine/ui/src/camera.cpp`). Land's zoom pitch spline drives pitch until the player manually pitches; `Backslash` (Level Horizon), `End`, or `Home` re-engages automatic pitch.
- **Radar footprint:** Bound or clip `camera_footprint()` (`engine/ui/src/hud_radar.cpp`) when view rays graze or cross the horizon, and preserve clean winding when rolled or inverted. When no usable ground quad exists (for example looking upward in space), draw a small heading indicator at the pivot. Verify shallow, inverted, and rolled views in both land and space before enabling **Tactical 360** by default.

## Selection focus

`Ctrl + Space` computes the current selection's 3D bounding sphere (including ship altitude `z` in space), frames it using the narrower of the horizontal and vertical FOVs, and enters smooth damped follow while leaving orbit and zoom fully under player control. Recompute the target center from surviving units each frame and release follow automatically when none remain. Release follow immediately on deliberate pan (`WASD`, edge scroll, `MMB` grab-pan), radar navigation, `Home`, or scripted camera takeover. Keep existing control-group and wing jump shortcuts unchanged for the first release.

## Rollout and acceptance

1. **Capture the baseline.** Record current gesture outcomes, mode-specific camera constants, overview transitions, `End`/`Home` behavior, and story/cinematic handoffs as regression cases protecting **Current Controls**.
2. **Land the quaternion pose, pan, terrain, and radar changes behind `Tactical 360`.** Exercise `Ctrl + MMB` orbit and `Alt + MMB` roll through both poles in space and across terrain on land. Verify `MMB` grab-pan by reprojecting the anchored world point to the pointer across zoom levels (one-pixel target under valid intersections). Verify grazing-ray fallback, smooth `bound_delta()` across `0°`/`90°`, terrain spring-arm clearance, radar footprints, and renderer/picking agreement.
3. **Land continuous strategic zoom, selection focus, and script handoffs in separate changes.** Verify continuous zoom, overview hysteresis, absence of scroll-induced `FrameEffectAlpha` flashes, scripted `Zoom_Camera` accuracy, 3D bounding-sphere framing across aspect ratios, `Ctrl + Space` key-up suppression against `MovieMode`, follow release on pan/destruction, and options/binding migration round trips.
4. **Land `LMB + RMB` chord orbit independently.** Exercise both press orders, both release orders, same-frame transitions, re-press during `ChordDraining`, double-press move orders, sell/ability palette clicks, HUD and targeting ownership, focus loss (`WM_ACTIVATEAPP`), and the next ordinary click. Assert on emitted selection and order commands as well as HUD/fleet-group previews. Playtest rapid selection, command issuing, and fleet facing on Windows before flipping `LMB + RMB` on as the default orbit gesture of **Tactical 360**.

Run `dev.cmd check` for every implementation change, and run the relevant local retail or Vulkan suite (`dev.cmd suite retail` / `vulkan`) whenever game data or GPU paths are touched. Verify unchanged simulation CRCs on an existing replay/command-stream fixture from identical commands, and separately test live-input command emission since camera pose and chord ownership determine what a click emits.

## Decisions for review

- Approve a tactical-camera focus exception under `docs/DECISIONS.md "Current focus: parity tiers 1 and 2 only"` for the v1 scope above.
- Approve **Current Controls** as the initial rollout default, with **Tactical 360** as opt-in and `Ctrl + MMB` used for orbit during steps 2–3 before promoting **`LMB + RMB` orbit + `MMB` grab-pan** to the **Tactical 360** default after step 4 playtesting.
- Confirm whether **Land** keeps full 360-degree roll (within terrain clearance) as specified above, matching `docs/DECISIONS.md "Camera and controls"`.
- Decide after land and space playtesting whether to make **Tactical 360** the default for new profiles.

References: `docs/DECISIONS.md "Camera and controls"`, `docs/DECISIONS.md "Current focus: parity tiers 1 and 2 only"`.
