# A planet's primary starbase is no object (#1819)

Retail FoC x64 `StarWarsG.exe` (v1.121.859328), read in the decompile on 2026-12-26. Tiers: **[H]** read directly in the
code, **[M]** inferred with a gap named, **[L]** a guess.

## What retail stores [H]

`0x400b40` creates everything that is built or spawned at a planet. Units, squadrons and special structures become
objects. A DUMMY_STAR_BASE type (behaviour 0x5C) does not: the function writes the planet's data and returns null.

| Planet data | Content |
|---|---|
| `+0x140` | the base's type (read by `0x3f8b40`) |
| `+0x148` | its level |
| `+0x13c` | its owner |

`0x4bda40` clears the type and the level when the planet changes hands (docs/re/CHANGE_OWNER_EVACUATION.md).

The port keeps an object for the base (`GalacticSim::starbase_type`). Galactic scripts must not see it
(`lua::detail::script_visible`). In a battle the station is an ordinary object in both.

## What a script gets on the galactic map

| Function | Retail | Tier |
|---|---|---|
| `Find_All_Objects_Of_Type` `0x540b20`, by type, category, property or owner | walks the mode's object list: never the base | [H] |
| `Find_First_Object`, `FindPlanet` `0x6970a0` | asks the mode's object manager by type (`0x2a9570`): nil | [H] |
| `Spawn_Unit` `0x6a2520` | places the base, warns "Create returned NULL for %s at planet: %s." and returns nil | [H] |
| `Get_Contained_Heroes` `0x577fd0`, `Contains_Object_Type` `0x5750a0` (`0x38fdc0`), `Get_Contained_Object_Count` `0x578300` | read the lists of objects an object holds (`+0xf8`, `+0xc8`, `+0xc0`): the base is in none | [H] |

Open:

- `Get_Parent_Mode_Object` (`0x5793f0`) of a station in a battle looks up a parent id. With no galactic object, nil is
  expected; what id the station carries was not read. The port returns its galactic object. No shipped script asks.
- `Create_Generic_Object` (`0x6a1d20`) does not go through `0x400b40`, so with a base type on the galactic map it may make a
  real object there. The port makes one that the searches above then skip. No shipped script found does this.
- The port still runs a type's object script on the galactic base. Thrawn's Revenge and Fall of the Republic give their bases
  a script that ends at once on the galactic map.

## Which shipped scripts get another answer

A text search over Thrawn's Revenge, Fall of the Republic, Age of Legends and base FoC; it misses names held in variables.
Lookups by a base's name were found only in battle scripts, which are unchanged. These galactic scripts are affected:

- Thrawn's Revenge and Fall of the Republic: `ChangeOwnerUtilities.lua` (planet handovers, faction transfers and forced
  retreats moved the base to another planet), `LockedPlanetHandler.lua` (destroyed it), `AI_Plan_Rescue_Trapped_Fleet.lua`
  (put it in the fleet it assembles). The first two pick objects by category, and all 30 campaign bases of Thrawn's Revenge
  are Capital or Frigate.
- `Spawn_Unit` now returns nil for a base in the mods' `SpawnStarBase` (ignores the result) and `SpawnList` (skips nil), for
  example from `GC_MasterScript_10_ABY_OperationShadowHand.lua` and `GC_MasterScript_21_BBY_KnightHammer.lua`.
- Age of Legends: none found. Its `SpawnList` does not guard against nil, so a base in such a list fails there as in retail. Its
  station upgrades are special structures, which are objects.
- Base FoC: `Story_Campaign_Underworld.lua` walks the player's objects but keeps only those inside a fleet: same result.
