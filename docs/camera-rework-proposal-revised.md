# Tactical camera rework

**Revised proposal for review**

Make it easier to move between close combat and a tactical overview, keep a battlefield point under the mouse while panning, and orbit a moving unit or formation. Keep the current selection and order gestures dependable during combat. The proposed first release covers tactical land and space battles. Galactic camera changes, manual space elevation, alternate orbit styles, and orientation overlays can be considered after tactical playtesting.

## Proposed controls

| Input | Proposed behavior in the new tactical mode |
| --- | --- |
| LMB click, double-click, or drag | Existing selection behavior, including same-type double-click selection and box selection. |
| RMB click, double-click, or drag | Existing orders and formation facing. |
| Ctrl + MMB drag | Orbit. Horizontal drag yaws around world up. Vertical drag pitches around the camera's right axis. |
| LMB + RMB drag | Optional orbit gesture, disabled by default during rollout. |
| MMB drag | Grab the battlefield at the pointer and move it with the mouse. A single MMB click has no camera action. |
| Wheel and existing zoom keys | Continuous tactical zoom. Wheel zoom-in anchors to the pointer where possible. Zoom-out pulls back around the pivot. |
| WASD and enabled edge scroll | Pan relative to the view on the tactical plane. WASD retains its camera function with modifiers. |
| Arrow keys and roll bindings | Keep arrow yaw and pitch and Numpad 4 / 6 for roll. Add rebindable bracket keys as accessible roll defaults after checking the binding table and saved profiles. |
| Ctrl + Space | Frame the current selection and follow it until the player pans or explicitly changes the camera target. |
| Backslash | Level the horizon, keeping the pivot and zoom and retaining the last meaningful heading near vertical. |
| End | Ease to the battle's initial camera pose. |
| Insert | Cycle through the overview levels defined for the current camera. |

Keep the existing controls as the default during rollout under **Current Controls**. Offer the new mode as an opt-in. Use **Classic Retail** only for a preset verified against retail across gestures, zoom, overview, and reset. Switching modes should preserve saved bindings and make the active mode apparent in Camera and Controls. An existing explicit binding or camera preference takes precedence over a new default. Keep port options in Camera and Controls.

## Orbit and gesture ownership

Use a quaternion for the new mode's orientation. Derive the displayed camera basis from it and pass the resolved pose through the existing camera parameters to rendering, picking, and radar. Preserve story and cinematic camera ownership, scripted camera moves, and transitions back to player control.

In space, support full pitch and roll. During a horizontal orbit drag, capture yaw direction at the start so crossing a pole cannot reverse steering halfway through that drag. Keep camera drag responsive and use easing for focus, reset, and explicit horizon leveling. Strategic zoom-out preserves orientation by default.

Put chord ownership next to the existing pointer router. A chord can claim both buttons when both presses belong to the tactical world and the first gesture is still pending. A committed action, including a move issued on a double press, keeps its existing timing. An active targeting mode, HUD gesture, or modal dialog keeps its own input.

On promotion to orbit, cancel the pending selection or facing preview explicitly. Send relative motion to the camera and consume both buttons through their final release. A canceled press must never be interpreted as a click, completed drag, or double press by downstream consumers. Release capture and restore the cursor when orbit ends, focus is lost, or another screen takes over. Treat relative input and cursor capture as Windows responsibilities and gesture ownership as a UI responsibility.

## Pan, zoom, and terrain

**Grab-pan.** Take the initial pointer hit from the tactical plane in space or from the visible terrain on land. Use that hit as the drag anchor and apply the correction to the displayed pose each frame. Maintain the pixel lock while the projection and map bounds permit it. If a ray grazes the surface or misses, continue with distance-scaled camera-relative pan and re-establish the anchor once a usable hit returns. At map bounds, stop at the permitted position without storing pan that would later jump the camera.

**Keyboard pan.** Resolve movement against the displayed view on the tactical plane. Near a degenerate projection, carry forward a stable horizontal direction and blend back as the projection recovers. Test inverted, rolled, and near-vertical views for control reversals and discontinuities.

**Strategic zoom.** Use multiplicative distance steps in the new mode and derive the available range and overview levels from the loaded camera data. Interpolate FOV and automatic pitch through supported overview transitions. Use hysteresis for overview state so the HUD stays stable near a threshold. Keep Insert as a direct shortcut to those levels. For wheel zoom-in, correct the displayed pivot over the transition to hold the original pointer hit where feasible. At bounds or without a usable hit, continue zooming around the pivot. While following a selection, zoom around that selection and preserve the follow.

**Land clearance.** Keep the pivot on the terrain. Shorten the effective arm when there is a valid camera position along it. If terrain leaves no valid position at the minimum arm length, constrain the displayed orbit to a clear pose while holding the pivot. Restore the requested arm length as clearance returns. Land's automatic pitch follows its zoom data until the player manually pitches. Level Horizon or End restores automatic pitch.

**Radar.** Bound or clip the visible footprint when the view crosses the horizon. If the footprint cannot be drawn, use a small heading marker at the pivot. Check land and space views that are shallow, inverted, or rolled before enabling the new mode by default.

## Selection focus

Frame the actual selection using the units' 3D bounds and the smaller of the horizontal and vertical fields of view. Include ship altitude in space. After framing, follow the bounds' center with damping and let the player control orbit and distance. Recompute the center from surviving units and release focus when none remain. Release immediately on deliberate pan, radar navigation, reset, or a scripted camera takeover. Keep existing control-group and wing shortcuts during the first release and use Ctrl + Space as the explicit follow gesture.

## Rollout and acceptance

1. **Capture the baseline.** Record current gesture outcomes, mode-specific camera constants, overview transitions, and story camera handoffs. Use the results as regression cases for the current controls.
2. **Land the pose and pan changes behind the new mode.** Exercise Ctrl + MMB through both poles in space. Verify grab-pan by projecting the anchored point back to the cursor across zoom levels, with a one-pixel target under valid intersections. Cover grazing rays, terrain clearance, bounds, and agreement between rendered and picked positions. Include radar footprint handling before the opt-in mode is offered broadly.
3. **Land strategic zoom and focus in separate changes.** Verify continuous pose and stable overview state with land, space, and mod camera data. Check framing across aspect ratios and focus release on pan or disappearance. Verify settings round trips and saved binding migration.
4. **Land the optional chord independently.** Exercise both press and release orders, same-frame transitions, re-press during draining, double-press orders, HUD and targeting ownership, focus loss, and the next ordinary click. Assert on emitted selection and order commands as well as previews. Playtest rapid selection, command issuing, and fleet facing on Windows before deciding whether the chord should become a default.

Run `dev.cmd check` for each implementation change. Run the relevant local retail or Vulkan suite when coverage requires game data or a GPU. Use an existing replay or command-stream fixture to verify identical simulation results from identical commands. Separately verify which commands live input emits, since camera pose and gesture ownership can change the result of a click.

## Decisions for review

- Approve a tactical-camera exception to the repository's current parity focus for the scope above.
- Approve **Current Controls** as the rollout default and **Ctrl + MMB** as the initial orbit gesture in the opt-in mode.
- Decide after land and space playtesting whether to make the new mode the default for new profiles. Evaluate default chord orbit independently.

[Camera and controls decisions](DECISIONS.md#camera-and-controls) · [Current parity focus](DECISIONS.md#current-focus-parity-tiers-1-and-2-only)
