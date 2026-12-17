# Moving simulation off the main render thread

**Revision 3 · Implementation plan for Track 1 of the [multithreading proposal](multithreading-rework-proposal-v2.md) · Draft for review**

Give each supported game session one simulation owner. It advances the fixed-step game independently while the main thread handles input, camera, UI, sound and Vulkan. A slow tick may temporarily freeze ship motion. The player should still be able to pan, hover and open a menu. A slow renderer may skip poses. It must still play each ordered cue once and send gameplay feedback in the right order.

**First action.** Record a CPU-bound space skirmish with production rendering (01). In parallel, prove the tactical HUD can read copied values (02). Repeat the recording with serial render preparation (01a). The first decision weighs the time saved on tick frames against the rendering cost paid on every frame.

| Milestone | Deliverable | Exit condition |
|---|---|---|
| A · Measure net cost | Production and isolated rendering baselines, copied HUD | The estimated gain justifies a trial, with a safe worker alternative if serial rendering is too costly. |
| S · Test overlap early | One internal replay with reduced presentation | A deliberately delayed tick leaves the camera responsive. The replay is deterministic, exits safely and shows a measurable gain. |
| B · Isolate presentation | Full inline space battle on owned data | Test immediate local feedback, capture cost, profiler isolation and access to live state. |
| C · Validate full replay | Identical battle through both execution paths | The gain survives HUD, audio and event delivery. Compare commands, CRCs, memory and input latency. |
| D · Enable live space play | Opt-in session from creation through exit | Validate interactive orders, story, pause, saves, failed loads, restarts and shutdown under contention. |
| E · Expand by mode | Land and campaign trials | Decide defaults independently for each supported mode against the release gates. |

## What changed in Revision 3

| Concern | Resolution | Evidence required |
|---|---|---|
| Serial rendering can hide a gain | Tasks 09a–09c can run before Decision A. Compare like-for-like worker budgets. | Production baseline, matched inline and dedicated runs, plus the cost of changing render policy. |
| Early experiments can bypass safeguards | Gate 11a on the safety checks in 10s. Keep the experiment small by omitting optional presentation. | Forced stalls, safe capture, verified VM ownership, isolated timing and shutdown on every exit path. |
| Controls can feel slow despite smoother frames | Measure local feedback and authoritative responses separately. Publish the reinforcement data needed for immediate toggles. | No tick wait for local feedback. At 60 Hz the median and p99 authoritative regressions must each stay within 16.7 ms. |
| Extra copying and shared counters can distort results | Budget capture time and allocation bytes. Attribute profiling samples to their originating workload. | Report tick logic, capture, publication, renderer and background costs separately. |
| A failed load can affect the old game | Isolate Lua fallback values, preserve both serialized stores and park the old owner until the replacement succeeds. | Inject failures and compare both stores directly as well as continued CRCs. |

## Preplanning

**Affected.** Game host, command admission, pacing, tactical and galactic presentation, audio, story feedback, profiling, renderer jobs, save participants and launch options. Keep the command recording, save sections, Lua 5.0.2 behavior, AI timing, VFS rules, public mod interfaces and release packaging compatible. Thread selection is an execution option outside the saved simulation settings.

**Checked.** The code references below use engine revision `10cd3c49`. Revision 3 combines the Revision 2 and Neon drafts with the review of the current implementation.

| Current path | What matters for the split |
|---|---|
| [App::frame](../engine/apps/game/app/app_frame.cpp#L840), [App::step_sim and post_tick](../engine/apps/game/app/app_input.cpp#L32) | The frame advances simulation inside story playback, consumes tick results, then renders. The existing snapshot timer includes audio and UI work. The frame also reads session state after stepping. `App::submit` calls `App::respond` synchronously on click, reading live `ObjectStore`, `LiveBattleReadView` and `GalacticSim`. |
| [GameSession](../engine/apps/game/src/game_session.cpp#L595), [SimHost](../engine/apps/sim/src/sim_host.cpp#L703), [pacing](../engine/apps/sim/src/pacing.cpp) | Keep the session's after-tick work, T2 ordering and one tick per pacing poll. There are separate holds for the menu, movies, transitions, scripts and gameplay pause. |
| [BattleReadView](../engine/apps/sim/include/alamo/sim/battle_read_view.hpp), [TacticalHudFeed](../engine/apps/game/include/alamo/game/tactical_hud_feed.hpp) | A read-only live adapter still borrows a battle. HUD callbacks, store access, map data and diplomacy can outlive the frame that prepared them. |
| [BattleView setup](../engine/apps/game/app/game_render.cpp#L566), [capture](../engine/apps/game/app/game_render.cpp#L841), [SnapshotBuffer](../engine/render/include/alamo/render/sim_snapshot.hpp#L822) | Capture uses `gpu_->js`, renderer tables, live animation, previous poses and a UI overlay flag. Mesh and flame callbacks retain the session. Separate capture inputs from view state. |
| [Session entry](../engine/apps/game/app/app_session.cpp#L721), [save implementation](../engine/apps/game/src/game_session_save.cpp#L207), [save dialog](../engine/apps/game/app/app_screens.cpp#L514) | Saving calls back into App. `check_save` runs a full `host_->save` and caches it, then the dialog refreshes the game chunk at the click. Battle entry can autosave before a player issues any input. |
| [Job slots](../engine/jobs/include/alamo/jobs/job_system.hpp#L180), [wait helping](../engine/jobs/src/job_system.cpp#L418), [profiler](../engine/core/src/profile.cpp#L113), [overlay](../engine/apps/game/app/frame_overlay.cpp#L234) | External callers share slot zero. A waiter can execute unrelated work. Tick start resets global counters and the overlay can reset or read the tick ring during a tick. |
| [Load flow](../engine/apps/game/app/app_screens.cpp#L529), [Lua fallback](../engine/lua/src/bind_script_remaining.cpp#L1244) | The replacement is constructed while the outgoing session is alive. [Starting a session](../engine/apps/sim/src/sim_host.cpp#L179) clears process fallback values. [Restore](../engine/apps/sim/src/sim_host_save.cpp#L332) replaces them. Test the effect on a surviving session even without overlap. |
| [Campaign poll timer](../engine/apps/game/app/game_display.cpp#L347), [frame loop](../engine/apps/game/app/game_main.cpp#L542) | Campaign polling is armed after the frame limiter runs. The limiter already uses a high-resolution waitable timer. |
| [Host read lint](../tools/lint/check_game_host_reads.py#L22) | The current rule matches named battle accessors. Direct host reads and captured session references need additional checks. |

**Standing decisions.** [Current focus lifted](DECISIONS.md#current-focus-lifted) and [Side goals deferral lifted](DECISIONS.md#side-goals-deferral-lifted) supersede v2's focus exception as of 2026-12-17. Performance work can begin. [Rule 3](SIMULATION.md#determinism-rules), [live and benchmark settings](DECISIONS.md#live-play-and-battle-saves), [refresh-rate interpolation](DECISIONS.md#graphics-and-display), [save CRC timing](DECISIONS.md#a-save-records-its-crc-when-it-is-written) and the [AI lane default](DECISIONS.md#the-ai-lane-stays-off-by-default) still apply. Follow the [mod loading rule](MODS.md#the-agnostic-loading-rule) for every workload.

**Test seams.** Reuse game session, HUD, command, pacing, save/continue, renderer and worker-count tests listed below. Add an owner comparison harness because a headless tick test alone cannot prove that the window stays responsive.

**Decision scope.** Neither measurement nor the internal trial changes the shipping default. The [simulation lanes section](SIMULATION.md#lanes-and-the-lane-boundary-rule) describes the current lack of overlap. Document the experimental mode when it lands. Keep new policy choices separate from the standing decisions.

| Choice | When to resolve | Proposed treatment |
|---|---|---|
| Worker policy | 01a and 12 | Use the simplest safe configuration that wins against production inline at the same total worker budget. |
| Failed load | 14c | Park the outgoing session, preserve its generation and resume it on failure. |
| Campaign pacing | Before 19a | Measure the existing present-coupled cadence during 18a. Preserve it by default. Treat a changed cadence as a separate behavior decision. |
| Tick regularity | Before promotion | Collect the proposed 2 ms lateness target on representative machines before adopting it as a release requirement. |

**Blockers.** None for measurement. Existing local TR fleet and heavy-space probes ran without rendering and reported stale fingerprints. Regenerate valid scenarios for the chosen build and verify each before timing. Those captures cannot establish a frame-time benefit.

## Ownership and data flow

| Main thread | Simulation owner | Shared under explicit lifetime rules |
|---|---|---|
| Window, input sampling, cursor, camera, HUD layout, local previews and unit voice responses, audio playback, movies, presentation-only UI toggles (such as reinforcement overlay), mutable scene caches, GPU resources and submission | One GameSession and SimHost, command scheduler, mode stack, game clocks, object stores, RNG, story execution, save state, capture jobs and capture history | Immutable definitions and asset metadata pinned to the session, owned request values, immutable publications, sequenced events and replies |

Keep the owner interface, bounded exchange and copied views in focused files under `engine/apps/game/`. Exercise the exchange without a GPU and respect the [size and coupling budgets](DEVELOPMENT.md#size-and-coupling-budgets). Implement inline execution first. Select the owner **before constructing or restoring a session**. Create, use and destroy its VMs there, preserving the existing [AI and GC ownership rules](../engine/lua/include/alamo/lua/lua_vm.hpp). Keep simulation libraries independent of the window and Vulkan. Only one world advances gameplay during a load.

The main thread has three routine operations. Submit an owned request, acquire a coherent view with available events and replies, and acknowledge consumed events or a specific operation. Construction, asynchronous stop and final join belong to the session lifetime. Expose no session getter to the threaded presentation path. The inline implementation uses the same messages and the current frame ordering as a reference.

```mermaid
sequenceDiagram
    participant M as Main thread
    participant S as Simulation owner
    M->>S: Orders and controls tagged with session and mode
    S->>S: Cut off one batch, admit through existing scheduler
    S-->>M: Admission results with scheduled ticks
    S->>S: Tick N, session after-tick work, capture
    S-->>M: Commit events then publish view N and cursor
    par Independent progress
        M->>M: Drain through cursor, interpolate, draw and poll input
    and
        S->>S: Pace and execute tick N+1
    end
    M->>S: Consumed cursor and ordered feedback
```

### Rules the implementation must preserve

1. **Admit between ticks.** Take one ordered batch before advancing T1. Requests carry a local ID, session generation, mode instance and stable object IDs. Preserve the source view tick for diagnostics. Reject retired sessions and mode instances, including a second battle of the same type. Validate a stale target in the current mode under existing rules. Never reuse a store index as identity. Return the real [scheduler](../engine/commands/src/scheduler.cpp#L57) status, sequence and scheduled tick. Distinguish acceptance into the inbox, admission and the handler's eventual outcome. Due AI batches still run before player commands. Replay uses recorded admissions, including gameplay feedback, without rescheduling from wall time.

2. **Pace on the owner.** Carry UI holds as ordered values. Preserve [gate inputs](../engine/apps/game/app/app_input.cpp#L159), normal 30 Hz pacing, speed changes, fast mode, cinematic precedence and single-step behavior. Use a [high-resolution waitable timer](../engine/apps/game/app/game_display.cpp#L358) and a control event. Test the fallback when timer creation fails. Recheck the gate on wake, service controls while paused and allow one tick per pacing poll. Never skip or speculate to recover time.
3. **Publish one coherent tick.** Finish the existing tick and session callbacks. Build the capture privately on the simulation owner's pool, append its event batch, then expose the pair and highest committed sequence together. Include generation, mode instance, tick, completion time, prior completion, effective period and any hold state needed for display. Retain immutable values or explicitly pinned immutable data. Forbid borrowed store, Lua, map, GPU-core and animation pointers across the exchange. Keep the producer's previous capture for effects that depend on consecutive ticks. Keep overlay visibility on main and publish the facts it needs independently.
4. **Draw from one acquisition.** Pick against the geometry the user saw. Retain one pair for the frame, drain events through its cursor in order and acknowledge consumption. Repeated draws must not repeat effects. Use [render_alpha](../engine/apps/game/app/app_screens.cpp#L87) with published timing, clamp to the last pose on a late tick and reset history on load, mode change or discontinuity. Update the camera, cursor, hover, selection flash and local voice responses without waiting for admission.
5. **Bound memory and capture churn.** Begin with short critical sections and reference-counted immutable views. Retain only the latest pair and the pair held by presentation, plus capture in progress. Track per-tick capture time and allocation bytes. Recycle builder storage only after every reader releases it. Reuse unchanged HUD data while paused. Bound request count and payload bytes, reserve reply space at acceptance, and measure high-water marks. Refuse new player orders explicitly on saturation. Retain older gameplay feedback for ordered retry and prevent newer orders overtaking it. Reserve a separate path for acknowledgements and cancellation. Size limits from baseline bursts and test with deliberately tiny limits.
6. **Keep events lossless.** Bound pending event bytes and stage at most one extra tick. If the batch exceeds the entire budget, first drain older events, publish the whole exceptional batch and wait for consumption before advancing again. Continue consuming already published events while drawing is suspended. Never expose a cursor past available events. Do not hold exchange locks across gameplay, Lua, audio, disk, GPU calls or waits.
7. **Keep waits one-way.** In live play the main thread never waits synchronously for the owner, including during a modal dialog, window resize or save. It keeps pumping messages and servicing the exchange. The owner may wait for space or an explicit acknowledgement. Before a teardown or fatal join, signal cancellation outside the queues, wake every wait, quiesce jobs, and destroy owner state on its owning thread. Release pinned resources after all readers finish. On failure, retain the last complete view, discard partial output and surface the error.

## Implementation sequence

The 42 packages retain earlier identifiers. Lettered tasks split work or add coverage. Each row names prerequisites and a verifiable outcome. A decision in the dependency column refers to the exit conditions of that milestone. Technical prerequisites can run early where noted. No simulation behavior change is planned.

**Relative size.** These are planning estimates from the breadth of code each package touches. They are not durations. Revise them at each decision.

| Size | Meaning | Packages |
|---|---|---|
| S | One narrow pull request | 01a, 08a, 09c, 20 |
| M | One pull request across several files or subsystems | 01, 02, 04b, 05a, 05b, 05c, 07a, 08, 09a, 09b, 09d, 09e, 09h, 10, 10a, 10s, 11, 12, 13a, 14a, 15a, 15b |
| L | Split into two to four independently checked changes | 03, 04a, 06, 07, 09f, 09g, 11a, 13b, 14b, 14c, 16, 17, 18b, 19a, 19b |
| XL | Break down by panel before starting | 18a |

### A · Measure the net cost and prove one copied reader

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 01 | Reproducible rendered trace | None | Extend the real-time scenario driver with a fixed camera path and tick-stamped orders. Record save digest, content versions, seed, commands, settings and build. Capture warmed runs with frame, GPU, capture, audio/UI, AI capture/collect, Lua, ordered commit, render preparation (serial vs. parallel) and draw-build spans. Replaying the admitted stream reproduces its CRC. Separate live settings from benchmark settings in the report. |
| 01a | Cost of isolated rendering | 01 | Add a test configuration that prepares rendering on the main thread alone while simulation keeps the full pool. Cover draw recording, palettes, particle steps and scene animation. Warm the assets used by the recorded run first, because [some consumers load synchronously without a pool](../engine/render/particles/src/particle_data.cpp#L418). Run the scene from 01 in both configurations, interleaved. Report the added main-thread time per frame on tick and non-tick frames. |
| 02 | Tactical HUD from copied facts | None | Capture hostility, local player, selection and per-unit status first, then queues, teams without models, control groups, names and diplomacy. Keep layout, colors and UI resources local. Compare emitted HUD state with the current feed tick by tick. Destroy or mutate the source world before reading the copy. Preserve hidden-unit behavior. Measure added capture time and allocation bytes per tick. |
| 09a | Exclusive scratch and command buffers | 01 | Identify each slot-indexed writer, its pool and its lifetime. Separate main, simulation and AI caller storage wherever their work can overlap. Force simultaneous use of slot zero and nested jobs. Assert exclusive writes to palettes, scratch and Vulkan command pools, including background slots. |
| 09b | Waits stay within the intended workload | 01a, 09a | Start with inline render preparation and an isolated serial context for render code requiring a pool. Hold simulation work behind a barrier and drive a render wait, then reverse the roles. Trace job origin and executing thread. Each side must finish independent work without executing the other side's jobs. Repeat with any alternative pool under consideration. |
| 09c | Reproducible worker allocation | 09b | Add a test configuration for fixed worker counts and two versus three reservations. Record actual pool sizes, affinities and thread priorities. Test zero, one, automatic, hybrid and missing-topology cases. Preserve explicit overrides. Task 12 uses the same controls to measure contention before selecting a policy. |
| 09g | Isolate mutable session state | None | Audit mutable process state used by start, tick, restore and shutdown. Give each host a distinct Lua fallback store while preserving separate session values, AI behavior and serialized sections. Reproduce a failed replacement load and verify the original values survive. |

**Which work starts now.** Tasks 01 and 02 are the initial pair. Run 01a after 01. Tasks 09a–09c can start without a positive Decision A. Run them before deciding if the serial cost would otherwise stop the trial, or after the decision as prerequisites for 11a. Task 09g can proceed independently. First demonstrate the potential failed-load regression with nonempty values.

**Worker isolation for 09a–09c.** The [game currently wires one pool](../engine/apps/game/app/game_main.cpp#L124) into multiple consumers. [External callers share slot zero](../engine/jobs/src/job_system.cpp#L207), and [waiting can execute unrelated foreground work](../engine/jobs/src/job_system.cpp#L418). Check renderer [palettes](../engine/render/src/renderer_draw.cpp#L1054) and [secondary command buffers](../engine/render/src/renderer_graph.cpp#L837) with two concurrent callers. Instrument model streaming, particles, shader translation, pipeline warm-up and nested waits. A separate pool still needs independent storage if two callers index a global array by slot.

**Lua values for 09g.** Preserve [lookup precedence](../engine/lua/include/alamo/lua/script_remaining.hpp#L109) for attached tables, AI hosts and fallback lookups. Keep standalone VM behavior intact. Inside a game, route fallback reads and writes to that host's own fallback table. Preserve both sections, ordering and versions in [write_globals and read_globals](../engine/apps/sim/src/sim_host_save.cpp#L309). Test the same key with different values in each store and in each session. Compare both serialized sections and Lua-visible results directly. The [frame hash](../engine/apps/sim/src/sim_host.cpp#L112) covers the session table and cannot by itself prove fallback isolation.

**Decision A.** Require 01, 01a and 02. Identify CPU-limited frames separately from GPU or presentation waits. Keep the HUD capture delta visible. For each recorded frame in the isolated configuration, subtract only exclusive work that can move to the simulation owner. Leave UI, local audio and all retained rendering work on main. Recompute p99 from the adjusted samples and compare with production inline. Do not subtract percentiles or count nested timers twice.

- If the optimistic net gain reaches 10% beyond baseline variation, proceed to S.
- If serial rendering alone erases the gain, use 09a–09c to validate an isolated render pool at the same total worker budget. Repeat 01a and the calculation once with that policy. This path has no dependency on Decision A or S.
- If neither safe configuration qualifies, stop overlap work. Keep useful baselines, tests and independently validated fixes. Investigate the measured bottleneck separately.

### S · Test overlap with a reduced presentation

Use one verified tactical save, recorded admissions and a scripted camera. Skip live input, HUD drawing, voice playback, interactive saves and media-dependent waits. Keep the same settings, capture inputs and omissions in every comparison. Exclude scenes with unsupported gameplay feedback before starting. Treat an unexpected dependency as a failed trial.

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 03 | One coherent battle publication | 01, 02, Decision A | Extract [snapshot fill](../engine/render/src/snapshot_fill.cpp) from BattleView. Use the simulation owner's job context, never `gpu_->js`. Pin immutable versions of `table_` and `beam_styles_`. Publish poses, timing and copied HUD values together. Verify an old pair survives further ticks unchanged. Measure copy time and bytes. |
| 04a | Poses and appearance without live callbacks | 03 | Capture pose inputs, sub-mesh visibility, flame proxies, emitter overrides, weather and fog data into the publication. Remove the callbacks that retain the session in [BattleView setup](../engine/apps/game/app/game_render.cpp#L566). Destroying the session after capture leaves the next draw unchanged. |
| 08a | Lua close checks its owner | None | Make [LuaVm destruction](../engine/lua/src/lua_vm.cpp#L458) check ownership before `lua_close` in debug builds. Add a negative test that detects a foreign close before Lua runs. |
| 09e | Immutable story text for new and loaded sessions | None | Remove the App capture from story lookup. Bind a pinned, immutable text source before the first possible lookup in both startup paths. Exercise Lua dialog text after releasing the UI fixture and compare translated, non-ASCII and missing IDs with the inline reference. |
| 10s | Minimum safety checks before any threaded replay | 04a, 08a, 09b, 09c, 09e | Exercise session creation, failed restore, one tick, capture, cancellation and teardown in a controlled harness. Check every condition below with the selected pool policy. A failed check blocks 11a. |
| 11a | Reduced threaded replay | 10s | Load, run and destroy a single session on its owner. Exchange only an immutable pose pair with timing, errors and an independent stop signal. Hold a tick while the camera moves. Compare admitted commands, per-tick CRCs and measured frames against both inline controls. |

**Story text for 09e.** [Session entry](../engine/apps/game/app/app_session.cpp#L631) currently captures App to read UI text. [Loading a save](../engine/apps/game/app/app_screens.cpp#L529) can [start and restore the session](../engine/apps/game/src/game_session_save.cpp#L469) before that entry hook runs. Pass the immutable source through construction and restore, including tactical story setup. Preserve the active language, mod lookup order, encoding and missing-ID fallback. Compare the first lookup during startup and the first lookup after restore. Keep the source alive through VM shutdown.

**Mandatory checks for 10s**

1. Trace creation, calls, finalization and close for every VM, including failed initialization and cancellation. Join AI and detached GC work before destruction. Verify no foreign close and no VM left alive. Use immutable text even when the fixture normally has no dialog.
2. Preload and pin all scene and capture inputs. Detect any unplanned lazy load or callback to App. Retain a view across the next capture and owner teardown. Draw it with live renderer resources, then retire those resources only after outstanding GPU work finishes.
3. Prove slot isolation, nested waits and independent progress using 09a–09c. Cover zero workers. No render wait may execute simulation jobs or the reverse.
4. Use the isolated profiler from 08 if available. Otherwise disable the shared tick profiler, overlay controls and ring reads. Use independent per-thread timestamps with common frame and tick IDs in every comparison. Verify profiling state before running.
5. Use a bounded, synchronized handoff. Inject a capture failure and request stop during pacing, publication and a held tick. Wake waits independently of queue capacity. Join only after cancellation. Verify the last complete view stays valid, the window remains responsive and no jobs or threads survive.

**Decision S.** Alternate at least five warmed runs per configuration. Compare production inline, inline using the trial's render policy, and dedicated using that same policy. Keep the reduced presentation identical. A pass requires matching commands and CRCs, all safety checks, camera progress during the held tick, and at least 10% lower CPU-frame p99 against production inline beyond run-to-run variation. Fix correctness failures before interpreting timings.

If the run is correct but misses the performance target, change one measured bottleneck in capture or worker allocation and repeat once. Stop if it still fails. Record the result. A pass justifies B. It cannot qualify a live default because the trial omits presentation work and allows transient visual effects to be skipped.

### B · Run the space battle through the interface while inline

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 04b | Effects survive skipped views | 04a, Decision S | Compute zaps and ability changes from consecutive captures. Move transient effects into the ordered stream with origin tick and owned payload. Preserve accumulated particle steps. A one-tick effect fires once across a three-tick render gap and a repeated frame. |
| 05a | Ordered audio cues | 04b | Split the audio part of post-tick from playback. Copy animation sound ID, name, position, visibility, spin-away deaths and battle cues at the tick. Keep listener, mixing and local voice selection on main. Under skipped and repeated frames compare cue order, tick, count and visibility against inline consumption. |
| 05b | Ordered battle notices | 04b | Copy bombardment, reserve, victory, radar, superweapon camera and intro cues at the tick. Keep banners, flashes and movies on main. Compare notice order, tick and count against inline consumption under the same skipped and repeated frames. |
| 05c | Immediate unit voices and selection flashes | 03, Decision S | Replace live reads in [App::respond](../engine/apps/game/app/app_input.cpp#L223) and `GameAudioHost::OrderWorld` with copied unit, selection and allegiance facts plus current local modifiers. Preserve click order, rapid flash and double-click voice suppression. Hold admission and verify one local response on the input frame, with no replay on acknowledgement. |
| 06 | Selection and commands through admission | 05c | Replace direct submits, optimistic selection expiry and rename timing with correlated requests and real acknowledgements. Correlate any refusal with the request and reconcile predicted selection without replaying audio. Move pause, resume, single-step where supported, speed, fleet cohesion and gate reasons through the same ordered path. Test either side of cutoff, refusal, stale generation and destroyed target with reused storage. Compare admitted bytes and the tick of effect. |
| 07 | Picking, targeting and placement independent of live state | 06 | Capture pick radii, visibility, ownership, target flags and formation facts. Use the displayed interpolated pose for picking. Extract pure fleet preview calculations or ask the owner for a tagged preview. Coalesce only superseded preview queries. Discard outdated replies. Verify drag, fleet locks, reinforcement and build placement against current rules, including a target that disappears. |
| 07a | Immediate reinforcement overlay | 03, Decision S | Publish the local player's reinforcement mask or immutable inputs sufficient to reproduce it. Toggle visibility locally while paused, without advancing a tick. Verify every cell and the authoritative placement result when a prevention radius changes. |
| 08 | Profiler safe during a tick | 01 | Move tick ring start, stop, reset and collection to owner-safe points with proper synchronization. Publish completed records for F11, Shift+F11 and final reports. Isolate simulation `add_zone_ns` / `add_busy_ns` accumulators from render and background-streaming work so `begin_tick()` never resets render or streaming counters and concurrent frame/streaming work never pollutes tick totals. Match tick and frame IDs on a common clock. Toggle capture mid-tick and wrap the ring without torn records or double counting. |
| 09d | Asset lifetime independent of the session | 03, Decision S | Resolve lazy model and capture inputs on their owner. Force first use, resize and unload during background work. Hold an old frame across scene teardown and verify no callback reaches a retired session or GPU resource. |
| 09f | Prevent new live presentation reads | 02, Decision S | Extend the host-read lint with a shrinking list of legacy call sites. Cover `session_->host()`, indirect helpers and stored callbacks. Reject new sites even when another is removed in the same file. Use runtime owner assertions to catch aliases the lint misses. |
| 09h | Race coverage within the MSVC toolchain | 09b, Decision S | Test the bounded exchange in a small library without a game or GPU. Add test hooks at each lock, publish, wait and wake, and drive them through enumerated and seeded random schedules. Print the seed on failure. Add debug owner stamps and an immutability check on retained views. Include these tests in the debug, `/analyze` and AddressSanitizer checks. |

**Local feedback for 05c and 06.** The current [submit path](../engine/apps/game/app/app_input.cpp#L243) responds before submitting an order. Preserve the distinction between the player's click and the command taking effect. Render a selection flash and request unit playback locally without waiting for the next tick. Test a refused order, a full inbox, double-click, stale target and an acknowledgement arriving after a newer selection. Local feedback must never alter the recorded command or confirm a gameplay outcome.

**Reinforcement data for 07a.** [Capture currently requests the mask only when the toggle is active](../engine/apps/game/app/game_render.cpp#L885). [The mask](../engine/render/src/sim_snapshot.cpp#L1185) depends on [prevention circles](../engine/apps/sim/src/tactical_battle_fog.cpp#L580) in addition to ordinary fog. Start by publishing the complete mask for each relevant space tick regardless of overlay visibility. Keep the [toggle and conversion](../engine/apps/game/app/game_render.cpp#L1138) on main. Test off → on → off on a single paused snapshot. If copying is expensive, compare a compact immutable representation against the same cell-by-cell reference. Keep placement validation on the owner.

**Profiling and capture for 08.** Attribute work by its originating workload and tick or frame, including nested jobs and waits. [Job execution](../engine/jobs/src/job_system.cpp#L405) currently reports busy time by slot. Two pools can report the same slot number. Make resets and snapshots independent for simulation, rendering and background streaming. Deliberately overlap a known render or streaming job with tick start and ring rollover. Verify it appears exactly once in the correct data and leaves simulation totals unaffected. The overlay consumes completed records only.

**Asset lifetime for 09d.** Freeze capture tables before first use or send an immutable version with explicit lifetime. Resolve [lazy model entries](../engine/apps/sim/src/game_modes.cpp#L216) on their owner. Check VFS reads, first-use asset caches and background translation against unload. Keep Vulkan objects and mutable pose caches on main. Distinguish the CPU snapshot lifetime from GPU resources that must survive outstanding frames.

**Race coverage for 09h.** [MSVC is the only compiler](DECISIONS.md#msvc-is-the-only-compiler), and it has no thread sanitizer. AddressSanitizer finds lifetime errors, not races. CRCs compare simulation state, so they cannot show a torn HUD, audio or snapshot read. The design therefore has to keep shared mutable state small enough to test thoroughly: one exchange library, immutable publications and owner assertions everywhere else. State this remaining risk in the evidence for each promotion.

**Decision B.** Complete S and all B packages. Run the full space replay inline. Require zero permitted live access sites reachable by that replay. Include input, HUD, audio, story, render, diagnostics, setup and cleanup. Fail safely on unsupported paths. Verify owner assertions, profiler accounting, event ordering and local feedback under a held tick. Compare the added time and bytes for HUD, picking, fog, poses and cues against 01 and 02, including peak retention during stalls. Investigate any tick budget miss before timing C.

### C · Prove overlap with full presentation in one controlled replay

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 10 | Bounded exchange under a hostile schedule | 04b, 06, 09h | Exercise the inline exchange with a scripted clock and two test participants. Pause the consumer, saturate each queue, exceed one event budget, cancel a blocked producer and inject capture failure. Check cursor order, maximum retained bytes, explicit refusals, reply retention and clean shutdown. |
| 10a | Lua ownership across the session lifetime | 09g, 10, 10s | In a windowless test, create, initialize, load, tick and destroy a session on its chosen owner. Trace VM creation, permitted transfers, finalizers and close. Force partial initialization failure, failed restore, cancellation during a tick and shutdown with AI or GC work outstanding. Verify every created VM closes once on its rightful owner. |
| 11 | Dedicated owner for a recorded space battle | 05a, 05b, 07, 07a, 08, 09d, 09f, 10a, 11a, Decision B | Replace the reduced driver from 11a with a test-only owner selection in the real-time replay driver, now with full presentation. Start from a verified tactical save, load and destroy on the owner, and use the same rendering path as inline. No live save, interactive branch, story-dependent wait or campaign transition in this fixture. Hold a tick while the camera moves and hold presentation while ticks publish. Both runs must complete with identical admitted commands, CRCs and ordered events. |
| 12 | Measured full replay | 09c, 11 | Run the full replay matrix and performance protocol. Compare matched render policies and production inline. Report both capture and contention costs. Inject local clicks separately from the fixed replay to measure feedback without changing the admitted stream. Exercise zero pool workers and delayed presentation. |

**Lua lifetime gate for 10a.** [LuaVm construction](../engine/lua/src/lua_vm.cpp#L416) records the creator. [Destruction](../engine/lua/src/lua_vm.cpp#L458) calls `lua_close` without checking ownership until 08a lands. Keep normal script calls on the owner. Respect [detached collection](../engine/lua/include/alamo/lua/lua_vm.hpp#L9) and the existing [AI claim and return](../engine/apps/sim/src/battle_ai.cpp#L579), including exceptional joins. Cancel waits, finish outstanding work and reclaim transferred VMs before finalization. Release the session and its Lua state on the owner before the main thread completes its join. Compare AI lane on and off separately against matching references. Block 11 on any leaked VM, unexpected transfer or access after close.

**Decision C.** Continue only when the full replay meets the same correctness and frame improvement criteria as S with HUD, audio and guaranteed event delivery enabled. Check bounded memory, queue recovery and local feedback. Investigate latency regressions by stage. Live input-to-display evidence from 16 remains mandatory for promotion. Keep the fixed-frames benchmark inline.

### D · Make a complete live space session safe

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 13a | Feedback inventory and gameplay notifications | 05a, 05b, 06, 09e, Decision C | Inventory [story playback](../engine/apps/game/app/app_frame.cpp#L840), cinematics, ESC, advisor, movie and speech callbacks, and classify each under the feedback rule below. Copy presentation-only operations using the text source from 09e. Preserve GameSession::notify_story_ui and the original tick of gameplay feedback. Test delayed, duplicate and old-generation callbacks. |
| 13b | Media that gates the next tick | 13a | Give each gating operation an ID and an acknowledgement. Cover a movie that pauses gameplay, the cinematic rate lock and speech completion. Test cancellation, a full normal inbox and a stalled main thread. |
| 14a | Asynchronous save eligibility and dialog cancellation | 10, 13b | Replace synchronous menu and dialog checks with an owner request and a pending UI state. Open, close and reopen on the same tick, cancel while a payload is pending, then deliver the old reply. Verify the current dialog alone updates, checks coalesce, input stays responsive and no file or CRC record is created. |
| 14b | Consistent save and continuation | 10a, 14a | Revalidate eligibility at the save click and use the checkpoint protocol for manual saves, battle-entry autosave and reachable export paths. Compare inline and threaded continuation. Cover a paused fade, changed submissions, repeated saves on one tick, failed writes and shutdown at each wait. |
| 14c | Load beside a parked session | 09g, 14b | Follow the load protocol below. Fail the load at file read, rebuild, data mismatch and restore. Each time the old game must continue with the same fallback values, session values and CRCs as a run that never tried to load. Load the same save twice, cancel during construction, and deliver callbacks from the retired session. |
| 15a | Skirmish from start to exit | 11, 14b | Drive new game, hidden galaxy, tactical setup, battle-entry autosave, victory and exit to menu. Publish immutable setup data before building the scene. Drain outgoing cues before a planned mode switch. Test closing the window during each wait and an owner exception during setup. |
| 15b | Restart and repeated loads | 14c, 15a | Drive restart, load from battle and repeated loads. Reject stale requests even when loading the same save twice. Check that threads, sessions, VMs and retained memory return to their starting counts. |
| 16 | Opt-in live space skirmish | 12, 15b, Decision C | Expose proposed `--sim-thread dedicated` and `--sim-thread inline` in the game host, default inline. Report requested and effective execution plus any fallback reason at startup. Enable only verified sessions and loads. Exercise UI, hotkeys, immediate voice and selection feedback, actual input-to-display latency, audio, options, focus loss, resize, minimization and shutdown during combat. Compare a recording of the actual live admissions through both owners. |

**Feedback rule for 13a and 13b.** Classify each operation as presentation-only, a later gameplay notification, or an operation whose immediate result gates the next tick. For the last class, emit an operation ID, let main apply it and supply the required feedback before acknowledging that ID. Ensure a full normal inbox cannot strand feedback needed by the fence. Wait for media completion only where the current game holds simulation. Do not manufacture a varying command stream in replay by re-recording replayed callbacks.

**Eligibility protocol for 14a**

1. The [menu's save blocker](../engine/apps/game/app/game_main.cpp#L395) and [dialog check](../engine/apps/game/app/game_app.hpp#L350) currently call [check_save](../engine/apps/game/src/game_session_save.cpp#L280), which can serialize a full save. Replace both calls. Show a pending state with confirmation disabled, keep input and cancellation active, and issue a single request for equivalent outstanding checks.
2. Tag each check with a request ID, session generation, mode instance and dialog instance. On the owner, evaluate current blockers and preserve cache invalidation by frame and submission count. If checking needs presentation data, drain events through the checkpoint cursor and supply owned presentation bytes as described in 14b step 2. Implement this exchange here for reuse by the actual save. Return eligibility or the existing refusal reason, then release the check checkpoint immediately. Never hold admission while the player considers the dialog. Existing menu pause rules still apply.
3. Closing the dialog retires its request immediately. Make cancellation deliverable even with a full inbox. Wake the owner if it needs a payload from the retired dialog, release any reserved reply space exactly once and ignore late replies. A reopened dialog gets a fresh ID even at the same tick. Reuse a valid cached result only after checking its key and current blockers. Test cancellation before admission, during payload collection and after reply publication, including a session change.
4. Eligibility checks and cancellations have no file or CRC side effects. Assert that repeated checks have bounded queue and memory use, the owner can still service controls, and the next legitimate save succeeds.

**Checkpoint protocol for 14b**

1. Order the actual save request against admissions and recheck blockers, generation, mode, tick and submission state. Rebuild stale cached data or return the current refusal reason. At a completed tick, retain already scheduled commands, freeze further admission and synchronize pending AI work at the [existing logical collect point](SIMULATION.md#ai-lane-save-and-checksum-rules). Leave later inputs queued. Give the checkpoint an ID, generation, tick and event cursor.
2. Main drains through that cursor and returns owned StoryPresenter and fleet-order bytes, build tab, fade and letterbox state. Continue pumping and drawing. No owner invokes App closures. Refresh the game chunk with the presentation payload at the actual save click, even while paused.
3. Serialize through the current participants and section versions. Release the checkpoint on refusal, cancellation before writing or write failure. Once writing begins, resolve the actual replacement result even if the dialog closes. On success, keep the tick fixed and call `save_written()` only after the destination has been replaced. Release the checkpoint after CRC capture. A second successful save on that tick adds no duplicate record. Checks, cancelled dialogs, refusals and failed writes add none. Resume queued work or cancel cleanly on failure.

**Load protocol for 14c**

1. Park the outgoing owner at a completed tick. Quiesce AI, GC and outstanding jobs while preserving logical collect timing, stop its ticks and keep its generation valid. It submits no jobs while parked and still answers cancellation and shutdown.
2. Construct and restore the replacement on its own new owner. Main keeps pumping and shows the load screen. Check that both Lua stores, profiler state and outstanding jobs remain isolated. Keep the candidate's events private until it succeeds.
3. On failure or cancellation, destroy the partial session on its owner. Then resume the parked owner with its previous holds and queued requests, and surface the reason. Compare the original stores and subsequent commands with a control that never attempted the load. Keep [mod fingerprint validation and Load anyway](MODS.md#what-a-save-remembers). Never expose a partially constructed session.
4. On success, retire the outgoing generation and cancel its outstanding operations. Finish its teardown on its own owner before the replacement runs its first tick, so the two never use the job pool together. Then restore the new mode, reset interpolation and apply loaded presentation state after screen initialization.
5. Measure peak memory with both sessions alive. Compare it with the inline load, which already holds both.

### E · Extend coverage and decide defaults

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 17 | Opt-in land skirmish | 16 | Add terrain heights, fog and path overlays, build pads, infantry teams, reinforcement rules, weather, ground effects and land invasion setup. Check base FoC and an unmodified mod under slow presentation. Repeat the tactical lifecycle and latency tests. |
| 18a | Galactic presentation inline | 03, 09f | Extend the [galactic snapshot](../engine/render/galactic/src/galactic_snapshot.cpp) with diplomacy, economy, planet and fleet facts, queues, advisor, prompts and action availability. Measure campaign polls and tick intervals across frame caps, slow presents and minimized windows. Split by panel before starting. Verify the galactic HUD, map pause and fast-forward against the live reader. |
| 18b | Galactic input and dialogs inline | 06, 18a | Move planet and fleet selection, picking, fleet orders, local voice responses, special dialogs and command previews through admission. Verify each against the live reader, including a planet or fleet that changes owner before the reply. |
| 19a | Opt-in campaign through one battle and back | 13b, 14c, 17, 18b | Record the campaign pacing choice and verify it against 18a. Keep one session owner across galaxy, battle prompt, auto-resolve or battle, result write-back and return. Include transition saves. Compare an uninterrupted campaign with save/continue before and after each transition. |
| 19b | Campaign special cases | 19a | Exercise linked battles, scripted waits, corruption, tactical story and campaign end. Repeat the save/continue comparison around each. |
| 20 | Separate default decision per supported mode | 16 for space, 17 for land, 19b for campaign | Apply the release gates below separately. Keep inline selection available, document effective behavior and retain the fallback tests. Change a default in an isolated pull request with the evidence attached. |

Campaign work can be deferred without blocking a proven skirmish. Keep smoke scripts, attract demos, fixed benchmarks, unsupported loads, export tools and ordinary headless runs inline unless separately qualified. Decide eligibility from execution mode and supported features before opening a session. Do not branch on mod identity. Never switch a running session between owners.

## Verification and release gates

### Correctness matrix

Use barriers, controlled clocks and injected failures for ordering tests. Use wall time only for performance measurement and test timeouts. Compare a known-good inline recording against both implementations. A second run with the same bug in both adapters is insufficient.

| Area | Existing tests to extend or retain | New proof |
|---|---|---|
| HUD, targeting and visibility | `alamo_game_tactical_hud_feed_tests`, `alamo_game_world_pick_tests`, `alamo_game_tactical_targeting_tests`, `alamo_sim_fleet_groups_battle`, `alamo_game_host_reads_lint` | Copy survives source mutation and destruction. Hidden and retired objects cannot be selected through stale IDs. Compare previews and committed orders separately. |
| Local feedback and reinforcement | `alamo_game_audio_host_tests`, `alamo_game_battle_overlay_tests`, `alamo_render_r5_tests` | Hold admission, click and double-click, then refuse the order. Check flash and voice timing, count and identity. Toggle the overlay while paused and compare its mask before and after prevention changes. |
| Commands, gates and timing | `alamo_commands_tests`, `alamo_sim_tests`, `alamo_game_sim_gate_tests`, `alamo_game_session_tests` | Admit immediately before and after cutoff. Pause becomes pending then effective when drained. Resume clears the hold before the recorded resume command can drain. Exercise fast, cinematic, menu and movie holds. |
| Effects, story and audio | `alamo_render_sim_tests`, `alamo_game_battle_overlay_tests`, `alamo_game_audio_host_tests`, `alamo_game_story_present_tests` | Repeated frames, skipped views, zero draws while minimized, one-tick effects, old media completion after load and in-order delivery during saturation. |
| Worker isolation | `alamo_jobs_tests`, `alamo_jobs_crc_tests`, `alamo_render_sim_tests` | Force slot-zero overlap, nested waits and opposite-side stalls. Record scratch ownership and job execution by thread under each worker configuration. Require zero conflicting writes and zero forbidden cross-owner jobs. |
| Exchange races | New synthetic exchange test | Enumerated and seeded schedules from 09h, retained-view checks, owner stamps, and the debug, `/analyze` and AddressSanitizer checks. |
| Two live sessions | `alamo_game_session_tests`, `alamo_game_save_tests`, `alamo_lua_script_remaining_tests` | Load beside a parked session and fail at each stage. The old session continues with unchanged CRCs, both serialized value sections and Lua-visible lookup results. |
| Lua and text | `alamo_lua_story_tests`, `alamo_lua_save_tests`, `alamo_game_session_tests` | Verify first-use text and missing IDs on startup and restore without UI access. Trace owner identity through failed setup, AI join, detached GC completion, finalizers and close. No VM survives teardown. |
| Profiling and lifecycle | `alamo_core_profile_tests`, `alamo_game_frame_overlay_tests` | Delay an AI job before and after collect. Hold simulation while rendering, running background jobs and toggling profiling. Verify render/background zones never appear in simulation counters or disappear on reset. Cancel at each wait, including full queues and setup failure. Record owner IDs and detect foreign accesses even when CRCs match. |
| Pacing | `alamo_game_display_tests`, `alamo_game_sim_gate_tests` | Simulate early and delayed wakes, control traffic, timer fallback, pauses and changing display rates. Ensure a single pacing poll advances at most one tick. Measure real wake lateness separately. |
| Save eligibility | `alamo_game_session_tests`, `alamo_game_save_tests` | Check repeatedly while paused, cancel and reopen with an old reply pending, saturate the inbox, then change the session. No stale result enables Save. No leaked wait, file write or extra CRC. |
| Persistence | `alamo_sim_save_continue`, `alamo_game_save_tests`, `alamo_game_smoke_saveload` | Save immediately after admission and between AI finish and collect. Compare continued command logs, retained CRC checkpoints and restored presentation sections. Control metadata timestamps for byte comparisons. |
| Rendering and modes | `alamo_render_sim_headless_check`, `alamo_render_sim_anim_crc_check`, `alamo_game_galactic_pick_tests`, `alamo_game_galactic_hud_feed_tests` | Retain rendering-on/off controls. Add a real threaded replay with a scripted camera and presentation faster, slower and intermittently stalled. Compare matched-tick views and event traces independently of simulation CRCs. |

Add a short synthetic exchange test and a longer owner replay test through [the worker-count harness](SIMULATION.md#worker-count-check). Compare complete per-tick CRC logs with the inline zero-worker reference at **0, 1, 4, 16 and max** workers, one CTest entry per count for long runs. Keep the exact same seed, data, scheduled commands, battle settings and AI configuration. Compare first divergence by tick and system. Require zero unexpected records, missing commands, duplicate events or stale callbacks. Keep the AI lane off by default and exercise its opt-in separately against its own inline reference. Preserve its existing save and digest rules.

### Performance protocol

1. Choose a verified CPU-bound multi-AI space battle before comparing results. Add a light skirmish and GPU-bound control. For expansion include base FoC land and a complete campaign battle cycle, unmodified Thrawn's Revenge tactical and script-heavy galactic saves. Record mod stack and content hashes. Use matched retail evidence for visible behavior where relevant.
2. Preserve the [existing benchmark](../engine/apps/game/app/app_benchmark.cpp) and its fixed-frame reference. For real-time comparison explicitly reproduce live space steering, parallel combat and AI amortization settings on both sides. Benchmark and smoke defaults differ from live play. Reject stale scenarios and mismatched fingerprints. Never reuse a golden created under different settings.
3. Alternate at least **five warmed runs per configuration per primary scene**, using the same measured tick range, presentation settings, camera, command trace and instrumentation. Record CPU topology, worker counts, process and thread priorities, GPU, driver, resolution, VSync, cap and pacing. Use live CRC cadence `--crc-every 64` for performance. Collect deeper attribution in separate matched runs.
4. Use the configurations below. Before broad rollout repeat on a 4–6 core CPU and a hybrid or higher-core CPU. Compare two versus three reservations in [plan_pool](../engine/jobs/src/topology.cpp#L161). Preserve its logical-thread, hybrid and fallback rules, explicit worker overrides, CPU-set controls and zero-worker tests. Verify that the existing priority policy reaches the simulation owner.
5. Report per-run median, p99, worst, sample counts and spread. Measure CPU frame work, render preparation, acquire/present waits, display intervals, GPU duration, simulation tick, capture (separately tracking added HUD/pick/cue copy time and per-tick allocation bytes), event processing, job waits, exchange waits, peak retained memory, queue depth, repeated/skipped views and snapshot age. Separate raw input arrival, local immediate feedback (selection flash, unit voice response, preview), admission, execution, publication, first submitted frame with the effect and first displayed frame. Correlate frame IDs with display telemetry. Mark display latency unverified if only submission is available.

| Configuration | Use | Comparison |
|---|---|---|
| Production inline | 01, S and C | Reference for every claim of improvement. Record production rendering parallelism. |
| Inline with serial rendering | 01a, S and C | Isolate the cost of removing render parallelism on both tick and non-tick frames. |
| Dedicated with serial rendering | S and C | Compare with inline serial to measure overlap alone and with production inline to measure net gain. |
| Inline and dedicated with an isolated render pool | Conditional retry in A using inline only, then S if selected and C for both | Divide a fixed worker budget between pools. Compare matched runs and production. Include the additional owner in the CPU allocation report. |
| Inline and dedicated with restricted helping on a shared pool | Candidate in C after 09a and 09b pass | Verify slot isolation and wait behavior before timing. Compare against the same worker budget and keep the simplest qualifying policy. |

**Measurement rules.** Change one variable at a time. S uses reduced presentation on every side. C restores all presentation work for its comparisons. For each phase, report the median of the per-run p99 values. Compute the relative improvement as `100 × (baseline − candidate) / baseline`. Require a positive result larger than the observed spread. Record the spread method before running. Use the same scene and settings when repeating a failed trial.

Measure tick logic and capture separately, then measure elapsed time from tick start through completed publication, including any blocking. Do not sum overlapping spans or per-stage percentiles. Report wake lateness from the scheduled deadline to actual tick start, excluding deliberate holds. Track memory per tick, per retained view and at peak during loading.

Use the same admitted recording for correctness. Use paired raw input with a range of arrival phases around the tick cutoff for live latency. Match requests to displayed effects by ID. Compare like-for-like successful orders and report refusals, dropped frames and missing samples separately. An earlier cursor or voice response cannot stand in for an authoritative change on screen.

**Default promotion requires every applicable gate.** Keep the experiment opt-in when evidence is missing or a gate fails. Apply the following criteria alongside the [standing performance goal](DECISIONS.md#performance-goal). Apply timing thresholds to normal measured runs. Use deliberately injected stalls only for correctness, cancellation and recovery tests.

| Measure | Pass condition |
|---|---|
| Simulation identity | Byte-identical full CRC and admitted command logs for the same inputs. No change in command application tick after admission. |
| Frame pacing | At least 10% lower CPU-frame p99 against production inline in the primary CPU-bound scene, beyond baseline variation. Compare the median of per-run p99 values. Keep light and GPU-bound controls within baseline variation. |
| Tick budget | Sustain the configured rate, normally 30 ticks/s. At live CRC cadence require p99 below 16.7 ms and no tick above 33.3 ms. Check both simulation logic and the full tick through publication, including snapshot capture. Track the goal of every tick below 16.7 ms. |
| Tick regularity | Proposed diagnostic target pending validation. At normal speed on an idle machine, aim for p99 start lateness below 2 ms and no worse than inline. Also report loaded runs and fallback timer behavior. |
| Local feedback | No additional simulation tick for camera, cursor, hover, local previews, selection flashes, voice requests or overlay toggles. Demonstrate a response on the input frame even when the next tick is held. Report actual display and playback timing separately from submission. |
| Authoritative response | At fixed 60 Hz require **both median and p99 input-to-visible regressions ≤ 16.7 ms** against production inline. Subtract baseline from candidate separately at each percentile. Report high-refresh results too. Submission-only measurements leave this gate open. |
| Freshness and memory | No sustained growth in snapshot age, pending events or requests. Queues drain after forced stalls. Account for the largest exceptional tick batch and outstanding references. |
| Lifecycle | Live controls, repeated load/restart, transition, focus loss, save failure, cancellation and exit pass without owner violations, missed events or hangs. |

### Implementation checks and rollback

Use the root commands below as each package lands. Extend the filters for the new tests. Include the debug, analysis and AddressSanitizer checks for 09h, 10s, 10, 10a, 11a, 11 and 14c. Keep the [MSVC compiler policy](DECISIONS.md#msvc-is-the-only-compiler).

```powershell
.\dev.cmd build alamo_game
.\dev.cmd test -R "alamo_game_(tactical_hud_feed|world_pick|tactical_targeting|sim_gate|frame_overlay)_tests"
.\dev.cmd test -R "alamo_(commands_tests|sim_tests|sim_save_continue|game_session_tests|jobs_crc_tests)"
.\dev.cmd test -R "alamo_(jobs_tests|lua_story_tests|lua_save_tests|render_sim_tests)"
.\dev.cmd test -R "alamo_(game_audio_host_tests|game_display_tests|render_r5_tests|lua_script_remaining_tests)"
.\dev.cmd check
.\dev.cmd suite retail
.\dev.cmd suite vulkan
.\dev.cmd check --preset debug
.\dev.cmd check --preset analyze
.\dev.cmd check --preset asan
```

- Register data and GPU coverage in [test suites](../tests/test_suites.txt). For new synthetic tests regenerate and review the required list with `dev.cmd suite synthetic --write-required`. Record the relevant local suite results in the pull request. Keep generated traces and benchmark files under `build/`.
- For changes within [simulation paths](../tests/simulation_paths.txt) declare `Behaviour: none` and verify the behavior check. If outcomes change, investigate the first differing tick. Separate any intentional behavior change for its own decision and review. Do not refresh references to legitimize divergence.
- When the public option is exposed, update the Command Center [flag fixture](../launcher/src/testdata/game_flags.json), run `alamo_game_list_flags`, `dev.cmd launcher` and `dev.cmd launcher-test`. Smoke-test effective mode and inline fallback in the [internal package](DEVELOPMENT.md#internal-packages). Update [simulation lanes](SIMULATION.md#lanes-and-the-lane-boundary-rule), latency documentation and developer launch instructions when overlap ships.
- For each promotion attach the commit, configurations, full correctness matrix, paired timings, memory peaks, visible latency evidence and fallback results. On regression, select inline at the next session start, revert the affected default if necessary and retain the failing trace. A fatal mid-session error follows the cancellation protocol. Do not move a live world across threads to recover.

**First review.** Bring the production trace, isolated-render cost, copied-HUD equivalence and allocation measurements to Decision A. Keep the trial internal and retain inline execution as the default until each mode passes its own release review.
