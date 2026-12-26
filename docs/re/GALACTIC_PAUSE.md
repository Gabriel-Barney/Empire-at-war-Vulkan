# Galactic pause: object animation

## Animate_During_Galactic_Mode_Pause [H] (#727)

- **The object animation loop `0x2be640`** runs every frame over the mode's objects (list at +0xf0), calling `0x3a6b80(object, dt, paused)` for each one.
- **"Paused"** means mode type 0 (galactic, vf +0xe0) with the pause counter `DAT_140b1540c` > 0.
- **While paused**, the loop animates the objects only when `Animate_During_Galactic_Mode_Pause` (GC +0x11e6c, `DAT_140b2766c`) is set. FoC sets `no`, so the galactic objects freeze while paused.
- **`0x4b2c00`** reads the same flag. When the mode reports paused (vf +0x48) and the flag is clear, it passes 0 as its time step to `0x362c60`.

## Port

- The galactic idle clips run on the galactic mode frame (`GalacticFrame::anim_frames`), which stops with the sim, so FoC's freeze is the default.
- **The pause** (`GalacticView::set_paused`) is set when either of these holds:
  - the mode's pause count, `GalacticSim::paused()` (the battle banner, a story block), during which the mode frame stops;
  - the player's pause was requested and its command has not run yet.
- **`render::GalacticPauseClock`** reads the flag. With the flag set:
  - it gives `GalacticFrame::pause_anim_frames`: 30 frames per second of wall time while paused;
  - it keeps that offset afterwards, so the clips do not jump back. It lives as long as the `GalacticView`;
  - the objects' clips (planets, the selection model) are posed at `anim_frames + pause_anim_frames`;
  - the route sparks stay on `anim_frames`, since they are not objects of the loop.
- **`0x4b2c00`'s dt 0** while paused with the flag clear is the default as well: nothing advances the mode frame then.

## Orders given while paused [H] (#1822)

Retail runs a paused player's orders at once. Purchases and sales work. The fleet orders test the pause counter first and
return without effect while it is above zero: FleetManagement `0x5af260`, MoveThroughObjects `0x3c4460` (the fleet drag,
`0x3d2f70`) and Invade `0x48ff50`; so do the special abilities, `0x4b4d70`. The order is gone; the resume does not bring it
back. Live retail (Thrawn's Revenge 3.5.1, 2026-12-25): a garrison dropped on a fleet slot while paused changed nothing, also
after the resume, and a ship dropped on an empty organiser fleet stayed in its fleet; unpaused, the same drops worked.

**Port:** the simulation tests the same counter. `GameSession::submit` also refuses those orders, and `MoveObjectToObject` (the
port's fleet drag), so that an open ability dialog stays open.

## What the pause stops [H] (#2149)

- The pause button on the map, `0x31f870`, raises the galactic pause counter `0x140b1540c` (`0x28bb80`); `0x31fcd0` lowers it
  (`0x28c720`). A pause in a battle sets the stop flag `0x140b153d0` instead.
- `0x31f870` does nothing while a battle is pending (`0x28af60`) or while the counter is up for another reason. The story
  rewards PAUSE_GALACTIC_GAME (0x52) and PAUSE_GALACTIC (0x61) raise the counter without that check (`0x456970`).
- The main loop `0x5d990` runs on: scheduled events `0x28d400`, the story service `0x3271d0` and the frame counter
  `0x140b0a320`. Story scripts are serviced by that counter (`0x52f720`), so they run while paused. Thrawn's Revenge needs
  this: its build filter tabs are a script that answers STORY_CLICK_GUI.
- What stands still tests the counter itself: the mode's services `0x2be640`, with the mode clock, builds, income and the AI.

**Port:** `GameSession::submit_pause` sends the pause as a command. On the campaign map it raises
`GalacticMode::push_pause`, live and in a replay, and the session ticks on. In a battle, and in a skirmish's hidden galaxy,
it stops the ticks (`GameSession::stopped`).

## The Game Paused banner [H]

0x31f870 shows pause_shell (component 0x2ab) with TEXT_GAME_PAUSED on text_attack (0x2ac), in
`Battle_Pending_Message_Color` (GameConstants +0x534), and TEXT_BUTTON_RESUME_GAME on attack_button (0x2ad). It serves the
galactic map and the battles alike: the mode only chooses the play button it lights (0x26a / 0x26d). 0x31fcd0 takes it down.

**Port:** `CommandBar::build_pause_banner`, used by `GalacticHud` and `TacticalHud`. The battle prompt has the same place and
goes first on the galactic map.
