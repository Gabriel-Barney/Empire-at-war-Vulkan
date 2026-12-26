# Galactic auto-resolve: one shot per combatant, hangar units (#193)

Retail FoC x64 `StarWarsG.exe` (v1.121.859328), read in the Ghidra export and the disassembly (reference only, not
copied) on 2026-11-25. Tiers: **[H]** read directly in the code, **[M]** inferred with a gap named, **[L]** a guess.
Extends legacy docs/re/BATTLE_TRANSITIONS.md §4.3-4.4 (the port's rules are in
engine/galactic/include/alamo/galactic/auto_resolve.hpp).

## Exchange of fire 0x60d2a0: one shot per combatant [H]

- Each combatant's three fire loops (the land planet's tactical-built list, the Starting_Spawned_Units entries, the own
  shot) share one flag, set to -1 at the combatant's start (0x60d725) and cleared after the first apply (0x60d7e8,
  0x60d90f, 0x60d9b8). So a combatant fires exactly once: the first of those that exists.
- A spawned entry fires at the P of **one** member, not count x P.
- The own shot uses the representative type (0x60c710). For the planet combatant in space that is the starbase type
  (BaseCombatantClass ctor 0x6cb700 stores the planet data +0x140 at +0x50; vf+0xE8 0x25b990 returns it).
- In space a TRANSPORT combatant (+0x337 != -1) fires no own shot.
- Land uses the same path (0x60b930 with +0x3d = 0). The land planet combatant fires only from its persistent
  tactical-built list (planet data D = object +0xb8: records of 0x18 bytes at D+0x10, count D+0x18, read through
  0x4b8090; the AI contrast term 0x4b8000 reads the same list), never its own type or spawned units.

Example, tatooine_space_day16: Empire_Star_Base_1 lists Starting_Spawned_Units_Tech_0 TIE_Fighter_Squadron 2 and
TIE_Bomber_Squadron 2, so the starbase fires one TIE_Fighter_Squadron (7 x 35 = 245), never its own 5000.

## Strength vector 0x60b0d0 [H]

Every non-planet combatant adds count x P(member) for each Starting_Spawned_Units entry at its owner's tech level
(type +0xAD0, falling back to lower levels), plus its own P(t) once. The land planet adds only the P of each
tactical-built type (first matching category and the land total) and takes no part in the weakest-combatant tracking.

## Survival roll 0x60a140 [H]

- Called for side 0, then side 1 (0x60b930), not winner first.
- Pick: the first combatant holding a named hero (0x38fa20) or with behaviour 0x5f, else a synced int(0, n - 1).
- A space TRANSPORT combatant dies and a Super combatant takes the Super rule first; neither is charged.
- Otherwise, for a galactic object the budget first loses count x P(member) for each spawned entry, floored at 0,
  whether the combatant survives or not. Then a non-planet survives iff budget - P(t) x allowance > 0 and pays P(t); a
  planet in space takes the starbase downgrade (on land, below).

## The land planet and its structures (#558) [H]

- Add_Object 0x608080 on land: a fleet recurses into its members; a planet becomes a BaseCombatantClass and then recurses
  into its surface list; any other object without a TRANSPORT slot (+0x337) is not added.
- The land branch then walks the planet's ground structures (D +0x158, count +0x160; 0x6088e2-0x608a46) and adds each one
  with the combatant interface (id 0x13) to its owner's side, without the units' land test (vf +0x138) (#2157). The
  interface is the STARSHIP_COMBATANT behaviour, implicit (0x638b40) for a type with health, shields or power, so nearly
  every structure has it. Its own P is small; its Starting_Spawned_Units carry the strength. It takes a pick of the
  survival roll and dies like a unit there, also on the winning side.
- Two retail battles at Bakura (tools/parity/autoresolve_refs_tr.json) fit only with the structures fighting. In the first
  the garrison's fifth company and its buildings are assumed from the second. `tatooine_land_day16` fits both rules.
- Survival 0x60a140: the planet is in the side's pick like any combatant. On the losing side it takes the kill branch
  (0x3fe750, 0x3f7440, then on land 0x3f7430 -> 0x4b7350, which clears the ground structures; not the death handler, so
  no bounty) and is no loss record. On the winning side it skips the budget test, pays nothing and joins the survivors,
  so a deferred weakest combatant then dies. The space starbase downgrade 0x3f88b0 is space only.
- The pick's hero test 0x38fa20 is recursive over the object's contents [M for a planet: its surface units].

## Who fights in space (#1492, #2151)

- From the galactic map (0x2b92e0) the unit lists come from 0x2ad100: the planet's orbit list (D +0xc0), so fleets only.
  Add_Object 0x608080 makes the planet one combatant, its primary starbase, and in space never walks the orbital
  structures (D +0x170) [H].
- From inside a battle (0x609270, tactical flag +0x3e) the combatants are the battle's own objects, where shipyards and
  secondary stations stand on the map [M]; matched against a retail battle at Eiattu 6 (#1492).
- On either path a losing side's primary base clears the whole orbital list as it dies (0x60a140 -> 0x3f7440 ->
  0x4b7450) [H], so retail lists a shipyard as destroyed that never fought. A winner's base that is lowered or removed
  (0x3fe750) leaves the list alone, and gets no loss record (#2156). Inside a battle the station is an ordinary unit
  there (no planet interface), so it does get one.
- Port: `auto_setup` adds orbital structures only with `from_tactical`; `auto_finish` clears and records them.
- A transport of an orbiting fleet is a combatant. It fights as the company it carries (0x60c710 -> 0x4f3bb0), or as
  the Unique_Space_Unit (type +0x1b50) of the company's first member that has one. That type's P goes into its own row
  and the space total, and it fires its one shot. A shot without a target comes off the land total when a ground company
  fires it (Company_Units, 0x60ad90), so it costs nothing in space; any other type pays from the space total. When the transport's own P is higher the transport stands in, and a
  type with TRANSPORT (behaviour 5) adds neither P nor shot (0x60b0d0, 0x60d2a0) [H].
- The survival roll never charges a transport and counts it as a survivor (0x60a140), so a winner that has one does not
  keep its weakest ship; 0x60aac0 decides the loser's transports [H].
- Port: `make_ar_cargo`, `AutoResolveInput::Cargo`. [port] Companies fire after their side's ships, and
  take no pick from the survival roll, so the random draws differ from retail's. Their Unit_Strength bonuses are left
  out; no shipped data sets any.
- Check: ctest `parity_autoresolve_tr`, two retail battles of one Thrawn's Revenge fleet at Bakura. After the fire the
  port has 18,268 against 18,109, a margin of 0.9 percent; without the two companies it has 17,731 and loses.

## A type with members [H / M]

- A galactic company or squadron is one combatant: Add_Object 0x608080 recurses only into fleets and planets [H].
- Its P(t) is the sum of its Squadron_Units / Company_Units members' P, written into the type by the post-load pass
  0x377500 [H]. It counts once in the vector and the survival cost and fires once with that P. As one piece its
  categories are taken as the members' combined categories [M].

## Port (#193)

- `make_ar_combatant` (engine/galactic/src/conflicts.cpp): one own piece (a type with members: their summed P and
  combined categories, a company's survivors when it lost members); the spawned pieces at the owner's tech level; the
  one shot (the first spawned entry at one member's P, else the own piece).
- `auto_resolve` (engine/galactic/src/auto_resolve.cpp): spawned pieces in the vector, one `fire(shot)` per combatant,
  the spawned charge before each survival test, survival side 0 then side 1. Conflict save v5 carries the spawned
  pieces and the shot.
- #558: `make_ar_planet` builds the land planet combatant from `PlanetState::built_objects` (every record: the loop has no
  owner test); `auto_setup` puts it before the defender's surface units and adds the ground structures after them (#2157); `auto_finish` removes the
  defender's structures when the planet dies. Conflict save v6 carries the planet flag. [port] the planet fights for the
  defender even when another player owns it; it holds no hero; each structure counts as a defender loss in the log (the
  retail result screens list them). Tiers in the code comments.
- Conflict save v8 carries the stand-ins of the carried companies (#2151).
