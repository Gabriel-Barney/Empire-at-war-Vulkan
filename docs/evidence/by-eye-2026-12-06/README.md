# Port captures for by-eye reviews (2026-12-06)

These are port captures from `alamo_game` at main 757c4eab, taken at 1280x720 with `--hidden --audio null`.
They are here for the human by-eye checks that #696 and #1027 still need.
They show only the port's side; no retail capture was taken in this pass.

Before a run, create the `--png-dir` folder. A smoke writes its menu and attract shots before it creates that folder for its saves, so without it those PNG writes fail.

## #696: attract hull facing with mod data

Command:

```
alamo_game --game <FoC> --smoke skirmish --hidden --audio null --png-dir DIR STEAMMOD=<id>
```

AoL also needs these environment variables: `ALAMO_SMOKE_CAMPAIGN_SET=Sandbox_Balance` and `ALAMO_SMOKE_SKIRMISH_FACTION=1`.

| File | Mod | What it shows |
|---|---|---|
| port-696-aol-attract-cam1.jpg | Age of Legends 1463042552 | Attract camera cut 1. The battle shows through the menu scene's window, on the left. |
| port-696-aol-attract-later.jpg | Age of Legends 1463042552 | The attract demo, 130 ticks in. |
| port-696-aotr-attract-cam0.jpg | AotR 1397421866 | Attract camera cut 0. AotR's hologram room covers most of the battle. |

The smoke's own orientation check is the measurable result:

- **AoL:** 24 moving hulls, 24 nose-first, mean cos 1.000.
- **AotR:** 24 moving hulls, 21 nose-first, mean cos 0.849. The three misses are E_TIE_Defenders that drifted 11 to 13 units in 120 ticks.

Both mods draw their menu scene over the attract battle, so these frames show little of the hulls. A retail side-by-side of the same demos is the by-eye check.

The AotR model salvage (#1279) was checked with `alamo_mod_check STEAMMOD=1397421866`. The asset pass decoded all five models (EI_NAVAL_TROOPER_GEAR_ARM_MEDIC, W_GEOROCKCLSTR00 to 02, W_KORRIBAN_STATUE_B) under the `alo_trailing_material_dropped` rule. The report has 13 salvaged assets and 3 rejected, and all 3 rejected are retail-equivalent: an empty ALA and two DX10-header DDS files.

## #1027: galactic close-up colour

Command:

```
ALAMO_SMOKE_ZOOM_LIGHT=1 alamo_game --game <FoC> --smoke campaign --hidden --audio null --png-dir DIR
```

The FoC smoke campaign is Sandbox_Heart_Of_The_Maw_Underworld. It zooms onto Felucia, the first planet the player sees.

- **port-1027-felucia-closeup.jpg:** the zoomed-in close-up with the planet selected.
  - The disc is lit normally: green and grey surface, a yellow rim on the lit side, a dark night side.
  - It has no red or pink tint. Since #1310, the red cycle belongs to the pending-battle planet, not the selected one.

Coruscant is fogged for this campaign's player, so the Coruscant and Manaan close-ups against `retail-1022-1027-coruscant-closeup.jpg` still need a human.
