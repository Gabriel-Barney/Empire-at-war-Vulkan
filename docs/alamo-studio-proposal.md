# Alamo Studio
## A developer front end for Empire at War Vulkan

**Design proposal · 13 December 2026 · source baseline `b3994f1e` · pending review**

[Delivery roadmap](alamo-studio-roadmap.md) · [Implementation guide](alamo-studio-implementation.md) · [Viewport research](research/alamo-studio-viewport.md)

**Recommendation.** Fund one experiment first. Can a maintainer open a known space battle, find the right object, see what changed on a single tick and hand the same case to someone else? If Studio makes that faster without changing the simulation, keep building it. Treat authoring tools as a later investment with their own justification.

The proposed product is a Windows x64 developer executable, `alamo_studio.exe`. It hosts a local engine session. It does not attach to another running game. The player still starts the game through Play or Command Center. The first usable release is an inspector with a live viewport. The long-term opportunity is a modding workspace built on the very same loaders and validators.

### Decision requested

| Question | Recommendation | Consequence of deferring |
|---|---|---|
| Does this belong in the current parity effort? | Authorize a narrow exception for the measurement and read-only inspection pilot only. Revisit after a real investigation. | Keep the design on file. Use existing session, benchmark and capture tools. |
| Which UI dependency? | Evaluate a pinned Dear ImGui docking revision with one native window. Require explicit approval before bringing it into the tree. | The session experiment can run without a GUI once scope is approved. |
| Who gets it? | Developers building locally. Keep Studio out of player packages. | A public SDK needs a separate support, licensing and distribution decision. |
| When can it write content? | Require a separate review after read-only QA proves useful. | Inspection, capture and reproduction remain available without edits. |

[Standing decisions](DECISIONS.md) reserve work for parity tiers 1 and 2 except for named exceptions, require approval for dependencies and give Gabriel ownership of durable decisions. Studio has no dedicated exception in the reviewed baseline. This draft grants none. The proposed sequence below is conditional. No issue, delivery date or staffing commitment is implied.

## The problem to solve

A tester sees a ship in the wrong place or with an unexpected appearance. The screenshot shows the symptom. The explanation could live in the effective mod stack, the resolved definition, a simulation update, the camera, or the renderer. Today each has useful tools, but the maintainer must connect a particular object in a particular frame to the inputs that produced it.

Studio should keep those facts together. Its fundamental unit of work is **a reproducible investigation**. A case identifies the build, content, starting state, commands and observation point. A workspace remembers how the developer looked at it. Moving a panel, filtering the outliner or orbiting the camera must never change the case's simulation results.

### Who benefits

- **Maintainer.** Shorten the path from a report to a failing check. Retain enough evidence to tell if a fix addressed the original problem.
- **QA tester.** Reopen a case and distinguish an input mismatch from a real regression. Avoid redistributing game data.
- **Rendering developer.** Compare a clean frame with one controlled rendering change, at a known camera and tick.
- **Mod author.** Explain which file won and what the engine loaded. Later, try a change in an isolated workspace.
- **Coding agent.** Run a bounded case and receive machine-readable evidence using the same session rules as the desktop.

### What already exists

| Existing investment | Studio's responsibility |
|---|---|
| [Command Center](../launcher/src/pages) handles profiles, saves, mods, graphics, unit and campaign browsing | Start at a running or reproducible engine state. Leave installation, Workshop and profile management with the launcher. |
| [Game session](../engine/apps/game/include/alamo/game/game_session.hpp) and [headless game benchmarks](../engine/apps/headless/bench_game.cpp) | Drive the real session, reuse its save checks and record the outcome. |
| [Battle read view](../engine/apps/sim/include/alamo/sim/battle_read_view.hpp) and [world picking](../engine/apps/game/include/alamo/game/world_pick.hpp) | Bind a selection to one battle and copy observations between ticks. |
| [Game rendering](../engine/apps/game/app/game_render.hpp) | Share the world rendering path. Own editor layout, input and diagnostic overlays. |
| [VFS](../engine/vfs/include/alamo/vfs/vfs.hpp) and [mod compatibility rules](MODS.md) | Explain the loader's actual choices and preserve its warnings. |
| [Simulation checks](SIMULATION.md) and [benchmark recipes](../tests/benchmark) | Surface existing logs, comparison conditions and the first divergence. |

## An investigation from start to finish

**Example question.** A modded ship appears at the wrong scale. Is the wrong model being loaded, or is the correct model being drawn differently?

1. Open a saved game-session case with its command recording. Studio displays the requested and actual stack, fingerprint, seed, starting tick and any load warnings. A missing layer blocks verified comparison.
2. Run to the event, hold the session and select the ship. The outliner highlights its gameplay ID. The inspector shows its committed position and effective type. A separate visual section identifies the selected model when known.
3. Follow the virtual model path. Inspect the winning loose file or archive and any lower-priority copies. If the engine cannot identify the XML field's source, display **Unknown**. File resolution alone cannot prove inheritance.
4. Save the camera and capture a clean frame. Toggle a diagnostic overlay in a second capture. Both images carry the same session tick and distinct presentation settings. Neither image includes editor chrome unless requested.
5. Reopen the unmodified case in a fresh process. Verify the per-tick checksums through the observation point. Compare the visual result separately. Matching simulation checksums cannot establish image correctness.
6. Export a small report containing the case description, differences, warnings and evidence references. The recipient supplies their own installed content. A local save or screenshot stays local unless deliberately shared.

This example describes the **QA milestone**. The first pilot stops after locating the ship, inspecting its state and demonstrating repeatable stepping. Detailed asset provenance and comparative capture come later.

## Workspace design

```text
 File   Case   View   Capture   Tools                     Layout   Help
 Space fixture  |  Hold   Step   Run   1×   |  Tick 1240  |  Verified inputs
 ┌───────────────────┬────────────────────────────────┬─────────────────────┐
 │ Objects      Find │ Space • camera A               │ Selection   #42     │
 │ ▾ Player 0        │                                │ At tick 1240        │
 │   Frigate    #17  │                                │ Type   GS_Frigate   │
 │ ▾ Player 1        │       Live Vulkan world        │ Owner  1            │
 │   Frigate    #42  │                                │ Position  …         │
 │   Corvette   #58  │                                │ Health    …         │
 │                   │                                │ Shield    …         │
 │ Show hidden   off │                                │ Follow   Pin values │
 ├───────────────────┴────────────────────────────────┴─────────────────────┤
 │ Diagnostics  |  Timeline  |  Assets  |  Profiler  |  Case differences    │
 │ 1239 ────────────────────── 1240 ● ─────────────────────── 1241          │
 └─────────────────────────────────────────────────────────────────────────┘
 Held • game running normally • battle tick 96 • GPU timing unavailable
```

Illustrative values and eventual layout. The pilot needs only the session bar, object list, scene, inspector and diagnostics.

- **Session bar.** Always show observed host tick, case name, transport state and comparison status. Put the local battle tick beside its label. Show the last completed tick while advancing. A queued step has no effect on the displayed counter until it completes.
- **Outliner.** Search by ID or type. Group by owner. Default to combat units in the current battle and say so. Preserve selection across filters with a visible “selection filtered” cue. A destroyed object becomes a pinned historical observation, never an accidental selection of another unit.
- **Viewport.** Orbit, pan, zoom and focus. Clicking the world selects only. Distinguish developer visibility from player visibility. A selection highlight is an optional overlay. Keep clean capture independent of panel arrangement.
- **Inspector.** Separate effective definition, live state and rendering. Show units, unavailable fields and age. Pin values at a tick, advance, then show old and new values side by side. Preserve raw values behind rounded displays.
- **Diagnostics.** Group repeated messages by code, virtual path and layer. Show count, first and last occurrence. A warning links to the object or file if the relationship is known.
- **Interaction.** Provide keyboard access to search, step and focus, suppress shortcuts during text entry, cancel camera drags on focus loss and offer a reset layout action. Use text as well as color for failure states. Test high DPI and narrow windows before adding detachable panels.

## Product requirements

| ID | User story | Acceptance example |
|---|---|---|
| S01 | As a developer I want one known scene so I can tell whether my build works. | A synthetic test opens without retail data. A named local scene exercises real assets separately. |
| S02 | As a tester I want to know what actually loaded so I can trust a comparison. | Removing one required mod identifies the mismatch before verified playback. |
| S03 | As a developer I want to find a unit by ID so I can inspect crowded scenes. | Two units of the same type have distinct rows. Picking and row selection agree. |
| S04 | As a developer I want to hold and advance time so I can isolate a transition. | Redrawing 100 times advances zero ticks. One accepted step advances exactly one. |
| S05 | As a tester I want to preserve an observation after an object disappears. | A pinned row retains its tick and values. Live actions are disabled. |
| S06 | As a maintainer I want an independent reproduction so I can verify a report. | Reopening the case yields the same CRC sequence or a specific mismatch. |
| S07 | As a graphics developer I want comparable images so I can isolate a visual defect. | A camera or resolution change appears in the comparison report. |
| S08 | As a mod author I want to trace a resource so I can explain an override. | The winner and the next copy match VFS order on a layered fixture. |
| S09 | As a performance investigator I want to distinguish tool cost from game cost. | A sample separates simulation, scene, editor and GPU timing where available. |
| S10 | As an agent I want a repeatable batch run so I can check a fix. | A bounded request returns structured output and a stable failure category. |
| S11 | As a tester I want to vary one scenario input so I can reduce a failure. | A derived case records its parent, change and new comparison baseline. |
| S12 | As a script author I want the last relevant event so I can locate a script fault. | Existing diagnostics identify VM context and tick where available. Reading them leaves CRCs unchanged. |
| S13 | As a content author I want to preview an edit safely. | Invalid XML leaves the previous preview and source installation intact. |
| S14 | As a map author I want to test a placement in the engine. | A proposed placement survives export and reload in a supported test map. |
| S15 | As a player I want the same game build and startup experience. | A clean player package has no Studio module, settings or GUI dependency. |

## Architecture and alternatives

```text
 Command Center ──starts──► alamo_game           alamo_headless
                                 │                      │
                         existing game host       game-host cases
                                 └──────────┬───────────┘
                                            ▼
 Studio desktop ──► Studio session ──► alamo_game_core ──► simulation
        │                  ▲                    │
        │            batch case runner       data / VFS
        ▼
 shared world rendering ──► renderer ──► RHI
```

The arrows show use. Studio owns the tools. Game code has no dependency on Studio. The GUI and batch runner share one session interface. Data access and presentation stay with their existing owners. The most expensive unknown is how much game-specific rendering can be shared without bringing along menu, HUD and input assumptions.

| Option | Benefit | Cost and decision |
|---|---|---|
| Extend Command Center | Existing Rust desktop and profiles | Live C++ inspection would need a process protocol or change the launcher independence rule. Retain it for launch workflows. |
| Embed tools in the game | Quick access to the exact frame | Input, release isolation and accidental state writes become harder to verify. Keep targeted game probes for problems Studio cannot reproduce. |
| Use a separate C++ host | Direct engine access, synthetic testing, isolated distribution | Requires explicit work to share scene preparation. Preferred if the viewport experiment passes. |
| Build a report viewer only | Useful even if rendering cannot be shared | Limited interactive diagnosis. Keep this as the fallback if the experiment fails. |

### Constraints that determine the design

1. A developer hold controls when the host calls the next tick. Gameplay pause, AI scheduling, Lua GC and replay commands retain their existing semantics.
2. Studio owns no second XML resolver, simulation loop implementation, save format or material translation system. A case references supported inputs. Studio preferences live outside saves.
3. A cold restart from known inputs is the first rewind mechanism. Arbitrary memory snapshots, reverse simulation and live mutation of active objects are excluded.
4. Real retail comparisons use separate retail and port runs under [the capture rules](MODS.md#comparing-retail-and-the-port). Studio observations can explain a discrepancy. They cannot replace that evidence.
5. Editing begins in a disposable development workspace. Steam, Workshop, base data and archives stay read-only. A general map editor, campaign designer, interactive Lua debugger and public SDK each need evidence of demand and a separate feasibility review.

## How to decide whether it paid off

Before development, time three recurring tasks with current tools. Find a unit at a specified tick, explain a mod override, and reproduce a visual discrepancy with matching inputs. Save the input descriptions, operator, hardware, build configuration, setup time, investigation time, manual restarts and outcome. Repeat each task three times once its corresponding feature exists. Alternate tool order and report medians and failures. Do not compare a warm Studio run with a cold game start.

**Proposed continuation threshold.** The pilot must preserve every checked tick, leave player packaging unchanged and complete the unit investigation end to end. Aim for at least a 30% reduction in median hands-on time on two of the three tasks by the QA review. This is a decision target, not a measured gain. If only one task improves, keep that capability and reassess the next phase. If no task improves, stop expanding the UI.

The [roadmap](alamo-studio-roadmap.md) turns those decisions into small demonstrations. The [implementation guide](alamo-studio-implementation.md) describes how to build and verify them.
