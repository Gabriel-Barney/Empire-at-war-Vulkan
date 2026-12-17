# Development Speed Proposal — v6

Date: 2026-12-06

This revision carries forward the measurements and rollout from [v5](development-speed-proposal-v5.md). It defines how outcome-job settings apply to existing build trees, ties CTest reservations to observed concurrency, and adds a Git-stamp benchmark on `alamo_headless`. Warm command timings are medians from repeated trials on one Windows x64 checkout. Build-log totals and saved test runs are historical baselines. Expected speedups are targets to verify during implementation.

---

## Summary of Priorities

| Order | Work Item | Verified Baseline | Realistic Target | Scope / Policy Notes |
| :--- | :--- | :--- | :--- | :--- |
| 1 | Restore PCH reuse for deferred engine targets | 47 deferred engine files miss `ALAMO_PCH` (`564.3 CPU s`, 17.6% of `build-full` compile CPU; `alamo_game` = `383.8 s` / 26 files) | ~150–300 CPU s (~5–10% full-build compile CPU); ~2–4 s/file faster `alamo_game` edits | Bug fix; std-only PCH (`docs/DECISIONS.md` "Build speed") |
| 2 | Tune local `retail` & `synthetic` test parallelism | Saved `retail` run: `1,270 s` (21.2 min, 1 fail, 4 skips); `synthetic`: `48 s` (`alamo_fuzz_smoke` = `24.9 s`) | `retail`: ~7–10 min; `synthetic`: ~16–20 s | Local config + CMake `PROCESSORS`/fuzz split |
| 3 | Skip redundant warm `cmake --preset` in `dev.cmd` | `dev.cmd build alamo_game` warm no-op median = `3.42 s`, of which `cmake --preset fast` is `2.13 s` (62%) | ~2.1 s saved per warm `build` / `check` (~3.4 s → ~1.3 s no-op); larger gain on cold disk cache | Paired with `build_git.cpp` and full configure-input invalidation |
| 4 | Hosted CI: nightly ASan `-j4` & PR fast path | Nightly ASan runs tests single-threaded; 22 of 144 non-`flow.json` `main` commits (~15%) had zero C++/Rust yet ran Windows engine CI | ~3× faster nightly ASan test phase; ~45 s Ubuntu CI on eligible non-C++ PRs | Keep both `main` push jobs during pilot (`docs/DECISIONS.md` "Pull requests land squashed without an up-to-date rule") |
| 5 | Pilot compiled test fixture (`battle_test_fixture.hpp`) | 190 test `.cpp` files = `1,381.1 CPU s` (`7.27 s/file`); `battle_test_fixture.hpp` (1,408 lines) included in 11 TUs | Verify compile CPU & `.obj` size reduction before expanding to 4 other fixtures | Benchmark `/O1` on test TUs separately |
| 6 | Follow-up ergonomics & multi-worktree cache trial | 13 worktrees under `.claude/worktrees/` each hold their own `build/`; `launcher-test` forces `--release` + ThinLTO | Measure local cross-worktree cache vs. PCH; faster launcher TDD; <5 s lint fail-fast | Independent follow-ups |

---

## 1. Restore PCH reuse for deferred engine targets

**Baseline.** In `build-full/.ninja_log`, 47 translation units created via `cmake_language(DEFER DIRECTORY ${PROJECT_SOURCE_DIR} CALL ...)` compile without `ALAMO_PCH`, costing `564.3 CPU s` out of `3,211.2 CPU s` total compile work (`alamo_game` alone: `383.8 s` across 26 files). The five deferred target-creation sites in the repository are:
- `engine/apps/game/CMakeLists.txt` (`alamo_game_add_exe`)
- `engine/render/CMakeLists.txt` (`alamo_render_add_sim_targets`)
- `engine/render/galactic/CMakeLists.txt` (`alamo_render_add_galactic_targets`)
- `engine/render/particles/CMakeLists.txt` (`alamo_render_particles_add_sim`)
- `engine/render/stand_ins/CMakeLists.txt` (`alamo_render_add_stand_in_targets`)

**Implementation.**
- Land the target-assignment fix in its own PR. Explicitly register each deferred engine target at those five creation sites (for example via a shared helper function or global property) and apply `PRECOMPILE_HEADERS_REUSE_FROM alamo_pch` in a final deferred call registered in root `CMakeLists.txt`.
- Keep existing engine PCH assignments, `DISABLE_PRECOMPILE_HEADERS` opt-outs (`alamo_lua_vm`, `alamo_miniaudio`, `alamo_shaderxlat_checked`, `alamo_shaderxlat_tests`), and target-owned PCHs untouched. Do **not** filter by `alamo_engine_flags` alone, because root-level tools (`megtool`, `fx2dump`, `alamo_formats`, `alamo_fuzz_smoke`) also link `alamo_engine_flags`.
- For every newly registered target, verify that its effective C++ compiler options and preprocessor definitions are compatible with `alamo_pch`, inspect the generated `build.ninja` compile commands, and verify both `-DALAMO_PCH=OFF` and `CMAKE_CXX_COMPILER_LAUNCHER=sccache` (`docs/DECISIONS.md` "Build speed").
- Benchmark adding high-frequency missing STL headers to `engine/pch/pch.hpp` (`<fstream>`, `<set>`, `<chrono>`, `<bit>`, `<thread>`, `<unordered_map>`, `<atomic>`, `<mutex>`, `<limits>`, `<tuple>`, `<deque>`) in a separate follow-up PR; keep only additions that improve clean and incremental timings.

**Verification.**
- Clean build comparison: use one fresh checkout or worktree per revision with no `build-full/` directory, run `dev.cmd build --preset full` then `dev.cmd build-report --preset full` in each (keeping toolchain, PCH mode, and compiler-cache state equivalent), and compare build wall time and aggregate compile-step time. Reuse this procedure for the fixture pilot.
- Warm incremental comparison: time `dev.cmd build alamo_game` across 5 warm trials after the same representative edit to `engine/apps/game/app/app_hud.cpp` (report median and range).
- Correctness: run `dev.cmd check` (fast preset, synthetic suite) and one `-DALAMO_PCH=OFF` build check.
- Accept when all 47 deferred engine TUs reuse `alamo_pch`, opt-outs and non-engine tools are untouched, `dev.cmd check` passes, and rebuild time improves beyond run-to-run variation.

---

## 2. Tune local `retail` and `synthetic` test parallelism

**Baseline.**
- The saved `build/test-results/report-retail.md` run took `1,270 s` (21.2 min), included 36 `retail+vulkan` entries, and recorded `207 passed, 1 failed (alamo_headless_mod_golden_aol_space), 4 skipped (retail+traces)`. Establish a clean passing baseline with fixed prerequisites before comparing timings.
- The 5 `alamo_headless_outcome_*` tests hardcode `--jobs 4` and `PROCESSORS 4`. Under `CTEST_PARALLEL_LEVEL=4`, they serialize completely (`600 + 190 + 62 + 32 + 19 = 903 s` of the `1,270 s` wall time), and the 10-seed single-threaded `foc_land_empire_underworld` runs in 3 waves (`4 + 4 + 2`).
- The saved `synthetic` run passed in `48 s` (`192.3 s` CPU at `-j4`), with `alamo_fuzz_smoke` taking `24.9 s` sequentially across its 9 targets (`ted`, `dat`, `mtd`, `rc`, `clip`, `particle`, `lc`, `wav`, `bink` in `tools/fuzz/smoke/fuzz_targets.cpp`).

**Implementation.**
- **Outcome jobs in an existing tree.** Read `ALAMO_OUTCOME_JOBS` on every configure. An explicitly set CMake cache override takes precedence over the value in the environment, including settings from `dev.local.cmd`. If neither is set, use `4`. Keep the resolved value out of the override cache entry so changes to the environment take effect on the next configure. Require a positive integer. Read each scenario’s seed count from `tools/parity/outcomes.json`, track that file in `CMAKE_CONFIGURE_DEPENDS`, and set both `--jobs` and CTest `PROCESSORS` to the lesser of the seed count and the resolved job limit.
- **Multi-worker `PROCESSORS` tags.** Keep the existing determinism test names, worker arguments, fixture ordering, and CRC comparisons. In `alamo_add_worker_count_check` (`engine/CMakeLists.txt`), size reservations from the concurrency each case can actually use, including the caller and any other active threads alongside the workers. `_w16` still requests 16 workers on a smaller host. Verify how CTest schedules reservations that meet or exceed the selected parallel limit, and confirm that large cases do not overlap other CPU-heavy tests. Measure `alamo_jobs_tests` separately because it exercises multiple worker configurations.
- **Local parallelism trials.** On a passing baseline with a fixed test selection, use the same `fast` build tree for each `(CTEST_PARALLEL_LEVEL, ALAMO_OUTCOME_JOBS)` pair `(4, 4)`, `(8, 8)`, and `(10, 10)`, with `ALAMO_TEST_SLOTS=1`. For each pair, set the environment values and run `dev.cmd configure --preset fast`. Before timing `dev.cmd suite retail`, inspect the registered cases with `dev.cmd test -R '^alamo_headless_outcome_' --show-only=json-v1` and confirm each `--jobs` value and `PROCESSORS` reservation. CTest uses a default reservation of one when the property is absent from its output. Test the unset fallback and cache-override precedence separately in PR 2. Record the selected tests, wall time, peak RAM, failures, skips, and retries.
- **Synthetic & `alamo_fuzz_smoke`:** Time `dev.cmd suite synthetic` at `CTEST_PARALLEL_LEVEL` 4, 8, and 10–12 first. In a separate comparison, split `alamo_fuzz_smoke` into 3–4 balanced CTest entries using its existing `--only` flag (grouping the 9 targets so each entry takes ~6–7 s), giving each entry its own `--out` directory, preserving the per-target `--seconds 6` budget and hang watchdog, and updating `tests/required_synthetic.txt` and `tests/test_suites.txt`.

**Acceptance.**
Pick the local settings that consistently reduce wall time with comfortable RAM headroom, identical test coverage/outcomes, and zero new retries. Treat `7–10 min` for `retail` and `16–20 s` for `synthetic` as targets to confirm on comparable runs. Record the local retail run on the PR (`docs/DECISIONS.md` "Retail and GPU evidence is a recorded local run") and pass `dev.cmd check`.

---

## 3. Skip redundant warm `cmake --preset` in `dev.cmd`

**Re-measured baseline (5 warm trials each; end-to-end 3 warm trials):**
- `dev.cmd build alamo_game` (no-op, end-to-end): **`3.42 s` median** (`[3.417, 3.388, 3.429]`)
- `cmake --preset fast` (warm no-op re-configure): **`2.13 s` median** (`[2.255, 2.127, 2.115]`) — **62% of the no-op command** (and `~7–25 s` on a cold disk cache)
- `cmake --build build --target alamo_game` (no-op): **`0.121 s` median**
- `cmake --build build -- -t targets all`: **`0.055 s` median** (`[0.064, 0.055, 0.057, 0.052, 0.055]`)
- `cmd /c toolchain\msvc\setup_x64.bat >nul && set`: **`0.016 s` median** (`[0.022, 0.016, 0.031, 0.016, 0.016]`)

**Implementation.**
Drop `msvc_env()` replacement (`0.016 s`) and upfront target-lookup removal (`0.055 s`). Focus on skipping redundant warm `cmake --preset` in `cmd_build` / `cmd_check` together with `ALAMO_BUILD_GIT`:

1. **Invalidation contract for skipping `configure()` in `tools/dev.py`:**
   Run `cmake --preset <P>` whenever any of the following holds:
   - `<bdir>/build.ninja` or `<bdir>/CMakeCache.txt` is missing, or `--fresh` / `dev.cmd configure` was requested.
   - `CMakePresets.json` or a toolchain setup input changed since the last successful configure.
   - Any configure-time environment input read by CMake differs from the value recorded in `<bdir>/CMakeCache.txt` (or a small configure stamp file):
     - `CMAKE_C_COMPILER_LAUNCHER` and `CMAKE_CXX_COMPILER_LAUNCHER` (adding, replacing, or clearing a launcher).
     - `ALAMO_RELEASE_PDB` (`CMakeLists.txt`).
     - Full `ALAMO_FOC_DATA` value, including unset and changes between two defined paths (embedded in `alamo_shaderxlat_prebuild` in `engine/shaderxlat/CMakeLists.txt`).
     - `ALAMO_OUTCOME_JOBS`. Recheck the resolved jobs and test registrations when the environment changes, when it is cleared, and when an explicit cache override is present.
   - Presence/absence of `extracted/foc_data_text.zip` (`engine/apps/CMakeLists.txt`) changed since the last configure.
   - **Launcher/PCH reconciliation:** Because a normal re-configure retains cached `CMAKE_*_COMPILER_LAUNCHER` and `ALAMO_PCH` values after environment changes, explicitly reconcile cached launcher variables and automatic `ALAMO_PCH` on a launcher transition while preserving explicit `-DALAMO_PCH=...` overrides. Verify that default PCH turns off when `sccache` is enabled and back on when it is cleared.
   - Ninja continues to trigger regeneration automatically for tracked `CMakeLists.txt`, `.cmake`, and `CMAKE_CONFIGURE_DEPENDS` edits.
2. **Co-required fix — `build_git.cpp` for `ALAMO_BUILD_GIT` (`engine/apps/CMakeLists.txt`, `engine/apps/headless/bench_run.cpp`):**
   `bench_run.cpp` is the only consumer of `ALAMO_BUILD_GIT` (writing `"git"` into benchmark result JSON). Replace the configure-time `COMPILE_DEFINITIONS` macro with a tiny generated `build_git.cpp` defining `const char* alamo_build_git()`, updated by a fast build-time step only when `git describe --always --dirty --abbrev=10` changes. Using a 2-line `.cpp` instead of a `.hpp` preserves `--dirty` provenance in local benchmark JSONs while removing Git identity from the compile inputs to `bench_run.cpp`. Measure the no-op cost of the Git probe and the compile and link cost when the generated source changes.

**Verification.**
Run five warm trials each of `dev.cmd build`, `dev.cmd build alamo_game`, `dev.cmd build alamo_headless`, and `dev.cmd check --target alamo_core_tests`. Report median and range, using the same representative edit for incremental trials. Compare baseline, Git-stamp-only, and combined candidate timings for no-op `alamo_headless` builds with unchanged Git identity. The comparison captures the recurring probe cost as well as the net savings. The target for no-op `dev.cmd build alamo_game` is a reduction of about 2.1 seconds, from 3.4 to 1.3 seconds.

Run `dev.cmd selftest` and `dev.cmd check`. Exercise the warm-tree transitions for the compiler launcher and automatic or explicitly overridden PCH mode, `ALAMO_FOC_DATA` unset → path A → path B → unset, `ALAMO_RELEASE_PDB`, `ALAMO_OUTCOME_JOBS` and cache-override precedence, and preset or toolchain changes. Check unknown target diagnostics. Change commits and tracked-file dirty state, then confirm the `git` field in `alamo_headless --bench` JSON updates. Inspect the build to verify that the stamp itself recompiles only the generated source.

---

## 4. Hosted CI improvements (split into 3 independent decisions)

1. **Nightly ASan (`CTEST_PARALLEL_LEVEL=4` in `.github/workflows/nightly.yml`):**
   Trial `CTEST_PARALLEL_LEVEL: 4` on the `asan` matrix leg (matching `landing.yml`). Compare test-phase time and total job time on the same commit and runner config; keep if selected tests and results match and the speedup is repeatable.
2. **PR fast path (`tools/landing_gate.py` & `.github/workflows/landing.yml`):**
   Pilot an explicit allowlist of doc/evidence/research/roadmap paths and an Ubuntu `python-lints` job for `docs/re/**`, `workflow/skills/**`, `.claude/**`, `.agents/**`, and reviewed pure-Python `tools/` scripts (keeping `tools/dev.py`, `tools/test_suite.py`, `tools/test_slots.py`, `tools/injected_failures.py`, and all CMake/toolchain/build files on the Windows `engine` path). Have `python-lints` run the **full set** of pure-Python lints and selftests (~5–8 s total, covering `check_doc_refs`, `check_tag_ledger`, `check_mod_names`, `check_mod_system`, `check_limits`, `check_sim_math`, `check_simulation_paths`, `skills.py check`, `landing_gate.py selftest`, etc.) so no cross-cutting lint is skipped by path guesswork. Verify with `dev.cmd test -R '^alamo_landing_gate_selftest$'`, `dev.cmd check`, and representative hosted PR runs covering pure docs, eligible Python, mixed changes, shared launcher inputs (`launcher/src/testdata/game_flags.json`), and unknown paths. Report live PR qualification share and end-to-end landing times (historical baseline: 22 of 144 non-`flow.json` squash-merged commits on `main`, ~15%).
3. **Pushes to `main` (keep unchanged during pilot):**
   Keep both `engine` and `launcher` jobs on `push` to `main` during the PR pilot. Reducing post-merge checks requires a separate decision addressing cross-PR breakage detection and cache freshness under `docs/DECISIONS.md` "Pull requests land squashed without an up-to-date rule".

---

## 5. Pilot compiled test fixtures before expanding

**Baseline.** 190 test `.cpp` files cost `1,381.1 CPU s` (`7.27 s/file`, 2.1× production's `3.39 s/file`). `engine/apps/sim/tests/battle_test_fixture.hpp` (1,408 lines) is included by 11 test `.cpp` files.

**Pilot.**
- Extract reusable non-template helpers and large XML fixture strings from `battle_test_fixture.hpp` into a compiled static test-support library (`alamo_sim_battle_test_support`), keeping all test executable and CTest target names unchanged.
- Use the clean-build procedure in Section 1 for baseline vs. pilot. In warm trees, time a representative test `.cpp` edit and an implementation-only fixture edit. Report `.obj` sizes and measure compiler-cache size directly before claiming any cache footprint benefit.
- Expand to the other four large fixture headers (`test_combat_common.hpp` 10 TUs, `test_abilities_common.hpp` 8 TUs, `test_battles_ai_common.hpp` 5 TUs, `test_ai_galactic_common.hpp` 4 TUs) only if the pilot shows repeatable savings and `dev.cmd check` passes unchanged.
- Separately benchmark `/O1` on test `.cpp` files only (keeping engine libraries at `/O2 /fp:precise` so simulation behavior and speed are untouched), comparing both compile time and test wall time before deciding.

---

## 6. Independent follow-ups

- **Conformance fixture extraction.** In a separate PR, make `tools/conformance/limit_mods.py build` reuse valid outputs for `Factions80`, `Levels10`, and `HugeDelay`. Verify invalidation when the input archive or committed source tree changes or any expected output is missing. Compare configure timings independently of the warm configure shortcut and Git-stamp changes.
- **Multi-worktree build cost:** `.claude/worktrees/` currently holds 13 worktrees, all 13 with their own `build/` directory, each paying a cold build (~3.5 min full build) without a shared local cache. Because `sccache` disables PCH (`docs/DECISIONS.md` "Build speed"), benchmark a shared local `sccache` directory *only for secondary worktrees* (leaving the primary checkout on PCH) against cold PCH worktree builds before deciding whether to adopt it.
- **Launcher dev-profile testing:** Benchmark `dev.cmd launcher-test --dev` (using `launcher/Cargo.toml`'s existing `[profile.dev]` instead of `[profile.release]` + ThinLTO) vs. `dev.cmd launcher-test` across cold and warm runs, keeping `--release` for `dev.cmd launcher`, `dev.cmd package`, and CI.
- **Early Python lint pre-step in `dev.cmd check`:** Compare passing runs and a representative lint failure (`alamo_core_doc_refs_lint`, which caused 2 of the last 12 full `dev.cmd check` failures after `55 s` and `142 s`) to confirm the ~3–5 s pre-step preserves diagnostics and coverage.
- **Changed-file test selection & `ALAMO_TEST_SLOTS`:** Revisit after Sections 2 and 3 establish the new baseline for targeted checks and suite wall times.

---

## Explicitly Out of Scope / Dropped

- **Replacing `msvc_env()` (`setup_x64.bat`) and upfront `ninja -t targets all`:** Re-measured warm medians are `0.016 s` and `0.055 s`; not worth changing.
- **Merging the 169 test executables:** Total full-build link CPU is `142.8 s` (~9 s wall on 16 threads), and merging would complicate `dev.cmd check --target <test>` used by `eaw-implement` and `eaw-tdd`.
- **Synthetic-only build target for `dev.cmd check --quick`:** `165 of 169` executables are already referenced by `synthetic` (only 5 are non-synthetic-only).
- **Skipping `tool_identity()` in `dev.cmd`:** Warm cost is `~0.28 s` and `.claude/agents/dev-check-runner.md` reads `source` from `build/logs/dev-last.json`.
- **Header diet on `tactical_battle.hpp` (110 TUs) / `game_app.hpp` (27 TUs):** Out of scope under `docs/DECISIONS.md` "Build speed"; revisit only if incremental rebuilds remain painful after Section 1.

---

## PR Sequencing

| PR | Scope | Primary Verification |
| :--- | :--- | :--- |
| PR 1 | Section 1 — Deferred engine target PCH registration | Fresh-tree `dev.cmd build --preset full` + `build-report`, 5-trial `alamo_game` edit, `dev.cmd check`, `-DALAMO_PCH=OFF` build |
| PR 2 | Section 2 — `ALAMO_OUTCOME_JOBS`, `PROCESSORS` tags, and `alamo_fuzz_smoke` split | Reconfigure the same tree for 4, 8, and 10 jobs. Verify override precedence, registered job counts, and scheduling before timing retail and synthetic runs. Run `dev.cmd check`. |
| PR 3 | Section 3 — Warm `configure()` skipping and `build_git.cpp` | Five-trial warm comparisons including no-op `alamo_headless`, Git provenance and configure transitions, `dev.cmd selftest`, and `dev.cmd check`. |
| PR 4 | Section 4.1 — Nightly ASan `CTEST_PARALLEL_LEVEL: 4` | Before/after nightly ASan test-phase and total job time on same commit |
| PR 5 | Section 4.2 — Ubuntu `python-lints` PR fast path | `alamo_landing_gate_selftest`, `dev.cmd check`, representative hosted PR runs |
| PR 6 | Section 5 — `battle_test_fixture.hpp` compiled-library pilot | Fresh-tree `build-full` + `build-report`, warm test/fixture edits, `.obj` sizes, `dev.cmd check` |
| Follow-up PR | Section 6 — Conformance fixture extraction | Isolated configure timings and regeneration checks for changed inputs and missing outputs. |
