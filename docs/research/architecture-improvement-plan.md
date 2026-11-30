# Architecture improvement plan

Whole-codebase architecture audit, 2026-11-28. Planning only: nothing in this document has been changed in the code,
the decisions, the tracker or the glossary.

- **Audited tree:** `origin/main` at `de5f783e` ("Remove the Modern HUD (#792)", 2026-11-28), read in a detached
  worktree. The checkout this file sits in was at `5b24dc3c` (2026-11-22), 322 commits behind, so every `path:line`
  below refers to `de5f783e`, not to the files beside this one.
- **Method:** churn, co-change, module graph, size and test inventory gathered first; seven slice audits run in
  parallel with fresh contexts; the claims this plan relies on were then re-checked by hand against the code (marked
  **[verified]**). Claims taken from a slice audit without a second look are marked **[audit]**.
- **Baseline:** `landing` on `main` at `de5f783e` is green, about 21 minutes on the hosted runner. `dev.cmd check` was
  not run locally: the local tree is stale, so its result would describe a different commit.
- **Limits of the evidence:** the repository was imported on 2026-11-21, so "three months of history" is 8 days and
  377 commits (three bulk import commits excluded). Churn ranks are real but short. The removed Modern HUD accounts
  for about 50 of the `engine/ui` file touches; those are discounted below.
- **Vocabulary:** module, interface, depth, seam, adapter, leverage, locality and the deletion test, as
  `/eaw-codebase-design` defines them. "Services" is used only in this codebase's own sense (tick steps).
- **Companion report:** the visual version with before/after diagrams is
  `C:\Users\Gabriel\AppData\Local\Temp\architecture-review-20261128.html`.

## Summary

**Overall state.** The lower half of the engine is in good shape. Dependencies point one way (`core` → `data` /
`objects` / `commands` → `galactic` / `tactical/*` → `lua` → `ai` → `apps/sim` → `apps/game`); the only two include
cycles are not real at target level; most foundation modules are deep and tested through their interfaces (`jobs`,
`vfs::ModEnvironment`, `CrcRegistry`, `ServiceGraph`, `shaderxlat`, `materials`, `tools/dev.py`, the test-suite
classifier). The friction is concentrated at the top, in three places that are also the three hottest: the game host
class `App`, `sim::TacticalBattle`, and the hand-kept lists that tie saved state, hashed state and script hooks
together.

**The three biggest structural risks**

1. **`Behaviour: none` cannot be checked.** Nine build files say a scenario's CRC is compared "across commits" by
   `tools/goldens/scenarios.json` and `behaviour_check.py`. Neither file exists, no CRC log is stored, nightly runs
   only `analyze` and `asan`, and `landing` checks only that the line is present. Every sim refactor today is verified
   for self-consistency (worker counts, save round trips), never against the commit before it. **[verified]**
2. **The hottest code runs in no hosted check.** `App` (`engine/apps/game/app/`, 19.5k lines, about 340 member
   functions over about 300 members in 16 files) is compiled only into `alamo_game.exe`. The tests that execute it are
   the `alamo_game_smoke_*` runs, which need retail data and a GPU. It holds real rules: when the sim ticks, the
   retreat rules, which unit speaks, the whole tactical HUD feed, every modal world pick. `game_app.hpp` has 43
   commits in 8 days. **[verified]**
3. **`TacticalBattle` is one module for every battle rule that is not movement, combat or abilities, and its hash
   coverage is unchecked.** About 377 public and 519 private member functions over 267 data members, four friends, a
   31-function test back door, one construction site in the whole engine. 40 of its 103 saved state members are named
   in none of its ten hash functions, and no file says which of those are deliberate. `tactical_battle.hpp` is the
   hottest file in the repository (59 commits). **[verified]**

**The three highest-leverage moves**

1. **Restore the behaviour check** (roadmap 0.1). Small, harness-only, and it is what makes every later sim step
   provable.
2. **Move the tactical HUD path out of `App` into the testable library**: the feed fill, the action handling and the
   world picks (roadmap 1.1 to 1.3). This is where change lands most often (`apps/game` and `ui` change together in 59
   commits), and the `ui` half is already a good seam with frame-in / actions-out tests.
3. **Give a battle a read view** that the HUD feed, the audio host and the render snapshot use instead of
   `combat()` / `movement()` / `abilities()` (roadmap 2.1 to 2.3). It removes about 214 call sites' dependence on
   roughly 530 subsystem functions and is const-only, so it is golden-neutral.

## Current architecture

Solid arrows are link dependencies (transitive ones omitted). Red arrows are the problem edges; the notes under the
graph say why. Boxes with a red outline are the modules the findings are about.

```mermaid
flowchart TD
  subgraph hosts[Hosts]
    APP["alamo_game.exe: App<br/>19.5k lines, exe-only"]:::hot
    GCORE["alamo_game_core<br/>GameSession, hud_feeds, GameAudioHost"]
    HEAD["alamo_headless<br/>4 runners assemble sessions"]:::hot
  end
  subgraph present[Presentation]
    UI["ui: ui, ui_hud, ui_draw"]
    RSIM["render_sim, render_galactic"]
    REND["render"]
    RHI["rhi"]
    MAT["materials + shaderxlat"]
    AUD["audio"]
    VID["video"]
  end
  subgraph session[Simulation session]
    SIM["apps/sim: SimHost, CampaignBattles,<br/>StorySession"]
    TB["TacticalBattle<br/>377 public fns, 267 members"]:::hot
    BAI["BattleAi"]
  end
  subgraph rules[Simulation rules]
    AI["ai: galactic + tactical"]
    LUA["lua bindings<br/>87 nullable hooks"]:::hot
    TAC["tactical/*: movement, combat,<br/>abilities, hangar, garrison, fog"]
    GAL["galactic: GalacticSim"]
    OBJ["objects"]
    CMD["commands"]
    ANIM["anim"]
    TER["terrain"]
  end
  subgraph base[Foundation]
    CORE["core"]
    JOBS["jobs"]
    DATA["data"]
    VFS["vfs"]
    ASSETS["assets"]
  end

  APP --> GCORE
  APP --> UI
  APP --> RSIM
  GCORE --> SIM
  GCORE --> AUD
  GCORE --> UI
  HEAD --> SIM
  UI --> CMD
  RSIM --> REND
  REND --> RHI
  REND --> MAT
  SIM --> TB
  SIM --> BAI
  BAI --> AI
  TB --> TAC
  SIM --> LUA
  AI --> LUA
  LUA --> TAC
  LUA --> GAL
  AI --> GAL
  GAL --> OBJ
  GAL --> CMD
  TAC --> OBJ
  TAC --> TER
  ANIM --> OBJ
  OBJ --> DATA
  DATA --> CORE
  CMD --> CORE
  JOBS --> CORE
  VFS --> CORE
  ASSETS --> CORE

  APP -. "P1: 214 calls through combat() / movement() / abilities()" .-> TB
  HEAD -. "P2: links game_core (UI + audio) for one bench" .-> GCORE
  RSIM -. "P3: links the whole session; test stand-ins in production libs" .-> SIM
  AUD -. "P4: PUBLIC link to all of lua for one std-only header" .-> LUA
  BAI -. "P5: friend; 228 private-member sites" .-> TB
  UI -. "P6: reads AbilitySystem directly" .-> TAC
  LUA -. "P7: hooks wired twice, drifted (story VMs vs AI VMs)" .-> SIM
  TB -. "P8: speaks galactic request types" .-> GAL

  classDef hot stroke:#dc2626,stroke-width:3px;
  linkStyle 31,32,33,34,35,36,37,38 stroke:#dc2626,stroke-width:2px;
```

| Edge | Where | Why it is a problem |
|---|---|---|
| P1 | `engine/apps/game/app/*.cpp`: 74 distinct `TacticalBattle` methods at 214 sites; `b->combat()` 33, `b->movement()` 13 **[audit]** | `TacticalBattle` hides nothing about its systems from the host, so a `CombatSystem` accessor change breaks HUD or audio with no failing synthetic test |
| P2 | `engine/apps/CMakeLists.txt:783-785`; `engine/apps/headless/bench_game.cpp` | A headless tool links UI and audio; the two hosts build sessions that cannot load each other's saves (`engine/apps/game/CMakeLists.txt:485-490`) |
| P3 | `engine/render/CMakeLists.txt:373`, `engine/render/galactic/CMakeLists.txt:21`; `render::SimSession`, `GalacticSession`, `SimAnimDriver` | Three drivers that only tools and tests use are sources of libraries the game links; `GalacticSession` is the sole cause of the `render → commands` edge **[audit]** |
| P4 | `engine/audio/CMakeLists.txt:58-62`; `engine/audio/include/alamo/audio/lua_audio.hpp:25` | `alamo_audio` publicly links `alamo_lua` (and through it ai, galactic, tactical) to include `lua/presentation.hpp`, which includes only std headers. One production caller: `game_audio_host.cpp:1776` **[verified link; audit for the caller]** |
| P5 | `engine/apps/sim/include/alamo/sim/tactical_battle.hpp:2085`; `battle_ai.cpp` | 228 uses of 31 private data members (`space_` 31, `movement_` 26, `galaxy_` 21, `frame_` 19, `combat_` 18) **[verified]** |
| P6 | `engine/ui/src/hud_abilities.cpp:9`; `alamo_ui_hud` links `alamo_tactical_abilities` | The one place `ui` reads sim state itself instead of through the HUD frame |
| P7 | `engine/apps/sim/src/battle_ai.cpp:304-557` (57 hooks), `campaign_battles.cpp:1601-1831, 2249-2322` (69 hooks) | 56 hooks wired twice; 11 wired for story VMs only (see finding F7) |
| P8 | `engine/apps/sim/include/alamo/sim/tactical_battle.hpp:76` includes `galactic/conflicts.hpp` | Why a battle cannot be constructed in a test without a `GalacticSim` and `CampaignBattles` |

Not problems, although the include scan flags them: `ai ↔ lua` (targets are staged: `alamo_ai` ← `alamo_lua` ←
`alamo_ai_lua`; the reverse edge is the perception evaluator and a one-method path query) and `render ↔ ui` (the only
`render → ui` includes are in the `alamo_render_app` executable).

### Evidence base

| Measure | Result |
|---|---|
| Size | 520k lines under `engine/` (tests about 190k). `apps` 148k (sim 83k, game 57k), `tactical` 108k (movement 49k), `ai` 52k, `render` 51k, `ui` 47k, `lua` 34k, `galactic` 30k |
| Churn by subsystem (file touches) | `apps/game` 474, `apps/sim` 454, `ui` 404 (about 50 dead Modern HUD), `galactic` 115, `tactical/movement` 96, `render` 57, `objects` 57 (35 the generated tag ledger) |
| Hottest files (commits) | `tactical_battle.hpp` 59, `game_app.hpp` 43, `app_input.cpp` 38, `tag_ledger.inc` 35, `tactical_hud.hpp` 30, `app_hud.cpp` 30, `tactical_hud.cpp` 27, `app_session.cpp` 24, `tactical_battle_part3.cpp` 24, `game_audio_host.cpp` 22 |
| Subsystems changing together | `apps/game`+`ui` 59 commits, `apps/game`+`apps/sim` 27, `apps/sim`+`ui` 17, `apps/game`+`audio` 14, `apps/sim`+`tactical/abilities` 11 |
| Commit spread | 124 commits touch one subsystem, 100 two, 35 three, 19 four or more |
| Tests | 226 required synthetic entries, 101 non-synthetic rules, quarantine empty. `alamo_game_smoke_*` and `alamo_game_bench_*` are `retail+vulkan` (`tests/test_suites.txt:139-140`) |

## Findings

Ranked by leverage × how hot the area is. Each gives the evidence, the deletion test and the test gap.

### F1. No check compares a simulation run with the commit before it — Strong

- **Evidence [verified].** `engine/core/CMakeLists.txt:56`, `engine/apps/CMakeLists.txt:242, 297, 348, 714, 752`,
  `engine/apps/game/CMakeLists.txt:382`, `engine/galactic/CMakeLists.txt:60`, `engine/ai/tactical/CMakeLists.txt:83`
  all cite `tools/goldens/scenarios.json`. `tools/goldens/` holds only `bench_scenarios.py`, `convert_goldens.py` and
  `mod_golden.py`; `mod_golden.py:4-6` says the diff is done by `tools/goldens/behaviour_check.py`, which exists only
  as a link to the old repository (`docs/LEGACY_DOCS.md:244`). `git ls-files` has no `.crc` file; `tests/goldens/` is
  four mod run specs. `.github/workflows/nightly.yml` runs `analyze` and `asan` only. `tools/landing_gate.py:88-112`
  checks that a `Behaviour:` line exists, not that it is true.
- **Deletion test.** The cross-commit comparison is already deleted. What is left (worker-count checks, save round
  trips, `check_worker_counts`) passes any change that moves every CRC consistently.
- **Churn / heat.** The tooling is cold; the code it should protect is the hottest in the repository (`apps/sim` 454
  touches, all inside `tests/simulation_paths.txt`).
- **Test gap.** The CRC log format is unit-tested. No ctest, landing or nightly entry compares a sim CRC log with a
  stored one or with the parent's.
- **Consequence for this plan.** Every "golden-neutral" claim below is unprovable until roadmap 0.1 lands.

### F2. The game host `App` is one module that no test can link — Strong

- **Evidence [verified].** `engine/apps/game/app/game_app.hpp:202`: `class App final : public AppProbe`, public
  interface the constructor and `run()`. `App::` members are defined in 16 files (`app_screens` 45, `app_input` 34,
  `app_session` 29, `app_hud` 25, `app_cinematic` 25, ...). `engine/apps/game/CMakeLists.txt:322-325` compiles all of
  `app/` into the executable only; three small files (1,292 of 19,546 lines) also reach a test.
- **Rules that live only there [audit, spot-checked].** `App::step_sim` (`app_input.cpp:448-484`, eight or more hold
  flags), `route_commands` (`:645-694`, retreat cancel / refuse / confirm), `respond` (`:495-620`, which unit speaks),
  `build_tactical_hud` (`app_hud.cpp:964-1385`), `battle_input` (`app_input.cpp:1177-1580`), `galactic_screens`
  (`app_screens.cpp:814-902`, including the campaign-start holocron rule of "Camera and controls").
- **Deletion test.** Delete any one `app_*.cpp` and nothing localises: the files are positions in one module, not
  modules. The two seams cut so far are shallow: `AppProbe` is 92 virtuals with one adapter
  (`app/app_probe.hpp`), `ScreenFlow` is a table with one conditional rule.
- **Churn.** `game_app.hpp` 43 (co-changes with `app_input` 21, `app_session` 18, `app_hud` 17, `app_screens` 13),
  `app_input.cpp` 38, `app_hud.cpp` 30, `app_session.cpp` 24.
- **Test gap.** Only `alamo_game_smoke_*` (retail + GPU, recorded local run, up to 1800 s each).
- **Sim risk.** None for the sim; the smoke recordings pin which commands are submitted and when.

### F3. One tactical HUD feature edits 16 to 21 files, because the feed is a wide struct and the click path is split — Strong

- **Evidence [verified for the structure; audit for the per-feature file counts].**
  - Feed: `TacticalHudFrame` has about 57 fields (`engine/ui/include/alamo/ui/tactical_hud.hpp:397-491`), filled field
    by field from about 30 `TacticalBattle` queries in `App::build_tactical_hud`.
  - Click path: `HudAction` has 26 kinds sharing 13 untyped fields (`tactical_hud.hpp:174-239`); the fallback kind
    `Button` carries a component name that the host string-compares (`app_input.cpp:864-931`,
    `app_tactical_keys.cpp:277-315`). Commands are built in `ui` for some widgets and in `App` for others; the fleet
    group family alone has four builders (`ui/src/hotkeys.cpp:464-470`, `tactical_hud.cpp:477-481`,
    `app_frame.cpp:505-510`, `app_input.cpp:1920-1935`).
  - Picks: six modal world picks, five of them as `App` flags (`reinforce_unit_`, `beacon_pick_`,
    `bombing_targeting_`, `bombard_targeting_`, `sw_weapon_`: 78 uses in 7 files), with "one pick at a time" enforced
    by hand in at least five places.
  - Feature traces: Death Star switch #718 touched 18 files, reinforcement group pick #645 17, #717 21.
  - Two things found on the way: `HudAction::Kind::RadarPing` is emitted (`ui/src/tactical_hud.cpp:454`) and asserted
    in tests but has no consumer in the host; `fleet_lock_event` (`tactical_hud.hpp:98`) has no caller.
- **Deletion test.** The per-widget feed structs (`HudTswSwitch`, `HudBombardSwitch`, ...) and the `hud_feeds`
  functions that take already-digested booleans (`tsw_switch`, `bombard_switch`, `bombing_run_button`) fail: inline
  them and no complexity appears elsewhere. They were extracted for tests while the deciding logic, which sim query
  feeds which argument, stayed in the untested caller. The `ui` side passes: `TacticalHud::build` /
  `update_input` is a real seam, tested with hand-made frames and no sim.
- **Churn.** `apps/game`+`ui` 59 commits; `app_hud.cpp` with `tactical_hud.hpp` 15; `tactical_battle.hpp` with
  `tactical_hud.hpp` 9.
- **Test gap.** Draw and hit-test are covered (`alamo_ui_hud_tests`); fill, action handling and picks are exe-only.

### F4. `TacticalBattle`: interface as wide as the implementation, tests through a back door — Strong finding, tier-3 remedy

- **Evidence [verified unless noted].** One class at `tactical_battle.hpp:519-3681`; 267 data members (ledger rows);
  friends `BattleHooks`, `BattleAi`, `TacticalBattleTestAccess`, `BattleClashHost` (`:2084-2086`, `:3108`);
  `tests/tactical_battle_test_access.hpp` has 31 static functions used from 14 test files; the only
  `make_unique<TacticalBattle>` is `campaign_battles.cpp:813`, so every battle test builds `SimHost` + `GalacticSim` +
  `CampaignBattles`. 20+ accessors hand out whole subsystems (`movement()` `:1908`, `combat()` `:1920`, `abilities()`
  `:1927`, ...). In the services graph 55 of 68 `g.add` calls declare `kAll, kAll`
  (`tactical_battle_services.cpp`). Sub-areas exist only as method-name prefixes from work-stage names (`bt_` 44,
  `hg_` 36, `s4_` 30, `l1_` 28) **[audit]**.
- **A concept without a home: a unit leaving the battle [verified sites; audit for the table].** Six `alive = false`
  sites (`tactical_battle_part3.cpp:889`, `_bt.cpp:427, 2431`, `_garrison.cpp:568`, `_l1.cpp:677`, `_pads.cpp:257`)
  plus retreat, each hand-listing a different subset of the hangar, abilities, hover, movement and damage-tracking
  removals. Nothing records which differences are retail parity and which are drift.
- **Glue as large as the module [audit].** Hangar: module 1,305 lines, `tactical_battle_hangar.cpp` 1,381 lines and
  35 private methods; churn 10 on the glue against 2 on the module. Same shape for garrison and fog.
- **Deletion test.** `TacticalBattle` as a whole passes. No prefix group can be imagined deleted on its own because
  none has an interface. The test-access header passes in the wrong way: delete it and about 180 assertions lose
  their only entry, which means it is carrying the real test surface.
- **Churn.** 59 commits; co-changes with `tactical_battle_part3.cpp` 22, the ledger 20, `test_battles.cpp` 12,
  `app_hud.cpp` 11, the test-access header 9. `kBattleStateVersion` is 30.
- **Sim risk.** Hashed and saved state throughout. Needs F1 fixed first.

### F5. Saved and hashed state are kept in step by hand, and `TacticalBattle`'s hash coverage is not checked at all — Strong (first step), Worth exploring (the rest)

- **Evidence [verified].** A script over the ledger and the ten `TacticalBattle::*hash*` bodies finds 103
  `SAVED(.., state)` members of which 40 are named in no hash function, among them `team_attacks_`, `arrivals_`,
  `sabers_`, `vm_records_`, `vm_tracked_`, `bt_attrition_ids_`, `consumed_`, `bt_shields_`, `hg_orphans_`,
  `hg_upgrades_`. (A name match: a member hashed through a helper that takes it by another name would be missed.)
  The other ledgers classify members as hashed or unhashed and `tools/lint/check_battle_ledger.py` checks it; the
  `TacticalBattle` ledger "keeps its own rules" with only `state` / `part` / `chunk`.
- **Why it matters.** `save_file.hpp:4-14` states the contract in prose: a save covers at least what the hash covers.
  The converse, state that is saved and steers the sim but is not hashed, is how a divergence hides from every
  determinism check. Some of the 40 are surely deliberate (`stats_`, fog render flags); nothing says which.
- **The wider spread [audit].** Three codecs for "walk the fields" (`apps/sim/src/save_io.hpp`, `ai/src/ai_save_io.hpp`,
  and hand-written `write` / `read` / `hash_*` triples in combat, movement, abilities and galactic), held together by
  11 ledger headers (754 rows) and an 800-line regex lint that states its own hole: record fields are not covered.
  Where one field list serves writer, reader and hasher (`galactic_records.hpp`, the AI records) the audits found no
  friction.
- **Deletion test.** The ledger lint passes as a check and fails as a module: it guards a spread without reducing it.

### F6. A port command has no owner: 13 subtype constants in six subsystems, four apply sites — Worth exploring

- **Evidence [verified constants; audit for the dispatch chain].** Event 63 subtypes are defined in `commands`
  (`command.hpp:188` RN, `event_types.hpp:116` FC, `fleet_group.hpp:26` FG), `ui` (`orders.hpp:65` PA), `apps/game`
  (`game_session.hpp:68, 75, 81` BC / TA / AD, `story_ui.hpp:54` SU), `apps/sim` (`story_session.hpp:211` SE,
  `battle_ai.cpp:1228, 2547` AG / AH), `lua` (`object_bridge.hpp:81` a 256-wide range from 0x4C00, `:145` AW) and
  `apps/headless`. No registry, no distinctness test. Apply is a four-step fall-through in `SimHost::handle`
  (`sim_host.cpp:859-885`) ending in `GameSession::port_event` (`game_session.cpp:1058-1154`). The pause command's
  wire form lives in `ui` and its apply is compiled only with the UI (`game_session.cpp:1145-1153`).
- **Related gap [verified].** `GameSession::port_event`, `apply_ai_difficulty` (`game_session.cpp:728`) and
  `route_battle_order` (`engine/apps/game/src/battle_orders.cpp`) change sim state at the command phase from files
  outside `tests/simulation_paths.txt`, so a pull request changing them needs no `Behaviour:` line. `engine/anim` is
  hashed (`sim_anim.cpp:70`) and is also missing from that list.
- **Deletion test.** `port_event` passes as a dispatcher. The scattered subtype headers fail: delete them into one
  table and nothing is lost.
- **Churn.** Moderate (`game_session.cpp` 7, `test_game_session.cpp` 15, `commands/fleet_group.*` 4).

### F7. What a script can see in a battle is 87 nullable hooks, wired twice and drifted — Worth exploring, with a possible tier-1 bug inside

- **Evidence [verified drift; audit for counts].** `ObjectBridge` 32 hooks, `RemainingScriptHooks` 35,
  `TacticalScriptHooks` 20 (`engine/lua/src/bridge_hooks.inc`), each with its own "unset" fallback. `BattleAi` wires
  57 for the AI VMs, `CampaignBattles` 69 for the story VMs, 56 the same hook, and a third wrap of 44 for the AI
  lane. Wired for story VMs only: `invulnerable_changed`, `can_garrison_fire`, `station_fire`, `container_of`,
  `contents_of`, `anim_frame` (checked by grep) and five more. So `Make_Invulnerable` from an AI plan script stores a
  flag while from a story script it reaches combat. Whether a shipped script hits this was not checked.
- **Deletion test.** The hook structs fail: almost all 87 lambdas are one-line forwards. They exist because
  `TacticalBattle` sits above `alamo_lua` in the build.
- **Churn.** Lua side quiet (21 touches); the cost lands in `battle_ai.cpp` (12) and `campaign_battles.cpp` (10).
- **Sim risk.** Unifying the wiring with today's per-VM hook sets is golden-neutral. Closing the drift changes
  behaviour, and the Lua API is tier 1.

### F8. A session is assembled five times — Worth exploring

- **Evidence [verified for the galactic-AI block; audit for the rest].** `GameSession::start`
  (`game_session.cpp:115-581`) and four headless runners each wire `SimHost`, `CampaignBattles`, story and AI. The
  galactic-AI hookup is copied with the same comment at `game_session.cpp:437`, `ai_run.cpp:395`, `save_run.cpp:692`.
  The copies are kept aligned by comments ("as alamo_headless does", `game_session.cpp:366, 412, 493`). Hook and start
  order are CRC-relevant (`sim_host.hpp:328-334`).
- **Deletion test.** `GameSession::start` is one of five adapters to a seam that has no interface.
- **Churn.** Low to moderate (`game_session.cpp` 7, `save_run.cpp` 5, `ai_run.cpp` 5). High sim risk. Do late.

### F9. The battle frame assembly lives in the executable; the snapshot fill is a 17-call ordered protocol — Worth exploring

- **Evidence [audit].** `BattleView` (`engine/apps/game/app/game_render.cpp:394-940`, about 60 members from about 20
  render modules) holds the capture and prepare order; exe-only. `sim_snapshot.hpp:448-626` declares about 25 fill
  functions whose order is stated in comments (`:564`, `:571`, `:606`); the `apply_battle_*` readers of sim state have
  no test caller; two header templates use `if constexpr (requires ...)` (`:525`, `:641`), so a sim-side rename
  silently drops behaviour.
- **Healthy next to it.** `SimSnapshot` itself is a real seam with two fillers, and its consumers are well tested on
  the CPU.
- **Churn.** Low (`game_render.cpp` 7, `sim_snapshot.*` 3). Presentation only.

### F10. The galactic and tactical AI each carry their own copy of the plan / task-force runtime — Speculative for now

- **Evidence [verified one pair; audit for the rest].** `GalacticAiWorld::Impl` and `TacticalAiWorld::Impl` share 91
  method names; `instantiate` and `end_plan` are the same retail functions ported twice. The same retail rule
  (0x5f7090 → 0x66fb30, "a task force exists only when the solve placed a selection") landed under two tickets:
  `galactic_ai.cpp:1167` (#200) and `tactical_ai.cpp:2538` (skai t17).
- **Why it is on the list.** A parity fix made in one world and not the other is a tier-1 / tier-2 defect waiting.
- **Why Speculative.** Hashed and saved record layouts on both sides; only two of the 91 were compared in full.

### F11. Optional-module configuration: about 70 `ALAMO_*_HAVE_*` macros and 800 `#if` sites for a configuration nothing builds — Speculative, needs your call

- **Evidence [audit; macro count verified at 70].** `ALAMO_ENGINE_MODULES` (`engine/CMakeLists.txt:29-31`) lets a
  subset configure. No preset sets it, `dev.py` passes only `--preset`, and `tools/test_suite.py` fails a synthetic
  run that lacks a required entry, so a subset tree cannot pass. `engine/CMakeLists.txt:201-206` records 54 build
  failures in a week from module lists. Densest files: `campaign_battles.cpp` 61 sites, `bind_objects.cpp` 36.
- **Caveat.** Some macros follow toolchain presence (miniaudio, FFmpeg, FFX, XeSS) and have a real second
  configuration; the two groups were not separated.
- **Decision touch.** "Build speed" lists "removing `-U ALAMO_ENGINE_MODULES`" as rejected for no gain. That was about
  configure time, not about the conditional code, but it is the same option, so this needs a decision, not a ticket.

### Smaller findings, each one pull request

- **Dead wire [verified].** `GalacticSimTokenResolver::s2_` is assigned (`galactic_ai_tokens.cpp:756`, `set_s2` at
  `galactic_ai.cpp:2897` and `galactic_ai_save.cpp:1073`) and never read; a resolver is heap-allocated every AI frame
  to feed it.
- **Dead or test-only UI paths [verified first; audit for the rest].** `fleet_lock_event` (no caller);
  `TacticalHud::on_pointer` (called only from tests, a second copy of the click rules without Shift / Ctrl);
  `TargetingController::Mode::Reinforcement` (tested, never entered by the game).
- **A UI frame writes saved state outside the command stream [verified].** `app_screens.cpp:1008` calls
  `StorySession::mark_holocron_read`; `story_session.hpp:617-619` says the list is saved and justifies the call by
  "no sim rule reads the flag". A presentation-off replay never makes the call, so its save can differ from live
  play's in that chunk. Inferred, not observed.
- **"Simulation code" is defined in six lists that disagree [audit; anim omission verified].**
  `tests/simulation_paths.txt` and five lint scope literals (`check_sim_math.cmake:15`, `check_limits.py:23-24`,
  `check_mod_names.py:21-23`, `check_tag_reads.py:26-27`, `check_frame_casts.py:34`). `engine/terrain` is simulation
  code by the first list and outside the sim-math lint, and calls CRT `std::cos` / `std::sin`
  (`engine/terrain/src/placement.cpp:15-17`); whether that reaches hashed state was not traced.
- **Tool self-tests are registered in `engine/core/CMakeLists.txt` [audit].** 29 of its 36 ctest entries test repo
  tooling, not core; 9 of the 13 commits to `tests/required_synthetic.txt` also edit it.
- **The retry rule reads test names [audit].** Determinism is a label in CMake and, separately, a name regex in
  `tools/test_suite.py:48`; a test whose name contains "replay" or "golden" is never retried.
- **`GameAudioHost` [audit].** 121 public functions, 50 of them static rule helpers that tests call directly, while
  the sequencing that decides whether a line plays stays in `App::respond`. Header and test co-change 19 times.

## Roadmap

Each step is one pull request. "Tier" is the parity tier of `docs/SIMULATION.md`; harness and UI work has no tier and
is in focus when it serves tier-1 or tier-2 work ("Current focus: parity tiers 1 and 2 only"). "Sim risk" names what
could move a CRC, a golden or a save. Verification always includes `dev.cmd check`; extra evidence is named.

### Phase 0: make refactors provable (harness; no exception needed)

| # | Change | Modules | Deepens / seam | Tier, exception | Sim / CRC / golden risk | Verified by | Depends on |
|---|---|---|---|---|---|---|---|
| 0.1 | Behaviour check: compare each synthetic scenario's checkpoint CRC log with a reference, in `landing`; `Behaviour: none` then means the check passed, and a declared change regenerates the reference in the same pull request. Fix the nine stale comments and the `tools/test_report.py` reference | `tools/goldens`, `tools/landing_gate.py`, `engine/apps/CMakeLists.txt`, `tests/goldens/` | The declared-behaviour gate gets an implementation behind its existing interface (the `Behaviour:` line) | None. No | None to the sim. Adds references that every later sim step must keep | `dev.cmd check`; the injected-failure pattern of `tools/injected_failures.py`: a deliberate one-line sim change must fail it | Question Q1 |
| 0.2 | Close the `simulation_paths.txt` gaps: `engine/anim/`, `engine/apps/game/src/game_session.cpp`, `battle_orders.cpp`, `core/bytes.hpp`, the headless hashers | `tests/simulation_paths.txt` | The definition of simulation code matches what is hashed | None. No | None | `alamo_landing_gate` self-test; a new check that every `CrcRegistry` system's source folder is listed | None |
| 0.3 | `TacticalBattle` ledger rows say `hashed` or `unhashed: why`; the lint checks it against the hash functions, as it already does for the other ten ledgers. The 40 members are classified, not changed | `apps/sim/src/tactical_battle_ledger.hpp`, `tools/lint/check_battle_ledger.py` | Hash coverage becomes a checked fact | None. No | None: no hash changes. Each member that turns out to need hashing becomes its own pull request with a declared CRC change | `dev.cmd check --target alamo_sim_battle_ledger_lint`; lint self-test | None |
| 0.4 | One table of port subtypes in `engine/commands` (ids and names only; values unchanged) and a test that they are distinct and that the Lua range does not overlap | `commands`, the six defining headers | The start of a port-command module: one place that knows every subtype | None. No | Golden-neutral only if every value is byte-identical; subtype bytes are in recorded command streams | `dev.cmd check`; 0.1's check; `alamo_commands_tests` | 0.1 |
| 0.5 | Remove dead wires: `s2_` and its per-frame allocation, `fleet_lock_event`, `TacticalHud::on_pointer` and its tests, `TargetingController::Mode::Reinforcement` | `ai`, `ui` | Interfaces shrink; nothing moves | None. No | `s2_` is `REBUILT`, not hashed or saved: `Behaviour: none` | `dev.cmd check`; 0.1's check for the `ai` part | 0.1; Q6 for the `ui` part |
| 0.6 | One scope list for the sim lints, read from one file; report (do not fix) what the wider scope finds, starting with terrain's CRT math | `tools/lint/*`, `tests/` | Six lists become one | None. No | None. May surface lint findings that are tier-1 determinism questions | Lint self-tests; `dev.cmd check` | 0.2 |

### Phase 1: the tactical HUD path under hosted checks (UI and host; presentation only)

| # | Change | Modules | Deepens / seam | Tier, exception | Sim / CRC / golden risk | Verified by | Depends on |
|---|---|---|---|---|---|---|---|
| 1.1 | Move the tactical HUD feed fill (`App::build_tactical_hud`, `fill_wings`, `fill_fleet_groups`, `fill_command_buttons`) out of `app/` into `alamo_game_core` as one function of a running battle plus view state, with a synthetic test that builds a frame from a battle fixture | `apps/game/app`, `apps/game/src`, `apps/game/tests` | The HUD feed becomes a module: battle in, `TacticalHudFrame` out. The `hud_feeds` pass-throughs (`tsw_switch`, `bombard_switch`, ...) fold into it | No tier; serves tier-1 HUD parity work. See Q2 | None (const reads). The smoke recordings must not change | `dev.cmd check`; recorded local `dev.cmd suite all --require retail,vulkan` for `alamo_game_smoke_*`. `test_hud_stage2.cpp` stays; the literal-boolean tests in `test_game_session.cpp:2572-2654` move behind the new interface | None |
| 1.2 | Tactical HUD actions become typed and are handled in the library: one consumer turns actions into commands and host requests; the string dispatch on component names goes; `RadarPing` is either consumed or removed | `ui`, `apps/game` | One owner for click-to-command on the tactical side, as the galactic organiser already has inside `ui` | No tier. See Q2 | The emitted `EventData` stream must be byte-identical; smoke recordings pin it | New synthetic test: frame + input in, commands out; smoke suite as above | 1.1; Q7 |
| 1.3 | World picks as one module: at most one pick active, with begin / cancel / confirm rules for ability, reinforcement, beacon, bombing run, bombardment and special weapon | `ui` or `apps/game/src`, `apps/game/app` | Six implementations become one; `battle_input` loses about 300 lines of per-pick repeats | No tier. See Q2 | Same as 1.2 | Synthetic tests for the exclusion rules and each pick's left / right click; smoke suite | 1.2 |
| 1.4 | Unit responses: the speaker choice of `App::respond` moves into `GameAudioHost`; its static helpers stop being the interface | `apps/game/src`, `apps/game/app`, `apps/game/tests` | `GameAudioHost` takes an order and decides the line; tests observe played events | No tier (tier-1 feel: sound timing) | None. Audio uses the free RNG | `alamo_game_audio_host_tests` rewritten to drive orders; smoke suite | 2.1 helps; not required |
| 1.5 | The sim-tick gate (`App::step_sim`'s hold flags) and the retreat routing of `route_commands` move into the library with tests | `apps/game/src`, `apps/game/app` | The rule "when does the sim tick" gets an interface | No tier. Pause is a recorded command ("Camera and controls") | Command timing is pinned by smoke recordings and CRC equality with the presentation-off replay | Synthetic tests per hold reason; smoke suite | None |

### Phase 2: a read view of a battle (const-only; in simulation paths)

| # | Change | Modules | Deepens / seam | Tier, exception | Sim / CRC / golden risk | Verified by | Depends on |
|---|---|---|---|---|---|---|---|
| 2.1 | Introduce the battle read view and move the HUD feed (1.1) onto it | `apps/sim`, `apps/game/src` | A seam with real adapters from the start: a live battle, and a hand-built view in tests | Tier 3 by the letter. Needs Q3 | `Behaviour: none`: const queries only | 0.1's check; `dev.cmd check`; worker-count entries | 0.1, 1.1, Q3 |
| 2.2 | Move the audio host and the remaining `app/` reads onto the view; the host stops calling `combat()` / `movement()` / `abilities()` | `apps/game` | The 214 call sites depend on one interface instead of three subsystems' | Tier 3. Q3 | `Behaviour: none` | As 2.1; smoke suite | 2.1 |
| 2.3 | The snapshot fill becomes one call with the order inside it, reads the view, and is tested with a battle fixture; the `requires`-based templates become ordinary calls | `render` (`sim_snapshot`), `apps/game/app/game_render.cpp` | The 17-call protocol moves behind the seam `SimSnapshot` already is | Tier 3. Q3 | None for the sim. `SimSnapshot::digest()` must match before and after | `alamo_render_sim_tests` (synthetic, CPU); recorded `dev.cmd suite vulkan` | 2.1 |
| 2.4 | Move `render::SimSession`, `GalacticSession` and `SimAnimDriver` out of the libraries the game links into a tool-and-test library | `render` | Removes edge P3's stand-ins and the `render → commands` edge | None. No | None; `test_render_sim.cpp`'s CRC-equals-`run_map` assertion stays | `dev.cmd check` | None |
| 2.5 | Move the Lua-presentation-to-audio adapter to its one caller's library; `alamo_audio` stops linking `alamo_lua` | `audio`, `apps/game/src` | Removes edge P4 | None. No | None | `dev.cmd check --target alamo_audio_tests` | None |

### Phase 3: script and session adapters (simulation code)

| # | Change | Modules | Deepens / seam | Tier, exception | Sim / CRC / golden risk | Verified by | Depends on |
|---|---|---|---|---|---|---|---|
| 3.1 | One wiring of the battle script hooks, used for story VMs and AI VMs, with the per-VM hook sets kept exactly as today and written down as a table that a test reads | `apps/sim` (`battle_ai.cpp`, `campaign_battles.cpp`, `battle_object_bridge.cpp`) | 56 duplicated lambdas become one; the drift becomes visible data | Tier 3. Q3 | `Behaviour: none` if hook sets and call order are unchanged | 0.1's check; `test_battles_story.cpp`, `test_battles_ai_part*.cpp`; `alamo_headless --ai-lane` entries | 0.1 |
| 3.2 | For each of the 11 hooks AI VMs lack: check retail, then wire it or record why not | `apps/sim` | Closes drift | **Tier 1** (Lua API). No exception | Declared behaviour change per hook; AI Lua decisions are tier 2, so the parity harness applies where a script's outcome moves | Unit test per hook; 0.1 reference regenerated; `dev.cmd suite retail` | 3.1, Q9 |
| 3.3 | `BattleAi` reads the battle through a declared interface; the `friend` goes, starting with the iteration over `units_`, `containers_`, `parts_` | `apps/sim` | The AI's view of a battle becomes part of `TacticalBattle`'s interface; one dependent list per battle field instead of an unlisted second reader | Tier 3. Q3 | `fill()` order is hashed through the AI world: iteration order must be kept exactly | 0.1's check; worker-count entries; `--ai-lane` live-read counter stays 0 | 0.1, 2.1 |
| 3.4 | One function assembles the galactic-AI and survival-roll wiring for `GameSession` and both headless runners (the three copies) | `apps/sim`, `apps/game/src`, `apps/headless` | First piece of a session-assembly module | Tier 3. Q3 | High: hook and start order are behaviour. Both hosts' references must hold | 0.1's check on headless scenarios; `alamo_game_session_tests`; `dev.cmd suite retail` | 0.1 |

### Phase 4: inside `TacticalBattle` (tier 3; needs a named exception)

| # | Change | Modules | Deepens / seam | Tier, exception | Sim / CRC / golden risk | Verified by | Depends on |
|---|---|---|---|---|---|---|---|
| 4.1 | A characterisation test for "a unit leaves the battle": for each of the seven causes, which systems are told, in which order. No code change | `apps/sim/tests` | Writes down the concept before it gets a home | None (a test). No | None | `dev.cmd check --target alamo_sim_battle` tests | None |
| 4.2 | One removal function with an explicit per-cause policy that reproduces 4.1's table exactly | `apps/sim/src/tactical_battle_*.cpp` | Unit removal gets locality | Tier 3. Q3 | Hashed state; sequence must match site by site. Any omission retail shows to be a bug is a separate tier-1 fix with a declared change | 0.1's check; 4.1's test unchanged; save-and-continue tests | 0.1, 4.1 |
| 4.3 | A battle can be constructed in a test from a request and a catalog, without `SimHost`, `GalacticSim` and `CampaignBattles` | `apps/sim` | The interface becomes the test surface; the precondition for retiring the test-access header | Tier 3. Q3 | `Behaviour: none`; construction order in `campaign_battles.cpp:813` is kept | 0.1's check; one existing whole-campaign test rewritten on the new fixture as proof | 0.1 |
| 4.4 | Hangar glue (`hg_*`, 35 methods, 11 members) behind an interface of its own, tested with a fake battle host; the hangar entries of the test-access header go | `apps/sim`, `tactical/hangar` | First sub-area to become a module; the pattern for garrison and fog | Tier 3. Q3 | `hg_hash`, the Hangar save part and RNG draw order must not move | 0.1's check; `alamo_tactical_hangar_tests`; save-and-continue | 4.3 |
| 4.5 | One outbound channel for the per-tick host records (23 vectors, 8 cursors, and `drain_presentation`) | `apps/sim`, readers in `apps/game` and `render` | A second seam the read view of phase 2 needs | Tier 3. Q3 | Records are `DERIVED`, not hashed | 0.1's check; smoke suite | 2.2 |

### Phase 5: later, each needs its own decision

| # | Change | Why later |
|---|---|---|
| 5.1 | Retire subset module builds and the conditional code that serves only them | Needs Q4; touches the option "Build speed" mentions |
| 5.2 | One plan / task-force runtime under the galactic and the tactical AI | Hashed and saved on both sides; evidence is two functions compared in full |
| 5.3 | One field walk for writer, reader and hasher in combat, movement, abilities and `GalacticSim` members | Must reproduce hash and save byte order exactly; only safe after 0.1 has been trusted for a while |
| 5.4 | Shared world builders in `engine/test_support` (22 test files define their own `struct World`, 25 in-memory file providers) | Cost, not risk; do it when a constructor change next hurts |
| 5.5 | Tool self-tests registered from a tools CMake file instead of `engine/core`; the retry rule reads the `determinism` label instead of test names | Small; batch with the next harness change |
| 5.6 | An upscaler seam for FSR and XeSS | No churn; only if a third upscaler is planned |

## What not to do

| Considered | Why not |
|---|---|
| Re-split the big `.cpp` files by concept | "Big-file splits are by position, with named-namespace helpers" decides it. The friction is the width of the class, which a file split does not change |
| Reduce includes of `tactical_battle.hpp` (it pulls 21 tactical headers) or `campaign.hpp` (65 includers) to speed builds | "Build speed": a header diet beyond the bo3 split is out of scope. The read view of phase 2 reduces the coupling for a different reason |
| Merge `TacticalBattle::ai_order` into the player order path | "AI and player orders stay separate" |
| Move the mod picker's load report to a child process | "Mod picker load report stays in-process" |
| Hide Vulkan behind `rhi` | `rhi` is a Vulkan toolkit by design (`rhi.hpp:1`); `render/src` makes 177 direct `vk*` calls and Vulkan is the only renderer ("Platform, compilers and scope"). One adapter: a hypothetical seam |
| Split `GalacticSim` (317 public names, 58 members) now | Churn is a quarter of `TacticalBattle`'s, its tests use no back door, and its record save / hash already has one field list. Revisit if `campaign.hpp` climbs the churn table |
| Add the 40 unhashed saved members to the hash in one go | Each addition changes every CRC log. Classify first (0.3), then hash only what the sim reads, one declared change at a time |
| Delete the ledger lints because they are "a patch" | They are the only thing holding saved and hashed state in step until 5.3 exists. They pass the deletion test as checks |
| Delete `AppProbe` (92 virtuals, one adapter) | The smoke script needs it until phase 1 has moved the rules it observes into tested modules. It shrinks as a consequence, not as a goal |
| Merge the two galactic perception models (`GalacticPerception` and `GalacticSimTokenResolver`) | Changes path weights: a tier-2 behaviour change that must go through the parity harness behind a flag ("Flag-gated tier-2 changes"). Only the dead wire between them (0.5) is free |
| Give the tactical and galactic HUD one shared interface | Two adapters exist, so the seam is real, but the galactic side is quieter and already keeps its command translation inside `ui`. Do the tactical side (phase 1) first and see what is left |
| Inline the single-caller click and draw functions left from the Modern HUD | "Modern HUD removed" says they stay because the retail HUD calls them. Only the zero-caller and test-only ones are proposed for removal (0.5), and that is Q6 |
| Renumber or regroup port subtypes | The values are bytes in recorded command streams and saves |
| Add a mocking or test framework | "Approved third-party dependencies". The seams found healthy all use hand-written fakes |
| Unify the two hosts' save kinds | "game.campaign" and the headless harness kinds are refused across hosts by a test (`engine/apps/game/CMakeLists.txt:485-490`); that is deliberate |

## Open questions

Only you can answer these. Each has a recommended answer.

1. **Q1. What form does the behaviour check take?**
   - **Stored checkpoint (v2) CRC logs for the synthetic scenarios under `tests/goldens/`, compared in `landing`
     (Recommended)**: one build, runs on every pull request, and with MSVC as the only compiler a stored log is
     stable.
   - Build the parent commit and the pull request and diff their logs: no stored files, but it doubles the build.
   - Nightly only: cheapest, but a wrong `Behaviour: none` is found after it lands.
2. **Q2. Does moving HUD and host rules out of `App` (phase 1) need a "Current focus" exception?**
   - **No: treat it as harness work that serves tier 1 (Recommended)**: it changes no behaviour and puts tier-1 HUD
     and feel rules under the hosted check for the first time.
   - Yes, as a named exception: clearer record, slower start.
3. **Q3. Will you name a tier-3 exception for testable seams inside `apps/sim` (phases 2 to 4)?**
   - **Yes, a narrow one: only `Behaviour: none` pull requests, only after 0.1 has landed (Recommended)**:
     `tactical_battle.hpp` changes in one commit out of six, so every tier-1 battle fix pays for its shape.
   - Not now: phases 0 and 1 still stand on their own.
4. **Q4. Does anyone still configure a subset with `ALAMO_ENGINE_MODULES`?**
   - **No; retire subset builds and keep only the toolchain-presence switches (Recommended)**: no preset builds a
     subset, a subset cannot pass the required suite, and the option cost 54 recorded build failures in a week.
   - Yes: then add one subset preset to `landing` so the conditional code is at least compiled.
5. **Q5. For the 40 saved-but-unhashed battle members, what is the default?**
   - **Classify each in the ledger first; hash only those a sim rule reads, each as its own declared change
     (Recommended)**: avoids one large CRC move and leaves a written reason per member.
   - Hash everything saved: simplest rule, moves every reference log at once.
6. **Q6. May the zero-caller and test-only leftovers of the Modern HUD be deleted (`fleet_lock_event`,
   `TacticalHud::on_pointer`)?**
   - **Yes for those two; the single-caller ones stay (Recommended)**: the decision keeps what the retail HUD calls,
     and the retail HUD calls neither.
7. **Q7. `HudAction::Kind::RadarPing` is emitted and never consumed. Bug or leftover?**
   - **File it as a tier-1 question: does retail show a radar ping on a right-click move on the radar?
     (Recommended)**: the emission cites a retail radar event name (`Default_Click`), so it looks like a dropped
     feature, not dead code.
8. **Q8. Your local `main` is 322 commits behind, and your uncommitted `docs/DECISIONS.md` adds "Modern HUD: exception
   to the current focus", which `origin/main` has since replaced with "Modern HUD removed". Which stands?**
   - **`origin/main`'s; drop the local section when you update (Recommended)**: it is dated four days later and the
     code is gone. Your other uncommitted work (`dev.cmd build-report`) does not conflict with this plan.
9. **Q9. Are the 11 script hooks that AI VMs lack (finding F7) intended?**
   - **Treat each as unknown until checked against retail; file one issue (Recommended)**: nothing in the code says
     the difference is deliberate, and the Lua API is tier 1.

## Proposed GLOSSARY.md terms

A list only; `GLOSSARY.md` is not created by this plan. Terms the findings needed and the code does not name
consistently:

- **Game host**: the `alamo_game` executable's `App`; as opposed to the headless host.
- **Session**: one running game (galactic campaign or skirmish) with its `SimHost`, battles, story and AI.
- **Session assembly**: building a session from its parts; today done by each host.
- **Battle**: a running tactical battle (`TacticalBattle`).
- **Battle read view**: the read-only interface presentation code uses to look at a battle.
- **HUD frame**: the data a HUD draws from (`TacticalHudFrame`, `GalacticHudFrame`).
- **HUD feed**: the module that fills a HUD frame from a battle or the galactic sim.
- **HUD action**: what a HUD emits that is not a command (a request to the host).
- **World pick**: a modal choice of a point or object in the world (ability target, reinforcement drop, beacon,
  bombing run, bombardment, special weapon).
- **Port command**: a command the port adds to the stream as event 63.
- **Port subtype**: the 16-bit id that says which port command an event 63 is.
- **State ledger**: the per-class list of data members with how each is saved and hashed (`*_ledger.hpp`).
- **Saved state**, **hashed state**, **rebuilt state**, **derived state**: the four ledger classes.
- **Field walk**: one field list that serves writer, reader and hasher.
- **Script hook**: one nullable host callback behind a Lua binding.
- **Script bridge**: the set of script hooks a VM kind (story, AI, object) is given.
- **Capture**: the frozen facts the AI lane reads (already used in `docs/SIMULATION.md`; needs a glossary entry).
- **Sim snapshot**: the plain-data copy of a tick that the renderer interpolates.
- **Battle view**: the host-side assembly that turns sim snapshots into a drawn battle frame.
- **Behaviour check**: the comparison of a scenario's CRC log with its reference.
- **Reference log** (or keep **golden**): the stored CRC log a behaviour check compares against. Pick one word.
- **Scenario**: a named, fixed-seed headless run.
- **Smoke run**: an `alamo_game --smoke` run on retail data with a GPU.
- **Glue**: battle code that joins a tactical system to `TacticalBattle` (today `hg_*`, `s4_*`, `fog_*`); worth a
  better name once it has an interface.
- **Unit removal**: a unit leaving a battle for any cause (death, retreat, sale, garrison, hyperspace).
- **Lane**: already means a tick lane in `docs/SIMULATION.md` (critical, AI, background). The parallel agent runs are
  also called lanes in the runbooks; pick another word for one of them.

## First step

Start with roadmap 0.1, the behaviour check. It is small, it is harness work that needs no exception, and it is the
one step every other sim-side step leans on: until a pull request that says `Behaviour: none` is compared with the
commit before it, phases 2 to 4 cannot be shown to be safe, and neither can the tier-1 fixes landing in `apps/sim`
every day. Steps 0.2, 0.3 and 1.1 do not wait for it and can run beside it. If you want this roadmap as issues,
`/eaw-to-tickets` can turn phases 0 and 1 into tickets once Q1 and Q2 are answered.
