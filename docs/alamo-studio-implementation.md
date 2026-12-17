# Implementing Alamo Studio

[Proposal](alamo-studio-proposal.md) · [Roadmap and slice IDs](alamo-studio-roadmap.md) · [Viewport research](research/alamo-studio-viewport.md)

**Engineering design, baseline `b3994f1e`.** The source links describe the existing engine. Studio targets, files, types, JSON and switches below are proposals. The pseudocode illustrates contracts. It has not been compiled. Nothing in this guide requires a new save version, a new gameplay command or a changed golden.

| If you are working on… | Start here |
|---|---|
| The first experiment | [Baseline](#2-establish-a-baseline-before-adding-targets) and [build graph](#3-add-the-smallest-useful-build-graph) |
| Simulation correctness | [Session ownership](#4-session-interface-and-ownership), [stepping](#5-exact-stepping-and-time-control) and [selection](#6-read-only-observation-and-selection) |
| The desktop | [Viewport and input](#7-host-the-real-viewport) |
| Automated reproduction | [Case format and runner](#8-reproducible-cases-and-agent-access) |
| Diagnostics and modding | [QA tools](#9-implement-the-qa-tools-in-dependency-order) and [editing](#10-move-from-preview-to-editing) |
| Reviewing a change | [Verification matrix](#11-verification-and-handoff) |

## 1. Preplanning record

**Affected.** Windows x64 MSVC C++20 application assembly, optional UI dependency setup, existing game-session startup, read-only presentation, possible sharing of game rendering and Win32 event handling, local test classification and packaging isolation. Preserve the public gameplay, mod loading, replay, save and deterministic simulation contracts. No launcher change is required.

**Checked.** [Game target graph](../engine/apps/game/CMakeLists.txt), [headless session adapter](../engine/apps/headless/bench_game.cpp), [simulation rules](SIMULATION.md), [mod loading](MODS.md), [development gates](DEVELOPMENT.md), [standing decisions](DECISIONS.md) and the code linked below. The game core is reusable. The complete game viewport is compiled into the game executable. An embedded battle panel has not been demonstrated.

**Test seams.** Prefer an end-to-end synthetic `GameSession` through the proposed Studio session interface. Use [StubBattleView](../engine/test_support/include/alamo/test/stub_battle_view.hpp) for missing or disappearing objects. Use the existing game presentation checks and a real Vulkan run for claims about rendering. The input transform and case validator can be tested without a GPU.

**Open decisions.** Scope exception, GUI dependency and eventual write/distribution authority. The proposal recommends decisions without applying them. Confirm the session interface and the two feasibility results before widening shared interfaces.

**Blockers.** None for this design. Resolve scope before starting implementation and dependency approval before the GUI experiment. When an issue is authorized, check this record against the then-current code and post the updated preplanning record there under [the project workflow](agents/preplanning.md).

## 2. Establish a baseline before adding targets

Read the [synthetic session tests](../engine/apps/game/tests/test_game_session.cpp). Locate the `GS_SPACE` setup, the point at which a tactical battle exists, the recorded orders and the CRC comparison. Pick an observation tick from a run. Avoid hard-coding that an arbitrary tick is always in battle.

Run existing checks from the repository root, using the PowerShell quoting convention in [Development](DEVELOPMENT.md).

```powershell
.\dev.cmd check --target alamo_game_session_tests
.\dev.cmd check --target alamo_game_sim_gate_tests
.\dev.cmd check --target alamo_game_world_pick_tests
.\dev.cmd check --target alamo_game_open_tests
.\dev.cmd build alamo_headless
.\dev.cmd test -R '"alamo_headless_replay_golden|alamo_game_host_reads_lint"'
```

For the first local rendered case, inspect [game-host benchmark assembly](../engine/apps/game/app/app_bench_scenario.cpp) and the [benchmark fixture setup](../engine/apps/CMakeLists.txt). Use a materialized game-host scene such as `space_battle_game` if available. A committed recipe alone may lack the generated save and orders. A plain headless scenario and a game-host save can require different loaders. Refuse an unsupported host kind explicitly.

Record which baseline checks ran, skipped or failed. For each case store the full input description and a run with observation disabled. Keep the original CRC records. The same final checksum can conceal an earlier divergence.

## 3. Add the smallest useful build graph

Introduce each folder when its first consumer exists.

```text
engine/apps/studio/
  CMakeLists.txt
  session/      case validation, session lifetime, transport, owned observations
  desktop/      native host, GUI backend, panel layout, scene input
  batch/        bounded local runner and result writer
  tests/        case, transport, snapshot, desktop smoke tests
build/studio/   local cases, logs, screenshots and disposable authoring workspaces
```

1. Add the Studio subdirectory after the game subdirectory in [apps CMake](../engine/apps/CMakeLists.txt) when `alamo_game_core` exists. Start with a standard C++ `alamo_studio_session` target linked to `alamo_game_core` and project flags. Let the existing transitive links provide the simulation and game-data setup. Add `alamo_test_support` only to tests.
2. Register `alamo_studio_session_tests` as data-free. Keep this check available to normal synthetic CI independently of the desktop dependency. Share only the necessary fixture builder from the current test if a second caller justifies extraction. Never include another test's translation unit.
3. Define `alamo_studio` as an optional development target, excluded from the default player build. When the approved GUI source is present, make it explicitly buildable with `dev.cmd build alamo_studio`. Keep dependency setup optional for ordinary checkouts. Report a specific missing prerequisite when requested.
4. Under [approved dependency rules](DECISIONS.md#approved-third-party-dependencies), pin a reviewed docking revision and archive SHA-256, retain its license, verify setup through the project toolchain and compile only its required core and Win32/Vulkan backend files. Keep includes and definitions private to the desktop target. Do not link it to game, headless, simulation or RHI.
5. Add `alamo_studio_batch` only in H when a second caller needs the session. Keep it independent of Win32 GUI and Vulkan initialization. Build the GPU smoke executable explicitly in the optional test setup before running its suite. Verify that the default suite never schedules a missing executable.
6. Check the normal player package file list and binary dependencies on a clean build. No GUI sources, DLLs, font caches, layouts or Studio configuration should be required by game startup. Preserve [Command Center's separation](DECISIONS.md#command-center-launcher).

Avoid a new global services registry, generic reflection system or editor plug-in interface. The first useful change is a test that can observe a running session.

## 4. Session interface and ownership

Keep one session owner on the thread driving ticks. Panels receive data with value semantics. The following operations are the proposed common interface for the desktop and batch caller.

| Operation | Result | Failure behavior |
|---|---|---|
| `open(case)` | Validated inputs, initial tick and held observation | Return diagnostics and discard incomplete state |
| `advance(request)` | Actual number of completed ticks, stop reason, last committed tick | Never silently consume a failed step |
| `observe(selection)` | Owned rows and optional detail from the current tick | Missing detail is explicit. No implicit reselection |
| `restart()` | Fresh session, new identity and same verified inputs | Revalidate inputs before claiming comparability |
| `close()` | Released session and invalidated outstanding results | Repeated close is harmless |

The desktop owns camera, panel layout, image export and UI history. A batch request cannot depend on panel state. Read the same underlying inputs in both paths.

### Startup and destruction

- Resolve content through [open_game_data](../engine/apps/game/open/include/alamo/game/open_game_data.hpp). Invoke existing mod resolution and collect the normal load report. Use a fresh process for a new mod stack. Do not attempt to replace cached definitions beneath live sessions.
- For a new case build a supported [SessionSpec](../engine/apps/game/include/alamo/game/session_spec.hpp) and start a real [GameSession](../engine/apps/game/include/alamo/game/game_session.hpp). Record the actual seed. Restart uses that seed. “New variation” creates a distinct case.
- For a compatible port save prefer the existing `load_game` helper with `allow_different_data` false. Follow [bench_game.cpp](../engine/apps/headless/bench_game.cpp) if the game-host benchmark requires `spec_from_save` and `start_from_save` directly. Check the result before publishing anything. Discard the entire session on failed load.
- Match the source host's battle settings, AI setup, steering, parallel combat and amortization. [Battle save comparisons](SIMULATION.md#battle-save-comparisons) documents a successful load that diverged on the very next tick. If the loading path cannot restore a setting, report the incompatibility.
- Keep game data, job system and the recording inputs alive for the full session. Stop accepting requests on close. Cancel pending preview work, join readers, wait for outstanding GPU use through normal RHI retirement, release battle views, destroy the session, then release its jobs and data. Keep the device alive through GUI and resource destruction.

### State transitions

```text
Empty → Loading → Held ⇄ Running
           │        │
           │        └─ Step → Held  (one completed tick)
           └─ Failed                (diagnostics retained)
Held / Running → Finished        (case complete)
Any live state → Closing → Empty
```

A gameplay hold is an independent reason why the next tick might be ineligible. Preserve it in the displayed state. A battle ending can return to the galaxy without ending the session. For a battle-only case stop at that transition and identify the reason. Clear outstanding steps on restart, close, lost session or error.

## 5. Exact stepping and time control

The existing [game tick gate](../engine/apps/game/src/sim_gate.cpp) can hold, fast-run, batch smoke ticks, run benchmarks or pace real time. [App::step_sim and post_tick](../engine/apps/game/app/app_input.cpp) show the scheduling and presentation responsibilities. [Scripted waits](../engine/apps/game/app/app_script.cpp) are useful for smoke tests. A wait for at least a tick count cannot guarantee exactly one tick.

**Separate the two clocks.** Studio Hold stops the driver from asking for another tick. It emits no Pause event. The game retains its normal pause and replay rules. [GameSession::tick](../engine/apps/game/src/game_session.cpp) can refuse a paused non-replay session. Respect replay-specific behavior. Never force an unpause or directly call `SimHost::tick_once` from the panel.

The single-step handler should follow this sequence.

```text
step_once(request):
    reject a stale session identity or duplicate request
    require transport == Held and a supported live state
    evaluate the host's applicable gameplay gates
    if blocked: return Blocked(reason, current_tick)
    before = session.host().frame()
    if session.tick() failed: return the actual stop reason or TickRefused
    after = session.host().frame()
    if after != before + 1: stop and report an invariant failure
    process the successful tick once, including mode changes and scene capture
    publish an owned observation tagged with after
    consume this request and remain Held unless the case ended
```

- Accept one step per explicit activation. Ignore key repeat initially. Reject a second in-flight request. A step must never run in addition to the ordinary pacing path in the same update.
- Use normal real-time pacing for Run. Rebase the pacing clock on resume so time spent held does not become catch-up work. Later speed controls change the rate of requesting eligible ticks, preserving fixed 30 Hz simulation semantics. Honor cinematic locks and stop at the first transition.
- For Run to tick, reject a target behind the current tick or restart from a compatible earlier input. Check the limit before every tick, including fast paths. Bound work per UI iteration and handle cancellation between ticks. Pause at the exact target.
- Run the necessary presentation processing once per completed tick even when a redraw is skipped. Inventory `post_tick` consumers before sharing code. For example, battle start has its own initialization path. Avoid a second capture on that tick. Audio, menus and announcements remain game responsibilities.
- While held, draw the latest committed pose with interpolation alpha 1. Follow [the game's alpha handling](../engine/apps/game/app/app_screens.cpp). Freeze scene animation and effect clocks for diagnostic capture where supported. Let the camera and GUI run. Label any remaining wall-clock effects. A stable tick alone does not guarantee an identical frame.

## 6. Read-only observation and selection

Use [BattleReadView](../engine/apps/sim/include/alamo/sim/battle_read_view.hpp) between ticks. Construct its live adapter only while the battle exists. The view can return references, spans and pointers. Copy needed values before advancing. Do not store a view in a panel or let a background task dereference it.

| Information | Existing query or source | Rule |
|---|---|---|
| Candidate rows | `combat_unit_count()`, `combat_unit_at(i)` | Start in ascending ID order. This list covers combat units only. |
| Owner and type | `combat_owner(id)`, `combat_desc_index(id)`, `combat_data()` | Bounds-check descriptor lookup. Keep indices distinct from gameplay IDs. |
| Position | `combat_position(id)` | Label the coordinate space and distinguish the visual pose. |
| Health and shields | `health(id)`, `max_health(id)`, `shield_fraction(id)` | Preserve raw numbers. Guard zero maxima and unavailable values. |
| Selected detail | `unit_hud_status(id)`, `queued_orders(id)` where applicable | Query only when requested. A player HUD view may omit developer detail. |
| Origin | Session frame, battle frame, current mode, store and gameplay ID | Copy the tags into every pin and exported observation. |

Use a Studio-owned session generation plus mode generation, store identity and `ObjectId`. Revalidate with `has_combat_unit` before detail reads. A slot or descriptor index is insufficient. [Gameplay IDs and internal handles](DECISIONS.md#objects-have-a-gameplay-id-and-an-internal-handle) have different jobs. Internal handles stay within their valid store lifetime.

Increment generations on replacement, restart and mode teardown. A late asynchronous result must match the current generation and request ID. A selected unit that dies is marked gone. A historical pin remains immutable. Do not change gameplay selection or submit an order when clicking a row.

**Cost control.** Capture a compact list once per requested observation, detailed values for one selection, and a bounded history of explicit pins. Coalesce obsolete display refreshes. Preserve simulation CRC records and required scene captures independently. Measure copy time and peak bytes before choosing a refresh rate or adding a worker. Set a configurable history limit and display truncation.

## 7. Host the real viewport

Read the [viewport research and upstream references](research/alamo-studio-viewport.md) before choosing a backend revision.

### C — Prove compositing independently

1. Follow the [render application](../engine/render/app/main.cpp) to create one native window, RHI context and swapchain. Integrate docking in one OS window. Leave detached platform windows off.
2. Forward native input to the GUI backend through an optional, neutral window callback if necessary. Preserve existing behavior when absent. Let the Scene item own its camera interactions. Text input, splitters, modal dialogs and other panels take precedence.
3. Build the layout, compute the Scene image rectangle in drawable pixels and skip collapsed or zero extents. Allocate one sampled, transfer-destination scene image per frame slot. Use the renderer's format and the actual swapchain format for their respective passes.
4. Render to the offscreen target and request shader-read state. Draw its registered texture in the panel. Composite GUI draw data to the acquired swapchain image, transition for presentation and submit through RHI. Avoid CPU readback in the normal frame path.
5. After a slot's prior use completes, retire its old texture registration and image before replacing them. Keep long-lived GUI descriptors outside per-frame reset pools. Serialize backend queue operations under the RHI queue ownership rules. Recheck the pinned backend for uploads and direct submits.
6. Test font upload during loading, rapid resizing, minimizing, restoring and shutdown. A graphics error should stop the frame and surface the diagnostic. Keep the last case description available for restart.

### F — Share battle presentation

[Game rendering](../engine/apps/game/app/game_render.hpp) contains `GpuCore`, `BattleView` and `GalacticView`. Their current home in the executable makes linking only `alamo_game_core` insufficient. Trace dependencies from [game_render.cpp](../engine/apps/game/app/game_render.cpp) through [the frame driver](../engine/apps/game/app/app_frame.cpp) before extracting anything.

First demonstrate a game-only refactor that moves the smallest required world presentation code into a shared target. Preserve compile flags, optional particle and animation paths, shader search roots and library order. Pass the game's existing visual and CRC checks before adding the second caller. Leave screen routing, input policy, menus and player preferences in the game.

On battle entry, initialize the shared view. Capture the committed session after each eligible tick. Respect `pre_frame` work before frame acquisition, then prepare the scene at the selected interpolation point. Pass explicit overlay inputs. On exit retire resources through the existing view lifecycle. If the only route requires duplicating game presentation, stop and revisit the extraction with a concrete dependency list.

### G — Pick exactly what is displayed

Use the [game picking path](../engine/apps/game/include/alamo/game/world_pick.hpp) where its prerequisites hold. The game pick can include candidates outside player visibility. Label the Studio policy and explicitly decide how to display hidden objects.

```text
u = (pointer_x - image_left) / displayed_image_width
v = (pointer_y - image_top)  / displayed_image_height
reject outside [0,1) in either dimension
pixel = floor((u * source_width, v * source_height))
```

Use one coordinate system for the pointer and image rectangle. Exclude toolbar, borders and letterboxing. Apply a vertical flip only if the displayed UVs require one. Use the camera matrices and dimensions of the displayed frame. Reject stale picks after a session change. With an image at (100, 50) of size 800 × 450 showing a 1600 × 900 target, point (500, 275) must map to (800, 450). The right edge at x = 900 is outside.

## 8. Reproducible cases and agent access

Prefer references to existing [benchmark scenarios](../engine/apps/sim/include/alamo/sim/bench_scenario.hpp), saves and command streams. A Studio case adds investigation metadata, never a serialized engine heap. Use the project's existing parsing facilities where adequate. Any new dependency follows the normal review.

This example uses illustrative values for a synthetic fixture.

```json
{
  "schema": 1,
  "case": "space-selection",
  "source": { "kind": "synthetic", "fixture": "GS_SPACE", "seed": 17 },
  "host": { "kind": "game", "settings": "fixture-v1", "workers": 0 },
  "observe": { "host_tick": 185, "mode": "space", "store": "primary", "object_id": 42 },
  "limits": { "max_ticks": 600, "timeout_seconds": 60 }
}
```

Fixture names and IDs require registration and validation. The example does not assert that object 42 exists at tick 185. Replace it with an observed ID in the first test.

**Required for verified reproduction.** Resolve the case to an immutable manifest with build revision and dirty status, host kind and expanded simulation settings, content fingerprint and ordered layer identities, seed, start tick, source digest, command digest if present and comparison reference. Record worker count even when deliberately varying it. Keep absolute local roots in a separate local mapping. Do not treat a matching filename as a content match.

**Validation order.** Check schema and size limits, permitted source kind, local path containment, required files, compatible host and save version, data and settings, target tick range and replay availability. Refuse unknown required versions. An exploratory run with missing comparison evidence must display “unverified.” Never silently substitute base content or ignore an invalid save.

After H, the proposed batch runner would take both paths beneath the local build directory.

```powershell
.\build\bin\alamo_studio_batch.exe --case build\studio\space.json --out build\studio\run-001
```

Use a fresh output directory. Return a versioned result with status, actual tick, stop reason, comparison status, first mismatched record when available, replay failures and artifact paths. Document exit codes in the tool's help and lock them with subprocess tests. Suggested codes are 0 for completed requests, 2 for invalid inputs, 3 for incompatibility, 4 for divergence, 5 for a runtime failure and 6 for timeout or cancellation. A requested comparison cannot succeed without a reference. A missing selected object should fail a presence assertion but remain valid for an explicit disappearance check.

Use file-based local requests initially. Allow only supported operations, bound tick counts and output sizes, prevent path escape, and accept no shell commands or arbitrary Lua. Keep raw logs separate from structured output. Export a redacted report by default. Exclude full game assets, saves, private host paths and raw script contents unless explicitly selected for local use.

## 9. Implement the QA tools in dependency order

### Content provenance

Start with one virtual path. Call [VFS resolve_all](../engine/vfs/include/alamo/vfs/vfs.hpp), associate each result with `layer_of`, and verify the first match agrees with `resolve`. Show missing files and lower-priority copies. Use the actual layer owner for MEGs. Join loader diagnostics by stable path and layer where available.

A file winner, a parsed declaration and an effective field are three different facts. Display only supported links. If inheritance or default attribution is absent, add an opt-in loader trace only after a failing fixture demonstrates the gap. Compare effective definitions and CRCs with tracing off and on. Respect [agnostic loading](MODS.md#the-agnostic-loading-rule).

### Capture and comparison

Record camera pose, projection, source resolution, visual settings, interpolation, asset residency, effect clock, frame history and overlays. Use a controlled warm-up from the same origin for temporal rendering. Where appropriate, use the game's blocking model option for scripted captures. A held view reached by different playback paths can have different temporal history.

Save the pre-GUI scene and annotated output separately. Compare dimensions and settings before pixel differences. For deterministic fixture images report differing pixel count and maximum channel delta. For real content show aligned crops and a difference image with declared tolerances. Preserve originals. Never infer retail parity from a checksum. Follow [separate capture runs](DECISIONS.md#separate-capture-runs) for retail evidence.

### Scenario builder and profiling

Start the builder with supported map, faction, seed and initial-force fields from existing session setup. Validate references before startup. A change creates a derived case with its own fingerprint. Do not live-spawn objects into a verified replay. Make unsupported combinations unavailable with an explanation.

Associate simulation cost with ticks and rendering cost with frames. GPU results can arrive late. Tag each with the originating frame and mark unavailable timestamps explicitly. Use a bounded sample ring and export median, p95, sample count, warm-up, driver and hardware. Compare identical scenes with inspection disabled, list only and selected details. Include UI cost separately. Use the existing game benchmark for player performance claims.

### Scripts and broader modes

Consume existing diagnostics or bounded copies of published events. Preserve VM identity, mode and tick. Avoid calling script getters that execute code or change GC scheduling. Do not inspect an AI worker's live state. Add galactic rows for planets and fleets only through validated mode-specific reads. Invalidate battle rows when control returns to the galaxy. Cover a land transition and a galaxy-to-battle-to-galaxy lifecycle before promising general session support.

## 10. Move from preview to editing

Treat a preview as a derived, disposable run. The following write path is conditional on separate approval.

1. Create a dedicated overlay below a confirmed workspace root. Reject paths escaping the root, including reparse-point redirects. Preserve original encoding and line endings. If lossless preservation is unavailable, disable editing for that document.
2. Maintain an edit log of source digest, field location, original value and proposed value. Undo and redo operate on the draft. Recheck the source digest before writing to detect concurrent changes.
3. Write to a temporary sibling, validate structure and references through the real loader, then atomically replace only the workspace copy. Keep the last known valid revision. Simulate cancellation, disk exhaustion and invalid XML before enabling Save.
4. Launch a fresh preview process with the approved overlay precedence. Verify that the winning resource is the intended workspace copy. Check affected definitions, warnings and expected dependent assets. Keep the previous good preview available on failure.
5. For maps, first prove unchanged round-trip fidelity. Preserve unknown sections or refuse the write. Then test a single placement edit, re-open it, validate bounds and run a short case. Expand field support only with a fixture for each new format capability.

## 11. Verification and handoff

| Test | Action | Pass condition |
|---|---|---|
| Observer neutrality | Replay identical orders with observation off, list only and full detail at 0, 1, 4 and the project N worker count | Every corresponding CRC record matches, no replay failures, same command recording where recorded |
| Step and hold | Hold for 100 redraws, step, issue a duplicate, encounter a gameplay hold, resume | Zero, one, zero and zero extra ticks respectively. Resume has no catch-up burst. |
| Selection lifetime | Destroy unit, reuse store slot, change battle, restart same case | Old selection never follows a different object |
| Case integrity | Change data, source, host settings, command digest and target independently | Specific refusal for each incompatible request, no silent fallback |
| Mod source | Exercise missing, layered, loose and archive paths | Matches VFS order and normal report |
| Viewport | Resize and minimize under validation while uploads are active | Correct frame after restore, no lifetime or synchronization errors |
| Input | Pick corners, center and bars at several DPI settings, type while hovering scene | Correct IDs, no camera or gameplay input leakage |
| Rendering | Match an existing game-host case at fixed settings | Documented differences or agreement, unchanged simulation CRCs |
| Authoring | Interrupt writes, change source externally, try escaped paths | Source untouched and last valid preview recoverable |
| Release | Build ordinary game and package without optional tooling | No Studio runtime dependency or assets |

Use [test suite classification](../tests/test_suites.txt) for GPU and game-data coverage. Follow the existing `alamo_game_smoke_*` combined classification when both are required. Keep pure transport and snapshot checks synthetic. Model the GPU test on [alamo_render_app_sync](../engine/render/CMakeLists.txt). Extend the scope of the game host read lint if the new files would otherwise evade it. Verify that its self-test catches a forbidden direct read.

After targets exist, run the focused checks, the full project gate and the applicable local suites. These are example commands for future changes.

```powershell
.\dev.cmd check --target alamo_studio_session_tests
.\dev.cmd build alamo_studio
.\dev.cmd check
.\dev.cmd suite retail
.\dev.cmd suite vulkan
```

For a combined test, confirm the named entry actually ran with both prerequisites. Use `dev.cmd suite all --require retail,vulkan` when needed. Record the local run, GPU, validation result, selected case and any skips on the PR. If launcher code is ever touched, also run `dev.cmd launcher` and `dev.cmd launcher-test`.

Follow [simulation declarations](SIMULATION.md#declared-behaviour-changes) for any covered path. The design expects `Behaviour: none` where supported by verification. A changed CRC is a defect to investigate. Keep the first differing record, matching inputs and minimum reproduction. Do not refresh goldens to hide an observer effect.

### First implementation handoff

After approval, start with A and B. Deliver one failing observation test, the smallest implementation that passes it, the matched CRC evidence and the cost of copying one selected row. Avoid a GUI dependency in this change. The next review should have a concrete answer to the question **Can we look at the same battle without changing it?**
