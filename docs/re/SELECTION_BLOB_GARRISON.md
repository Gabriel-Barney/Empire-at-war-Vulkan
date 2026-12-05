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
