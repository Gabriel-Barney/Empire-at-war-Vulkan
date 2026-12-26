# Frame effects: wipe, alpha cross-fade, fake motion blur (#66)

Source: the Ghidra export of StarWarsG.exe (x64, RVAs below). Evidence tags as in the other docs/re files.

## The three effects [H]

The renderer's init (`0x17f...`, the shader loads around `Engine\SceneBloom` / `Engine\SceneHeat`) creates:

| Effect | Object | Shader | Globals |
| --- | --- | --- | --- |
| Wipe | `alD3dTransitionEffectLinearWipe` (`0x1b1b10`) | `Engine\FrameEffectWipe` (PrevSceneTexture, WipeFraction, two more) | `0x140a6fdd0` |
| Alpha cross-fade | `alD3dTransitionEffectAlphaFade` (`0x1b20b0`) | `Engine\FrameEffectAlpha` (PrevSceneTexture) | `0x140a6fde0` |
| Fake motion blur | the effect itself | `Engine\FrameEffectFakeMotionBlur` (BlendFactor, RadialBlur, PrevFrameTexture) | `0x140a6eb48` |

One mode word, `0x140a6fe80`, picks the running one: 1 wipe, 2 alpha, 3 fake motion blur, 0 none.

- `0x181af0(mode)` sets the mode and zeroes the alpha fade's clock (+0x38) and the wipe's (+0x2c).
- `0x181c50(dt)` runs the mode once: for 1 / 2 it steps the effect (+0x20), stops it when done (+0x28 true, mode 0),
  else draws it (+0x30). Mode 3 draws the motion blur from PrevFrameTexture and copies the frame again each frame.
- `0x181b30` (the wipe's texture, direction and length) and `0x181bd0` (BlendFactor / RadialBlur) **have no callers**.

## The request path [H]

- `0x25fb10(mode)` stores a pending request (`0x140b0a108`).
- `0x25fb30(dt)` runs from the frame function `0x60330`, before the GUI draw (`0x28c520`): first `0x181c50(dt)`, then a
  pending request copies the frame into PrevSceneTexture (`0x181c20`: `0x198380(rt, 0) == 0`) and, if that worked,
  `0x181af0(mode)`. The request is then cleared either way.
- `0x60330` passes **0.025** (`0x3ccccccd`) to `0x25fb30` [H]: Ghidra types `0x25fb30` as `void(void)`, but the wrapper
  calls `0x181c50` first, with the register unchanged. The fade's clock therefore steps by 0.025 per drawn frame, not
  by the frame time. (An earlier version of this file read the constant as 0.1.)

Every caller of `0x25fb10` passes **2**: the alpha cross-fade is the only effect the shipped game requests. The wipe
and the fake motion blur are loaded but never started.

## The alpha cross-fade [H]

- Length: `0x181bb0(0.25)` (`0x1b2250`, +0x34) with every request.
- Step: +0x38 += dt (`0x1b2260`); done when length ≤ t (`0x1b2280`).
- Draw (`0x1b22a0`): one full-screen quad with PrevSceneTexture, diffuse colour white and alpha
  `clamp(1 − t / length, 0, 1) × 255`.
- The blend state lives in the effect file (`FrameEffectAlpha.fx`), which was not read: src-alpha / inverse-src-alpha
  is assumed from the quad's diffuse alpha [M].

So a request made in frame N captures frame N; frames N+1 to N+9 draw the capture over the new view with alpha 0.9 down
to 0.1; at frame N+10 (t = 0.25) the fade is over.

## Who requests it [H]

All in the tactical camera controller (`TacticalCameraControllerClass`, the overview fields `Tactical_Overview_*`
+0xb0..0xcc of the camera type):

- `0x2ce520` (the zoom notch): the change into overview level 1 or 2 by zooming out at the maximum distance, and the
  change down one level by zooming in (level 2 sets the +0x9c countdown, which ends in level 1; level 1 sets +0xa4,
  which ends in level 0).
- `0x2d07b0` (hotkey slot 76, Overview): 0 → 1 → 2 → 0.
- `0x2ce9c0(cam, fade)`: back to level 0, the fade only when `fade` is true. The land / space mode updates (`0x3bad20`,
  `0x4d9110`) call it with true while the battle cam (`CinematicClass 0x140b27a10`) runs; Esc (`0x61fe0`, key 0x1b)
  calls it with false.
- The frame loop `0x5d990` requests it once when a flag (`0x140b2f1d8`) is set; no writer of that flag was found [L].

The camera change itself waits 2 frames (+0x9c / +0xa0 / +0xa4 count down in the camera update), so the captured
frame shows the old view.

## The overview's pose [H] (#1817)

- The pose is set at once, under the fade: distance, pitch and FOV of the level (`0x2cf2f0`). Nothing blends.
- An overview looks at height 0 (`0x2d0df0`, flag +0x8c). The smoothed ground height (+0x58) counts only in the normal view.
- The look-at's margin to the map edge is `aspect` times as wide to the sides, and is measured from the look-at itself.
  The normal view measures it from half a margin ahead of the look-at.
- Level 2 also sets yaw 0 and takes the shorter of `Tactical_Overview_Distance2` and the distance that shows the whole
  map. The port does neither.
- Zoom notches are ignored during the 2 frames of the countdown. The port counts them.

TR 3.5.1, 2026-12-26: retail shows the full width at most 0.35 s after the last notch and then stands still. The port
drifted for about 3 s: the wider margin moved the look-at off high ground, and the view then followed the ground down.

## The HUD in the overview [H] (#1817)

The camera update `0x2cf2f0` calls `0x30efc0(HUD, 0)` when the overview is entered from level 0 in a tactical mode, and
`0x30efc0(HUD, 1)` when it is left. That function counts HUD +0x26a0 up or down. On the first count and the last it sets
the hidden flag of `i_main_skirmish` (0xe1), `i_main_reinforce` (0x218, brought back only when it was shown before) and
`pause_shell` (0x2ab).

- While +0x26a0 is above 0, the HUD draw `0x2ff5a0` skips its passes, and R / `b_reinforcement` (`0x2e5580`) do nothing.
- The reinforcement rings need the list shown (REINFORCE_REGION.md), so they go as well.
- The world pass `0x300c00`, which draws the unit icons (`0x3120c0`), does not test +0x26a0. Unit icons and bars stay. This
  rests on the decompile: the TR captures of 2026-12-25 show an empty screen, with no unit selected.

Port: `WorldHudContext::overview` (`ui::overview_hides_interface`, set by `game::begin_hud_frame`). The hidden HUD is still built, so ability and order
hotkeys follow the selection; its quads and hit boxes are dropped. [port] Tactical 360 keeps the HUD: its overview is part
of the normal zoom range.

## The port

- `render::FrameFade` (`engine/render/include/alamo/render/frame_fade.hpp`): the request, the 0.025 step, the 0.25
  length and the alpha law. [port] 60 steps per second of wall clock, so the fade lasts 1/6 s at any frame rate.
- `Renderer::apply_frame_fade` (`engine/render/src/frame_fade_pass.cpp`, `shaders/frame_fade.hlsl`): the capture into a
  PrevSceneTexture image and the blended full-screen pass.
- The game app requests a fade for each battle-camera overview level change
  (`TacticalCameraController::overview_changes`) and draws it over the battle world before the HUD.
- The camera's zoom-in goes down one level (2 → 1 → 0), as `0x2ce520`.
- The battle cam leaves an overview level with the fade (`0x2ce9c0(cam, 1)` from the mode updates while the cam runs).
- Not ported: the wipe and the fake motion blur (no retail trigger); the `0x140b2f1d8` request [L].
- The camera shows the old view for the frame the fade captures, then cuts to the new one. The port has no Esc exit
  from the overview, so every port change fades.
