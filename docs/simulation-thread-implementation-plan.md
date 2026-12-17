# Moving simulation off the main render thread

**Implementation plan · Track 1 of the [multithreading proposal v2](multithreading-rework-proposal-v2.md) · Draft for review**

Give each supported game session one simulation owner. It advances the fixed-step game independently while the main thread handles input, camera, UI, sound and Vulkan. A slow tick may temporarily freeze ship motion. The player should still be able to pan, hover and open a menu. A slow renderer may skip poses. It must still play each ordered cue once and send gameplay feedback in the right order.

**First decision point.** Measure a rendered, CPU-bound space skirmish and migrate the tactical HUD while execution remains inline. Fund the threaded experiment if the trace shows ticks or capture delaying actual frames. The first experimental result is the same recorded battle running on either owner. Live space skirmish, land skirmish and campaign support each have a separate release decision.

| Milestone | Deliverable | Exit condition |
|---|---|---|
| A · Establish the cost | Paired baseline and copied HUD inputs | Show where frame stalls originate and match the existing HUD |
| B · Remove shared reads | Space battle runs inline through the new interface | Validate scratch ownership, job scheduling, asset lifetime and story text without live presentation callbacks |
| C · Prove overlap | Controlled real-time replay on a dedicated thread | Verify Lua ownership before replay, then compare command logs, CRCs, responsiveness and memory under forced stalls |
| D · Enable live space play | Opt-in session from creation through exit | Input, media, save eligibility, cancellation, save/load, autosave, pause and shutdown pass under contention |
| E · Expand deliberately | Land and campaign trials, then per-mode rollout | Each supported mode passes its own correctness and performance gates |

## Preplanning

**Affected.** Game host, command admission, pacing, tactical and galactic presentation, audio, story feedback, profiling, renderer jobs, save participants and launch options. Keep the command recording, save sections, Lua 5.0.2 behavior, AI timing, VFS rules, public mod interfaces and release packaging compatible. Thread selection is an execution option outside the saved simulation settings.

**Checked.** Code reviewed at `9ce6c466` and relevant changes checked through `10cd3c49`. The following are the starting points for implementation.

| Current path | What matters for the split |
|---|---|
| [App::frame](../engine/apps/game/app/app_frame.cpp#L840), [App::step_sim and post_tick](../engine/apps/game/app/app_input.cpp#L32) | The frame advances simulation inside story playback, consumes tick results, then renders. The existing snapshot timer includes audio and UI work. The frame also reads session state after stepping. |
| [GameSession](../engine/apps/game/src/game_session.cpp#L595), [SimHost](../engine/apps/sim/src/sim_host.cpp#L703), [pacing](../engine/apps/sim/src/pacing.cpp) | Keep the session's after-tick work, T2 ordering and one tick per pacing poll. There are separate holds for the menu, movies, transitions, scripts and gameplay pause. |
| [BattleReadView](../engine/apps/sim/include/alamo/sim/battle_read_view.hpp), [TacticalHudFeed](../engine/apps/game/include/alamo/game/tactical_hud_feed.hpp) | A read-only live adapter still borrows a battle. HUD callbacks, store access, map data and diplomacy can outlive the frame that prepared them. |
| [BattleView setup](../engine/apps/game/app/game_render.cpp#L566), [capture](../engine/apps/game/app/game_render.cpp#L841), [SnapshotBuffer](../engine/render/include/alamo/render/sim_snapshot.hpp#L822) | The immutable pose pair is reusable. Mesh and flame callbacks retain the session. Capture reads live animation, the previous snapshot, fog options and renderer tables, and updates mutable view state. |
| [Session entry](../engine/apps/game/app/app_session.cpp#L721), [save implementation](../engine/apps/game/src/game_session_save.cpp#L207), [save dialog](../engine/apps/game/app/app_screens.cpp#L514) | Saving calls back into App. The dialog can cache a checked save, then refresh the game chunk at the click. Battle entry can autosave before a player issues any input. |
| [Job slots](../engine/jobs/include/alamo/jobs/job_system.hpp#L180), [wait helping](../engine/jobs/src/job_system.cpp#L473), [profiler](../engine/core/src/profile.cpp#L113), [overlay](../engine/apps/game/app/frame_overlay.cpp#L234) | External callers share slot zero. A waiting caller can run unrelated work. The tick ring can be reset or read by the overlay while a new owner would write it. |

**Standing decisions.** [Current focus lifted](DECISIONS.md#current-focus-lifted) and [Side goals deferral lifted](DECISIONS.md#side-goals-deferral-lifted) supersede v2's focus exception as of 2026-12-17. Performance work can begin. [Rule 3](SIMULATION.md#determinism-rules), [live and benchmark settings](DECISIONS.md#live-play-and-battle-saves), [refresh-rate interpolation](DECISIONS.md#graphics-and-display), [save CRC timing](DECISIONS.md#a-save-records-its-crc-when-it-is-written) and the [AI lane default](DECISIONS.md#the-ai-lane-stays-off-by-default) still apply. Follow the [mod loading rule](MODS.md#the-agnostic-loading-rule) for every workload.

**Test seams.** Reuse game session, HUD, command, pacing, save/continue, renderer and worker-count tests listed below. Add an owner comparison harness because a headless tick test alone cannot prove that the window stays responsive.

**Open decisions.** None for the first milestone. Performance results determine whether to continue and which modes can change defaults. Proposed flag names and initial queue limits are implementation choices to verify during the trial.

**Blockers.** None for measurement. Existing local TR fleet and heavy-space probes ran without rendering and reported stale fingerprints. Regenerate valid scenarios for the chosen build and verify each before timing. Those captures cannot establish a frame-time benefit.

## Ownership and data flow

| Main thread | Simulation owner | Shared under explicit lifetime rules |
|---|---|---|
| Window, input sampling, cursor, camera, HUD layout, local previews, audio playback, movies, mutable scene caches, GPU resources and submission | One GameSession and SimHost, command scheduler, mode stack, game clocks, object stores, RNG, story execution, save state and capture history | Immutable definitions and asset metadata pinned to the session, owned request values, immutable publications, sequenced events and replies |

Keep the owner interface in the game host. Implement inline execution first. Select inline or dedicated execution **before constructing the session**, including when loading a save. Construct, run and destroy its Lua VMs there, respecting the existing [AI and GC ownership rules](../engine/lua/include/alamo/lua/lua_vm.hpp). Keep simulation libraries independent of the window and Vulkan. Build render-specific data in game-host capture code using existing snapshot fill functions. Never create a second authoritative world.

The main thread has three routine operations. Submit an owned request, acquire a coherent view with available events and replies, and acknowledge consumed events or a specific operation. Construction, asynchronous stop and final join belong to the session lifetime. Expose no session getter to the threaded presentation path. The inline implementation uses the same traffic and the current frame ordering as a reference.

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
2. **Pace on the owner.** Carry UI hold reasons as ordered values. Preserve [sim gate inputs](../engine/apps/game/app/app_input.cpp#L159), campaign polling, normal 30 Hz, speed changes, fast mode and cinematic precedence. Sleep until the next pacing deadline or a control wake-up. Recheck the gate on wake. Service control traffic even when no tick can run. Keep the current one-tick poll and pause/step semantics. A slow tick never licenses skipped or speculative simulation.
3. **Publish one coherent tick.** Finish the existing tick and session callbacks. Build the capture privately, append its event batch, then expose the pair and highest committed sequence together. Include generation, mode instance, tick, completion time, prior completion, effective period and any hold state needed for display. Retain immutable values or explicitly pinned immutable data. Forbid borrowed store, Lua, map and animation pointers across the exchange. Keep the producer's previous capture for effects that depend on consecutive ticks.
4. **Draw from one acquisition.** Pick against the geometry the user saw. Retain one pair for the frame, drain events through its cursor in order and acknowledge consumption. Repeated draws must not repeat effects. Use [render_alpha](../engine/apps/game/app/app_screens.cpp#L87) with published timing, clamp to the last pose on a late tick and reset history on load, mode change or discontinuity. Maintain local camera and hover feedback while waiting for authoritative results.
5. **Bound memory.** Begin with short critical sections and reference-counted immutable views. Retain only the latest pair and the pair held by presentation, plus capture in progress. Bound request count and payload bytes, reserve reply space at acceptance, and measure high-water marks. Refuse new player orders explicitly on saturation. Retain older gameplay feedback for ordered retry and prevent newer orders overtaking it. Reserve a separate path for acknowledgements and cancellation. Size limits from baseline bursts and test with deliberately tiny limits.
6. **Keep events lossless.** Bound pending event bytes and stage at most one extra tick. If the batch exceeds the entire budget, first drain older events, publish the whole exceptional batch and wait for consumption before advancing again. Continue consuming already published events while drawing is suspended. Never expose a cursor past available events. Do not hold exchange locks across gameplay, Lua, audio, disk, GPU calls or waits.
7. **Keep waits one-way.** In live play the main thread never waits synchronously for the owner, including during a modal dialog, window resize or save. It keeps pumping messages and servicing the exchange. The owner may wait for space or an explicit acknowledgement. Before a teardown or fatal join, signal cancellation outside the queues, wake every wait, quiesce jobs, and destroy owner state on its owning thread. Release pinned resources after all readers finish. On failure, retain the last complete view, discard partial output and surface the error.

## Implementation sequence

Numbers identify proposed work packages. Lettered tasks split the original packages without renumbering later work. The dependency column lists direct prerequisites. Each row includes an observable result. Work at the same milestone can proceed independently once its prerequisites pass. Keep each package independently reviewable. Combine dependent changes into a single pull request only when the intermediate state has no independent use. No simulation behavior change is planned.

### A · Measure and prove one copied reader

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 01 | Reproducible rendered trace | None | Extend the real-time scenario driver with a fixed camera path and tick-stamped orders. Record save digest, content versions, seed, commands, settings and build. Capture warmed runs with frame, GPU, capture, audio/UI, AI capture/collect, Lua, ordered commit and draw-build spans. Replaying the admitted stream reproduces its CRC. Separate live settings from benchmark settings in the report. |
| 02 | Tactical HUD from copied facts | None | Capture hostility, local player, selection and per-unit status first, then queues, teams without models, control groups, names and diplomacy. Keep layout, colors and UI resources local. Compare emitted HUD state with the current feed tick by tick. Destroy or mutate the source world before reading the copy. Preserve hidden-unit behavior. |

**Decision A.** Compare tick and non-tick frames in the same CPU-limited run. Attribute missed deadlines to the CPU before GPU submission, presentation waits or GPU execution. Estimate the removable time by subtracting only exclusive simulation work on affected frames and recomputing the distribution. If even this optimistic result cannot clear the rollout threshold, stop after A and investigate the measured bottleneck. Retain the HUD tests and baseline. Other v2 tracks such as Lua optimization, AI capture and draw sorting remain independent.

### B · Run the space battle through the interface while inline

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 03 | One coherent battle publication | 01, 02, Decision A | Extract the capture portion of BattleView from presentation. Reuse [snapshot fill](../engine/render/src/snapshot_fill.cpp) and the current interpolation math. Publish copied HUD state with poses and timing. Resolve model facts and script visibility on the owner. Reading the old pair after another tick leaves it unchanged. |
| 04 | Animation and effects survive skipped views | 03 | Capture pose inputs, sub-mesh visibility, flame proxies, emitter overrides, weather and fog policy without retaining live callbacks. Compute zaps and ability changes from consecutive captures. Move transient effects into the ordered stream with origin tick and owned payload. Preserve accumulated particle steps. A one-tick effect fires once across a three-tick render gap and a repeated frame. |
| 05 | Ordered audio and battle notices | 04 | Split post-tick observers from playback. Copy animation sound ID, name, position, visibility, bombardment, reserve, victory and radar cues at the tick. Keep listener, mixing and local voice selection on main. Under skipped and repeated frames compare cue order, tick, count and visibility against inline consumption. |
| 06 | Selection and commands through admission | 03 | Replace direct submits, optimistic selection expiry and rename timing with correlated requests and real acknowledgements. Move pause, resume, single-step where supported, speed, fleet cohesion and gate reasons through the same ordered path. Test either side of cutoff, refusal, stale generation and destroyed target with reused storage. Compare admitted bytes and the tick of effect. |
| 07 | Picking, targeting and placement independent of live state | 06 | Capture pick radii, visibility, ownership, target flags and formation facts. Use the displayed interpolated pose for picking. Extract pure fleet preview calculations or ask the owner for a tagged preview. Coalesce only superseded preview queries. Discard outdated replies. Verify drag, fleet locks, reinforcement and build placement against current rules, including a target that disappears. |
| 08 | Profiler safe during a tick | 01, Decision A | Move tick ring start, stop, reset and collection to owner-safe points. Publish completed records for F11, Shift+F11 and final reports. Separate render work from tick accumulators. Match tick and frame IDs on a common clock. Toggle capture mid-tick and wrap the ring without torn records or double counting. |
| 09a | Exclusive scratch and command buffers | Decision A | Identify each slot-indexed writer, its pool and its lifetime. Separate main, simulation and AI caller storage wherever their work can overlap. Force simultaneous use of slot zero and nested jobs. Assert exclusive writes to palettes, scratch and Vulkan command pools, including background slots. |
| 09b | Waits stay within the intended workload | 09a | Start with inline render preparation and an isolated serial context for render code requiring a pool. Hold simulation work behind a barrier and drive a render wait, then reverse the roles. Trace job origin and executing thread. Each side must finish independent work without executing the other side's jobs. |
| 09c | Reproducible worker allocation | 09b | Add a test configuration for fixed worker counts and two versus three reservations. Record actual pool sizes, affinities and thread priorities. Test zero, one, automatic, hybrid and missing-topology cases. Preserve explicit overrides. Task 12 uses the same controls to measure contention before selecting a policy. |
| 09d | Asset lifetime independent of the session | 03 | Resolve lazy model and capture inputs on their owner. Force first use, resize and unload during background work. Hold an old frame across scene teardown and verify no callback reaches a retired session or GPU resource. |
| 09e | Immutable story text for new and loaded sessions | Decision A | Remove the App capture from story lookup. Bind a pinned, immutable text source before the first possible lookup in both startup paths. Exercise Lua dialog text after releasing the UI fixture and compare translated, non-ASCII and missing IDs with the inline reference. |

**Decision B.** Complete 03–08 and 09a–09e. Run the controlled space replay through the inline adapter. Extend the host-read lint and add debug owner assertions at session, store and VM access. Audit callbacks as well as direct calls in input, HUD, render, story, diagnostics, scene setup and cleanup. Every reachable path must either use owned values or be excluded before the trial starts. Trap an unexpected unsupported operation and fail the trial cleanly. A synchronous call into a running owner is never the recovery path.

**Worker isolation for 09a–09c.** The [game currently wires one pool](../engine/apps/game/app/game_main.cpp#L124) into multiple consumers. [External callers share slot zero](../engine/jobs/src/job_system.cpp#L207), and [waiting can execute unrelated foreground work](../engine/jobs/src/job_system.cpp#L418). Check renderer [palettes](../engine/render/src/renderer_draw.cpp#L1054) and [secondary command buffers](../engine/render/src/renderer_graph.cpp#L837) with two concurrent callers. Instrument model streaming, particles, shader translation, pipeline warm-up and nested waits. A separate pool still needs independent storage if two callers index a global array by slot.

**Story text for 09e.** [Session entry](../engine/apps/game/app/app_session.cpp#L631) currently captures App to read UI text. [Loading a save](../engine/apps/game/app/app_screens.cpp#L529) can [start and restore the session](../engine/apps/game/src/game_session_save.cpp#L469) before that entry hook runs. Pass the immutable source through construction and restore, including tactical story setup. Preserve the active language, mod lookup order, encoding and missing-ID fallback. Compare the first lookup during startup and the first lookup after restore. Keep the source alive through VM shutdown.

**Asset lifetime for 09d.** Freeze capture tables before first use or send an immutable version with explicit lifetime. Resolve [lazy model entries](../engine/apps/sim/src/game_modes.cpp#L216) on their owner. Check VFS reads, first-use asset caches and background translation against unload. Keep Vulkan objects and mutable pose caches on main. Distinguish the CPU snapshot lifetime from GPU resources that must survive outstanding frames.

### C · Prove overlap in one controlled replay

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 10 | Bounded exchange under a hostile schedule | 04, 06 | Exercise the inline exchange with a scripted clock and two test participants. Pause the consumer, saturate each queue, exceed one event budget, cancel a blocked producer and inject capture failure. Check cursor order, maximum retained bytes, explicit refusals, reply retention and clean shutdown. |
| 10a | Lua ownership across the session lifetime | 09b, 09e, 10 | In a windowless test, create, initialize, load, tick and destroy a session on its chosen owner. Trace VM creation, permitted transfers, finalizers and close. Force partial initialization failure, failed restore, cancellation during a tick and shutdown with AI or GC work outstanding. Verify every created VM closes once on its rightful owner. |
| 11 | Dedicated owner for a recorded space battle | 05, 07, 08, 09c, 09d, 09e, 10a, Decision B | Add a test-only owner selection to the real-time replay driver. Start from a verified tactical save, load and destroy on the owner, and use the same rendering path as inline. No live save, interactive branch, story-dependent wait or campaign transition in this fixture. Hold a tick while the camera moves and hold presentation while ticks publish. Both runs must complete with identical admitted commands, CRCs and ordered events. |
| 12 | Measured replay comparison | 09c, 11 | Run the correctness matrix and paired performance protocol below. Record the cost of capture, copying, blocked time and worker contention separately. Verify the dedicated owner still runs when pool workers are zero. Show that the window advances during a held tick and that neither queue grows without bound. |

**Lua lifetime gate for 10a.** [LuaVm construction](../engine/lua/src/lua_vm.cpp#L416) records the creator. [Destruction](../engine/lua/src/lua_vm.cpp#L458) currently calls `lua_close` without checking ownership. Add a debug ownership check before teardown and a negative test that detects a foreign close before Lua runs. Keep normal script calls on the owner. Respect [detached collection](../engine/lua/include/alamo/lua/lua_vm.hpp#L9) and the existing [AI claim and return](../engine/apps/sim/src/battle_ai.cpp#L579), including exceptional joins. Cancel waits, finish outstanding work and reclaim transferred VMs before finalization. Release the session and its Lua state on the owner before the main thread completes its join. Compare AI lane on and off separately against matching references. Block 11 on any leaked VM, unexpected transfer or access after close.

**Decision C.** Continue to interactive space play when the replay is correct and the trace demonstrates useful overlap. Use the controls in 09c and the performance protocol to distinguish copy costs from wait interference and worker contention. Keep the trial internal until all reachable live operations are safe. The fixed-frames benchmark remains an inline reference.

### D · Make a complete live space session safe

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 13 | Story and media feedback in order | 05, 06, 09e | Inventory [story playback](../engine/apps/game/app/app_frame.cpp#L840), cinematics, ESC, advisor, movie and speech callbacks. Copy operations using the text source from 09e. Preserve GameSession::notify_story_ui and the original tick of gameplay feedback. Test delayed, duplicate, cancelled and old-generation callbacks, including a movie that pauses gameplay. |
| 14a | Asynchronous save eligibility and dialog cancellation | 10, 13 | Replace synchronous menu and dialog checks with an owner request and a pending UI state. Open, close and reopen on the same tick, cancel while a payload is pending, then deliver the old reply. Verify the current dialog alone updates, checks coalesce, input stays responsive and no file or CRC record is created. |
| 14b | Consistent save, load and continuation | 10a, 14a | Revalidate eligibility at the save click and use the checkpoint protocol for manual saves, battle-entry autosave and reachable export paths. Compare inline and threaded continuation. Cover a paused fade, changed submissions, repeated saves on one tick, failed writes, stale callbacks after load and shutdown at each wait. |
| 15 | Full skirmish lifecycle | 11, 14b | Drive new game, hidden galaxy, tactical setup, battle-entry autosave, restart, victory, exit to menu and repeated loads. Publish immutable setup data before building the scene. Drain outgoing cues before a planned mode switch. Reject stale requests even when loading the same save twice. Test closing the window during each wait and an owner exception during setup. |
| 16 | Opt-in live space skirmish | 12, 15, Decision C | Expose proposed `--sim-thread dedicated` and `--sim-thread inline` in the game host, default inline. Report requested and effective execution plus any fallback reason at startup. Enable only verified sessions and loads. Exercise UI, hotkeys, audio, options, focus loss, resize, minimization and shutdown during combat. Compare a recording of the actual live admissions through both owners. |

**Feedback rule for 13.** Classify each operation as presentation-only, a later gameplay notification, or an operation whose immediate result gates the next tick. For the last class, emit an operation ID, let main apply it and supply the required feedback before acknowledging that ID. Ensure a full normal inbox cannot strand feedback needed by the fence. Wait for media completion only where the current game holds simulation. Do not manufacture a varying command stream in replay by re-recording replayed callbacks.

**Eligibility protocol for 14a**

1. The [menu's save blocker](../engine/apps/game/app/game_main.cpp#L395) and [dialog check](../engine/apps/game/app/game_app.hpp#L350) currently call [check_save](../engine/apps/game/src/game_session_save.cpp#L280), which can serialize a full save. Replace both calls. Show a pending state with confirmation disabled, keep input and cancellation active, and issue a single request for equivalent outstanding checks.
2. Tag each check with a request ID, session generation, mode instance and dialog instance. On the owner, evaluate current blockers and preserve cache invalidation by frame and submission count. If checking needs presentation data, drain events through the checkpoint cursor and supply owned presentation bytes as described in 14b step 2. Implement this exchange here for reuse by the actual save. Return eligibility or the existing refusal reason, then release the check checkpoint immediately. Never hold admission while the player considers the dialog. Existing menu pause rules still apply.
3. Closing the dialog retires its request immediately. Make cancellation deliverable even with a full inbox. Wake the owner if it needs a payload from the retired dialog, release any reserved reply space exactly once and ignore late replies. A reopened dialog gets a fresh ID even at the same tick. Reuse a valid cached result only after checking its key and current blockers. Test cancellation before admission, during payload collection and after reply publication, including a session change.
4. Eligibility checks and cancellations have no file or CRC side effects. Assert that repeated checks have bounded queue and memory use, the owner can still service controls, and the next legitimate save succeeds.

**Checkpoint protocol for 14b**

1. Order the actual save request against admissions and recheck blockers, generation, mode, tick and submission state. Rebuild stale cached data or return the current refusal reason. At a completed tick, retain already scheduled commands, freeze further admission and synchronize pending AI work at the [existing logical collect point](SIMULATION.md#ai-lane-save-and-checksum-rules). Leave later inputs queued. Give the checkpoint an ID, generation, tick and event cursor.
2. Main drains through that cursor and returns owned StoryPresenter and fleet-order bytes, build tab, fade and letterbox state. Continue pumping and drawing. No owner invokes App closures. Refresh the game chunk with the presentation payload at the actual save click, even while paused.
3. Serialize through the current participants and section versions. Release the checkpoint on refusal, cancellation before writing or write failure. Once writing begins, resolve the actual replacement result even if the dialog closes. On success, keep the tick fixed and call `save_written()` only after the destination has been replaced. Release the checkpoint after CRC capture. A second successful save on that tick adds no duplicate record. Checks, cancelled dialogs, refusals and failed writes add none. Resume queued work or cancel cleanly on failure.
4. When loading a replacement session, retire the outgoing generation, cancel outstanding operations, restore the new mode, reset interpolation and apply loaded presentation state after screen initialization. Keep [mod fingerprint validation and Load anyway](MODS.md#what-a-save-remembers). A failed load must never expose a partially constructed session. Preserve existing recovery behavior and surface the reason.

### E · Extend coverage and decide defaults

| # | Deliverable | Requires | Implementation and acceptance |
|---|---|---|---|
| 17 | Opt-in land skirmish | 16 | Add terrain heights, fog and path overlays, build pads, infantry teams, reinforcement rules, weather, ground effects and land invasion setup. Check base FoC and an unmodified mod under slow presentation. Repeat the tactical lifecycle and latency tests. |
| 18 | Galactic presentation and input inline | 03, 06 | Extend the [galactic snapshot](../engine/render/galactic/src/galactic_snapshot.cpp) with diplomacy, economy, planet and fleet selection, queues, advisor, prompts and action availability. Migrate galaxy reads, special dialogs and command previews. Verify planet picking, map pause, fast-forward, fleet orders and galactic HUD against the live reader. |
| 19 | Opt-in campaign through battle return | 13, 14b, 17, 18 | Keep one session owner across galaxy, battle prompt, auto-resolve or battle, result write-back and return. Exercise linked battles, scripted waits, corruption, tactical story, transition saves and campaign end. Compare an uninterrupted campaign with save/continue before and after each transition. |
| 20 | Separate default decision per supported mode | 16 for space, 17 for land, 19 for campaign | Apply the release gates below separately. Keep inline selection available, document effective behavior and retain the fallback tests. Change a default in an isolated pull request with the evidence attached. |

Campaign work can be deferred without blocking a proven skirmish. Keep smoke scripts, attract demos, fixed benchmarks, unsupported loads, export tools and ordinary headless runs inline unless separately qualified. Decide eligibility from execution mode and supported features before opening a session. Do not branch on mod identity. Never switch a running session between owners.

## Verification and release gates

### Correctness matrix

Use barriers, controlled clocks and injected failures for ordering tests. Use wall time only for performance measurement and test timeouts. Compare a known-good inline recording against both implementations. A second run with the same bug in both adapters is insufficient.

| Area | Existing tests to extend or retain | New proof |
|---|---|---|
| HUD, targeting and visibility | `alamo_game_tactical_hud_feed_tests`, `alamo_game_world_pick_tests`, `alamo_game_tactical_targeting_tests`, `alamo_sim_fleet_groups_battle`, `alamo_game_host_reads_lint` | Copy survives source mutation and destruction. Hidden and retired objects cannot be selected through stale IDs. Compare previews and committed orders separately. |
| Commands, gates and timing | `alamo_commands_tests`, `alamo_sim_tests`, `alamo_game_sim_gate_tests`, `alamo_game_session_tests` | Admit immediately before and after cutoff. Pause becomes pending then effective when drained. Resume clears the hold before the recorded resume command can drain. Exercise fast, cinematic, menu and movie holds. |
| Effects, story and audio | `alamo_render_sim_tests`, `alamo_game_battle_overlay_tests`, `alamo_game_audio_host_tests`, `alamo_game_story_present_tests` | Repeated frames, skipped views, zero draws while minimized, one-tick effects, old media completion after load and in-order delivery during saturation. |
| Worker isolation | `alamo_jobs_tests`, `alamo_jobs_crc_tests`, `alamo_render_sim_tests` | Force slot-zero overlap, nested waits and opposite-side stalls. Record scratch ownership and job execution by thread under each worker configuration. Require zero conflicting writes and zero forbidden cross-owner jobs. |
| Lua and text | `alamo_lua_story_tests`, `alamo_lua_save_tests`, `alamo_game_session_tests` | Verify first-use text and missing IDs on startup and restore without UI access. Trace owner identity through failed setup, AI join, detached GC completion, finalizers and close. No VM survives teardown. |
| Profiling and lifecycle | `alamo_core_profile_tests`, `alamo_game_frame_overlay_tests` | Delay an AI job before and after collect. Hold simulation while rendering and toggling profiling. Cancel at each wait, including full queues and setup failure. Record owner IDs and detect foreign accesses even when CRCs match. |
| Save eligibility | `alamo_game_session_tests`, `alamo_game_save_tests` | Check repeatedly while paused, cancel and reopen with an old reply pending, saturate the inbox, then change the session. No stale result enables Save. No leaked wait, file write or extra CRC. |
| Persistence | `alamo_sim_save_continue`, `alamo_game_save_tests`, `alamo_game_smoke_saveload` | Save immediately after admission and between AI finish and collect. Compare continued command logs, retained CRC checkpoints and restored presentation sections. Control metadata timestamps for byte comparisons. |
| Rendering and modes | `alamo_render_sim_headless_check`, `alamo_render_sim_anim_crc_check`, `alamo_game_galactic_pick_tests`, `alamo_game_galactic_hud_feed_tests` | Retain rendering-on/off controls. Add a real threaded replay with a scripted camera and presentation faster, slower and intermittently stalled. Compare matched-tick views and event traces independently of simulation CRCs. |

Add a short synthetic exchange test and a longer owner replay test through [the worker-count harness](SIMULATION.md#worker-count-check). Compare complete per-tick CRC logs with the inline zero-worker reference at **0, 1, 4, 16 and max** workers, one CTest entry per count for long runs. Keep the exact same seed, data, scheduled commands, battle settings and AI configuration. Compare first divergence by tick and system. Require zero unexpected records, missing commands, duplicate events or stale callbacks. Keep the AI lane off by default and exercise its opt-in separately against its own inline reference. Preserve its existing save and digest rules.

### Performance protocol

1. Choose a verified CPU-bound multi-AI space battle before comparing results. Add a light skirmish and GPU-bound control. For expansion include base FoC land and a complete campaign battle cycle, unmodified Thrawn's Revenge tactical and script-heavy galactic saves. Record mod stack and content hashes. Use matched retail evidence for visible behavior where relevant.
2. Preserve the [existing benchmark](../engine/apps/game/app/app_benchmark.cpp) and its fixed-frame reference. For real-time comparison explicitly reproduce live space steering, parallel combat and AI amortization settings on both sides. Benchmark and smoke defaults differ from live play. Reject stale scenarios and mismatched fingerprints. Never reuse a golden created under different settings.
3. Alternate at least **five warmed runs per configuration per primary scene**, using the same measured tick range, presentation settings, camera, command trace and instrumentation. Record CPU topology, worker counts, process and thread priorities, GPU, driver, resolution, VSync, cap and pacing. Use live CRC cadence `--crc-every 64` for performance. Collect deeper attribution in separate matched runs.
4. Compare production inline, inline with isolated render jobs, and dedicated with the same isolation. Keep serial render preparation as the initial safe configuration. In 12 compare restricted helping on a shared pool and separate simulation and rendering pools against that configuration at a matched total worker budget. Run 09a and 09b against each candidate before timing it. Reject any policy with conflicting scratch writes or cross-owner execution. Keep the simplest configuration that meets the release gates. Before broad rollout repeat on a 4–6 core CPU and a hybrid or higher-core CPU. Compare two versus three reservations in [plan_pool](../engine/jobs/src/topology.cpp#L161). It counts logical threads within the chosen domain and has a hybrid floor and topology fallback. Preserve explicit worker overrides, CPU-set controls and zero-worker tests. Check that the existing simulation priority policy reaches the actual owner.
5. Report per-run median, p99, worst, sample counts and spread. Measure CPU frame work, acquire/present waits, display intervals, GPU duration, simulation tick, capture, event processing, job waits, exchange waits, allocation bytes, peak retained memory, queue depth, repeated/skipped views and snapshot age. Separate raw input arrival, admission, execution, publication, first submitted frame with the effect and first displayed frame. Correlate frame IDs with display telemetry. Mark display latency unverified if only submission is available.

**Default promotion requires every applicable gate.** Keep the experiment opt-in when evidence is missing or a gate fails. Apply the following thresholds from v2 and the [standing performance goal](DECISIONS.md#performance-goal).

| Measure | Pass condition |
|---|---|
| Simulation identity | Byte-identical full CRC and admitted command logs for the same inputs. No change in command application tick after admission. |
| Frame pacing | At least 10% lower CPU-frame p99 against production inline in the primary CPU-bound scene, beyond baseline variation. Compare the median of per-run p99 values. Keep light and GPU-bound controls within baseline variation. |
| Tick budget | Sustain the configured rate, normally 30 ticks/s. At live CRC cadence require p99 below 16.7 ms and no tick above 33.3 ms. Continue tracking the goal of every tick below 16.7 ms. Report slow ticks even if presentation masks them. |
| Input response | At fixed 60 Hz, p99 input-to-visible regression at most one display interval, about 16.7 ms. Report the delta in milliseconds. Also test high refresh. A submission-only result leaves the display gate open. |
| Freshness and memory | No sustained growth in snapshot age, pending events or requests. Queues drain after forced stalls. Account for the largest exceptional tick batch and outstanding references. |
| Lifecycle | Live controls, repeated load/restart, transition, focus loss, save failure, cancellation and exit pass without owner violations, missed events or hangs. |

### Implementation checks and rollback

Use the normal root commands as each package lands. The following filters select existing tests. Add the new exchange and replay entries to the focused runs when introduced.

```powershell
.\dev.cmd build alamo_game
.\dev.cmd test -R "alamo_game_(tactical_hud_feed|world_pick|tactical_targeting|sim_gate|frame_overlay)_tests"
.\dev.cmd test -R "alamo_(commands_tests|sim_tests|sim_save_continue|game_session_tests|jobs_crc_tests)"
.\dev.cmd test -R "alamo_(jobs_tests|lua_story_tests|lua_save_tests|render_sim_tests)"
.\dev.cmd check
.\dev.cmd suite retail
.\dev.cmd suite vulkan
```

- Register data and GPU coverage in [test suites](../tests/test_suites.txt). For new synthetic tests regenerate and review the required list with `dev.cmd suite synthetic --write-required`. Record the relevant local suite results in the pull request. Keep generated traces and benchmark files under `build/`.
- For changes within [simulation paths](../tests/simulation_paths.txt) declare `Behaviour: none` and verify the behavior check. If outcomes change, investigate the first differing tick. Separate any intentional behavior change for its own decision and review. Do not refresh references to legitimize divergence.
- When the public option is exposed, update the Command Center [flag fixture](../launcher/src/testdata/game_flags.json), run `alamo_game_list_flags`, `dev.cmd launcher` and `dev.cmd launcher-test`. Smoke-test effective mode and inline fallback in the [internal package](DEVELOPMENT.md#internal-packages). Update [simulation lanes](SIMULATION.md#lanes-and-the-lane-boundary-rule), latency documentation and developer launch instructions when overlap ships.
- For each promotion attach the commit, configurations, full correctness matrix, paired timings, memory peaks, visible latency evidence and fallback results. On regression, select inline at the next session start, revert the affected default if necessary and retain the failing trace. A fatal mid-session error follows the cancellation protocol. Do not move a live world across threads to recover.

**First implementation work.** Start 01 and 02 independently. Review the rendered trace and HUD equivalence together before opening the overlap work. No new runtime thread or public flag is needed for this first milestone.
