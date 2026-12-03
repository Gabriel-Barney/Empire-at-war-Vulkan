# The story overlay: what it saves, and the keys it eats

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export and the disassembly (#1056, 2026-12-03). Tiers: **[H]** read
directly, **[M]** inferred with good support, **[L]** guess. Addresses are image offsets from 0x140000000.

The story overlay is the object at `0x140a28c10`. It holds the Lua fade, the letterbox bars, and the RTS camera's scripted
scroll and rotation. The Lua cinematic camera is a different object, `CinematicClass` at `0x140b27a10` (docs/re/BATTLE_CAM.md).

## No QuickSave while the script locks the controls [H]

Retail capture (#1056): during the Kessel intro, F6 (QuickSave) and F5 (QuickLoad) do nothing. After the cinematic, F6 saves.

- **The key handler** is `0x61fe0` (key-down). Before the hotkey dispatch `0x63f00`, it asks these in order:
  - the GUI;
  - the overlay's key-down `0x44b3a0`;
  - the cinematic controller's key-down `0x2cbd00`.
- **`0x44b3a0`** returns the overlay's +0x81 byte (`0x140a28c91`) when no GUI dialog is open (`0x1c3c40`) and the key is not
  Esc. A true return makes `0x61fe0` return 1, so the key is consumed.
- So while +0x81 is set, every key-down but Esc is eaten before `0x63f00`. That covers:
  - QuickSave (slot 81 calls `0x55c00`) and QuickLoad (slot 82);
  - control groups, abilities, and every other hotkey.
- **`0x55c00` itself** only refuses when the game-mode manager is changing mode: `0x28af60`, GMM +0x18 in {1, 2, 4}.
- **Who sets +0x81:**
  - Lua `Lock_Controls(v)`, `0x543060`: `seta [0x140a28c91]` on `v > 0`; a bad argument clears it.
  - Loading the [AutoSave], or a story-linked battle's start (`0x52d10`), sets it to P11.
  - The overlay's attach (`0x44b500` area) clears it together with +0x82.
- **The shipped intro** `STORY_UNDERWORLD_ACTI_M01_LAND.LUA` calls `Lock_Controls(1)` before `Start_Cinematic_Camera()`, and
  `Lock_Controls(0)` in its cleanup.
- **Esc still reaches** the controller: in state 4 it runs `Story_Handle_Esc`.
- **[port]:**
  - `ui::HotkeyDispatcher::set_keys_swallowed`, set every frame from `App::story_keys_swallowed`: the Lua lock, or the
    linked battle's P11 hold (`LinkedBattleOverlay::input_held`).
  - The LOCK_CONTROLS story reward is a different byte (`0x140b30392`) and does not eat keys.

## What the overlay saves (writer 0x44c120, reader 0x44b770) [H]

The writer and reader are chunk 0x18 of the game-mode manager's save (`0x28c900` / `0x28b080`). The field list, with what
the overlay's own code does with each field:

| tag | field | meaning |
|---|---|---|
| 1, 7 | +0xf, +0xe | the mode-start Fade_On and letterbox-on requests (P10, P11) |
| 2, 3, 4, 5, 6 | +0xd, +0xc, +4, +8, +2 | the fade: running, direction, duration, time left, quad attached |
| 8, 9, 10, 11, 12, 13 | +0x21, +0x20, +0x14, +0x18, +0x1c, +0x22 | the bars: running, in or out, duration, time left, height, quads attached |
| 0x11, 0x10 | +0x5c..+0x64, +0x6c | `Scroll_Camera_To`'s target, and the object it tracks (-1 none) (`0x44c770`) |
| 0xf, 0xe | +0x69, +0x68 | scrolling; +0x68 is only ever cleared |
| 0x12, 0x13..0x16 | +0x80, +0x70 / +0x74 / +0x78 / +0x7c | `Rotate_Camera_By` / `_To`: rotating, delta, start yaw, duration, elapsed (`0x44bfc0`, `0x44c020`) |
| 0x17..0x1a | +0x58..+0x5b | the HUD-hide flags the overlay changed and restores |
| 0x1b, 0x1c | +0x81, +0x82 | the key lock above, and the byte `0x44cd90` sets |
| 0x1d, 0x1e | +0x50, +0x54 | two floats the overlay's own update writes |
| 0x1f, 0x20 | +0x10, +0x83 | a camera request, and the fade in from black after a load |

- **The cinematic controller is not in it** [H]. Neither the writer nor the game-mode manager's save references
  `0x140b27a10`, and no save writer writes its state (+0x37c).
- **The tactical mode's shutdown ends the controller:** land `0x3bbd70`, space `0x4d97a0`, both through `0x2cbb80`. [M] that a
  load runs them.
- **Scroll in a running Lua cinematic:** in state 4, `Scroll_Camera_To` becomes a cinematic move on the next overlay update
  (`0x44c7a0`) and +0x69 is cleared, so a save never holds a pending scroll there.
