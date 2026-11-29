# Empire at War Vulkan

> [!IMPORTANT]
> **AI disclaimer.** This project is built mostly by AI coding agents (Claude Code and OpenAI Codex), directed by one
> human maintainer. The engine code, tests, tools and documentation are largely AI-written. Every change must pass the
> automated build and test checks before it lands, but not every line has been reviewed by a person. Expect mistakes,
> and please report them as issues.

A new engine for **Star Wars: Empire at War – Forces of Corruption**, written from scratch in C++20 with a **Vulkan**
renderer for 64-bit Windows. It reads the game files of your installed copy and aims to play exactly like the original,
while adding modern graphics options, smoother performance, better mod support and some optional quality-of-life features.

**You need your own copy of the game.** No game files are included or ever committed. This is an unofficial fan project.
It is not affiliated with or endorsed by Petroglyph, Lucasfilm, LucasArts, Disney or Electronic Arts.

**Forks are welcome.** The project is public domain (see [LICENSE](LICENSE)), so you can fork it, change it and build on
it for any purpose without asking.

## Goals

- **Play like the original.** Base Forces of Corruption is the measuring stick. The simulation is checked against the
  retail game by its behaviour within a tolerance, and with no mod loaded the port behaves the way base FoC does.
- **A modern renderer.** Vulkan in place of the original Direct3D 9, with modern anti-aliasing, upscaling, high refresh
  rates and any resolution or aspect ratio.
- **Use every core and stay smooth.** The simulation spreads its work across CPU cores while giving the same results for
  any number of worker threads, so saves, replays and checks stay exact.
- **Run mods without special cases.** Mods load through the same data mechanisms the original uses. The engine has no
  mod-specific code: a gap a mod exposes is fixed as a general mechanism, never as "if this is mod X".
- **Optional quality of life.** Features the original never had, such as pause, queued orders and fleet groups, are
  added carefully. Each is a port feature that never changes the results of the original rules, and many can be turned off.
- **Tested and reproducible.** A fixed 30-tick-per-second simulation with a per-tick checksum, saves and replays, and a
  large automated test suite that runs on every change.

Out of scope: multiplayer, platforms other than Windows x64, and loading the original game's save files.

## Improvements over the original

### Graphics and display

| Feature | What it does |
| --- | --- |
| Vulkan renderer | Replaces the original Direct3D 9 renderer; shaders compiled to SPIR-V |
| Smooth motion at any refresh rate | The view blends between simulation steps, so motion is smooth at 144 Hz and beyond instead of stepping at 30 Hz |
| Anti-aliasing | Off, SMAA, TAA, or MSAA 2x / 4x / 8x |
| Upscaling (in progress) | AMD FSR 4.1 / 3.1 and Intel XeSS Super Resolution |
| Ambient occlusion | Screen-space AO for land battles |
| Anisotropic filtering | Up to 16x on world textures |
| V-sync and frame cap | Standard or low-latency V-sync, and a frame-rate cap from 30 to 240 fps |
| Display modes | Exclusive fullscreen, borderless fullscreen or windowed, at any resolution the monitor offers |
| Wide and ultrawide screens | The galactic map widens its view instead of stretching or cropping |
| UI scale | 100 % to 500 %, so the HUD stays readable on 1440p and 4K screens |

### Controls and gameplay

| Feature | What it does |
| --- | --- |
| Pause | A pause button and hotkey in both galactic and tactical modes |
| Free camera | Adjustable field of view, full 360° tactical camera rotation, and W A S D camera movement |
| Queued orders | Shift+click queues orders; the HUD draws each unit's queue as a numbered dotted path |
| Squadron wings | Select all your fighters or all your bombers at once (F2 / F3) |
| Fleet and ship names | Name and rename your own fleets and ships; names are kept in saves |
| Fleet cohesion | Toggle (O) between ships flying at their own speeds and the whole fleet keeping pace with its slowest ship |
| Fleet groups (optional) | Persistent, nameable unit groups in battle that can be locked into formation, merged and split |
| Mission holocron | Opens by itself at the start of a new campaign instead of only flashing its button |

### Mods

- Finds mods from command-line switches, mod folders and your Steam Workshop subscriptions, and stacks them in a defined order.
- Writes a load report that lists what a mod uses and anything the engine could not load, instead of crashing.
- Native 64-bit, so large mods are not held to the original's 32-bit memory space.
- Thrawn's Revenge is the first full compatibility test case. The rules are in [docs/MODS.md](docs/MODS.md).

### Command Center launcher

A separate launcher (Rust) that starts the game with profiles, mods, Steam Workshop items, saves, graphics options and
diagnostics. It reads Workshop state from Steam's own files and contains no Valve code.

### Under the hood

- A multi-threaded, deterministic simulation: identical results with 0, 1, 4 or 16 worker threads.
- Save and load across galactic conquest, battles, AI and Lua scripts, plus replays of recorded orders.
- A repeatable benchmark with fixed saves, recorded orders and a scripted camera.
- Lua 5.0.2, the same version the original uses, so scripts keep their behaviour.

## Performance examples

The simulation runs at 30 ticks per second, so one tick has 33.3 ms. The budget is a tick p99 below 16.7 ms (half a
tick) and no tick above 33.3 ms. The p99 is far inside it in every test scenario (the worst is 2.2 ms). The one miss
is the first tick of a battle, which does the one-off setup: 42 to 139 ms, down from 57 to 193 ms.

| Example | Before | After |
| --- | --- | --- |
| Land battle, typical tick (p50) | 3.06 ms | 1.32 ms (2.3x faster) |
| Land battle, tick p99 | 6.39 ms | 2.21 ms (2.9x better) |
| 400-planet galaxy with 4 AIs, tick p99 | 2.99 ms | 1.53 ms (the first-frame route recompute now runs in the background) |
| Land skirmish tick p99, after one slow AI lookup was fixed ¹ | 19.7 ms | 2.6 ms |
| Tactical AI plan solve, p99 (now a background job) | 19 ms | 1.3-3.5 ms |
| Land battle-end tick (AI scripts freed in the background) | 27.0 ms | 5.3 ms |
| Land skirmish map obstacle setup (run in parallel) | 60 ms | 17 ms |
| AI plan-script file reads per battle (read cache) | 98 ms | 25 ms |
| Game frame p99 on a fully loaded CPU (above-normal process priority) | about 40 ms | about 18 ms |
| Draw-list build / sort with 2,000 ships on screen | 0.88 / 0.19 ms | 0.67 / 0.09 ms |
| Space skirmish with a battlefield-sized asteroid (EAW-Remake mod), mean tick ² | 60.9 ms | 1.5 ms (40x faster) |
| Galactic AI state check per frame, FoC galaxy (cached per entry) ³ | 50.3 µs | 25.4 µs |

¹ One AI perception check scanned every unit type name for every open build pad, 66,749 times at about 0.38 ms each.
It now looks the type up once per call, with no change in output. The skirmish's ticks above 33.3 ms went from 7 to 1
(measured on a busy machine).

² Fighter avoidance tested every triangle of an obstacle's collision mesh once a fighter's look-ahead crossed the
mesh's box, and that asteroid's box covers the whole battle. A triangle index now visits only the triangles the path
can touch, with byte-identical results. 3,000 ticks of `_MP_SPACE_GEONOSIS` went from 182.7 s to 4.5 s (one run,
2026-11-24, [#415](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/415)). Base FoC maps have no such
obstacle and barely change.

³ The galactic AI token resolver's part of the per-frame state checksum now reuses each entry's bytes until the entry
changes, with a bit-identical checksum (120 s of galactic time, 2026-11-23,
[#403](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/403)).

The job system also scales: a large pathfinding search runs 7.9x faster on 8 workers and 12x faster on 15, with
identical results at every worker count.

How these were measured: the engine's own tick profiler (`alamo_headless --profile`) and benchmark scenes, on an AMD
Ryzen 7 7800X3D (8 cores, 16 threads) with a Radeon RX 9070 XT, Windows 11, an MSVC release build, the median of 3 runs
on a quiet machine unless noted. The numbers come from the project's earlier checkout (2026-10-30 to 2026-11-14)
unless a note gives a later date, and compare the port with its own earlier builds. **There is no side-by-side benchmark against the original game yet.**
The full measurement log, with every table and the fixes that were tried and not shipped, is
[legacy docs/PERFORMANCE.md](https://github.com/Gabriel-Barney/Empire-at-war-vulkan-old/blob/7f911b51f0d12d0d10e8218e726af3d7ace5d9c5/docs/PERFORMANCE.md).

## Status

**Work in progress, not yet a complete game.** The foundations are done: battles play through to an outcome, saves and
replays work, and the mod system loads real mods such as Thrawn's Revenge. Animation states, maps, audio, story campaigns, UI art and the
full parity check against the retail game are still being worked on.

The [roadmap](https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/) shows every stage of the road to
playable, with live progress from the GitHub issues. Standing design decisions are in
[docs/DECISIONS.md](docs/DECISIONS.md), and the simulation rules are in [docs/SIMULATION.md](docs/SIMULATION.md).

## Forks and contributions

Forks are welcome, for any purpose: experiments, your own features, a different direction for the project, or a base
for something new. The code is public domain under [the Unlicense](LICENSE), so no permission or credit is required
(though a link back is appreciated). Bug reports and ideas are welcome as
[issues](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues).

If you fork it, keep game files out of your repository: the game's assets, and anything extracted or converted from
them, belong to their owners.

---

The rest of this file is the developer guide: building, testing, continuous integration and game-data setup. The C++20
engine builds with MSVC for Windows x64, and the Rust Command Center launcher uses the Windows MSVC target.

## Build and test

Open PowerShell in the project root. This checkout has a local toolchain. On a fresh checkout, install 64-bit Python 3.10 or newer and run `.\toolchain\2_setup.cmd`. Initial setup downloads the compiler, Windows SDK, CMake, Ninja, Rust and engine dependencies. The installer prompts for the Microsoft license when installing MSVC.

`dev.cmd` is the one development command; `.\dev.cmd help` lists everything. It is a thin shim over `tools\dev.py`, which passes your arguments to CMake, CTest and the suite runner unchanged. `cmd` reads `|`, `&`, `<` and `>` in an argument before `dev.py` sees it, so keep double quotes around such an argument all the way to `cmd`. In PowerShell, wrap the double-quoted argument in single quotes: `.\dev.cmd test -R '"alamo_skills|alamo_dev_selftest"'`. In `cmd`, plain double quotes are enough. Build trees come from `CMakePresets.json`: `fast` is `build\` (the default) and `full` is `build-full\`.

| Command | Result |
| --- | --- |
| `.\dev.cmd doctor` | Report the toolchain, SDK, dependencies and game-data settings, with the fix for anything missing |
| `.\dev.cmd check` | Build with warnings as errors and run the synthetic suite: the check every change needs, and what CI runs |
| `.\dev.cmd check --quick` | The same without tests labelled `slow` (the inner loop) |
| `.\dev.cmd check --target alamo_core_tests` | Build one target and run only the tests whose names start with it |
| `.\dev.cmd check --preset full` | Fresh configure and clean build in `build-full\`, then every suite |
| `.\toolchain\2_setup.cmd --check` | Verify installed dependencies offline |
| `.\dev.cmd configure` | Generate the Release build in `build\` |
| `.\dev.cmd build` | Compile the engine, tools, and C++ tests |
| `.\dev.cmd build alamo_game` | Compile the game and its dependencies |
| `.\dev.cmd suite synthetic` | Run the required synthetic suite and print the per-suite report |
| `.\dev.cmd suite synthetic --fast` | The same without tests labelled `slow` (the inner loop) |
| `.\dev.cmd suite all` | Run every suite; retail and Vulkan entries skip with a reason when the machine lacks them |
| `.\dev.cmd suite retail` | Run the retail-data suite; missing game data fails the run |
| `.\dev.cmd test -R alamo_core_tests` | Run CTest directly with any CTest options |
| `.\dev.cmd package --commit <sha>` | Build that commit (it must be `HEAD`, with a clean tree) and stage an internal package outside the checkout ("Internal packages") |
| `.\dev.cmd launcher` | Build `launcher\target\release\command-center.exe` |
| `.\dev.cmd launcher-test` | Run the launcher tests |

A failed step prints the first meaningful diagnostic, the toolchain and commit, a command that reproduces it, the elapsed time and the log path. Every run's log is in `build\logs\`, and `build\logs\dev-last.json` holds the last result.

Project code compiles with `/WX`. Configure with `-DALAMO_WARNINGS_AS_ERRORS=OFF` to see a warning backlog without stopping.

## Continuous integration

`.github/workflows/landing.yml` runs on every pull request into `main` and reports one required status, `landing`. `tools\landing_gate.py` classifies the changed paths and turns the job results into that status: a skipped, cancelled, failed or missing result of the job a change needs fails it, naming the job. The `landing` job's summary records the pull request's head, its base and the tested merge candidate. A pull request that changes simulation code (`tests\simulation_paths.txt`) needs a `Behaviour:` line in its description, and `landing` fails without one (`docs\SIMULATION.md` "Declared behaviour changes"). The synthetic scenarios' CRC logs are compared with references stored in `tests\goldens\behaviour\`, so a change that moves one fails `landing` unless it regenerates the references (`python -I tools\goldens\behaviour_check.py regen`) and declares the change (`docs\SIMULATION.md` "Behaviour check"). A change to prose only (top-level and `docs\*.md`, `docs\agents\`) runs the doc-reference lint. Any other change installs the pinned toolchain without Rust (`2_setup.cmd --engine-only --accept-msvc-license`, cached by the setup scripts' hash), then runs `dev.cmd doctor` and `dev.cmd check` with compiles going through sccache and the tests four at a time (`CTEST_PARALLEL_LEVEL=4`). Only that job runs on Windows; the classification, doc-lint and `landing` jobs run on Ubuntu. The compiler cache is a shared Cloudflare R2 bucket that every push to `main` and every pull request from a branch of this repository reads and writes, so a compile done on a pull request is a hit for `main`'s push and for the pull request's next push. Its key prefix carries the sccache version and the toolchain setup scripts' hash, and a lifecycle rule on the bucket deletes old objects. Only the step that starts the sccache server gets the bucket credentials (secrets `SCCACHE_R2_ACCESS_KEY_ID`, `SCCACHE_R2_SECRET_ACCESS_KEY`, `SCCACHE_R2_ENDPOINT`, variable `SCCACHE_R2_BUCKET`); the build and test steps get none. A fork pull request, a run without those settings, or a run that cannot reach the bucket uses the `actions/cache` fallback instead: only push runs on `main` save that cache, one entry per commit, and a pull request restores `main`'s newest entry among those for the same sccache version and toolchain setup scripts, or with no such entry builds with the shared PCH (about 22 minutes against 37 for a cold sccache build). Every push to `main` gets its own run, which is never cancelled or replaced by a later push, so every commit on `main` is tested and its run seeds the caches every new pull request starts from. The test results and `build\logs\` are attached to the run. `.github/workflows/nightly.yml` runs the MSVC AddressSanitizer check (`dev.cmd check --preset asan`, build folder `build-asan`: the synthetic suite under ASan) and the MSVC `/analyze` check (`dev.cmd check --preset analyze`, build folder `build-analyze\`) every night and on demand. A finding missing from `tests\analyze_baseline.txt` fails it, and the issue "Nightly checks: last passing" records each check's last passing date and commit. Retail, Vulkan and trace checks stay local (`docs\DECISIONS.md` "Retail and GPU evidence is a recorded local run").

`main` is protected by the repository ruleset "main: landing required". Every change lands through a pull request as one squashed commit, so `main` has a linear history. `landing`, reported by GitHub Actions, must pass on the pull request. The branch does not have to be up to date with `main`: the pull request run tests the branch merged with `main` as it was then, and the run on every push to `main` catches a break between two changes that landed close together (`docs\DECISIONS.md` "Pull requests land squashed without an up-to-date rule"). Force pushes and deleting `main` are blocked, and no one bypasses the ruleset. No approving review is required, because the maintainer cannot approve their own pull request. Work on a branch from the latest `main`, push it, and open a pull request into `main`. `gh pr merge --auto --squash` lands it when `landing` passes, and the branch is deleted after the merge.

In Command Center, select `build\bin\alamo_game.exe` as the engine executable and choose the installed game folder.

## Internal packages

`.\dev.cmd package --commit <sha>` builds an internal test package of one exact commit. It refuses a commit other than `HEAD` and a tree with uncommitted or untracked changes. It configures the `package` preset (`build-package\`, Release with PDBs: `docs\DECISIONS.md` "Release symbols"), builds `alamo_game`, `alamo_headless` and `alamo_play`, and stages the package in `%LOCALAPPDATA%\alamo-dev\packages\` (`--out <folder>` picks another folder outside the checkout):

- `alamo-<sha>\` holds `Play.exe`, `alamo_game.exe`, `alamo_headless.exe`, the runtime DLLs (DXC, FFmpeg, FidelityFX, XeSS) and `licenses\`. It also holds `MANIFEST.json` (the commit, the toolchain, the dependency versions, and the SHA-256 and size of every file and PDB) and `SHA256SUMS`.

A tester double-clicks `Play.exe`. It finds Forces of Corruption (`game_path.txt` beside it, `ALAMO_FOC_DATA`, the Steam libraries), or asks for the folder once and keeps it in `game_path.txt`. It then starts `alamo_game.exe` with `--game`, writes the game's output to `alamo_game_log.txt`, and offers that log in a message box if the game exits with an error. `alamo_game.exe` started on its own needs `--game <corruption dir>` or `ALAMO_FOC_DATA`, and otherwise exits with only a console line.
- `alamo-<sha>.zip` is that folder.
- `alamo-<sha>-pdb.zip` holds the PDBs, which never go in the package.

`fxc.exe`, `d3dcompiler_47.dll` and Command Center are never in it. A listed file missing from the build fails the command and names the file. No game data ships. Packages are for testing and are not published (`docs\DECISIONS.md` "fxc is never packaged").

`.github\workflows\release.yml`, started by hand on `main` (Actions → release → Run workflow; a run from another branch fails at once), runs `dev.cmd package` for that commit on a hosted runner. It attaches `alamo-<sha>.zip`, `alamo-<sha>-pdb.zip` and `SHA256SUMS` to a draft GitHub Release named "Internal build <sha>". Only collaborators can see a draft, and nothing is published. A second job on a fresh runner then downloads that exact package from the draft and runs `python -I tools\package_smoke.py check <zip> --sums SHA256SUMS`, which you can also run locally on a package. It verifies every checksum and the manifest. Then, from the unpacked folder, it checks that `alamo_game --list-flags --json` equals the launcher's copy, and runs `alamo_headless --selfcheck` and the replay with `--check-workers`. A gameplay `--smoke` with game data is a recorded local run on the same package.

## Roadmap

The roadmap page is https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/. It shows the stages and boxes of the road to playable as a flowchart, with each box's GitHub issues, its progress and the open issues that matter most. The page reads the issues live from GitHub, so it is current on every visit.

- **The work** is the GitHub issues. An issue belongs to a box through its `roadmap:<box id>` label (`docs\agents\triage-labels.md`). A box's progress counts its closed issues and the `- [ ]` / `- [x]` checklist items in their bodies. The tier comes from the title's `[T1]`, `[T2]`, `[T3]` or `[no tier]`.
- **The chart** is `docs\roadmap\flow.json`, which lists the stages, the boxes in each stage and the arrows between boxes. A solid arrow means the earlier box is needed first, and a dashed one means it feeds into the later box. Edit the file by hand, then run `python -I tools\roadmap_flow.py check` (CTest runs it too). After adding a box, run `python -I tools\roadmap_flow.py labels` to create its label.
- **Publishing:** GitHub Pages publishes `main` as it is, so a merge that changes `docs\roadmap\` is live a minute or two later.
- **A downloaded copy:** `index.html` opened from disk works too. A page opened from disk can't read the `flow.json` beside it, so the copy reads `main`'s `flow.json` from GitHub instead.
- **Without network:** to view the page locally, serve the folder with `python -m http.server` and add `?issues=<file>` to read a saved copy of the issue list (the page source says how to make one). Unsigned GitHub reads are limited to 60 an hour per address, so the page keeps the last read for five minutes and falls back to it.

The old roadmap store (`Empire-Vulkan-Brenach`) is no longer updated. Its open items became issues #44–#163 (`tools\roadmap_import.py`).

## Game data

Set `ALAMO_FOC_DATA` to the Forces of Corruption installation directory and `ALAMO_EAW_DATA` to the base game's installation directory. Each path should contain a `Data\` folder. For persistent settings on this machine, use `dev.local.cmd` at the project root. Example contents follow.

```bat
@echo off
set "ALAMO_FOC_DATA=D:\Games\Star Wars Empire at War\corruption"
set "ALAMO_EAW_DATA=D:\Games\Star Wars Empire at War\GameData"
```

The optional `extracted\foc_data_text.zip` enables XML conformance checks during configuration. Retail trace comparisons read captures from `ALAMO_Q2_TRACES`. Keep game files, captures and machine settings local.

The optional `extracted\format_examples\` folder holds glTF exports and reference renders of game models for `alamo_assets_tests` and `alamo_render_reference_tests`. Without it, those glTF checks skip. They are made from the installed game. For example, extract `DATA\ART\MODELS\EI_ROYALGAURD.ALO` and `EI_ROYALGAURD_IDLE_00.ALA` from FoC's `Data\models.meg` with `build\bin\megtool.exe extract`, then run `build\bin\alo2gltf.exe --anim EI_ROYALGAURD_IDLE_00.ALA EI_ROYALGAURD.ALO extracted\format_examples\EI_ROYALGAURD.gltf`. The reference PNGs come from `tools\formats\python\render_gltf.py`. Game assets and anything made from them are never committed.

## Test suites

Every CTest entry belongs to one suite, carried as a CTest label:

| Suite | Needs | Notes |
| --- | --- | --- |
| `synthetic` | Nothing outside the checkout | Runs with the game-data variables cleared and Vulkan drivers hidden (`VK_LOADER_DRIVERS_DISABLE=*`), so it behaves the same on every machine. Hosted CI runs this suite and it must pass. |
| `retail` | `ALAMO_FOC_DATA` and sometimes `ALAMO_EAW_DATA` | Also covers entries that need `extracted\foc_data_text.zip`. |
| `vulkan` | A Vulkan 1.3 device | |
| `traces` | `ALAMO_Q2_TRACES` | |

A test that mixes kinds of checks has a synthetic entry plus companion entries named `<test>_retail`, `<test>_vulkan` or `<test>_retail_vulkan`. A skipped data or GPU part therefore appears as its own skipped result instead of hiding inside a pass. `tests\test_suites.txt` lists the tests that are not purely synthetic. Update it when a test gains a data or GPU part.

The `retail`, `vulkan` and `traces` entries run behind `alamo_test_gate`. It checks the prerequisites first. If any are missing, it exits with skip code 77 and prints the reason. A `SKIP ...` line from the test inside a gated entry also turns the entry into a skip. When a suite is required, missing prerequisites fail the run instead. `dev.cmd suite retail` requires `retail`. Add `--require retail,vulkan` to `dev.cmd suite all` to require more suites, or set `ALAMO_TEST_REQUIRE`.

`dev.cmd suite` writes `build\test-results\report-<suite>.md`. The report counts passed, failed, skipped and flaky entries by suite and gives the reasons for skips. A synthetic run fails when an entry listed in `tests\required_synthetic.txt` is missing from the build tree, for example because a module was left out or Python was not found. After adding or renaming a synthetic test, regenerate the list with `dev.cmd suite synthetic --write-required` and review the diff.

Each failed test gets one retry, except determinism checks. A test that passes on the retry counts as passed and appears as flaky in the report. Its first failing output is kept in `build\test-results\flaky.jsonl`.

A known flaky, non-critical test can be quarantined in `tests\quarantine.txt`: test name, tracking issue, owner and expiry date, tab-separated. Through its expiry date (local time), the test's failure is listed under "Quarantined" in the report and does not fail the run. After the expiry it fails again, and the run names the expired entry. Determinism checks cannot be quarantined, and a malformed or repeated entry fails the run before any test runs.

Tests write images and reports to `build\artifacts\<entry>\`, never to the source tree.

## Test slots

`dev.cmd check`, `dev.cmd test` and `dev.cmd suite` take one of this machine's test slots while their tests run (`tools\test_slots.py`). With the default single slot, a second job started meanwhile, from this checkout or another and by any user, waits instead of running beside the first and timing out. It prints which job holds the slot (process id, command and folder), repeats that every minute, and starts when that job exits, even if the job crashed: a slot is a Windows file lock, released by the system when its process ends. Set `ALAMO_TEST_SLOTS` (for example in `dev.local.cmd`) to let more test runs share the machine. The slots live in `%ProgramData%\alamo-dev\test-slots\` (`ALAMO_TEST_SLOT_DIR` overrides it). `python -I tools\test_slots.py status` lists the slots and their holders. Builds do not take a slot.

Each run also gets its own temporary folder, `build\tmp\<run>\`, and a copy of its report and JUnit files in `build\test-results\runs\<run>\`. `build\test-results\` itself keeps the latest run's files, and the 20 newest run folders of each kind are kept.

## Working with Claude Code or Codex

Open this directory as the project root in either tool. Both use the development guide in `AGENTS.md`.
