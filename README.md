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

## Contents

- [Project status](#project-status)
- [Goals](#goals)
- [Improvements over the original](#improvements-over-the-original)
- [Architecture](#architecture)
- [How correctness is checked](#how-correctness-is-checked)
- [Repository layout](#repository-layout)
- [Performance examples](#performance-examples)
- [Roadmap and progress](#roadmap-and-progress)
- [Forks and contributions](#forks-and-contributions)
- Developer guide: [Build and test](#build-and-test), [Continuous integration](#continuous-integration),
  [Internal packages](#internal-packages), [Roadmap](#roadmap), [Game data](#game-data), [Test suites](#test-suites),
  [Test slots](#test-slots), [Working with Claude Code or Codex](#working-with-claude-code-or-codex)

## Project status

**Close to feature-complete, now in the parity and QA stage.** As of 11 December 2026 almost every box on the
[roadmap](#roadmap-and-progress) is closed: the core systems, maps, audio, story campaigns, UI art, the camera rework,
reinforcements and the architecture work have all landed. Since 7 December the work has gone mostly to Thrawn's
Revenge: a side-by-side video comparison with the retail game turned up a list of differences, and most are now fixed
(the galactic and tactical HUD, menus, battle screens, cinematics, audio, movement, shadows and highlights). Its
galactic map now runs every tick after startup inside the 16.7 ms budget. What is left is the rest of that
comparison, the milestone parity check against the retail game, Fall of the Republic's galactic conquest, and the
interactive QA leftovers from playtesting.

| Area | State |
| --- | --- |
| Galactic conquest | Plays: economy, production, fleets, travel, the galactic AI, Forces of Corruption's special systems (corruption and the Underworld), hero abilities and victory rules |
| Tactical battles | Space and land battles play through to an outcome: movement, combat, abilities, hardpoints, garrisons, hangars, fog of war, reinforcements, weather and the tactical AI |
| Maps and camera | Skirmish and campaign maps load, with terrain, environments and map special weapons; the tactical camera rework, including the optional Tactical 360 camera, is done |
| Story campaigns | Story scripts, movies, tutorials and campaign endings (win movies and credits) run; a new game presents its opening rewards |
| Saves and replays | Done: save and load across galactic conquest, battles, AI and every Lua VM, plus replays of recorded orders. Saves still load after a mod adds, removes or reorders object types |
| Lua scripting | Lua 5.0.2 with the game's script API bound; story and AI scripts run |
| Audio | Music, 3D sound, map ambience, the battle announcer, unit voice lines, hero clash dialogue and galactic and UI sounds play on their retail triggers, with an optional audio event log |
| Rendering | Vulkan renderer with the game's own effects translated to SPIR-V; FSR and XeSS upscaling and TAA, including a reactive mask for weather particles |
| Mods | The mod system loads real mods. Four reference mods (Thrawn's Revenge, Age of Legends, EAW-Remake and Fall of the Republic) reach compatibility grade G3, and the G4 retail parity runs are in progress. Thrawn's Revenge has been checked against retail side by side, and most of the differences found are fixed |
| Front end | The retail HUD, menus and UI art, skirmish setup, the mod picker, and the Command Center launcher. Widescreen is on by default and stretches dialogs as retail does with its Widescreen box ticked |
| Still in progress | The rest of the Thrawn's Revenge comparison (faction colours, map layouts, AI behaviour, battle entry facing), Fall of the Republic's galactic conquest, which does not start yet, the milestone tier-2 parity check (one skirmish metric is outside retail's range), the galactic HUD and tactical targeting refactor tickets, and interactive QA leftovers from the 4K and galactic playtests |

Some numbers, from 2026-12-11: about 618,000 lines of C++ in `engine/` (tests included), about 28,000 lines of Rust in
the launcher, 245 required synthetic test entries that run on every change, and 681 closed and 26 open issues.

The work currently goes to tier-1 and tier-2 parity with the retail game (see [How correctness is
checked](#how-correctness-is-checked)), with named exceptions for mod support, fleet groups, fleet cohesion and names, the upscalers and the
architecture work (`docs/DECISIONS.md "Current focus: parity tiers 1 and 2 only"`).

## Goals

Each goal below is a rule the code is held to, not only an aim. Where a goal has a check, the check runs in CI.

- **Play like the original.** Base Forces of Corruption is the measuring stick. With no mod loaded, the port should
  behave the way base FoC does: the same formulas and constants, the same XML and Lua reading, the same visible unit
  states, the same feel. Randomness-driven results (AI decisions, battle outcomes, campaign flow) are compared with
  the retail game as distributions over many seeds. Retail bugs that balance or mods rely on are kept on purpose.
- **A modern renderer.** Vulkan in place of the original Direct3D 9. The game's own shaders are translated from their
  Direct3D 9 bytecode, so effects look the way they did, and the renderer adds modern anti-aliasing, upscaling, high
  refresh rates and any resolution or aspect ratio. Everything graphical is presentation only: the simulation never
  reads it.
- **Use every core and stay smooth.** The simulation spreads its work across CPU cores and gives identical results for
  any number of worker threads, so saves, replays and checks stay exact. Long AI and pathfinding work runs as
  background jobs whose results are applied a fixed number of ticks later, so no single tick stalls.
- **Run mods without special cases.** Mods load through the same data mechanisms the original uses: MEG archives, XML,
  Lua, models and effects layered over the base game. The engine has no mod-specific code; a gap a mod exposes is fixed
  as a general mechanism, never as "if this is mod X". A mod that uses something the engine cannot load gets a report
  instead of a crash.
- **Optional quality of life.** Features the original never had, such as pause, queued orders and fleet groups, are
  added carefully. Each is a port feature that never changes the results of the original rules, goes through the
  recorded command stream so replays stay valid, and many can be turned off.
- **Tested and reproducible.** A fixed 30-tick-per-second simulation with a per-tick checksum, saves and replays, and a
  large automated test suite that runs on every change. A change that moves simulation results has to say so.
- **A codebase agents and people can work in.** The engine is built mostly by AI agents, so the design favours small
  checked rules over tribal knowledge: lints for the simulation's rules, a declared behaviour line on every simulation
  change, standing decisions written down in `docs/DECISIONS.md`, and an ongoing refactor that gives large classes
  testable seams.

**Out of scope:** multiplayer (the old multiplayer code was removed), platforms other than Windows x64, compilers other
than MSVC, and loading the original game's save files. The port has its own save format.

## Improvements over the original

### Graphics and display

| Feature | What it does |
| --- | --- |
| Vulkan renderer | Replaces the original Direct3D 9 renderer; shaders compiled to SPIR-V |
| Smooth motion at any refresh rate | The view blends between simulation steps, so motion is smooth at 144 Hz and beyond instead of stepping at 30 Hz |
| Anti-aliasing | Off, SMAA, TAA, or MSAA 2x / 4x / 8x |
| Upscaling | AMD FSR 4.1 / 3.1 and Intel XeSS Super Resolution, falling back to TAA where the GPU or driver lacks them |
| Ambient occlusion | Screen-space AO for land battles |
| Anisotropic filtering | Up to 16x on world textures |
| V-sync and frame cap | Standard or low-latency V-sync, and a frame-rate cap from 20 to 500 fps |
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
| Fleet and ship names | Name and rename your own fleets and ships; names are kept in saves and shown on the galaxy map and in battles |
| Fleet cohesion | Toggle (O, or click the HUD line) between ships flying at their own speeds and the whole fleet keeping pace and shape with its slowest ship |
| Fleet groups (optional) | Persistent, nameable unit groups in battle that can be locked into formation, merged and split |
| Mission holocron | Opens by itself at the start of a new campaign instead of only flashing its button |

The retail HUD is the only HUD; a second "Modern" HUD style was built and then removed
(`docs/DECISIONS.md "Modern HUD removed"`).

### Mods

- Finds mods from command-line switches, mod folders and your Steam Workshop subscriptions, and stacks them in a defined order.
- Writes a load report that lists what a mod uses and anything the engine could not load, instead of crashing.
- Native 64-bit, so large mods are not held to the original's 32-bit memory space.
- Thrawn's Revenge is the first full compatibility test case, checked against a recording of the retail game side by
  side. The rules are in [docs/MODS.md](docs/MODS.md).

### Command Center launcher

A separate launcher (Rust) that starts the game with profiles, mods, Steam Workshop items, saves, graphics options and
diagnostics. It reads Workshop state from Steam's own files and contains no Valve code.

### Under the hood

- A multi-threaded, deterministic simulation: identical results with 0, 1, 4 or 16 worker threads.
- Save and load across galactic conquest, battles, AI and Lua scripts, plus replays of recorded orders.
- A repeatable benchmark with fixed saves, recorded orders and a scripted camera, run from the command line or from the
  benchmark GUI in `tools/benchmark/` (median, p99 and worst frame time per scene).
- Optional live-play modes for big space battles: navgrid steering, parallel hardpoint combat and amortized AI
  scheduling. They are on in normal play and off in tests, benchmarks and smoke runs, which stay bit-exact.
- Lua 5.0.2, the same version the original uses, so scripts keep their behaviour.

## Architecture

The engine is a set of static libraries under `engine/`, one per module, linked into a few executables. The modules
split into three layers: a **deterministic simulation** that owns all game state, **presentation** that only reads
it, and **hosts** that wire the two together. The only way into the simulation is the command stream, so anything the
simulation does can be recorded, replayed, saved and checked.

```mermaid
flowchart TB
  subgraph hosts["Hosts (engine/apps)"]
    game["alamo_game<br/>window, input, HUD, audio, video"]
    headless["alamo_headless<br/>runs, benchmarks, traces, checks"]
    play["Play.exe<br/>tester entry point"]
  end
  subgraph pres["Presentation: reads the simulation, never writes it"]
    ui["ui<br/>retail HUD, GUI screens, picking"]
    render["render<br/>frame graph, TAA / FSR / XeSS"]
    rhi["rhi<br/>Vulkan 1.3"]
    mat["materials + shaderxlat<br/>D3D9 effects to SPIR-V"]
    art["assets, terrain, anim"]
    av["audio, video"]
  end
  subgraph simlayer["Deterministic simulation"]
    sim["apps/sim<br/>SimHost, TacticalBattle, CampaignBattles"]
    galactic["galactic<br/>GalacticSim"]
    tactical["tactical<br/>combat, movement, abilities, fog, hangars"]
    ai["ai<br/>galactic and tactical AI"]
    lua["lua<br/>Lua 5.0.2 + game API"]
  end
  subgraph base["Foundations"]
    cmd["commands<br/>command stream, replays"]
    jobs["jobs<br/>deterministic job system"]
    obj["objects + data<br/>XML game database, object types"]
    vfs["vfs<br/>MEG archives, mod layers, Workshop"]
    core["core<br/>CRC, saves, RNG, fixed-point helpers"]
  end
  launcher["Command Center (launcher/, Rust)<br/>never links engine code"]

  launcher -. starts .-> game
  game --> ui --> render --> rhi
  render --> mat
  render --> art
  game --> av
  game --> sim
  headless --> sim
  play -. starts .-> game
  ui -. reads .-> sim
  sim --> galactic
  sim --> tactical
  sim --> ai
  sim --> lua
  ai --> galactic
  sim --> cmd
  tactical --> jobs
  galactic --> obj
  obj --> vfs
  cmd --> core
  jobs --> core
  vfs --> core
```

### The simulation

- **Fixed step.** The simulation runs at 30 ticks per second. Player orders, AI orders and port features such as pause
  enter only as events in the command stream (`engine/commands`), each scheduled for a tick. A recording of that stream
  is a replay.
- **Deterministic by construction.** No C-runtime math in simulation code, defined helpers for out-of-range
  conversions, one compiler (MSVC), and canonical orders for every reduction and container walk. Services converted to
  run in parallel draw from counter-based random streams keyed by tick and entity, behind flags until the parity
  harness clears them. Lints in `tools/lint/` check these rules on every change.
- **Parallel without changing results.** The job system (`engine/jobs`) splits per-object passes across cores and
  merges their writes in a fixed order. The AI runs on its own lane against a frozen snapshot of the battle, and its
  decisions are applied a fixed number of ticks later, so the result is the same with any number of workers
  (`docs/SIMULATION.md "Parallel simulation design"` and `"AI lane"`).
- **Checksums.** Every tick produces a CRC of the simulation state, hashed as a tree of per-item loops so a difference
  points at the subsystem and object that moved (`docs/SIMULATION.md "Checksums"`).
- **Two campaign scales.** `GalacticSim` (`engine/galactic`) runs the galaxy: planets, fleets, economy, production and
  FoC's special systems. A conflict there starts a `TacticalBattle` (`engine/apps/sim`), which owns the battle and
  drives the systems in `engine/tactical`: combat, movement and collision, abilities, fog of war, garrisons and hangars.
  `CampaignBattles` connects the two, and `SimHost` assembles a session.
- **AI and scripts.** The galactic and tactical AI (`engine/ai`) run the game's own AI plans, written in Lua.
  `engine/lua` vendors Lua 5.0.2 and binds the game's script API for story missions, object scripts and AI plans. AI
  orders keep their own semantics and do not go through the player order path
  (`docs/DECISIONS.md "AI and player orders stay separate"`).
- **Saves.** The port's own chunked save format covers galactic state, battles, AI state and every Lua VM. A loaded
  save continues with the same checksums as the run that made it.

### Data and mods

- **One virtual file system.** `engine/vfs` mounts the game's MEG archives and loose files, then layers mods over them
  in a defined stack order. One catalog and one resolver answer every file lookup, and each file remembers which layer
  it came from.
- **Data as the original reads it.** `engine/data` and `engine/objects` read the game's XML into a game database and
  typed object definitions. A tag ledger records every XML tag the engine reads, so new tags and mod tags are tracked
  rather than silently ignored.
- **The agnostic-loading rule.** No code in `engine/` names a mod. A mod that needs something new gets a general
  mechanism, and base FoC's results stay byte-identical (`docs/MODS.md "The agnostic-loading rule"`).
- **Fault containment.** A missing asset, a bad XML value or a failing script is contained and listed in the load
  report (`alamo.mod_report`) instead of ending the game.

### Rendering and presentation

- **RHI.** `engine/rhi` is a thin Vulkan 1.3 layer: device and swapchain, memory through VMA, descriptors, pipelines,
  upload rings and timers.
- **The game's own shaders.** The original ships Direct3D 9 effects. `engine/materials` reads the `.fx` effects and their
  render states, and `engine/shaderxlat` translates the shader bytecode to HLSL and compiles it to SPIR-V with DXC. Mods
  that bring their own effects go through the same path.
- **Renderer.** `engine/render` builds draw lists from the simulation's snapshots and renders models, terrain, water,
  particles, beams, shadows and the galactic map through a frame graph. TAA, SMAA, MSAA, SSAO, FSR and XeSS are passes
  in that graph. The view interpolates between the last two simulation snapshots, so motion is smooth at any refresh
  rate.
- **UI.** `engine/ui` implements the retail HUD, GUI screens and dialogs, picking and targeting, and the camera.
  HUD feeds and typed HUD actions are assembled in a library the synthetic tests link, and the game host reads the
  battle only through a read-only battle view, so HUD behaviour is testable without a GPU.
- **Audio and video.** `engine/audio` plays the game's sound events through miniaudio; `engine/video` plays Bink movies
  through an LGPL build of FFmpeg's Bink decoder, loaded at run time.

### Executables

| Program | What it is for |
| --- | --- |
| `alamo_game` | The game: window, input, renderer, audio, front end and saves |
| `alamo_headless` | The simulation without a window: scripted battles and campaigns, AI runs, save round trips, CRC traces, benchmarks and self-checks |
| `Play.exe` | A tester's entry point in an internal package: finds the game and starts `alamo_game` |
| Command Center | The Rust launcher in `launcher/`: profiles, mods, Workshop items, saves, graphics options, diagnostics |
| Format tools | `megtool` (MEG archives), `alo2gltf` (models and animations to glTF) and others in `tools/formats/` |

Every third-party dependency needs the maintainer's approval and is pinned by exact version and SHA-256
(`docs/DECISIONS.md "Approved third-party dependencies"`).

### Ongoing architecture work

An audit on 2026-11-28 found that the hot spots for parity fixes were a few very large classes: the game host `App`,
`TacticalBattle`, and hand-kept lists for saves, hashes and script hooks. The architecture roadmap (issue
[#794](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/794)) gives them testable seams, one step at a
time, with every step declared `Behaviour: none` and checked against the stored checksum logs:

| Phase | What | State |
| --- | --- | --- |
| A0 Provable refactors | The behaviour check in CI, complete simulation path lists, hash coverage, one table of port subtypes | Done |
| A1 Tactical HUD out of `App` | HUD feed, typed HUD actions, world picks and the tick gate moved into the tested game library | Done; follow-up tickets move the galactic HUD feed and the tactical targeting picks out of `App` too (#1507–#1514, in progress) |
| A2 Battle read view | One read-only interface between the battle and presentation (HUD, audio, radar) | Done |
| A3 Script and session adapters | Battle script hooks wired once, a declared AI interface, one session assembly for game and headless | Done |
| A4 Inside `TacticalBattle` | One unit-removal function, building a battle in a test without a whole campaign, hangar glue behind an interface | Done |
| A5 Later | Splitting `GalacticSim` inside, galactic AI scenario tests, upscaler-neutral names, launcher page state | Done |

The tier-3 parts of this run under a narrow exception to the current focus
(`docs/DECISIONS.md "Testable seams in apps/sim: exception to the current focus"`).

## How correctness is checked

Parity with base Forces of Corruption is judged by behaviour, not by matching the retail game's checksums bit for bit.
The port must reach retail's outcome but may get there its own way. Every difference is marked `[port]` in the code,
with the reason and the tier that shows it is harmless (`docs/SIMULATION.md "Parity tiers"`).

| Tier | What | How it is checked |
| --- | --- | --- |
| 1, exact | What a player or modder sees or relies on: formulas, constants, XML and Lua reading, visible unit states, feel | Specs from reverse-engineering notes (`docs/re/`), unit tests, and play by a person |
| 2, statistical | What randomness drives: AI decisions, battle and auto-resolve outcomes, campaign flow | The parity harness (`tools/parity`) compares the port's distribution over many seeds with retail's |
| 3, free | Internals: data structures, threading, memory layout, algorithms, save format | Allowed to differ, as long as tiers 1 and 2 hold |

On top of the tiers:

- **The behaviour check.** Synthetic scenarios record checkpoint CRC logs, which CI compares with references stored in
  `tests/goldens/behaviour/`. A pull request that changes simulation code must carry a `Behaviour:` line, and a change
  that moves a CRC fails unless it says so and regenerates the references (`docs/SIMULATION.md "Behaviour check"`).
- **Worker-count checks.** The same scenarios run with different worker counts and must produce identical CRCs.
- **Test suites.** Every test belongs to one suite: `synthetic` (runs anywhere, required in CI), `retail` (needs the
  game's data), `vulkan` (needs a GPU) or `traces` (needs captures from the retail game). Retail and GPU results are
  recorded local runs on the pull request.
- **Nightly checks.** An AddressSanitizer build of the synthetic suite and MSVC `/analyze` against a stored baseline.
- **Mod corpus.** A set of real mods is loaded and graded against a checklist (`tools/modcorpus`,
  `docs/MODS.md "Compatibility target"`).

## Repository layout

| Path | Contents |
| --- | --- |
| `engine/` | The C++20 engine: one folder per module (`core`, `jobs`, `commands`, `vfs`, `data`, `objects`, `galactic`, `tactical`, `ai`, `lua`, `rhi`, `render`, `materials`, `shaderxlat`, `assets`, `terrain`, `anim`, `audio`, `video`, `ui`) and the hosts in `engine/apps/` (`sim`, `game`, `headless`, `crash`) |
| `launcher/` | The Command Center launcher (Rust, egui) |
| `tests/` | Suite lists, required-test lists, quarantine, and the stored behaviour references |
| `tools/` | The development command (`dev.py`), lints, the parity harness, benchmark and mod-corpus tools, format tools, the landing gate |
| `toolchain/` | Setup scripts that install the pinned compiler, SDK, CMake, Ninja, Rust and dependencies |
| `docs/` | Standing decisions, the simulation and mod rules, reverse-engineering notes (`docs/re/`), the roadmap page |
| `workflow/` | The source of the agent workflow skills |

The standing documents are [docs/DECISIONS.md](docs/DECISIONS.md) (scope, platform, dependencies, port features, build
policy), [docs/SIMULATION.md](docs/SIMULATION.md) (determinism, parity tiers, checksums, behaviour checks) and
[docs/MODS.md](docs/MODS.md) (mod loading and compatibility).

## Performance examples

The simulation runs at 30 ticks per second. The budget is a tick p99 below 16.7 ms (half a tick) and no tick above
33.3 ms. The first battle tick includes one-off setup. Its median came in under 33.3 ms in all five scenes in the
results reported on 2026-12-04.

| First battle tick | Before | After |
| --- | --- | --- |
| Space skirmish (Geonosis) | 43.3 ms | 16.78 ms |
| Campaign space | 51.5 ms | 18.27 ms |
| Campaign space with a station | 63.0 ms | 18.74 ms |
| Land skirmish (Utapau) | 105.7 ms | 28.83 ms |
| Campaign land | 105.1 ms | 27.84 ms |

The first-tick figures are medians of four headless profiler runs. In each 1,500-tick run, zero ticks exceeded 33.33 ms
and the before-and-after simulation checksums matched.
[#1158](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/1158)

Thrawn's Revenge, a much larger mod than base FoC, was the target from 2026-12-08 to 2026-12-10:

| Thrawn's Revenge example | Before | After |
| --- | --- | --- |
| Heavy space battle (`_MP_SPACE_CORE`), 99th-percentile FPS | 13.6 FPS | 30.4 FPS |
| Heavy space battle, simulation tick p99 | 81.0 ms | 36.1 ms |
| 200 vs 200 fleet battle, tick p99 (live-play modes on) ⁶ | 73.7 ms | 20.0 ms |
| Galactic map, in-game ticks over 16.7 ms in 200 frames | 7 | 0 (worst 16.3 ms) |

The heavy space battle figures are from
[#1497](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/1497), whose changes are bit-identical apart from
very large re-order bursts. The galactic figures are from
[#1495](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/1495); only the startup ticks still go over.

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
| Land battle, tick p50 with six workers ⁴ | 2.87–2.92 ms | 1.81–1.86 ms (36% lower) |
| Land battle, tick p50 with the optional dedicated tactical AI thread ⁵ | 11.37 ms | 2.70 ms |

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

⁴ The ranges cover two benchmark rounds with six workers, before and after the tactical AI checksum was parallelised
(reported 2026-11-27).
[#667](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/667)

⁵ The AI gathers production data in one pass per player. Both builds used default workers and had the dedicated
tactical AI thread enabled for all three timed runs. The final rebased build measured 2.73 ms (reported 2026-11-27).
[#747](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/747)

⁶ The live-play modes change space movement, the combat random stream and AI scheduling, so their results differ from
the default mode, but they are identical at 1 and 14 workers.
[#1498](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/pull/1498)

The job system also scales: a large pathfinding search runs 7.9x faster on 8 workers and 12x faster on 15, with
identical results at every worker count.

How these were measured: the engine's own tick profiler (`alamo_headless --profile`) and benchmark scenes, on an AMD
Ryzen 7 7800X3D (8 cores, 16 threads) with a Radeon RX 9070 XT, Windows 11, an MSVC release build, the median of 3 runs
on a quiet machine unless noted. The numbers come from the project's earlier checkout (2026-10-30 to 2026-11-14)
unless a note gives a later date, and compare the port with its own earlier builds. **There is no side-by-side benchmark against the original game yet.**
The measurement log for the earlier checkout, with every table and the fixes that were tried and not shipped, is
[legacy docs/PERFORMANCE.md](https://github.com/Gabriel-Barney/Empire-at-war-vulkan-old/blob/7f911b51f0d12d0d10e8218e726af3d7ace5d9c5/docs/PERFORMANCE.md).

## Roadmap and progress

The [roadmap page](https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/) shows every stage of the road to
playable as a flowchart, with live progress read from the GitHub issues. What is done and what is open is kept there
only, so it is current on every visit. How the roadmap page is kept is under [Roadmap](#roadmap) in the developer guide.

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
| `.\dev.cmd check --preset debug` | Build with Debug assertions enabled in `build\debug\` and run the synthetic suite |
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
| `.\dev.cmd build-report --preset full` | Show where that tree's last build spent its time: wall and CPU seconds, the costliest targets and files (`tools\build_report.py`) |
| `.\dev.cmd launcher` | Build `launcher\target\release\command-center.exe` and stage a copy in `build\bin\command-center.exe` |
| `.\dev.cmd launcher-test` | Run the launcher tests |
| `.\dev.cmd play` | Launch `build\bin\command-center.exe` against `build\bin\alamo_game.exe` (builds missing binaries first; `--build` forces a rebuild; extra args go to Command Center) |
| `.\dev.cmd sync` | Fast-forward local `main` to `origin/main` and rebuild `build\bin\` (`alamo_game`, `alamo_mod_check`, `Play.exe`, `command-center.exe`; `--no-build` skips the rebuild) |

A failed step prints the first meaningful diagnostic, the toolchain and commit, a command that reproduces it, the elapsed time and the log path. Every run's log is in `build\logs\`, and `build\logs\dev-last.json` holds the last result.

Project code compiles with `/WX`. Configure with `-DALAMO_WARNINGS_AS_ERRORS=OFF` to see a warning backlog without stopping.

## Continuous integration

`.github/workflows/landing.yml` runs on every pull request into `main` and reports one required status, `landing`. `tools\landing_gate.py` classifies the changed paths and turns the job results into that status: a skipped, cancelled, failed or missing result of the job a change needs fails it, naming the job. The `landing` job's summary records the pull request's head, its base and the tested merge candidate. A pull request that changes simulation code (`tests\simulation_paths.txt`) needs a `Behaviour:` line in its description, and `landing` fails without one (`docs\SIMULATION.md` "Declared behaviour changes"). The synthetic scenarios' CRC logs are compared with references stored in `tests\goldens\behaviour\`, so a change that moves one fails `landing` unless it regenerates the references (`python -I tools\goldens\behaviour_check.py regen`) and declares the change (`docs\SIMULATION.md` "Behaviour check"). A change to prose only (top-level and `docs\*.md`, `docs\agents\`) runs the doc-reference lint. A change under `launcher\` runs the launcher job instead of the engine build: the pinned MSVC and Rust toolchains, the doc-reference and mod-system lints and `dev.cmd launcher-test`, with the Rust toolchain and the release build's dependencies cached by `main`'s push runs. `launcher\src\testdata\game_flags.json`, which the engine's tests also read, runs both jobs, and every push to `main` runs both. Any other change installs the pinned toolchain without Rust (`2_setup.cmd --engine-only --accept-msvc-license`, cached by the setup scripts' hash), then runs `dev.cmd doctor` and `dev.cmd check` with compiles going through sccache and the tests four at a time (`CTEST_PARALLEL_LEVEL=4`). Only that job runs on Windows; the classification, doc-lint and `landing` jobs run on Ubuntu. Only push runs on `main` save the compiler cache, one entry per commit, and then delete `main`'s older entries; every pull request restores `main`'s newest entry among those for the same sccache version and toolchain setup scripts. A pull request with no such entry builds with the shared PCH instead (about 22 minutes against 37 for a cold sccache build), so every push of a pull request that changes the toolchain builds that way until it lands. Every push to `main` gets its own run, which is never cancelled or replaced by a later push, so every commit on `main` is tested and its run seeds the caches every new pull request starts from. The test results and `build\logs\` are attached to the run. `.github/workflows/nightly.yml` runs the MSVC AddressSanitizer check (`dev.cmd check --preset asan`, build folder `build-asan`: the synthetic suite under ASan) and the MSVC `/analyze` check (`dev.cmd check --preset analyze`, build folder `build-analyze\`) every night and on demand. A finding missing from `tests\analyze_baseline.txt` fails it, and the issue "Nightly checks: last passing" records each check's last passing date and commit. Retail, Vulkan and trace checks stay local (`docs\DECISIONS.md` "Retail and GPU evidence is a recorded local run").

`main` is protected by the repository ruleset "main: landing required". Every change lands through a pull request as one squashed commit, so `main` has a linear history. `landing`, reported by GitHub Actions, must pass on the pull request. The branch does not have to be up to date with `main`: the pull request run tests the branch merged with `main` as it was then, and the run on every push to `main` catches a break between two changes that landed close together (`docs\DECISIONS.md` "Pull requests land squashed without an up-to-date rule"). Force pushes and deleting `main` are blocked, and no one bypasses the ruleset. No approving review is required, because the maintainer cannot approve their own pull request. Work on a branch from the latest `main`, push it, and open a pull request into `main`. `gh pr merge --auto --squash` lands it when `landing` passes, and the branch is deleted after the merge.

To play and test mods directly from the build tree without making a test package, run `.\dev.cmd play` or double-click `build\bin\command-center.exe` (staged by `.\dev.cmd launcher` and `.\dev.cmd sync`). When `command-center.exe` sits next to `alamo_game.exe`, it automatically targets that build instead of an older remembered path. To keep your local `main` checkout and `build\bin\` inline with GitHub after pull requests merge, run `.\dev.cmd sync`.

## Internal packages

`.\dev.cmd package --commit <sha>` builds an internal test package of one exact commit. It refuses a commit other than `HEAD` and a tree with uncommitted or untracked changes. It configures the `package` preset (`build-package\`, Release with PDBs: `docs\DECISIONS.md` "Release symbols"), builds `alamo_game`, `alamo_headless`, `alamo_play` and `alamo_mod_check`, builds Command Center with `cargo build --release --locked` (the pinned Rust toolchain, `toolchain\12_rust.cmd`), and stages the package in `%LOCALAPPDATA%\alamo-dev\packages\` (`--out <folder>` picks another folder outside the checkout):

- `alamo-<sha>\` holds `Play.exe`, `command-center.exe`, `alamo_game.exe`, `alamo_headless.exe`, `alamo_mod_check.exe`, the runtime DLLs (DXC, FFmpeg, FidelityFX, XeSS) and `licenses\`. `licenses\command-center-third-party.txt` is written at package time from `cargo metadata`: every crate Command Center is built from, with its declared licence, repository and the licence files it ships. The folder also holds `MANIFEST.json` (the commit, the toolchain, the dependency versions, and the SHA-256 and size of every file and PDB) and `SHA256SUMS`.

A tester who wants mods, profiles or saves double-clicks `command-center.exe`. On its first run it picks up the `alamo_game.exe` beside it, and it lists mods through the `alamo_mod_check.exe` beside it (`docs\DECISIONS.md` "Command Center ships").

A tester double-clicks `Play.exe`. It finds Forces of Corruption (`game_path.txt` beside it, `ALAMO_FOC_DATA`, the Steam libraries), or asks for the folder once and keeps it in `game_path.txt`. It then starts `alamo_game.exe` with `--game`, writes the game's output to `alamo_game_log.txt`, and offers that log in a message box if the game exits with an error. `alamo_game.exe` started on its own looks for the game itself (`game_path.txt`, Steam, the registry, then the fixed drives) and exits with only a console line if it finds none.
- `alamo-<sha>.zip` is that folder.
- `alamo-<sha>-pdb.zip` holds the PDBs, which never go in the package.

`fxc.exe` and `d3dcompiler_47.dll` are never in it. A listed file missing from the build fails the command and names the file. No game data ships. Packages are for testing and are not published (`docs\DECISIONS.md` "fxc is never packaged").

`.github\workflows\release.yml`, started by hand on `main` (Actions → release → Run workflow; a run from another branch fails at once), runs `dev.cmd package` for that commit on a hosted runner. It attaches `alamo-<sha>.zip`, `alamo-<sha>-pdb.zip` and `SHA256SUMS` to a draft GitHub Release named "Internal build <sha>". Only collaborators can see a draft, and nothing is published. A second job on a fresh runner then downloads that exact package from the draft and runs `python -I tools\package_smoke.py check <zip> --sums SHA256SUMS`, which you can also run locally on a package. It verifies every checksum and the manifest. Then, from the unpacked folder, it checks that `alamo_game --list-flags --json` equals the launcher's copy, and runs `alamo_headless --selfcheck` and the replay with `--check-workers`. A gameplay `--smoke` with game data is a recorded local run on the same package.

## Roadmap

The roadmap page is https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/. It shows the stages and boxes of the road to playable as a flowchart, with each box's GitHub issues, its progress and the open issues that matter most. The page reads the issues live from GitHub, so it is current on every visit.

- **The work** is the GitHub issues. An issue belongs to a box through its `roadmap:<box id>` label (`docs\agents\triage-labels.md`). A box's progress counts its closed issues and the `- [ ]` / `- [x]` checklist items in their bodies. The tier comes from the title's `[T1]`, `[T2]`, `[T3]` or `[no tier]`. An issue labelled `chart-exclude` (a status log or an index of other issues) is listed in its box but not counted.
- **Done** comes from the issues: a box is done when every issue with its label is closed (closed as not planned doesn't count), so finishing work needs no edit to the chart or to this README. A box with no issues is done only when the chart says `"done": true`.
- **The chart** lists the stages, the boxes in each stage and the arrows between boxes. A solid arrow means the earlier box is needed first, and a dashed one means it feeds into the later box. It lives in the one open issue labelled `roadmap-chart`, as a `json` block in its body, and the page reads it live with the other issues. So adding a box or changing a note is an issue edit, not a pull request. Run `python -I tools\roadmap_flow.py pull chart.json`, edit the file, then `python -I tools\roadmap_flow.py push chart.json`. `push` checks the chart, writes it to the issue, creates the `roadmap:<box id>` label of any new box and updates the description of any label whose box was renamed. If a hand edit on GitHub breaks the JSON, the page keeps showing the last chart it read, with a notice.
- **Publishing:** GitHub Pages publishes `main` as it is, so only a change to the page itself (`docs\roadmap\index.html`) needs a pull request.
- **A downloaded copy:** `index.html` opened from disk works too, since it reads everything from the GitHub API.
- **Without network:** to view the page locally, serve the folder with `python -m http.server` and add `?issues=<file>` to read a saved copy of the issue list (the page source says how to make one). Unsigned GitHub reads are limited to 60 an hour per address, and reading every issue takes one request per 100 issues and pull requests. So the page reuses its last read for five minutes, then reads only the issues changed since (usually one request), and reads everything again once a day. When GitHub refuses a read, the page shows its last copy under a red notice that says when it was read.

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

Claude Code also loads these checked-in files:

| File | What it adds |
| --- | --- |
| `.claude/settings.json` | Two hooks (`tools/claude_hooks.py`): an edit to a generated skill under `.claude/skills/eaw-*` or `.agents/skills/eaw-*`, or to `workflow/skills/upstream/`, is refused with the source to edit instead, and an edit under `workflow/skills/` reruns `tools/skills.py generate`. |
| `.claude/agents/` | `dev-check-runner` runs a `dev.cmd` command and returns only the outcome and first diagnostic from `build\logs\dev-last.json`. `vulkan-sync-reviewer` reviews Vulkan-path diffs for barrier, semaphore and lifetime hazards against the `engine/rhi` contracts. |
| `.mcp.json` | Documentation servers: Microsoft Learn (MSVC diagnostics, Windows APIs) and context7 (Vulkan, VMA and other library docs). Claude Code asks once before using them. |

The clangd and rust-analyzer language-server plugins (Anthropic plugin directory) give Claude code navigation. clangd
reads `build\compile_commands.json`, which `dev.cmd configure` writes, and needs `clangd` on `PATH`.
