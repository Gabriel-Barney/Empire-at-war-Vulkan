# Performance

The tick goal, and what measuring showed to be worth doing. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Performance goal

Gabriel, 2026-10-30; later amended by the AI stagger rows above. Gabriel, 2026-12-08: the tick goal is every tick below
16.7 ms, keeping 30 ticks/s: a tick is run between two frames on the main thread, so one longer than a 60 fps frame
stutters even though the sim keeps time. The 33.3 ms limit stays the hard limit while that goal is worked towards.

Use the cores better and keep large game or AI updates off single ticks (budget: tick p99 below 16.7 ms and no tick above 33.3 ms, `docs/SIMULATION.md`): measure
first, then move long AI and pathing work to background jobs applied a fixed number of ticks later, parallelise serial
per-object passes, budget Lua GC. Results must stay identical for any worker count (`docs/SIMULATION.md`). The parallel
sim redesign (`docs/SIMULATION.md` "Parallel simulation design"; steps P0-P7 of `legacy docs/SIM_PARALLEL_DESIGN.md`)
lands every step that moves AI decisions or random draws behind a config flag defaulting to the old path; the default is
switched in its own commit only after the parity harness shows the new path inside the old path's distribution.

## Five performance systems wait for a scene that needs them

Outcome of #1999 (2026-12-25), pending Gabriel's review.

Measured on a 200 v 200 Thrawn's Revenge fleet battle and two land battles with forces x4 (Ryzen 7 7800X3D, RX 9070 XT;
tables on #1999). Only data-oriented storage for the hot passes of the tick gets a ticket (#2119, done; see "What a layout
change is worth in the package"). Not built for now:

- **Dynamic resolution**: the GPU frame is 5.5 ms median and 8.4 ms p95 at 3840x2130 in the heaviest scene.
- **GPU-driven rendering**: cull, sort, fill and recording take 2.4 ms in the fleet battle and 1.2 ms or less on land.
- **Shadow caching**: shadows are stencil volumes counted into the current view, so there is no map to keep. They are still
  the largest GPU pass on a mod land map (1.6 of 3.9 ms).
- **A Lua garbage collection budget**: collection is already spread over ticks; the worst tick spends 1.2 ms on it in a
  battle and 3.4 ms in the galaxy.
- **Texture streaming**: the mod uses at most 3.1 GB of video memory and loads a saved battle in under 4 s.

Revisit when a slower GPU or a smaller cache is measured: this machine is fast, and no other was.

## alamo_game runs at above-normal process priority

Gabriel, 2026-11-14 (asked for better frame times at high worker counts).

`[port]` `alamo_game` sets `ABOVE_NORMAL_PRIORITY_CLASS` at start (`set_process_priority`,
`engine/apps/game/app/game_display.cpp`). `--priority normal` keeps it normal; `--smoke` runs stay normal unless
`--priority above` is given. Why: on a loaded CPU every fork-join of the sim and renderer waits for the worker the OS
scheduled last; above-normal priority halved the loaded frame p99. Scheduling only: nothing reads it, results and CRCs
do not change. `alamo_headless` and the test executables stay at normal priority.

## CPU work a fleet battle was worth, and what was not

Recommended options of #2002, taken in an unattended run (2026-12-25), pending Gabriel's review. Measured on a 200 v 200 Thrawn's
Revenge fleet battle and two land battles (Ryzen 7 7800X3D, RX 9070 XT). The table for every item is on the issue.

- **Fleet ticks.** Four searches did the same work over and over: the free spot around a move target, the healing auras, the
  AI's force sums around a target and its "can I build this" question. The results are bit-identical. Of 900 ticks, about
  130 were longer than 33.3 ms, the worst 68 ms; now 4 to 6 are, the worst 37 to 40 ms. In the package configuration it is
  none to two, the worst 33.3 to 34.3 ms, so the target of none is reached only on some runs.
- **The live game keeps no audio event log** unless `ALAMO_AUDIO_LOG` names a file. Nothing else read it, and it cost
  1.2 ms of a 4.9 ms audio update in that battle. With the file, it keeps the newest 1,048,576 entries. A sound that waits
  for a free voice asks once per update and is logged once: it asked about ten times and logged each, about 80 MB a second
  in a battle of 120 ships and 630 fighters (#2260).
- **No change to land movement.** With 1,080 units its tick is 1.6 ms at the median and 10.2 ms at worst; all of movement
  takes 0.1 ms, 1.0 ms at worst. Its path scratch, collision contacts and containers have nothing left to give.
- **No other allocator.** Every heap call on the simulation thread together takes at most 1.2 ms of a 22 ms tick, and a
  replacement would be a new third-party dependency.
- **Services stay in one chain.** Combat and movement are half the tick and already use every worker inside; the other 68
  steps take 6 ms together, none above 1 ms, and the largest also run wide inside.
- **The autosave at battle start and movie decoding stay on the main thread.** The save takes 13 ms in Forces of Corruption
  and 25 ms in Thrawn's Revenge, once, before the load screen. A movie frame takes 1.7 ms, 2.3 ms at worst.

## What a layout change is worth in the package

Outcome of #2119 and #2141, taken in an unattended run (2026-12-26), pending Gabriel's review. Same battle and machine as
above; tables on the issues. Results are bit-identical.

- **Time a layout change in the package configuration.** Its whole-program and profile-guided optimisation already drops the
  fields a caller does not read. A locomotor column and a compact animation record saved 34 % and 41 % of `tac.pre_move` and
  `tac.anim` in the development build, and nothing in the package. The record was dropped; the column stays, because
  the removal of a dead unit reads it.
- **No further zone is converted.** The first zone missed #2119's bar of 10 % in the package. The AI's perception fill, which
  rebuilt three maps every tick, does save 30 % (1.28 to 0.89 ms). `cmb.d_serial` and `cmb.d_units` are gameplay steps in a
  fixed order, not a scan of a few fields.
- **No tick is over 33.3 ms.** In four package runs of 900 ticks the worst is 29.9 to 31.4 ms, before 39.4 to 41.6 ms in the
  runs without outside disturbance. What fell: several deaths in one tick (12.3 to 3.8 ms), the AI's target search (11.7 to
  7.5 ms) and the first force-disable pass (2.8 ms to nothing). Movement units now stay in place when others are removed,
  which costs the animation pass 0.04 ms.
- **The group order at tick 902 stays at 6.6 ms.** Three other ways to search for its free spots were tried. Two were slower
  and the third saved 1 ms for about 100 lines.
- **Both AI players still expire their readings on the same tick.** Staggering them would change AI decisions.
