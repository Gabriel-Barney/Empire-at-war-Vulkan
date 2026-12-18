# Decision A for #1897

**Pass at ten pairs.** The estimated median saving was **3.2089 ms (37.16%)**.
The rank interval was 3.1546–3.2937 ms and 36.55–37.70%. Its lower percentage bound exceeds
both 10% and the 2.1804% calibration noise. Keep the serial preparation policy for the next
feasibility experiment. No additional policy search or 20-pair extension was triggered.

**Actual inline performance got worse.** With both simulation and frame preparation on the caller,
the serial policy and copied HUD cost a median paired **0.3685 ms (4.255%)** at p99. The estimate
assumes simulation and capture can leave that frame without new contention, synchronization or
publication costs. Real overlap still needs a separate experiment. Live play stays inline.

## Paired results

CPU-frame p99 in milliseconds. B is production scheduling. C includes the HUD copy. Adjusted C
keeps the copy and subtracts only advancing logic and battle capture on tick frames.

| Pair | Order | B | C measured | C adjusted | Projected ms saved | Projected gain |
| ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 1 | BC | 8.5082 | 9.2190 | 5.5439 | +2.9643 | +34.84% |
| 2 | CB | 8.7020 | 9.0053 | 5.4533 | +3.2487 | +37.33% |
| 3 | BC | 8.6197 | 9.0154 | 5.4240 | +3.1957 | +37.07% |
| 4 | CB | 8.7081 | 9.0551 | 5.5249 | +3.1832 | +36.55% |
| 5 | BC | 8.5792 | 9.0093 | 5.4246 | +3.1546 | +36.77% |
| 6 | CB | 8.6081 | 8.9926 | 5.4015 | +3.2066 | +37.25% |
| 7 | BC | 8.7491 | 9.1533 | 5.5378 | +3.2113 | +36.70% |
| 8 | CB | 8.7183 | 9.0708 | 5.4570 | +3.2613 | +37.41% |
| 9 | BC | 8.7081 | 9.0165 | 5.4144 | +3.2937 | +37.82% |
| 10 | CB | 8.7691 | 9.0353 | 5.4632 | +3.3059 | +37.70% |
| Median | | 8.7050 | 9.0259 | 5.4551 | +3.2089 | +37.16% |

Projected gains ranged from 2.9643 to 3.3059 ms (34.84–37.82%). Median gains by order were 36.77%
for BC and 37.33% for CB. The first and second halves gave 36.77% and 37.41%. The baseline median
rose from 8.6197 to 8.7183 ms, a 1.14% change within calibration noise. Neither ordering nor run
half changed the decision. As a sensitivity check, retaining **all** battle capture on main and
subtracting only logic gave a 33.08–34.41% interval. The measured inline penalty ranged from
0.2662 to 0.7108 ms, with rank bounds 0.3033–0.4301 ms (3.49–5.01%).

## Where the time went

Each cell gives the median of the run medians and the median of the run p99s in ms. B retained
24,142 frames, C retained 24,059. Each side had 3,000 tick frames. Preparation adds world-view
preparation, draw build and command recording excluding post-processing. These scopes are already
inside CPU time.

| Scope | B median / p99 | C median / p99 |
| --- | ---: | ---: |
| Tick frame CPU | 7.1421 / 9.6129 | 7.5215 / 10.3237 |
| Non-tick frame CPU | 3.6782 / 3.8839 | 3.6481 / 3.8236 |
| Tick frame preparation | 0.9496 / 1.4224 | 0.9102 / 2.0250 |
| Non-tick frame preparation | 0.8213 / 0.9216 | 0.8171 / 0.8747 |
| Advancing logic | 2.4595 / 4.7688 | 2.4270 / 4.7281 |
| Battle capture | 0.2809 / 0.3280 | 0.2847 / 0.3289 |
| Added HUD capture | absent | 0.2315 / 0.2651 |

Median CPU, GPU and excluded wait times were 3.6925, 0.2608 and 0.0798 ms on B, and 3.6596,
0.2611 and 0.0794 ms on C. Every run's CPU median exceeded its GPU median by at least 13.8 times.
No timed frame or pair was dropped after warm-up.

Copy storage requested 5,724,088 bytes per 300-tick run. Across all 3,000 measured C ticks,
320 requested fresh storage. The mean was 19,080 bytes per tick, median zero, p99 186,000
and maximum 187,736. These are allocation requests for owned storage, excluding transient
live-view query results and the verification reader. They do not measure peak memory.
The timer includes those queries. An unchanged paused capture reuses storage. Changing the
selection or hover refreshes the affected view even on the same tick. Review also added same-tick
invalidation for control groups, names and changes to drawn units.

## Recorded configuration

Measured on 2026-12-17 using implementation `17892acf574813588575e25b0659725476ed9e71`.
The x64 Release executable had SHA-256
`370886a250158b3353cd2be485974ad6cc018c4c0d1bb3d6d322758f61b65bcd`.
Both sides used the same runtime from `build/measureA/decision/runtime`. The data, driver,
Ryzen 7 7800X3D, Radeon RX 9070 XT, two tactical AIs, Kuat save, orders and camera path match
[the calibrated reference](space-reference-1898.md). The retained input directory was
`build/reference1898/final`. The median absolute variation across its five identical pairs was
2.1804%. Keep the local traces under `build/measureA/decision`.

The primary used real time, `bm-low`, 1280×720, immediate presentation, uncapped, with TAA and the
AI lane off. The cold and warm verification runs enabled Vulkan validation, compared copied HUD
output with the live reader at each tick and checked all 361 CRC records from 1601 through 1961.
Timing used validation and profiling off and CRC cadence 64. All runs checked the original admitted
commands, presentation and fingerprint. The final primary CRC was `d07ee4c34c15f124`.

### Worker and asset controls

| Replay | Requested | Reservations | Simulation or shared | Render | Background only |
| --- | --- | ---: | ---: | ---: | ---: |
| B | auto | 2 | 14 | shared | 0 |
| C and isolated | auto | 2 | 10 | 4 | 0 |
| Light isolated | auto | 3 | 9 | 4 | 0 |
| Light isolated | 13 | 2 and 3 | 9 | 4 | 0 |
| Light serial | 1 | 2 | 0 | 1 | 0 |
| Light serial | 0 | 2 | 0 | 0 | 0 |

The inline owner reported Windows thread priority +1 and default CPU sets. Foreground workers
reported priority 0 and CPU set IDs 256–271. The four render workers remain available for background
jobs on C. The primary cold runs each queued 102 model, 107 particle and 6 shader jobs. All ran on
workers. The renderer made 96 models resident, 70 particle lookups returned definitions and all six
translations succeeded. The same numbers of failed lookups occurred on B, C and isolated, including particle
files encountered as model requests. Each tracked model reached a terminal state before retirement.
The zero-worker control loaded 41 models, 68 particles and six shaders synchronously. The one-worker
control ran those requests on its worker.

The cold runs also completed 40, 38 and 38 pipeline jobs on B, C and isolated respectively.
Each completed 58 animation jobs, one texture job and five warm-up jobs. The median / p99 queue
delay across these and the other asset jobs was 36.45 / 62.37 ms on B, 48.55 / 79.92 ms on C,
and 49.15 / 82.84 ms on isolated. Summed instrumented job waits were 0.9, 1.3 and 1.1 µs
respectively. These one-off stress runs show a loading trade-off worth monitoring. No timed run
added any synchronous fallback.

## Verification and limits

* Release passed all 281 synthetic tests, including the five behavior references. The focused
  renderer, live replay, worker, game-session, save and HUD checks passed. No golden was updated.
* MSVC analysis found zero new warnings against the existing baseline. AddressSanitizer passed
  all 280 selected tests. The launcher built and passed 142 tests with five ignored.
* Vulkan passed all 61 tests. Retail passed 213, including the renderer on retry after a GPU
  allocation failure. The required EAW-Remake workshop fixture 1770851727 was absent, so
  `alamo_headless_mod_golden_remake_space` failed its prerequisite. Four external trace cases
  were skipped because `ALAMO_Q2_TRACES` was unset.
* The full Debug suite did not pass. The pre-fix run recorded 19 timeouts and the combat-cache
  assertion in two cases before it was stopped. The full game-session test also timed out in a
  focused Debug run. Both [focused regressions](simulation-a-ownership.md#reproducing-the-two-debug-cases)
  passed after rebuilding. The Debug Lua, worker, worker CRC, HUD and renderer tests passed.
  Test timeouts and the service checker remain unchanged.

## Reproduction

Start with the [#1898 recording](space-reference-1898.md) and a fresh output directory. Keep the
same installed data, machine, driver, display settings and power plan. Stop builds and tests before
measuring. The commands below assume the recording lives under `build/space-reference`.

```powershell
.\dev.cmd build alamo_game
python -I -B tools/benchmark/measure_frame_costs.py build/space-reference build/decision-a
```

The [runner](../../tools/benchmark/measure_frame_costs.py) checks data and scenario hashes and stages
one executable with its DLLs for both sides. It saves the plan and hashes in `plan.json`, run summaries
in `runs.json` and paired observations at each planned look. Each run keeps its command line in
`*.log`, diagnostics in `*.stderr`, admitted commands, CRCs, JSON report and frame CSV. Abort on
a failed validation, command, CRC, allocation, device, stream or trace check. Keep the failed artifacts
and start a fresh experiment after correcting the cause.

### Policies and controls

* B uses `--bench-frame-policy shared`, the production inline schedule with one pool.
* C uses `--bench-frame-policy serial`. Draw recording, palette construction, particle steps and
  scene pose sampling run on the caller. A separate rendering pool keeps loading assets.
* `isolated` keeps the split and enables parallel frame preparation. Check its correctness first.
  Collect fresh timing pairs only if serial misses and removing movable costs on B would pass.
* Use a new disk cache for each cold stress replay. Verify all ticks again after warming the shared
  timing cache. The light replay probes zero and one worker, two and three automatic reservations,
  then two and three reservations with identical explicit counts. Exclude these controls from timing.

See [session state, scratch, scheduling and streaming](simulation-a-ownership.md) for the safety tests.

### Cost calculation

Keep 300 ticks after the same settle and 60-tick exclusion as the reference. Subtract each frame's own
fence, acquire and present waits. Keep GPU timestamps separate. On C tick frames only, remove the successful
`GameSession::loop_iteration` and `BattleView::capture` scopes. The latter includes snapshot assembly,
pose capture and local bookkeeping. This optimistic calculation assumes all of it can move. Keep every
other part of the post-tick path, audio, UI, renderer work and non-tick polling. The copied selection,
orders, unit status, groups and diplomacy run alongside the existing feed on C. Their measured cost
is already in the wall time. Validation runs also reconstruct the HUD and compare it tick by tick.

For each run, rank all retained frames after adjustment and take nearest-rank p99. For each pair, report
B minus C and 100 times that difference divided by B. Alternate BC and CB. Inspect five pairs for quality.
At ten pairs take sorted observations 2 and 9, extending to twenty with ranks 5 and 16 only if the
interval crosses the threshold. Sort milliseconds and percentages separately. The percentage lower
bound must reach 10% and exceed the reference noise. Treat confounding drift or an unresolved interval
at twenty as inconclusive. Each pair supplies one observation.
