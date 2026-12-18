# Milestone C · Full-Presentation Replay & Decision C Evidence (#1897 C / #1922–#1925)

**Decision B: PASS** ([recorded on #1897](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1897#issuecomment-7847368329))
**Decision C: PASS — Cleared to proceed to Milestone D (opt-in live space battles).** ([recorded on #1897](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1897#issuecomment-7848315810))

All four Milestone C work packages under `#1897` (`roadmap:SIMTC`) are implemented and verified across Release, Debug, AddressSanitizer, MSVC `/analyze`, Vulkan GPU, Retail game-data, Command Center launcher, and the complete full-presentation Kuat space replay benchmark protocol. *(Actual live input-to-display latency remains a required gate for Simulation 16.)*

---

## 1. Deliverable Matrix

| Ticket | Package | Key Components | Verification |
| --- | --- | --- | --- |
| `#1922` | **Simulation 10 · Bounded handoff & cancellation under saturation** | `BoundedExchange` event byte budgets (`max_event_bytes`), one-extra-tick staging & oversized/exceptional batch pre-drain / atomic publish / post-ack wait protocol, `capture_and_publish` lock-free capture failure retention, `wake_waiters()`, retained-byte & queue high-water marks; `CommandAdmissionQueue` request + payload byte bounds, reserved reply slots & bytes, gameplay feedback non-overtaking (`FeedbackPending` + cursor barrier), lock-free out-of-band cancellation (`Cancelled`) with zero dropped replies, `reset_epoch_` enforcement, RAII `DrainRollbackGuard` | `alamo_exchange_race_tests` & `alamo_game_sim_owner_exchange_tests` (scripted `DeterministicExchangeClock`, tiny budgets, minimized drain, forced wakeups, oversized batch, capture failure, saturation + out-of-band cancel) passed in Release, Debug, ASan, and `/analyze` |
| `#1923` | **Simulation 10a · Lua ownership from creation through failed restore and exit** | `LuaVm` post-`finalize_for_close()` runtime aborts and Debug `~LuaVm()` foreign-close check without spurious `Call` trace; `BattleAi` RAII `StartScope`, pre-launch `lane_wait_`, and exceptional-join reclaim before rethrow; fixed real `PlanPrebuild` ownership bug in `engine/ai/src/ai_lua_runtime.cpp` (reclaiming worker-built VMs on `!usable` and `~PlanPrebuild()`); windowless per-VM state-machine lifecycle harness across AI lane off/on, partial init failure, corrupt/mismatched restore, mid-tick cancellation, and AI + detached GC teardown | `alamo_game_sim_owner_lifecycle_tests`, `alamo_lua_tests`, `alamo_lua_story_tests`, `alamo_lua_save_tests`, `alamo_game_session_tests` passed in Release, Debug, ASan, and `/analyze` |
| `#1924` | **Simulation 11 · Full space replay on a dedicated owner (+ Decision B)** | Completed Decision B zero-live-reads on full inline space replay (`TacticalHudReader::fill_full` from published `TacticalHudCopy` + `BattleView::StartInfo`, owner-side `capture_battle_streams_for_session` into `OrderedBattleAudioStream` / `OrderedBattleNoticeStream`, `GameSession::ScopedPresentationGuard` + `set_assert_on_live_read_violation(true)` recording `0` violations, allowlist shrunk `156 -> 150`); enabled full-presentation `--bench-sim-owner dedicated` with `--ai-lane`, `--profile` (`allow_isolated_profile`), consumer-side `--bench-event-log` + full cursor-drainage assertions, `--bench-present-delay-ms`, `--bench-hold-present-tick`/`-ms`, and `--bench-probe-local-click` | Full inline + dedicated + held-tick/local-click + delayed/stalled Kuat replays (`0` Vulkan validation errors/warnings, byte-identical 361-tick `.crc`, `.acmd`, and 360-tick consumer-drained `.events.csv`), `alamo_render_sim_headless_check`, `alamo_render_sim_anim_crc_check`, `alamo_game_host_reads_lint`, `alamo_game_list_flags`, Release/Debug/ASan/Analyze |
| `#1925` | **Simulation 12 · Measure full replay performance and record Decision C** | `tools/benchmark/measure_overlap_c.py` + `tools/benchmark/test_measure_overlap_c.py` (19/19 unit tests) implementing the full correctness matrix (AI lane off & on across 0, 1, 4, 16, max workers), separate `--profile` runs (with streaming & wait-help reporting), 5-pair full-presentation noise calibration, 10/20-pair (cap 24) rank-CI Decision C comparisons against preserved unchanged `e2231ebd` baseline, and light + GPU-bound controls | **Decision C PASS** (`+54.03%` median CPU-frame p99 saved, 95% CI `[+52.83%, +56.02%]`, `16/16` correctness runs passed, `0` deadline misses, both controls passed) |

---

## 2. Decision B Verification (Full Inline Kuat Replay, Zero Live Reads)

Run against Forces of Corruption data (`space_cpu.abench`, ticks 1601–1961, `--bench-sim-owner inline --bench-frame-policy shared --crc-every 1 --bench-settle 60`, `GameSession::ScopedPresentationGuard` active across full presentation/HUD/audio/notices/diagnostics):

| Run | Validation | Frames | `frame_ms` (median / p99) | `render_ms` (median / p99) | `sim_ms` (median / p99 / worst) | Live-Read Violations | Sync Fallbacks | CRC Parity (361 ticks) |
| --- | --- | ---: | --- | --- | --- | ---: | ---: | --- |
| Performance (`ALAMO_VK_VALIDATION=0`) | off | 3,050 | `3.3439 ms` / `10.2647 ms` | `1.9211 ms` / `2.8058 ms` | `4.6930 ms` / `10.1556 ms` / `19.5774 ms` | **0** | **0** | Bit-identical (`d07ee4c34c15f124`), `match` |
| Validation (`ALAMO_VK_VALIDATION=1`) | **on (`0 errors, 0 warnings`)** | 2,007 | `5.3930 ms` / `12.8060 ms` | `3.9350 ms` / `5.4471 ms` | `4.8458 ms` / `7.6829 ms` / `14.2568 ms` | **0** | **0** | Bit-identical (`d07ee4c34c15f124`), `match` |

---

## 3. Decision C Measurements & Full Report

Reproducible command:

```powershell
python -B -I tools/benchmark/measure_overlap_c.py --phase all --reference "E:/Empire at war Vulkan/build/reference1898/final" --out build/measureC/decision_final --baseline-exe build/baseline_e2231ebd/bin/alamo_game.exe --exe build/bin/alamo_game.exe --clean
```

Raw artifacts retained locally under `build/measureC/decision_final/` (`summary.json`, `plan.json`, `report.md`, `.frames.csv`, `.owner_ticks.csv`, `.events.csv`, `.crc`, `.acmd`, `.log`, `.profile`).

# Decision C Measurement Report (#1925 / Simulation 12)

- **Overall Decision C verdict:** `pass`
- **Correctness matrix:** `True`
- **Primary (`vs_production`):** `pass`
- **Secondary (`vs_serial_inline`):** `pass`
- **Controls (`light` + `gpu_bound`):** `True`

## Protocol & Runtime
- Reference: `E:\Empire at war Vulkan\build\reference1898\final`
- Candidate exe: `E:\Empire at war Vulkan\antigravity\worktrees\measure_full_replay_parallel\build\bin\alamo_game.exe`
- Baseline exe: `E:\Empire at war Vulkan\antigravity\worktrees\measure_full_replay_parallel\build\baseline_e2231ebd\bin\alamo_game.exe`
- Warm-up ticks: `60`
- Attempt cap: `24`

## 1. Correctness Matrix (Vulkan Validation ON, `--crc-every 1`)

| Case | Pass | Owner | Workers | AI Lane | Final CRC | CPU p99 (ms) | Perf Scope | Notes |
| --- | --- | --- | --- | --- | --- | ---: | --- | --- |
| `inline_w0` | PASS | inline | 0 | False | `d07ee4c34c15f124` | 15.149 | excluded (0-worker) | events=360t |
| `corr-dedicated-w0` | PASS | dedicated | 0 | False | `d07ee4c34c15f124` | 6.681 | excluded (0-worker) | events=360t |
| `corr-dedicated-w1` | PASS | dedicated | 1 | False | `d07ee4c34c15f124` | 6.880 | in-scope | events=360t |
| `corr-dedicated-w4` | PASS | dedicated | 4 | False | `d07ee4c34c15f124` | 6.651 | in-scope | events=360t |
| `corr-dedicated-w16` | PASS | dedicated | 16 | False | `d07ee4c34c15f124` | 6.873 | in-scope | events=360t |
| `corr-dedicated-wmax` | PASS | dedicated | None | False | `d07ee4c34c15f124` | 6.727 | in-scope | events=360t |
| `corr-ai-lane-make` | PASS | inline | 0 | True | `7a2a993a6f7d547a` | 15.200 | excluded (0-worker) | - |
| `corr-ai-lane-inline-w0` | PASS | inline | 0 | True | `7a2a993a6f7d547a` | 17.888 | excluded (0-worker) | events=360t |
| `corr-ai-lane-dedicated-w0` | PASS | dedicated | 0 | True | `7a2a993a6f7d547a` | 6.514 | excluded (0-worker) | events=360t |
| `corr-ai-lane-dedicated-w1` | PASS | dedicated | 1 | True | `7a2a993a6f7d547a` | 7.222 | in-scope | events=360t |
| `corr-ai-lane-dedicated-w4` | PASS | dedicated | 4 | True | `7a2a993a6f7d547a` | 6.614 | in-scope | events=360t |
| `corr-ai-lane-dedicated-w16` | PASS | dedicated | 16 | True | `7a2a993a6f7d547a` | 6.758 | in-scope | events=360t |
| `corr-ai-lane-dedicated-wmax` | PASS | dedicated | None | True | `7a2a993a6f7d547a` | 7.544 | in-scope | events=360t |
| `corr-held-tick-local-click` | PASS | dedicated | None | False | `d07ee4c34c15f124` | 6.794 | in-scope | held=50f/149.9u; click_resp=1 lat=0 |
| `corr-present-delay` | PASS | dedicated | None | False | `d07ee4c34c15f124` | 45.874 | in-scope | events=360t |
| `corr-present-stall` | PASS | dedicated | None | False | `d07ee4c34c15f124` | 7.054 | in-scope | events=360t |

## 2. Separate Profiling Runs (`--profile`, Validation OFF)

> Profiling runs are strictly separate from timed runs. Per-stage timings and percentiles are reported individually and must never be summed.

### `inline_production` (`inline` / `shared`, workers=[14, 0])

| Stage (individual, non-additive) | Median (ms) | p99 (ms) | Worst (ms) |
| --- | ---: | ---: | ---: |
| `cpu (wall - wait)` | 3.965 | 11.607 | 14.072 |
| `gpu` | 0.265 | 0.348 | 0.426 |
| `wait` | 0.089 | 0.242 | 9.975 |
| `prepare+draw_build+record` | 0.875 | 1.532 | 2.418 |
| `frame.sim` | 0.001 | 6.894 | 9.188 |
| `frame.post_tick` | 0.000 | 2.411 | 3.343 |
| `frame.capture` | 0.000 | 2.052 | 2.917 |
| `frame.pre_frame` | 0.004 | 0.107 | 0.288 |
| `frame.prepare` | 0.438 | 0.924 | 1.689 |
| `frame.world` | 0.504 | 0.789 | 1.093 |
| `frame.draw_build` | 0.134 | 0.239 | 0.595 |
| `frame.cull` | 0.071 | 0.144 | 0.525 |
| `frame.sort` | 0.010 | 0.019 | 0.141 |
| `frame.fill` | 0.051 | 0.078 | 0.306 |
| `frame.record` | 0.292 | 0.501 | 0.813 |
| `frame.post` | 0.000 | 0.001 | 0.001 |
| `frame.hud_feed` | 0.438 | 0.718 | 1.055 |
| `frame.hud_build` | 0.705 | 1.070 | 2.012 |
| `frame.hud_record` | 0.090 | 0.144 | 0.438 |
| `frame.audio` | 1.485 | 2.099 | 3.673 |
| `tick.jobs.for_wait` | 0.150 | 0.713 | 1.245 |

- **Help during waits (`job slot busy`):** sim thread (slot 0) = `0%` | slots: `0:0%, 1:4%, 2:5%, 3:4%, 4:4%, 5:5%, 6:5%, 7:5%, 8:5%, 9:6%, 10:6%, 11:6%, 12:7%, 13:7%, 14:8%`

| Stream Queue | Queued | Complete | Synchronous | Worker |
| --- | ---: | ---: | ---: | ---: |
| `animation` | 58 | 58 | 0 | 58 |
| `model` | 102 | 102 | 0 | 102 |
| `particle` | 107 | 107 | 0 | 107 |
| `pipeline` | 40 | 40 | 0 | 40 |
| `shader` | 6 | 6 | 0 | 6 |
| `texture` | 1 | 1 | 0 | 1 |
| `warmup` | 5 | 5 | 0 | 5 |

### `dedicated_serial` (`dedicated` / `serial`, workers=[14, 0])

| Stage (individual, non-additive) | Median (ms) | p99 (ms) | Worst (ms) |
| --- | ---: | ---: | ---: |
| `cpu (wall - wait)` | 3.185 | 5.070 | 6.085 |
| `gpu` | 0.211 | 0.338 | 0.416 |
| `wait` | 0.089 | 0.256 | 0.440 |
| `prepare+draw_build+record` | 0.786 | 2.400 | 3.055 |
| `frame.sim` | 0.000 | 0.004 | 0.020 |
| `frame.post_tick` | 0.000 | 0.000 | 0.000 |
| `frame.capture` | 0.000 | 0.000 | 0.000 |
| `frame.pre_frame` | 0.001 | 0.107 | 0.205 |
| `frame.prepare` | 0.431 | 1.913 | 2.201 |
| `frame.world` | 0.421 | 0.668 | 0.913 |
| `frame.draw_build` | 0.141 | 0.233 | 0.501 |
| `frame.cull` | 0.087 | 0.146 | 0.387 |
| `frame.sort` | 0.008 | 0.015 | 0.183 |
| `frame.fill` | 0.046 | 0.081 | 0.349 |
| `frame.record` | 0.200 | 0.393 | 0.733 |
| `frame.post` | 0.000 | 0.001 | 0.001 |
| `frame.hud_feed` | 0.117 | 0.195 | 0.455 |
| `frame.hud_build` | 0.527 | 0.783 | 1.073 |
| `frame.hud_record` | 0.076 | 0.124 | 0.358 |
| `frame.audio` | 1.463 | 2.205 | 2.853 |
| `owner.logic_ms` | 3.024 | 6.103 | 7.447 |
| `owner.capture_ms` | 1.752 | 2.834 | 4.808 |
| `owner.hud_copy_ms` | 0.470 | 0.685 | 1.190 |
| `owner.audio_copy_ms` | 0.104 | 0.191 | 0.321 |
| `owner.notice_copy_ms` | 0.001 | 0.002 | 0.006 |
| `owner.publish_ms` | 0.000 | 0.000 | 0.000 |
| `owner.total_ms` | 4.911 | 8.710 | 10.911 |
| `owner.lateness_ms` | 0.022 | 0.345 | 0.750 |
| `tick.jobs.for_wait` | 0.107 | 0.601 | 1.001 |

- **Help during waits (`job slot busy`):** sim thread (slot 0) = `0%` | slots: `0:0%, 1:6%, 2:6%, 3:6%, 4:6%, 5:6%, 6:6%, 7:6%, 8:7%, 9:7%, 10:8%`

| Stream Queue | Queued | Complete | Synchronous | Worker |
| --- | ---: | ---: | ---: | ---: |
| `animation` | 58 | 58 | 0 | 58 |
| `model` | 101 | 101 | 0 | 101 |
| `particle` | 107 | 107 | 0 | 107 |
| `pipeline` | 37 | 37 | 0 | 37 |
| `shader` | 6 | 6 | 0 | 6 |
| `texture` | 1 | 1 | 0 | 1 |
| `warmup` | 5 | 5 | 0 | 5 |

## 3. Full-Presentation Noise Calibration

- Noise (`median(|A-B|/A)`): **5.0913%** (median A=11.4173 ms, median B=11.0070 ms, attempts=5, invalid=0)

## 4. Paired Comparisons (`space_cpu.abench`, Full Presentation)

### `vs_production` — Verdict: `pass` (stat=`pass`)

- Valid pairs: `10` (attempts: `10/24`, invalid: `0`)
- Median CPU p99: B=`10.4091 ms` -> C=`4.8013 ms` | Saved: `+5.6359 ms` (`+54.03%`)
- 95% Rank CI: `[+52.83%, +56.02%]` / `[+5.3623, +6.2873] ms` (threshold >= `max(10.0%, 5.0913%)`)
- Order/Drift (`ok=True`): BC=`+55.07%`, CB=`+54.03%`, baseline drift=`3.20%`
- Owner budgets (`ok=True`): logic p99=`5.711 ms`, logic worst=`8.264 ms`, total p99=`7.871 ms`, min TPS=`30.29`, deadline misses=`0`, snapshot age p99=`33.062 ms`, retained worst=`806871 B`

| Pair | Order | B p99 (ms) | C p99 (ms) | Saved (ms) | Saved (%) |
| ---: | --- | ---: | ---: | ---: | ---: |
| 1 | BC | 10.6947 | 5.0446 | +5.6501 | +52.83% |
| 2 | CB | 11.2243 | 4.9370 | +6.2873 | +56.02% |
| 3 | BC | 12.2359 | 4.8973 | +7.3386 | +59.98% |
| 4 | CB | 10.2266 | 4.8643 | +5.3623 | +52.43% |
| 5 | BC | 10.3232 | 4.6299 | +5.6933 | +55.15% |
| 6 | CB | 10.3526 | 4.7587 | +5.5939 | +54.03% |
| 7 | BC | 10.0584 | 4.7273 | +5.3311 | +53.00% |
| 8 | CB | 10.4655 | 4.8439 | +5.6216 | +53.72% |
| 9 | BC | 10.5290 | 4.7309 | +5.7981 | +55.07% |
| 10 | CB | 10.1860 | 4.6825 | +5.5035 | +54.03% |

### `vs_serial_inline` — Verdict: `pass` (stat=`pass`)

- Valid pairs: `10` (attempts: `10/24`, invalid: `0`)
- Median CPU p99: B=`10.0329 ms` -> C=`4.6988 ms` | Saved: `+5.3842 ms` (`+53.49%`)
- 95% Rank CI: `[+51.32%, +57.27%]` / `[+5.0885, +6.3066] ms` (threshold >= `max(10.0%, 5.0913%)`)
- Order/Drift (`ok=True`): BC=`+52.41%`, CB=`+53.81%`, baseline drift=`3.61%`
- Owner budgets (`ok=True`): logic p99=`5.605 ms`, logic worst=`7.807 ms`, total p99=`7.705 ms`, min TPS=`30.29`, deadline misses=`0`, snapshot age p99=`33.017 ms`, retained worst=`806871 B`

| Pair | Order | B p99 (ms) | C p99 (ms) | Saved (ms) | Saved (%) |
| ---: | --- | ---: | ---: | ---: | ---: |
| 1 | BC | 9.9238 | 4.6773 | +5.2465 | +52.87% |
| 2 | CB | 10.1907 | 4.6671 | +5.5236 | +54.20% |
| 3 | BC | 9.8609 | 4.6926 | +5.1683 | +52.41% |
| 4 | CB | 10.0580 | 4.6457 | +5.4123 | +53.81% |
| 5 | BC | 9.9157 | 4.8272 | +5.0885 | +51.32% |
| 6 | CB | 10.0079 | 4.6519 | +5.3560 | +53.52% |
| 7 | BC | 9.7926 | 4.7757 | +5.0169 | +51.23% |
| 8 | CB | 10.2817 | 4.7841 | +5.4976 | +53.47% |
| 9 | BC | 11.1408 | 4.7182 | +6.4226 | +57.65% |
| 10 | CB | 11.0116 | 4.7050 | +6.3066 | +57.27% |

## 5. Light & GPU-Bound Controls

| Control | Pass | Baseline Noise (%) | Pairs | B p99 (ms) | C p99 (ms) | Saved (%) | Notes |
| --- | --- | ---: | ---: | ---: | ---: | ---: | --- |
| `light` | PASS | 2.7694% | 5 | 1.4510 | 0.6776 | +51.90% | improved; no regression |
| `gpu_bound` | PASS | 10.4543% | 5 | 1.8564 | 1.1377 | +37.14% | improved; no regression; gpu median 2.843 -> 2.808 ms |

---

## 4. Verification Matrix

| Suite / Preset | Command | Passed | Failed | Skipped / Ignored | Notes |
| --- | --- | ---: | ---: | ---: | --- |
| Release synthetic | `dev.cmd check` | **286** | 0 | 0 | Includes `alamo_exchange_race_tests`, `alamo_game_sim_owner_{exchange,lifecycle,streaming}_tests`, `alamo_lua_{tests,story_tests,save_tests}`, `alamo_game_session_tests`, `alamo_game_host_reads_lint`, `alamo_game_list_flags`, `alamo_core_maintainability_lint`, `alamo_core_doc_refs_lint`, 28 determinism checks, 5 behaviour checks |
| Benchmark harness unit tests | `python -B -I tools/benchmark/test_measure_overlap_c.py -v` | **19** | 0 | 0 | Rank CIs, Decision C state machine (10/20/cap 24), budget/order/drift/memory gates, AI-lane matrix, event-log diff, `job slot busy` parser, report rendering |
| Vulkan GPU | `dev.cmd suite vulkan` | **60** | 0 | 1 | 24 `vulkan` + 36 `retail+vulkan` passed (`0` failures, `0` flaky); 1 skipped (`alamo_render_reference_tests_retail_vulkan` missing optional `extracted/format_examples/EI_ROYALGAURD.gltf`) |
| Retail game-data | `dev.cmd suite retail` | **192** | 2* | 5 | 156 `retail` + 36 `retail+vulkan` passed (`0` engine failures); 4 `retail+traces` skipped (`ALAMO_Q2_TRACES` not set) + 1 `retail+vulkan` skipped (`extracted/format_examples`); *2 missing-prerequisite failures (`alamo_headless_limits_conformance` missing optional `extracted/foc_data_text.zip`, `alamo_headless_mod_golden_remake_space` missing optional Steam Workshop item `1770851727`) |
| Launcher (Rust) | `dev.cmd launcher` + `dev.cmd launcher-test` | **142** | 0 | 5 | 5 ignored (`live_workshop_conflicts`, `live_vulkan_and_steam_record`, `notify_shows_for_real`, `live_local_records`, `live_web_details`) |
| Debug | `dev.cmd test --preset debug` (Milestone C targets) | **11** | 0 | 0 | `alamo_exchange_race_tests`, `alamo_game_sim_owner_{exchange,lifecycle,streaming}_tests`, `alamo_lua_{tests,story_tests,save_tests}`, `alamo_game_{benchmark,audio_host,battle_overlay,tactical_hud_feed}_tests` (including Debug foreign-close and `PlanPrebuild` ownership checks) |
| AddressSanitizer | `dev.cmd test --preset asan` (Milestone C targets) | **11** | 0 | 0 | Same 11 targets passed in 4.16 s with zero sanitizer findings |
| MSVC Static Analysis | `dev.cmd build --preset analyze` (Milestone C targets) | **4** | 0 | 0 | `alamo_exchange_race_tests`, `alamo_game_sim_owner_{exchange,lifecycle}_tests`, `alamo_game` built with `0` new `/analyze` warnings across all touched files |
