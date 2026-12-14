# Lua Reinforce_Unit (host side)

Retail FoC x64 `StarWarsG.exe`, read in the Ghidra export (decompiled C) for #1174, 2026-12-04. The base-game EaW
executable has the same function at 0x620820, with the same shape but without the land room rule. Tiers:
**[H]** read directly, **[M]** inferred with good support, **[L]** guess. The port is `TacticalBattle::script_reinforce`,
`script_reinforce_done` and `script_land_drop_spot` (`engine/apps/sim/src/tactical_battle_part2.cpp`), wired through
`ObjectBridge::reinforce` and `ObjectBridge::reinforcement_done` (`battle_script_hooks.cpp`).

`Reinforce_Unit(type, location | false, player [, a4 [, a5]])`: `LuaReinforceCommandClass::Reinforce`, 0x6a0400.
The shipped callers: PGSpawnUnits `Process_Reinforcements` passes `(type, entry_marker, player, true, obey_zones)`,
`Add_Reinforcement` passes `(type, false, player, true, false)`, and SandCrawler / MarkerTrigger pass three arguments.

## Arguments [H]

1. Tactical mode only ("Command only valid in a tactical game."), at least 3 arguments.
2. Argument 0 is the type, argument 2 the player (the type is checked inside the player test, so a bad type with a good
   player names the type).
3. Arguments 3 and 4 are optional booleans. a4 defaults to true, a5 to false.
4. Argument 1 is a boolean (the pool path below) or a position (an object or a position; unset -> "Invalid position
   parameter.").

## Every refusal returns nil [H]

Every exit except the final one returns 0 (Lua nil): no pool context for a `false` location, no room, no drop spot,
no landing object. Only a started drop returns a BlockingStatus (0x256d40 wraps it). PGSpawnUnits relies on this:
`if not block.block then` re-issues the call on its next pass.

## Mode split (mode +0xe0: 1 land, 2 space) [H]

### Land

1. When a5 is true: the room rule 0x2b03e0(players, player, type) (the port's `reinforce_room`). No room -> nil.
2. The drop spot 0x69fc40(position, radius 1000.0, type, a5). Outside land mode it returns "no spot".
   - a5 true: the objects of the GOM list (+0x2f0) whose type has `Reinforcement_Enabling_Radius` (+0x1e20) > 0 and
     whose owner (a team member: its parent's) is allied to the player (0x39a2c0 -> 0x2823c0), within 1000 (2D) of the
     position, in a multiset on the squared distance (ties after). For each, nearest first: 8 points every pi/4 from +X
     on the circle of half its enabling radius. The first that passes the mode's drop validity (vf 0x280, force 0) wins.
   - a5 false: rings of radius 0, 50, 100 .. < 1000 around the position, 16 points each every pi/8 from +X (the centre
     once), validity forced (force 1: no reinforcement-radius rule). The first that passes wins.
   - None -> nil.
3. A BlockingStatus (0x69fbb0) holding the script and the spot, then the drop: 0x2b5fe0(players, type or pool entry,
   spot, player, 1), the landing transport the port's `order_reinforce` builds (`spawn_landing`). The status listens to
   the landing's signal 0x19 (ReinforcementsUnloadedDataClass, via 0x220e90), so it finishes when the unload finishes.

### Space

No room rule and no spot search. A space reinforcement command (0x88 bytes, 0x722d50, a type field 0x81f) gets
`+0x84 = a5` and is issued at the position through 0x7235c0(cmd, 0, [type or pool entry], position, 1e18, script,
player). That command is the BlockingStatus. [M] it is the hyperspace arrival of a reinforcement (the port's space
Reinforce drop with `space_reinforce_arrivals`); what +0x84 changes was not traced.

## The pool [H]

Before the drop the type joins the player's reinforcement pool:

- A campaign battle (0x28aa00 returns the conflict context): a galactic object of the type is made for the player at the
  battle planet (0x400b40), moved into a `Galactic_Fleet` there when it is not one, and flag bit 5 of its +0x3a1 is set
  from a4. It is appended to the side's reserve list and the HUD reinforcement panel is told (0x4d31a0). The drop then
  names that pool entry.
- No context (skirmish): 0x27fad0(player, type), the same append the land build path uses (the port's
  `add_built_reserve`). The drop names the type.

A `false` location takes only the campaign branch and returns nil after the append. Without a context it returns nil
having done nothing [H].

## Port notes

- [port] The port builds its battle tables from the types fielded at setup, and its pool only takes a type in them.
  Retail makes any type. A script may name one no side fielded (`STORY_UNDERWORLD_ACTI_M01_LAND` reinforces
  `IMPERIAL_STORMTROOPER_SQUAD` on Kessel), so its types join the tables first (`script_add_company_types`, as Spawn_Unit
  of a company does). Before that the pool refused such a type and every call returned nil.
- [port] A campaign-battle script reinforcement is a built reserve (`add_built_reserve`), not a galactic object, so it is
  not in the battle result. Retail's object would survive the battle.
- [L] a4's flag (+0x3a1 bit 5 on the galactic object) is not modelled. PGSpawnUnits notes that `Reinforce_Unit` units
  have their AI usage prevented without being asked, so it may be that flag.
- [M] The validity the spot search calls is the AI issuer's (`land_drop_valid(..., human = false, ...)`): vf 0x280's last
  argument is 0.
- The space drop finishes at once in the port (the units exist at the order); retail finishes when its command does.

## Battle decided: ReinforceEvent Execute 0x403cb0 [H]

Asked in #1172 (audit F8, `TACTICAL_GAPS` §4.2.2 item 5 had it [M]). Execute's first test is

```text
mode = DAT_140b15418
if mode == null || mode[+0x28] == null || mode[+0x28]+0x20 == 0:  run the event (drop validity, room, landing / space drop)
else:                                                             do nothing
```

- mode +0x28 is the tactical `VictoryMonitorClass`. Its constructor 0x341850 sets the vtable
  `DynamicVectorClass<VictoryMonitorClass::AwaitingVictoryTestType>` at +0x60 and clears +0x20, +0x24 and the hold +0x5c.
  The mode's other calls on that object are the monitor's: 0x343f80 / 0x3440a0 (hold release with replay of the
  awaiting tests), 0x341fe0 (hold + 1) and 0x342dc0 ("finished": +0x20 set, countdown +0x24 < 1, hold < 1).
- +0x20 is set in one place, 0x343b90, the declaration. It copies the record to +0x28, stores the record's countdown at
  +0x24 and logs `VICTORY - Victory type %d, player ID %d (%d), player faction %s, countdown frames = %d`. Nothing clears it
  again during the battle; 0x344670 only counts +0x24 down.

So once a victory is declared, for the whole victory countdown (210 frames, story VICTORY 7 s / 1 s), a human or AI
Reinforce event is dropped silently. Both the land (mode type 1) and the space (type 2) branches sit behind the test.
Lua `Reinforce_Unit` (0x6a0400) does not go through this event, so it has no such gate.

Port: `TacticalBattle::order_reinforce` returns NotAllowed while `victory_declared()`, except for a script drop
(`test_arrival_hold` in `test_battles_story.cpp`).

## The reinforcement list: one button per type (0x316260) [H]

Asked in #1483 (Thrawn's Revenge: reserves listed but never callable). Read from the FoC x64 Ghidra export, 2026-12-10.
`FUN_140316260` fills the reinforcement list (`i_main_reinforce`) when it opens (0x2e5580). After `r_pop_text`
(`L"%d/%d"`, used / cap) and the Close text, it builds a `std::map<type, int>`:

- Skirmish (0x28afb0 true): every type of the local player's type list (player +0x2c8, count +0x2d0), count 1.
- Campaign: the local player's reserve list (the conflict's +0x40 by player: object ids, 0x3fffff skipped). For each
  object the local player owns whose type is not flagged +0x2d (nor a company with a member type so flagged), the key
  is its type (0x3973b0) and the count goes up by one. A type the battle planet restricts (0x373490) counts down instead.

Then it fills one button per map entry, in map order, from component 0x21a on, while buttons last (0x347af0(0x21a)):

```text
icon      the type's icon (type +0x304), else i_button_temporary.tga; shown
count < 0 disabled, tinted (128, 128, 128); count := -count
else      enabled, white
pop(type, mode) (0x373500) > cap - used   -> disabled
vf 0x1e8(count); text: count == 1 -> none, else swprintf(L"x%d", count)   (0x140804eb0 = 78 00 25 00 64 00 00 00)
0x353ad0(button, type)                                                    the button carries the type
```

The remaining buttons are cleared, and the window takes min((n - 1) / 4, 4) + 1 rows of 4 (46 units per row). So the
list shows at most 20 types, each once, however many reserves of a type there are.

Port: `game::reinforcement_pad` (`engine/apps/game/src/tactical_hud_feed.cpp`). Before #1483 the port gave every
reserve its own button, so a fleet with more than 20 reserves left the rest without one.

- [M] Map order: retail's key is the type object's address. The port orders by type index (load order).
- [port] An entry's Reinforce names the first reserve of its type that may come in now, else the first. The #645
  fleet-group label is that reserve's.

## Arrival facing: the entry-facing record [H]

Asked in #1484 (Thrawn's Revenge: reinforcements face the wrong way). Every object the space reserve drop 0x2bf2d0
creates gets the owner's entry-facing record, mode +0x288[player +0x48] (`local_88..80`, passed whole to 0x29f810 /
0x2bfdd0). The hyperspace start vf82(1) 0x6251d0 calls vf 0x2a0 (0x42c1c0) with the object's own orientation
(obj +0x84). That turns (1, 0, 0) by the yaw at +8 (obj +0x8c), so the ship flies in, and stays, along the record's yaw.

The campaign writer is 0x2a1eb0 (decompile lines 465847-465850 and 466036-466039). The record is set to the marker
object's +0x84, +0x88 and +0x8c, verbatim. The defender's comes from the first `Defending Forces Position`. The
attacker's comes from the chosen `Attacker Entry Position`, and only when its start list is not empty. The start fleet
instead looks at the last `Defending Forces Position` (0x2a00b0's look-at argument, space only).

The campaign entry arrow points along +X at yaw zero. The port previously used the placed model's
-Y nose for both fleet markers, turning the ships 90 degrees from that arrow. The occupancy sweep
used the line from the attacker to the defender. Campaign space deployment now uses the marker yaw
for fleet placement, the reserve's approach and the sweep.

### Eiattu 6 (#1604)

The December 11 retail capture in `build/ab/1465-live-2026-12-11/1484-retail-cr90-arrived.jpg` shows the
MC80 Liberty and CR90 pointing toward the lower left, into the map from its northeast corner. The
image establishes direction only. The numeric reference is the entry marker on
`_MOD_SPACE_FARRFIN_OCEANROUGH_01_LOW_AN`.

For the headless port comparison, start Known Galaxy Medium, 4 ABY, Rebel, Captain, seed 10.
At tick 1201 add a CR90 to Tibrin's MC80 fleet, set the MC80 as pathfinder and move to Eiattu.
After 300 battle ticks drop the CR90 400 units east of the MC80. Give neither ship a move order.

| World yaw in degrees | Before | After |
| --- | ---: | ---: |
| MC80 at the drop | 130.039 | -139.961 |
| CR90 at the drop and 180 ticks later | 130.039 | -139.961 |
| Occupancy sweep | -134.889 | -139.961 |

At first visibility (tick 35) the CR90 also faces -139.961 degrees. It travels from (14433.01, 12755.05) to (6161.54, 5804.94). The two-worker and
zero-worker runs matched at all 901 sampled ticks. The synthetic fighter test repeats the drop at
two legal positions with a 90-degree marker and the enemy due east.

In a repeat retail run on December 14, load the existing Eiattu test save on Captain.
Set the MC80 as pathfinder above Tibrin, build two CR90s and move the fleet to Eiattu.
Drag each from the same stack to a different point at 2560 × 1440, left (835, 710)
and right (1730, 870) of the MC80. The tray stayed open as population rose from
23 to 24 to 25. Both bows pointed down and left with the MC80 without move orders.
See local `build/ab/shots/20261214-051708-*_EiattuArrival_retail.png`. Perspective
precludes reading a precise world angle from this image.

In the corresponding port run, deploy both CR90s at battle ticks 300 and 480.
Each first became visible 35 ticks after its drop. The following log uses
ticks relative to the first drop. Both headings matched the sweep and marker.
The [carrier comparison](../evidence/tr-carriers-1657.md) records the roster difference.

```text
tick   CR90 1 (x, y, yaw)              CR90 2 (x, y, yaw)
  35   7242.45  7711.42  -139.961
 215   5211.54  6004.94  -139.961      8342.45  7311.42  -139.961
 480   5211.54  6004.94  -139.961      6311.54  5604.94  -139.961
2000   5211.54  6004.94  -139.961      6311.54  5604.94  -139.961
```
