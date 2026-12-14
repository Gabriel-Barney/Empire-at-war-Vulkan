# Architecture

The overview and the module diagram are in the [README](../README.md#architecture). This file holds the detail of each
layer. The rules themselves are in `docs/SIMULATION.md` (determinism, parity tiers, checksums), `docs/MODS.md` (mod
loading) and `docs/DECISIONS.md` (scope, platform, dependencies).

## The simulation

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

## Data and mods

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

## Rendering and presentation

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

## Executables

| Program | What it is for |
| --- | --- |
| `alamo_game` | The game: window, input, renderer, audio, front end and saves |
| `alamo_headless` | The simulation without a window: scripted battles and campaigns, AI runs, save round trips, CRC traces, benchmarks and self-checks |
| `Play.exe` | A tester's entry point in an internal package: finds the game and starts `alamo_game` |
| Command Center | The Rust launcher in `launcher/`: profiles, mods, Workshop items, saves, graphics options, diagnostics |
| Format tools | `megtool` (MEG archives), `alo2gltf` (models and animations to glTF) and others in `tools/formats/` |

Every third-party dependency needs the maintainer's approval and is pinned by exact version and SHA-256
(`docs/DECISIONS.md "Approved third-party dependencies"`).

## Ongoing architecture work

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

The [maintainability roadmap](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1680) moved state
to owners inside `TacticalBattle` and out of `App`. The class headers keep storage in construction order.
Topic includes inside a class declare methods and nested types. The save ledger reads the expanded declarations
and checks that the includes introduce no storage.

At #1705, `TacticalBattle` has 58 fields and 11 direct includers, and `App` has 48 fields and 18 direct
includers. The largest production engine header has 983 lines. Nine files exceed 1,500 lines, none exceeds
3,000 and there are no numbered `_partN` sources. The [measurements](CODE_HEALTH.md#maintainability-roadmap)
and [limits enforced in landing](DEVELOPMENT.md#size-and-coupling-budgets) cover first-party engine C++.

## Benchmark and live-play modes

- A repeatable benchmark with fixed saves, recorded orders and a scripted camera, run from the command line or from the
  benchmark GUI in `tools/benchmark/` (median, p99 and worst frame time per scene).
- Optional live-play modes for big space battles: navgrid steering, parallel hardpoint combat and amortized AI
  scheduling. They are on in normal play and off in tests, benchmarks and smoke runs, which stay bit-exact.
