# Simulation, orders and AI

Port choices in the tick. The rules every change follows are in `docs/SIMULATION.md`. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Live play and battle saves

Codex, under Gabriel's delegated decision for #1516, 2026-12-11.

The game chooses its simulation settings at launch (#1498). Live play enables space steering for large battles, parallel
combat with per-unit random streams, and tactical AI amortization when tactical AI is available. Smoke scripts and
benchmark runs leave all three off. Steering changes how ships navigate. Parallel combat and spreading AI work across
ticks reduce the work on the critical path during play. Scripted runs keep their existing comparison baseline.

Steering starts at 100 ships on the field, all sides together and fighters excluded (`sim::kLiveSteeringShips`).
It stays active until fewer than 75 remain, even while every ship is idle. Movement save version 46 stores that choice
(#2405). At each switch, ships get a new path from their position to the same goal. A ship held at zero speed when
steering begins waits until released to plan its route (#2386). Outside steering, ships fly retail's timed paths.
Taking the recommended option in the TR parity run, 2026-12-26 (#2185, #2217): the planner reproduces retail's
recorded flights, steering does not. Above that number the planner no longer fits a 16.7 ms tick when every ship gets
a new order every two seconds.

Keep the host's settings on load (#1515). Accept saves across modes without changing the save format. This keeps
existing saves usable and lets a benchmark apply the same rules to every input. A cross-mode load can change
the course of a battle on the next tick. For an exact continuation, use the same modes as the writer.
See `docs/SIMULATION.md` "Battle save comparisons".

The #1898 real-time space experiment opts in with `live_space 1` in its recipe. It applies the live settings
both when regenerating that save and when replaying it. Fixed-frame scenarios and benchmark defaults stay unchanged.

## No C-runtime math in sim code

Gabriel, 2026-11-29. Was listed among the deferred side goals as "a C-runtime math ban in sim folders"; it is a
determinism rule, not a speed goal.

Sim code (`tests/simulation_paths.txt`) does not call CRT transcendentals (`sin`, `cos`, `pow`, `exp`, `log`, `atan2`
and the rest, with their `f` / `l` variants); it uses `alamo/core/dmath.hpp`, built only from IEEE `+ - * /` and
`sqrt`. `sqrt`, `floor`, `ceil`, `trunc`, `round`, `fmod` and `fabs` are exact and allowed. The CTest
`alamo_core_sim_math_lint` (`tools/lint/check_sim_math.py`) enforces it. The lint scans the C++ files of the
simulation paths and of `engine/core`, with the exclusions `tests/simulation_paths.txt` lists (`core/src/dmath.cpp`,
the implementation, is one). Older calls it still tolerates are in `tools/lint/sim_scope_baseline.txt`, which only
shrinks. Why: CRT transcendentals are not specified to
the last bit, and an MSVC runtime update or the CPU-dependent code paths inside the CRT can change their results, which
would move per-tick CRCs, saves and goldens with no change to the port.

## Inline tick timing

Codex, 2026-12-30, following the recommended option in #2115 during automatic implementation.

At 30 ticks/s, inline play and real-time benchmarks measure elapsed time in microseconds and accept a tick up
to 1 ms before its 1/30 s period ends. Each tick starts the next interval at the actual sample time, with no
catch-up. Other speeds, dedicated and headless pacing keep the retail millisecond gate. The simulation still
advances by 1/30 s per tick.

Two refreshes at 60 Hz can take 32.8 ms. Rounding the timestamps to milliseconds could make that interval
look like 32 ms and hold the tick for another refresh, leaving the drawn motion almost still for a frame.

## Headless and AI defaults

- **Game-object Lua scripts run in base FoC** (Gabriel, 2026-11-13, replacing the 2026-11-04 mod-only rule): a retail
  probe showed vanilla objects run their `Lua_Script`, so every `GameSession` runs them and `alamo_headless` runs them by
  default; `--no-object-scripts` turns them off.
- **Headless GameScoring stays opt-in** (Gabriel, 2026-11-04): `alamo_headless` runs the GameScoring script only with
  `--scoring`; `alamo_game` always runs it, as the game does. Without it the headless CRC goldens stay fixed.
  Exception (Gabriel, 2026-12-01): a `--skirmish-ai` run loads the GameScoring script when the data names one and
  object scripts are on, so `--no-object-scripts` turns both off.
- **Galactic AI stagger stays off** (Gabriel, 2026-11-12): every player's galactic AI clocks run on the same frames, as
  retail (`GalacticAiConfig::stagger = false`). A per-player phase moved random-driven outcomes out of retail's range.
  `alamo_headless --ai-stagger` keeps it as a benchmark knob.
- **Tactical / skirmish AI matches galactic** (Gabriel, 2026-11-12): the tactical and skirmish AI drop the per-player
  phase by default too (`TacticalAiConfig::stagger`, `TacticalAiSetup::stagger` false) and use retail's cadence with the
  galactic player count. The scheduling rules are in `docs/SIMULATION.md` "AI scheduling".

## The AI lane stays off by default

Recommended option of #100 and #638, taken in an unattended run (2026-12-07).

The tactical AI lane (`--ai-lane`; AI decisions at tick N + k_ai, think() on its own thread) stays behind its flag, off
by default in `alamo_game` and `alamo_headless`. The lane itself is done: inline and threaded lanes give identical CRC
logs with no live reads (#636), and its outcome A/B passes (96 seeds of `geonosis_skirmish`, #637).

Why: #100's own bar for the switch is a `land_battle` tick median at least 20 % below lane off, and the threaded lane
is 11 % below (1.792 against 2.016 ms, #637). What is left on the sim thread is the capture (`tac.ai.capture`, about
0.44 ms a tick). The switch also moves every battle's AI timing by k_ai ticks away from retail's, against tier-1 and
tier-2 parity. Speed alone, at 11 %, does not pay for that.

Revisit if the capture cost comes down far enough to meet the 20 % bar (the candidates are on #100: the production
facts, the per-tick snapshot store copy), or if a tick budget (`docs/SIMULATION.md`) is missed with the lane off.

## Each new game draws its own seed

Gabriel, 2026-11-22 (#192, relayed by the #58 planning session).

Without `--seed`, alamo_game seeds each new front-end campaign or skirmish from the wall clock and logs the seed
(`session: seed N (replay with --seed N)`), as retail seeds the synced RNG per session. `--seed N` gives every new game N.
`--smoke` and benchmark runs keep their fixed seed, and so does the attract demo (the run's seed plus its start count). A
story LOAD_CAMPAIGN reuses the running game's seed, and a loaded save keeps the seed it was saved with. The clock is read
once by the host before the session starts, so this is an input to the session, not a wall-clock value the sim sees
(`docs/SIMULATION.md` "Scheduling by tick number"). Why: identical choices should not replay identical AI, combat and
auto-resolve outcomes, while tests and replays stay deterministic.

## AI and player orders stay separate

Gabriel, 2026-11-24 (#407, split from #147).

The tactical AI keeps its own order semantics in `TacticalBattle::ai_order`. AI moves, attacks and Lua MoveTo /
AttackMove / Guard are not merged into the player order path (`order_move` / `order_attack` / `order_move_to_object`).
Both already enter through `TacticalBattle::apply_order` (#147).

Why: the rules `ai_order` keeps are RE-cited as AI-specific (Move_Internal flags 0 gives a kind-1 snapshot; one land
attack order per target group; the task force as one group order; Attack_Move on a non-hostile object; the task-force
Order_Attack refusal drop), and there is no [M] or better evidence that retail's AI orders behave like player command
events. Merging would replace cited AI behaviour with the player path's. Revisit only with such evidence.

## Objects have a gameplay id and an internal handle

Gabriel, 2026-12-01, recording what the code has done since before the 2026-11-21 migration.

`ObjectId` is the original's gameplay-visible id: Lua, saves and ordering use it. The primary stores of all modes share
one counter per game, a secondary store has its own, ids are never reused and `0x3FFFFF` is never handed out.
`ObjectHandle` (generation and slot) is the port's internal reference and detects a reference to a reused slot.
`destroy()` marks an object dead at once and unlinks it in the flush at the end of the update
(`engine/objects/include/alamo/objects/object_store.hpp`). A refactor of saves, Lua or the object store keeps all
three.

Why: scripts and saves need retail's creation-order ids, while the engine needs references that fail safely after a
removal.

## The empty-side auto-deploy is the stand-in's

Recommended option of #1170, taken in an unattended run (2026-12-04).

When a side has no unit on the map, the battle's stand-in deploy (`TacticalBattle::reinforce`) gives it its next reserve
at once, with no drop pick, landing transport, drop test or cap. That stays only for sides the stand-in drives. A human
player's reserves (`BattleConfig::skip_human_units`, the game's battles) never deploy on their own, even when the side is
empty: the player calls them in with Reinforce, or the side loses once its last unit dies.

Why: retail reserves are galactic objects and never count for victory 0xb (`BATTLE_TRANSITIONS` §3.1a item 1 [H]), and a
land attacker with an empty start list calls its orbiting transports in itself (§2.3 [H]). The port's deploy dropped a
unit where the player had not chosen and kept a wiped-out side alive through the victory countdown. Headless and
stand-in battles keep the deploy, so a stand-in battle with an empty start side still starts.

Revisit if the tactical AI's sides should lose it too: with the tactical AI on, an AI side still gets the deploy.

## Service streams stay off by default

Recommended option of #347, taken in an unattended run (2026-12-07), keeping Gabriel's hold of 2026-11-25.

The counter-based service streams (`hangar`, `reinforce`, `landing`, `garrison`, `pads`, `weapons`, `queues`;
`BattleSettings::streams`) stay off: the services draw from the synced stream, as retail does, and
`--svc-streams` stays an opt-in for tests and A/B runs. No default switch is made, so per-seed battle outcomes, CRC goldens
and parity baselines do not move.

Why: Gabriel held the switches until tier-2 parity is reached (#95), because they move the per-seed outcomes that the
parity work measures, and #95 is still open. The port-vs-port A/B (`parity_harness.py outcome`, 12 seeds per arm, all
seven services on together) found no failed outcome check either way. But on `foc_land_campaign` the three ended battles
changed from 3 all-destroyed Empire wins to 3 all-retreated, one of them a Rebel win, and three ended battles per arm is
too few to call that inside the distribution. The grading against retail that docs/SIMULATION.md "Flag-gated tier-2
changes" asks for needs the Q2 reference runs, which are not on this machine.

Revisit when #95 closes: then switch one service per change, each with its own 12-seed distribution A/B against the
synced path and retail, as docs/SIMULATION.md "Flag-gated tier-2 changes" describes.

## Space attack turns

Gabriel, 2026-12-17 (#1836).

Prevent repeated circling and unnecessary reversals even when they occur in retail Thrawn's Revenge.
Live space steering may slow a ship to reach a tight final waypoint. When both broadsides have equal
firepower and beat the bow, use the one that needs less turning. Keep retail's choice on an exact tie
in turning distance.

A slow-turning ship could keep missing its waypoint while firing. Comparing one broadside with the bow
could also send it the long way around. This is a deliberate tier-1 change to order response. Weapon
power, range and target selection keep their rules, though the approach can change when shots land.

## Space path planning has a budget per tick

Taking the recommended option in the TR parity run, 2026-12-26 (#2185, #2217). Replaces "Space re-plan bursts spread over
8 ticks" of 2026-12-10 (PR #1497).

`[port]` Retail plans every space path in the tick that asks for it, all tries of 0x417520 at once. The port's planner adds
about 12,000 search nodes per tick at most; a try is never split, so one of the large last tries has a tick for itself. What
is left goes on in the next tick, the ship that has waited longest first, and a ship flies its old path until its new one is
ready. The budget counts nodes, never time, so the result is the same on any machine and worker count. A battle save holds
each ship's place in its retries and in the queue.

The tries themselves follow retail, also where it looks like a slip. 0x417520 lowers the divisor of the remaining distance
(CurrentPathCostCoefficientSpace) for the fourth and each later try, which makes a search greedy. But the search 0x59a900
reads the divisor (0x14059a979) before it takes over the new value (0x14059aa13), so the fourth try is not greedy yet and
the fifth is the first that is. With a greedy fourth try ships flew into a pocket of an asteroid belt and out again, up to
half as far again as the straight line.

The planner takes a ship at its hard extents, not at its soft radius (#2217): 0x371be0 for the ship that plans, 0x6b3b00
for the ways of the others, weighted by the bearing between the two (0x6b24f0). Thrawn's Revenge gives its ships extents
of half a unit, so there only the ways of two ships matter, and hulls of one layer can overlap in passing. The base game
gives them to almost no ship. Those take their model's box, and retail does not turn its axes: half the length to the side
and half the width ahead. So they still pass beside each other at a distance, but closer before the bow and behind the
stern. This follows retail's code; no recording shows two such ships pass. Speeders and jetpack troops in the air over land
use the same planner and the same rule. A ship that looks for a place at its goal still keeps its own soft radius from the
hulls of the others (0x59caa0).

A ship looks for that place twice, as in retail (#2620): when the order is given, for the whole group, and again before the
first try of each new path (0x417520). The second search starts at the place the order gave, so a ship that had to step
aside goes back to it when a later plan finds it free. `UnitView::goal` is where the ship really goes; the interface,
arrival and saves use it. `UnitView::order_goal` is what the order asked for. A script's Divert and the AI's order lock
compare that one, or a ship that steps aside would lose its lock. Movement save version 45 holds both.

`[port]` Retail plans one ship after another. Here the plans of one tick run side by side, so a ship whose new place is too
near the way of one submitted before it in the same tick looks again on the next tick. Fighters do not search again: each
one of a squadron stands in the occupancy here, and the others can push its leader's goal away. Steered ships (100 and
more) do not search again either.

`[port]` Retail tests a track as one straight piece for each slice of `SpaceObjectTrackingInterval` (90 frames), and takes the heading at the slice's end.
The port tests every leg of the path within a slice, each along its own way.

A new order does not send a waiting ship back to the end of the queue. In retail it throws the unfinished path away, so
ships that get orders faster than paths never start; that is not copied.

A ship whose new path would touch one given out on the same tick plans again on the next tick: retail plans one ship after
another, so each sees the paths before its own.

Why: one ship that finds no way costs up to eight tries, each larger than the last, and a fleet-wide order asks for hundreds
of paths at once. The old rule acted only above 256 requests in one tick, planned a stripe of the fleet whatever it cost, and
ran later tries of a ship before it was known that they were needed. The cost of the new one is that a ship with a hard way
starts a few ticks later than in retail.

## Dedicated simulation thread stays opt-in across space, land and campaign

Recommended option of #1939, taken in an unattended run (2026-12-18).

Inline single-thread execution (`--sim-thread inline`) remains the default for **space skirmishes**,
**land skirmishes**, and **galactic campaigns**. `--sim-thread dedicated` is qualified as an opt-in
for all three modes, keeping smoke runs, attract demos, fixed benchmarks, insufficient-core hosts
(`insufficient_cores`), and unsupported loads strictly inline with an explicit logged `fallback_reason`
and never migrating a running session across threads.

Why: each mode was evaluated independently against the Revision 5 release gates (`docs/evidence/simulation-e.md`).
Correctness, save/continue continuity, owner tick budgets (`30.29 TPS`, `lateness_ms` p99 `0.26–0.35 ms`),
memory bounds, and clean teardown (`0` leaked Lua VMs) pass across space, land, and campaign (including
base FoC and unmodified Thrawn's Revenge `1125571106`), and paired full-presentation CPU-frame p99
improvements exceed the 10% target on both space (`+54.03%`, 95% CI `[+52.83%, +56.02%]`) and land
(`+39.42%`, 95% CI `[+38.44%, +40.13%]`). However, two mandatory broad-rollout gates remain open on this
single 8-core AMD Ryzen 7 7800X3D host: (1) paired results from both a **4–6 core CPU** and a **hybrid or
higher-core CPU**, and (2) fixed-60 Hz **authoritative live-order `input_to_display_ms`** sweeps (distinct
from replay `publish_to_display_ms`, retained as a failing gate in `measure_latency_e.py`), plus land
noise/control pairs and a paired galactic campaign benchmark.

Revisit per mode once those missing gates are attached: switch a qualifying mode's default in its own
isolated pull request while keeping `--sim-thread inline` and its fallback tests intact.
