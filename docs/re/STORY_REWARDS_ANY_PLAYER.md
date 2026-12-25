# Story rewards of another player's plot set

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export (#1044, 2026-12-03). Tiers: **[H]** read directly, **[M]** inferred
with good support. Addresses are image offsets from 0x140000000.

**Rule [H]:** a fired story reward is carried out the same way whoever's plot fired it. Presentation rewards reach the
local HUD from any loaded plot set: the local player's, an AI faction's, or another human's.

## Which plot sets exist

- **Load_Plots, `0x28dbe0`.** It loads one plot set (`0x329aa0`, player = the third argument, stored at sub-plot +0x638)
  for each of these:
  - the campaign's `Rebel_Story_Name`, `Empire_Story_Name` and `Underworld_Story_Name` (+0x48 / +0x68 / +0x88);
  - each `<Story_Name>` "faction, file" pair.

  The player is the faction's first player (`0x294d30`). The set is loaded only when that player's +0x180 byte is set. +0x180
  is the "active" byte: `PlayerListClass::Deactivate` (`0x2940c0`) clears it. It is not `Is_Human`, which reads +0x62
  (`0x603960`). So AI factions get plot sets too.
- **The `<Story_Name>` list separates on whitespace and commas** (#1884). The field (type 0x1b, +0x360) is read by the shared
  field parser `0x51a280`, case 0x1b: strtok with the five delimiters space, comma, tab, LF and CR, empty tokens dropped,
  each token appended to a flat string list. `0x4af1a0` / `0x4af1f0` return items 2i and 2i + 1 as pair i. A list with a
  comma missing at a line end (Thrawn's Revenge, Caamas Crisis) therefore reads as clean pairs.
- **A plots file that cannot be read drops its own set only** (#1884). `0x329aa0` logs "Can't find story XML file called %s" and
  returns 0, for a missing file and for a syntax error alike (`0x2397d0` returns a negative value). `Load_Plots` does not
  look at the result and goes on to the next set. A listed plot that is malformed drops nothing else in retail: `0x329aa0`
  does not check what the plot constructor (`0x52d400`) read. The port drops that plot's whole set (`StoryModel::load_plots`).
- **A pair whose faction has no active player ends the list:** `Load_Plots` logs "Player not found for faction %s" and leaves
  the loop. The port skips that pair and reads on ([port], `sim::campaign_plot_sets`).
- **FoC's conquests give each AI faction a hero plot set,** for example `Story_Plots_Empire_AI_Heroes_EXP.xml` in a Zann
  conquest. Those plots fire only `SPAWN_HERO`, `UNIQUE_UNIT` and `BUILDABLE_UNIT`: no text, pointers, camera or speech. That
  is why the 2026-12-02/03 captures saw no AI story reward on the HUD.

## The reward path has no local-player test

- **The trigger, `0x455db0`** ("Story event %s triggered"), calls the dispatch `0x456970` directly. Its only local-player read
  is for the objective-added flash and sound (the local player's faction text). That read is not a gate.
- **The dispatch, `0x456970`**, switches on the reward type (the name / id pairs around 0xa29220: 0xb FLASH_GUI, 0xf SCREEN_TEXT, 0x14
  ZOOM_IN, 0x16 PAUSE_GAME, 0x18 POSITION_CAMERA, 0x19 LOCK_CONTROLS, ...).
  - The presentation cases write the global HUD, overlay and camera objects (`0x140b27f60`, `0x140b30350`, `0x140b27e60`,
    `0x140b30392`) with no player test. The SCREEN_TEXT handler `0x4614a0` has none either.
  - The cases that need a player take the plot's own (sub-plot +0x638), e.g. CREDITS `0x27f370`.
  - SWITCH_SIDES (0x13) reads the local player because it changes it.
- **[M]:** no event type adds a local-player test of its own. Among the trigger functions `0x452030`-`0x455a50`, only
  `0x455db0` reads the local player.

## Port

- `game::story_plot_presented(player)` is true for any loaded plot set.
- `App::story_reward_step` feeds every plot set's fired rewards, galactic and tactical, to the presenter and the media cues.
- The headless speech clock does the same, so the speech ends match the game.
- The Lua-side highlights are another path and keep the local player's plot sets. The Droid Log takes no story dialog lines (docs/re/DROID_LOG.md).
