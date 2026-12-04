# Architecture & Codebase Design Audit (2026-11-29)

Visual before/after diagrams for all 10 candidates are in [architecture-review.html](architecture-review.html).

This review uses the exact `eaw-codebase-design` vocabulary (**module**, **interface**, **implementation**, **depth**, **deep**, **shallow**, **seam**, **adapter**, **leverage**, **locality**) and respects the standing decisions in `docs/DECISIONS.md` ("AI and player orders stay separate", "Modern HUD removed", "Big-file splits are by position, with named-namespace helpers", "Build speed", "Command Center launcher", "FSR upscaling", "XeSS upscaling", "Headless and AI defaults") and `docs/SIMULATION.md` ("Determinism rules", "AI lane", "Services chain").

---

## Deepening Candidates

### 1. Extract `TacticalController` and `TickGate` from `App` — `Strong` · `in-process` · `ARCH1`

- **Files:** `engine/apps/game/app/game_app.hpp` (`App`, lines 202–1135; `app_probe.hpp` lines 86–203), `app_hud.cpp` (`build_tactical_hud`, `tactical_hover`, `reticle_orders`), `app_input.cpp` (`step_sim`, `route_commands`, `handle_hud_actions`, `battle_input`), `app_tactical_keys.cpp` (`tactical_hotkeys`, `tactical_button`, `fill_command_buttons`), `engine/ui/include/alamo/ui/tactical_hud.hpp` (`HudAction`, `TacticalHudFrame`).
- **Evidence:** `App` spans **26 `.cpp` files**, holds **325 `*_` fields** and **~407 private methods**, and implements **91 pure virtual methods** on `AppProbe` just so smoke scripts can inspect it. `TacticalHudFrame` carries **52 field lines** assembled inline in `App`; `HudAction` packs **26 `Kind` variants** plus string-matched `Button` names (`"c_button00"`, `"b_special_weapon"`, `"pb_switch"`, `"deathstar_switch"`) into one untyped struct; `App::step_sim` scatters a **10-flag tick gate** across 10 members/checks; modal picks (`reinforce_unit_`, `bombing_targeting_`, `bombard_targeting_`, `sw_weapon_`, `beacon_pick_`, `targeting_`, `sell_object_`) manually cancel each other across 6 separate sites.
- **Deepening move:** Extract a deep `in-process` `TacticalController` module (owning the single modal-pick state machine, tactical HUD feed assembly, hotkey/order/reticle dispatch, and typed `std::variant` actions) plus a `TickGate` value type. Keep `App` as a thin window/Vulkan/audio/session shell.
- **Deletion test & seam discipline:** Deleting the scattered `App` glue and string-dispatched `HudAction` bag concentrates modal cancellation, command routing, and HUD state into one module. **Two real adapters justify the seam:** live `App` and hosted synthetic CI tests exercising tactical clicks/hotkeys/reticles/picks without Vulkan or `AppProbe`.
- **ADR check:** Aligns with `ARCH1`; respects `docs/DECISIONS.md` "Modern HUD removed" (single retail HUD path, no second style abstraction).
- **Wins:** **Locality** (one modal-pick state machine, one tick-hold rule); **interface as test surface** (tactical HUD/input testable in synthetic CI without a GPU).

---

### 2. Place `BattleReadView` at the sim-to-presentation seam — `Strong` · `in-process` · `ARCH2`

- **Files:** `engine/apps/sim/include/alamo/sim/tactical_battle.hpp` (3,729 LOC, 45 `#include`s), `engine/apps/game/src/game_audio_host.cpp`, `radar_feed.cpp`, `app/game_render.cpp`, `app/app_hud.cpp`, `app/app_input.cpp`, `app/app_cinematic.cpp`.
- **Evidence:** Presentation code in `engine/apps/game/` calls **107 distinct public methods** on `TacticalBattle` (out of 380 public method names), including **45 methods in `game_audio_host.cpp`** alone. Presentation reaches past `TacticalBattle` into **12 inner modules across 103 call sites**: `combat()` (38), `movement()` (22), `abilities()` (12), `fleet_groups()` (6), `special_weapons()` (5), `weather()` (5), `hero_clashes()` (4), `captures()` (3), `space_fields()` (3), `production()` (2), `weather_data()` (2), `fog()` (1).
- **Deepening move:** Introduce a read-only `BattleReadView` module at the sim-to-presentation seam exposing the derived queries HUD, audio, radar, and battle view need (unit status, hardpoint reticle info, per-tick event spans, fog, reserve/retreat/strike readiness) while hiding `CombatSystem`/`MovementSystem`/`AbilitySystem`/`FogOfWar` headers.
- **Deletion test & seam discipline:** Deleting direct inner-module pokes concentrates presentation-facing derivation behind one narrow seam. **Four real consumers/adapters:** `TacticalController`, `GameAudioHost`, `BattleView`/`RadarFeed`, and fake `BattleReadView` in UI/audio tests.
- **ADR check:** Directly implements `ARCH2`; `Behaviour: none` (read-only seam, zero CRC impact).
- **Wins:** **Leverage** (one read interface serves 4 consumers and tests); **locality** (`ARCH4` internal refactors stop rippling into `engine/apps/game/`).

---

### 3. Collapse `engine/lua`'s 94-callback chronological host seam — `Strong` · `in-process` · *New (outside `ARCH0`–`ARCH4`)*

- **Files:** `engine/lua/include/alamo/lua/object_bridge.hpp` (536 LOC, 34 `std::function` fields), `script_gaps.hpp` (185 LOC, 21 `std::function` fields), `script_remaining.hpp` (221 LOC, 35 `std::function` fields), `fog_bridge.hpp` (102 LOC, 4 `std::function` fields); `bind_objects.cpp` (3,914 LOC), `bind_script_remaining.cpp` (1,828 LOC), `bind_script_gaps.cpp` (752 LOC); wiring across 6 sim files.
- **Evidence:** Host callbacks grew by roadmap milestone ("L1 stage 2" -> "wave 2b" -> "L1 final" -> "fog follow-up") into **94 optional `std::function` slots** across 4 structs plus two parallel per-object state maps (`ScriptObjectState` + `RemainingObjectState`) and overlapping hooks (`ObjectBridge::spawn_unit` vs `TacticalScriptHooks::spawn`). The seam is so wide and fragile that `bindings.hpp` generates `bridge_hooks.inc` (**87 rows**) solely to audit which callbacks hosts forgot to wire (`unwired_full_binding_hooks`).
- **Deepening move:** Replace the 4 milestone callback bags with one domain-grouped narrow host interface (lifecycle/world queries, combat/abilities, fog/environment, with sensible defaults) and a single per-object script state map.
- **Deletion test & seam discipline:** **Real seam (4 adapters):** battle host, galactic story host, AI-lane snapshot host, and unit-test fakes — but currently shallow as 94 nullable lambdas. Collapsing it eliminates silent-unset bugs and duplicate spawn paths.
- **ADR/contract check:** Keep `gen_bindings.py` binding-effect ledger (`docs/MODS.md` "Binding effect ledger") and AI-lane snapshot/write separation (`docs/SIMULATION.md` "AI lane boundary rules") aligned.
- **Wins:** **Locality** (one place to add/audit a sim-to-Lua hook, one state map); **leverage** (compiler-checked adapter coverage instead of 40–90 hand-assigned lambdas); **interface as test surface** (single fake adapter in tests).

---

### 4. Unify battle script-hook wiring & narrow `BattleAi` access — `Strong` · `in-process` · `ARCH3`

- **Files:** `engine/apps/sim/src/battle_object_bridge.cpp`, `campaign_battles.cpp` (`story_bridge_begin`, `story_fog_begin`, `l1_hooks`), `battle_ai.cpp` (3,596 LOC: `BattleAi::BattleAi`, `wrap_lane_hooks`), `tactical_battle.hpp` (`friend class BattleAi`).
- **Evidence:** `make_object_bridge` factors only 7 lifecycle lambdas. `CampaignBattles` spends **378 LOC** wiring `ObjectBridge`/`TacticalScriptHooks`/`RemainingScriptHooks`/`FogScriptHooks`, and `BattleAi::BattleAi` re-wires the same hooks (255 LOC) and wraps them a third time in `wrap_lane_hooks` for the AI lane — causing repeated back-port drift (`Face_Immediate`, `FogOfWar.*`, `spawn_ability_target`). Separately, `friend class BattleAi` lets `battle_ai.cpp` touch **108 distinct `b_->member` symbols**, including **31 direct private fields** of `TacticalBattle`.
- **Deepening move:** Expand `battle_object_bridge` into one deep `BattleScriptAdapter` module binding all live battle hooks once, with an internal AI-lane wrapping adapter; replace `friend class BattleAi`'s 31 private-field accesses with an explicit `BattleAiAccess` interface.
- **Deletion test & seam discipline:** Deleting duplicate wiring eliminates story-vs-AI hook drift. **Two real adapters:** critical-lane story/object VMs vs AI-lane snapshot/batch VMs.
- **ADR check:** Implements `ARCH3`; honors `docs/DECISIONS.md` "AI and player orders stay separate" (keeps `TacticalBattle::ai_order` untouched) and `docs/SIMULATION.md` AI-lane `lane_live_read == 0`.
- **Wins:** **Locality** (new Lua battle hook wired once); **leverage** (removes `friend class BattleAi` coupling to `TacticalBattle`'s 271 fields).

---

### 5. Unify unit teardown & standalone battle construction in `TacticalBattle` — `Strong` · `local-substitutable` · `ARCH4`

- **Files:** `tactical_battle.hpp` (380 public, ~501 private methods; `friend struct TacticalBattleTestAccess`), `tactical_battle_ledger.hpp` (271 data members: 127 SAVED, 70 REBUILT, 74 DERIVED), `tactical_battle_part2.cpp`, `part3.cpp`, `bt.cpp`, `oi_abilities.cpp`, `hangar.cpp` (35 `hg_*` methods, 1,327 LOC), `tests/tactical_battle_test_access.hpp` (27 friend helpers), `tests/battle_test_fixture.hpp` (1,404 LOC).
- **Evidence:** Unit teardown is duplicated across **4 divergent paths** (`process_death`, `bt_kill_silently`, `complete_retreat`, `unit_gone`) calling 14 `movement_->remove*` and 9 `abilities_->remove` sites in slightly different subsets (`bt_kill_silently` omits `damage_tracking_.disable` and `bt_removals_`; `complete_retreat` omits `s4_hover_death`). Testing `TacticalBattle` requires writing XML to `%TEMP%`, booting `SimHost` + 3-planet `GalacticSim` + `CampaignBattles`, and poking internals through **27 friend helpers** plus **3 `test_*` methods**. `state_io` and `hash` (208 LOC) walk overlapping subsets of the 127 saved members in two hand-kept lists.
- **Deepening move:** (a) Collapse all unit departures into one internal `detach_unit(mode, unit, DetachReason)`; (b) add a direct in-memory battle constructor/harness taking `BattleCatalog` + `TacticalMode` + `MapData` + unit list without `GalacticSim`/`CampaignBattles`, retiring `TacticalBattleTestAccess` bypasses; (c) isolate the 35-method `hg_*` hangar/production glue into an owned internal module.
- **Deletion test & seam discipline:** Deleting 4 parallel teardown paths concentrates removal invariants in one place; deleting campaign-boot boilerplate restores `TacticalBattle`'s own interface as the test surface.
- **ADR check:** Directly implements `ARCH4` (and `ARCH0` hash/save alignment); verify `Behaviour: none` against `ServiceGraph` write/reverse checks and battle goldens.
- **Wins:** **Locality** (one unit-teardown truth); **interface as test surface** (build a battle in a test without a campaign).

---

### 6. Consolidate shared `AiPlanRuntime` & retire `GalacticAiWorld` test backdoors — `Strong` · `in-process` · *New (outside `ARCH0`–`ARCH4`)*

- **Files:** `engine/ai/tactical/src/tactical_ai.cpp` (5,436 LOC), `tactical_ai_records.hpp`, `tactical_save.cpp` vs `engine/ai/src/galactic_ai.cpp` (3,225 LOC), `galactic_ai_impl.hpp` (808 LOC), `galactic_ai_save.cpp` (1,090 LOC); `engine/ai/include/alamo/ai/galactic_ai.hpp` (lines 223–284).
- **Evidence:** `TacticalAiWorld::Impl` (96 overrides) and `GalacticAiWorld::Impl` (74 overrides) independently re-implement the same plan/task-force/blocking-status/VM-pool/desire-bonus/save-relink machinery (`PlanInstance`, `StatusRec`, `TaskForceRec`/`TfRec`, `PendingBonus`, `AiScriptHost`, `GoalModeHooks`, `ContextModeServices`). Meanwhile `GalacticAiWorld` exposes **15+ public `tests / diagnostics` backdoors** (`solve_potential_plan`, `potential_plan_cost`, `planet_queue_slot_list`, `set_free_store_owner`, `take_selection_units`, etc.), letting tests reach past the interface into `Impl`.
- **Deepening move:** Extract an internal deep `AiPlanRuntime` module shared by both AI worlds; retire `GalacticAiWorld` internal-mutation test backdoors in favor of scenario tests through `update_player`. Keep `TacticalAiHost` + `BattleFacts` (real 2-adapter seam).
- **Deletion test & seam discipline:** Deleting `AiPlanRuntime` would re-duplicate ~1.5–2k LOC of identical plan-lifecycle logic into both worlds.
- **ADR check:** Respects `docs/DECISIONS.md` "Headless and AI defaults", "Performance goal", and "AI and player orders stay separate" — keep RNG draw order, AI lane, and CRC/save layouts bit-identical.
- **Wins:** **Locality** (plan/VM-relink/reservation bugs fixed once); **leverage** (~1.5–2k LOC deduplicated); **interface as test surface**.

---

### 7. Decompose `GalacticSim`'s 317-method monolithic interface — `Strong` · `in-process` · *New (outside `ARCH0`–`ARCH4`)*

- **Files:** `engine/galactic/include/alamo/galactic/campaign.hpp` (1,744 LOC: 934 public lines, ~317 public methods across 14 unrelated sections), implemented across **14 `.cpp` files** (`campaign.cpp` 2,411 LOC, `special_systems.cpp` 1,578 LOC, `strategic.cpp`, `galab_abilities.cpp`, `ai_hooks.cpp`, `reveal.cpp`, `visibility.cpp`, `story_ops.cpp`, `victory.cpp`, `fleet_slots.cpp`, `object_names.cpp`, `galactic_save.cpp`, `conflicts.cpp`).
- **Evidence:** Every galactic feature (reveal, visibility masks, corruption, FoC special systems, hero abilities, diplomacy, AI hooks, story operations, victory monitoring) was bolted directly onto `GalacticSim`'s public interface over one shared private member bag.
- **Deepening move:** Split `GalacticSim` internally into cohesive domain sub-modules (Visibility/Reveal, Corruption/SpecialSystems, Economy/Production, FleetGraph) with focused read/command interfaces while keeping `galactic.state` v7 save and CRC layouts unchanged.
- **Deletion test & seam discipline:** Concentrates each galactic invariant with its own state instead of scattering 14 `.cpp` files over one member bag.
- **ADR check:** Respects `docs/SIMULATION.md` (determinism, CRC sections) and `docs/DECISIONS.md` "Fleet and ship names".
- **Wins:** **Locality** (each galactic rule owns its state); **leverage** (narrower interfaces for HUD, AI, story); **interface as test surface** (test corruption/reveal/victory without full campaign setup).

---

### 8. Introduce one `UpscalerPass` seam for FSR and XeSS — `Worth exploring` · `mock` · *New (outside `ARCH0`–`ARCH4`)*

- **Files:** `engine/render/src/fsr.hpp` / `fsr.cpp` (275 LOC), `xess.hpp` / `xess.cpp` (340 LOC), `taa.hpp` / `taa.cpp` (772 LOC), `renderer_graph.cpp` (lines 652–695, 1114–1199), `renderer_core.hpp`.
- **Evidence:** `FsrPass` and `XessPass` are **two real adapters** doing the exact same job (runtime DLL load from exe dir, `R16G16B16A16_SFLOAT` storage target, `ThirdPartyValidation` guard, fallback to TAA, jitter/motion/depth inputs), yet have **no shared interface**. `renderer_graph.cpp` branches `if (xess_on) ... else if (fsr_on)` in 4 places, and `TaaPass` exposes FSR-named methods (`fsr_inputs()`, `fsr_motion()`, `fsr_depth()`, `fsr_jitter_x()`) consumed by XeSS.
- **Deepening move:** Define one internal `UpscalerPass` interface behind a single seam with `FsrAdapter`, `XessAdapter`, and a test stub adapter; rename `TaaPass` export to `temporal_inputs()`.
- **Deletion test & seam discipline:** Textbook "two adapters = real seam" case.
- **ADR check:** Respects `docs/DECISIONS.md` "FSR upscaling" and "XeSS upscaling".
- **Wins:** **Locality** (one resize/dispatch/fallback path); clean seam for future upscalers; low-risk refactor (~600 LOC).

---

### 9. Unify `SimSessionAssembly` and centralize `PortExtension` subtypes — `Worth exploring` · `local-substitutable` · `ARCH0` & `ARCH3`

- **Files:** `engine/apps/game/src/game_session.cpp`, `engine/apps/headless/{ai,battle,save,skirmish}_run.cpp`; 9 headers/cpps defining 13 `PortExtension` two-byte tags (`0x4144`..`0x5441`).
- **Evidence:** **5 call sites** repeat the exact 8-step simulation assembly sequence (`GameDatabase` -> `ObjectTypeDatabase` -> `GameObjectTypes` -> `GalacticRules` -> `ConflictRules` -> `BattleCatalog` -> `SimHost` + `SimAnimation` + `load_tactical_systems` + `map_candidate_source` + `CampaignBattles` + `GalacticAiWorld` + `StorySession`), causing game-vs-headless drift. Thirteen `PortExtension` wire tags live in 9 unrelated files with no compile-time collision check.
- **Deepening move:** Extract a deep `SimSessionAssembly` module in `engine/apps/sim` parameterized by explicit policy flags (`scoring`, `object_scripts`, `animation`, `tactical_ai`, `ai_lane`, `map_loader`), and centralize all `PortExtension` subtypes into one checked registry in `engine/commands`.
- **ADR check:** Aligns with `ARCH0` ("port subtypes") and `ARCH3` ("session assembly"); respects `docs/DECISIONS.md` "Headless and AI defaults" by keeping `scoring` and `object_scripts` explicit assembly options.
- **Wins:** **Leverage** (one assembly path for game, headless, tests); **locality** (new sim subsystem wired once instead of 5 times; zero silent wire-tag collision risk).

---

### 10. Narrow Command Center page context & extract shared Rust VFS — `Worth exploring` · `local-substitutable` · *New (outside `ARCH0`–`ARCH4`)*

- **Files:** `launcher/src/app.rs` (1,803 LOC, `pub struct App` with 35 fields), `launcher/src/pages/{mods,units,profiles,campaign_map,graphics}.rs`, `launcher/src/unitdb.rs` (1,305 LOC, private `struct Vfs` at line 101), `conflicts.rs`, `galaxy.rs`.
- **Evidence:** All 7 pages expose `pub fn show(app: &mut App, ui: &mut Ui)`, allowing unrestricted cross-page mutation across `cfg`, `mods`, `runner`, and peer UI states. Meanwhile `unitdb.rs` embeds a private `struct Vfs` re-implementing MEG/XML priority resolution.
- **Deepening move:** Give each page its own state plus a read-only `AppContext` returning typed `Vec<AppAction>`, and promote the Rust MEG/XML resolver into `launcher/src/vfs.rs` shared by `unitdb`, `conflicts`, and `galaxy`.
- **ADR check:** Respects `docs/DECISIONS.md` "Command Center launcher" (never links C++ `engine/`, no Valve code).
- **Wins:** **Locality** (pages stop mutating global `App` state behind each other's backs; one Rust VFS matching `docs/MODS.md`); **interface as test surface** (testable without constructing `eframe::App`).

---

## Secondary Observations & Positive Benchmarks

- **Secondary candidate (`engine/tactical`):** `CombatSystem` (~228 public methods), `MovementSystem` (~159), and `AbilitySystem` (~138) present ~525 public methods to `TacticalBattle`, and `BattleHooks` (`engine/apps/sim/src/tactical_battle_internal.hpp`, line 104) is a 32-override shallow forwarding adapter over `AbilitySystem` that fails the deletion test if `AbilitySystem` emits structured anim/combat events directly. Per `docs/DECISIONS.md` "Build speed", do **not** pursue header diets for compile speed — focus only on narrowing runtime seams.
- **Well-designed deep modules (benchmarks to emulate):**
  1. **`engine/vfs`** (`vfs.hpp` 235 LOC, `vfs.cpp` 754 LOC) — hides `MODPATH=`/`STEAMMOD=` precedence, `MegaFiles.xml`, patch MEGs, `FALLBACKPATH=`, layer provenance, and thread-safe archive reads behind `FileProvider` + `resolve`/`layers`.
  2. **`engine/shaderxlat`** (`translate.hpp` 148 LOC; ~3,150 LOC implementation) — pure `in-process` D3D9 SM1–3 bytecode decoding, semantic matching, and deterministic SM6 HLSL emission behind one `translate()` call.
  3. **`engine/data` & `engine/objects`** (`game_database.hpp` 249 LOC, `object_store.hpp` 385 LOC) — clean SoA generational `ObjectHandle` storage and `SharedGameConstants` (one XML read feeding AI, combat, movement, fog, audio).

---

## Top Recommendation

Start with **Candidate #1 (`TacticalController` + `TickGate`)** and **Candidate #2 (`BattleReadView`)** in tandem (matching `ARCH1` -> `ARCH2`), then tackle **Candidate #3 (`engine/lua` 94-callback host seam)** as the highest-leverage deepening opportunity outside the existing `ARCH0`–`ARCH4` roadmap.
