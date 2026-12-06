# Land terrain model mapping (#733)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong
inference, [L] guess, [port] a port choice. Read by lane-b, 2026-12-06 run.

## Field

`GameObjectType.Land_Terrain_Model_Mapping` sits at type +0x220. It is a vector of 0x28-byte `{int environment, std::string model}` pairs, parsed from a list of environment and model names.

FoC sets it on three infantry types, all in `GROUNDINFANTRY.XML`: Stormtrooper (`EI_TROOPER*.ALO`), Plex_Soldier (`RI_PLEXS*.ALO`) and Rebel_Trooper (`RI_INFANTRY*.ALO`). Each covers the seven land environments: Temperate, Urban, Arctic, Volcanic, Desert, Forest and Swamp.

## Reader: the type's land model resolver (0x375380) [H]

When the type has a `Land_Model_Name` (+0x1e0), the land branch does this:

```text
env = current mode -> [+8]          // the map's environment [M]
if no model yet, or the mapping is empty, or env != the cached env (+0x238):
    name = Land_Model_Name
    for each pair: if pair.env == env: name = pair.model; break
    cached env = env; load "Data\Art\Models\" + name
```

So a mapped type draws the model of the first pair whose environment is the map's, and the plain `Land_Model_Name` otherwise.

## Port

- `render::land_terrain_model(mapping, environment)` picks the model. The names are compared case-insensitively.
- `SnapshotTypeTable::build(..., land_environment)` applies it on land.
- `BattleView::start` passes the map's environment, the map info's terrain type (count 4) as Temperate .. Urban, the same table as the ambient sounds (0x5e8770).

Test: `render/tests/test_render_r5.cpp` (`test_land_terrain_model`).
