# Holocron statistics chart players

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export and the disassembly (#997, 2026-12-02). Tiers: **[H]** read
directly, **[M]** inferred with good support, **[L]** guess. Addresses are image offsets from 0x140000000.

## The chart draw [H]

- **`0x970b0` draws the data chart.** Its callers are the Holocron dialog's handlers `0x96420` (it names
  `IDC_DATA_CHART_RADIO`, `IDC_RADIO_ECONOMY`) and `0x96d90` (the radio-button switch). It fills `IDC_STATIC_START`,
  `IDC_STATIC_MIDDLE`, `IDC_STATIC_END`, `IDC_Y_MIN`, `IDC_Y_MAX` and `IDC_Y_CAPTION`, then renders the lines into
  `IDC_DATA_CHART_IMAGE`.
- **It never walks the player list.** It looks up three factions by name and takes one player for each:
  - `0x3303d0(faction list 0xa172d0, name)` returns the faction whose name matches, case-insensitive (`_stricmp`).
  - `0x294d30(player list 0xa16fd0, faction)` returns the first player in list order whose faction (+0x68) is that
    faction, or null.
  - The three names are the strings at `0xb16ae0`, `0xb16b20` and `0xb16b60`. Lines are drawn in that order.
- **A missing faction or player has no line.** Each of the three is skipped when its player is null.
- **Data.** Each player's history is the vector at player +0x3c8, with 0x14-byte samples. Field +0 is the day.
- **Too little history.** If any of the three players that exist has fewer than 2 samples, `0x970b0` returns before it
  draws anything. A player with exactly 1 sample draws no line.
- **Multiplayer.** A line is drawn only when its player is the local player (`0x294a40`) or the game is not multiplayer.
  The multiplayer test is `0x28af60(0xb153e0)`, as read in GAMEPLAY_OPTIONS_AND_MOUSE.md [M].
- **The Y scale quirk.** The third player's samples count towards the axis maximum only when the second player exists.

## The three names [H]

- `0xb16ae0` / `0xb16b20` / `0xb16b60` are the GameConstants fields `Good_Side_Name`, `Evil_Side_Name` and
  `Corrupt_Side_Name`, not literals. GameConstants is the static object at `0x140b15800` (constructor `0x2c4370`
  called from `0x1400173e0`), and the field table puts those three strings at +0x12e0 / +0x1320 / +0x1360.
  FoC's GAMECONSTANTS.XML sets them to REBEL, EMPIRE and UNDERWORLD.
  - The HUD copies them to +0x2708 / +0x2728 / +0x2748 (`0x2fd352`, `0x30c1cb`). Its faction-icon pick and Death Star
    switch read them as Rebel, Empire, Underworld (SPACE_SPECIAL_WEAPON_UI.md, TACTICAL_COMMANDBAR_COMPONENTS.md).
  - The story loader `0x28dbe0` uses them in the same order to pick the player for the campaign's three story-name
    fields (+0x48 / +0x68 / +0x88, Rebel / Empire / Underworld story name).
  - The port loads all three (`galactic::EconomyConstants`); `sim::campaign_plot_sets` picks the story-name players by
    them (#724). `holocron_chart_players` and `space_weapon_faction_icon` still use FoC's three names.

## The rule

The chart lists, in this order, the first player of the Good, Evil and Corrupt side factions (FoC: Rebel, Empire,
Underworld), where each exists. No other faction is ever charted, so Neutral, Hutts and Pirates players never appear.

## Port

- `game::holocron_chart_players` (`engine/apps/game/src/hud_feeds.cpp`) is the rule. `Holocron::sample`
  (`engine/apps/game/app/game_info.cpp`) samples only those players.
- Not ported:
  - The multiplayer filter. The port has no galactic multiplayer (DECISIONS.md "Multiplayer code removed").
  - The fewer-than-2-samples early return.
  - The Y scale quirk.
