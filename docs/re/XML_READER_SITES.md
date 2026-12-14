# Retail XML reader checks for #1709

I checked the 25 rows in [#1709](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1709)
against the FoC x64 StarWarsG.exe Ghidra export (`07daeeaec9d1`, disassembly and decompile).
Numbers are hexadecimal RVAs from image base `0x140000000` unless marked as addresses.
Offsets and field kinds come from the [descriptor tables](xml_field_tables.md).
The scan groups references by displacement and function. The checks below follow the base of each load
and its next use. [H] marks a direct observation, [M] an inference or a negative search.

The ledger defines `retail_unused` as having no known retail reader. Keep 21 rows in that state.
Reopen the four with direct reads, including the two globals accessed outside the candidate functions.
The mod report can now flag non-default settings of these four as honour gaps. A field read proves
neither a visible effect nor a change to the simulation.

## GameObjectType

- **Reopen** `SpaceAutoResolveHitRate` (+df8) [H]. At 4b80c0 the planet's structure list (+158, count +160)
  supplies an object. At 4b80e3 its +298 supplies the type. The dword at type+df8 determines which
  structure supplies the first nonzero rate and the truncated damage from type+dec (4b810f).
  The caller at 608a90 compares the result with the current rate and writes auto-resolve +28, +30 and
  damage +2c (608a95–608ab4). No subsequent effect on resolution found [M], consistent with legacy
  MCX4_T09_RE_ANSWERS Q4. The five other hits use a planet selection index into +de0 with stride 188
  (3ce910, 3d6610, 3d6730, 3dcf20, 3dd020).
- **Keep** `Size_Value` (+898) [H]. In 1655f0, R15 is the incoming emitter instance (165608).
  Its +100 is passed to the alEmitter helper at 173400 (165640–165656). The spawn loop indexes
  particles in +c8. At 165ada and 165c34 it follows +118 to the emitter description and tests +898
  to choose between 167350 and 1676a0. The former follows the same +118 at 1673b1, reading +898
  beside a **float** at +89c (167423–167429). The type table has an integer tech level there.
  1604c0 copies the same pair between two +118 descriptions (160e4d–160e7b). This agrees with
  legacy ANIM_PARTICLES, spawning and integration, and MCX4_RE_ANSWERS_TACTICAL §10.
- **Keep** `MinimumPushReturnDistance` (+3cc) [H]. A trackbar slider (1d4c80, load 1d504b) and a
  button component (34e280, accumulator 34e8ce–34e90c) own two accesses. 2e7fd0 and 31de70 read
  a byte on the live object (2e89a4, 31e7aa). The former follows a separate +298 pointer for its type
  at 2e80fb. Neither reads the type's float.
- **Keep** `Turret_Targets_Ground_Infantry` (+5e0) [H]. 2ff5a0 walks a pointer array and invokes a
  component virtual (2ff800–2ff80e). 34a790 releases a button component pointer at 34a7f7.
  43c1b0 saves and restores XMM6 on the stack (43c217, 43d33c).
- **Keep** `SFXEvent_Defend` (+fe0) [H]. Command bar setup 30ae50 replaces a component pointer at
  30bde7–30be18. 304770 uses it with layout parameters (30495b). 2fc390 and 2dac80 release it
  through virtual slot +8 (2fc676, 2db39b).
- **Keep** `SFXEvent_Deploy` (+1000) [H]. Each path uses a scalar float on the UI receiver.
  2e4260, 2fdef0 and 30a210 load it (2e46a8, 2fe820, 30a42f), 2e8fb0 and 307de0 multiply by it
  (2e949e, 308496), and 301d00 divides by it (302245). The XML field is an event reference.
- **Keep** `GUI_Distance` (+1b10) [H]. Command bar ability dispatch 2f9570 tests the selection count
  at 2f958e before reading the first pointer from +1b08 at 2f959b.
- **Keep** `TSW_Post_Music_Wait_Frames` (+21a8) [H]. The galactic UI tests and clears a byte around a
  callback at +27d0 in 3d1490, 3e4660, 3e49f0 and 3eb680 (3d1570, 3e4820, 3e4c43, 3ebbc9).
  The type field holds an integer frame count.

## Faction

- **Reopen** `Space_Retreat_Off_Map_Dest_Pos` (+20c4) [H]. SpaceRetreatCoordinatorClass vf14 (533080)
  obtains the player's faction through +68 at 5330fa. The same pointer supplies the countdown at
  +20b0 and all three destination floats at +20c4, +20c8 and +20cc. 533128–53314a copies them to
  coordinator +70, +74 and +78. Legacy TRU1_C_RE §2.1 found no later use. The copy alone gives
  no reason to change retreat movement.
- **Keep** `Vehicle_Icon_Name` (+258) [H]. 2926c0 restores RDI from the stack at 2930e0.
  In the [type model loader](LAND_TERRAIN_MODEL.md) 375380, 375c9d tests the length of the string
  starting at type+248. Its inline capacity check follows at 375cad.
- **Keep** `Corvette_Icon_Name` (+2b8) [H]. 375380 replaces a model pointer (37579c–37581d).
  30d710 follows a retreat coordinator pointer on the mode returned by 28aa50 (30d826–30d85e).
  3611f0 and 3639d0 use a mode dword (361234, 363d4f). Construction paths 42dbd0 and 42e890
  dereference object pointers (42dd16, 42ea1b). In the death path 58cf90 the object returned by
  29f810 supplies +e8 and +2b8 (58d216–58d255). None treats a faction string as an icon.
- **Keep** `SFXEvent_Build_Impossible_Location_Blockaded` (+660) [H]. 1790c0 saves and restores RBX
  on the stack (179103, 1791ab). 3027d0 walks and clears a component list through its sentinel
  (3029d1–302abc).

## GameConstants

**Reopen** `Battle_Pending_Message_Font` and `Battle_Pending_Message_Font_Size` [H].
**Keep** the other eleven [M]. The descriptor column gives the row in table `a33c90` and its
member offset. At 0173e4–0173eb the constructor 2c4370 receives b15800, then passes it to defaults
2c91c0 at 2c5951–2c5957. The checks cover direct references to each resulting global and routines
passed that base. Only the pending font pair has a direct consumer outside the constants' setup.

| Field | Descriptor / offset | Global | Reader evidence |
|---|---|---|---|
| `Map_Preview_Image_Size` | `a344d0 / +2a4` | `b15aa4` | Defaults write 256 at `2ca914`. The caller at `294e82–294eaa` allocates a separate `0x490`-byte object and passes it to `2832f0`. RBX holds that object from `283307`. Its pointer at +298 and dword capacity with a high-bit flag at +2a4 are handled together at `2841d6–28420c`, `2842a2` and `284383–28443b`. |
| `MaxCombatDamageAlignmentBonus` | `a348d0 / +588` | `b15d88` | Defaults zero +584 through +58b in one qword store at `2c95d4`. In `c0e60`, [RSP+588] saves and restores R12 at `c0fe3/c1625`. The two HUD routines below use a qword object pointer at +588. |
| `Max_Galactic_Zoom_Distance` | `a34910 / +5c4` | `b15dc4` | Defaults store 100.0 at `2c95e2`. The three object-type readers below use vector components. In `168ac0`, RDX comes from [RDI+118] at `168d8b`. The code samples a byte track from +5c4 to +5e3 at `168eb1/168ec0/168ed7`. |
| `Min_Galactic_Zoom_Speed` | `a34930 / +5c8` | `b15dc8` | Defaults store 50.0 at `2c95ec`. In `be650`, [RSP+5c8] saves and restores RBX at `be7d7/bf789`. The other hits are a faction list count and vector components below. |
| `AI_SpaceThreatDistanceFactor` | `a34ed0 / +10d8` | `b168d8` | In `3c9fc0` the HUD writes the third coordinate from `station_ALT1` to [RBX+10d8] at `3ca099`. Both `3c9fc0` and `3e7840` read this float with +10d0/+10d4 for a model transform at `3ca1d4/3e790d` (see also `decompiled.c`). The rotation constant is a separate global read at `3e78af`. |
| `AI_LandThreatDistanceFactor` | `a34ef0 / +10dc` | `b168dc` | Four particle routines below test a byte flag, while the real constant gets a float store at `2c9f09`. |
| `AI_SpaceThreatTurnRateFactor` | `a34f10 / +10e0` | `b168e0` | Three particle routines below load a float through the emitter pointer. The constant gets its default at `2c9f13`. |
| `AI_LandThreatTurnRateFactor` | `a34f30 / +10e4` | `b168e4` | `168ac0` loads a float at `169738` through the same emitter pointer as its flag test. The constant gets its default at `2c9f1d`. |
| `Event_Message_Default_Font_Name` | `a36e90 / +420` | `b15c20` | In `47bf40`, `47bf5a` sets RBP from RSP. The qword at `47c456` is [RBP+420]. The actual string is initialized at `2c459a` and cleaned up at `2c6f84–2c6fca`. |
| `Event_Message_Default_Font_Size` | `a36eb0 / +440` | `b15c40` | In the same `47bf40` frame, `47c1a9` tests a byte at [RBP+440]. Defaults store a dword at `2ca7fe`. |
| `Battle_Pending_Message_Font` | `a37070 / +548` | `b15d48` | `33e540` returns a faction music pointer. The actual string address goes to font creation at `28ad5c`. |
| `Battle_Pending_Message_Font_Size` | `a37090 / +568` | `b15d68` | `f1230` saves and restores R14 at `f14e1/f2599`, and `5d9e10` saves and restores RDI at `5d9f52/5da9bd`, both qwords at [RSP+568]. The HUD routines below use a list pointer. The actual dword goes to font creation at `28ad55`. |
| `Battle_Pending_Message_Pos_Y` | `a370d0 / +570` | `b15d70` | Defaults store 0.5 at `2ca89c`. [RSP+570] saves and restores R15 in `c0e60` at `c0ffa/c163d` and R13 in `f1230` at `f14d9/f25a1`. The five HUD hits below use an integer count. |

**Shared readers**

- **HUD pop-up.** `2e7620` frees and `300a00` draws the same receiver's objects. They use a qword list pointer at +568 (`2e7650/300b72`), its dword count at +570 (`2e7639/300a06`, loop bounds `2e767b/300bae`), and a separate qword pointer at +588 (`2e772b/300a96`). `2e2910`, `305fd0` and `308890` test the same count at `2e31a3/306016/308a40`. `2e2910` passes its receiver to the latter two helpers and cleanup at `2e29ed–2e29f0`, `2e3157–2e315a` and `2e31d6–2e31d9`.
- **Object type.** `631210` and `631de0` fetch [RCX+298] at `63127a/631e02`. `632270` follows +28 then +298 at `632420/632458`. The paired dwords +5c4/+5c8 at `6315af/6315bd`, `6316d8/6316e6`, `631e50/631e59` and `6324c4/6324cd` belong to the type's vector at +5c0 (xml_field_tables.md, Turret_Deployed_Rest_Angle).
- **Faction music.** `28f298` obtains the local player's faction via +68, passed at `28f2e1–28f2e4` to `33e540`. It reads a signed dword count at +5c8 (`33e545`), walks +5c0 in `0x50`-byte steps and returns the matching qword or the +548 fallback (`33e551–33e58b`). The caller passes the result to mode `0xa` at `28f2ee–28f306`.
- **Particles.** `166350`, `1670f0`, `1676a0` and `168ac0` follow the receiver's +118 pointer at `166837/1668a1`, `167147`, `167925` and `1696e9`. The +10dc byte tests are `16683e/167151/16792f/1696f3`. The first three load +10e0 floats at `1668be/167169/167976`.
- **Pending font lifetime.** `02b8a3–02b8af` passes the mode manager at `b153e0` to `28ab50`. `28ad4b–28ad82` checks +90, creates the font through `260cc0` and stores the result there (`b15470`). The font lookup keeps the size at `260ceb` and tests the name's string capacity at `260d16`. The other accesses found are clears (`017054`, `28979f`) and release then clear in `28d940` at `28db8f–28dba7`. No draw using this slot was found [M].
