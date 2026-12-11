# Thrawn's Revenge Map Layout Audit (#1538)

## Content Fingerprint

- **Mod**: Thrawn's Revenge (Steam Workshop `1125571106`)
- **Version**: `3.3` (`modinfo.json`)
- **Files under `Data\`**: `28442` files (`26,681,388,157` bytes)
- **Content fingerprint (SHA-256 prefix over sorted paths + sizes)**: `bdc6c1952312dca2`

## Summary

- **Galactic Conquest campaigns**: 1212 total campaign definitions across **106 unique layouts** (106/106 pass structural, planet-position, and trade-route verification against TR XML).
- **Tactical `.ted` maps (loose in `Data\Art\Maps`)**: 622 files total — **572 PASS** (212 space, 360 land), **50 base-map masking stubs** (intentional 0-byte `_MP_*` overrides), **0 WARN**, **0 FAIL**.
- **Tactical `.ted` maps in `Data\Maps.meg`**: 108 entries.
- **Planet-referenced tactical maps**: 491 unique `.ted` names referenced by TR planets (1 resolve from base FoC/EaW MEGs rather than TR loose/`Maps.meg`).
- **Visual retail A/B status**: Programmatic layout and `.ted` chunk verification covers 100% of the inventory. Live side-by-side retail Forces of Corruption desktop screenshots (`tools/tr_ab.ps1`) require manual user driving of retail FoC on desktop and are recorded as pending retail A/B capture where not yet snapped.

## Galactic Conquest Layout Inventory

| Layout ID | Representative Campaign | Variants | Planets | Routes | Structural Check | Notes |
|---|---|---:|---:|---:|---|---|
| GC-001 | `BactaWar_Rebel` | 3 | 36 | 53 | PASS | Clean (pending retail A/B visual snap) |
| GC-002 | `Borderlands_Era_1_Corporate_Sector` | 40 | 75 | 133 | PASS | Clean (pending retail A/B visual snap) |
| GC-003 | `Borderlands_Era_7_Corporate_Sector` | 6 | 75 | 132 | PASS | Clean (pending retail A/B visual snap) |
| GC-004 | `Borderlands_Region_Corporate_Sector` | 7 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-005 | `Caamas_Empire` | 3 | 42 | 62 | PASS | Clean (pending retail A/B visual snap) |
| GC-006 | `Campaign_CorporateAcquisitions_Corporate_Sector` | 7 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-007 | `Campaign_CustomLoader_Rebel` | 11 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-008 | `Campaign_InstantAction_Corporate_Sector` | 10 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-009 | `Campaign_Shell_GameModesGC` | 1 | 0 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-010 | `Campaign_Survival_REBEL` | 10 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-011 | `CorporateAcquisitions_Era_1_Rebel` | 5 | 26 | 39 | PASS | Clean (pending retail A/B visual snap) |
| GC-012 | `CorporateAcquisitions_Era_2_Rebel` | 5 | 24 | 38 | PASS | Clean (pending retail A/B visual snap) |
| GC-013 | `CorporateAcquisitions_Era_3_Rebel` | 6 | 25 | 37 | PASS | Clean (pending retail A/B visual snap) |
| GC-014 | `CorporateAcquisitions_Era_4_Rebel` | 4 | 25 | 39 | PASS | Clean (pending retail A/B visual snap) |
| GC-015 | `CorporateAcquisitions_Era_5_Rebel` | 6 | 25 | 40 | PASS | Clean (pending retail A/B visual snap) |
| GC-016 | `CorporateAcquisitions_Era_7_Rebel` | 4 | 26 | 40 | PASS | Clean (pending retail A/B visual snap) |
| GC-017 | `CrimsonEmpire_Eriadu_Authority` | 6 | 59 | 90 | PASS | Clean (pending retail A/B visual snap) |
| GC-018 | `Custom_Influencers_Era_1_Rebel` | 78 | 111 | 196 | PASS | dangling routes: 1 |
| GC-019 | `Custom_Large_Era_3_Rebel` | 11 | 174 | 318 | PASS | Clean (pending retail A/B visual snap) |
| GC-020 | `Custom_Medium_Era_3_Rebel` | 11 | 135 | 252 | PASS | Clean (pending retail A/B visual snap) |
| GC-021 | `Custom_Small_Era_3_Rebel` | 11 | 104 | 191 | PASS | Clean (pending retail A/B visual snap) |
| GC-022 | `Deep_Core_Zero Command` | 4 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-023 | `Deep_Empires_at_War_Empire` | 6 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-024 | `DeepCoreConflict_Era_1_Empire` | 3 | 15 | 22 | PASS | Clean (pending retail A/B visual snap) |
| GC-025 | `DeepCoreConflict_Era_3_Empire` | 12 | 16 | 22 | PASS | Clean (pending retail A/B visual snap) |
| GC-026 | `Empires_At_War_Era_1_Empire` | 6 | 121 | 203 | PASS | Clean (pending retail A/B visual snap) |
| GC-027 | `Empires_At_War_Era_2_Empire` | 7 | 120 | 195 | PASS | Clean (pending retail A/B visual snap) |
| GC-028 | `Empires_At_War_Era_3_Empire` | 6 | 120 | 204 | PASS | Clean (pending retail A/B visual snap) |
| GC-029 | `Empires_At_WarRegimePicker` | 1 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-030 | `FIP_Empire` | 2 | 36 | 61 | PASS | dangling routes: 3 |
| GC-031 | `FTGU_Era_1_Corporate_Sector` | 14 | 80 | 131 | PASS | Clean (pending retail A/B visual snap) |
| GC-032 | `FTGU_Era_1_Empire` | 23 | 80 | 128 | PASS | Clean (pending retail A/B visual snap) |
| GC-033 | `FTGU_Era_1_EmpireoftheHand` | 14 | 80 | 128 | PASS | Clean (pending retail A/B visual snap) |
| GC-034 | `FTGU_Era_1_Eriadu_Authority` | 14 | 80 | 133 | PASS | Clean (pending retail A/B visual snap) |
| GC-035 | `FTGU_Era_1_Greater_Maldrood` | 14 | 80 | 134 | PASS | Clean (pending retail A/B visual snap) |
| GC-036 | `FTGU_Era_1_Hapes_Consortium` | 14 | 80 | 133 | PASS | Clean (pending retail A/B visual snap) |
| GC-037 | `FTGU_Era_1_Hutt_Cartels` | 14 | 80 | 134 | PASS | Clean (pending retail A/B visual snap) |
| GC-038 | `FTGU_Era_1_Pentastar` | 14 | 80 | 133 | PASS | Clean (pending retail A/B visual snap) |
| GC-039 | `FTGU_Era_1_Rebel` | 14 | 80 | 136 | PASS | Clean (pending retail A/B visual snap) |
| GC-040 | `FTGU_Era_1_Zsinj_Empire` | 14 | 80 | 131 | PASS | Clean (pending retail A/B visual snap) |
| GC-041 | `FullLarge_Corporate_Sector` | 11 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-042 | `FullLarge_EmpireRegimePicker` | 1 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-043 | `FullLarge_Era_1_Corporate_Sector` | 22 | 172 | 318 | PASS | Clean (pending retail A/B visual snap) |
| GC-044 | `FullLarge_Era_2_Empire` | 23 | 173 | 327 | PASS | Clean (pending retail A/B visual snap) |
| GC-045 | `FullLarge_Era_3_Corporate_Sector` | 11 | 174 | 319 | PASS | Clean (pending retail A/B visual snap) |
| GC-046 | `FullLarge_Era_4_Corporate_Sector` | 21 | 170 | 316 | PASS | Clean (pending retail A/B visual snap) |
| GC-047 | `FullLarge_Era_5_Corporate_Sector` | 21 | 172 | 319 | PASS | Clean (pending retail A/B visual snap) |
| GC-048 | `FullLarge_Era_6_Corporate_Sector` | 21 | 171 | 326 | PASS | Clean (pending retail A/B visual snap) |
| GC-049 | `FullLarge_Era_7_Corporate_Sector` | 19 | 171 | 324 | PASS | Clean (pending retail A/B visual snap) |
| GC-050 | `FullMedium_Corporate_Sector` | 11 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-051 | `FullMedium_EmpireRegimePicker` | 1 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-052 | `FullMedium_Era_1_Corporate_Sector` | 22 | 130 | 243 | PASS | Clean (pending retail A/B visual snap) |
| GC-053 | `FullMedium_Era_2_Empire` | 23 | 132 | 244 | PASS | Clean (pending retail A/B visual snap) |
| GC-054 | `FullMedium_Era_3_Corporate_Sector` | 11 | 135 | 254 | PASS | Clean (pending retail A/B visual snap) |
| GC-055 | `FullMedium_Era_4_Corporate_Sector` | 21 | 131 | 242 | PASS | Clean (pending retail A/B visual snap) |
| GC-056 | `FullMedium_Era_5_Corporate_Sector` | 21 | 134 | 255 | PASS | Clean (pending retail A/B visual snap) |
| GC-057 | `FullMedium_Era_6_Corporate_Sector` | 21 | 135 | 256 | PASS | Clean (pending retail A/B visual snap) |
| GC-058 | `FullMedium_Era_7_Corporate_Sector` | 19 | 131 | 249 | PASS | Clean (pending retail A/B visual snap) |
| GC-059 | `FullSmall_Corporate_Sector` | 11 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-060 | `FullSmall_EmpireRegimePicker` | 1 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-061 | `FullSmall_Era_1_Corporate_Sector` | 22 | 101 | 184 | PASS | Clean (pending retail A/B visual snap) |
| GC-062 | `FullSmall_Era_2_Empire` | 23 | 103 | 187 | PASS | Clean (pending retail A/B visual snap) |
| GC-063 | `FullSmall_Era_3_Corporate_Sector` | 11 | 104 | 194 | PASS | Clean (pending retail A/B visual snap) |
| GC-064 | `FullSmall_Era_4_Corporate_Sector` | 21 | 103 | 191 | PASS | Clean (pending retail A/B visual snap) |
| GC-065 | `FullSmall_Era_5_Corporate_Sector` | 21 | 102 | 190 | PASS | Clean (pending retail A/B visual snap) |
| GC-066 | `FullSmall_Era_6_Corporate_Sector` | 21 | 103 | 195 | PASS | Clean (pending retail A/B visual snap) |
| GC-067 | `FullSmall_Era_7_Corporate_Sector` | 19 | 107 | 200 | PASS | Clean (pending retail A/B visual snap) |
| GC-068 | `GCMenu_Rebel` | 1 | 2 | 1 | PASS | Clean (pending retail A/B visual snap) |
| GC-069 | `IsardsRevenge_Rebel` | 2 | 22 | 31 | PASS | Clean (pending retail A/B visual snap) |
| GC-070 | `KnownLarge_Corporate_Sector` | 11 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-071 | `KnownLarge_EmpireRegimePicker` | 1 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-072 | `KnownLarge_Era_1_Corporate_Sector` | 10 | 161 | 301 | PASS | Clean (pending retail A/B visual snap) |
| GC-073 | `KnownLarge_Era_2_Empire` | 10 | 160 | 299 | PASS | Clean (pending retail A/B visual snap) |
| GC-074 | `KnownLarge_Era_3_Corporate_Sector` | 10 | 164 | 299 | PASS | Clean (pending retail A/B visual snap) |
| GC-075 | `KnownLarge_Era_4_Corporate_Sector` | 9 | 159 | 293 | PASS | Clean (pending retail A/B visual snap) |
| GC-076 | `KnownLarge_Era_5_Corporate_Sector` | 9 | 159 | 302 | PASS | Clean (pending retail A/B visual snap) |
| GC-077 | `KnownLarge_Era_6_Corporate_Sector` | 9 | 158 | 295 | PASS | Clean (pending retail A/B visual snap) |
| GC-078 | `KnownLarge_Era_7_Corporate_Sector` | 7 | 159 | 302 | PASS | Clean (pending retail A/B visual snap) |
| GC-079 | `KnownMedium_Corporate_Sector` | 11 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-080 | `KnownMedium_EmpireRegimePicker` | 1 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-081 | `KnownMedium_Era_1_Corporate_Sector` | 10 | 121 | 225 | PASS | Clean (pending retail A/B visual snap) |
| GC-082 | `KnownMedium_Era_2_Empire` | 10 | 120 | 225 | PASS | Clean (pending retail A/B visual snap) |
| GC-083 | `KnownMedium_Era_3_Corporate_Sector` | 10 | 123 | 229 | PASS | Clean (pending retail A/B visual snap) |
| GC-084 | `KnownMedium_Era_4_Corporate_Sector` | 9 | 120 | 214 | PASS | Clean (pending retail A/B visual snap) |
| GC-085 | `KnownMedium_Era_5_Corporate_Sector` | 9 | 121 | 228 | PASS | Clean (pending retail A/B visual snap) |
| GC-086 | `KnownMedium_Era_6_Corporate_Sector` | 9 | 123 | 236 | PASS | Clean (pending retail A/B visual snap) |
| GC-087 | `KnownMedium_Era_7_Corporate_Sector` | 7 | 120 | 230 | PASS | Clean (pending retail A/B visual snap) |
| GC-088 | `KnownSmall_Corporate_Sector` | 11 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-089 | `KnownSmall_EmpireRegimePicker` | 1 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-090 | `KnownSmall_Era_1_Corporate_Sector` | 10 | 93 | 171 | PASS | Clean (pending retail A/B visual snap) |
| GC-091 | `KnownSmall_Era_2_Empire` | 10 | 89 | 161 | PASS | Clean (pending retail A/B visual snap) |
| GC-092 | `KnownSmall_Era_3_Corporate_Sector` | 10 | 92 | 172 | PASS | Clean (pending retail A/B visual snap) |
| GC-093 | `KnownSmall_Era_4_Corporate_Sector` | 9 | 92 | 172 | PASS | Clean (pending retail A/B visual snap) |
| GC-094 | `KnownSmall_Era_5_Corporate_Sector` | 9 | 92 | 173 | PASS | Clean (pending retail A/B visual snap) |
| GC-095 | `KnownSmall_Era_6_Corporate_Sector` | 9 | 91 | 173 | PASS | Clean (pending retail A/B visual snap) |
| GC-096 | `KnownSmall_Era_7_Corporate_Sector` | 7 | 93 | 176 | PASS | Clean (pending retail A/B visual snap) |
| GC-097 | `Lambda_Empire` | 8 | 45 | 81 | PASS | Clean (pending retail A/B visual snap) |
| GC-098 | `Orinda_Empire` | 2 | 30 | 49 | PASS | Clean (pending retail A/B visual snap) |
| GC-099 | `Reunification_Hutt_Cartels` | 5 | 50 | 89 | PASS | dangling routes: 7 |
| GC-100 | `Sandbox_FTGULoader_Rebel` | 10 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-101 | `ShadowHand_Empire` | 2 | 80 | 128 | PASS | Clean (pending retail A/B visual snap) |
| GC-102 | `Stars_Align_Era_1_Rebel` | 42 | 60 | 100 | PASS | Clean (pending retail A/B visual snap) |
| GC-103 | `Stars_Align_New_Republic` | 6 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-104 | `Thrawn_Empire` | 2 | 82 | 142 | PASS | Clean (pending retail A/B visual snap) |
| GC-105 | `Western_Reaches_Empire` | 4 | 1 | 0 | PASS | Clean (pending retail A/B visual snap) |
| GC-106 | `WesternReaches_Era_1_Empire` | 9 | 65 | 105 | PASS | Clean (pending retail A/B visual snap) |

## Tactical `.ted` Map Validation (Alamo Chunk-Tree Walk)

- Validated **622** loose TR `.ted` files: **572 PASS** (212 space, 360 land), **50 intentional 0-byte base-map masking stubs**, **0 WARN**, **0 FAIL**.

### Planet-Referenced Maps Resolved from Base FoC/EaW MEGs

- `_land_planet_eriadu_02.ted` (referenced by 1 planet entries)
