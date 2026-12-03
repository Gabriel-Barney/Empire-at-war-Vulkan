# How a story-linked battle opens: the start fade, bars and draw order

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export (#998, 2026-12-03). Tiers: **[H]** read directly, **[M]**
inferred with good support, **[L]** guess. Addresses are image offsets from 0x140000000.

This settles legacy docs/re/BATTLE_TRANSITIONS.md §2.9.9 item 1, the meaning of LINK_TACTICAL P10 / P11. The "start
in cinematic" globals 0x140b15410 / 0x140b15414 of legacy docs/re/STORY_PRESENTATION_LUA.md §1.5 are game mode manager
fields: GMM (0x140b153e0) +0x30 and +0x34.

## Who sets the start flags [H]

- The GMM constructor `0x16fa0` and the mode end `0x35cfc0` reset them: +0x30 = 1, +0x34 = 0.
- `0x28f590` starts a queued linked-battle record (GMM+0xf0). It copies record +0x16c / +0x170 / +0x171 into GMM+0x30 /
  +0x34 and the overlay, and it is the only other writer of +0x30 / +0x34.
- The record is filled by `0x28bd70`. Its 10th / 11th / 12th arguments become +0x16c / +0x170 / +0x171. There are two
  callers:
  - **LINK_TACTICAL** (`0x45f9c0`): P9 (default 1), P10 and P11, each read with atoi.
  - **The corruption mission** (`0x52bf50`, "Corruption underway at %s"): P9 0, P10 1, P11 0. It also passes P8
    sandbox 0, P12 resolution 0, P13 banner 1 and P14 flagship split 0.

## What `0x28f590` does with them [H]

| Value | Effect |
|---|---|
| P9 | Cinematic controller `0x2cbb50` (+0x34e / +0x34f). GMM+0x30 := P9. |
| P10 | Overlay 0x140a28c10: `0x44cb50` sets +0xf. +0x83 := !P10. GMM+0x34 := P10. |
| P10 and P9 != 1 | 0x140b27ee0 = 0, 0x140b27ee4 = 6 (a camera request; End_Cinematic_Camera uses 1 / 5), overlay +0x10 = 1. |
| P11 | Overlay `0x44cd50` sets +0xe. 0x140a28c91 (the Lock_Controls byte) := P11. |

## The overlay update `0x44bc90` [H]

- **+0xe set:** it waits while the attached mode's vf +0x48 answers true, then `0x44cc20` (Letter_Box_On) runs and
  +0xe is cleared. `0x44cc20` puts both bars in at the full Letterbox_Height and hides the HUD, the same HUD flags as a
  bar-in.
- **+0xf set:** it waits the same way, then `0x44cad0` (Fade_On) runs and +0xf is cleared. Fade_On is the black quad at
  alpha 255, so the screen stays black until the script fades in.
- **+0xf clear and +0x83 set:** Fade_On, then a 1.0 s fade-in (+0xc = 1, +0xd = 1, duration and timer 1.0); +0x83 is
  cleared.
- What vf +0x48 means is not read. Legacy STORY_PRESENTATION_LUA calls it the mode's pre-start hold [M].

## The save-game load `0x52d10` [H]

- +0x18 of the load object is set only when the loaded file's name is `[AutoSave]`.
- With it set, after the GMM's own load, it re-applies the saved GMM+0x34 / +0x30:
  - `0x2cbb50(controller, +0x30)`;
  - `0x44cb50(overlay, +0x34)` and `0x44cd50(overlay, +0x34)`: the **start flag**, not P11, drives both the fade and
    the bars;
  - the same +0x34 with +0x30 != 1 camera request, this time with 0x140b27ee4 = 2;
  - 0x140a28c91 := +0x34.
- Any other save load does none of this.

## Draw order: the fade under the GUI dialogs [H]

- The 2D GUI scene 0x140a619f0 has six object lists. Its draw `0x25c8c0` draws them in list order, each list in
  insertion order. The add calls are `0x25c080` (list 0), `0x25c2b0` (list 2), `0x25c190` / `0x25c100` (list 4; the
  second inserts after a given object) and `0x25c220` (list 5).
- `0x25c2b0` is called only by the cinematic overlay (`0x44b30x`..`0x44cc2x`), for the fade quad and both bars.
- The GUI components and dialogs (`0x1401cxxxx`..`0x1401fxxxx`, the button and dialog code) add their quads with
  `0x25c190` / `0x25c100`, to list 4.
- So any GUI dialog draws over the story fade and the bars. The re-add on each fade call (STORY_PRESENTATION_LUA §1.3)
  only orders the fade against the bars, inside list 2.

## Port (#998)

- `game::battle_start_overlay` (engine/apps/game/include/alamo/game/story_ui.hpp) holds the rules:
  - a new link start gives P10 → Fade_On, P11 → Letter_Box_On and the input block;
  - an `[AutoSave]` load gives P10 → all three;
  - any other load gives none.
- `App::story_script_mode_check` applies them to the story overlay (`story_fade_`, `story_box_`) when the battle screen
  comes up. The load screen holds the sim, so no script op lands first. They go on top of a loaded game's restored
  overlay (#1014).
- `App::build_story_fade` adds the fade quad to dialogs layer 0 next to the bars, before `GuiManager::build`.

## Not ported

- **P10 and P9 != 1:** the camera request (0x140b27ee0 / ee4) and overlay +0x10.
- **P10 off:** the 1 s fade-in from black (+0x83). When it plays against the galactic-to-tactical load is not known.
- **The corruption mission's record values above:** the port's record keeps 0x28c640's reset values (P9 1, P10 off, P13
  on, P14 on). Changing them changes hashed sim state (arrival, flagship split), so it is left for its own change.
