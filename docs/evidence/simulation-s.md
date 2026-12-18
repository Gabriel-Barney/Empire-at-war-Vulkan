# Milestone S · Decision S Evidence (#1910 / Simulation 11a)

**Decision S: PASS — Proceed to Milestone B (full threaded gameplay).**

Running the Kuat space battle on a dedicated simulation owner thread (`--bench-sim-owner dedicated --bench-reduced --bench-frame-policy serial`) while overlapping simulation logic, `03`/`04a` battle snapshot capture, and copied HUD extraction with real Vulkan rendering clears every correctness, responsiveness, stability, and performance gate by a wide margin.

---

## 1. Decision S Paired Performance Results

All paired runs executed on the same build from `build/measureS/decision2/runtime/alamo_game.exe`, using the retained Milestone A recording (`E:/Empire at war Vulkan/build/reference1898/final/space_cpu.abench`, save `space_cpu.alsv`, 360 ticks after 60-frame settle and 60-tick warm-up, 300 warmed ticks, Vulkan validation off, `--crc-every 64`). Both sides retain `03`/`04a` immutable battle capture and copied HUD values (`TacticalHudCopy::capture` + `clone_immutable`) while omitting HUD draw, audio, and live interaction (`--bench-reduced`).

### Reduced-Presentation Calibration Noise

Five alternating identical baseline pairs (`inline` + `shared`, `--bench-reduced`):
- Median CPU-frame p99: **A = 5.1168 ms**, **B = 4.9461 ms**
- Pair differences: +4.46%, -0.13%, +5.18%, +1.29%, +5.02%
- **Reduced calibration noise** (`median(|A - B| / A)`): **4.4559%** (range `-0.13%` to `+5.18%`)

### Primary Comparison: Dedicated Owner vs Reduced Production Baseline (Net Benefit)

Baseline **B**: `--bench-reduced --bench-sim-owner inline --bench-frame-policy shared` (14 draw threads, pool particles, background streaming)
Candidate **C**: `--bench-reduced --bench-sim-owner dedicated --bench-frame-policy serial` (dedicated owner thread + 14 sim workers, 1 main-thread draw, inline particles, background streaming)

| Pair | Order | B p99 (ms) | C p99 (ms) | Saved (ms) | Saved (%) |
| ---: | :---: | ---: | ---: | ---: | ---: |
| 1 | BC | 5.3212 | 1.9803 | +3.3409 | +62.78% |
| 2 | CB | 5.6885 | 1.9912 | +3.6973 | +65.00% |
| 3 | BC | 5.2549 | 1.8620 | +3.3929 | +64.57% |
| 4 | CB | 8.0972 | 1.7173 | +6.3799 | +78.79% |
| 5 | BC | 5.6874 | 1.7059 | +3.9815 | +70.01% |
| 6 | CB | 5.3674 | 2.0298 | +3.3376 | +62.18% |
| 7 | BC | 5.2377 | 1.7555 | +3.4822 | +66.48% |
| 8 | CB | 8.2527 | 3.2765 | +4.9762 | +60.30% |
| 9 | BC | 7.5532 | 4.3057 | +3.2475 | +43.00% |
| 10 | CB | 5.3172 | 1.8618 | +3.4554 | +64.99% |

- **Verdict**: **`PASS`** (decided at 10 pairs; lower 95% CI bound `+60.30%` > calibration noise `4.4559%` and > 0 ms)
- **Median CPU-frame p99**: **5.5274 ms -> 1.9211 ms** (saved **+3.4688 ms**, **+64.78%**)
- **95% rank confidence interval**: **+3.3376 to +4.9762 ms** (**+60.30% to +70.01%**)
- **Margin above 10% target**: **+50.30 percentage points**
- **Order & drift check**: `BC` median **+64.57%** vs `CB` median **+64.99%** (difference `0.42` pp); first-half B median **5.6874 ms** (`+65.00%`) vs second-half B median **5.3674 ms** (`+62.18%`). No run-order bias or half-run drift undermines the rank CI.

### Secondary Comparison: Dedicated Owner vs Matched Inline Serial Control (Isolated Overlap)

Baseline **B**: `--bench-reduced --bench-sim-owner inline --bench-frame-policy serial`
Candidate **C**: `--bench-reduced --bench-sim-owner dedicated --bench-frame-policy serial`

| Pair | Order | B p99 (ms) | C p99 (ms) | Saved (ms) | Saved (%) |
| ---: | :---: | ---: | ---: | ---: | ---: |
| 1 | BC | 5.8207 | 1.6193 | +4.2014 | +72.18% |
| 2 | CB | 10.0140 | 2.4582 | +7.5558 | +75.45% |
| 3 | BC | 9.7028 | 3.6485 | +6.0543 | +62.40% |
| 4 | CB | 5.7816 | 1.9276 | +3.8540 | +66.66% |
| 5 | BC | 5.5063 | 1.5946 | +3.9117 | +71.04% |
| 6 | CB | 5.4380 | 1.5786 | +3.8594 | +70.97% |
| 7 | BC | 5.5122 | 1.5908 | +3.9214 | +71.14% |
| 8 | CB | 5.3091 | 1.5132 | +3.7959 | +71.50% |
| 9 | BC | 5.4074 | 1.6485 | +3.7589 | +69.51% |
| 10 | CB | 5.4117 | 1.7291 | +3.6826 | +68.05% |

- **Verdict**: **`PASS`**
- **Median CPU-frame p99**: **5.5092 ms -> 1.6339 ms** (saved **+3.8855 ms**, **+71.01%**)
- **95% rank confidence interval**: **+3.7589 to +6.0543 ms** (**+66.66% to +72.18%**)
- **Order & drift check**: `BC` median **+71.04%** vs `CB` median **+70.97%** (difference `0.07` pp); first-half B median **5.8207 ms** (`+71.04%`) vs second-half B median **5.4117 ms** (`+70.97%`).

---

## 2. Owner-Thread Pacing, Copy Cost, Snapshot Age & View Delivery

Independent per-thread monotonic timestamps (`std::chrono::steady_clock` ns) were recorded on every measured frame (`.frames.csv`: `start_ns`, `pub_completed_ns`) and every owner tick (`.owner_ticks.csv`: `start_ns`, `logic_end_ns`, `capture_end_ns`, `publish_end_ns`), correlated by shared `frame` and `tick` IDs.

| Metric (medians across 10 pairs) | Net Benefit (`vs_production`) | Isolated Overlap (`vs_serial_inline`) |
| --- | ---: | ---: |
| Warmed rendered frames (B / C) | 8088 / 9007 | 8450 / 9129 |
| GPU frame p99 (B / C, ms) | 0.3155 / 0.3061 | 0.3128 / 0.2893 |
| Snapshot age median / p99 on B (ms) | 14.993 / 29.072 | 15.170 / 29.274 |
| Snapshot age median / p99 on C (ms) | 16.609 / 32.975 | 16.612 / 32.890 |
| Repeated views on C (frames drawing unchanged tick) | 8707 | 8829 |
| Skipped views on C (max across all 10 runs) | 0 | 0 |
| Sustained owner tick rate (ticks/s, 33 ms pacing) | 30.29 | 30.29 |
| Owner wake lateness median / p99 / max (ms) | 0.0281 / 0.3439 / 8.0082 | 0.0298 / 0.3476 / 3.5500 |
| Owner logic p99 (ms) | 6.9036 | 6.3148 |
| Owner battle capture p99 (ms) | 0.9509 | 0.7914 |
| Owner HUD copy p99 (ms) | 0.2031 | 0.1713 |
| Owner publish median (ms) | 0.0001 | 0.0001 |
| Owner tick-through-publish p99 (ms) | 7.4003 | 6.7961 |
| Publication copy bytes p99 (snapshot + appearance + HUD) | 439,312 B | 439,312 B |
| Total HUD copy storage over 300 ticks (B / C) | 6,492,888 B / 6,492,888 B | 6,492,888 B / 6,492,888 B |
| Retained immutable HUD copy p99 on C | 194,064 B | 194,064 B |

---

## 3. Correctness Matrix & Held-Tick Camera Responsiveness

Every correctness run used `--crc-every 1`, Vulkan validation ON (`0 errors, 0 warnings`), `presentation_check: match`, `fingerprint: match`, complete stream drain (`0` unexpected synchronous fallbacks for `workers > 0`), byte-identical `.acmd` admitted commands, and byte-identical 361-tick `.crc` (`d07ee4c34c15f124`) against both the Milestone A reference and the inline `0`-worker run:

| Configuration | Owner | Workers | Ticks | Final CRC | CPU p99 (ms) | Status |
| --- | --- | ---: | ---: | --- | ---: | :---: |
| `corr-inline-w0` | inline | 0 | 360 | `d07ee4c34c15f124` | 8.9086 | PASS |
| `corr-dedicated-w0` | dedicated | 0 | 360 | `d07ee4c34c15f124` | 3.7450 | PASS |
| `corr-dedicated-w1` | dedicated | 1 | 360 | `d07ee4c34c15f124` | 3.7124 | PASS |
| `corr-dedicated-w4` | dedicated | 4 | 360 | `d07ee4c34c15f124` | 3.6726 | PASS |
| `corr-dedicated-w16` | dedicated | 16 | 360 | `d07ee4c34c15f124` | 3.9504 | PASS |
| `corr-dedicated-wmax` | dedicated | default | 360 | `d07ee4c34c15f124` | 4.0205 | PASS |
| `corr-held-tick` (tick 80 held 250 ms) | dedicated | default | 360 | `d07ee4c34c15f124` | — | **PASS** (90 frames rendered during hold, camera moved **149.89** world units) |

---

## 4. Environment, Worker Allocation & Driver-Only Scope

- **Hardware & display**: AMD Ryzen 7 7800X3D (8C/16T), AMD Radeon RX 9070 XT, Windows x64, 1280×720 hidden swapchain, `immediate` present mode, uncapped (`frame_cap: 0`), TAA off (`taa: false`), AI lane off.
- **Worker allocation**:
  - Reduced production baseline (`inline` + `shared`): main thread ticks + captures + builds draws across 14 shared workers, pool particle stepping, background streaming workers.
  - Matched inline serial control (`inline` + `serial`): main thread ticks + captures on 14 simulation workers, 1 main-thread draw, inline particle stepping, background streaming workers.
  - Dedicated candidate (`dedicated` + `serial`): dedicated `SimOwner` thread (Win32 `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` 33 ms pacing) ticks + captures on 14 simulation workers; main thread drains bounded publications non-blockingly, interpolates via `render::snapshot_alpha(pub->timing, now_ns)`, draws serially (1 thread, inline particles), background streaming workers.
- **Driver-only differences from shipping live play**:
  - Shipping live play remains inline (`--bench-sim-owner inline` default, `--bench-reduced` off).
  - `--bench-reduced`, `--bench-sim-owner dedicated`, `--bench-hold-tick`, and `--bench-hold-ms` are restricted to `live_space` benchmark scenarios and rejected for normal gameplay, `--profile`, `--bench-frame-policy shared`, or `--bench-make`.
  - Both reduced sides omit HUD draw, audio, and live player input while executing identical `03`/`04a` battle capture and `TacticalHudCopy` (`6,492,888` B over 300 ticks); fixtures that leave the battle or trigger unsupported gameplay feedback (battle prompts, story pauses/dialogs/popups, cinematics, movies, retry boxes) fail cleanly.

---

## 5. Verification Matrix (Branch `prove_overlap_replay`)

- Raw Decision S artifacts retained locally under `build/measureS/decision2/` (`summary.json`, `.frames.csv`, `.owner_ticks.csv`, `.crc`, `.acmd`, `.log`).
- Reproducible command:
  ```powershell
  python -B -I tools/benchmark/measure_overlap_s.py --reference "E:/Empire at war Vulkan/build/reference1898/final" --out build/measureS/decision2
  ```
- **Release (`dev.cmd check`)**: **284/284 synthetic tests passed** (0 failed, 0 skipped, 0 flaky), including `alamo_objects_tag_ledger_lint`, `alamo_core_maintainability_lint`, `alamo_game_host_reads_lint`, `alamo_game_list_flags`, `alamo_lua_tests`, `alamo_lua_story_tests`, `alamo_game_session_tests`, `alamo_render_sim_tests`, `alamo_game_tactical_hud_feed_tests`, and all three `alamo_game_sim_owner_*` suites.
- **Command Center (`dev.cmd launcher` & `dev.cmd launcher-test`)**: release build staged `build\bin\command-center.exe`; **142 passed, 0 failed** (5 ignored).
- **Vulkan & Retail targeted suites**: `alamo_render_sim_tests`, `alamo_render_sim_tests_vulkan`, `alamo_render_sim_tests_retail_vulkan`, `alamo_render_sim_headless_check`, `alamo_render_sim_anim_crc_check`, `alamo_render_sim_particles_check` (**6/6 passed**, 0 Vulkan validation errors/warnings) and `alamo_game_session_tests_retail` (**passed**).
- **Debug (`--preset debug`)**: `alamo_lua_tests` (including Debug foreign-close child-process assertion), `alamo_render_sim_tests`, `alamo_game_sim_owner_lifecycle_tests`, `alamo_game_sim_owner_streaming_tests`, and `alamo_game_sim_owner_exchange_tests` all **passed**.
- **AddressSanitizer (`--preset asan`)**: `alamo_render_sim_tests`, `alamo_game_sim_owner_lifecycle_tests`, `alamo_game_sim_owner_streaming_tests`, and `alamo_game_sim_owner_exchange_tests` all **passed** with zero sanitizer findings.
- **MSVC static analysis (`--preset analyze`)**: `alamo_game` and all three `alamo_game_sim_owner_*` test targets built cleanly with **zero new `/analyze` warnings** across all touched files.
