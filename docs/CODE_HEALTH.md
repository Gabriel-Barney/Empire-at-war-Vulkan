# Code health

**Baseline 2026-12-12** · [main at d47530ec](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/tree/d47530ec)

Start with [shared trace headers](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1619)
and [the land battle AI fixture](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1620).
Both improve the evidence used to investigate parity problems. They can land independently. The remaining
entries are proposals. The issue tracker owns live status once an item has a ticket.

## Maintainability roadmap

[Issue #1680](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1680) measured production engine
C++ at `82cf5ee4`. The same measures at #1705 meet the roadmap targets.

| Measure | Start | #1705 | Limit |
| --- | ---: | ---: | ---: |
| Files over 3,000 lines | 8 | 0 | 0 |
| Files over 1,500 lines | 44 | 9 | 9 |
| Largest header in lines | 3,857 | 983 | 999 |
| `TacticalBattle` fields | 240 | 58 | 59 |
| `App` fields | 306 | 48 | 59 |
| Direct includers of `tactical_battle.hpp` | 36 | 11 | 11 |
| Numbered `_partN` sources | 7 | 0 | 0 |

The largest header is `movement_system.hpp` and the largest source is `galactic_hud.cpp` at 2,382 lines.
The [baseline](../tools/lint/maintainability.txt) gives the reason for each of the nine source exceptions.
[The check in landing](DEVELOPMENT.md#size-and-coupling-budgets) also keeps lower counts from growing back.

## Preplanning

The audit covers the engine, UI, headless tools, launcher, tests and build scripts. The workflow change touches
only guidance and generated skills. It leaves public interfaces, simulation, saves, mods, CI gates and release
steps unchanged. The [preplanning record](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1619#issuecomment-7654772324)
covers both initial tickets. No open decisions block those two.

The [current focus](DECISIONS.md#current-focus-parity-tiers-1-and-2-only) still applies. Pair an opportunistic
cleanup with relevant parity work only when it directly helps that change. Defer independent internal refactors
until a named exception covers them or Gabriel changes the focus. [Reinforcement ownership](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1577)
already has a ticket. Reuse it for that work.

## Ranked backlog

Rank weighs the cost of future mistakes, frequency of changes, ease of proving equivalence and current priorities.
P1 supports active parity checks. P2 is worth doing when the named area changes. P3 needs a separate justification
before implementation. Rows have no dependencies on each other. Estimates are engineering hours including focused
tests, excluding build queues and review. Low risk means a local change with a direct check. Medium means a format,
lifetime or edge case can change. High means a difference can affect simulation order, save continuity or GPU state.

| Rank | Priority | Change | Hours | Risk | Expected benefit |
|---|---|---|---:|---|---|
| 01 | P1 | [Share Q2 trace headers · #1619](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1619) | 3–5 | Medium | One format fix covers both parity traces |
| 02 | P1 | [Share land battle setup · #1620](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1620) | 3–5 | Medium | Two distinct scenarios share the same frame readiness check |
| 03 | P2 | Resolve the skirmish planet once per load screen | 3–5 | Medium | Title and planet info share one lookup |
| 04 | P2 | Reuse advanced video row validation | 1–2 | Low | Fewer ways to mishandle custom settings |
| 05 | P2 | Decode Lua registration macros once | 4–7 | Medium | Binding provenance and hook coverage stay aligned |
| 06 | P2 | Finish benchmark saves in one place | 3–5 | Medium | Both modes retain reproducible save metadata |
| 07 | P2 | Share GPU test readback | 4–8 | Medium | One synchronization fix covers both upscalers |
| 08 | P2 | Isolate launcher test folders | 2–4 | Low | Repeated tags can safely coexist |
| 09 | P2 | Share materials report escaping | 1–2 | Low | Both reports handle unusual paths consistently |
| 10 | P3 | Share tactical AI unit service | 5–8 | High | One rule for eligibility after Lua callbacks |
| 11 | P3 | Share space arrival transitions | 6–10 | High | Both steering modes agree on final facing and arrival |
| 12 | P3 | Name AI lane write fields | 6–10 | High | Avoid positional errors when queuing host operations |
| 13 | P3 | Give fleet departure one invalidation point | 2–4 | High | One place defines when the fleet leaves the planet |
| 14 | P3 | Share full-screen pass layout setup | 4–7 | High | One descriptor contract for gamma and frame fade |

## Evidence and acceptance

Paths and lines below refer to the baseline. The checks describe what a future change must demonstrate.
Each implementation still runs `dev.cmd check`. For simulation changes declare `Behaviour: none`, keep
worker-count CRC logs byte-identical and preserve save layout, tick order, RNG consumption and mod fallbacks.
A changed golden needs a separate behaviour investigation. Keep retail evidence and lint annotations.
Follow [the verification rules](../AGENTS.md) for retail, Vulkan and launcher work.

### First two tickets

1. **Trace format.** In `engine/apps/headless/`, compare `port_trace.cpp` lines 19–44 with
   `tactical_trace.cpp` lines 21–57. Share hexadecimal and float-bit formatting and the header through
   `end_header`. Galactic writes a zero-frame start immediately. Tactical uses the first sample's frame,
   mode and RNG state. Keep queue output separate. Compare complete files before and after on identical
   inputs, including a leading-zero seed and a nonzero first sample. Run `alamo_headless_skirmish_trace`
   and `alamo_headless_galactic_trace` with retail data for the latter. Validator success alone can miss
   a change in formatting.
2. **Land battle fixture.** In `engine/apps/sim/tests/test_battles_ai_part1.cpp`, compare
   `test_battle_ai_land_mode` (650) and `test_battle_ai_find_team` (730). Share launch, move, invasion
   and bounded advancement. Keep the barracks and team fixtures distinct, with a fresh host per case,
   the existing 2,500-tick timeout and frame 3 minimum. Keep campaign, skirmish and control-point inputs visible.
   Run `alamo_sim_battle_ai_tests` and confirm the marker assertions and Lua squad lookup both execute and a timeout still fails.

### When the area changes

3. **Skirmish identity.** In `engine/apps/game/app/app_hud.cpp`, `battle_place_name` (160) and
   `open_battle_load` (198, 214, 242) resolve the same type up to three times on one load. Pass one
   result to the title and planet info. At 230–39 the skirmish always clears the planet-derived icon
   and looks up the map filename. Skip the discarded space icon lookup after checking for diagnostic
   side effects. Keep the blank unknown title and no fallback when the map texture is missing.
   `display_planet_type` in `app_screens.cpp` (10) falls back to the planet's own type,
   while the tactical HUD uses a map label (408). Keep those policies separate. Extend
   `alamo_game_skirmish_maps_tests` and compare land, space and unknown-map load screens.
4. **Video options.** `engine/ui/src/gui_menus.cpp` already has `picked` (463). Use it for anisotropy
   and render scale in `FrontEnd::read_advanced_video` (1679–83). Keep the extra row created at 1658
   for an unlisted value. In `alamo_ui_gui_tests` round-trip an unlisted scale, select a listed one and
   exercise missing and negative selections. UI scale deliberately rounds down and uses a different list.
5. **Lua ledger.** `engine/lua/tools/gen_bindings.py` repeats registration parsing in `inferred_sites`
   (165–89) and `binding_hook_reads` (341–62). Share macro spans and class resolution. Keep the first
   consumer's empty-string fallback separate from the second's empty list. Check global, literal, constant,
   multiline macro and unresolved names. Run `alamo_objects_tag_ledger_lint` and compare both generated
   tables byte for byte without hand-editing them.
6. **Benchmarks.** In `engine/apps/game/src/benchmark_save.cpp`, `make_bench_save` (244–54, 324–34)
   repeats root stripping, zero timestamp, metadata, writing and success notification. Share this sequence
   only. Keep each mode's tick loop and summary. Extend `alamo_game_benchmark_tests` with a failed write
   and compare each mode's saved bytes with its own baseline across two installation roots.
7. **Render tests.** Compare `frame` in `engine/render/tests/test_render_fsr.cpp` (128) and
   `test_render_xess.cpp` (85). Share the copy, host barrier, timeline wait and readback invalidation in
   render test support. Leave image assertions and backend selection independent. Run both tests under
   `dev.cmd suite vulkan` with timing enabled and disabled. Record any unavailable backend as unverified.
8. **Launcher fixtures.** In `launcher/src/`, `mods.rs` (561) and `video.rs` (392) implement the
   same `Scratch` directory with only tag and PID. Two simultaneous users of a tag could delete each
   other's files. Reuse the per-instance numbering pattern in `saves.rs` (835) in a test-only fixture.
   Hold two folders with the same tag, drop one and verify the other's sentinel survives. Run
   `dev.cmd launcher` and `dev.cmd launcher-test`.
9. **Materials reports.** In `engine/materials/tools/`, `effect_audit_tool.cpp` (33) and
   `fx_prebuild_tool.cpp` (31) each implement `json_escape`. Share just this function within the tools.
   Parse both reports with a JSON reader and compare escaped fields for backslashes, quotes, control
   bytes and UTF-8. Exclude variable timing fields from comparisons.

### Deferred internal changes

10. **AI service.** `engine/ai/tactical/src/tactical_ai.cpp` (1852–64, 1885–96) repeats free-store
    checks and `On_Unit_Service` dispatch. Share the operation for one ID. Leave scheduling, time,
    cursors and request draining with each caller. In `alamo_ai_tactical_tests` exercise a callback
    reserving the next unit and an error on a later call. Verify each scheduling mode against its own
    callback order, diagnostic log and CRCs.
11. **Arrival.** `MovementSystem::tick_space` in
    `engine/tactical/movement/src/movement_system_part3.cpp` (418–33, 575–90) repeats final-turn
    setup and parking. Share that transition after each path commits its pose. Keep eligibility,
    `frame + 1`, angle wrapping, slowdown and rounding intact. In `alamo_tactical_movement_tests` check
    zero turn rate, either side of 0.01 degrees and a wrapped heading with steering on and off. Compare
    arrival ticks and saved continuations per mode. Recheck against [#1612](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/1612)
    before touching this area. This duplication does not establish the cause of stuck units.
12. **AI lane.** In `engine/apps/sim/src/battle_ai.cpp`, `wrap_lane_hooks` (484–96, 634–43)
    encodes teleport facing in the eighth argument and immediate facing in the fourth.
    `apply_host_write` (869–71) reads different fields. Build those records with named fields using the
    existing `LaneWrite` type. Keep operation numbers, defaults, owner lookup and apply order. Exercise
    distinct position and facing vectors through capture and apply, compare queued records and run
    the `alamo_headless_skirmish_ai_synthetic_ai_lane` worker-count family.
13. **Fleet departure.** `GalacticSim::depart_hop` in `engine/galactic/src/campaign.cpp` (1994–2001)
    writes the invalid planet twice on a normal departure. Remove from orbit when required,
    invalidate the planet once for both paths, then re-evaluate queues only on departure.
    Check event order, orbit membership, silent cancellations and head restart in `alamo_galactic_economy_tests` and
    `alamo_galactic_conflict_tests`. Leave single-queue re-evaluations elsewhere alone.
14. **Pass layouts.** In `engine/render/src/`, compare `FrameFadePass::init` in `frame_fade_pass.cpp`
    (23–44) and `GammaPass::init` in `gamma.cpp` (25–46). Reuse one sampled-image layout creation
    path. Keep push sizes, error labels, previous-frame validity and scratch ownership local. Before
    extracting it, cover partial initialization failure, repeated shutdown, resize and recreation under
    Vulkan validation. Compare gamma and fade output against separate pre-change captures.

## Coverage and refresh

The inventory measured **1,534 files and 669,804 physical lines**. Of 165 files over 1,000 lines,
79 are in test or test-support directories. Size is a lead. Existing file splits follow
[the project convention](DECISIONS.md#big-file-splits-are-by-position-with-named-namespace-helpers).
For example, the 809-line `app_hud.cpp` changed in 19 of the last 100 engine commits, compared with
11 for the 2,675-line `gui_menus.cpp`. The repeated lookup in the smaller file ranks higher.

| Area | Files | Lines | Over 1,000 |
|---|---:|---:|---:|
| Game, headless and crash hosts | 209 | 59,504 | 12 |
| Simulation host | 100 | 55,214 | 12 |
| AI, galactic and tactical | 271 | 118,104 | 27 |
| UI | 93 | 33,270 | 6 |
| Materials, rendering, RHI and shader translation | 232 | 57,755 | 8 |
| Lua, objects, data and VFS | 92 | 36,058 | 6 |
| Assets, animation, terrain, audio and video | 83 | 18,915 | 2 |
| Core, commands, jobs and precompiled headers | 70 | 9,646 | 0 |
| Test and test-support directories | 247 | 226,328 | 79 |
| Launcher including inline tests | 37 | 28,305 | 10 |
| Tools, build entry points and remaining CMake files | 100 | 26,705 | 3 |

To repeat the scan on a clean revision, record its SHA and use the following steps.

1. Count tracked files from `git ls-files` ending in `.cpp .hpp .h .hlsl .hlsli .rs .py .cmake .cmd .sh .lua .inc`
   or named `CMakeLists.txt`. Exclude `third_party`, `generated`, `toolchain`, `.agents`, `.claude`,
   `workflow` and files whose first line starts with `// GENERATED by`. Count UTF-8 lines including blanks
   with Python `splitlines()`. Classify `tests` and `test_support` path components first. Group the
   rest by module, counting module CMake files with their module.
2. Count paths in `git log -100 HEAD --format= --name-only -- engine`. For duplication leads compare
   windows of eight stripped nonempty lines excluding lines starting with `//`, `#` or `*`. Require
   at least 180 characters across a window and ignore overlapping matches in the same file. Inspect
   the surrounding functions, consumers, exceptions and available tests for each candidate.
3. Run the [structural review](../workflow/skills/local/thermo-nuclear-code-quality-review/SKILL.md)
   in explicit audit mode. Use [deslop](../workflow/skills/local/deslop/SKILL.md) read-only on the
   candidates. Reconcile open issues, remove resolved entries, and refresh evidence, priority and risk.
   On ordinary changes the [workflow](../workflow/skills/README.md#code-health) applies both skills
   only to the task. Record the actual verification and any remaining risk on the implementing PR.

This is a repository-wide static inventory with targeted source inspection. It does not measure runtime,
prove a bug or certify unlisted code. Repeated blocks miss rewritten equivalents and can flag intentionally
independent tests. No game-data comparisons or GPU captures were made for this audit.
