# Retail captures, 2026-12-03

Retail Forces of Corruption (Steam, 3840 × 2160 desktop; screenshots downscaled to 1456 × 819, zooms cropped from
them), driven by Claude for the UI art and fonts run. This is the second batch, after
`docs/evidence/ui-retail-2026-12-02/`. Each file starts `retail-` and names the issues it answers.

| Image | Shows | Issues |
|---|---|---|
| `retail-1036-tutorial-prompt` | New Campaign tutorial prompt: text wrapped on 3 lines in a wide box | #1036 |
| `retail-1032-gc-setup-dialog` | Galactic Conquest setup: Official / Custom Maps (greyed), map list, galaxy picture, Conditions, difficulty, side | #1032 |
| `retail-427-998-kessel-intro-subtitle-letterbox` | Kessel (Underworld M01) intro: letterbox bars, subtitle "SPEAKER: line" at the top-left of the top bar | #427, #998 |
| `retail-427-hint-line-and-advisor-popup` | A story mission's "HINT:" line at the top-left and the advisor pop-up beside the advisor droid | #427 |
| `retail-427-1039-advisor-popup-kessel-cap-zoom` | Advisor pop-up close-up; the Kessel planet panel's unit cap reads "0/0" | #427, #1039 |
| `retail-427-mission-objectives-placement` | Mission Objectives list at the bottom-right in a story mission | #427 |
| `retail-427-zann-gc-objectives-hint` | Galactic Conquest objectives dialog with its "Hint:" line, as the Zann Consortium | #427 |
| `retail-422-kessel-heroes-selected`, `retail-422-hero-selection-zoom` | Two selected heroes: patterned faction-emblem rings, health bar above each, overlapping rings | #422, #1019 |
| `retail-422-enemy-station-hover`, `retail-422-enemy-hover-shield-hull-bars-zoom` | Hovering an enemy space station: green hardpoint markers, a blue shield bar above the green hull bar | #422 |
| `retail-1025-zann-gc-radar-zoom` | Galactic radar as the Zann Consortium: red, yellow, blue and grey planet dots | #1025 |
| `retail-158-zann-gc-start-endor` | Zann Consortium GC start at Endor: credits 12,000, income 545 | #158, #1031 |
| `retail-1030-polus-planet-info-panel` | An enemy planet selected: the planet pop-up with icon, description and garrison pips | #1030 |
| `retail-319-425-battle-pending-banner` | "Polus: Space Battle Imminent!" banner with Begin and Auto-Resolve | #319, #425 |
| `retail-425-autoresolve-results`, `retail-425-after-autoresolve-credits` | Auto-resolve results: Battle Time 00:00:00, Salvage collected 0; credits afterwards | #425 |
| `retail-425-skirmish-results-battle-time` | A played battle's results: real Battle Time (00:03:56) and enemy losses | #425 |
| `retail-1040-space-load-screen-maw` | Space battle load screen: title, Historical Reference, Weather / Terrain / Population, map picture | #1040 |
| `retail-1040-land-load-screen-hoth`, `...-fields-zoom` | Land load screen: Weather "Clear, Snow, Blizzard" with an icon, Terrain, Population | #1040, #52 |
| `retail-52-hoth-start-clear`, `retail-52-hoth-unit-shadows-zoom` | Hoth skirmish drawn clear (no snowfall in 60 s); units cast directional shadows; cloud shadows on the ground | #52 |
| `retail-75-tooltip-stays-under-menu` | The Esc menu over a battle with the encyclopedia pop-up still drawn under it | #75 |

## Port captures (build of main at 2026-12-03, after #1007, #1008, #1020)

| Image | Shows | Issues |
|---|---|---|
| `port-998-kessel-intro-letterbox` | Kessel opens with letterbox bars after the crawl and a fade-in | #998 |
| `port-1014-load-midcinematic-bars-kept`, `port-1014-cinematic-end-bars-out`, `port-1014-load-clean-save` | A QuickSave taken mid-cinematic loads with the bars still in; they go out when the cinematic ends; a save without bars loads clean | #1014 |
| `port-427-kessel-subtitle`, `port-427-kessel-subtitle-wrap-zoom` | Cutscene subtitles wrapped in a narrow column on a dark plate that runs below the top bar (retail: one wide line in the bar) | #427 follow-up |
| `port-313-maw-start`, `port-313-maw-start-asteroids-zoom`, `port-313-maw-asteroids-zoom` | The Maw's asteroids in the port, to compare with `../ui-retail-2026-12-02/retail-space-maw-start.jpg` | #313 |
| `port-315-1019-alderaan-selection`, `...-zoom` | Land selection outline draped on the ground and merged across units; rings too large and doubled | #315, #1019 |
| `port-1040-space-load-screen-maw-empty` | The port's skirmish load screen: no title, text or fields | #1040 |

## Endor Xpress land skirmish, retail then port (Empire vs Rebellion)

| Image | Shows | Issues |
|---|---|---|
| `retail-52-endor-rain-start`, `port-52-endor-start` | Retail opens in rain with overcast light; the port opens in bright sun with no rain falling, though its units carry the rain icon | #52 |
| `retail-52-endor-tree-shadows-zoom` | Retail tree canopies darken the ground under them | #52 |
| `retail-1019-endor-squads-selected`, `retail-1019-squad-rings-merge-zoom` | Retail: one thick green ring per squad, overlapping rings merged into one outline, one health bar per squad with a white flag at its right end, a rain icon above | #1019, #422 |
| `port-1019-endor-selection`, `port-1019-422-endor-selection-zoom` | Port: one large doubled outline around the whole group, a health bar, flag and rain icon over every soldier | #1019, #422 |
| `retail-422-control-group-number-zoom` | Retail: after Ctrl+1 a white "1" at the centre of each squad's ring | #422 |
| `port-422-endor-unselected-icons-zoom` | Port: framed unit-type icons float over unselected squads (retail draws none) | #422 |
| `retail-319-move-ping`, `retail-319-move-ping-zoom`, `port-319-move-ping-zoom` | Move order: retail a full glowing green ring on the ground with a dot at its centre; port a green arc | #319 |
| `retail-319-waypoints`, `retail-319-waypoints-zoom` | Retail waypoint mode (left-clicks): a blue-lit beacon post at each point, joined by a thin pale red line; a green ring at the last | #319 |
| `port-319-waypoints`, `port-319-waypoints-zoom` | Port waypoint mode: left-clicks deselect; right-clicks place small numbered markers joined by green lines, with dotted lines from every unit | #319 |
| `retail-319-tooltip-layout`, `port-319-tooltip-layout`, `port-319-tooltip-zoom` | Tooltip of the Set waypoint button: retail a titled box with the button icon, pointed at by the advisor droid, plus the text on the command bar's bottom line; port the body text only, over the command bar | #319 |
| `retail-1040-land-load-screen-endor`, `port-1040-land-load-screen-endor` | Land load screen: retail title "Land Battle at Endor", full width; port title "Endor", 4:3 with black side bars, a different map picture | #1040 |

## Galactic Conquest as the Empire (Clusters, Easy), retail

| Image | Shows | Issues |
|---|---|---|
| `retail-1022-1027-coruscant-closeup`, `retail-1022-fleet-panes-start-zoom` | Coruscant close-up on day 1: three fleet panes, Piett alone in Fleet 1 and Boba Fett alone in Fleet 2 (stealth icon on the label); Base Layout button; the ground board; 8 build pads; the planet info panel; the dark city planet with orange lights | #1022, #1027, #1028, #1029, #1030 |
| `retail-425-drag-fleet-to-empty-pane`, `retail-425-drag-fleet-onto-fleet-zoom` | Dragging Piett into the empty Fleet 3 pane, then onto Fleet 2: the icon sits where it is dropped, Fleet 1 stays empty, Fleet 2 loses its stealth icon | #425 |
| `retail-1000-coruscant-planet-map` | Coruscant planet map: Ground forces in orbit, Unit Cap 5/10, Building Cap 0/8, the ability icons on the right | #1000 |
| `retail-1000-drop-onto-occupied-pad-swaps` | Dropping Boba Fett onto Veers's pad swaps them: Fett takes the pad, Veers goes back to orbit | #1000 |
| `retail-1000-1048-radar-blip-switches-map`, `retail-1048-back-after-blip-manaan-closeup` | A radar-blip click with the map open switches it to that planet (Manaan); Back then shows Manaan's close-up | #1000, #1048 |
| `retail-galaxy-unexplored-wireframe-planets` | Planets out of sight drawn as blue wireframe globes (Muunilinst, Bonadan) | #158 |
| `retail-425-byss-battle-banner`, `retail-425-hero-fleet-autoresolve-lost`, `retail-425-after-autoresolve-retreat` | A heroes-only fleet auto-resolving against Byss: lost, Battle Time 00:00:00, no losses either side, credits unchanged, the fleet back at Coruscant | #425 |

## Port by-eye checks of the lane merges (build of main at 2b950bb8)

| Image | Shows | Issues |
|---|---|---|
| `port-1023-graphics-dialog`, `port-1023-shadow-detail-four-rows` | Graphics: Shadow Detail lists Off / Low / Medium / High | #1023 |
| `port-1023-1039-endor-shadows-off-unit-cap` | Endor with Shadow Detail Off: no unit or tree shadows; the unit cap reads 0/9 | #1023, #1039 |
| `port-1033-keyboard-fields-zoom` | Keyboard options: each binding's text inside its field | #1033 |
| `port-1025-empire-gc-day1`, `port-1025-empire-radar-zoom` | Clusters as the Empire, day 1: own planets blue, the rest grey, one red blip, as in retail | #1025 |
| `port-red-lanes-zoom` | Lanes from Byss and from Dantooine to Wayland drawn red / pink (retail: white) | follow-up |
| `port-coruscant-closeup-before-lanes`, `port-closeup-nine-pads-zoom` | Coruscant close-up before #1022 / #1027-#1030 land; 9 build pads under the board (retail 8) | #1022, #1027-#1030, follow-up |
| `port-1024-coruscant-planet-map` | Coruscant planet map: the same 10 build-pad squares as retail | #1024 |
| `port-1000-drop-onto-occupied-pad-swaps` | A drop onto Veers's pad swaps Boba Fett and Veers, as in retail | #1000 |
| `port-1021-maw-space-start`, `port-1021-maw-radar-zoom` | The Maw radar after #1021: grid and field discs, no asteroid blips; compare `../ui-retail-2026-12-02/retail-space-radar-asteroids-zoom.jpg` | #1021 |

## Retail, Empire GC again: a hero over an enemy planet, lane colours

| Image | Shows | Issues |
|---|---|---|
| `retail-1067-empire-day1-lanes` | Day 1 as the Empire: the lane south from Byss is white while Byss's owner is unseen | #1067 |
| `retail-1067-byss-lane-red-once-seen`, `retail-318-1067-boba-over-enemy-byss` | Boba Fett's stealth fleet in orbit over Rebel Byss: Byss's label, blip and lane turn red once its owner is seen; with the fleet selected the command bar shows no ability row | #318, #1067 |

## Port by-eye checks, build of main at fe5541bf

| Image | Shows | Issues |
|---|---|---|
| `port-1028-1029-1030-coruscant-closeup` | Coruscant close-up: "Base Layout" on one line, the city board picture, the planet pop-up above Planet Info; no garrison on the board | #1028, #1029, #1030, #1083 |
| `port-1028-base-layout-opens-map` | A click on the Base Layout bar opens Coruscant's planet map | #1028 |
| `port-1030-planet-popup-zoom` | The pop-up's contents: name, Income, weather text, description (retail: badge, emblem, weather icon, pips) | #1030 |
| `port-1031-day1-income-zoom` | Day 1 as the Empire: income 1,400, credits 12,000 | #1031 |
| `port-1019-endor-squads-no-ring-zoom` | Three selected Stormtrooper squads on Endor: no selection ring | #1019, #1081 |
| `port-1019-endor-one-soldier-selected-zoom` | A click on one soldier selects that soldier alone, with no ring | #1081 |

## Retail answers for the needs-info tickets

| Image | Shows | Issues |
|---|---|---|
| `retail-1034-video-dialog`, `retail-1034-1035-advanced-video-dialog`, `retail-1034-game-dialog` | Main menu Options > Video, Advanced and Game: each dialog centred on the screen. Video and Advanced cover the bottom of EMPIRE AT WAR; Game covers all of it. Advanced also shows the slider step buttons | #1034, #1035 |
| `retail-1056-kessel-intro-before-f6`, `retail-1056-kessel-intro-f6-no-save` | Kessel intro (Underworld M01): F6 (QuickSave) during the cinematic writes no save and shows no dialog; the cinematic plays on | #1056 |
| `retail-1056-quicksave-after-intro-game-saved` | The same F6 once the cinematic is skipped (Esc): "Game Saved" dialog | #1056 |
| `retail-1038-popup-through-bar-top-strip`, `retail-1038-popup-tyber-behind-light-row` | Cursor resting on the command bar's top light strip over a unit standing behind it: the unit's encyclopedia pop-up shows | #1038 |
| `retail-1038-no-popup-units-behind-faceplate` | Units scrolled fully behind the solid faceplate; the cursor resting there shows no pop-up | #1038 |
| `retail-1032-clusters-map-picture-dots-zoom`, `retail-1032-heart-of-the-maw-map-picture-dots-zoom`, `retail-1032-heart-of-the-maw-conditions-zoom` | GC setup map picture: one grey dot per planet of the selected map (Clusters 33, Heart of the Maw 12) over the same galaxy picture, each map's planets at the same place in it | #1032 |
| `retail-1000-coruscant-planet-map-shield`, `retail-1000-shield-circle-zoom` | Coruscant's planet map with a Shield Generator built: a translucent cyan disc with a brighter rim, centred on the generator's pad; Building Cap 1/8 | #1000 |
| `retail-1037-1083-coruscant-closeup-paused-shield-pad`, `retail-1037-pause-banner-zoom` | Galactic pause: the "Game Paused" banner with a red "Resume Game" button under it. The close-up shows the garrison on the board and the Shield Generator in the 4th of 8 pads | #1037, #1083, #1068 |
| `retail-48-battle-esc-menu`, `retail-48-quit-current-game-confirm` | Tactical Esc menu (a gap between Options and Quit Game) and its "Quit Current Game?" confirmation, which replaces the menu | #48 |
| `port-48-galactic-esc-menu`, `port-48-quit-game-confirm` | The port's galactic Esc menu and its "Quit Game" confirmation, drawn over the menu | #48 |

## Port by-eye checks, build of main at dcf92227

| Image | Shows | Issues |
|---|---|---|
| `port-1035-game-dialog`, `port-1035-game-dialog-zoom` | Game options: step buttons at both slider ends (one click moves one step); the thumb is narrow and the checkbox labels white (retail: wide thumb, yellow labels) | #1035, follow-up |
| `port-1032-gc-setup-custom-maps` | GC setup: Custom Maps shown greyed out; no map picture yet | #1032 |
| `port-1067-empire-day1-lanes`, `port-1067-lanes-zoom` | Clusters as the Empire, day 1: the lane south from Byss and the Dantooine–Wayland lane are white | #1067 |
| `port-1068-coruscant-closeup-eight-pads` | Coruscant close-up: 8 pads | #1068 |
| `port-1048-blip-switches-map-manaan`, `port-1048-back-manaan-closeup` | A click on Manaan's blip with Coruscant's map open switches the map to Manaan (Unit Cap 2/10, Building Cap 0/2); Back shows Manaan's close-up, whose planet is drawn red (retail: blue ocean) | #1048, #1027 |
| `port-1055-1040-maw-load-screen`, `port-1055-maw-start` | The Maw space skirmish: the load screen and the planet panel name The Maw | #1055, #1040 |
| `port-maw-cohesion-over-planet-panel-zoom` | "Fleet cohesion: Loose (O)" drawn over the planet panel's top frame; a Tech row in the space panel (retail has none) | follow-up |
| `port-1054-radar-click-moved-camera` | A single click on the radar moved the camera | #1054 |
| `port-1037-tactical-paused`, `port-1037-pause-banner-zoom` | Tactical pause: the framed banner with a red Resume Game button | #1037 |
| `port-48-battle-esc-menu`, `port-48-battle-quit-confirm` | The port's battle Esc menu (no gap) and its "Quit Game" confirmation over the menu | #48 |
| `port-1019-1081-atst-double-ring-zoom` | A selected AT-ST: ring about the walker's size, drawn as two thin concentric lines | #1019, #1081 |
| `port-1060-waypoints-selection-kept` | Waypoint mode: three left clicks; the AT-ST follows them and stays selected | #1060 |

### Heart of the Maw as the Zann Consortium (Easy), same build, galactic time paused

| Image | Shows | Issues |
|---|---|---|
| `port-75-rename-ship-prompt-zoom` | Double-click on an unnamed StarViper's pad: the Rename ship prompt, empty, its hint line inside the box | #75 |
| `port-75-renamed-ship-tooltip-paused` | Still paused: the pad's tooltip reads the new name, "Viper One" | #75 |
| `port-75-rename-prompt-current-name-zoom` | The prompt reopened on that pad starts with "Viper One" | #75 |
| `port-75-rename-fleet-prompt` | Double-click on the faction icon by the "Fleet 1" label: the Rename fleet prompt | #75 |
| `port-75-fleet-name-tooltip-zoom` | Still paused: the icon's tooltip reads the new fleet name, "Zann Fleet" | #75 |
| `port-75-fleet-drag-applies-after-tick` | Fleet 1's header icon dragged onto the Fleet 3 pane while paused: nothing changed until time ran, then the ships stood in Fleet 3; a 1000-credit unit bought on the same tick is queued | #75, #158 |
| `port-158-zann-build-tooltip`, `port-158-zann-build-bar-zoom` | Felucia's Underworld build bar: green prices on every pad, the Grenadier's encyclopedia tooltip, land and space rows | #158 |
| `port-158-zann-credits-filter-zoom` | The credits filter: "+680" under Felucia, "+128" under The Maw | #158 |
| `port-queue-four-second-row-gone-zoom` | Felucia after a soldier and three 2400-credit units are queued: the bar's second row is gone | follow-up |
| `port-queue-full-build-bar-zoom`, `port-queue-full-tooltip` | Five items queued: every land pad shows a blank disc in place of its picture; the tooltip reads "Production queue full" | follow-up |

### Retail, Empire GC (Clusters, Easy): a full production queue at Coruscant

| Image | Shows | Issues |
|---|---|---|
| `retail-queue-full-coruscant`, `retail-queue-full-build-bar-zoom` | Five structures queued over the orange lights: the remaining pads keep their pictures and green prices | follow-up |
| `retail-queue-full-tooltip` | Hovering a pad: the Mining Facility card and the "Production queue full" tooltip | follow-up |

### Assault on Hoth land skirmish, port (dcf92227) then retail

| Image | Shows | Issues |
|---|---|---|
| `port-1040-hoth-load-screen` | Port load screen: title "Hoth", weather Clear / Snow / Blizzard, terrain and population fields, map picture | #1040 |
| `port-52-hoth-snow-phase`, `port-52-hoth-snow-phase-zoom` | About 40 s in, the snow weather icon is up: a few faint white flakes, no drifting snow layer | #52, follow-up |
| `port-52-hoth-after-snow-phase` | A minute later: the weather icon is gone | #52 |
| `retail-1040-hoth-load-screen` | Retail load screen: "Land Battle at Hoth", widescreen | #1040 |
| `retail-52-hoth-snow`, `retail-52-hoth-snow-zoom`, `retail-52-hoth-snow-30s-later` | Retail with the snow icon up from the start: dense white flakes and a blue-white blowing-snow layer drifting over the ground | #52, follow-up |

### Retail with Video > Widescreen unticked (3840 × 2160), Kessel; the setting was ticked again afterwards

| Image | Shows | Issues |
|---|---|---|
| `retail-1095-4x3-battle-esc-menu` | The battle Esc menu, with the empty slot between Options and Quit Game | #1095 |
| `retail-1095-4x3-quit-current-game` | Quit Game: the menu goes away and "Quit Current Game?" shows. The box is the same size as with Widescreen ticked (`retail-48-quit-current-game-confirm`) | #1095, #1093 |
| `retail-1095-4x3-no-returns-to-menu` | No: the Esc menu comes back | #1095 |
## Port by-eye checks, build of main at 04bd98d0

| Image | Shows | Issues |
|---|---|---|
| `port-1032-gc-setup-clusters`, `port-1032-clusters-dots-zoom`, `port-1032-heart-of-the-maw-dots-zoom` | GC setup map picture: the galaxy picture with grey planet dots: spread over the whole picture for Clusters, 12 in the lower right for Heart of the Maw | #1032 |
| `port-1026-coruscant-label-zoom` | Clusters as the Empire, day 1: "CORUSCANT" drawn in blue, "BYSS" in grey | #1026 |
| `port-1030-1083-coruscant-closeup`, `port-1030-coruscant-popup-zoom`, `port-1083-coruscant-board-garrison-zoom` | Coruscant's close-up: the pop-up has the badge, emblem, credits, weather icon, text and pips, with no Income row; the board shows two walkers, Veers, Tarkin and the Emperor | #1030, #1083 |
| `port-kessel-cinematic-jabba-no-text` | Underworld M01 intro cinematic, Jabba's hologram talking: no story text (retail: `retail-1056-kessel-intro-f6-no-save`) | follow-up |
| `port-1053-kessel-story-text-in-game` | After the cinematic: Han Solo's line at the top left, wrapped where retail wraps it | #1053 |
| `port-kessel-load-screen-loading`, `port-kessel-esc-on-load-screen-frozen`, `port-kessel-still-frozen-20s` | New Campaign: Esc while the Kessel load screen reads "Loading..." leaves a frozen battle view with no HUD, no crawl and no cinematic; Esc and clicks do nothing | follow-up |
### Retail space skirmish, The Maw Installation (Empire, Easy AI)

| Image | Shows | Issues |
|---|---|---|
| `retail-422-space-squad-icons-bars-zoom` | Unselected TIE squadrons: a blue-framed unit icon over each squadron, a green health bar under it with a white flag at its right end | #422 |
| `retail-422-space-maw-fighters-selected`, `retail-422-space-fighters-selected-zoom` | The two squadrons selected: the icon frames turn yellow, and every fighter gets two thin concentric green rings | #422, #1081 |

## Port by-eye checks, build of main at fc2bef47 (1920 × 1080)

| Image | Shows | Issues |
|---|---|---|
| `port-1081-squad-one-ring-zoom` | Endor Xpress land skirmish, Empire: a clicked stormtrooper squad gets one green ring around the whole squad. Each soldier still has its own bar and flag | #1081, #1057 |
| `port-1081-atst-ring-zoom` | A selected AT-ST: one ring, drawn with a bright inner and outer edge | #1081 |
| `port-1038-world-hover-popup`, `port-1038-faceplate-hover-no-popup` | Cursor over an AT-ST parked at the command bar's top edge shows its encyclopedia pop-up; the same walker with the cursor on the bar's solid faceplate shows none | #1038 |
| `port-1092-audio-slider-thumb-check-label-zoom` | Options > Audio: the slider thumbs keep their wide ridged shape; "Display Subtitles" is in dim yellow | #1092 |
| `port-skirmish-game-type-list-stays-open-zoom` | Skirmish setup: the game-type list (Land, Land Control, Space) is open on arrival and stays open over the combo after a pick | follow-up |
| `port-1098-hoth-snow`, `port-1098-hoth-snow-flakes-zoom` | Assault on Hoth after the snow phase starts: white flakes across the whole view, over the snow and the smoke; no drifting blue-white layer (#1102) | #1098, #1102 |
| `port-1022-coruscant-starting-fleet-panes` | Clusters as the Empire, day 1, Coruscant close-up: the officer's ship alone in Fleet 1, Boba Fett alone in Fleet 2, Fleet 3 empty | #1022 |

## Port at 734338db and retail (both 1920 × 1080 for the port, 3840 × 2160 for retail)

| Image | Shows | Issues |
|---|---|---|
| `port-1104-esc-on-load-screen-ignored`, `port-1104-begin-then-crawl` | New Campaign: Esc on the Kessel load screen is ignored and the screen stays; Begin then plays the opening crawl | #1104 |
| `port-1094-space-planet-panel-zoom` | Space skirmish, Geonosis: the planet panel has no Tech row, and "Fleet cohesion: Loose (0)" sits above the frame | #1094 |
| `retail-1117-skirmish-game-type-list` | Retail skirmish setup: the game type is an always-open list of three rows, in the order Land, Space, Land Control | #1117 |
| `port-422-space-isd-selected`, `port-422-space-isd-selected-hover` | Port, a selected Imperial Star Destroyer: the selection ring is about three times the ship's length, and no shield or health bar is drawn over the ship (the hover adds the hardpoint reticles and the encyclopedia pop-up) | #422, follow-up |
| `retail-422-space-station-selected`, `retail-422-space-station-selected-zoom` | Retail, Kuat, the selected level-1 space station: a ring with broken outer arcs about 1.4 times the station's width; a blue shield bar over a green health bar and a thin third bar at the station's top | #422 |
| `retail-422-space-damaged-bar`, `retail-422-space-damaged-bar-zoom` | Retail, a ship under attack by Han Solo's hero group: the unselected ship still shows its blue shield bar, and its damaged health bar is yellow | #422 |

## Build pads with low credits, and buying while paused (retail 3840 × 2160, port at 734338db 1920 × 1080)

Clusters as the Empire on Easy in both: structures bought at Coruscant, then at Ilum.

| Image | Shows | Issues |
|---|---|---|
| `retail-158-coruscant-prices-green-zoom` | Retail, Coruscant, 7,500 credits: every pad price is green | #158, #1124 |
| `retail-158-ilum-prices-white-zoom`, `retail-158-ilum-low-credits-zoom` | Retail, Ilum, 4,275 and then 2,275 credits: every price is white. Below 4,000, the 4000 pad keeps its picture under a darker grey | #158, #1124 |
| `retail-158-insufficient-funds-tooltip` | Retail: the greyed pad's tooltip reads "Insufficient funds" | #158 |
| `port-158-coruscant-prices-zoom`, `port-158-ilum-prices-zoom`, `port-158-ilum-low-credits-zoom` | Port: prices are green when affordable; the unaffordable 4000 pad is greyed with a red price | #158, #1124 |
| `retail-paused-purchase-queue-and-credits` | Retail, paused: two structures bought; the credits drop to 7,500 and both items show above the lights at once | #1125 |
| `port-paused-purchase-no-change-zoom` | Port, paused: four structures clicked; the credits still read 12,000 and nothing shows until unpause | #1125 |

## Port, Fires of Shola land skirmish at 734338db (1920 × 1080)

| Image | Shows | Issues |
|---|---|---|
| `port-52-shola-load-screen-weather-zoom` | The load screen lists the weather as "Ash storms, dust storms" | #52 |
| `port-52-shola-1080p`, `port-52-shola-rocks-zoom` | Five minutes in, no ash phase had rolled; the rocks show no clear blob shadow at this zoom | #52 |

## Port by-eye checks, build of main at 40fc24da (1920 × 1080)

| Image | Shows | Issues |
|---|---|---|
| `port-1117-game-type-order-zoom` | Skirmish setup: the game types listed Land, Space, Land Control, as in retail | #1117 |
| `port-1040-land-battle-at-dagobah` | The land battle load screen's title reads "Land Battle at Dagobah" | #1040 |
| `port-1057-squad-one-bar-flag-weather-zoom` | Dagobah Rush: a selected stormtrooper squad has one health bar, one flag and one rain icon for the whole squad | #1057 |
| `port-1061-dagobah-rain`, `port-1061-dagobah-rain-streaks-zoom`, `port-1061-dagobah-trees-rain-icon-zoom` | Rain phase (the rain icon is up): faint rain streaks over the buildings; the light stays bright, with crisp shadows | #1061, #52 |
| `port-1105-kessel-cinematic-jabba-text`, `port-1105-kessel-cinematic-text-zoom` | Kessel intro cinematic: Jabba's and Tyber Zann's lines are drawn across the top letterbox bar, wrapping to a second row when long | #1105 |

## Port by-eye checks, builds of main at f9437ce8 and de3e3ae4 (1920 × 1080)

| Image | Shows | Issues |
|---|---|---|
| `port-1040-maw-load-screen-map-picture-zoom`, `port-1040-bothawui-load-screen` | Skirmish load screens show the map's own picture: The Maw Installation (space), Bothawui (land) | #1040 |
| `port-1121-isd-selected-ring-bars-zoom` | The Maw: a selected Star Destroyer's ring, with broken outer arcs, is about the ship's length; its framed icon with a blue shield bar over a green health bar and a flag sits above the hull | #1121 |
| `port-1069-maw-radar-zoom` | The Maw radar: filled base, field ellipses, grey neutral icons, the four small markers between the fields, a solid camera frame | #1069 |
| `port-1058-space-group-digit-zoom`, `port-1058-land-group-digit-zoom` | After Ctrl+1 (space) and Ctrl+2 (land), the group number sits under the health bar | #1058 |
| `port-1059-bothawui-no-unit-icons` | Bothawui at the start: no framed unit icons over the squads or walkers | #1059 |
| `port-1124-coruscant-prices-green-zoom`, `port-1124-ilum-prices-white-zoom` | Build pad prices: green at Coruscant (below base price), white at Ilum (base price) | #1124 |
| `port-1125-paused-buy-credits-zoom`, `port-1125-paused-buy-queue-zoom` | While paused: two buys at Coruscant drop the credits from 12,000 to 7,500 at once, mark the pads, and show both items above the lights | #1125 |
## Retail and port, Clusters as the Empire, Coruscant and The Maw (1920 × 1080; port at de3e3ae4)

| Image | Shows | Issues |
|---|---|---|
| `retail-1069-maw-radar-1080p-zoom` | Retail Maw space radar at 1080p: five small grey field discs well apart, no small dots between them | #1069 |
| `retail-1040-maw-load-screen` | Retail's Maw skirmish load screen with the map's own picture, as in the port | #1040 |
| `retail-1100-coruscant-space-production-zoom`, `port-coruscant-space-production-tabs-zoom` | Coruscant (level 1 station), Space Production: retail and the port both list only the Probe Droid (23) and Space Station Level 2 (900); no ship that needs a higher station level is listed greyed | #1100 |
| `retail-1100-coruscant-station-level-2-tooltip`, `port-coruscant-station-level-2-tooltip` | The Space Station Level 2 tooltip: retail's price reads 900, the pad's price; the port's reads 1200 | |
| `retail-coruscant-structures-tabs`, `port-coruscant-structures-tabs` | The build bar's left column: retail draws the BattleCam clapperboard, then the Space Production globe, then the structures tab; the port draws a globe, the structures icon, then a globe | |
## Port by-eye check, build of main at f120a731 (1920 × 1080)

| Image | Shows | Issues |
|---|---|---|
| `port-1069-maw-radar-after-1138-zoom` | The Maw radar after #1138: field discs close to retail's size, no small square dots, no icons in the left and right fields; a dark disc at the bottom-left corner, where retail draws one around the player's base at the top-left | #1069 |
## Port by-eye check, build of main at a0197883 (1920 × 1080), Clusters as the Empire, Coruscant

| Image | Shows | Issues |
|---|---|---|
| `port-1136-coruscant-structures-tabs-zoom`, `port-1136-coruscant-space-production-tabs-zoom` | The build bar's left column reads, top to bottom, the BattleCam clapperboard, the Space Production globe and the structures tab, as in retail, in both tab views | #1136 |
| `port-1137-station-level-2-tooltip-900` | The Space Station Level 2 tooltip reads 900, the pad's price, as in retail | #1137 |
## Port by-eye check, build of main at ad42e1f3 (1920 × 1080)

| Image | Shows | Issues |
|---|---|---|
| `port-1143-maw-radar-seen-disc-zoom` | The Maw radar: the dark seen disc sits around the player's base at the top-left, as in retail; none at the bottom-left | #1143 |
| `port-1143-bothawui-land-radar-zoom` | Bothawui land radar: the seen area surrounds the player's walkers at the bottom-left | #1143 |## Playtests #48, #52, #422, #425: retail FoC and the port (build of main at ad42e1f3, 1920 × 1080)

| Image | Shows | Issues |
|---|---|---|
| `retail-52-shola-ash`, `port-52-shola-ash` | Fires of Shola land skirmish, Ash_Random: both draw ash and embers. Retail's ground and haze are deep orange-brown and its stormtroopers white; the port's ground is pale grey-beige and its stormtroopers are tinted orange | #52 |
| `retail-52-endor-shadows`, `port-52-endor-shadows` | Endor Xpress: tree shadows match in shape and direction; retail has more flower and grass clumps and darker lighting | #52, #1061 |
| `retail-422-byss-selected-isd` | Retail GC space battle at Byss: Piett's selected Accuser, the ring about the ship's length with broken outer arcs, shield over health bars well above the hull with no flag, Piett's gold-framed portrait on the hull, own squadrons in blue frames | #422 |
| `retail-422-byss-enemy-hover-zoom` | Hovering the enemy Space Station Level 1: green hardpoint reticles, a red centre reticle, the tooltip; enemy squadrons in red frames | #422 |
| `retail-422-damaged-bar-zoom` | A damaged ship's health bar turns yellow under the shield bar | #422 |
| `port-422-accuser-markers-zoom` | Port, The Maw space skirmish, the Accuser selected: a flag at the end of the bars, Piett's portrait floating above the bars with its own bar, own squadrons in small gold frames | #422 |
| `retail-425-byss-win` | Retail tactical win screen at Byss: Battle Time 00:04:25, enemy losses Space Station Level 1, no salvage line | #425 |
| `retail-48-byss-load-screen`, `port-48-byss-load-screen` | GC space battle load screen at Byss: the same fields, text and map picture; retail's title is red, the port's white; the port keeps the dialog's 4:3 shape (docs/DECISIONS.md "Graphics and display", the "Dialogs keep their shape" entry) | #48 |
| `retail-48-options-*` | Retail Options: Audio, Video, Advanced Video, Keyboard (Unit Control), Game | #48 |
| `port-48-options-*` | Port Options: Audio, Display, Graphics, Camera and Controls, Keyboard (Unit Control), Game, and the Display Mode drop-down open | #48 |
