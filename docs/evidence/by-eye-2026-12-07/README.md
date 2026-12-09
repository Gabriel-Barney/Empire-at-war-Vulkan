# Port captures for the phase-2 by-eye reviews (2026-12-07)

These are port captures from `alamo_game`, taken with `--hidden --audio null`. Unless a row says otherwise, they are 1920x1080.

The weather shots and the FSR/XeSS shots come from main c0eed03f. The battle review shots and the Coruscant shot come from branch `claude/319-review-shots` at de99ac9d, which adds the `ALAMO_SMOKE_REVIEW` and `ALAMO_SMOKE_ZOOM_PLANET` steps.

Create each `--png-dir` folder before the run.

## #1102 and #1061: weather

Benchmark captures from a fixed save, at frame 400:

```
alamo_game --benchmark fixed --bench-save F --bench-ticks N --bench-png-dir D --bench-png-every N --bench-preset bm-medium|bm-high --bench-no-verify
```

| File | What it shows |
|---|---|
| port-1102-hoth-snow-noaa.jpg, -zoom | Hoth snow with bm-medium, which has AA off. The flakes show. |
| port-1102-hoth-snow-taa.jpg, -zoom | The same frame with bm-high, which uses TAA. The flakes are gone, so TAA erases them (#1374). |
| port-1061-dagobah-rain-noaa.jpg, -zoom | Dagobah rain with AA off. The streaks are under a pixel wide (#1375). |
| port-1375-dagobah-rain-noaa-zoom.png | The same save with #1375 (branch `claude/1375-rain-kite`), frame 400 with bm-medium, a 2x crop at (900, 200). The streaks now draw as full-pixel lines down their axis. |
| port-1375-dagobah-rain-noaa-zoom4.png | A 4x crop at (380, 320) of frame 200 of that run: two streaks about one pixel wide and about 45 pixels long, centred on their axis. |

## #1027: Coruscant close-up

```
ALAMO_SMOKE_CAMPAIGN_SET=Sandbox_Equal_Footing_Empire ALAMO_SMOKE_ZOOM_LIGHT=1 ALAMO_SMOKE_ZOOM_PLANET=Coruscant alamo_game --smoke campaign ...
```

| File | What it shows |
|---|---|
| port-1027-coruscant-closeup.jpg | The galactic camera zoomed onto Coruscant. The city planet is dark, with no red tint. Compare it with `docs/evidence/by-eye-2026-12-06/retail-1022-1027-coruscant-closeup.jpg`. |

## #319: battle feedback

```
ALAMO_SMOKE_REVIEW=1 ALAMO_SMOKE_SCREENS=1 alamo_game --smoke land ...
```

| File | What it shows |
|---|---|
| port-319-move-ack.jpg | The move order right after it is sent: the green ping ring with its centre dot, and the waypoint beacon posts. |
| port-319-queued.jpg | Queued orders, drawn as dotted per-unit path lines. |
| port-319-paused.jpg | The pause banner ("Game Paused" / "Resume Game") over the paused battle. |
| port-319-tooltip.jpg | The object tooltip: title bar, icon, price and dark-blue body. |

## #75: faction emblems at 4K

| File | What it shows |
|---|---|
| port-75-4k-emblem-rows.jpg | A crop of the save/load screen at 3840x2160 (`--smoke saveload --width 3840 --height 2160`). The faction emblem draws on the faction and save rows. |

## #107 and #108: FSR and XeSS

Each run passes `--video-options FILE` with `aa_mode=taa` plus `upscaler=fsr|xess` and `upscale_quality=quality|performance`. The skirmish smoke has a space battle, and the land smoke has a land battle. All eight runs passed and printed `video: FSR 4.1.2` or `video: XeSS XeSS 2.0.2`.

| File | What it shows |
|---|---|
| port-107-fsr-quality-land.jpg | FSR Quality, land combat. |
| port-107-fsr-performance-space.jpg | FSR Performance, space combat. |
| port-108-xess-quality-land.jpg | XeSS Quality, land combat. |
| port-108-xess-performance-space.jpg | XeSS Performance, space combat. |
| port-107-108-land-zoom.jpg | 3x crops of the same land combat frame, one row per run. The moving troopers on the left and the selected squads on the right show no ghost trails. |

## #158: galactic HUD, all three factions

```
ALAMO_SMOKE_CAMPAIGN_SET=Sandbox_Equal_Footing_<Empire|Rebel|Underworld> ALAMO_SMOKE_SCREENS=1 ALAMO_SMOKE_ZOOM_LIGHT=1 alamo_game --smoke campaign ...
```

| File | What it shows |
|---|---|
| port-158-empire-galactic-sheet.jpg | Contact sheet of every Empire campaign smoke shot (main 3463066d). |
| port-158-rebel-galactic-sheet.jpg | The same for the Rebel campaign. |
| port-158-underworld-galactic-sheet.jpg | The same for the Underworld campaign. |
| port-158-droid-log-before.jpg | The Droid Log listing the raw story dialog file name "Dialog_Expansion_GC_Solo". |
| port-158-droid-log-after.jpg | The same page with #1382: only advisor rows, so it is empty at this point. |

## #159: 4K pass

All of these come from `--width 3840 --height 2160`. The hidden window is 3840x2130 on this desktop. The full-frame shots are scaled to half size; the `-1to1` files are crops at full size.

| File | What it shows |
|---|---|
| port-159-4k-tactical-bar-hover-1to1.jpg | The tactical bar, minimap and a hover tooltip at 1:1. |
| port-159-4k-space-battle-1to1.jpg | Space battle selection rings, bars and group numbers at 1:1. |
| port-159-4k-victory-loss-list.jpg | The victory screen with long loss lists. |
| port-159-4k-resolution-list.jpg | The Display options resolution list at 4K. |
| port-159-4k-campaign-score.jpg | The campaign score screen. |
| port-159-4k-planet-closeup.jpg | The galactic planet close-up with the Base Layout. |

## #1383 and #379: scripted QA leftovers

These come from main 7467c369 plus this branch's smoke steps, at 1280x720:

```
alamo_game --smoke skirmish --fleet-groups ...
ALAMO_SMOKE_CAMPAIGN_SET=Sandbox_Equal_Footing_Empire ALAMO_SMOKE_SCREENS=1 ALAMO_AUDIO_LOG=FILE alamo_game --smoke campaign ...
ALAMO_SMOKE_VOICE=1 ALAMO_AUDIO_LOG=FILE alamo_game --smoke land|skirmish --battle-max-frames 14000 ...
```

| File | What it shows |
|---|---|
| port-1383-fleet-group-locked.jpg | A locked fleet group (N, then Y): the group ring and its header tab in the selected-unit bar. |
| port-1383-fleet-group-ungrouped.jpg | The same ships after U: the group ring and the header tab are gone. |
| port-1383-galactic-labels.jpg | The galactic map: planet names sit to the right of each planet, clear of the fleet and hero icons (U12). |
