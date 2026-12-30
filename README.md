<div align="center">

# Empire at War Vulkan

**A new engine for *Star Wars: Empire at War – Forces of Corruption*, written from scratch.**<br>
C++20 · Vulkan renderer · 64-bit Windows · deterministic multi-threaded simulation · runs real mods

[![landing](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/actions/workflows/landing.yml/badge.svg?branch=main)](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/actions/workflows/landing.yml?query=branch%3Amain)
[![nightly](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/actions/workflows/nightly.yml/badge.svg)](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/actions/workflows/nightly.yml)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)
![Vulkan 1.3](https://img.shields.io/badge/Vulkan-1.3-AC162C?logo=vulkan&logoColor=white)
![Windows x64](https://img.shields.io/badge/Windows-x64-0078D4)
[![Public domain](https://img.shields.io/badge/license-Unlicense-blue)](LICENSE)

[Status](#project-status) ·
[Features](#improvements-over-the-original) ·
[Getting started](#getting-started) ·
[Architecture](#architecture) ·
[Roadmap](https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/) ·
[Development](docs/DEVELOPMENT.md)

</div>

> [!IMPORTANT]
> **AI disclaimer.** This project is built mostly by AI coding agents (Claude Code and OpenAI Codex), directed by one
> human maintainer. The engine code, tests, tools and documentation are largely AI-written. Every change must pass the
> automated build and test checks before it lands, but not every line has been reviewed by a person. Expect mistakes,
> and please report them as issues.

Empire at War Vulkan reads the game files of your installed copy and aims to play exactly like the original, while
adding modern graphics options, smoother performance, better mod support and some optional quality-of-life features.

- **You need your own copy of the game.** No game files are included or ever committed.
- **Unofficial.** This is a fan project. It is not affiliated with or endorsed by Petroglyph, Lucasfilm, LucasArts,
  Disney or Electronic Arts.
- **Forks are welcome.** The project is public domain (see [LICENSE](LICENSE)), so you can fork it, change it and
  build on it for any purpose without asking.

## Project status

**Feature-complete for base Forces of Corruption, now in the parity, mod-audit and performance stage.** As of
18 December 2026 the project has over 1,000 merged changes and almost every box on the
[roadmap](https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/) is closed. Work since 11 December:

- **Thrawn's Revenge parity.** The side-by-side comparison with retail drove fixes to space entry and reinforcements,
  fleet movement and firing positions, campaign AI fleet quotas, auto-resolve, galactic HUD layout and tactical speed
  controls. A second round of reported differences is open.
- **Fall of the Republic** now starts Galactic Conquest, with retail's difficulty and year selection.
- **Mod audit.** New tooling sweeps every unit type, ability and story event of a mod, compares Lua call shapes and
  data readers with retail, and files what it finds. The second audit pass closed 13 of 13 tickets; its leads are
  open issues.
- **Performance.** Parallel AI planning, Lua and object fast paths, asynchronous particle, model and audio loading,
  saved Vulkan pipeline caches, and a built-in per-mode profiler with live GPU timers and Perfetto export.
- **Simulation thread trial.** Milestones A, S and B of moving the simulation off the render thread are done: the
  overlap is measured, a reduced space replay proves it, and presentation no longer reads live session state.
- **Main-menu battles** fly smoothly and keep map switches covered.

| Area | What works today |
| --- | --- |
| Galactic conquest | Economy, production, fleets, travel, the galactic AI, corruption and the Underworld, hero abilities and victory rules |
| Tactical battles | Space and land battles play through to an outcome, with abilities, hardpoints, garrisons, hangars, fog of war, reinforcements, weather and the tactical AI |
| Maps and camera | Skirmish and campaign maps, and the reworked tactical camera with its optional Tactical 360 mode |
| Story campaigns | Story scripts, movies, tutorials and campaign endings |
| Saves and replays | Save and load across galactic conquest, battles, AI and every Lua VM, plus replays of recorded orders. Saves still load after a mod adds, removes or reorders object types |
| Scripting and audio | Lua 5.0.2 with the game's script API; music, 3D sound, voices and UI sounds on their retail triggers |
| Front end | The retail HUD, menus and UI art, animated main-menu battles, skirmish setup, the mod picker and the Command Center launcher |

Still in progress:

- The second round of Thrawn's Revenge differences: selling units, ground battles from Galactic Conquest, fighter
  auto-engage, Hunt, the results screen, camera feel and a few HUD details.
- Fall of the Republic's main-menu battles: lighting, colours and camera.
- Mod-audit leads: Lua bindings whose return values differ from retail, targeting validity and a few units the sweep
  could not move or kill.
- Milestones C to E of the simulation thread trial (full replay, opt-in live space play, then other modes). Inline
  simulation stays the default until each mode qualifies.
- GPU-side renderer optimisations.
- The milestone tier-2 parity check against the retail game. One skirmish metric is outside retail's range.
- Removing the optional Fleet Groups feature, and interactive QA leftovers from the 4K and galactic playtests.

The [roadmap page](https://gabriel-barney.github.io/Empire-at-war-Vulkan/docs/roadmap/) reads its progress live from
the GitHub issues, so what is done and what is open is kept there only.

## Improvements over the original

### Graphics and display

| Feature | What it does |
| --- | --- |
| Vulkan renderer | Replaces the original Direct3D 9 renderer. The game's own shaders are translated to SPIR-V, so effects look the way they did |
| Smooth motion at any refresh rate | The view blends between simulation steps, so motion is smooth at 144 Hz and beyond instead of stepping at 30 Hz |
| Anti-aliasing | Off, SMAA, TAA, or MSAA 2x / 4x / 8x |
| Upscaling | AMD FSR 4.1 / 3.1 and Intel XeSS Super Resolution, falling back to TAA where the GPU or driver lacks them |
| Ambient occlusion | Ground truth ambient occlusion (GTAO) for land battles: contact shading under units and at building bases |
| Display | Exclusive fullscreen, borderless fullscreen or windowed, at any resolution the monitor offers; standard or low-latency V-sync; a frame-rate cap from 20 to 500 fps; anisotropic filtering up to 16x |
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
| Mission holocron | Opens by itself at the start of a new campaign instead of only flashing its button |

### Mods

Mods load through the same mechanisms the original uses. The engine finds them from command-line switches, mod
folders and your Steam Workshop subscriptions, and stacks them in a defined order. It is native 64-bit, so large mods
are not held to the original's 32-bit memory space, and it has no mod-specific code. A mod that uses something the
engine cannot load gets a load report instead of a crash. The rules are in [docs/MODS.md](docs/MODS.md).

Four large mods are the reference set the engine is graded against:

| Mod | Steam Workshop | State |
| --- | --- | --- |
| Thrawn's Revenge | [1125571106](https://steamcommunity.com/sharedfiles/filedetails/?id=1125571106) | G3. Checked against retail side by side; the first round of differences is fixed and a second is open |
| Fall of the Republic | [1976399102](https://steamcommunity.com/sharedfiles/filedetails/?id=1976399102) | G3. Galactic Conquest now starts; main-menu battle visuals still differ |
| EAW-Remake | [1770851727](https://steamcommunity.com/sharedfiles/filedetails/?id=1770851727) | G3 |
| Age of Legends | [1463042552](https://steamcommunity.com/sharedfiles/filedetails/?id=1463042552) | G3 |

G3 ("Plays") means the mod loads with no errors and its skirmish, campaign and smoke runs pass. G4 ("Matches") adds
agreement with retail runs of the same mod, and those runs are in progress (`docs/MODS.md "Compatibility grades"`).

### Command Center launcher

A separate launcher (Rust) that starts the game with profiles, mods, Steam Workshop items, saves, graphics options and
diagnostics. It reads Workshop state from Steam's own files and contains no Valve code.

## Getting started

There are no public downloads yet, so for now you build the port from source. You need 64-bit Windows, a graphics
card with a Vulkan 1.3 driver, an installed copy of Empire at War: Forces of Corruption, Git, and 64-bit Python 3.10
or newer. Then, in PowerShell:

```powershell
git clone https://github.com/Gabriel-Barney/Empire-at-war-Vulkan.git
cd Empire-at-war-Vulkan
.\toolchain\2_setup.cmd
.\dev.cmd play
```

`2_setup.cmd` downloads the pinned compiler, Windows SDK, CMake, Ninja, Rust and the engine's dependencies into
`toolchain\`, and prompts for the Microsoft license when it installs the MSVC libraries. `dev.cmd play` builds whatever is missing,
then opens the Command Center launcher. The game looks for your installation by itself (Steam, the registry, then the
fixed drives).

Everything else, from running the tests to pointing the engine at a game folder, is in
[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

## Goals

Each goal is a rule the code is held to, not only an aim. Where a goal has a check, the check runs in CI.

- **Play like the original.** Base Forces of Corruption is the measuring stick: the same formulas and constants, the
  same XML and Lua reading, the same feel. Retail bugs that balance or mods rely on are kept on purpose.
- **A modern renderer.** Everything graphical is presentation only: the simulation never reads it.
- **Use every core and stay smooth.** The simulation gives identical results for any number of worker threads, and
  long AI and pathfinding work runs as background jobs so no single tick stalls.
- **Run mods without special cases.** A gap a mod exposes is fixed as a general mechanism, never as "if this is
  mod X".
- **Optional quality of life.** A port feature never changes the results of the original rules, and it goes through
  the recorded command stream so replays stay valid.
- **Tested and reproducible.** A fixed 30-tick-per-second simulation with a per-tick checksum, saves, replays and a
  large automated test suite. A change that moves simulation results has to say so.

**Out of scope:** multiplayer, platforms other than Windows x64, compilers other than the pinned clang-cl, and loading the original
game's save files.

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

The detail of each layer, the executables and the refactor phases are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## How correctness is checked

Parity with base Forces of Corruption is judged by behaviour, not by matching the retail game's checksums bit for bit.
Every difference is marked `[port]` in the code, with the reason and the tier that shows it is harmless
(`docs/SIMULATION.md "Parity tiers"`).

| Tier | What | How it is checked |
| --- | --- | --- |
| 1, exact | What a player or modder sees or relies on: formulas, constants, XML and Lua reading, visible unit states, feel | Specs from reverse-engineering notes (`docs/re/`), unit tests, and play by a person |
| 2, statistical | What randomness drives: AI decisions, battle and auto-resolve outcomes, campaign flow | The parity harness (`tools/parity`) compares the port's distribution over many seeds with retail's |
| 3, free | Internals: data structures, threading, memory layout, algorithms, save format | Allowed to differ, as long as tiers 1 and 2 hold |

On top of the tiers, CI compares the checkpoint checksums of synthetic scenarios with stored references, and a pull
request that moves one has to say so. The same scenarios must give identical checksums at different worker counts.
An AddressSanitizer build and clang-tidy run nightly. Tests that need the game's data or a GPU run locally and
are recorded on the pull request.

## Repository layout

| Path | Contents |
| --- | --- |
| `engine/` | The C++20 engine: one folder per module, and the hosts in `engine/apps/` |
| `launcher/` | The Command Center launcher (Rust, egui) |
| `tests/` | Suite lists, required-test lists, quarantine, and the stored behaviour references |
| `tools/` | The development command (`dev.py`), lints, the parity harness, benchmark and mod-corpus tools, format tools, the landing gate |
| `toolchain/` | Setup scripts that install the pinned compiler, SDK, CMake, Ninja, Rust and dependencies |
| `docs/` | The documents below, reverse-engineering notes (`docs/re/`) and the roadmap page |
| `workflow/` | The source of the agent workflow skills |

| Document | Holds |
| --- | --- |
| [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) | Building, testing, continuous integration, packages, game data and agent setup |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | The detail of each engine layer |
| [docs/DECISIONS.md](docs/DECISIONS.md) | Standing decisions: scope, platform, dependencies, port features, build policy |
| [docs/SIMULATION.md](docs/SIMULATION.md) | Determinism, parity tiers, checksums, behaviour checks |
| [docs/MODS.md](docs/MODS.md) | Mod loading and compatibility |

## Forks and contributions

Bug reports and ideas are welcome as [issues](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues). The code
is public domain under [the Unlicense](LICENSE), so a fork needs no permission or credit, though a link back is
appreciated. If you fork it, keep game files out of your repository: the game's assets, and anything extracted or
converted from them, belong to their owners.
