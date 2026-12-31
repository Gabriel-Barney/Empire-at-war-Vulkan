# Cameras, controls and hotkeys

The galactic and tactical cameras, bindings and pause. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Camera and controls

Gabriel, 2026-10-27 (later rows dated). Port features beyond the original, binding for the cameras, bindings, HUDs and
the game host; marked `[port: Gabriel]` in code.

- **Pause:** a pause button on the galactic and the tactical level, plus a rebindable pause hotkey. A pause goes through
  the command stream (port event 63, subtype `kPortPauseSubtype` "PA"), so replays stay valid. In a battle it stops the sim
  ticks: it changes when they run, never what they compute. On the campaign map it stops the galaxy, as in retail, and the
  ticks go on, so orders, story events and scripts still run (2026-12-26, #2149; `docs/re/GALACTIC_PAUSE.md`).
- **Camera FOV:** adjustable field of view for the galactic and the tactical camera, separate settings. Presentation
  only, never read by the sim. A chosen tactical FOV also holds in the overview levels, and keyboard and edge
  panning scales with it, so the view moves across the screen as fast as with the data's FOV (2026-12-25, #1816, #1817).
- **Galactic map FOV zoom (2026-12-11, #1526):** rebindable **Galactic Map Zoom In** and **Galactic Map Zoom Out**
  actions in Camera Controls, defaulting to mouse wheel up and down, narrow and widen the galactic camera FOV within
  its existing `[15°, 60°]` range during play. When a wheel direction is bound to galactic map FOV zoom, it adjusts
  FOV instead of triggering retail's wheel planet closeup zoom. In a planet's close-up the plain wheel down always
  returns to the galaxy (2026-12-26, #2158). Presentation only, never read by the sim.
- **Tactical camera rotation:** a full 360 degrees, free on yaw, pitch and roll with no clamps (`free_rotation`).
- **Movement keys:** camera movement defaults to W A S D in both modes (rebindable). W, A, S and D are used only for
  camera movement: any default hotkey on them, with or without Ctrl / Shift / Alt, moves to another key. The arrows freed
  by this drive yaw / pitch, Numpad 4 / 6 roll.
- **Queueable unit actions:** Shift+click queues an order after the unit's current ones; a plain click clears the queue.
  Each queued order is a command in the stream with a "queued" flag; the queue lives in the sim, so it is deterministic
  and replays. The HUD draws each unit's queue as a dotted path with numbered markers.
- **Mission holocron opens at campaign start** (2026-11-13; updated #1528): a new galactic conquest (not a loaded save,
  skirmish or the attract demo) opens the mission holocron by itself once its first story chapter is added and no other
  story dialog, cinematic or battle prompt is up; a campaign with no chapter in its first 300 unlocked ticks never opens
  it. Retail only flashes the holocron button. Presentation only.
- **Squadron wings** (2026-11-13): in tactical battles the local player's fighter squadrons form one wing and its bomber
  squadrons another. Buttons at the left edge (FIGHTERS n / BOMBERS n) and F2 / F3 select a whole wing, Shift adds it,
  Ctrl centres the camera only, a second press within 0.4 s centres the camera; whole squadrons up to the 127-unit cap.
  (The squadron-of-12 resize of the same day was removed on 2026-11-17; squadrons are retail's, see `docs/MODS.md`.)
- Fleet and ship names, fleet cohesion and fleet groups are their own sections of `docs/decisions/fleets.md`.

## Tactical 360 stays at its v1 scope

Recommended options of #1209, #1210, #1211, #1212 and #1213, taken in an unattended run (2026-12-07) after the
Tactical 360 playtests (#1181, #1182).

None of the five deferred extensions is built: the galactic camera keeps its retail-derived controls (#1209; amended
2026-12-11 by #1526 for rebindable galactic map FOV zoom under "Camera and controls"), the space
pivot stays on the tactical plane (#1210), the orbit stays yaw-around-up / pitch-around-right with Alt+MMB roll and no
trackball style (#1211), the HUD gets no compass or pivot overlay beyond the radar's footprint and heading chevron
(#1212), and zooming out to the overview keeps the player's roll and pitch, with Backslash and End to level it (#1213).

Why: the land and space playtests turned up nothing that any of them would fix (the one defect, the land orbit snap at
the terrain, was fixed in the orbit itself). None of them is retail behaviour, and "Tactical camera v1 scope" covers
the v1 scope only.

Revisit any of them on a player's report that Tactical 360 needs it; the galactic camera also once Classic Retail
(#1185) is verified.

## Tactical camera v1 scope

Gabriel, 2026-12-05 (#1178). The v1 scope of
`docs/camera-rework-proposal-v2.md` (tactical land and space battles). Marked `[port: Gabriel]` in code.

- **Scope:** the Tactical 360 mode (quaternion orbit, MMB grab-pan, continuous strategic zoom, selection focus, terrain
  clearance, radar footprint, `LMB + RMB` chord orbit) and its tests, fixes and refactors are covered. The galactic
  camera, manual space altitude, trackball orbit styles, HUD compass / pivot overlays and auto-level on zoom-out stay
  deferred until the playtests (#1181, #1182) are in; each needs its own decision.
- **Rollout:** decided after the playtests; see "Tactical camera rollout" below.
- **Land roll:** land keeps full 360-degree yaw and roll, as "Camera and controls" says; free pitch is limited only
  where the eye would enter the terrain (the spring arm keeps it `Min_Height_Above_Terrain` clear). The orbit's pitch
  stops there too (#1182): it does not turn on under the ground while the drawn pose is lifted.

## Tactical camera rollout

Recommended options of #1181 and #1183, taken in an unattended run (2026-12-07) on the scripted land and space
playtests (`ALAMO_SMOKE_CAMERA=1`, `engine/apps/game/app/app_script_camera.cpp`; evidence on #1181 and #1182).

- **New profiles start in Current Controls** (`tactical_camera_mode=current`); Tactical 360 stays opt-in in Camera and
  Controls. Existing profiles keep their saved mode.
- **Chord orbit is on by default** (`chord_orbit=1` in a fresh profile): once Tactical 360 is chosen, `LMB + RMB`
  orbits. It acts only in Tactical 360; Current Controls keeps retail's Both Mouse Buttons Rotate. A profile saved
  before this keeps the `chord_orbit` it wrote.

Why: the chord passed every scripted check (both press and release orders, re-press while draining, box and double-click
selection, double-press moves, the ability palette and its targeting, focus loss), so the proposal's step-4 condition
for making `LMB + RMB` the Tactical 360 orbit is met. The proposal keeps Current Controls as the rollout default, and
nothing in the playtests argues for changing a retail player's first camera: the playtests were scripted, not played by
a person, and Classic Retail (#1185) is not verified yet.

Revisit if players who try Tactical 360 prefer it as the first camera, or once Classic Retail is verified.

## Classic Retail camera preset

Recommended option of #1185, taken in an unattended run (2026-12-07).

Camera and Controls lists a third tactical camera mode, **Classic Retail** (`tactical_camera_mode=classic`): Current
Controls without the port's additions. Yaw and pitch are clamped to the data (`Yaw_` / `Pitch_Min` / `Max`, free rotation
off, no roll), the scroll keys are the arrows while the player kept the port's W A S D, and the port's keyboard yaw /
pitch / roll / zoom keys do nothing. Wheel zoom, Insert overview levels, End, Home, edge scroll speed and the land pitch
spline are Current Controls' code, which already follows `docs/re` (`alamo_ui_tests`); a test checks that Classic Retail
gives exactly the same results for them.

Why: the proposal reserves the name for a preset verified against retail. The behaviours come from the decompile, but
the by-eye comparison against a retail capture (both-buttons rotate, zoom steps, overview levels, End / Home, edge
scroll, land pitch) has not been made, because the retail capture is blocked until the user is back. #1185 stays open
for that capture.

Revisit if the capture shows a difference: fix it in Current Controls' retail code, which both modes share, or in the
Classic Retail clamps and bindings.
