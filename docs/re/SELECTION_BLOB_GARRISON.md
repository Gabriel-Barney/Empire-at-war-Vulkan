# The land garrison selection blob (#1081)

Retail FoC x64 `StarWarsG.exe`, read 2026-12-05 (lane-b RE pass of #1081). RVAs from image base 0x140000000.
**[H]** read and cross-checked, **[M]** read with one inferred link.

## Which material a selected unit's blob uses

- **The garrison test [H].** The selection blob builder `SelectBehavior` 0x3c1f90 tests the selected object's flags
  `+0x3a2 & 0x12`. For a squad container (TeamBehavior, behaviour 0x16), it tests its first member's flags. Bit 0x02 is
  the spawned / garrison flag, the one that also shows the garrison flag icon over the unit; bit 0x10 is set on
  indigenous spawns.
- **Land [H].** The faction getter 0x33e4d0 resolves and returns the material of Faction `Land_Mode_Selection_Blob_Material_Name`
  (+0x2818) when the test is clear, and Faction `Land_Mode_Garrison_Selection_Blob_Material_Name` (+0x2868) when it is
  set. The land blob builders 0x40640 and 0x40aa0 make the same test.
- **Space [H].** The space getter 0x33e6f0 looks up Faction `Space_Mode_Garrison_Selection_Blob_Material_Name` (+0x2890)
  but returns the normal `Space_Mode_Selection_Blob_Material_Name` (+0x2840). So the space garrison row is never drawn
  and stays retail-unused.

## The look

FoC's garrison material is `Selection_Garrison_Land`: cutout `i_selection_cutout.tga` with `i_selection_garrisoned.tga`.
`i_selection_garrisoned` holds the same green band as `i_selection_empire` (r 95-105 of 128 texels, alpha 102), but not
its four broken outer arcs (r ~110-125). So a flagged land unit or squad shows the band alone. Every retail land capture
on #1081 is of a flagged unit; the measured band radii (0.90 inner to outer) match the texture's 0.905.

Open [M]: no retail capture shows an unflagged land unit, so it is not yet seen on screen that such a unit shows the arcs.
Bit 0x10 (indigenous spawns) is not modelled in the port: its `garrison_flag` is bit 0x02 or a skirmish start-force unit.

## The blob colour and the hero highlight ring (#731)

Read 2026-12-05 (lane-b #731 survey), same binary.

- **Colour [H].** 0x3c1f90 (the selection blob) and 0x3c19c0 (the highlight blob) take Faction `Selection_Blob_RGBA`
  (+0x28b4) of the owner's faction, or the player colour 0x281940 when the multiplayer test 0x28af60 holds (network games
  only). They copy it to the land ground blob (0x12f3e0, +0xb8..+0xc4), whose vertex colour follows the 0x12ff60 rules
  (port `terrain::blob_vertex_color`), and to the space blob (0x13a2d0, +0x11c..+0x128). FoC: 0,255,0,255 for every
  faction but the Hutts (255,128,0,255). How the space blob uses +0x11c is not read [L]; the port carries the colour
  there but does not draw it.
- **Highlight ring [H].** The type fix-up 0x377500 resolves GameObjectType `Highlight_Blob_Material_Name` (+0x348) in
  the blob registry to a handle (+0x368). 0x3c19c0 makes a second blob once, when the handle is set and the object is not
  inside a container (+0x3a7). 0x3c2710 shows it while the owner is the local player, no cinematic runs and the controls
  are not locked; selection and hover play no part. Its side is Select_Box_Scale x Scale_Factor, rotation 0. FoC: 22 hero
  types (Highlight_Rebel_ / _Empire_ / _Underworld_Hero, ALPHA), so an own hero always shows its ring.
