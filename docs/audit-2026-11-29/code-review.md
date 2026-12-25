# Two-Axis Code Review Audit (2026-11-29)

Applied whole-project using the `eaw-code-review` discipline: **Standards** (documented repo standards + Fowler smell baseline) and **Spec** (conformance against documented product/engineering contracts) are kept strictly separate and never reranked across axes.

### What `tools/lint/` already covers (skipped)
- **Sim & mod hygiene:** `check_ai_orders.py`, `check_battle_ledger.py`, `check_frame_casts.py`, `check_sim_math.cmake`, `check_limits.py`.
- **Mod & tag contracts:** `check_mod_names.py`, `check_mod_system.py`, `check_tag_ledger.py`, `check_tag_reads.py`.
- **Docs & UI text:** `check_doc_refs.py`, `check_ui_text.py`, plus MSVC `/WX` and `dev.cmd check`.

---

## Standards

### Hard Standard Violations (5)

1. **Launcher diagnostics checks for prohibited `steam_api64.dll`** — violates `docs/DECISIONS.md` "Command Center launcher" (*"No Valve code in the launcher. No `steamworks` crate and no `steam_api64.dll`"*):
   - `launcher/src/diagnostics.rs` (lines 413, 562–573, `check_launcher_files`): checks `dir.join("steam_api64.dll").is_file()` and warns `"steam_api64.dll is missing"` — *"Workshop features (connecting to Steam, subscribing, browsing) need steam_api64.dll next to the launcher's exe"*, directly contradicting both `docs/DECISIONS.md` and `launcher/src/workshop.rs` (line 3).

2. **Removed `hardware_mouse` option still exposed in launcher** — violates `docs/DECISIONS.md` "Graphics and display" (*"Removed options (2026-11-13): ... Hardware Mouse ... Old `hardware_mouse=` / `widescreen=` lines are ignored"*):
   - `launcher/src/pages/graphics.rs` (line 838): renders `flag_row(ui, opts, "hardware_mouse", "Hardware mouse cursor", ...)` and `launcher/src/video.rs` (line 119) retains `"hardware_mouse"` in `KNOWN`.

3. **Multiplayer code retained on disk** — violates `docs/DECISIONS.md` "Platform, compilers and scope" (*"Single player only"*) and `docs/DECISIONS.md` "Multiplayer code removed" (*"removed, not kept on disk"*):
   - `engine/ui/include/alamo/ui/load_screen.hpp` (lines 46–47, 63–64) and `engine/ui/src/load_screen.cpp` (lines 45, 73–83, 92–94, 105–124): retains full peer-progress multiplayer loading flow (`LoadScreenInfo::multiplayer`, `players`, `set_player_progress`, `IDC_PROGRESS0..8` polling, auto-Begin when peers finish).
   - Unused single-player MP plumbing also remains in `engine/ai/include/alamo/ai/galactic_perception.hpp` (line 109: `bool multiplayer = false`, branched in `galactic_perception.cpp` lines 245 & 319, serialized in `engine/ai/src/ai_save.cpp` lines 502 & 539), `engine/galactic/include/alamo/galactic/fleet_path.hpp` (line 61; `fleet_path.cpp` lines 31 & 59), and `engine/apps/game/src/game_session.cpp` (line 697: `GameSession::withdraw()`, commented as MP-only with no UI caller).

4. **Raw string tag reads in simulation rules** — violates `docs/MODS.md` "Tag ledger and value semantics" (*"Reads go through typed accessors"*):
   - `engine/apps/game/rules/skirmish_rules.cpp` (lines 49, 173, 183, 201) calls `types.get_float(i, "Max_Speed")`, `types.get_list(t, "Tactical_Buildable_Objects_Multiplayer")`, `types.get_bool(t, "Available_In_Skirmish")`, `types.get_bool(t, land ? "Build_Tab_Land_Units" : "Build_Tab_Space_Units")`, and `types.get_bool(type, "Can_Be_Only_One")`. This escaped `tools/lint/check_tag_reads.py` only because `SIM_DIRS` omits `engine/apps/game/rules` even though `tests/simulation_paths.txt` lists `engine/apps/game/rules/`.

5. **`tests/simulation_paths.txt` omits `engine/anim/`** — violates `docs/DECISIONS.md` "Simulation changes are declared" and `docs/SIMULATION.md` "Declared behaviour changes":
   - `engine/anim/` is directly included by simulation code (`engine/apps/sim/include/alamo/sim/sim_anim.hpp`, `tactical_battle_clash.cpp`, `tactical_battle_garrison.cpp`, `tactical_battle_oi_abilities.cpp`, `engine/lua/src/bind_objects.cpp`) and treated as a simulation folder by `check_sim_math.cmake` and `check_tag_reads.py`, yet is missing from `tests/simulation_paths.txt`, allowing animation timing/event PRs to bypass the `Behaviour:` landing gate.

#### Checked & Verified Clean
- **MSVC / Windows-only & `/fp:precise`:** 0 `__clang__`/`__GNUC__`/`__linux__`/`__APPLE__` branches and 0 `fp:fast`/`float_control` pragmas in `engine/`, `launcher/`, or `tools/`.
- **Determinism Rule 3:** All `unordered_map`/`unordered_set` and pointer-keyed `std::map` uses in sim code (`tactical_battle_hangar.cpp`, `game_database.cpp`, `vm_persist.cpp`, `sim_anim.hpp`, `object_store.hpp`, `spatial_tree.hpp`, `ted_grid.cpp`) are lookup-only, never iterated; `steady_clock` appears only in realtime pacing (`scenario.cpp`) and profiler (`core/src/profile.cpp`).
- **Modern HUD removal (#792):** Cleanly removed across `engine/` and `launcher/src/`.
- **Launcher mod-rule delegation:** `steam.rs`, `mods.rs`, `galaxy.rs`, and `conflicts.rs` delegate to `alamo_mod_check`/`alamo_game` JSON (`meg.rs` used only by `unitdb.rs`; `xml.rs` by `unitdb.rs` plus one encoding helper in `conflicts.rs`).

---

### Baseline Smells — Judgement Calls (6 groups)

- **Divergent Change:** `TacticalBattle` (`engine/apps/sim/include/alamo/sim/tactical_battle.hpp`, 3,729 LOC, ~1,307 decls); `App` (`engine/apps/game/app/game_app.hpp`, 1,175 LOC, ~576 decls); `tactical_ai.cpp` (5,436 LOC); `launcher/src/app.rs` (1,803 LOC).
- **Mysterious Name:** 163 methods in `engine/apps/sim/include/alamo/sim/tactical_battle.hpp` (lines 3400–3599) prefixed with cryptic two-letter task/milestone IDs (`oi_spawn_unit`, `s4_board`, `ga_add_types`, `bt_sky_domes`, `hg_adopt`, `sk_garrison_setup`) that obscure domain ownership.
- **Duplicated Code:** `engine/apps/game/app/app_input.cpp` (lines 1220–1285 vs lines 1321–1375) duplicates the 4-pass `ui::ray_plane_z` + `ctx.ground_height` terrain intersection loop, right-click cancel handling, and valid/invalid `render::JamBlob` preview construction across reinforcement drop and bombing/bombardment targeting.
- **Primitive Obsession & Data Clumps:**
  - Bit-packed discriminated encyclopedia keys (`kEncyLandKey = 0xD0000000u` in `game_app.hpp` line 893; `0xE0000000u` / `key & 0xF0000000u` in `app_screens.cpp` lines 1062–1162) instead of a small tagged type.
  - `engine/apps/sim/src/battle_ai.cpp` (lines 583–595): `queue` lambda passes `uint8_t op` plus 7 positional parameters (`owner, ids, p, value, on, target, q`) instead of a struct or typed builders.
  - `engine/ui/src/tactical_hud.cpp` (lines 1287–1295): `order_button_enabled(uint32_t button, ...)` switches on raw indices `0..5` rather than an enum.
- **Feature Envy & Message Chains:** `App::build_tactical_hud()` (`app_hud.cpp`, 428 LOC) and `App::battle_input()` (`app_input.cpp`, 403 LOC) repeatedly chain `session_->host().modes().top_tactical()->primary()` and index `galaxy()->players()[...].faction` into `galaxy()->rules().factions[fi]`.
- **Repeated Switches:** `engine/lua/src/bind_objects.cpp` (lines 1597, 1776, 1818) switches three times on `AbilityArg::family` and `ability_block_rule(id)` across validation and dispatch.

---

## Spec

### Direct Contradictions & Drifted Requirements (7)

1. **Launcher video options out of sync with engine:**
   - **Spec:** `docs/DECISIONS.md` "Graphics and display" removes Hardware Mouse and defines `window_mode=fullscreen|borderless|windowed`, `ui_scale`, `aa_mode`, `upscaler`, and `upscale_quality`.
   - **Code:** `launcher/src/pages/graphics.rs` (line 838) renders a `hardware_mouse` toggle and (line 812) claims *"The game always runs in a window"*, while `launcher/src/video.rs` (lines 118–123) omits `window_mode`, `ui_scale`, `aa_mode`, `upscaler`, and `upscale_quality` (which `engine/apps/game/app/game_display.cpp` lines 416–449 write), flagging valid engine keys as unknown.

2. **`fxc.exe` / `d3dcompiler_47.dll` packaging contradiction:** _(resolved by #836: the decision is now `docs/DECISIONS.md` "fxc is never packaged", which replaces the earlier "fxc ships in test builds" section quoted below)_
   - **Spec A:** the then-current DECISIONS.md section "fxc ships in test builds" and `docs/MODS.md` "Effect sources and the fx prebuild" state `fxc.exe` and `d3dcompiler_47.dll` may ship in private test builds.
   - **Spec B & Code:** `README.md` "Internal packages" states "`fxc.exe`, `d3dcompiler_47.dll` and Command Center are never in it" (while citing that same DECISIONS.md section), and `tools/dev.py` (line 522) hard-forbids them via `NEVER_PACKAGED`. Meanwhile `engine/materials/tools/fx_compile.cpp` (line 84) cites removed legacy script `tools/testbuild/package_testbuild.py`.

3. **CRT math ban marked "deferred" while actively enforced:**
   - **Spec:** `docs/DECISIONS.md` "Side goals deferral lifted" lists *"a C-runtime math ban in sim folders"* as deferred off the plan.
   - **Code:** `tools/lint/check_sim_math.cmake` (lines 15–64) and `engine/core/CMakeLists.txt` (lines 66–70) actively enforce the CRT transcendental ban across 12 sim modules as CTest `alamo_sim_math_lint`.

4. **`docs/roadmap/flow.json` stale progress notes:**
   - `docs/roadmap/flow.json` (`FLEETG`, line 180) states `"phase 1 done (fg1); phases 2-3 in the backlog"`, contradicting `docs/DECISIONS.md` "Fleet groups" and live code (`fleet_groups.cpp`, `app_hud.cpp`, `tactical_hud.cpp`), which shipped phases 2–3 (merge/split, world visuals, pre-grouped spawns #173, reinforcement pick #645).
   - `docs/roadmap/flow.json` (`MCX1`, line 350), `engine/apps/game/include/alamo/game/mod_check.hpp` (lines 38, 43, 191), and `tools/modcorpus/grade.py` (line 4) still say load report **v4**, while `docs/MODS.md` "Load report (alamo.mod_report)" and `engine/apps/game/src/mod_report_json.cpp` (line 3) are **v5**.
   - `side6` (`ARCH0`–`ARCH4`): verified unstarted (`BattleReadView`, `TacticalHudFeed`, and automated `Behaviour: none` CRC checks in `landing_gate.py` do not exist yet).

5. **Stale multi-compiler and obsolete instruction-file citations:**
   - `docs/MODS.md` "The plays checklist" still demands CRC parity *"on every worker count and compiler"* after `docs/DECISIONS.md` "clang-cl is the only compiler" (then "MSVC is the only compiler").
   - `tools/lint/check_sim_math.cmake` (lines 1–2) and `engine/core/include/alamo/core/dmath.hpp` (lines 3, 7) justify `dmath` via clang/gcc differences.
   - Four files (`x86_int.hpp` line 10, `fleet_placement.hpp` line 13, `tools/lint/check_frame_casts.py` line 24, `tools/lint/check_limits.py` line 15) still cite an old agent-rules filename instead of `docs/SIMULATION.md`.

6. **Simulation path gate omissions:**
   - `tests/simulation_paths.txt` omits `engine/anim/` (marked deterministic R3 in `engine/CMakeLists.txt` line 20 and checked by `check_sim_math.cmake`) and `engine/apps/game/src/game_session.cpp` (which dispatches `kFleetGroupSubtype`/`kPortFleetCohesionSubtype` at lines 1072 & 1108 and builds `SimHost`).

7. **Unfilled mod-corpus table & grown `/analyze` baseline:**
   - `docs/MODS.md` (end of file) still holds the placeholder *"Filled by `tools/modcorpus/run_corpus.py --write-md --md docs/MODS.md`"* despite corpus runs landing (e.g., commit `3951bae3`).
   - `docs/DECISIONS.md` "clang-cl is the only compiler" (then "MSVC is the only compiler") cites 319 baseline `/analyze` findings; `tests/analyze_baseline.txt` now holds **345** active rows. (`tests/quarantine.txt` is clean with 0 active entries.)

#### Verified Conformant
AI defaults (`stagger=false`, `ai_lane=false`, `kDefaultAiLaneLatency=2`, `kDefaultAllPairsLatency=15`, `pp_streams=true`, `ServiceRunDefaults::streams=0`), MSVC warning flags (`engine/CMakeLists.txt`), `CrcBlockCache` unused in production, JSON schema identifiers (`alamo.mod_report` v5; `alamo.mod_catalog`, `alamo.mod_conflicts`, `alamo.mod_list`, `alamo.game_flags`, `alamo.effect_audit` v1), and `kMaxPlayers=256` / `kRocketArcMaxDepth=12` all match documentation.

---

## Summary

**Standards:** 5 hard violations + 6 smell groups — worst: `launcher/src/diagnostics.rs` warning users to install prohibited `steam_api64.dll` and `engine/anim/` missing from `tests/simulation_paths.txt`. **Spec:** 7 contradictions/drifts — worst: Command Center `launcher/src/video.rs` and `graphics.rs` exposing removed `hardware_mouse` while omitting 5 active engine video keys.
