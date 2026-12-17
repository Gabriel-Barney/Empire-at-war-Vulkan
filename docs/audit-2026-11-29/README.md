# Full Project Audit (2026-11-29)

Comprehensive codebase audit of **Empire at War Vulkan** (~370,000 production LOC + ~200,000 test LOC across `engine/`, `launcher/`, and `tools/`), conducted using five engineering disciplines:

- **`eaw-improve-codebase-architecture`** & **`eaw-codebase-design`** — deepening opportunities, seams, adapters, leverage, locality, deletion test, and testability.
- **`eaw-code-review`** — two independent axes (**Standards** + Fowler smell baseline, and **Spec** conformance).
- **`eaw-domain-modeling`** — domain vocabulary collisions, proposed glossary terms, and undocumented ADR-worthy trade-offs.
- **`eaw-grilling`** — frontier decisions structured as a design tree (Round 1 below).

## Documents in this folder

| File | Contents |
| --- | --- |
| [architecture-review.md](architecture-review.md) | 10 deepening candidates (5 aligned with `ARCH0`–`ARCH4`, 5 new outside it), metrics, deletion tests, dependency categories, and 3 positive deep-module benchmarks. |
| [architecture-review.html](architecture-review.html) | Self-contained visual HTML report with side-by-side before/after diagrams (Tailwind + Mermaid + editorial SVG/CSS). |
| [code-review.md](code-review.md) | Two-axis code review (**Standards** vs **Spec**, unmerged): 5 hard standard violations, 6 Fowler smell groups, and 7 spec contradictions/drifts. |
| [domain-model.md](domain-model.md) | Top 10 overloaded domain terms, proposed pure-domain glossary entries, and 4 undocumented trade-offs passing all three ADR criteria. |

---

## Repository Scale & Churn Snapshot

### Production & test LOC by top modules

| Module | Files | Production LOC | Test / 3p LOC |
| --- | ---: | ---: | ---: |
| `engine/apps/sim` | 103 | 47,534 | 32,442 |
| `engine/apps/game` | 150 | 39,310 | 14,352 |
| `engine/ai` | 92 | 31,699 | 18,165 |
| `engine/render` | 142 | 31,560 | 31,981 |
| `engine/ui` | 101 | 26,499 | 17,989 |
| `launcher` (Rust) | 35 | 25,716 | *(inline tests)* |
| `engine/tactical/movement` | 69 | 24,437 | 22,275 |
| `engine/lua` | 53 | 21,492 | 11,005 |
| `tools` (Python) | 80 | 19,048 | 417 |
| `engine/galactic` | 54 | 17,323 | 11,139 |
| `engine/tactical/combat` | 33 | 13,300 | 10,934 |
| `engine/tactical/abilities` | 30 | 10,501 | 8,876 |
| `engine/apps/headless` | 21 | 7,221 | 0 |

### Highest-churn files (last 200 commits)

| Commits | File | Notes |
| ---: | --- | --- |
| 45 | `engine/apps/sim/include/alamo/sim/tactical_battle.hpp` | 3,729 LOC header (~1,307 decls) |
| 36 | `engine/apps/game/app/game_app.hpp` | 1,175 LOC (`App`: 325 fields, 26 `.cpp` files) |
| 31 | `engine/apps/game/app/app_hud.cpp` | Tactical & galactic HUD feed assembly |
| 28 | `engine/apps/game/app/app_input.cpp` | Tick gate, modal picks, command routing |
| 26 | `engine/ui/include/alamo/ui/tactical_hud.hpp` | `TacticalHudFrame` (52 fields), `HudAction` (26 kinds) |
| 23 | `engine/ui/src/tactical_hud.cpp` | Retail tactical HUD |
| 18 | `engine/apps/game/app/app_session.cpp` | Session wiring |
| 17 | `engine/ui/src/galactic_hud.cpp` | Galactic HUD |
| 16 | `engine/apps/sim/src/tactical_battle_part3.cpp` | Death, hashing, teardown |
| 14 | `engine/apps/sim/src/battle_ai.cpp` | 3,596 LOC (`friend class BattleAi`) |
| 14 | `engine/apps/game/app/app_tactical_keys.cpp` | Hotkeys and modal cancellation |

---

## Executive Summary

1. **Architecture:** The existing `side6` roadmap (`ARCH0`–`ARCH4` in `docs/roadmap/flow.json`) accurately targets the top two churn hotspots (`App` and `TacticalBattle`). Our whole-project scan validates those five areas and surfaces **five major deepening opportunities outside `apps/`**, led by `engine/lua`'s 94-callback chronologically layered host seam, `engine/ai`'s duplicated plan/task-force runtime + 15 test backdoors, and `engine/galactic`'s 317-method `GalacticSim` interface.
2. **Standards (Code Review Axis 1):** Determinism Rule 3 (`unordered_map` iteration, wall-clock isolation), MSVC-only compliance, and Modern HUD removal (#792) all verified **clean**. Five concrete hard standard violations slipped past `tools/lint/`, worst being `launcher/src/diagnostics.rs` warning users to install prohibited `steam_api64.dll` and `engine/anim/` missing from `tests/simulation_paths.txt`.
3. **Spec (Code Review Axis 2):** Seven code-vs-doc contradictions/drifts were found, worst being Command Center `launcher/src/video.rs` and `graphics.rs` still exposing removed `hardware_mouse` while omitting five active engine video keys (`window_mode`, `ui_scale`, `aa_mode`, `upscaler`, `upscale_quality`).
4. **Domain Model:** No root glossary exists yet; 10 high-traffic domain concepts collide across `engine/`, `launcher/`, and `docs/` (especially `Fleet`/`Fleet Group`/`Wing`/`Squadron`/`Formation`/`Task Force` and `Tick`/`Render Frame`). Four load-bearing architectural trade-offs meet all three ADR criteria and are not yet recorded in `docs/DECISIONS.md`.

---

## Grilling — Round 1 Frontier

Answer `"yes"` to accept any recommendation; settled decisions unlock Round 2 (interface design via design-it-twice, ticket breakdown, or immediate cleanup).

### Q1 — Architecture deepening entry point & roadmap scope
Should we start our design-it-twice / grilling dive on **Candidate #1 (`TacticalController` + `TickGate`)** + **Candidate #2 (`BattleReadView`)** first (matching `ARCH1` -> `ARCH2` on the two highest-churn files), and also track the 3 strongest newly discovered non-`apps/` candidates (**#3 `engine/lua` 94-callback seam**, **#6 shared `AiPlanRuntime`**, **#7 `GalacticSim` decomposition**) as additions to the `side6` architecture roadmap?
- Alternative A: Start with **#3 (`engine/lua` 94-callback seam)** or **#8 (`UpscalerPass` quick win)** first instead of `ARCH1`/`ARCH2`.
- Alternative B: Keep `side6` strictly scoped to `ARCH0`–`ARCH4` for now and defer the non-`apps/` candidates.

**Recommendation:** Yes — start with Candidate #1 + #2 (`ARCH1` -> `ARCH2`), and add Candidates #3, #6, and #7 (plus quick-win #8) to the `side6` architecture backlog.

### Q2 — Immediate Standards & Spec bug-fix sweep
Should we batch the 5 concrete, low-risk standard/spec defects into a quick cleanup pass before major architecture work — specifically: (1) remove the prohibited `steam_api64.dll` check from `launcher/src/diagnostics.rs`, (2) remove `hardware_mouse` and sync `window_mode`/`ui_scale`/`aa_mode`/`upscaler`/`upscale_quality` in `launcher/src/video.rs` & `graphics.rs`, (3) add `engine/anim/` (and `engine/apps/game/rules/` to `check_tag_reads.py`) to `tests/simulation_paths.txt`, (4) replace raw string tag reads in `skirmish_rules.cpp` with typed accessors, and (5) fix the `README.md` / `docs/DECISIONS.md` `fxc.exe` packaging contradiction?

**Recommendation:** Yes — fix all 5 defects in a clean, targeted sweep (confirming whether `fxc.exe` stays forbidden in `dev.cmd package` per `README.md`/`dev.py`, or is allowed behind a private flag per `docs/DECISIONS.md`).

### Q3 — Bootstrap the root glossary
Should we create the root glossary file with the 17 canonical pure-domain terms (`Tick`, `Render Frame`, `Session`, `Mode`, `Game Object`, `Galactic Fleet`, `Fleet Group`, `Squadron`, `Wing`, `Formation`, `Task Force`, `Faction`, `Player`, `Command`, `Build Pad`, `Mod Stack`, `Data Layer`) so all upcoming architecture tickets and skills share one exact domain vocabulary?

**Recommendation:** Yes — create the root glossary with those pure-domain definitions (zero implementation details) so names are checked against it during upcoming architecture work.

### Q4 — Record undocumented ADRs & reconcile `dmath` in `docs/DECISIONS.md`
Should we add concise `docs/DECISIONS.md` sections for the 4 undocumented architectural trade-offs (`shaderxlat` + runtime DXC, `VK_NO_PROTOTYPES` dynamic loading, `dmath` CRT math ban retained for cross-Windows/CPU MSVC determinism — removing the contradiction in `docs/DECISIONS.md` "Side goals deferral lifted", and dual `ObjectHandle`/`ObjectId` deferred-flush `ObjectStore`)?

**Recommendation:** Yes — draft and add those 4 concise sections and update `docs/DECISIONS.md` "Side goals deferral lifted" to remove the `dmath` contradiction.

### Q5 — Remaining multiplayer code on disk
For the leftover MP code (`load_screen.cpp` peer-progress flow, `game_session.cpp` `withdraw()`, `fleet_path.hpp`, and `galactic_perception.hpp` `multiplayer` flag), should we delete the UI/session/path remnants now while keeping the serialized `ai_save.cpp` byte as a constant `0` (mirroring the `.acmd`/N1 rule in `docs/DECISIONS.md` "Multiplayer code removed") so existing saves and goldens stay byte-identical?

**Recommendation:** Yes — remove the live MP UI/session/path code and keep any serialized `ai_save.cpp` slot as a fixed `0` byte so saves and CRCs remain byte-identical.
