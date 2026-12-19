# Milestone E · Expand Coverage and Separate Default Decisions (#1897 E / #1934–#1939)

**Decision E (2026-12-18):**
- **Space skirmishes:** **Qualified opt-in** (`--sim-thread dedicated`), default remains **`inline`**.
- **Land skirmishes:** **Qualified opt-in** (`--sim-thread dedicated`), default remains **`inline`**.
- **Galactic campaigns:** **Qualified opt-in** (`--sim-thread dedicated`), default remains **`inline`**.

All six Milestone E work packages (`#1934`–`#1939`, `roadmap:SIMTE`) are implemented and verified. Each mode's default was evaluated independently against every Revision 5 release gate (`#1939`). Dedicated execution remains opt-in across all three modes because two mandatory promotion gates remain open on this single 8-core test host: (1) multi-CPU evidence from both a **4–6 core CPU** and a **hybrid or higher-core CPU** before broad rollout, and (2) fixed-60 Hz **authoritative live-order `input_to_display_ms`** sweeps (distinct from replay `publish_to_display_ms` / `present_to_display_ms`). Inline execution (`--sim-thread inline`) remains the default and verified fallback for all unsupported modes and regressions without transferring a running session.

---

## 1. Deliverable Matrix

| Ticket | Package | PR / Merge SHA | Verification |
| --- | --- | --- | --- |
| `#1934` | **Simulation 17 · Qualify opt-in land skirmishes** | PR #2025 (`8a8200791193`) | Land snapshot, terrain repaint (`TERRAIN_TEXTURE_MODIFICATION`), passability/radar, surface tints, ability/shield pulses, setup-phase drag over published FOW, infantry squads, strikes, reinforcement drops, `live_land 1`, interactive `LiveSessionHost` skirmishes; **290/290** synthetic + **60/60** Vulkan (`1` skipped optional glTF); FoC land 10-pair `+39.42%` (`95%` rank CI `[+38.44%, +40.13%]`) & unmodified Thrawn's Revenge `1125571106` land `+49.88%` |
| `#1935` | **Simulation 18a · Present galactic map and panels from copied data inline** | PR #2013 (`b2ce2ec21ac3`) | Deterministic inline `CampaignPacingTrace` (scripted-clock pause/fast-forward/capped/uncapped/minimized/restored proving only polled frames arm next delay); 8-panel `GalacticPanelSnapshot` (`alamo_render_galactic_panels`); `GalacticHudFeed` & all 5 providers moved off live `GalacticSim*` (`14` allowlist keys / `15` legacy sites removed, `149 -> 135`); mutation & destruction tests across all 9 panel surfaces; **289/289** synthetic |
| `#1936` | **Simulation 18b · Route galactic orders and dialogs through admission inline** | PR #2026 (`d77cc5703073`) | `CommandAdmissionQueue` `expected_owner` / `AdmissionRefusal::OwnerChanged`, `actor_ref` + `target_ref` pair validation, special-dialog & battle-choice guards, `galactic_admission.{hpp,cpp}` copied-data previews/consolidation, `GameAudioHost::respond` copied galactic voices (0 replays on ack/refusal/stale), unified `SelectionReconciler`; allowlist shrunk `135 -> 131` (the #2032 dedicated follow-ups later left `123` sites across 17 files in `tools/lint/host_reads_allowlist.txt`); bit-identical `.acmd` & `effect_tick` in `alamo_commands_tests`; **289/289** synthetic |
| `#1937` | **Simulation 19a · Opt-in campaign battle and return to galaxy** | PR #2012 (`0092030ebb20`), PR #2027 (`a2958e2934a1`), PR #2029 (`577692aae558`) | Monotonic `GameSession::active_mode_instance()` (`2 -> 3 -> 4 -> 5 -> 6`), bounded generation+mode-tagged `CampaignPollChannel` wired into `SimOwner` (100% tick-for-tick parity vs 18a `CampaignPollSchedule`, immediate zero-frame control/save/cancel), single-`SimOwner` galaxy ↔ prompt ↔ auto-resolve / space / land ↔ galaxy lifecycle with `[AutoSave]`, `discontinuity`, stream drain, and 5-checkpoint transition save/continue parity (`alamo_game_campaign_lifecycle_tests`); **291/291** synthetic + **60/60** Vulkan |
| `#1938` | **Simulation 19b · Scripted campaign transitions and campaign end** | PR #2027 (`a2958e2934a1`), PR #2029 (`577692aae558`) | `LiveCampaignEndSnapshot` & `LOAD_CAMPAIGN` clean teardown; 9 deterministic campaign transition save/continue fixtures in `alamo_sim_save_continue` (0/1/4 workers: vote auto-resolve, space/land fight, linked P13, scripted waits, corruption, tactical story, victory/defeat); `alamo_game_story_present_tests` (3,647 checks, delayed presentation, OOB cancel `0 ms`, `8` stale callbacks rejected); retail Base FoC Underworld (`5/5` VMs, `0` leaked) + unmodified Thrawn's Revenge `1125571106` (`13/13` VMs, `0` leaked) verified in `alamo_lua_story_tests_retail` |
| `#1939` | **Simulation 20 · Separate default decision per supported mode** | PR #2012 (`0092030ebb20`) + this decision | `tools/benchmark/measure_latency_e.py` (`9/9` unit tests), idle-machine Space & Land 60 Hz / uncapped `VK_KHR_present_wait2` telemetry + `lateness_ms`, 10-pair Land full-presentation rank-CI run, explicit fallback & launcher verification, and independent mode verdicts recorded here and in `docs/DECISIONS.md` |

---

## 2. Build, Hardware & Data Fingerprints

- **Hardware (single test host):** AMD Ryzen 7 7800X3D (8 cores / 16 logical threads, uniform P-core topology), AMD Radeon RX 9070 XT (`VK_KHR_present_id2 = 1`, `VK_KHR_present_wait2 = 1`), Windows x64, MSVC 14.51.36231, Windows SDK 10.0.28000.0.
- **Measured executable (`build\bin\alamo_game.exe`, Release `/W4 /WX`, verified tree `e601d142` / PR #2029 `594f2c57`):**
  - SHA-256: `74020CD03DEF1DDD3A6029A489D4149DAB9AB9016E0A6910937962D7D8445E88`
- **Base FoC data (`ALAMO_FOC_DATA`, `ALAMO_EAW_DATA`):** `3,345` object types, `8` factions, `33` campaigns.
  - **`space_cpu.abench` (`_MP_SPACE_KUAT`, 96 ships/slot, ticks 1601–1961):** save `bc9d8df9d6886f98` (599,136 B), orders `83e02e84493c26c5` (588 B), fingerprint `d793e9065ac2a36b`, `final_crc = d07ee4c34c15f124`.
  - **`land_cpu.abench` (`_MP_LAND_UTAPAU`, forces x3, ticks 301–661):** save `cb1dccc9af75b845` (366,832 B), orders `78d9fa93474b6ddd` (644 B), fingerprint `83dec7a36a125c6e`, `final_crc = 32bc2623c872b5c2`.
- **Unmodified Thrawn's Revenge (`1125571106`):**
  - Land skirmish (`_MP_LAND_AMBUSH_AT_MOS_EISLEY`, forces x1, 180 ticks): `final_crc = 34a0a85a154b3352`.
  - Campaign story fixtures: `Conquests\Historical\9_ABY_ThrawnCampaign` and `10_ABY_OperationShadowHand`.
- **Raw local traces (retained under `build/artifacts/`, excluded from git):**
  - `build/artifacts/sim_e_space_latency/` (`latency_report.json`, `latency_report.md`, `.present_latency.csv`, `.owner_ticks.csv`, `.crc`)
  - `build/artifacts/sim_e_land_10pairs/` (`summary.json`, per-pair `.json`, `.acmd`, `.events.csv`, `.present_latency.csv`, `.owner_ticks.csv`)
  - `build/artifacts/sim_e_land_latency/` (`latency_report.json`, `latency_report.md`, `.present_latency.csv`, `.owner_ticks.csv`, `.crc`)

---

## 3. Separate Release Gate Matrix (#1939)

| Release Gate (Rev 5) | Space | Land | Campaign |
| --- | --- | --- | --- |
| **Prerequisite ticket closed** | **PASS** (`#1933`, plus interactive `LiveSessionHost` cutover in `#1934`) | **PASS** (`#1934`) | **PASS** (`#1935`–`#1938`) |
| **Identical gameplay & save continuity** | **PASS** (16/16 matrix in `docs/evidence/simulation-c.md`, `d07ee4c34c15f124`, `alamo_game_live_skirmish_lifecycle_tests`) | **PASS** (`32bc2623c872b5c2` FoC 360/360 digests, `34a0a85a154b3352` TR 180/180 digests, `test_land_skirmish_lifecycle_and_parity_1934`) | **PASS** (9 save/continue transition fixtures at 0/1/4 workers, 5-checkpoint `alamo_game_campaign_lifecycle_tests`, FoC & TR retail traces) |
| **>= 10% CPU-frame p99 above noise (full presentation)** | **PASS** (`+54.03%`, 95% CI `[+52.83%, +56.02%]`, noise `5.09%`, light & GPU-bound controls PASS — `docs/evidence/simulation-c.md`) | **PARTIAL** (10-pair `+39.42%`, 95% CI `[+38.44%, +40.13%]`, order & drift clean; 5-pair noise calibration & light/GPU-bound control pairs still owed before default flip) | **OPEN** (campaign pacing is frame-poll coupled per 18a/19a; no 10-pair full-presentation galactic benchmark demonstrating >= 10% gain) |
| **Tick logic (< 16.7 ms p99, <= 33.3 ms worst) & publication (<= 33.3 ms, 30 TPS)** | **PASS** (`logic p99 = 5.42–5.61 ms`, `total p99 = 7.51–7.71 ms`, `30.29 TPS`, `0` misses) | **PASS** (`logic p99 = 5.51–6.62 ms`, `worst = 7.23–8.49 ms`, `total p99 = 7.18–8.45 ms`, `30.29 TPS`, `0` misses) | **PASS (synthetic)** (100% tick-for-tick poll parity with 18a inline `CampaignPollSchedule`, bounded queue, 0 catch-up ticks) |
| **Owner start lateness (`lateness_ms` p99 < 2.0 ms)** | **PASS** (loaded p50 `0.045 ms`, p95 `0.257 ms`, **p99 `0.353 ms`**, worst `0.569 ms`, `0` over gate) | **PASS** (loaded p50 `0.000 ms`, p95 `0.244 ms`, **p99 `0.258 ms`**, worst `0.297 ms`, `0` over gate; slow stress p99 `0.295 ms`) | **N/A for galaxy** (frame-poll driven); inherits Space/Land tactical budgets in battle |
| **Local feedback (input-frame response)** | **PASS** (`docs/evidence/simulation-c.md`: held-tick 50 frames / 149.9u camera, `input_frame_response=1`, `latency_frames=0`) | **PASS** (`test_present_latency.cpp` & `test_tactical_targeting.cpp`: local setup-drag/strike/reinforce previews & immediate voice/flash) | **PASS** (`test_galactic_hud_feed.cpp` & `test_galactic_pick.cpp`: copied drag routes & local voices, 0 voice replays on ack/refusal/stale) |
| **Authoritative 60 Hz displayed latency (`input_to_display_ms` delta <= 16.7 ms)** | **OPEN (retained failing gate)** — `VK_KHR_present_wait2 = true` `publish_to_display_ms` delta is `+2.038 ms` p50 / `-9.889 ms` p99 (`present_to_display` `-2.009` / `-4.814 ms`, `0` dropped/missing on dedicated), **but replay has `0` live `RequestId` orders** (`measure_latency_e.py` rightly reports `FAIL`) | **OPEN (retained failing gate)** — `VK_KHR_present_wait2 = true` `publish_to_display_ms` delta is `+1.317 ms` p50 / `-19.603 ms` p99 (`present_to_display` `-1.501` / `-3.637 ms`, `0` dropped/missing on dedicated), **but replay has `0` live `RequestId` orders** (`measure_latency_e.py` rightly reports `FAIL`) | **OPEN** (no live galactic 60 Hz `input_to_display_ms` sweep yet) |
| **Streaming, freshness, memory & clean teardown** | **PASS** (`0` sync fallbacks, generation retirement, `806 KB` retained worst, `0` leaked Lua VMs) | **PASS** (`1.40 MiB` retained worst FoC / `744 KiB` TR, `max_queue_depth = 1–2`, `0` live-read violations, `0` leaked Lua VMs) | **PASS** (`0` leaked Lua VMs across synthetic, FoC `5/5`, and TR `13/13`; OOB cancel `0 ms`) |
| **Multi-CPU hardware gate (4–6 core CPU AND hybrid / higher-core CPU)** | **OPEN (hardware-blocked)** — measured only on 8-core AMD Ryzen 7 7800X3D | **OPEN (hardware-blocked)** — measured only on 8-core AMD Ryzen 7 7800X3D | **OPEN (hardware-blocked)** — measured only on 8-core AMD Ryzen 7 7800X3D |
| **Mode Verdict** | **Stay opt-in (`--sim-thread dedicated`), default `inline`** | **Stay opt-in (`--sim-thread dedicated`), default `inline`** | **Stay opt-in (`--sim-thread dedicated`), default `inline`** |

---

## 4. Land 10-Pair Full-Presentation Results (`land_cpu.abench`, `_MP_LAND_UTAPAU`)

Reproducible command:

```powershell
python -I tools/benchmark/measure_overlap_land.py --exe build/bin/alamo_game.exe --recipe tools/benchmark/land_cpu.abench --out build/artifacts/sim_e_land_10pairs --pairs 10 --hidden
```

- **Correctness:** `crc_match = true`, `acmd_match = true`, `final_crc = 32bc2623c872b5c2`, `360/360` matched-tick event/view/HUD/audio/notice digests (`0` mismatches), `0` live-read violations.
- **Median CPU-frame p99:** inline **`8.0197 ms`** -> dedicated **`4.9056 ms`** | Saved: **`+3.1547 ms` (`+39.42%`)**
- **95% Rank CI (order stats 2 & 9 of 10):** **`[+38.44%, +40.13%]`** / **`[+3.0593, +3.3083] ms`**
- **Order & drift balance:** `inline->dedicated` median `+39.76%` vs `dedicated->inline` median `+38.55%`; 1st half inline median `8.1275 ms` vs 2nd half `7.9981 ms` (`1.59%` drift).
- **Slow-presentation stress (`--bench-present-delay-ms 20`):** `crc_match = true`, `acmd_match = true`, `360/360` matched frames, sustained **`30.293 TPS`**, owner `logic_ms` p99 `5.514 ms` / worst `7.232 ms`, `total_ms` p99 `7.178 ms`, `lateness_ms` p99 `0.295 ms`, `max_retained_bytes = 1,466,500 B` (`1.40 MiB`), `max_queue_depth = 1`.

| Pair | Order | Inline CPU p99 (ms) | Dedicated CPU p99 (ms) | Saved (ms) | Saved (%) |
| ---: | --- | ---: | ---: | ---: | ---: |
| 1 | `inline->dedicated` | 8.4383 | 4.9685 | +3.4698 | +41.12% |
| 2 | `dedicated->inline` | 8.3029 | 4.9946 | +3.3083 | +39.85% |
| 3 | `inline->dedicated` | 8.1275 | 4.8962 | +3.2313 | +39.76% |
| 4 | `dedicated->inline` | 7.9893 | 4.9111 | +3.0782 | +38.53% |
| 5 | `inline->dedicated` | 7.8674 | 4.7927 | +3.0747 | +39.08% |
| 6 | `dedicated->inline` | 7.9594 | 4.9001 | +3.0593 | +38.44% |
| 7 | `inline->dedicated` | 7.8682 | 4.9148 | +2.9534 | +37.54% |
| 8 | `dedicated->inline` | 8.0554 | 4.8356 | +3.2198 | +39.97% |
| 9 | `inline->dedicated` | 7.9981 | 4.7888 | +3.2093 | +40.13% |
| 10 | `dedicated->inline` | 8.0413 | 4.9412 | +3.1001 | +38.55% |

- **Unmodified Thrawn's Revenge `1125571106` Land (`_MP_LAND_AMBUSH_AT_MOS_EISLEY`, 180 ticks, 2 pairs):** inline `6.230 ms` -> dedicated `2.927 ms` (`+49.88%`), `final_crc = 34a0a85a154b3352`, `180/180` matched digests, slow-stress (`20 ms`) `30.292 TPS`, `logic_ms` p99 `4.173 ms`, `lateness_ms` p99 `0.274 ms`, `744 KiB` retained worst.

---

## 5. Fixed-60 Hz & Uncapped `VK_KHR_present_wait2` Telemetry & Retained Failing Gate

Reproducible commands:

```powershell
python -I tools/benchmark/measure_latency_e.py --out build/artifacts/sim_e_space_latency --binary build/bin/alamo_game.exe --game "$env:ALAMO_FOC_DATA" --scene build/artifacts/sim_e_space_latency/scenario/space_cpu.abench --pairs 2 --frame-caps 60,0 --probe-local-click 80
python -I tools/benchmark/measure_latency_e.py --out build/artifacts/sim_e_land_latency --binary build/bin/alamo_game.exe --game "$env:ALAMO_FOC_DATA" --scene build/artifacts/sim_e_land_10pairs/scenario/land_cpu.abench --pairs 2 --frame-caps 60,0
```

| Mode | Regime | Metric | Inline p50 / p95 / p99 (ms) | Dedicated p50 / p95 / p99 (ms) | Delta (ms) | Dedicated Frames (completed / missing / dropped) | Phase Bins |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Space | `fixed_60hz` | `publish_to_display` | `30.529 / 50.450 / 128.076` | `32.568 / 50.043 / 118.187` | `+2.038 / -0.407 / -9.889` | `7167 / 0 / 0` (`present_wait2=true`) | `4/4` |
| Space | `fixed_60hz` | `present_to_display` | `16.200 / 22.802 / 24.623` | `14.191 / 18.446 / 19.809` | `-2.009 / -4.355 / -4.814` | `7167 / 0 / 0` | `4/4` |
| Space | `uncapped` | `publish_to_display` | `30.409 / 50.824 / 136.022` | `32.854 / 50.370 / 122.913` | `+2.445 / -0.454 / -13.109` | `7048 / 0 / 0` | `4/4` |
| Space | `uncapped` | `present_to_display` | `16.386 / 23.039 / 25.080` | `14.308 / 18.792 / 20.360` | `-2.078 / -4.247 / -4.720` | `7048 / 0 / 0` | `4/4` |
| Land | `fixed_60hz` | `publish_to_display` | `30.997 / 51.184 / 131.658` | `32.314 / 50.405 / 112.055` | `+1.317 / -0.780 / -19.603` | `8257 / 0 / 0` (`present_wait2=true`) | `4/4` |
| Land | `fixed_60hz` | `present_to_display` | `14.236 / 21.025 / 22.913` | `12.736 / 17.666 / 19.275` | `-1.501 / -3.359 / -3.637` | `8257 / 0 / 0` | `4/4` |
| Land | `uncapped` | `publish_to_display` | `30.511 / 50.312 / 127.401` | `32.474 / 50.068 / 115.245` | `+1.963 / -0.244 / -12.157` | `8254 / 0 / 0` | `4/4` |
| Land | `uncapped` | `present_to_display` | `13.741 / 20.222 / 22.298` | `12.779 / 17.523 / 19.120` | `-0.962 / -2.699 / -3.178` | `8254 / 0 / 0` | `4/4` |

**Retained failing trace (`measure_latency_e.py` exit 1):** Both Space and Land replay scenarios recorded `0` live `RequestId` rows (`fixed_60hz: insufficient input_to_display request samples (baseline=0, candidate=0, required>=1)`), and inline baseline had `5–6` missing display completions at teardown (`candidate=0`). Per Revision 5, replay `publish_to_display_ms` cannot close the live authoritative `input_to_display_ms` gate; the harness failure is retained intact until live player-order phase sweeps run.

---

## 6. Campaign Transition & Teardown Traces (#1938)

- **Retail Base FoC Underworld (`alamo_lua_story_tests_retail`, `ALAMO_FOC_DATA`):**
  `notices=73 cmds=3 crcs=3 saves=3 stale_gen=2 stale_mode=2 dup=1 cancel=1 vms=5/5(leaked=0)` across modes `2 -> 3 -> 4` with save/reload before tactical, mid-tactical, and after return + out-of-band cancel.
- **Retail Unmodified Thrawn's Revenge `1125571106` (`alamo_lua_story_tests_retail`, `9_ABY_ThrawnCampaign` + `10_ABY_OperationShadowHand`):**
  `notices=47 cmds=5 crcs=5 saves=3 stale_gen=1 stale_mode=4 dup=1 cancel=1 vms=13/13(leaked=0)` across modes `2 -> 3 -> 4 -> 5 -> 6` with multi-VM plot loading, save/reload parity, OOB cancel, and stale-callback rejection.
- **Synthetic `SimOwner` + `CampaignPollChannel` + `MediaGateFence` + `StoryFeedbackRouter` (`alamo_game_story_present_tests`, 3,647/3,647 checks):**
  `linked:gen1:mode=2->3->4:last_battle_skipped_dialog=1`, `waits:gen1:oob_cancel_ms=0:dangling_gates=0`, `multi:modes=2->3->4->5->6:stale_rejected=8:victory=(emp=-1,uw=1):vms_leaked=0`.

---

## 7. Inline Selection & Fallback Verification

1. **Explicit `--sim-thread inline`:**
   `sim_thread: requested=inline effective=inline fallback_reason=default_inline simulation=14 render=0 background=0 present_id2=1 present_wait2=1`, `final CRC d07ee4c34c15f124` (`rc=0`).
2. **Unsupported smoke run under `--sim-thread dedicated` (no session migration; decided before session start):**
   `sim_thread: requested=dedicated effective=inline fallback_reason=smoke_inline`, `smoke skirmish: 86 / 86 steps, 1773 frames, 2 battles`, `alamo_game smoke skirmish: OK` (`rc=0`).
3. **Invalid combination `--sim-thread dedicated --benchmark fixed`:**
   `sim_thread: --sim-thread dedicated cannot be combined with --benchmark fixed` (`rc=2`).
4. **Command Center launcher flag contract (`dev.cmd launcher-test`):** **143 passed, 0 failed, 5 ignored**.
5. **Automated fallback & teardown tests retained:** `alamo_game_live_skirmish_lifecycle_tests`, `alamo_game_campaign_lifecycle_tests`, `alamo_game_sim_owner_lifecycle_tests`, `alamo_game_present_latency_tests`, `alamo_game_list_flags`.
