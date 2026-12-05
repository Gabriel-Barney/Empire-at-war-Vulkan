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
