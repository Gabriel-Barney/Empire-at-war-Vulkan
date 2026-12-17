# Moving simulation off the main render thread

**Revision 5 · [Multithreading proposal, Track 1](multithreading-rework-proposal-v2.md) · Draft for review**

Give each supported game session one simulation owner. It advances the fixed-step game independently while the main thread handles input, camera, UI, sound and Vulkan. A slow tick may temporarily freeze ship motion. The player should still be able to pan, hover and open a menu. A slow renderer may skip poses. It must still play each ordered cue once and send gameplay feedback in the right order.

**Start with a rendered space battle.** Record the production path (01) while a separate change proves the tactical HUD can read copied values (02). Repeat the recording with frame preparation on the main thread and asset streaming still asynchronous (01a). Measure the cost paid on every frame against the simulation work that can move off tick frames.

[Ownership](#ownership-and-data-flow) · [Task sizes](#implementation-sequence) · [Correctness tests](#correctness-matrix) · [Benchmark protocol](#performance-protocol) · [Release criteria](#release-criteria) · [Commands and rollback](#implementation-checks-and-rollback)

| Milestone | Deliverable | Exit condition |
|---|---|---|
| [A · Measure net cost](#a--measure-the-net-cost-and-prove-one-copied-reader) | Production and serial frame preparation baselines, copied HUD | A comparable replay shows enough potential to justify a trial. Test an alternative worker policy if serial preparation would erase the gain. |
| [S · Test feasibility](#s--test-overlap-with-a-reduced-presentation) | One internal replay with reduced presentation | The camera moves during a held tick. The replay is deterministic, exits safely and demonstrates a repeatable saving in milliseconds. |
| [B · Isolate presentation](#b--run-the-space-battle-through-the-interface-while-inline) | Full inline space battle on owned data | Check immediate feedback, capture cost, profiling, concurrent asset reads and teardown. Remove access to live state. |
| [C · Measure the complete replay](#c--prove-overlap-with-full-presentation-in-one-controlled-replay) | The same battle with full HUD, audio and events | Confirm the 10% CPU-frame p99 target against production, identical gameplay and bounded memory. |
| [D · Enable live space play](#d--make-a-complete-live-space-session-safe) | Opt-in session from creation through exit | Validate interactive orders, story, pause, saves, failed loads, restarts and shutdown under contention. |
| [E · Expand by mode](#e--extend-coverage-and-decide-defaults) | Land and campaign trials | Decide defaults independently for each supported mode against the release gates. |

## What changed in Revision 5

| Concern | Resolution | Evidence required |
|---|---|---|
| Serial frame preparation can force asset loads onto the main thread | Keep particle, model and shader work asynchronous in performance runs. Permit synchronous loads in zero-worker correctness tests. | Trace cold spawns and teardown as well as warmed scenes. Verify concurrent reads against the existing VFS contract. |
| A small trial can overstate the gain | Keep immutable story text and ownership checks before the first replay. Use S to test feasibility and C for the full performance decision. | Report paired p99 savings in milliseconds and percent, baseline variation and a confidence interval. Decide at fixed sample counts. |
| Tick time and publication have different deadlines | Keep the logic p99 goal below 16.7 ms. Complete publication within the active tick period. | Report both distributions, deadline misses and snapshot age. At 60 Hz keep both median and p99 authoritative latency regressions at or below 16.7 ms. |
| Overlay work can stall either thread | Publish non-allied prevention circles and grid geometry. Build the mask on demand and cache it on main. | Compare each cell with the existing sampler and time hidden, first-open, unchanged and invalidated views. |
| Load and pacing changes can alter gameplay | Preserve Lua store selection through failed loads. Keep campaign polls coupled to the existing presentation schedule. | Check missing keys, writes and deletion in each store. Compare campaign poll and tick traces across frame rates and transitions. |

## Preplanning

**Affected.** Game host, command admission, pacing, tactical and galactic presentation, audio, story feedback, profiling, renderer jobs, VFS concurrency, save participants and launch options. Keep the command recording, save sections, Lua 5.0.2 behavior, AI timing, VFS rules, public mod interfaces and release packaging compatible. Thread selection is an execution option outside the saved simulation settings.

**Checked.** Engine references use `10cd3c49`. This plan combines both Revision 4 drafts. The [original rollout criteria](multithreading-rework-proposal-v2.md#benchmark-protocol-and-rollout-gates) set a 10% CPU-frame p99 improvement beyond baseline variation and at most one display interval of additional p99 input latency. Revision 5 applies the performance target with full presentation and retains the same latency limit for the median.

| Current path | What matters for the split |
|---|---|
| [App::frame](../engine/apps/game/app/app_frame.cpp#L840), [App::step_sim and post_tick](../engine/apps/game/app/app_input.cpp#L32) | The frame advances simulation inside story playback, consumes tick results, then renders. The existing snapshot timer includes audio and UI work. The frame also reads session state after stepping. `App::submit` calls `App::respond` synchronously on click, reading live `ObjectStore`, `LiveBattleReadView` and `GalacticSim`. |
| [GameSession](../engine/apps/game/src/game_session.cpp#L595), [SimHost](../engine/apps/sim/src/sim_host.cpp#L703), [pacing](../engine/apps/sim/src/pacing.cpp) | Keep the session's after-tick work, T2 ordering and one tick per pacing poll. There are separate holds for the menu, movies, transitions, scripts and gameplay pause. |
| [BattleReadView](../engine/apps/sim/include/alamo/sim/battle_read_view.hpp), [TacticalHudFeed](../engine/apps/game/include/alamo/game/tactical_hud_feed.hpp) | A read-only live adapter still borrows a battle. HUD callbacks, store access, map data and diplomacy can outlive the frame that prepared them. |
| [BattleView setup](../engine/apps/game/app/game_render.cpp#L566), [capture](../engine/apps/game/app/game_render.cpp#L841), [SnapshotBuffer](../engine/render/include/alamo/render/sim_snapshot.hpp#L822) | Capture uses `gpu_->js`, renderer tables, live animation, previous poses and a UI overlay flag. Mesh and flame callbacks retain the session. Separate capture inputs from view state. |
| [Session entry](../engine/apps/game/app/app_session.cpp#L721), [save implementation](../engine/apps/game/src/game_session_save.cpp#L207), [save dialog](../engine/apps/game/app/app_screens.cpp#L514) | Saving calls back into App. `check_save` runs a full `host_->save` and caches it, then the dialog refreshes the game chunk at the click. Battle entry can autosave before a player issues any input. |
| [Job slots](../engine/jobs/include/alamo/jobs/job_system.hpp#L180), [wait helping](../engine/jobs/src/job_system.cpp#L418), [profiler](../engine/core/src/profile.cpp#L113), [overlay](../engine/apps/game/app/frame_overlay.cpp#L234) | External callers share slot zero. A waiter can execute unrelated work. Tick start resets global counters and the overlay can reset or read the tick ring during a tick. |
| [Particle loading](../engine/render/particles/src/particle_data.cpp#L425), [model streaming](../engine/render/src/renderer_graph.cpp#L1404), [shader translation](../engine/render/src/renderer_xlat.cpp#L105) | All three can execute synchronously with a serial job system. Changing the pool for the whole renderer would change more than frame preparation. |
| [VFS contract](../engine/vfs/include/alamo/vfs/vfs.hpp#L30), [existing concurrent reads](../engine/vfs/tests/test_vfs.cpp#L326), [avoidance models](../engine/apps/sim/src/battle_catalog.cpp#L1333) | VFS const operations support concurrent reads. The catalog builds a missing model outside its cache lock. Test concurrent consumers, cache insertion and asset lifetimes during unload. |
| [Load flow](../engine/apps/game/app/app_screens.cpp#L529), [Lua fallback](../engine/lua/src/bind_script_remaining.cpp#L1244) | The replacement is constructed while the outgoing session is alive. [Starting a session](../engine/apps/sim/src/sim_host.cpp#L179) clears process fallback values. [Restore](../engine/apps/sim/src/sim_host_save.cpp#L332) replaces them. Test the effect on a surviving session even without overlap. |
| [Campaign schedule](../engine/apps/game/app/game_display.cpp#L317), [frame loop](../engine/apps/game/app/game_main.cpp#L542) | The main loop calls `after_present` after the limiter. Only a frame that polled the campaign arms the next delay. Intermediate draws leave the deadline alone. |
| [Host read lint](../tools/lint/check_game_host_reads.py#L22) | The current rule matches named battle accessors. Direct host reads and captured session references need additional checks. |

**Standing decisions.** [Current focus lifted](DECISIONS.md#current-focus-lifted) and [Side goals deferral lifted](DECISIONS.md#side-goals-deferral-lifted) supersede v2's focus exception as of 2026-12-17. Performance work can begin. [Rule 3](SIMULATION.md#determinism-rules), [live and benchmark settings](DECISIONS.md#live-play-and-battle-saves), [refresh-rate interpolation](DECISIONS.md#graphics-and-display), [save CRC timing](DECISIONS.md#a-save-records-its-crc-when-it-is-written) and the [AI lane default](DECISIONS.md#the-ai-lane-stays-off-by-default) still apply. Follow the [mod loading rule](MODS.md#the-agnostic-loading-rule) for every workload.

**Test seams.** Reuse game session, HUD, command, pacing, save/continue, renderer and worker-count tests listed below. Add an owner comparison harness because a headless tick test alone cannot prove that the window stays responsive.

**Decision scope.** Neither measurement nor the internal trial changes the shipping default. The [simulation lanes section](SIMULATION.md#lanes-and-the-lane-boundary-rule) describes the current lack of overlap. Document the experimental mode when it lands. Keep new policy choices separate from the standing decisions.

| Choice | When to resolve | Proposed treatment |
|---|---|---|
| Worker policy | 01a and 12 | Keep asynchronous streaming in every production comparison. Choose the simplest safe frame preparation policy that meets the target at a matched worker budget. |
| Failed load | 14c | Park the outgoing session, preserve its generation and resume it on failure. |
| Campaign pacing | 18a and 19a | Reproduce the current schedule using a presentation signal. Measure any renderer-independent alternative as a separate behavior change. |
| Tick regularity | Before promotion | Collect the proposed 2 ms lateness target on representative machines before adopting it as a release requirement. |
| Benchmark sampling | Before collecting 01 | The [paired protocol](#paired-performance-decision) proposes two planned decisions at 10 and 20 pairs. Fix the sample counts, noise measure and primary comparison before timing. |

**Blockers.** None for measurement. Existing local TR fleet and heavy-space probes ran without rendering and reported stale fingerprints. Regenerate valid scenarios for the chosen build and verify each before timing. Those captures cannot establish a frame-time benefit.

## Ownership and data flow

| Main thread | Simulation owner | Shared under explicit lifetime rules |
|---|---|---|
| Window, input sampling, cursor, camera, HUD layout, local previews and unit voice responses, audio playback, movies, presentation-only UI toggles (such as reinforcement overlay), mutable scene caches, GPU resources and submission | One GameSession and SimHost, command scheduler, mode stack, game clocks, object stores, RNG, story execution, save state, capture jobs and capture history | Immutable definitions, a pinned VFS with concurrent const reads and asset metadata pinned to the session, owned request values, immutable publications, sequenced events and replies |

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

2. **Pace on the owner.** Carry UI holds as ordered values. Preserve [gate inputs](../engine/apps/game/app/app_input.cpp#L159), normal 30 Hz pacing, speed changes, fast mode, cinematic precedence and single-step behavior. Use a [high-resolution waitable timer](../engine/apps/game/app/game_display.cpp#L358) and a control event. Test the fallback when timer creation fails. Recheck the gate on wake, service controls while paused and allow one tick per pacing poll. Tactical ticks have no presentation clock dependency. Keep the [campaign polling rule](#campaign-pacing-for-18a-and-19a) when in the galaxy. Never skip or speculate to recover time.
3. **Publish one coherent tick.** Finish the existing tick and session callbacks. Build the capture privately on the simulation owner's pool, append its event batch, then expose the pair and highest committed sequence together. Include generation, mode instance, tick, completion time, prior completion, effective period and any hold state needed for display. Retain immutable values or explicitly pinned immutable data. Forbid borrowed store, Lua, map, GPU-core and animation pointers across the exchange. Keep the producer's previous capture for effects that depend on consecutive ticks. Keep overlay visibility on main and publish the facts it needs independently.
4. **Draw from one acquisition.** Pick against the geometry the user saw. Retain one pair for the frame, drain events through its cursor in order and acknowledge consumption. Repeated draws must not repeat effects. Use [render_alpha](../engine/apps/game/app/app_screens.cpp#L87) with published timing, clamp to the last pose on a late tick and reset history on load, mode change or discontinuity. Update the camera, cursor, hover, selection flash and local voice responses without waiting for admission.
5. **Bound memory and capture churn.** Begin with short critical sections and reference-counted immutable views. Retain only the latest pair and the pair held by presentation, plus capture in progress. Track per-tick capture time and allocation bytes. Recycle builder storage only after every reader releases it. Reuse unchanged HUD data while paused. Bound request count and payload bytes, reserve reply space at acceptance, and measure high-water marks. Refuse new player orders explicitly on saturation. Retain older gameplay feedback for ordered retry and prevent newer orders overtaking it. Reserve a separate path for acknowledgements and cancellation. Size limits from baseline bursts and test with deliberately tiny limits.
6. **Keep events lossless.** Bound pending event bytes and stage at most one extra tick. If the batch exceeds the entire budget, first drain older events, publish the whole exceptional batch and wait for consumption before advancing again. Continue consuming already published events while drawing is suspended. Never expose a cursor past available events. Do not hold exchange locks across gameplay, Lua, audio, disk, GPU calls or waits.
7. **Keep waits one-way.** In live play the main thread never waits synchronously for the owner, including during a modal dialog, window resize or save. It keeps pumping messages and servicing the exchange. The owner may wait for space or an explicit acknowledgement. Before a teardown or fatal join, signal cancellation outside the queues, wake every wait, quiesce jobs, and destroy owner state on its owning thread. Release pinned resources after all readers finish. On failure, retain the last complete view, discard partial output and surface the error.
8. **Separate frame preparation from streaming.** Control parallel drawing independently of background asset work. Pin data used by jobs and snapshots until their last reader finishes. Deliver completed assets to the correct session and mode. Reject stale completions and keep Vulkan resource retirement on the renderer.

## Implementation sequence

The 42 packages retain earlier identifiers. Lettered tasks split work or add coverage. Each row names prerequisites and a verifiable outcome. A decision in the dependency column refers to the exit conditions of that milestone. Technical prerequisites can run early where noted. No simulation behavior change is planned.

**Relative size.** These are planning estimates from the breadth of code each package touches. They are not durations. Revise them at each decision.

| Size | Meaning | Packages |
|---|---|---|
| S | One narrow pull request | 08a, 09c, 20 |
| M | One pull request across several files or subsystems | 01, 01a, 02, 04b, 05a, 05b, 05c, 07a, 08, 09a, 09b, 09d, 09e, 09h, 10, 10a, 11, 12, 13a, 14a, 15a, 15b |
| L | Split into two to four independently checked changes | 03, 04a, 06, 07, 09f, 09g, 10s, 11a, 13b, 14b, 14c, 16, 17, 18b, 19a, 19b |
| XL | Break down by panel before starting | 18a |

### A · Measure the net cost and prove one copied reader

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 01 | Reproducible rendered trace | None | Preserve a runnable production build and record its commit, settings, data, seed, save digest, orders and camera path. Trace tick, capture, HUD/audio, AI capture and collect, Lua, ordered commit, draw build, frame preparation, waits and GPU time separately. Reproduce the admitted CRC log, verify validation is off for timing and measure unchanged-build variation. |
| 01a | Cost of serial frame preparation | 01 | Run draw recording, palettes, particle steps and scene animation inline. Keep simulation workers and asynchronous streaming available. Interleave matched warmed runs with production. Report costs for tick and non-tick frames. Separately trigger previously unseen assets and confirm their loads still take the background path. |
| 02 | Tactical HUD from copied facts | None | Capture hostility, local player, selection and per-unit status first, then queues, teams without models, control groups, names and diplomacy. Keep layout, colors and UI resources local. Compare emitted HUD state with the current feed tick by tick. Destroy or mutate the source world before reading the copy. Preserve hidden-unit behavior. Measure added capture time and allocation bytes per tick. |
| 09a | Exclusive scratch and command buffers | 01 | Identify each slot-indexed writer, its pool and its lifetime. Separate main, simulation and AI caller storage wherever their work can overlap. Force simultaneous use of slot zero and nested jobs. Assert exclusive writes to palettes, scratch and Vulkan command pools, including background slots. |
| 09b | Independent progress during waits | 01a, 09a | Stall simulation jobs, drive a renderer wait, then reverse the roles. Repeat with streaming active. Trace job origin, priority, executing thread and slot. Neither owner may run the other workload while helping. Exercise every candidate worker policy and the serial correctness path. |
| 09c | Reproducible worker allocation | 09b | Record requested and effective foreground and background workers, affinities, reservations and priorities. Compare two versus three reservations. Test zero, one, automatic, hybrid and missing-topology cases. Preserve explicit overrides. Keep the total worker budget fixed across candidate policies. |
| 09g | Isolate mutable session state | None | Investigate failed replacement loads independently of overlap. Seed and compare nonempty values even in inline sessions. Audit mutable process state used by start, tick, restore and shutdown. Isolate host fallback values without changing AI precedence or either serialized section. |

**Scheduling.** Start 01 and 02 independently, then 01a. Only those three are required for the initial estimate. If serial preparation looks too costly, run 09a–09c before deciding. Otherwise run them before 10s. Task 09g can proceed independently of A and S. Its proof is required for 10a and 14c.

**Worker isolation for 09a–09c.** The [game currently wires one pool](../engine/apps/game/app/game_main.cpp#L124) into multiple consumers. [External callers share slot zero](../engine/jobs/src/job_system.cpp#L207), and [waiting can execute unrelated foreground work](../engine/jobs/src/job_system.cpp#L418). Check renderer [palettes](../engine/render/src/renderer_draw.cpp#L1054) and [secondary command buffers](../engine/render/src/renderer_graph.cpp#L837) with two concurrent callers. Instrument model streaming, particles, shader translation, pipeline warm-up and nested waits. A separate pool still needs independent storage if two callers index a global array by slot.

**Streaming policy for 01a, 09b and 09c**

| Run | Frame preparation | Asset work and acceptance |
|---|---|---|
| Production and performance comparisons | Use the selected frame policy, including main-thread-only preparation in 01a. | Retain a non-serial context for background particle loads, model loads and shader translation. Count all workers in the allocation report. The policy change must cause zero new synchronous fallbacks on those paths. |
| Cold asset and teardown stress | Exercise the same worker policies as production with forced cache misses. | Record requests, queue delays, thread IDs, readiness, waits and synchronous fallbacks. Fail on a stale completion, unplanned synchronous fallback or use after retirement. Keep these samples separate from warmed frame timings. |
| Zero-worker determinism | Execute frame preparation and simulation jobs serially. The dedicated session owner still exists in the threaded test. | The [job system](../engine/jobs/src/job_system.cpp#L152) creates no background workers here. Allow synchronous loading. Compare commands, CRCs, ownership, progress and cleanup. Exclude these runs from performance conclusions. |

Keep `Priority::Background` for streaming. Use explicit frame-work controls instead of passing a serial job system to all renderer consumers. Check nested waits, shutdown and first use. Matching worker counts alone cannot prevent a blocked caller from helping an unrelated queue.

**Lua values for 09g.** Preserve [the existing Get and Set branches](../engine/lua/src/bind_script_remaining.cpp#L517). Select the destination once per call. A missing key returns the selected store's missing result without searching a lower-priority store.

| VM configuration | Reads, writes and deletion |
|---|---|
| Explicitly attached table, even with an AI host | Use only the attached table. |
| AI host without an attached table | Use only the AI host and preserve its command and prediction behavior. |
| Neither, inside a game session | Use that session's distinct fallback table. Do not install it using `attach_global_values`, which would take priority over AI. |
| Neither, standalone VM | Preserve the existing process fallback. |

Seed the same key with different values in every destination. Verify lookup, overwrite, missing key and deletion with `nil`. Check that other stores remain unchanged and that a deleted key does not reappear from another store. Repeat across two sessions, a rejected load and a successful restore. Preserve section order, versions and bytes for equivalent input in [write_globals and read_globals](../engine/apps/sim/src/sim_host_save.cpp#L309). Compare both sections and Lua-visible values directly. The [frame hash](../engine/apps/sim/src/sim_host.cpp#L112) covers the session table and cannot by itself prove fallback isolation.

**Decision A.** Require 01, 01a and 02. Separate CPU work from GPU and presentation waits. Keep the HUD copy cost visible. Starting from the isolated frame samples, subtract only exclusive simulation and capture work that would move off main. Leave UI, audio and other retained costs in place. Recompute p99 from the adjusted frames. Compare with production using the [paired protocol](#paired-performance-decision). This optimistic estimate screens opportunities. Only real overlap can establish a gain.

- If the estimate clears the 10% target beyond baseline variation, proceed to S. If the result is inconclusive, report the uncertainty and hold the decision.
- If the cost of serial frame preparation alone would prevent a pass, validate an isolated render pool through 09a–09c. Repeat 01a and the calculation with that policy at the same total worker budget. This investigation can start before Decision A.
- If neither safe policy shows enough potential, stop overlap work. Keep independently useful tests and fixes, and investigate the measured bottleneck separately.

### S · Test overlap with a reduced presentation

Use one verified tactical save, recorded admissions and a scripted camera. Omit live interaction, HUD drawing, audio playback, interactive saves and media-dependent waits. Retain copied HUD values, immutable story text and the capture costs from 03 on every side. Select a fixture without unsupported gameplay feedback. Fail cleanly if the fixture exceeds that scope.

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 03 | One coherent battle publication | 01, 02, Decision A | Extract [snapshot fill](../engine/render/src/snapshot_fill.cpp) from BattleView. Use the simulation owner's job context, never `gpu_->js`. Pin immutable versions of `table_` and `beam_styles_`. Publish poses, timing and copied HUD values together. Verify an old pair survives further ticks unchanged. Measure copy time and bytes. |
| 04a | Poses and appearance without live callbacks | 03 | Capture pose inputs, sub-mesh visibility, flame proxies, emitter overrides, weather and fog data into the publication. Remove the callbacks that retain the session in [BattleView setup](../engine/apps/game/app/game_render.cpp#L566). Destroying the session after capture leaves the next draw unchanged. |
| 08a | Lua close checks its owner | None | Make [LuaVm destruction](../engine/lua/src/lua_vm.cpp#L458) check ownership before `lua_close` in debug builds. Add a negative test that detects a foreign close before Lua runs. |
| 09e | Immutable story text for new and loaded sessions | None | Remove the App capture from story lookup. Bind a pinned, immutable text source before the first possible lookup in both startup paths. Exercise Lua dialog text after releasing the UI fixture and compare translated, non-ASCII and missing IDs with the inline reference. |
| 10s | Safety checks before threaded replay | 04a, 08a, 09b, 09c, 09e | Prove session startup, failed restore, one tick, capture, concurrent reads, cancellation and teardown in a controlled harness. Split by lifecycle, streaming and exchange tests. Complete every check below before 11a. |
| 11a | Reduced threaded replay | 10s | Construct, load, run and destroy one session on its owner. Exchange the immutable publication, timing, errors and a stop signal. Hold a tick while moving the camera. Compare admitted commands, per-tick CRCs and paired frame measurements with both inline controls. |

**Story text for 09e.** [Session entry](../engine/apps/game/app/app_session.cpp#L631) currently captures App to read UI text. [Loading a save](../engine/apps/game/app/app_screens.cpp#L529) can [start and restore the session](../engine/apps/game/src/game_session_save.cpp#L469) before that entry hook runs. Pass the immutable source through construction and restore, including tactical story setup. Preserve the active language, mod lookup order, encoding and missing-ID fallback. Compare the first lookup during startup and the first lookup after restore. Keep the source alive through VM shutdown.

**Mandatory checks for 10s**

1. Trace creation, calls, finalization and close for every VM, including failed initialization and cancellation. Join AI and detached GC work before destruction. Verify no foreign close and no VM left alive. Use immutable text even when the fixture normally has no dialog.
2. Pin scene and capture inputs for the warmed replay. Detect unexpected loads and callbacks into App. Separately force a concurrent VFS read by the simulation and a streaming worker, then retire the scene. Retain a view across capture and teardown and draw it with live renderer resources. Retire GPU resources only after their outstanding frames finish.
3. Prove slot isolation, nested waits and independent progress using 09a–09c. Exercise asynchronous streaming under contention and a separate zero-worker correctness run. A renderer wait cannot execute simulation work or vice versa.
4. Use the isolated profiler from 08 if available. Otherwise disable the shared tick profiler, overlay controls and ring reads. Use independent per-thread timestamps with common frame and tick IDs in every comparison. Verify profiling state before running.
5. Use a bounded, synchronized handoff. Inject a capture failure and request stop during pacing, publication and a held tick. Wake waits independently of queue capacity. Join only after cancellation. Verify the last complete view stays valid, the window remains responsive and no jobs or threads survive.

**Decision S.** Require matching CRCs and commands, clean cancellation, responsive camera movement during a held tick and a repeatable net gain against production scheduling with the same reduced presentation. Use the [feasibility rule](#paired-performance-decision). Report absolute milliseconds saved and percent improvement. The comparison with inline using the trial's worker policy isolates overlap itself.

Removing HUD drawing shrinks the baseline while HUD capture still costs time. Saving 1 ms on a 10 ms frame is 10%. Saving the same 1 ms on a 15 ms frame is 6.7%. Flag small margins explicitly. S establishes feasibility only. Restore the complete workload in C before applying the 10% performance gate. If a correct trial shows no gain, address one measured cause and repeat once with a newly identified build. Report an inconclusive trial as such. Do not pool different builds or select the best run.

### B · Run the space battle through the interface while inline

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 04b | Effects survive skipped views | 04a, Decision S | Compute zaps and ability changes from consecutive captures. Move transient effects into the ordered stream with origin tick and owned payload. Preserve accumulated particle steps. A one-tick effect fires once across a three-tick render gap and a repeated frame. |
| 05a | Ordered audio cues | 04b | Split the audio part of post-tick from playback. Copy animation sound ID, name, position, visibility, spin-away deaths and battle cues at the tick. Keep listener, mixing and local voice selection on main. Under skipped and repeated frames compare cue order, tick, count and visibility against inline consumption. |
| 05b | Ordered battle notices | 04b | Copy bombardment, reserve, victory, radar, superweapon camera and intro cues at the tick. Keep banners, flashes and movies on main. Compare notice order, tick and count against inline consumption under the same skipped and repeated frames. |
| 05c | Immediate unit voices and selection flashes | 03, Decision S | Replace live reads in [App::respond](../engine/apps/game/app/app_input.cpp#L223) and `GameAudioHost::OrderWorld` with copied unit, selection and allegiance facts plus current local modifiers. Preserve click order, rapid flash and double-click voice suppression. Hold admission and verify one local response on the input frame, with no replay on acknowledgement. |
| 06 | Selection and commands through admission | 05c | Replace direct submits, optimistic selection expiry and rename timing with correlated requests and real acknowledgements. Correlate any refusal with the request and reconcile predicted selection without replaying audio. Move pause, resume, single-step where supported, speed, fleet cohesion and gate reasons through the same ordered path. Test either side of cutoff, refusal, stale generation and destroyed target with reused storage. Compare admitted bytes and the tick of effect. |
| 07 | Picking, targeting and placement independent of live state | 06 | Capture pick radii, visibility, ownership, target flags and formation facts. Use the displayed interpolated pose for picking. Extract pure fleet preview calculations or ask the owner for a tagged preview. Coalesce only superseded preview queries. Discard outdated replies. Verify drag, fleet locks, reinforcement and build placement against current rules, including a target that disappears. |
| 07a | Immediate reinforcement overlay | 03, Decision S | Publish grid geometry and prevention circles filtered for the local player. On main, build the mask when visible and reuse it while the inputs match. Test alliances, radius boundaries and paused toggles against the current sampler. Measure CPU time on both threads. |
| 08 | Profiler safe during a tick | 01 | Move tick ring start, stop, reset and collection to owner-safe points with proper synchronization. Publish completed records for F11, Shift+F11 and final reports. Isolate simulation `add_zone_ns` / `add_busy_ns` accumulators from render and background-streaming work so `begin_tick()` never resets render or streaming counters and concurrent frame/streaming work never pollutes tick totals. Match tick and frame IDs on a common clock. Toggle capture mid-tick and wrap the ring without torn records or double counting. |
| 09d | Asset lifetime and concurrent reads | 03, Decision S | Resolve lazy capture inputs on their owner. Force simultaneous uncached reads, model and particle requests, shader translation, resize and unload. Keep an old view alive across scene teardown. Compare data with serial reads and reject late completions for a retired generation. |
| 09f | Prevent new live presentation reads | 02, Decision S | Extend the host-read lint with a shrinking list of legacy call sites. Cover `session_->host()`, indirect helpers and stored callbacks. Reject new sites even when another is removed in the same file. Use runtime owner assertions to catch aliases the lint misses. |
| 09h | Race coverage within the MSVC toolchain | 09b, Decision S | Test the bounded exchange in a small library without a game or GPU. Add test hooks at each lock, publish, wait and wake, and drive them through enumerated and seeded random schedules. Print the seed on failure. Add debug owner stamps and an immutability check on retained views. Include these tests in the debug, `/analyze` and AddressSanitizer checks. |

**Local feedback for 05c and 06.** The current [submit path](../engine/apps/game/app/app_input.cpp#L243) responds before submitting an order. Preserve the distinction between the player's click and the command taking effect. Render a selection flash and request unit playback locally without waiting for the next tick. Test a refused order, a full inbox, double-click, stale target and an acknowledgement arriving after a newer selection. Local feedback must never alter the recorded command or confirm a gameplay outcome.

**Reinforcement overlay for 07a**

1. On each relevant space tick, capture the local player's grid dimensions, box, cell size and validity alongside [prevention circles](../engine/apps/sim/src/tactical_battle_fog.cpp#L563). Apply the [existing alliance rule](../engine/tactical/fog/src/fog_of_war.cpp#L107) on the owner, including its fallback for out-of-range owners. Publish only non-allied circles. Keep the distinction between an unavailable grid and a valid grid with no blockers.
2. Keep the [toggle and conversion](../engine/apps/game/app/game_render.cpp#L1138) on main. Share the [cell-centre calculation](../engine/tactical/fog/src/fog_grid.cpp#L75) and [sampling math](../engine/tactical/fog/src/fog_of_war.cpp#L556). Preserve the top row's orientation and strict squared-distance comparison. This avoids [copying the fog input again](../engine/render/src/sim_snapshot.cpp#L1185) on every hidden tick. The simulation still validates placement, including point fog.
3. Cache the mask separately from the fog texture. Key it by session, mode, player, grid geometry and filtered circle data. Rebuild only when visible and those inputs change. Test movement, spawn, flush, ownership or alliance changes, exact-radius points, zero circles, new grids, load and off → on → off while paused.
4. Require cell-for-cell agreement with the current mask. Measure the owner's scan and copy cost, bytes published, first open, cached redraw and invalidation p99 on main in a dense battle. If visible updates stall frames, compare owner-built masks and report their hidden-tick cost before choosing. Retain local toggling and the same validation rules.

**Profiling and capture for 08.** Attribute work by its originating workload and tick or frame, including nested jobs and waits. [Job execution](../engine/jobs/src/job_system.cpp#L405) currently reports busy time by slot. Two pools can report the same slot number. Make resets and snapshots independent for simulation, rendering and background streaming. Deliberately overlap a known render or streaming job with tick start and ring rollover. Verify it appears exactly once in the correct data and leaves simulation totals unaffected. The overlay consumes completed records only.

**Asset lifetime and VFS coverage for 09d.** Extend the existing [eight-thread read test](../engine/vfs/tests/test_vfs.cpp#L326) with realistic consumers. Exercise loose files and MEG archives. Run [avoidance model construction](../engine/apps/sim/src/battle_catalog.cpp#L1333) and model streaming against the same uncached asset while particles load. Trigger a reinforcement with an unseen model and shader. Compare bytes, resolution and cache results with serial execution. Check first-use synchronization and keep the VFS and capture tables alive through the last read.

Force resize, unload and replacement while jobs are in flight. Never install a late result in another session. Resolve [lazy model entries](../engine/apps/sim/src/game_modes.cpp#L216) on their owner, keep mutable pose caches and Vulkan objects on main and respect outstanding GPU frames. Investigate a failing consumer or cache before changing the VFS. Repeat the replacement case in 15b with a live load.

**Race coverage for 09h.** The [MSVC toolchain](DECISIONS.md#msvc-is-the-only-compiler) lacks a thread sanitizer here. AddressSanitizer catches lifetime errors, and CRCs compare simulation state. Neither proves that a presentation read was coherent. Keep shared mutable state small, test the exchange under controlled schedules and enforce owner checks elsewhere. Document remaining risks at promotion.

**Decision B.** Complete S and all B packages. Run the full space replay inline. Require zero permitted live access sites reachable by that replay. Include input, HUD, audio, story, render, diagnostics, setup and cleanup. Fail safely on unsupported paths. Verify owner assertions, profiler accounting, VFS and asset stress, event ordering and local feedback under a held tick. Compare the added time and bytes for HUD, picking, fog, poses and cues against 01 and 02, including peak retention during stalls. Investigate any tick budget miss before timing C.

### C · Prove overlap with full presentation in one controlled replay

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 10 | Bounded exchange under a hostile schedule | 04b, 06, 09h | Exercise the inline exchange with a scripted clock and two test participants. Pause the consumer, saturate each queue, exceed one event budget, cancel a blocked producer and inject capture failure. Check cursor order, maximum retained bytes, explicit refusals, reply retention and clean shutdown. |
| 10a | Lua ownership across the session lifetime | 09e, 09g, 10, 10s | In a windowless test, create, initialize, load, tick and destroy a session on its chosen owner. Trace VM creation, permitted transfers, finalizers and close. Force partial initialization failure, failed restore, cancellation during a tick and shutdown with AI or GC work outstanding. Verify every created VM closes once on its rightful owner. |
| 11 | Dedicated owner for a recorded space battle | 05a, 05b, 07, 07a, 08, 09d, 09f, 10a, 11a, Decision B | Replace the reduced driver from 11a with a test-only owner selection in the real-time replay driver, now with full presentation. Start from a verified tactical save, load and destroy on the owner, and use the same rendering path as inline. No live save, interactive branch, story-dependent wait or campaign transition in this fixture. Hold a tick while the camera moves and hold presentation while ticks publish. Both runs must complete with identical admitted commands, CRCs and ordered events. |
| 12 | Measured full replay | 09c, 11 | Run the full correctness matrix and paired comparisons with HUD, audio and transient effects. Measure frame preparation, streaming, capture, publication and help during waits. Exercise delayed presentation and zero workers separately. Probe local clicks outside the fixed command replay. |

**Lua lifetime gate for 10a.** [LuaVm construction](../engine/lua/src/lua_vm.cpp#L416) records the creator. [Destruction](../engine/lua/src/lua_vm.cpp#L458) calls `lua_close` without checking ownership until 08a lands. Keep normal script calls on the owner. Respect [detached collection](../engine/lua/include/alamo/lua/lua_vm.hpp#L9) and the existing [AI claim and return](../engine/apps/sim/src/battle_ai.cpp#L579), including exceptional joins. Cancel waits, finish outstanding work and reclaim transferred VMs before finalization. Release the session and its Lua state on the owner before the main thread completes its join. Compare AI lane on and off separately against matching references. Block 11 on any leaked VM, unexpected transfer or access after close.

**Decision C.** Require the replay checks from S with the complete HUD, audio and ordered effects. Apply the [full performance decision](#paired-performance-decision) against production inline. Require the separate logic and publication budgets, bounded queues and memory, and immediate local feedback. Verify the light and GPU-bound controls. A missed or inconclusive target keeps the trial internal. A pass enables live testing in D. Task 16 must still verify actual input-to-display latency before promotion. Keep the fixed-frames benchmark inline.

### D · Make a complete live space session safe

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 13a | Feedback inventory and gameplay notifications | 05a, 05b, 06, 09e, Decision C | Inventory [story playback](../engine/apps/game/app/app_frame.cpp#L840), cinematics, ESC, advisor, movie and speech callbacks, and classify each under the feedback rule below. Copy presentation-only operations using the text source from 09e. Preserve GameSession::notify_story_ui and the original tick of gameplay feedback. Test delayed, duplicate and old-generation callbacks. |
| 13b | Media that gates the next tick | 13a | Give each gating operation an ID and an acknowledgement. Cover a movie that pauses gameplay, the cinematic rate lock and speech completion. Test cancellation, a full normal inbox and a stalled main thread. |
| 14a | Asynchronous save eligibility and dialog cancellation | 10, 13b | Replace synchronous menu and dialog checks with an owner request and a pending UI state. Open, close and reopen on the same tick, cancel while a payload is pending, then deliver the old reply. Verify the current dialog alone updates, checks coalesce, input stays responsive and no file or CRC record is created. |
| 14b | Consistent save and continuation | 10a, 14a | Revalidate eligibility at the save click and use the checkpoint protocol for manual saves, battle-entry autosave and reachable export paths. Compare inline and threaded continuation. Cover a paused fade, changed submissions, repeated saves on one tick, failed writes and shutdown at each wait. |
| 14c | Load beside a parked session | 09g, 14b | Follow the load protocol below. Fail the load at file read, rebuild, data mismatch and restore. Each time the old game must continue with the same fallback values, session values and CRCs as a run that never tried to load. Load the same save twice, cancel during construction, and deliver callbacks from the retired session. |
| 15a | Skirmish from start to exit | 11, 14b | Drive new game, hidden galaxy, tactical setup, battle-entry autosave, victory and exit to menu. Publish immutable setup data before building the scene. Drain outgoing cues before a planned mode switch. Test closing the window during each wait and an owner exception during setup. |
| 15b | Restart and repeated loads | 14c, 15a | Drive restart, load from battle and repeated loads. Reject stale requests even when loading the same save twice. Load during asset streaming and reject old completions. Check that threads, sessions, VMs and retained memory return to their starting counts. |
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
| 18a | Galactic presentation inline | 03, 09f | Extend the [galactic snapshot](../engine/render/galactic/src/galactic_snapshot.cpp) with diplomacy, economy, planet and fleet facts, queues, advisor, prompts and action availability. Split by panel. Record the current campaign poll, frame-completion and tick traces. Match HUD, pause and fast-forward behavior. |
| 18b | Galactic input and dialogs inline | 06, 18a | Route fleet and planet orders, selection and special dialogs through admission. Keep previews and unit voices local using copied data. Test a planet or fleet changing owner before the reply. |
| 19a | Opt-in campaign through one battle and back | 13b, 14c, 17, 18b | Verify campaign poll signals against 18a. Keep one owner through galaxy, prompt, auto-resolve or battle, result write-back and return. Include transition saves. Compare uninterrupted play with save/continue around each transition. |
| 19b | Campaign special cases | 19a | Exercise linked battles, scripted waits, corruption, tactical story and campaign end. Repeat the save/continue comparison around each. |
| 20 | Separate default decision per supported mode | 16 for space, 17 for land, 19b for campaign | Apply the release gates below separately. Keep inline selection available, document effective behavior and retain the fallback tests. Change a default in an isolated pull request with the evidence attached. |

#### Campaign pacing for 18a and 19a

Preserve the [current poll schedule](../engine/apps/game/app/game_display.cpp#L317). The simulation owner advances the campaign only at eligible frame polls. A slow renderer can therefore slow campaign progress. Tactical pacing remains independent of presentation.

- Main sends ordered, generation-tagged poll opportunities with their timestamps at the existing [campaign gate](../engine/apps/game/app/app_input.cpp#L203). Pair each with the corresponding [end-of-frame timestamp after the limiter](../engine/apps/game/app/game_main.cpp#L542). Main continues pumping without waiting for a reply.
- The owner applies `begin` and `after_present` in frame order. Only a frame that actually polled arms a new delay. Intervening draws must never postpone an existing deadline. Keep at most one tick per pacing poll. Do not replay a backlog as catch-up ticks. Bound pending signals and test delayed delivery against the inline schedule.
- Service control, media, load and cancellation traffic even if no frames arrive. Reset the schedule on mode or generation changes and preserve the existing pause, clock-wrap and resume behavior. Reject late signals from the outgoing mode.
- Replay the same scripted clock for capped, uncapped, slow, minimized and restored windows. Compare poll decisions, tick numbers, pause, speed changes and campaign → battle → campaign transitions against [display tests](../engine/apps/game/tests/test_game_display.cpp#L811) and the trace from 18a. Treat any move to renderer-independent campaign timing as a separate behavior decision.

Campaign work can be deferred without blocking a proven skirmish. Keep smoke scripts, attract demos, fixed benchmarks, unsupported loads, export tools and ordinary headless runs inline unless separately qualified. Decide eligibility from execution mode and supported features before opening a session. Do not branch on mod identity. Never switch a running session between owners.

## Verification and release gates

### Correctness matrix

Use barriers, controlled clocks and injected failures for ordering tests. Use wall time only for performance measurement and test timeouts. Compare a known-good inline recording against both implementations. A second run with the same bug in both adapters is insufficient.

| Area | Existing tests to extend or retain | New proof |
|---|---|---|
| HUD, targeting and visibility | `alamo_game_tactical_hud_feed_tests`, `alamo_game_world_pick_tests`, `alamo_game_tactical_targeting_tests`, `alamo_sim_fleet_groups_battle`, `alamo_game_host_reads_lint` | Copy survives source mutation and destruction. Hidden and retired objects cannot be selected through stale IDs. Compare previews and committed orders separately. |
| Local feedback and reinforcement | `alamo_game_audio_host_tests`, `alamo_game_battle_overlay_tests`, `alamo_render_r5_tests` | Hold admission, click and double-click, then refuse the order. Check flash and voice timing, count and identity. Compare cached and rebuilt masks against the current sampler after grid, radius or allegiance changes and while paused. |
| Commands, gates and timing | `alamo_commands_tests`, `alamo_sim_tests`, `alamo_game_sim_gate_tests`, `alamo_game_session_tests` | Admit immediately before and after cutoff. Pause becomes pending then effective when drained. Resume clears the hold before the recorded resume command can drain. Exercise fast, cinematic, menu and movie holds. |
| Effects, story and audio | `alamo_render_sim_tests`, `alamo_game_battle_overlay_tests`, `alamo_game_audio_host_tests`, `alamo_game_story_present_tests` | Repeated frames, skipped views, zero draws while minimized, one-tick effects, old media completion after load and in-order delivery during saturation. |
| Worker isolation | `alamo_jobs_tests`, `alamo_jobs_crc_tests`, `alamo_render_sim_tests` | Force slot-zero overlap, nested waits and opposite-side stalls. Require exclusive scratch access and no forbidden jobs. Show synchronous loading is confined to the expected serial paths. |
| VFS and streaming | `alamo_vfs_tests`, `alamo_render_sim_tests` | Exercise concurrent MEG and loose-file reads, cold spawns, duplicate keys, in-flight teardown and session replacement. Check the actual dispatch thread and completion as well as priority. |
| Exchange races | New synthetic exchange test | Enumerated and seeded schedules from 09h, retained-view checks, owner stamps, and the debug, `/analyze` and AddressSanitizer checks. |
| Lua stores and replacement loads | `alamo_game_session_tests`, `alamo_game_save_tests`, `alamo_lua_script_remaining_tests` | Test the same key in attached, AI and fallback stores, including absent and deleted keys. Fail loads beside a parked session at each stage. Compare both serialized sections, Lua-visible values and subsequent CRCs. |
| Lua and text | `alamo_lua_story_tests`, `alamo_lua_save_tests`, `alamo_game_session_tests` | Verify first-use text and missing IDs on startup and restore without UI access. Trace owner identity through failed setup, AI join, detached GC completion, finalizers and close. No VM survives teardown. |
| Profiling and lifecycle | `alamo_core_profile_tests`, `alamo_game_frame_overlay_tests` | Delay an AI job before and after collect. Hold simulation while rendering, running background jobs and toggling profiling. Verify render/background zones never appear in simulation counters or disappear on reset. Cancel at each wait, including full queues and setup failure. Record owner IDs and detect foreign accesses even when CRCs match. |
| Pacing | `alamo_game_display_tests`, `alamo_game_sim_gate_tests` | Simulate early and delayed wakes, timer fallback, pauses, repeated presents and missing frames. Verify poll deadlines and the one-tick limit. Measure real wake lateness separately. |
| Save eligibility | `alamo_game_session_tests`, `alamo_game_save_tests` | Check repeatedly while paused, cancel and reopen with an old reply pending, saturate the inbox, then change the session. No stale result enables Save. No leaked wait, file write or extra CRC. |
| Persistence | `alamo_sim_save_continue`, `alamo_game_save_tests`, `alamo_game_smoke_saveload` | Save immediately after admission and between AI finish and collect. Compare continued command logs, retained CRC checkpoints and restored presentation sections. Control metadata timestamps for byte comparisons. |
| Rendering and modes | `alamo_render_sim_headless_check`, `alamo_render_sim_anim_crc_check`, `alamo_game_galactic_pick_tests`, `alamo_game_galactic_hud_feed_tests` | Retain rendering-on/off controls. Add a real threaded replay with a scripted camera and presentation faster, slower and intermittently stalled. Compare matched-tick views and event traces independently of simulation CRCs. |

Add a short synthetic exchange test and a longer owner replay test through [the worker-count harness](SIMULATION.md#worker-count-check). Synchronous asset loading is valid at zero workers. Run both adapters even in that configuration. Compare complete per-tick CRC logs with the inline zero-worker reference at **0, 1, 4, 16 and max** workers, one CTest entry per count for long runs. Keep the exact same seed, data, scheduled commands, battle settings and AI configuration. Compare first divergence by tick and system. Require zero unexpected records, missing commands, duplicate events or stale callbacks. Keep the AI lane off by default and exercise its opt-in separately against its own inline reference. Preserve its existing save and digest rules.

### Performance protocol

1. Choose a verified CPU-bound multi-AI space battle before comparing results. Add a light skirmish and GPU-bound control. For expansion include base FoC land and a complete campaign battle cycle, unmodified Thrawn's Revenge tactical and script-heavy galactic saves. Record mod stack and content hashes. Use matched retail evidence for visible behavior where relevant.
2. Preserve the [existing benchmark](../engine/apps/game/app/app_benchmark.cpp) and its fixed-frame reference. For real-time comparison explicitly reproduce live space steering, parallel combat and AI amortization settings on both sides. Benchmark and smoke defaults differ from live play. Reject stale scenarios and mismatched fingerprints. Never reuse a golden created under different settings.
3. Preserve the production executable, matching runtime files, data and hashes under `build/` before changing code. Use the same driver and settings for comparisons. In S, give the baseline the same reduced presentation as the candidate. Record its driver-only differences from production. Use the unmodified full production path for C and promotion.
4. Capture build flags, hardware, driver, CPU topology, resolution, frame cap, VSync, pacing, worker allocation and instrumentation. Use `--crc-every 64` for performance. Check the [startup log](../engine/apps/game/app/game_main.cpp#L128) for `validation off` in every timed run. Live play and benchmarks default to off unless overridden. Retain validation in correctness and smoke runs. Keep heavier profiling in separate matched runs.
5. Keep background streaming asynchronous in every timed configuration. Before broad rollout repeat on a 4–6 core CPU and a hybrid or higher-core CPU. Compare two versus three reservations in [plan_pool](../engine/jobs/src/topology.cpp#L161). Preserve its logical-thread, hybrid and fallback rules, explicit worker overrides, CPU-set controls and zero-worker tests. Verify that the existing priority policy reaches the simulation owner.
6. Report per-run median, p99, worst, sample counts and spread. Record the measured frame and tick ranges. Measure CPU frame work, render preparation, acquire/present waits, display intervals, GPU duration, simulation tick, capture (separately tracking added HUD/pick/cue copy time and per-tick allocation bytes), event processing, job waits, exchange waits, peak retained memory, queue depth, repeated/skipped views and snapshot age. Separate raw input arrival, local immediate feedback (selection flash, unit voice response, preview), admission, execution, publication, first submitted frame with the effect and first displayed frame. Correlate frame IDs with display telemetry. Mark display latency unverified if only submission is available.

| Configuration | Use | Comparison |
|---|---|---|
| Production inline | 01, S and C | Reference for net gains. Use the same presentation scope on both sides of a pair. |
| Inline with serial frame preparation | 01a, S and C | Isolate preparation overhead for tick and non-tick frames. Keep streaming active. |
| Dedicated with serial frame preparation | S and C | Compare with the matching inline policy to isolate overlap and with production to measure net benefit. |
| Inline and dedicated with an isolated render pool | Conditional retry in A using inline only, then S if selected and C for both | Divide a fixed worker budget between pools. Compare matched runs and production. Include the additional owner in the CPU allocation report. |
| Inline and dedicated with restricted helping on a shared pool | Candidate in C after 09a and 09b pass | Verify slot isolation and wait behavior before timing. Compare against the same worker budget and keep the simplest qualifying policy. |

#### Paired performance decision

The [proposal's 10% target](multithreading-rework-proposal-v2.md#benchmark-protocol-and-rollout-gates) applies to CPU-frame p99 in the primary CPU-bound scene. The following sampling rule is proposed for Revision 5. Record the primary scene, worker policy, warm-up, measured ticks, invalid-run criteria and maximum repetitions before comparing results. Cap each comparison at 20 valid pairs and 24 attempted pairs. If exclusions prevent a planned decision, report an inconclusive result.

1. **Measure noise first.** In 01, alternate two identical baseline copies for at least five warmed pairs. Repeat this calibration for each new presentation scope, machine or primary scene. Use the median absolute within-pair percentage difference as the noise estimate. Report the raw differences and range. Check that the copies produce identical admissions and CRCs. If noise approaches 10%, investigate machine load and drift before drawing conclusions.
2. **Run matched pairs.** Each pair uses the same input, camera and measured tick range on both sides. Interleave baseline and candidate in one session, alternating which runs first. Reset to the same initial conditions and warm both sides equally. Record every attempt. Exclude an invalid pair only for a predeclared cause such as a fingerprint mismatch or missing trace. Retain slow valid runs. A correctness failure blocks timing approval.
3. **Report the effect.** For each pair let B and C be the baseline and candidate CPU-frame p99 in milliseconds. Report `B − C` in ms and `100 × (B − C) / B` in percent. Positive values mean faster frames. Report each configuration's median per-run p99 alongside the median paired savings, spread and raw data. Use each pair as one observation. Never count frames from one run as independent trials.
4. **Limit repeated decisions.** Inspect the first five pairs for data quality. Make the first performance decision at 10 valid pairs. If the interval crosses the decision threshold, continue to 20 pairs and decide once more. Stop at 20. If the interval still straddles the threshold, mark the result **inconclusive**. Do not extend the run until it passes.
5. **Estimate uncertainty.** For a single preregistered comparison, sort the paired percentage gains from smallest to largest. At 10 pairs use observations 2 and 9 as the interval bounds. At 20 use observations 5 and 16. These one-based order statistics give a conservative, distribution-free confidence interval for the median with at least 95% simultaneous coverage across both planned decisions for independent, identically distributed pairs. Report the corresponding ordered millisecond bounds separately. If trend or run order undermines that assumption, report the comparison as inconclusive. Confirm a policy chosen from exploratory trials on fresh pairs.

| Decision | Required evidence | Outcome |
|---|---|---|
| A · Potential | Pair the adjusted isolated runs with the production baseline. | Advance when the lower bound reaches 10% and exceeds baseline noise. If the upper bound falls short, use the worker-policy retry only where serial preparation explains the loss. |
| S · Feasibility | Reduced presentation, safety checks and positive savings in ms. | Require the lower percentage bound to exceed baseline noise. Report the margin against 10%. A narrow 10–11% result can disappear when HUD drawing returns. |
| C · Full workload and later default review | Production inline against the selected dedicated policy with full presentation. | Require the lower bound to reach 10% and exceed baseline noise. The light and GPU-bound controls must stay within their measured baseline variation. |

An upper bound below the applicable threshold is a miss. If the interval includes both passing and failing effects, use the next planned sample size or report an inconclusive result at the cap. Resolve failed safety checks before measuring again. A reduced replay cannot authorize a default change.

#### Timing and latency

Measure tick logic and capture separately. Also measure elapsed time from tick start through completed publication, including blocking. Report p99, worst, budget misses and actual sustained ticks per second for each run. Never sum overlapping spans or per-stage percentiles. Report lateness relative to the scheduled wake deadline, excluding deliberate holds. Measure main-thread overlay work separately. Track memory per tick, per retained view and at peak during replacement loads.

Use identical admitted commands for correctness. For live latency, sweep raw input across the 30 Hz admission phase and 60 Hz display phase on both builds. Match requests to the first displayed authoritative effect by ID. Compare like-for-like orders and report refusals, dropped frames and missing samples separately. Track local feedback independently. A prompt cursor or voice response cannot establish when a unit actually moved.

#### Release criteria

**Require every applicable gate before changing a default.** Keep unsupported modes inline. Keep qualified experiments opt-in while promotion evidence is missing. Apply thresholds to ordinary measured gameplay. Use deliberate stalls for correctness and recovery tests only. The [standing performance goal](DECISIONS.md#performance-goal) and [simulation budgets](SIMULATION.md#latency-budgets) still apply.

| Measure | Pass condition |
|---|---|
| Simulation identity | Byte-identical full CRC and admitted command logs for the same inputs. No change in command application tick after admission. |
| Frame pacing | Pass the full [paired performance decision](#paired-performance-decision) with at least 10% lower CPU-frame p99 beyond production variation, confirmed with full HUD, audio and events. Retain control results and absolute savings. |
| Simulation logic | At live CRC cadence require p99 below 16.7 ms and no tick above 33.3 ms. Track the existing goal of every logic tick below 16.7 ms. |
| Tick through publication | Include capture and all waiting through publication. Fit each measured tick within the [active pacing period](../engine/apps/sim/include/alamo/sim/pacing.hpp#L59) and sustain the configured rate, normally 30 ticks/s. Report the full distribution against 16.7 ms as a diagnostic. Separate intentional holds and report fast and cinematic modes at their own rates. |
| Tick regularity | Proposed diagnostic pending validation. At normal speed on an idle machine, aim for p99 start lateness below 2 ms and no worse than inline. Also report loaded runs and timer fallback behavior. |
| Local feedback | No additional simulation tick for camera, cursor, hover, local previews, selection flashes, voice requests or overlay toggles. Demonstrate a response on the input frame even when the next tick is held. Report actual display and playback timing separately from submission. |
| Authoritative response | At fixed 60 Hz require **both median and p99 input-to-visible regressions ≤ 16.7 ms** against production inline. Compute each percentile on each build, then subtract baseline from candidate. Report high-refresh results too. Submission-only measurements leave this gate open. |
| Streaming, freshness and memory | In production runs require asynchronous streaming on eligible cache misses, no stale completions and no new synchronous fallbacks. No sustained growth in snapshot age or queues. Include the largest event batch and retained views in peak memory. Require recovery after stalls. |
| Lifecycle | Live controls, repeated load/restart, transition, focus loss, save failure, cancellation and exit pass without owner violations, missed events or hangs. |

### Implementation checks and rollback

Use the root commands below as each package lands. Extend the filters for new tests. Include the debug, analysis and AddressSanitizer checks for 09d, 09g, 09h, 10s, 10, 10a, 11a, 11 and 14c. Keep the [MSVC compiler policy](DECISIONS.md#msvc-is-the-only-compiler).

```powershell
.\dev.cmd build alamo_game
.\dev.cmd test -R "alamo_game_(tactical_hud_feed|world_pick|tactical_targeting|sim_gate|frame_overlay)_tests"
.\dev.cmd test -R "alamo_(commands_tests|sim_tests|sim_save_continue|game_session_tests|jobs_crc_tests)"
.\dev.cmd test -R "alamo_(jobs_tests|lua_story_tests|lua_save_tests|render_sim_tests|vfs_tests)"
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
- For each promotion attach the build hashes, worker and streaming configuration, validation logs, correctness matrix, raw paired traces, confidence bounds, capture and publication distributions, memory peaks, displayed latency and fallback results. On regression, select inline at the next session start, revert the affected default if necessary and retain the failing trace. A fatal mid-session error follows the cancellation protocol. Never move a running world across threads to recover.

**First review.** Bring the verified production replay, unchanged-build variation, cost of serial frame preparation with streaming active, copied-HUD equivalence and allocation measurements to Decision A.
