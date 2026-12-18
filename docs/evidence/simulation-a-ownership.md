# Session and worker ownership for milestone A

The replay still has one inline session owner. This milestone tests the resources needed by future concurrent callers.
It leaves live play, the fixed-frame benchmark and AI plan scheduling on their current paths.

## Lua values and replacement loads (#1904)

The investigation used three steps.

1. Seed both sections of `globals` in an inline game. Fail a replacement during restore and save the surviving
   game again. Before the fix this lost the fallback value 41 and changed its saved bytes, even with zero workers.
   The failure was independent of concurrent execution.
2. Give the fallback to `SimHost` and pass a non-owning pointer in `LuaHost` where an unattached script can run.
   Test lookup, assignment and nil removal of the same key with a different value at each level.
3. Verify a successful restore alongside the survivor, then change the new game's values through Lua.
   The synthetic session test compares both saved sections together. The retail test also compares whole save images.

| Operation | State and lifetime |
| --- | --- |
| Start | `SimHost::start_game` clears the new host's attached and fallback stores. A nested battle reuses its host. The process fallback belongs to standalone VMs only. |
| Script startup | An object script can run its top level before the normal attachments. Its host already has the session fallback. Restored and pooled object VMs keep that host. This preserves attachment order and leaves #1855 separate. |
| Tick | Scoring and story VMs receive the explicit session table before script execution. AI plans use the AI bridge. Galactic object probes lack that bridge and receive the host fallback via `GalacticAiConfig`. A missing key in the selected destination stays missing. |
| Save and restore | `SimHost::write_globals` writes the same version, presence flag, attached section and fallback section in that order. Read both into temporaries and replace only that host's stores after the entire chunk validates. Only the attached section enters the frame hash. |
| Shutdown | No process clear or rollback is needed. The host owns the two stores, the script attachments borrow them and the host releases its VMs. A failed replacement discards only its own values. |

The shared compiled-chunk cache compares the full source under a shared mutex and shares immutable bytecode.
The cache enable flag and host defaults for CRC cadence and ring size are atomic settings. Lua GC timing,
binding counters, coverage and query scratch are thread-local. The save code builds a read-only C-function
name table once. Neither those caches nor the process log carry saved GlobalValue data. The standalone map is
still a single-owner facility. No concurrent standalone Lua execution is assumed.

## Slot-indexed writes (#1901)

| Writer | Owner | Release |
| --- | --- | --- |
| Job deques | One array per pool. External submitters share the synchronized deque at zero. | Pop or take-back, then shutdown drain. |
| Job scratch | One arena per physical calling thread. Main, simulation and AI can all report slot zero. Nested scopes restore their own marker. | End of each chunk or job. The outer marker survives helping waits. |
| Draw palette and translated descriptor scratch | One build cache per renderer. Only the frame owner starts a build. A chunk claims the current render slot before touching its palette or descriptor allocator. | End of the chunk, before the next build or palette resize. |
| Vulkan command and descriptor pools | One set per in-flight frame and render slot including background-only slots. Recording claims the slot through the end of the secondary command buffer. | The CPU writer releases before the join. Frame reuse waits for the submission timeline before resetting the pools. |
| Per-index outputs and uniform storage | Prefix ranges give each chunk disjoint output indices. The uniform ring reserves byte ranges atomically. | CPU join for the output. Timeline completion for the device reads. |

The three-caller test crosses two barriers while the slot-zero scratch markers are live. The Vulkan test
checks owner identity, rejects a second claimant and checks every slot is clear after recording.
The palette and descriptor paths take the same exclusive claim. A second slot-zero caller holds a scratch
marker across nested waits during GPU recording. The Vulkan fixture spans three 64-group
palette chunks with 144 skinned quads. It checks two pixels moved by the bone poses and compares the
whole readback against serial recording. Renderer entry itself stays single-owner.

## Independent progress and allocation (#1902 and #1903)

The serial and isolated candidates keep the simulation and renderer queues distinct. Battle snapshot fill uses the simulation
pool. Models, textures, particle definitions, pipeline warm-up, shader translation and animation clip loads
use the rendering pool at background priority. Each side helps only its own queue. The serial policy runs
frame work on the calling thread. The isolated policy also allows render jobs to prepare frames.
Scene pose sampling already runs on the caller. Background clip binding remains available in both policies.

The stall test holds the opposite worker and its caller away from a queued sentinel. The active side
finishes nested work before either blocker is released. The test repeats with background work, reverses
the roles and checks the sentinel cannot run early. The CRC harness holds a rendering load while the
simulation completes the same 240 ticks as its serial reference.

Automatic allocation uses the selected cache domain and reserves two or three logical processors.
When topology is missing the two-reservation setting retains the production hardware-concurrency fallback.
Explicit worker counts override automatic sizing. The split assigns one third of foreground workers to
rendering, rounded down with at least one when possible. Background-only workers follow streaming.
At one worker simulation runs inline. At zero, loading can run synchronously and no timing is accepted.
The OS can schedule workers anywhere within their selected sets. The two queues do not require
disjoint CPU affinity masks.

## Cold loading and teardown (#1899)

A live-space replay installs one trace before creating a worker and collects totals after the game has
destroyed its renderer and pools. Each category records submissions, completions, direct synchronous
requests and work on a nonzero slot. A caller helping a background job is distinguishable from a direct
fallback. For models, particle definitions and shaders the experiment requires every queued job to
finish on a worker. Zero workers is a separate correctness control.

With `--bench-stream-trace`, `stream_complete` logs queue delay, CPU work time, thread and slot.
`stream_wait` times the corresponding waits. A shader translation and a particle lookup report their
own cache results. Optional lookups can fail. The model trace follows each entry from request through
failure or GPU residency to retirement. `ModelStreamer::destroy_all` drains jobs before destroying models.
The runner rejects an outstanding request, a repeated terminal transition or a result after retirement.
The review build also tags particle and shader results with their job counter and checks that each
result precedes destruction of its cache. The original ten timed pairs did not enable detailed tracing.
Each cold replay uses a new process and cache. No session replacement during rendering is exercised here.

## Reproducing the two Debug cases

After building `alamo_game_session_tests` and `alamo_sim_battle_ai_tests` with
`dev.cmd build --preset debug <target>`, run the two cases independently.

```powershell
.\build\debug\bin\alamo_game_session_tests.exe --replacement-globals
.\build\debug\bin\alamo_sim_battle_ai_tests.exe --owner-change
```

Both switches select cases that the corresponding full executables also run. The first uses synthetic
data and zero workers. The second reproduces a service checker assertion at frame 4, just after an AI
changes a corvette's owner. A read of the speed modifier refreshes a per-unit combat cache that is part
of the serialized combat state. The speed service must declare that write. The previous attack block
and following fleet service already write all components, so the correction preserves phase ordering.
The test enables write checking on the affected tick even in Release. Both focused Debug cases passed.
