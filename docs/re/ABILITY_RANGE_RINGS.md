# Land ability range rings (#1280)

Source: the retail FoC x64 decompile, `corruption__StarWarsG.exe__07daeeaec9d1`. Grades: [H] read, [M] strong inference, [L] guess.

## What retail draws

While a ring ability is being aimed on land, the targeting controller DAT_140a60df0 draws two ground blobs for the local faction (0x35280 / 0x356b0, land only) [H]:

| Ring | Where | Side | Faction rows |
|---|---|---|---|
| range | round the targeting unit | 2 x range (+0x950) x `Land_Ability_Targeting_Range_Overlay_Scale_Factor` | `Land_Ability_Targeting_Range_Overlay_Material_Name` / `_RGBA` (+0x2d38 / +0x2d58 / +0x2d68) |
| area | at the ground point under the cursor (0x2ee40) | 2 x area (+0x954) x `Land_Area_Effect_Range_Overlay_Scale_Factor` | `Land_Area_Effect_Range_Overlay_Material_Name` / `_RGBA` (+0x2d00 / +0x2d20 / +0x2d30) |

- Each blob uses the material and the RGBA colour at intensity 1.
- FoC: materials `<Faction>_Land_Ability_Targeting_Range_Overlay` and `<Faction>_Land_Area_Effect_Range_Overlay` (i_circle00.tga, ALPHA). Colours 255,255,64,128 and 128,255,128,128. Scale 1.2.
- Space uses a flat blob at the area scale instead (0x13a460). That blob is not this ring.

## Which abilities, and from which fields

- The only call through the controller's ring start (TheCommandBar +0x2868 = 0x37ae0, the global copy of 0x35f00) is 0x2e0920 [H]. It passes the unit's Unit_Ability record for the type (0x397d90):
  - +0x20 `Effective_Radius` → range (+0x950);
  - +0xa8 `Area_Effect_Decal_Distance` → area (+0x954) [M+ for the tag names, from xml_field_tables.md].
- The callers of 0x2e0920 [H]:
  - 0x346ea0, the ability button;
  - 0x307190, BARRAGE;
  - 0x2e0570, FIRE_LOBBING_SUPERWEAPON.
- On land those callers cover these types:
  - BARRAGE (5), JET_PACK (0x11), DISTRACT (0x1a), FOW_REVEAL_PING (0x1c);
  - WEAKEN_ENEMY (0x2a), FIRE_LOBBING_SUPERWEAPON (0x2f), RADIOACTIVE_CONTAMINATE (0x32);
  - PROXIMITY_MINES (0x43), BUZZ_DROIDS (0x47), SUMMON (0x49), CORRUPT_SYSTEMS (0x4a).
- Object-target abilities go through +0x2860 (0x37940), which draws no ring [H].
- A ring with a zero radius is not drawn.
- FoC land users:

| Ability | Units | Effective_Radius / Area_Effect_Decal_Distance |
|---|---|---|
| BARRAGE | AT-ST | 1000 / 75 |
| FIRE_LOBBING_SUPERWEAPON | Magnepulse cannon | 1500 / 200 |
| JET_PACK | Boba Fett | 300 / 50 |
| PROXIMITY_MINES | Underworld mercenaries | 500 / 50-60 |
| RADIOACTIVE_CONTAMINATE | IG-88 | - / 125 (area only) |
| SUMMON | Silri | - / 25 (area only) |
| FOW_REVEAL_PING | spotters | 0 / 250 (area only) |

## Port

- `game::ability_ring_style`, `game::ability_shows_rings` and `game::ability_rings` are in hud_feeds.
- The app builds the rings each frame of a land ability pick:
  - the record is taken from the first user, via `AbilitySystem::record` (0x397d90) [port: retail passes the selection];
  - the area ring sits at the terrain point under the cursor.
- `BattleView::set_ability_rings` draws the rings flat on the terrain through `JamBlobModels::build_blobs`, like the bombing-run blob.
