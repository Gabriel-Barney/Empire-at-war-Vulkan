# Retail and port captures, 2026-12-02 (by Claude driving both windows)

Retail FoC (Steam, 3840x2160 desktop, screenshots downscaled to 1456x819) and the port (`build\bin\alamo_game.exe`, 1920x1080 window, build of 2026-12-01). Images are in this folder. Nothing here is posted to GitHub yet.

## #424 selection portraits and radar right-click (retail, land skirmish Corellia, 4 Stormtrooper squads, one portrait per squad)
| Action | Retail | Port guess | Verdict |
|---|---|---|---|
| Plain click on a portrait | selection narrows to that squad | not asked | recorded |
| Shift-click | removes that squad (3 remain, its circle disappears) | removes | matches |
| Ctrl-click | keeps only the clicked squad | keeps the group's first unit | matches for one-squad portraits; a multi-unit portrait was not tested |
| Double-click, camera moved away | camera does not move; selection narrows to that squad (first click of the pair) | does not centre | matches |
| Right-click on the radar | the selected units start moving toward the point (fighters' blip drifted toward it over 10 s; squads walk too slowly to see in 5 s) | issues a move order | matches (an earlier reading of "nothing happens" was a too-short wait and is retracted) |

Images: retail-424-*.

## #422 selection brackets (partial)
- Land squads: a ground circle per squad (green), a health bar above the squad's top edge with a white flag at its right end; the control-group number is drawn at each squad circle's centre (retail-land-*). No bracket pieces on infantry.
- Space squadrons: a full rounded-square bracket with a yellow glow, holding the squadron icon, health bar under its bottom edge, flag at the bottom-right (retail-space-selection-brackets-zoom).
- Not captured: mixed land selection with a hero and a vehicle (barracks orders produced no units in the time given), a damaged unit, shield / power bars, and hover over an enemy ship. #422 stays open for those.

## #321 asteroid fields on the space radar (retail vs port, The Maw Installation)
- Retail: blue grid backdrop, 4 pale translucent grey discs, no visible border at this size, no other blips except the two forces (retail-space-radar-asteroids-zoom).
- Port: black backdrop with no grid, 4 darker grey discs with a lighter border, and about 30 small green dots around them (port-space-radar-zoom). The forces differ between the two runs, but the backdrop and the green dots are not about forces.
- Verdict: differs. Three differences to file: backdrop grid missing, disc colour / border, green dots (neutral asteroid objects drawn as blips?). Not yet traced in code.

## Not done
#313, #315, #319, #296, #75, #998, #1014 (by-eye checks of the port), #1000, #318, #425, #427 (retail galactic captures), #48, #52, #158 (playtests).
