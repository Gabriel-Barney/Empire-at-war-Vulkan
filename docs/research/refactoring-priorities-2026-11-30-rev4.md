# Refactoring priorities review · 2026-11-30 · revision 4

**Fix reproducible save/load defects. Make galactic fleet picking and drag-to-move the first refactor.** The two are independent and can run in parallel: they touch different files and wait on different decisions. A save can restore a cancelled spawn as active. That gives the save work a concrete failure to reproduce. Fleet movement has a different payoff: the rule that fixed a playtest failure lives in executable-only input code, where only a local smoke run covers it, and it can get a hosted synthetic test. Revisit broader HUD and save infrastructure work after those results. `TacticalBattle` and the AI runtimes each have one bounded next step and no extraction work yet; the [summary](#summary) lists all four.

This is the fourth revision of the review and the one that is checked in; the first three were working drafts. It keeps the measurements of the second and the plan of the third, and changes four things in the third: it says the fleet-picking failure is already fixed, adds the right-click case to the test table, drops the implied order between the save work and the fleet-picking refactor, and restores a closing summary. The measurements were taken at `586b5afa` after the November 28–29 refactoring wave. The 250-commit sample spans six days dominated by that wave and HUD work. The counts describe the checkout and carry little weight in the work order.

## What was already addressed (excluded from the ranking)

The recent wave closed many of the sharpest problems identified on 2026-11-28/29:

- **Harness & safety:** Cross-commit synthetic CRC behaviour check (`#795`), `tests/simulation_paths.txt` coverage (`#796`), `TacticalBattle` ledger `hashed`/`unhashed` classification (`#797`), single `PortExtension` subtype table (`#798`), unified sim-lint scope (`#801`).
- **Tactical HUD & host seams:** Tactical HUD feed fill (`#802`), typed tactical HUD actions (`#803`), single `WorldPick` module (`#804`), `GameAudioHost` order responses (`#805`), `SimGate` / retreat routing (`#806`).
- **Sim-to-presentation & script seams:** `BattleReadView` across HUD, audio, host, and render snapshot (`#810`–`#812`), `alamo_audio` unlinked from `alamo_lua` (`#814`), single battle script-hook wiring and domain-grouped hook structs (`#815`, `#816`, `#825`), single session assembly (`#818`, `#826`), `BattleAi` de-friended (`#817`).
- **Inside `TacticalBattle` and `GalacticSim`:** Unified unit removal (`#819`, `#820`), standalone battle test fixture (`#821`), `BattleHangarWorks` extraction (`#822`, `#882`), outbound per-tick host records (`#823`), `GalacticSim` domain state parts (`#829`, `#888`), Command Center page state isolation (`#831`), `TaaPass` upscaler-neutral input names (`#830`).
- **Decided, not debt:** `BattleHooks` stays (`#827`, closed). It is a decorator that lets one `CombatHooks` object answer `CombatSystem` for abilities, the battle, movement, fog, garrison and animation together; only 15 of its 30 overrides are pure forwards to `AbilitySystem`.

---

## 1. Fix reproducible save/load defects

The November 30 audit filed 13 issues (#910–#922), spanning lost gameplay state, load sequencing, host behaviour and launcher problems. Start each suspected gameplay defect with a test that reaches its trigger, then record what let it escape. Two cases illustrate why different failures need different checks. [Save audit #909](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/909)

| Case | Evidence at the audited commit | Regression test |
|---|---|---|
| Cancelled lure spawn (#910) | Deactivation sets `SpawnRequest::cancelled` and `bind_spawn` checks it. The abilities save omits the flag on both write and read. The ledger classifies the containing `spawns_` collection as saved and unhashed. | Cancel a pending lure spawn, save, reload and attempt to bind it. Assert that binding is still refused. [Issue #910](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/910) |
| Tactical AI pending IDs (#911) | A script can exclude a unit before the AI perceives it. The request is stored in `TacticalAiWorld::Impl::unadmit_pending`, which the save omits. | Exclude the unit before perception, save, reload, then let the AI perceive it. Assert that the AI leaves it alone. [Issue #911](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/911) |
| Tactical AI difficulty (also #911) | The issue flags the reset as unconfirmed. Runtime difficulty touches `PlayerAi`, its multipliers and player configuration. | Change difficulty mid-battle, save and reload. Check the effective difficulty and multipliers. Record which values diverge, if any, before changing the format. [Tactical AI implementation](../../engine/ai/tactical/src/tactical_ai.cpp) |

**Choose the check from the failure.** The cross-commit CRC scenarios in #795 run without a save/load boundary. Saving, loading and immediately saving again can also produce identical bytes when both walks omit the same field. The behavioural assertions above exercise the first action that consumes the restored state. For load-order bugs, #909 also proposes comparing chunks immediately after load and comparing a continued run against an uninterrupted run several ticks later.

The audit identifies two further causes. Loading a battle runs setup before applying the saved state, so setup side effects can survive. Some chunks rebuild derived state while another chunk still holds its initial values. A record-field ledger addresses neither timing problem. Use the reproduced failures to judge whether chunk comparisons or a finalization step after every chunk has loaded would pay off. [Audit findings and proposed phases](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/909)

**Pilot field-level checking on `SpawnRequest`.** The ability, combat, movement and battle ledgers classify members of their owning systems. A field inside a saved record can escape that check. As a trial, require the check to identify `cancelled` by name when its write, its read, or both are omitted. A passing pilot would justify evaluating the same check on another record with a demonstrated risk. [Ability ledger](../../engine/tactical/abilities/src/ability_ledger.hpp) · [Spawn serialization](../../engine/tactical/abilities/src/ability_save.cpp)

Scope any tactical AI check to the types that own the data. The public world holds an `impl_` pointer. Checking that member alone cannot detect an omission inside `Impl` or `PlayerAi`. Several AI records already use one field list across writing, reading and hashing, and `TacticalBattle::state_io` already shares part of the battle read/write walk. Inspect these mechanisms before designing another ledger or codec. [Tactical AI records and archives](../../engine/ai/tactical/src/tactical_save_io.hpp) · [Battle state I/O](../../engine/apps/sim/src/tactical_battle_save.cpp)

**Decision boundary.** The standing focus permits fixes for save corruption at any tier. The parent issue calls for a separate decision on its broader harness and load-order phases. Propose the field-check pilot and any wider rollout with their scope and reproduced failure identified. [Standing decisions](../DECISIONS.md#current-focus-parity-tiers-1-and-2-only) · [Save audit #909](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/909)

## 2. First refactor — galactic fleet picking and drag-to-move

Phase 1 (#802–#806) established the pattern of moving host rules into `alamo_game_core` so synthetic CI can exercise them. The galactic host records a specific playtest failure ("fleets can't move between planets"), in two halves: a fleet orbiting inside or in front of its planet's sphere lost the left click to the planet, and a right click on the fleet icons around the destination hit a fleet and gave no order. **Both are already fixed.** The current routing gives fleets priority for a left click and, for a move destination, re-labels each orbiting fleet as its revealed planet. [Galactic input implementation](../../engine/apps/game/app/app_input.cpp)

The fix is about 35 lines in `App::galactic_input` (`app_input.cpp` lines 882–917), with the commands appended a few lines later (942–947). Nothing in hosted CI exercises it. The refactor fixes no defect; it gives a rule that already broke once in a playtest a regression test that runs on every pull request.

**Proposed change.** Extract the pick and drag-to-move rules used by `App::galactic_input` into the existing game library. Keep input sampling, camera updates and command submission at their current points in the frame. The library returns the decision (which pick list a click uses; for a drag, the fleet to select and the planet to move to), and a synthetic test checks that. The `Select` then `MoveObjectToObject` pair is built from that decision in `App`, after the translator's own orders; move that step into the library as well only if the test needs to assert the command order.

| Input | Expected result |
|---|---|
| Left-click a selectable fleet where it overlaps its planet | The fleet is available for selection even when the planet sphere overlaps the ray. |
| Right-click a fleet orbiting a revealed planet, with an own fleet selected | The click resolves to that planet as the move destination. |
| Right-click a fleet orbiting an unrevealed planet, or the unrevealed planet itself | The click offers no move target. |
| Drag an owned fleet to a different revealed planet, including a drop on a fleet orbiting it | Emit `Select` for the source fleet followed by `MoveObjectToObject` targeting the destination planet. |
| Drag to an unrevealed destination, back to the source planet, or from a foreign fleet | The drag emits no move command. |

**Verification and follow-up.** Exercise the extracted rule in hosted synthetic tests and check the command sequence and timing through a local campaign smoke recording. The headless CRC check cannot exercise the live input loop. If simulation-path files are touched, the repository's `Behaviour: none` check also applies. The tactical precedent served tier 1. Confirm that this galactic playtest case meets the same focus criterion. This slice is deliberately small: it tests whether moving galactic host rules into the library is as cheap as it was on the tactical side. If it is, the next candidates are the rest of the galactic input rules in the same function (planet selection, the wheel zoom steps, the story's planet-selection lock) and then galactic HUD assembly in `app_hud.cpp`, each taken when a specific rule would gain comparable coverage. [Testable seams decision](../DECISIONS.md#testable-seams-in-appssim-exception-to-the-current-focus)

The measurements below explain why the host is worth revisiting. Win32/Vulkan lifecycle, frame pacing and the interactive smoke driver have executable responsibilities. `AppProbe` still supports those smoke scripts.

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

## 3. `TacticalBattle` (`engine/apps/sim`)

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

**Triage #879 against a specific test.** The existing direct-battle fixture already removes the need for `SimHost` and `CampaignBattles`. Identify one battle test whose setup would become materially simpler without `GalacticSim` and show what that fixture would need to supply. The battle currently reads the galaxy in roughly 30 places and its handles refer to an object store. Use that example to weigh the simpler test against the cost of a live adapter and test implementation. [Issue #879](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues/879)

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

## Summary

| Area | Next step | Needs a decision first? |
|---|---|---|
| **Save / load** | Fix the #909 bugs test-first and record how each escaped. Pilot field-level checking on `SpawnRequest`. | The bug fixes: no (save corruption is always fixed). The pilot and #909's later phases: yes, a named exception. |
| **`App`** | Extract galactic fleet picking and drag-to-move into `alamo_game_core` with a synthetic test. | Confirm that the tier-1 harness reasoning used for the tactical side (#802–#806) covers this galactic case. |
| **`TacticalBattle`** | Triage #879 against one specific test. Count ledger rows per sub-area before proposing any extraction. | Triage and counting: no. Any extraction: yes, it is outside the "Testable seams" ticket list. |
| **`engine/ai/`** | Read-only audit of the ~25 shared methods that are not interface overrides. | The audit: no. Any consolidation: yes. |

The save work and the `App` slice can start now and run in parallel. The other two rows are investigations whose results decide whether there is refactoring work at all.
