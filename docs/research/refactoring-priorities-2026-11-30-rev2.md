# Refactoring Priorities Review (2026-11-30)

Post-refactor snapshot of which project systems still carry the highest structural refactoring value, written for review.

- **Audited commit:** `586b5afa` (`Space attacks: a human attacker's fleet lead jumps in first`, 2026-11-30).
- **Method:** Direct inspection of the working tree (line counts, class/file structure, CMake targets, macro/callback counts, ledger rows) and git history over the last 250 commits, checked against the standing rules in `docs/DECISIONS.md` and the open issues.
- **Context:** A substantial refactoring wave (`#795`–`#831`, `#840`–`#898`) landed on 2026-11-28 and 2026-11-29 after `docs/research/architecture-improvement-plan.md` and `docs/audit-2026-11-29/architecture-review.md`. This note evaluates what remains **after** those changes rather than repeating already-landed items.
- **Revised 2026-11-30 after review.** The measured figures were re-checked and stand. The ranking changed: `App` is now first, the save / read / hash walks moved up from the secondary table, and the AI runtime is unranked until a bounded audit is done. The reasons are in each section.
- **Second revision, 2026-11-30** (this file; the first revision is `refactoring-priorities-2026-11-30.md`). The save walks are now section 2 and `TacticalBattle` section 3, matching the summary. The save section names the two structural remedies its verified findings point to, and records that the member-level limit of the ledger lint holds for the combat, movement and `TacticalBattle` ledgers as well.

**Limit of the churn figures.** The last 250 commits span only six days (2026-11-24 to 2026-11-30), which is mostly the refactoring wave itself plus the HUD work. Commit counts below show where recent work landed, not long-run change rates, and are not used to order the targets.

## What was already addressed (excluded from the ranking)

The recent wave closed many of the sharpest problems identified on 2026-11-28/29:

- **Harness & safety:** Cross-commit synthetic CRC behaviour check (`#795`), `tests/simulation_paths.txt` coverage (`#796`), `TacticalBattle` ledger `hashed`/`unhashed` classification (`#797`), single `PortExtension` subtype table (`#798`), unified sim-lint scope (`#801`).
- **Tactical HUD & host seams:** Tactical HUD feed fill (`#802`), typed tactical HUD actions (`#803`), single `WorldPick` module (`#804`), `GameAudioHost` order responses (`#805`), `SimGate` / retreat routing (`#806`).
- **Sim-to-presentation & script seams:** `BattleReadView` across HUD, audio, host, and render snapshot (`#810`–`#812`), `alamo_audio` unlinked from `alamo_lua` (`#814`), single battle script-hook wiring and domain-grouped hook structs (`#815`, `#816`, `#825`), single session assembly (`#818`, `#826`), `BattleAi` de-friended (`#817`).
- **Inside `TacticalBattle` and `GalacticSim`:** Unified unit removal (`#819`, `#820`), standalone battle test fixture (`#821`), `BattleHangarWorks` extraction (`#822`, `#882`), outbound per-tick host records (`#823`), `GalacticSim` domain state parts (`#829`, `#888`), Command Center page state isolation (`#831`), `TaaPass` upscaler-neutral input names (`#830`).
- **Decided, not debt:** `BattleHooks` stays (`#827`, closed). It is a decorator that lets one `CombatHooks` object answer `CombatSystem` for abilities, the battle, movement, fog, garrison and animation together; only 15 of its 30 overrides are pure forwards to `AbilitySystem`.

---

## Ranked Remaining Targets

### 1. `App` — the executable-only game host (`engine/apps/game/app/`)

Phase 1 (`#802`–`#806`) moved tactical HUD framing/actions, world picks, the sim-tick gate, and audio responses into `alamo_game_core`. The rest of the game host still lives inside `alamo_game.exe`, outside hosted synthetic tests.

**Measured facts (`586b5afa`):**
- `engine/apps/game/app/` contains **37 files totaling 19,033 LOC**.
- In `engine/apps/game/CMakeLists.txt`, `alamo_game` compiles **26 `app/*.cpp` files** (16,409 LOC). Only **3** of those (`app/game_display.cpp` 698 LOC, `app/options_pages.cpp` 176 LOC, `app/screen_flow.cpp` 64 LOC) are also compiled into synthetic unit tests (`alamo_game_display_tests`, `alamo_game_screen_flow_tests`). The remaining **23 `.cpp` files (15,471 LOC)** and `game_app.hpp` are executable-only, exercised only by local retail + Vulkan smoke runs.
- `engine/apps/game/app/game_app.hpp` is **1,212 lines** (~309 distinct `*_` member fields and ~377 depth-1 method declaration lines in `class App`), with 42 commits in the last 250.
- `engine/apps/game/app/app_probe.hpp` still defines **92 pure virtual methods** on `AppProbe`, consumed by the 2,239-LOC smoke-script driver (`app_script.cpp` + `app_script_saveload.cpp` 533 LOC).
- Significant non-windowing logic still lives on `App`:
  - `app_input.cpp` (1,724 LOC, 69 `App::` methods) and `app_hud.cpp` (1,307 LOC, 27 `App::` methods) — notably galactic HUD assembly, galactic input/drag/ability feedback, and remaining tactical/host glue.
  - `app_screens.cpp` (1,530 LOC, 45 `App::` methods) — campaign/skirmish/front-end dialogs, battle-end and auto-resolve screens, encyclopedia/holocron UI.
  - `app_session.cpp` (942 LOC, 29 `App::` methods) — attract mode, movies, session transitions.
  - `app_cinematic.cpp` (749 LOC, 25 `App::` methods), `app_story_present.cpp` (600 LOC), `app_story_camera.cpp` (391 LOC).
  - `game_render.cpp` (1,120 LOC) — `BattleView` / `GalacticView` frame preparation.

**Why it ranks first:** It has the best payoff for the risk and the clearest precedent. `App` is presentation/host code, mostly outside `tests/simulation_paths.txt`, and each rule moved into `alamo_game_core` becomes testable in hosted synthetic CI instead of relying solely on local GPU smoke runs.

**Recommended first slice:** galactic HUD assembly (`app_hud.cpp`) and galactic input (`app_input.cpp`), the direct counterpart of what phase 1 did for the tactical side. Screens and cinematics follow only if that slice pays off.

**Caveats / constraints:**
- **Simulation risk is low, not zero.** `app_input.cpp` issues orders into the sim, so moving input routing can change when an order is applied. Because `#795` runs headless synthetic scenarios rather than `alamo_game`'s live input loop, those changes are verified by new synthetic tests on the extracted input module plus local `alamo_game_smoke_*` recordings (with `Behaviour: none` if any simulation-path file is touched).
- **Scope needs confirming.** `docs/DECISIONS.md` "Testable seams in apps/sim: exception to the current focus" records phase 1 as harness work that serves tier 1 and needs no exception, but that sentence was written about the tactical HUD and host rules. Whether galactic HUD/input, screens and cinematics fall under the same reasoning is Gabriel's call.
- Parts of `app/` legitimately belong in an executable shell (Win32/Vulkan lifecycle, display mode switching, interactive smoke driver, frame pacing). The goal is not to empty `app/`, only to move stateful UI/routing/orchestration rules into `alamo_game_core` where synthetic tests can cover them.
- `AppProbe` cannot simply be deleted while smoke scripts depend on it; it shrinks only as the rules it observes move into library-tested modules.

---

### 2. Hand-maintained save / read / hash walks

`TacticalBattle`, `CombatSystem` (`combat_system.hpp` 2,419 LOC), `MovementSystem` (`movement_system.hpp` 2,051 LOC), `AbilitySystem` (`ability_system.hpp` 1,185 LOC) and the two AI worlds each keep separate hand-written save, read and hash walks. The first four have a ledger checked by `tools/lint/check_battle_ledger.py`; `TacticalAiWorld` has none.

**Why it moved up:** The first version of this note ranked this low on the claim that ledger lints plus `#795` already catch most drift. The save audit of the same day (`#909`) filed 13 bugs, and at least two are fields a save walk drops: `SpawnRequest::cancelled` in abilities (`#910`) and the `Prevent_AI_Usage` pending ids and `Set_Difficulty` state in the tactical AI (`#911`). `#795` compares CRC logs of running scenarios and never saves and loads one, so it cannot see a field a save walk leaves out.

**Scope:** This is the one candidate that needs no exception. `docs/DECISIONS.md` "Current focus: parity tiers 1 and 2 only" says save corruption is always fixed regardless of tier.

**Verified ledger coverage for `#910` and `#911`:** Both escape classes are present:
- `engine/tactical/abilities` has a ledger (`engine/tactical/abilities/src/ability_ledger.hpp`), which lists `SAVED(spawns_, unhashed)` at line 18, but explicitly notes its scope limit at lines 8–9: `check_battle_ledger.py` checks members of `AbilitySystem`, not individual fields inside element structs such as `SpawnRequest::cancelled` (`#910`).
- `engine/ai/tactical/` has no ledger file at all (`battle_ai_ledger.hpp` covers `BattleAi` in `apps/sim`, not `TacticalAiWorld`; the only AI ledger is `galactic_ai_tokens_ledger.hpp`), so `#911` sits in an unledgered subsystem.

**The member-level limit is shared.** The combat, movement and `TacticalBattle` ledgers state the same scope in their headers (`combat_ledger.hpp` lines 8–9, `movement_ledger.hpp` lines 8–9, `tactical_battle_ledger.hpp` lines 19–20): the lint sees a member, not the fields of the records it holds (`Unit`, `Hardpoint`, `Projectile`, `FighterSquad`, `Landing`, ...). A field added to any of those records and left out of its save walk escapes the same way `#910` did. Most per-unit state lives in such records.

**Structural work these findings point to** (neither is a unification of the walks):
1. **Extend `tools/lint/check_battle_ledger.py` to element structs**, so a field of a saved record must appear in the record's write and read walk or be marked as rebuilt or derived. This closes the `#910` class across all four tactical ledgers.
2. **Add a ledger for `TacticalAiWorld`**, checked by the same lint. This closes the `#911` class. The galactic side has a ledger for its tokens only (`galactic_ai_tokens_ledger.hpp`); whether `GalacticAiWorld` needs one too was not checked.

Both are lint and harness work that change no behaviour.

**Limit:** Only 2 of the 13 `#909` bugs are classified here. From their titles, several of the rest look like load-order or host-side problems (`#912`, `#913`, `#915`, `#918`), which no ledger catches, so the two remedies above may cover a minority of the audit's findings.

**Recommended order:** Fix the `#909` bugs first and classify each one by how it escaped (no ledger, ledger gap, load-order, host-side). Do the two lint extensions above alongside, since their class is already established. Propose further structural work only for classes that recur. Unifying the walks in hashed code remains high-risk and is not recommended on current evidence.

---

### 3. `TacticalBattle` (`engine/apps/sim`)

Even after the seams added in `#810`–`#823` and `#882`, `TacticalBattle` remains the widest single class in the repository.

**Measured facts (`586b5afa`):**
- `engine/apps/sim/include/alamo/sim/tactical_battle.hpp` is **3,638 lines**, containing roughly 413 public and 411 private member function declarations (regex/brace-depth estimate on depth-1 declarations).
- Implementation spans **27 `tactical_battle*` files** totaling **21,112 LOC** in `engine/apps/sim/src/` (**24,750 LOC** including the header).
- `engine/apps/sim/src/tactical_battle_ledger.hpp` tracks **224 data members**: **113 `SAVED`** (73 `hashed`, 40 `unhashed`), **69 `REBUILT`**, and **42 `DERIVED`**.
- 54 commits touched `tactical_battle.hpp` in the last 250; at least 10 of those are the refactoring commits themselves.
- Several battle sub-areas remain attached directly to `TacticalBattle` under historical work-stage prefixes:
  - `bt_` (44 methods; `tactical_battle_bt.cpp` is 2,809 LOC)
  - `s4_` (30 methods)
  - `l1_` (30 methods; `tactical_battle_l1.cpp` 1,151 LOC + `tactical_battle_l1_strikes.cpp` 696 LOC)
  - `hg_` (22 methods still on `TacticalBattle`; `tactical_battle_hangar.cpp` 870 LOC)
  - `oi_` (13 methods; `tactical_battle_oi_abilities.cpp` 1,142 LOC)
  - Separate glue files without their own host/module seam: `tactical_battle_garrison.cpp` (978 LOC), `tactical_battle_fog.cpp` (570 LOC), `tactical_battle_land_engage.cpp` (670 LOC), `tactical_battle_spawners.cpp` (592 LOC).
- Four non-operator `friend` declarations remain: `BattleHooks`, `TacticalBattleTestAccess`, `BattleClashHost`, and `TacticalBattleHangarHost`. `BattleHooks` is settled (`#827`, above).
  - `engine/apps/sim/tests/tactical_battle_test_access.hpp` still holds **29 static friend helpers**, included by **10 test files**.
- In `engine/apps/sim/src/tactical_battle_services.cpp`, **55 of 68** `g.add(...)` calls declare `(kAll, kAll)` read/write sets.

**Why it matters:** New tier-1/tier-2 battle fixes continue to land inside this class, where state ownership is broad and 10 test files still depend on friend backdoors.

**Not yet shown:** The prefixes are a naming observation. This review did not establish that `bt_`, `l1_`, garrison or fog own separable state the way the hangars did. Before proposing an extraction, count the ledger rows each sub-area owns and the rows it shares with the rest of the battle; a sub-area whose state is mostly shared is not a `BattleHangarWorks` candidate.

**Next step already on the tracker:** `#879` (a galaxy read interface for `TacticalBattle`, so a test can build a battle without `GalacticSim`; `needs-triage`). It should be triaged before new extractions are proposed.

**Caveats / constraints:**
- Most of `TacticalBattle` is hashed, saved simulation state (`tests/simulation_paths.txt`), so any refactor must preserve CRC logs (`Behaviour: none`, checked by `#795`).
- **Not covered by the current exception.** `docs/DECISIONS.md` "Testable seams in apps/sim: exception to the current focus" names its tickets (`#810`–`#823`, `#825`–`#827`). Extracting garrison, fog, `bt_*` or `l1_*`, or retiring `TacticalBattleTestAccess`, is tier-3 work outside that list and needs a new decision under "Current focus: parity tiers 1 and 2 only".
- `docs/DECISIONS.md` "Big-file splits are by position, with named-namespace helpers" and "Build speed" rule out cosmetic file re-splitting or include-diet work done solely for compile speed.

---

## Unranked: `engine/ai/` — Galactic and Tactical AI runtimes

`engine/ai/` has the largest single source file in the repository, but the duplication claim in the first version of this note was overstated and the area is not ranked until a bounded audit is done.

**Measured facts (`586b5afa`):**
- `engine/ai/tactical/src/tactical_ai.cpp` is **5,620 lines** (`struct TacticalAiWorld::Impl` spans ~4,052 lines inline inside that file).
- On the galactic side, `engine/ai/src/galactic_ai.cpp` (3,378 LOC), `galactic_ai_impl.hpp` (806 LOC), and `galactic_ai_save.cpp` (1,114 LOC).
- The two worlds are not two copies of one engine. Both define `PlayerAi final : GoalModeHooks, ContextModeServices` and sit on shared code: `ai_goals.cpp` (717 LOC), `ai_budget.cpp` (354 LOC), `ai_plans.cpp` (246 LOC), `ai_context.cpp`.
- The first version counted 86 exact shared method names. A rougher regex recount found 76, of which **51 are `override`s of the shared interfaces in both worlds**, so those names match by construction. Some differ on purpose: tactical `budget_wait` is a one-line stub that returns a finished status.
- That leaves about **25 shared names that are not interface overrides** and are the real duplication candidates: `service_statuses`, `step_status`, `service_plans`, `service_free_store`, `reserve_pp`, `release_pp`, `resolve_pp`, `suspend_pp`, `pp_stolen`, `pp_unit_left`, `pp_nominal_time`, `evaluate_concurrent`, `concurrent_equation`, `prune_tf`, `tf_event`, `tf_owns`, `order`, `decide`, `eval_context`, `script_evaluate`, `rebind_vm`, `drain_world_requests`, `player_ai`, `counted_entry_type`, `type_name`.

**Why it may matter:** A retail AI rule fixed in one world and missed in the other is a parity risk (`docs/research/architecture-improvement-plan.md` F10 noted this for `#200` vs `skai t17`). How large the risk is depends on how many of the ~25 bodies are in fact the same.

**Recommended step:** A read-only audit of those ~25 method bodies, starting with status stepping (`service_statuses`, `step_status`) and potential-plan reservation (`reserve_pp`, `release_pp`, `resolve_pp`, `suspend_pp`). Rank the area after that.

**Caveats / constraints:**
- Both counts are regex estimates of method declarations; bodies were not compared.
- Any consolidation is tier-3 work with no exception in `docs/DECISIONS.md`. Only the audit is in scope today.
- Both worlds are hashed and saved simulation code; consolidation must preserve RNG draw order, save layouts, and CRCs (`docs/DECISIONS.md` "Headless and AI defaults" and "Performance goal").

---

## Secondary / Lower-Priority Candidates

These are real maintenance costs, but each has a narrower payoff than the targets above:

| Area | Verified evidence (`586b5afa`) | Why it ranks lower |
|---|---|---|
| **Optional-module `#if ALAMO_*_HAVE_*` guards** | **886 occurrences across 73 distinct macros** (heaviest: `ALAMO_SIM_HAVE_STORY` 142, `ALAMO_SIM_HAVE_ANIM` 118, `ALAMO_SIM_HAVE_TACTICAL_AI` 92; heaviest files: `campaign_battles.cpp` 66, `bind_objects.cpp` 36, `sim_host.cpp` 27). | Includes a mix of unused internal subset-module flags and genuine optional-dependency flags (e.g. FFmpeg, FSR, XeSS) that were not separated in this pass. Removing subset-module flags also touches `docs/DECISIONS.md` "Build speed" and needs an explicit policy call. |
| **`engine/lua/` binding & callback width** | Public headers still declare **103 `std::function` callbacks** (`script_hooks.hpp` 54, `object_bridge.hpp` 32, `story_model.hpp` 7, `fog_bridge.hpp` 4, `players.hpp` 4, `presentation.hpp` 1, `script_gaps.hpp` 1). `engine/lua/src/bind_objects.cpp` is **4,122 LOC** (#2 largest production file). | `#815` and `#825` already resolved the worst pain (duplicate story-vs-AI wiring, milestone-split structs, and duplicate object-state maps). |
| **Renderer upscaler branching (`FSR` / `XeSS`)** | `engine/render/src/renderer_graph.cpp` still branches inline across FSR and XeSS (27 `fsr`/`xess` mentions); `#830` only renamed `TaaPass`'s exported inputs. | Small footprint (~600 LOC across `fsr.*` / `xess.*`); mainly worth doing if a third upscaler or shared pass lifecycle is planned. |

---

## Summary Recommendation for Review

1. **Start with `App`, narrowed to galactic HUD assembly and input.** Best payoff for the risk and a direct precedent in `#802`–`#806`. Needs Gabriel to confirm the tier-1 harness reasoning extends from the tactical to the galactic side.
2. **Fix the `#909` save bugs and classify how each escaped; extend the ledger lint to element structs and add a `TacticalAiWorld` ledger.** No exception needed. The two lint extensions follow from `#910` and `#911`; anything further is proposed only from the classification.
3. **For `TacticalBattle`, triage `#879` and count ledger rows per sub-area** before proposing more extractions. Further extractions need a new decision, since the "Testable seams" exception names its tickets.
4. **For `engine/ai/`, run the read-only audit of the ~25 non-override shared methods.** Do not commit to a shared runtime, or rank the area, before it.
