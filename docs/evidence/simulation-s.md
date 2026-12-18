# Decision S for #1897

**Pass at ten pairs.** In the reduced-presentation Kuat space replay, moving simulation and capture onto the dedicated `SimOwner` thread achieved a median paired CPU-frame p99 saving of **+3.2969 ms (+65.21%)** against reduced-presentation production scheduling (`5.9246 ms` -> `2.1116 ms`). The distribution-free 95% rank confidence interval (observations 2 and 9 of 10) was **+2.6409–+4.4979 ms (+38.62%–+71.50%)**, clearing both the calibrated reduced-presentation noise (**1.1669%**) and the 10% target (margin to 10%: **+28.62 percentage points**). Against the matched inline serial-preparation control (isolating overlap itself), the dedicated owner saved a median **+3.5521 ms (+71.86%)**, rank CI **+3.4891–+3.6819 ms (+69.71%–+73.30%)**.

This establishes feasibility only (Milestone S omits HUD drawing and audio playback while retaining `TacticalHudCopy`, immutable story text, and `#1905`/`#1906` `BattleCapture` + `PublishedAppearance` costs on every side). Even against Decision A's full-presentation baseline (`8.7050 ms`), saving **3.2969 ms** corresponds to **~37.9%**, tracking Decision A's projected `+3.2089 ms (37.16%)` closely. Shipping live play remains inline until Milestones B, C and D complete.

## Paired results: Dedicated vs Reduced Production Baseline (net benefit)

CPU-frame p99 in milliseconds over warmed ticks `1662–1961` (`wall - wait`, `validation off`, `--crc-every 64`). `B` is reduced-presentation production scheduling (`--bench-reduced --bench-sim-owner inline --bench-frame-policy shared`). `C` is the dedicated simulation owner (`--bench-reduced --bench-sim-owner dedicated --bench-frame-policy serial`). Both sides retain `TacticalHudCopy` capture and `#1905`/`#1906` `BattleCapture` + `PublishedAppearance`.

| Pair | Order | B p99 (ms) | C p99 (ms) | Saved (ms) | Saved (%) |
| ---: | :---: | ---: | ---: | ---: | ---: |
| 1 | BC | 6.7976 | 2.5373 | +4.2603 | +62.67% |
| 2 | CB | 7.1374 | 1.6858 | +5.4516 | +76.38% |
| 3 | BC | 7.1233 | 2.6254 | +4.4979 | +63.14% |
| 4 | CB | 6.7369 | 3.3765 | +3.3604 | +49.88% |
| 5 | BC | 6.8383 | 4.1974 | +2.6409 | +38.62% |
| 6 | CB | 5.1124 | 3.1712 | +1.9412 | +37.97% |
| 7 | BC | 4.6635 | 1.3293 | +3.3342 | +71.50% |
| 8 | CB | 4.5803 | 1.3206 | +3.2597 | +71.17% |
| 9 | BC | 4.5717 | 1.4964 | +3.0753 | +67.27% |
| 10 | CB | 4.5254 | 1.4146 | +3.1108 | +68.74% |
| **Median** | | **5.9246** | **2.1116** | **+3.2969** | **+65.21%** |

- **Rank CI (obs 2 & 9)**: `+2.6409–+4.4979 ms` (`+38.62%–+71.50%`); range `+1.9412–+5.4516 ms` (`+37.97%–+76.38%`).
- **Warmed frames retained**: B = `77,392`, C = `85,605` (zero dropped pairs, zero excluded frames).
- **Median CPU / GPU / wait**: B = `1.0617` / `0.2555` / `0.0871 ms`; C = `0.9261` / `0.1987` / `0.0756 ms`.

## Paired results: Dedicated vs Matched Inline Serial Control (isolated overlap)

`B` uses the same split-pool serial frame preparation policy as `C` (`--bench-frame-policy serial`), isolating true overlap from worker-policy differences.

| Pair | Order | B serial inline p99 (ms) | C dedicated p99 (ms) | Saved (ms) | Saved (%) |
| ---: | :---: | ---: | ---: | ---: | ---: |
| 1 | BC | 4.8642 | 1.3536 | +3.5106 | +72.17% |
| 2 | CB | 4.8699 | 1.3617 | +3.5082 | +72.04% |
| 3 | BC | 4.8746 | 1.3855 | +3.4891 | +71.58% |
| 4 | CB | 4.8436 | 1.3717 | +3.4719 | +71.68% |
| 5 | BC | 4.9225 | 1.3142 | +3.6083 | +73.30% |
| 6 | CB | 5.0230 | 1.4948 | +3.5282 | +70.24% |
| 7 | BC | 4.9897 | 1.3746 | +3.6151 | +72.45% |
| 8 | CB | 5.5601 | 1.4355 | +4.1246 | +74.18% |
| 9 | BC | 5.3031 | 1.6212 | +3.6819 | +69.43% |
| 10 | CB | 5.1294 | 1.5535 | +3.5759 | +69.71% |
| **Median** | | **4.9561** | **1.3800** | **+3.5521** | **+71.86%** |

- **Rank CI (obs 2 & 9)**: `+3.4891–+3.6819 ms` (`+69.71%–+73.30%`); range `+3.4719–+4.1246 ms` (`+69.43%–+74.18%`).

## Owner thread timing, pacing and memory (net comparison C runs)

Independent per-thread monotonic timestamps from `.owner_ticks.csv` (shared tick profiler disabled and verified off).

| Owner scope | Median (ms) | p99 (ms) | Worst across 10 runs (ms) |
| --- | ---: | ---: | ---: |
| Owner logic | 3.2229 | 7.3740 | 23.2556 |
| Owner capture (total incl. HUD copy) | 0.4360 | 1.1181 | 3.9675 |
| Owner HUD copy (`TacticalHudCopy`) | 0.0892 | 0.2632 | 1.2347 |
| Owner publish (lock + bounded push) | 0.0002 | 0.0005 | 0.0102 |
| Owner tick through publication | 3.6879 | 8.0542 | 25.3805 |
| Owner wake lateness | 0.0447 | 0.3020 | 1.7682 |

- **Sustained simulation rate**: `30.29` ticks/s (target 30.0 ticks/s; p99 7.3740 ms logic / 8.0542 ms through publication, well below 16.7 ms, zero ticks above 33.3 ms).
- **Publication size (`PublishedSnapshot` + `PublishedAppearance` + `TacticalHudCopy`)**: median `397,960` bytes/tick, p99 `439,312` bytes/tick.
- **Copied HUD storage**: median `6,492,888` bytes requested over 300 warmed ticks (baseline inline B: `6,492,888` bytes; HUD copy median/p99 on B: `0.0870` / `0.1517 ms`), p99 retained immutable HUD copy `194,064` bytes.

## Reduced-presentation noise calibration (5 identical pairs)

Alternating identical reduced-presentation production baseline runs (`AB, BA, AB, BA, AB`, `validation off`): median A = `4.7377 ms`, median B = `4.6112 ms`, median absolute within-pair difference = **1.1669%** (signed range `-1.1754` to `+0.1265 ms`, `-21.57%` to `+2.67%`).

## Correctness matrix and held-tick camera responsiveness

All correctness runs enabled Vulkan validation (`ALAMO_VK_VALIDATION=1`, `0 errors, 0 warnings`), `--crc-every 1` (all 361 ticks `1601–1961`), inline presentation-on/off replay check (`presentation_check: match`), scenario fingerprint check (`fingerprint: match`), and byte-identical admitted command logs (`.acmd`) and per-tick CRC logs compared against the inline zero-worker reference (`corr-inline-w0`, final CRC `d07ee4c34c15f124`).

| Run | Owner | Policy | Workers | Ticks | Final CRC | Validation | `.acmd` & 361-tick `.crc` |
| --- | --- | --- | ---: | ---: | --- | --- | --- |
| `inline_w0` | `inline` | `serial` | 0 | 360 | `d07ee4c34c15f124` | on (0 err / 0 warn) | byte-identical |
| `corr-dedicated-w0` | `dedicated` | `serial` | 0 | 360 | `d07ee4c34c15f124` | on (0 err / 0 warn) | byte-identical |
| `corr-dedicated-w1` | `dedicated` | `serial` | 1 | 360 | `d07ee4c34c15f124` | on (0 err / 0 warn) | byte-identical |
| `corr-dedicated-w4` | `dedicated` | `serial` | 4 | 360 | `d07ee4c34c15f124` | on (0 err / 0 warn) | byte-identical |
| `corr-dedicated-w16` | `dedicated` | `serial` | 16 | 360 | `d07ee4c34c15f124` | on (0 err / 0 warn) | byte-identical |
| `corr-dedicated-wmax` | `dedicated` | `serial` | auto (max) | 360 | `d07ee4c34c15f124` | on (0 err / 0 warn) | byte-identical |
| `corr-held-tick` | `dedicated` | `serial` | auto (max) | 360 | `d07ee4c34c15f124` | on (0 err / 0 warn) | byte-identical |

**Held-tick camera responsiveness (`corr-held-tick`)**: Deliberately holding tick `80` on the simulation owner for `250 ms` rendered **94 frames** on the main thread during the hold while advancing the camera **154.21 world units**, then completed with byte-identical admitted commands and all 361 per-tick CRCs matching `corr-inline-w0`.

## Recorded configuration and hashes

- Measured on 2026-12-18 from branch `prove_overlap_replay` (base commit `d719e09dcb4906e4772c91f500dedb92273881f3`).
- Retained Milestone A reference: `E:\Empire at war Vulkan\build\reference1898\final` (data SHA-256 verified before pairing).
- Frozen runtime binary `alamo_game.exe` SHA-256: `8e864426e2ae4e26d46c52f4f8e8b2850109ae28ed4ce4061c7cd547b74ce7b3`.
- Raw traces, logs, `.frames.csv`, `.owner_ticks.csv`, `.crc`, `.acmd` and `summary.json` kept locally under `build/measureS/decision`.
