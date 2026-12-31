# Fleets

Names, cohesion and groups. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Fleet and ship names

Gabriel, 2026-11-13. `[port: Gabriel]`; retail has no such names.

The player can name and rename their own galactic fleets and individual ships (any unit in one of their fleets or on a
planet's surface). A double click on an own fleet-organiser pad (fleet header or unit pad) opens a rename prompt: up to
32 characters (`kMaxObjectNameChars`), Enter saves, Esc cancels, an empty name restores the default. The rename is a
port-only command in the stream (PortExtension subtype `RN`, `kRenameSubtype`) applied by `GalacticSim::rename`. A name
belongs to its object: a ship keeps it across fleets, landings and battles; a merged-away fleet loses it. Names are
presentation only: saved since `galactic.state` v7 but not hashed, so CRCs and goldens do not change. Names show as
organiser-pad tooltips; a named ship gets its own pad instead of joining its type's stack. On the galaxy map an own
named fleet's name is drawn under its fleet button, in the planet name's font and the owner's colour (#157). In a battle
a selected own unit whose galactic unit has a name gets its own selection portrait, with the name as its tooltip (a
company's soldiers share the company's name); the HUD reads the battle participant's galactic unit, so the battle
itself carries no names (#157). Other players' names are not shown.

## Fleet cohesion

Gabriel, 2026-11-13, built as a port feature (not retail).

A per-player Loose / Tight setting for space battles. Loose is the default and retail behaviour (each ship slows down so
that the ships of an order arrive together, 0x5d4730; #2217), and every AI, Lua and script move is Loose. Tight: the
player's own UI moves, queued ones too, cap every non-fighter ship at the order's slowest such ship's max speed
(`MoveOrder::cohesion_tight`); fighters and a lone ship are not capped; a stop or a later loose order clears it. Toggled
by **O** (hotkey slot 162 `FleetCohesion`) through the port command subtype `kPortFleetCohesionSubtype` ("FC"), so
replays carry it; the battle HUD shows "Fleet cohesion: Loose / Tight (O)", and a left click on that line toggles it as
O does (#157). The preference lasts across the battles of a session and is kept in the options profile
(`fleet_cohesion`, #157): a new game starts with the last choice, a loaded save keeps its battle's. Land ignores it
(land group moves already share the slowest member's speed).

Pace (#157, 2026-12-04): the capped ships of one tight order form a pace group (`MovementSystem` `Unit::cohesion_group`,
saved and hashed only when set). Each frame a member's progress is how much nearer its goal it is than at its path's
start; a member more than 15 frames of cruise ahead of the group's least progress plays its path slower, down to a hold
at twice that lead. So a speed factor on one ship (an ability, disabled engines) slows the rest, and quick turners wait
while a slow-turning ship comes about. An immobilised ship (speed factor 0) does not hold the group, and an arrived or
stopped ship leaves it.

An attack on a moving target follows retail (0x5d51e0, 0x5d55f0): when one ship of a layer would end out of range, the
whole layer gets a new arc, and from then on its ships fly at their own speed. `[port]` A player's ships that attack
one target count as one group, also when they got their orders apart; retail keeps each order's ships together. Taking
the recommended option in the TR parity run, 2026-12-26 (#2268): it needs no lasting group in the battle save.

The ships of an attack on a chosen hard point stop on an arc around that point when the target is a station, and around
the centre when it is a ship (0x583930). `[port]` If the point would be out of range from an arc around the ship's
centre, the arc lies around the point. By retail's rule, as read in the decompile, ships would never get into range of
the far end of an Executor. An order that never gets into range is worse for the player than a different stop. A retail
recording settles it: two Nebulon-Bs coming from the bow, ordered onto the stern-most hard point of an Executor (#2268).

## Fleet groups

Gabriel, 2026-11-13.

Fleet groups (Total War: Warhammer 3 style persistent unit groups in tactical battles) are built although they are not
retail behaviour. Design: the claude.ai doc "Fleet groups design" (2026-11-13). Rules:

- **Off by default** (`[port]` option; `alamo_game --fleet-groups`, `SessionSpec::fleet_groups`,
  `TacticalBattle::enable_fleet_groups`). Off, no group can exist: every tier-1 rule, tier-2 distribution and golden CRC
  is unchanged. With it on, the save carries the `battle.fleet_groups` chunk in every battle, and group state enters
  the tick CRC only once a group or a reinforcement pick (#645) has been made in the battle; a save made with it on loads only in a session with it on. The player turns it
  on with "Fleet Groups (new games)" in the port's Camera and Controls dialog (profile key `fleet_groups`, 2026-11-22):
  it applies to games started afterwards, while a game in progress and a loaded save keep the setting they started
  with. `--fleet-groups` turns it on whatever the option says. (The retail Gameplay dialog takes no port controls.)
- Groups are shown inside the retail selected-unit bar (a framed run of portraits per group), not as a separate strip. Layout (2026-11-22):
  groups first in creation order, each a framed run of per-type portraits under a header tab (number, name, a lock
  when locked; a tab click selects the whole group), then the ungrouped units by type; past the last slot one "+N"
  slot holds and selects the rest.
- A **locked** group keeps its members' offsets, moves at its slowest member's speed **and waits for stragglers**
  (leaders slow down when a member falls behind).
- Fleet cohesion stays separate: a locked group's move is one single-ship order per member, which Tight cohesion leaves
  uncapped, so the group's own cap applies.
- Merge and split (2026-11-22): the oldest selected group's tab shows Merge when the selection spans two or more groups (the
  groups fold into the oldest, which keeps its id, name and lock; slots are recaptured; at most 40 members) and Split
  when the group is only partly selected (a new group of the selected units). A right click on a tab renames the group.
- World visuals (2026-11-22), presentation only, drawn with the unit selection circles (no new art): a selected locked
  group gets one ground outline enclosing its members in the player's selection colour, and while a ground move is
  aimed (order button held) a faint circle shows at each member's destination slot, turned with the drag's facing; the
  slots come from the same plan the order uses (`TacticalBattle::fleet_move_preview`).
- Hotkeys N (new group), U (ungroup), Y (lock / unlock), slots 163..165. Every fleet group order is one PortExtension
  event (id 63) of subtype `kFleetGroupSubtype`, so the original event catalogue is unchanged.
- Opening fleets (#173, amended by #1774 on 2026-12-14) form fresh groups each battle when the option is on.
  Human ships in the opening deployment join their galactic fleet's group or start another if it is full. AI players
  get no automatic groups. Deployed units keep their group controls.
- Reinforcements (#1774, superseding #645) arrive ungrouped. Drag from an available portrait and release over a
  valid point. The pad shows stack counts and has no group picker. Existing saves and recordings can still contain
  `AssignReserve`. The simulation reads and hashes those picks, then clears them on the last unload without
  assigning the arriving units.

## Fleet cohesion and names follow-ups

Gabriel, 2026-12-04 (#157).

The last port-feature follow-ups of "Fleet cohesion" and "Fleet and ship names" are built: cohesion's speed-factor
pace, slot-keeping waits, the clickable HUD line and the saved preference; names on the galaxy map and in battles. Both
stay port features: Loose cohesion and unnamed objects are retail behaviour, and every golden CRC is unchanged.
