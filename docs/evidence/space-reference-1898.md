# Rendered space reference for #1898

This calibration measures variation between two identical builds of the inline game. It establishes a baseline
for [#1899](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1899). [Decision A](simulation-a.md) adds serial
frame preparation and the copied HUD cost.

## Reproduce the recording

On Windows, keep the FoC installation and its sibling `GameData` together. Use a fresh output directory.
The calibration requires Vulkan timestamps, validation layers for correctness runs and a desktop that can
create the requested hidden render targets. Keep other builds and tests idle during timing.

```powershell
.\dev.cmd build alamo_game
$game = (Get-Content build/bin/game_path.txt -Raw).Trim()
python -I tools/benchmark/space_reference.py build/space-reference --game "$game"
```

The runner copies the executable and its DLLs twice and verifies their SHA-256 hashes.
It regenerates [the primary battle](../../tools/benchmark/space_cpu.abench) and
[the light skirmish](../../tools/benchmark/space_light.abench) from scratch. The game checks each manifest's
save, command and fingerprint pins before replay. Both copies replay with validation on, CRC every tick
and an independent presentation-off replay. Copy B also repeats that check at the GPU control's full
resolution with TAA enabled. A second recording at the scheduler drain checks the actual
admissions, including the end tick. The runner compares the entire command file and all CRC rows with
the generating run. An empty or altered stream, a missing tick or a failed fingerprint stops the comparison.

To test a new build or worker count, keep the generated files together. Use the same data, HUD, preset,
camera, scope and timing window. Verify the new executable against the retained recording first.

```powershell
$d = 'build/space-reference'
$env:ALAMO_VK_VALIDATION = '1'
.\build\bin\alamo_game.exe --hidden --game "$game" --workers 4 --cache-dir "$d/cache" --bench-settle 60 `
  --bench-scenario "$d/space_cpu.abench" --bench-report "$d/w4.json" --profile-out "$d/w4.profile" `
  --crc-every 1 --bench-crc-out "$d/w4.crc"
if ($LASTEXITCODE) { throw 'Replay failed' }
foreach ($files in (('w4.crc','space_cpu-make.crc'),('w4.json.acmd','space_cpu.acmd'))) {
    if ((Get-FileHash "$d/$($files[0])").Hash -ne (Get-FileHash "$d/$($files[1])").Hash) { throw 'Replay differs' }
}
```

Use validation off and `--crc-every 64` for timing after correctness passes. A changed save or game data
requires a fresh calibration. Never combine pairs across recordings. Keep the full protocol, command lines,
startup logs, reports, admitted orders, CSV traces and CRCs under `build/`.

## Reference inputs

Recorded 2026-12-17 on a Ryzen 7 7800X3D (8 cores, 16 logical processors), Radeon RX 9070 XT,
driver 32.0.32029.2010. Windows x64 Release, MSVC 14.51.36231, SDK 10.0.28000.0, `/O2 /Ob2 /DNDEBUG /WX`.
The production build at `10cd3c49a845741b06d12cb4e2dd3cc37be63e25` is preserved in
`build/reference1898/production/` with its runtime. See `commit.txt`, `CMakeCache.txt` and `production.json`
in the parent directory. The two timed copies in `build/reference1898/final/{A,B}/` use the benchmark
and trace changes at `c574e03efe43eff5b11fdb3c42f2e4870799b604`.
The original executable predates the recipe option. A fixed-frame smoke check of that archived executable
rendered 20 frames over 10 ticks with zero validation errors or warnings. Both copies use the production inline scheduler,
automatic allocation of 14 workers, zero dedicated background workers and asynchronous model streaming
on the shared pool. The AI lane stays off. Steering, parallel combat and tactical AI amortization are on.
The real-time driver uses the 30 Hz clock, Immediate presentation, no frame cap, a hidden window, HUD,
effects and null audio output. The audio host still processes events and updates the listener.

Base FoC, English, EaW fallback, no mods, seed 1, map `_MP_SPACE_KUAT`. The first data-copy preflight
lacked the base game's installation marker. It was discarded before pairing. The complete local archive
in `build/reference1898/data/` includes that marker. The accepted run directory is `final/`.
The earlier `reference/` and `verified/` runs used development builds. Their timings are separate.
Its `data.json` lists both data trees by relative path and SHA-256. `protocol.json` hashes the runtime,
and `pins.json` hashes the manifests and sidecars. The parent directory's `trace-sha256.json` indexes
the evidence files directly under `final/`, including the four-worker replay. All three completed
recordings produced identical manifests, saves, order streams and full CRC logs for both battles.

| Input | SHA-256 |
| --- | --- |
| Production executable | `cff1aa5e9b12ee768d29330632e984c07dbc870871f6e1f42d5ab2419b59b01c` |
| Each measured executable | `37f0fa4d74e05254bd9fe9060897ed038783c8c2bb92fb01dcc485a44d320374` |
| Data manifest | `1de912c79691a81d2f4744cce77e35c25668740b5d605e5e866bdc13700dfd02` |
| Runtime and protocol | `b539c683f98e71e612d7db4329611c5f5f7e4863aa7a5314e12b4f6fce2014dc` |
| Scenario pins | `180fa417b5691cd51b476ad0d6d4cb314f4b9f7f37efcae0b4c4ae5ccd95bb1e` |
| Evidence index | `0b6034438e43c3d6d0972a17ebe209465b11f6e14930611f22729c60a82c9fb0` |
| Primary save | `72c3f4c9d1a28456d61fc4bf910b37948360b0b570248c598f9ece8fe6b655e8` |
| Primary orders | `91c5c3106e176c93972f9e3878d7f337b283c42586bae049d6c0336f72070e38` |
| Full primary CRC log | `b7e7f7513820336e9b2395f1caa6a85fa4b4c379cb653e10bf4f7e60ff398141` |

The Empire starts with 96 ships against two allied Rebel AI slots with 96 each. The human fleet attack-moves
before the save. At tick 1601 the census shows 106, 97 and 96 ships respectively, plus 291 Imperial fighters.
The save digest in the command stream is `a35193ca924f8048`. One batch at tick 1602 selects the player's ships
and attack-moves to the opposing centroid. Camera keys at relative ticks 0, 120, 240 and 360 trace an arc
through the engagement, interpolated by render alpha. The 361 CRC records including the save matched through
tick 1961, final `d07ee4c34c15f124`. A separate four-worker run reproduced the full CRC log and command file
byte for byte. The four-ship control uses the same teams and command recipe, save digest
`c95d37e3af43ee6e`, one batch at 1202, 181 matching records from 1201 to 1381, final `24322c123d3be117`.

## Timing protocol

The primary uses `bm-low` at 1280×720. Each run settles for 60 consecutive frames before advancing the simulation.
Discard the first 60 simulation ticks including all their render frames. Keep every frame at ticks 1662–1961
(1262–1381 for the controls). Alternate five pairs, AB, BA, AB, BA, AB, with no replacement or outlier removal.
Stop on a failed check, missing samples, mismatched settings or a change of device or worker allocation.
The runner requires validation off in startup and shutdown logs, zero validation errors or warnings,
matching admitted orders, the initial CRC, all 64-tick checkpoints and the final CRC.

CPU frame time is elapsed frame time minus measured waits on that same frame, including frame-slot fence,
swapchain acquire and presentation. GPU timestamps are independent and may overlap CPU work.
Worker waits inside simulation remain part of elapsed CPU cost. Rank the adjusted samples within each run
and use nearest-rank p99. Report A minus B and 100 times that difference divided by A. The noise estimate
is the median absolute percentage difference over pairs.

All five pairs passed across 24,130 warmed frames. Median CPU-frame p99 was **8.9077 ms for A and 8.8086 ms for B**.
The median absolute percentage difference was **2.1804%**. The signed differences ranged from
−0.3725 to +0.1956 ms (−4.2881% to +2.1959%).

| Pair | Order | A p99 ms | B p99 ms | A − B ms | Difference % |
| ---: | :---: | ---: | ---: | ---: | ---: |
| 1 | AB | 9.0386 | 9.0729 | −0.0343 | −0.3795 |
| 2 | BA | 8.6869 | 9.0594 | −0.3725 | −4.2881 |
| 3 | AB | 8.9294 | 8.7347 | +0.1947 | +2.1804 |
| 4 | BA | 8.7299 | 8.8086 | −0.0787 | −0.9015 |
| 5 | AB | 8.9077 | 8.7121 | +0.1956 | +2.1959 |

Across the ten runs median CPU work per frame ranged from 3.6526 to 3.7788 ms, against
0.2621–0.2635 ms on the GPU. All ten reproduced seven CRC checkpoints and the same two orders.
The controls below are single observations of the lighter recording with identical commands and camera.
They establish workload classification only. Recalibrate for another presentation scope or machine.

| Control | Preset and size | CPU median ms | CPU p99 ms | GPU median ms | Median wait ms |
| --- | --- | ---: | ---: | ---: | ---: |
| Light | bm-low 1280×720 | 0.5645 | 1.2176 | 0.1015 | 0.0743 |
| GPU-bound | bm-ultra 7680×2100 | 0.7895 | 1.6345 | 2.8168 | 2.1880 |

## Reading the traces

Each `*.json.frames.csv` row carries the frame index and last completed simulation tick, with times in ms.
Only `ticked=1` advanced the simulation. `sim` includes `post_tick`, which includes `capture`
(BattleView only), feedback and event handling. Subtract `post_tick` to isolate the tick step.
`prepare` measures view preparation. `draw_build` sums culling, sorting and filling inside `world`.
`gpu` comes from the matching frame slot, including the final drain. Do not add nested times.

The separate `profile.json.ticks.csv` records inclusive profiler zones in nanoseconds for all 360 ticks.
Join on `tick` with the advancing frame. All 2,821 measured frames have a GPU timestamp in both the
frame trace and the profile summary. Both AI players ran. Inline AI captures facts in `tac.perc.fill`.
The optional lane's capture and collect are zero. Ordered movement, hardpoint fire after the parallel pass,
and projectile commits have separate zones. Worker zones can overlap. The following numbers exclude warm-up
and describe the diagnostic run only.

| Scope | Median ms | p99 ms |
| --- | ---: | ---: |
| Tick total | 2.6146 | 4.8470 |
| AI fact capture | 0.1730 | 0.2611 |
| AI player 1 / player 2 | 0.2378 / 0.1568 | 1.6199 / 1.4427 |
| AI lane capture / collect | 0 / 0 | 0 / 0 |
| Lua execution | 0.0912 | 0.7696 |
| Movement commit (`tac.s.move_commit`) | 0.0187 | 0.0316 |
| Hardpoint commit (`cmb.d_units`) | 0.0841 | 0.1922 |
| Projectile commit (`cmb.f_projectiles`) | 0.0075 | 0.0191 |
| Post-tick total | 0.6226 | 0.7831 |
| Battle capture per tick | 0.2892 | 0.4038 |
| View preparation per frame | 0.4502 | 0.8313 |
| Draw build per frame | 0.1261 | 0.1902 |
| HUD feed / build / record per frame | 0.4325 / 0.6574 / 0.0875 | 0.5885 / 0.8799 / 0.1288 |
| Audio update per frame | 1.4462 | 1.7783 |
