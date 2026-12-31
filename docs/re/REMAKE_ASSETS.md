# EAW-Remake 5.0 asset audit (#2347)

Workshop 3689306867, content hash `f9ba6e4e85181aa3`, single-mod stack fingerprint
`f09f4df8fa95da4a`. The retail evidence below comes from the x64 StarWarsG.exe
decompile and the installed files. Addresses are RVAs. No visual comparison is implied.

## Map overrides

All 48 TED entries in the mod's `Data/Megs/Maps.meg` hold identical 349,680-byte
DDS data (SHA-1 `56bdeae3a1f79947dd896d434f930eda3db4f8e4`). The same image
occupies `UI_DROIDEKA.DDS` in its `Patch.meg`. Replacing MegaFiles.xml also changes
which original archives are mounted.

Retail enumerates names once (0x217e80, 0x218e40) and opens the winning copy.
The map reader at 0x47b030 needs top chunk 0 for kind and player count. A DDS
has no such header. Kind defaults to -1 and players to 1, so the skirmish filter
at 0x47bf40 never offers the entry (legacy docs/re/UI.md §9.1–4). The original map does
not reappear. The mod supplies playable maps such as `_MP_SPACE_SCO_GEONOSIS`
and `_MP_LAND_CONQUEST_UTAPAU`.

Keep each rejection. Classify it as retail-equivalent only for a cleanly decoded
DDS over a stock multiplayer map with no XML or Lua load reference. Ten names
appear in GameConstants.xml only in the quickmatch exclusion list. Neither the
dialog nor the campaign caller at 0x28fda0 enables that filter (legacy docs/re/UI.md §9.4).
An exclusion does not load the map. The audit checks the path in an unmodded
mount, independently of the byte cache. A broken DDS,
a new skirmish path or a script reference still blocks.

## Standalone effects

`PP_DERVISH_BOOSTER`, `PP_DERVISH_WHIRL` and `P_NV_VARIANT_LIGHTNING_CORE`
each contain one 0x1500 container. Its name and two byte fields precede a 0x1520
list with two, one and two 0x1540 emitters respectively. Each emitter has a name,
parts 1–4 and repeated part 5. Property chunks use IDs 0 and 1.

The load loop in 0x142170 dispatches 0x200, 0x300, 0x400, 0x600, 0x900, 0x1000
and 0x1300. Only 0x900 reaches the particle loader 0x13bcd0. An unrecognised
chunk goes straight to 0x220520 and the next chunk. A lone 0x1500 produces
neither model connections nor a particle system. The audit leaves it rejected
and checks the observed container layout before classifying the rejection.
The runtime parsers are unchanged.

## XML findings

The [retail reader checks](XML_READER_SITES.md) document four real reads.
The raw report keeps all four honour gaps, as required by #1749.

| Field | Installed data | Last established retail use |
| --- | --- | --- |
| Faction.Space_Retreat_Off_Map_Dest_Pos | 39 entries, XY 60000 or 12000, Z 0 | 0x533128 copies the vector into the coordinator |
| GameObjectType.SpaceAutoResolveHitRate | Six uses of 3 | 0x608a95 records the selected structure rate and damage |
| GameConstants.Battle_Pending_Message_Font and _Size | EmpireAtWar-Bold, 14 | 0x28ad55 passes the pair to font creation, then the mode manager owns the font |

No downstream movement, damage application or draw using those values was
found. This negative evidence is weaker than a runtime comparison. The corpus
accepts only these four exact findings for the reviewed stack. A missing or
different fingerprint, a submod stack or another field requires fresh evidence.
The fingerprint uses file sizes and archive tables, so a same-size loose edit
can escape detection. Recheck this decision if a consumer is identified.
