# Full Mod Support for Thrawn's Revenge (v3.5)

**Comprehensive Mod Audit & Engineering Proposal (v2)**

> **Executive Thesis:** On `origin/main` (`066b884d`, PR `#1409`), Thrawn's Revenge (`STEAMMOD=1125571106`) already achieves **G3** in the automated corpus runner. However, an empirical audit of all 28,442 files in Thrawn's Revenge 3.5 (~25.2 GB), its EaWX/DeepCore Lua framework (3,199 scripts), its custom Command Bar/HUD models (`CommandBarComponents_TR.xml`, 23 `i_*.alo` shells), its `GUIDialogs.rc` diff, its `.fxo` shader bytecode, and its runtime behavior reveals that **G3 does not equal playable end-to-end support**.
>
> Today, a human player launching TR 3.5 in `alamo_game` **cannot access 1,187 of TR's 1,212 campaigns** (locked behind the custom `GCMenu_Rebel` 8-shell UI), **cannot properly interact with TR's choice-popup system** (`GenericPopup.lua` over `target_type_back` / `h_0000..h_0501`), **cannot use the Empire of the Hand Government or Allies panels** (`special_button_25` / `bm_frame`), **cannot scroll overflow galactic build bars or access >6 tactical build buttons**, and still lacks **G4 retail differential verification** (`#79`/`#703`/`#704`).
>
> Every engineering fix proposed below is a **100% general, retail-faithful FoC mechanism** obeying `docs/MODS.md` *"The agnostic-loading rule"*: zero mod names, workshop IDs, or faction names in `engine/`, and byte-identical base-FoC goldens unless a retail-parity behaviour change is explicitly declared and approved.

---

## 1. Current Baseline & What Already Works on `origin/main`

- **Mod analyzed:** `F:\SteamLibrary\steamapps\workshop\content\32470\1125571106` (`modinfo.json` reports `"version": "3.3"`, while `TRChangelog35.txt` and `CommandBarComponents_TR.xml` confirm **Thrawn's Revenge 3.5**; content hash `7353becbae5f26dc`).
- **Engine baseline audited:** `origin/main` at `066b884d` (2026-12-07). *(Note: the checked-out working tree `perf/test-parallelism` is 63 commits behind `origin/main`; every engine code citation below is verified directly against `origin/main`, while full asset decoding, XML/Lua static scans, and headless profiling/save checks were executed directly against the installed mod.)*

### 1.1 Verified Working Systems (Do Not Re-Audit or Regress)

Before listing gaps, it is critical to acknowledge the massive surface area of Thrawn's Revenge 3.5 that **already works cleanly** on `origin/main`:

| Subsystem | Verified Status on `origin/main` | Evidence |
| --- | --- | --- |
| **VFS, MEGs & Data Load** | 0 errors; 3 mod MEGs (`Config.MEG` 2,853, `Maps.meg` 108, `shaders.meg` 84) + 28,442 loose files resolve cleanly in ~1.9 s | `alamo_mod_check` + PR `#1409` |
| **Static Compatibility Ledgers** | **0 honour gaps** (`#1340`–`#1402`), **0 unconsumed bindings** (`#1404`, `#1405`), **100/100 story rewards**, **37/37 story events**, **586/586 AI equations (165 leaves, 0 missing)** | `origin/main` `#1409`, `corpus.json` |
| **Asset Decoders (24,643 files)** | **24,559 decoded**, **31 salvaged** (2 `.alo`, 29 `.ala` `ala_block_stride`), **53 rejected (all 53 retail-equivalent)**: 50 intentional 0-byte `.ted` vanilla map suppressors + 3 retail-broken `.alo`s (`MANDALOREBATTLEAXE.ALO`, `PASSIVE_Z-95_HEADHUNTER.ALO`, `PROJ_SPACE_ION_RED_QUAD_LINE.ALO`). **9,375/9,375 textures** (0 DX10 DDS; even misnamed TGA-as-DDS `TIE_Mauler_Base-cm.dds` decodes via magic detection), **5,714/5,714 audio**, **120/120 Bink 1 (`BIKi`) movies** | Full `alamo_mod_check` decode run |
| **Shader Pipeline (Track-A & Track-B)** | 85/85 effects loaded (84 mod), 51/51 Track-B passes translated & compiled to SPIR-V via DXC, `ALAMOENGINE.fx` prebuilt via `fxc`, 0 shader issues. TR's genuinely custom shaders (`MESHBUMPSPECCOLORIZE.FXO`, `MESHBUMPLIGHT.FXO`) run on Track-B cleanly. Bytecode audit of TR's 10 loose shaders overlapping `kHot[]` confirms 4 are instruction-identical and 6 differ only by Petroglyph's 2017 Steam `fxc` preshader chunks (`PRES`/`PRSI`) & 3ds Max `max_viewport` techniques | Full `alamo_mod_check` + FXO bytecode/string diff |
| **Lua 5.0.2 & DeepCore/Crossplot** | 3,199 scripts compiled (only 1 retail-equivalent compile error: `CROSSPLOT_CONTEXT_SPEC.LUA`, a Lua 5.1+ busted test file); 0 unbound engine calls; 0 Lua errors across corpus runs; `GameScoring` + `Crossplot` over `GlobalValue` operational | `alamo_mod_check` + PR `#1409` |
| **Custom Faction Tech Trees (18 dialogs)** | TR adds 18 `IDD_TECH_TREE_<FACTION>[_SPACE]` dialogs to `GUIDialogs.rc`. `origin/main` already resolves them dynamically via `Faction.Tech_Tree_Dialog_Name` + `"_SPACE"` (`galactic_rules.cpp:319`, `gui_info_screens.cpp:280`) | `GUIDialogs.rc` diff + `origin/main` inspection |
| **Dynamic Holocron / Story Text** | TR calls `Add_Dialog_Text` **843 times** across 29 files (Galactic Display, Planet Guide, Stats Display, Documentation). `origin/main` holds live references to `StoryModel::dialog` so late `Add`/`Clear_Dialog_Text` updates show in `IDD_STORY_SUMMARY_DIALOG` (`story_model.hpp:157`) | `origin/main` inspection |
| **Core Tactical Lua Mechanics** | `SingleUnitRetreat.lua`'s `Hyperspace_Away(false)` (retreat/survive) vs `Boarding.lua`'s `Hyperspace_Away(true)` (death) are both wired (`tactical_battle.hpp:1180`, `battle_script_hooks.cpp:344`); `Spawn_Unit` & `MovementSystem` honour `Layer_Z_Adjust` (`bind_objects.cpp:143`, `unit_params.cpp:55`) | `origin/main` inspection |
| **Determinism & Save/Load** | 0 = 4 worker CRCs on space, land, and galactic runs. `Thrawn_Empire` save-at-900 → tick-2700 round-trip: **16 chunks (1.04 MB), 0 chunk diffs on re-save, bit-identical CRC over 1,801 ticks** (in-process, fresh-process, and replay). `#144` `TypeRemapScope` (`#1368`–`#1387`) already landed for save survival across type-list shifts | `alamo_headless --save-session galactic --save-check` |
| **G3 Corpus & Port-Only Parity** | `smoke_skirmish` 91/91, `smoke_campaign` 110/110; `tr_space` passes 13/13 port-only parity checks across 4 seeds (`#1416`) | PR `#1409`, PR `#1416` |

---

## 2. Complete Technical Anatomy of Thrawn's Revenge 3.5

### 2.1 Scale, Asset Footprint, and Content Extremes

| Metric | Value | Significance for Engine Design |
| --- | ---: | --- |
| Total loose files / disk size | 28,442 files / ~25.2 GB | 13.85 GB `.dds` (5,682), 7.82 GB `.alo` (5,385), 2.22 GB `.ted` (622), 624 MB `.wav` (5,686), 138 MB `.bik` (120), 69.5 MB `.xml` (781), 4.38 MB `.lua` (2,585) |
| Object types / Factions | 19,088 types / 22 factions | 10+ playable factions (`Rebel`, `Empire`, `Pentastar`, `Eriadu_Authority`, `Greater_Maldrood`, `Zsinj_Empire`, `Corporate_Sector`, `EmpireoftheHand`, `Hapes_Consortium`, `Hutt_Cartels`, `Imperial_Proteus`) |
| Planets / Trade routes / Campaigns | 694 planets / 3,502 routes / 1,212 campaigns | Largest GCs (`FullLarge_Era_1..7_*`) simulate **175 planets** and **21 AI player slots** simultaneously |
| Listed vs Hidden Campaigns | **25 `Is_Listed=True`** / **1,187 `Is_Listed=False`** | **97.9% of campaigns** (all Progressive, Regional, Historical, FTGU, Custom GCs) are hidden from `IDD_CAMPAIGN_SELECTION_DIALOG` and launched solely via `GCMenu_Rebel` → `LOAD_CAMPAIGN` |
| Maximum hardpoints on one hull | **168 hardpoints** | `Viscount_Star_Defender` (168), `Template_Executor` (161), `BouHalec` (150), `Aramadia` (148), `Legator` (144), `Assertor` (137), `Eclipse` (121), `Sovereign` (113) |
| Maximum tactical build list size | **131 faction–unit pairs** | `Skirmish_Merchant_Dock` (262 tokens), `Skirmish_Alternative_Recruitment_Structure` (146), `Generic_Ground_Research_Facility` (143), `Skirmish_Build_Pad` (140) |
| `GameConstants` build bar caps | Strategic = **34**, Tactical = **24** | `CommandBarComponents.xml` defines `b_Create_00..33` (34 galactic pads) and `Build_00..05` (6 pad flyout slots) |
| Custom HUD `.alo` shells | **23 `i_*.alo` models** | 19 `Type=Shell` in `CommandBarComponents.xml` + **9 custom `Type=Shell`** in `CommandBarComponents_TR.xml` |
| `GUIDialogs.rc` diff vs FoC | 125 dialogs (+18 added, −3 removed, 28 modified) | +18 faction tech trees; resized `IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG` (1000×625), `IDD_DIALOG_BOX_SMALL` (371×110), `IDD_LOAD_GAME_DIALOG` (660×550), `IDD_STORY_SUMMARY_DIALOG` |

### 2.2 The EaWX / DeepCore Lua Architecture

Thrawn's Revenge runs a layered event-driven application framework across all active FoC Lua 5.0.2 VMs:

```mermaid
flowchart LR
  subgraph scoring["GameScoring VM (ServiceRate = 0.1)"]
    GS["GameScoring.lua<br/>Sets GlobalValue MOD_ID"]
    CPMain["Crossplot Main EventBus<br/>(GlobalValueKeyValueStore)"]
    GSP["5 Scoring Plugins<br/>BoardingHandler, TacticalCrew,<br/>Bloodlust, BootanaHutta, Phalanx"]
  end
  subgraph galactic["Galactic Story VM"]
    GC["40+ Galactic Plugins<br/>(eawx-mod-icw/InstalledPlugins.lua)"]
    Menu["GC_MasterScript_GCMenu.lua<br/>(1,864 lines, 8 Shells, 412 buttons)"]
    Pop["GenericPopup.lua<br/>(Neutralize_Hero h_0000..h_0501)"]
    EotH["GovernmentEotH.lua<br/>(special_button_25 + bm_frame)"]
  end
  subgraph tactical["Tactical GameObject VMs"]
    SpP["14 Space Plugins<br/>FighterSpawn, Boarding, Multilayer,<br/>PersistentDamage, SingleUnitRetreat,<br/>TacticalSuperlaser, WorldDevastator"]
    LaP["18 Land Plugins<br/>CompanySpawn, GroundWarSpawn,<br/>VictoryPoints, PartisanAllegiance,<br/>12 Scripted Abilities"]
  end
  GS --> CPMain
  GS --> GSP
  GC <-->|"Crossplot (704 calls)<br/>GlobalValue (590 get/set)"| CPMain
  Menu <-->|"Crossplot"| CPMain
  Pop <-->|"GALACTIC_HERO_NEUTRALIZED"| CPMain
  EotH <-->|"GUI_Component_* + FORCE_CLICK_GUI"| CPMain
  SpP <-->|"Crossplot"| CPMain
  LaP <-->|"Crossplot"| CPMain
```

- **Galactic plugins (`eawx-mod-icw/InstalledPlugins.lua`, 40 active):** Economy (`abstract-resources` [Food, Industrial Parts, Infrastructure], `resource-manager` [Ship Crews, Upkeep], `trade-port-handler`, `orbital-structure-handler`, `build-limits`); Politics & Eras (`influence-service`, `government-manager` [Imperial Legitimacy & Warlord Integration, NR Senate Elections, CSA Ship Market, Hapes Royal Court, EotH, Hutts], `statemachine-main`/`regime`/`tech`, `year-handler`, `victory-handler`, `patron-handler`); Persistence & Heroes (`hero-swap`, `republic-heroes`, `fighter-heroes`, `warlord-respawn`, `merc-recruitment`, `boarding-listener`, `persistent-damage-galactic`, `world-devastator-galactic`, `blockade-attrition`); Custom UI (`ui/category-filter`, `ui/galactic-display`, `ui/popup-event`, `ui/planet-guide`, `ui/stats-display`, `ui/government-update`, `ui/abstract-resource-update`).
- **Tactical Lua API hot paths:** `Hide_Sub_Object` (824 calls), `SpawnList`/`Spawn_Unit` (341), `Teleport_And_Face` (134), `Activate_Ability` (139), `Change_Owner` (31), `Take_Damage` (20, including hardpoint-targeted damage `Object.Take_Damage(99999, hardpoint_name)` in `PersistentDamageTactical.lua:104`), `Hyperspace_Away` (`true` in `Boarding.lua:141`, `false` in `SingleUnitRetreat.lua:82`), `Cancel_Hyperspace` + `Teleport` + `Cinematic_Hyperspace_In(1)` (`Multilayer.lua:21-31`).

### 2.3 How TR 3.5's Three Custom In-Engine UI Systems Actually Work

Understanding the exact XML/ALO/Lua mechanics of TR's three custom UI systems is essential—each has subtle traps that naive implementations break:

#### A. The GC Selection Menu (`GCMenu_Rebel` + `CommandBarComponents_TR.xml`)
- Uses **8 custom `Type=Shell` components** (`s_shield_24` = `i_galactic_conquest_menu.alo`, `s_shield_41` = `i_factions_submenu.alo`, `s_shield_42` = `i_proteus_submenu.alo`, `s_shield_43` = `i_Historicals_Submenu.alo`, `s_shield_44` = `i_Progressives_Submenu.alo`, `s_shield_45` = `i_Regionals_Submenu.alo`, `s_shield_46` = `i_Infinities_Submenu.alo`, `s_shield_47` = `i_eras_submenu.alo`). All start `<Hidden>True</Hidden><Dialog_Scene>True</Dialog_Scene>` and are shown/hidden via `GUI_Component_Visibility` + `GUI_Component_Enable`.
- Uses **412 `TextButton`s** mounted on those shells' bones (e.g., `i_Progressives_Submenu.alo` has 97 bones; `i_factions_submenu.alo` has 52 bones; `i_eras_submenu.alo` has 51 bones).
- **Critical Mechanical Detail #1 (`<Toggle>False</Toggle><Tab>True</Tab><Group>G</Group>`):** All 395 radio/state buttons in `CommandBarComponents_TR.xml` set `<Toggle>False</Toggle>` and `<Tab>True</Tab>`! Selection state is driven by `<Tab>True</Tab>` + `<Group>` radio exclusion, **not** `<Toggle>True</Toggle>`.
- **Critical Mechanical Detail #2 (Stacked `enabled_*` / `disabled_*` Overlay Buttons & Bone Z-Order):**
  For every selectable button (e.g. `faction_01`), TR places **three co-located bones at identical `(x, y)`** in `i_factions_submenu.alo`:
  - `faction_01`: `Base_Layer 7`, bone `(475.63, 169.38, z = 9.49)`, `Group=Faction_Select`, `Tab=True`, `Toggle=False`.
  - `enabled_faction_01`: `Base_Layer 7`, bone `(475.63, 169.38, z = 2.86)`, `Group=faction_01`, `Tab=True`, `Icon=i_button_invisible_circle.tga`, empty `Selected_Texture_Name`.
  - `disabled_faction_01`: `Base_Layer 8`, bone `(475.63, 169.38, z = 2.52)`, `Group=faction_01`, `Tab=True`, `Icon=i_button_invisible_circle.tga`, `Selected_Texture_Name=i_button_disabled_square.tga`.
  To disable `faction_01`, `GC_MasterScript_GCMenu.lua` fires `FORCE_CLICK_GUI disabled_faction_01` (selecting the grey overlay and unselecting `enabled_faction_01`) + `DISABLE_EVENT TUTORIAL_CLICK_GUI faction_01`. To enable `faction_01`, it fires `FORCE_CLICK_GUI enabled_faction_01` + `ENABLE_EVENT TUTORIAL_CLICK_GUI faction_01` + `DISABLE_EVENT TUTORIAL_CLICK_GUI disabled_faction_01`.
  - **Hit-test trap:** Because `disabled_faction_01` sits at **`Base_Layer 8`** on top of `faction_01` (`Base_Layer 7`), if a blocked/disabled component still absorbs pointer hits (or if hit-testing ignores `TUTORIAL_CLICK_GUI` / bone `z`), clicking `faction_01` gets swallowed by `disabled_faction_01`!
- **Critical Mechanical Detail #3 (`LOAD_CAMPAIGN` P4):** Clicking `Start_GC` runs `Load_Another_GC` (`LOAD_CAMPAIGN`) with `Param0` = campaign name, `Param1` = faction index, `Param2` = difficulty `0..2`, and **`Param3` (`Reward_Param4`) = `4` (Custom GC Progressive Era) or `5` (Custom GC Learner Mode)** (`GC_MasterScript_GCMenu.lua:1840-1860`).

#### B. Choice Popups (`GenericPopup.lua` + `target_type_back` / `I_neutralize_hero.alo` + `h_0000..h_0501`)
- TR overrides `I_neutralize_hero.alo` (46 bones: `frame_ALT0..3`, `h_0000`, `h_0001`, `h_0100`, `h_0101`, `h_0200`, `h_0201`, `h_0300`, `h_0301`, `h_0400`, `h_0401`, `h_0500`, `h_0501`, `h_name_00..`, `h_price_00..`, `h_close`, `h_title`, `text_hero`).
- `GenericPopup.lua` spawns `Popup_Menu_Activator_Dummy` (human, with `Neutralize_Hero_Ability`) + Hostile dummy heroes (`option_table[1] = body_obj`, `option_table[2] = header_obj`, `option_table[3..] = option_1..N`) on a friendly planet, gives `$2`, calls `trigger_unit_fleet.Activate_Ability()`, and fires:
  - `LOCK_EVENT_PICTURE_1` → `DISABLE_EVENT TUTORIAL_CLICK_GUI h_0000`
  - `LOCK_EVENT_PICTURE_2` → `DISABLE_EVENT TUTORIAL_CLICK_GUI h_0001`
  - `PAUSE_DURING_EVENT` → `PAUSE_GALACTIC`
- When the player clicks an option slot (`h_0100`, `h_0101`, ...), retail simultaneously:
  1. Emits `STORY_CLICK_GUI h_0100` (which triggers `Lock_Unpause_Event1` → `UNPAUSE_GALACTIC` in `Player_Agnostic_Plot.xml`), and
  2. Executes `Neutralize_Hero` on that candidate, firing `Galactic_Hero_Neutralized` in `GameScoring` → `Crossplot` → `GenericPopup:on_galactic_hero_neutralized`.

#### C. Empire of the Hand Custom Government & Allies Panels (`GovernmentEotH.lua`)
- Uses **two** custom shells:
  1. `special_button_25` (`i_EOTH_Govt_Menu.alo`, 135 bones: `eoth_govt_menu_title`, `eoth_govt_menu_close`, `EotH_Menu_Text_1..20`, `special_button_26..30`, `EOTH_Clone_*`) toggled via `GUI_Component_Visibility("special_button_25", ...)` with live text updated via `GUI_Component_Text("special_button_26..30", ...)`.
  2. `bm_frame` (`i_EOTH_Allies.alo`, 21 bones: `Ally_Bubble_1_1..8_2`, `EOTH_Center_Bubble`, `eoth_allies_close`, `bm_title`), whose `Ally_Bubble_X_Y` / `Ally_Bubble_X_Y_Off` radio-group overlays are toggled via `FORCE_CLICK_GUI` (`GovernmentEotH.lua:528-535`).

---

## 3. Detailed Gap Audit & File-by-File Engineering Design

Every gap below is strictly ordered by player impact and dependency order, with exact `origin/main` file locations, concrete C++ design, simulation contract (`Behaviour:`), and test seams.

### Priority 0 — Interactive UI & Campaign Launch Blockers (Makes TR 3.5 Playable End-to-End)

#### P0.1 — Data-Driven `Type=Shell` Loading, `GUI_Component_Visibility` Shell Toggling & `bm_frame` Coexistence
- **Root Cause on `origin/main`:**
  - `engine/apps/game/app/game_ui.cpp:174` passes a hardcoded 5-element array `{"i_main_commandbar", "i_main_organize", "map_shell", "pending_battle_shell", "story_pending_battle_shell"}` to `galactic_shells.load(...)`, even though `ShellSet::load` (`engine/ui/src/hud_shell.cpp`) already iterates every `ComponentType::Shell` in `ComponentTable` when given an empty list.
  - `engine/ui/src/galactic_hud.cpp` (`GalacticHud::build()`) clears `shell_vis_` and only updates those 5 hardcoded shells; it never reads `ButtonRuntime::hidden` / `script_visible` for any other `Type=Shell`.
  - `SabotagePanel` (`engine/ui/include/alamo/ui/hud_panels.hpp:408`) exclusively owns `bm_frame` for `bm_RR0C` sabotage buttons, preventing script-driven `bm_frame` shells (`i_EOTH_Allies.alo`) from placing/drawing generic child components (`Ally_Bubble_*`, `eoth_allies_close`).
- **Engineering Design (Mod-Agnostic):**
  - `engine/apps/game/app/game_ui.cpp`: In `GameUi::init`, load the 5 core galactic shells eagerly, and register all remaining non-tactical `Type=Shell` components from `components` into `galactic_shells` (lazy-uploading their `.alo` meshes to `galactic_drawer` on first visible frame so base FoC and unused shells pay zero startup VRAM/time). Exclude dedicated tactical-only shells (`i_main_skirmish`, `pause_shell`, `i_main_reinforce`, `i_build_buttons`, `ds_shell`, `autoresolve_shell`, `good_hero_frame`, `evil_hero_frame`) via a single mode-classification predicate (or load them into `tactical_shells` where appropriate).
  - `engine/ui/include/alamo/ui/galactic_hud.hpp` & `engine/ui/src/galactic_hud.cpp`: Store a vector of `extra_shells_` (every `Type=Shell` component in `table` not in the 5 core shells). In `GalacticHud::build()`, for each `ci` in `extra_shells_`: compute `const bool on = !(r ? r->hidden : c.hidden);` (where `GUI_Component_Visibility(name, bool)` already writes `r->hidden` & `r->script_visible` in `gui_script.cpp:80`), call `shell(ci, on)`, and mark its `<Dialog_Scene>` centering via the existing `hud_components.cpp:630` path.
  - Ensure `bm_frame` (`i_EOTH_Allies.alo`) participates in `extra_shells_` whenever `SabotagePanel` is not open, so script-shown `bm_frame` shells render their generic components (`Ally_Bubble_*`).
  - **Hit-test / overlay rule (`galactic_hud.cpp` + `hud_buttons.cpp`):** Do **not** register a blocking hit-box for a component that is currently blocked by `TUTORIAL_CLICK_GUI` or disabled-via-overlay when a lower-layer enabled button sits beneath it—and break equal-layer hit ties by higher shell bone `z` (`ShellBone::z` already extracted in `hud_shell.cpp`). Verify retail `0x2fbc70` pass-through semantics for disabled/non-interactive `TextButton`s so `disabled_faction_01` (`Base_Layer 8`, `z=2.52`) never swallows clicks meant for `faction_01` (`Base_Layer 7`, `z=9.49`).
- **Contract:** `Behaviour: none` (presentation / HUD only; sim CRCs and base-FoC goldens unchanged).
- **Tests:** Synthetic `alamo_ui_hud_tests` fixture with custom `Type=Shell` (`Hidden=True`, `Dialog_Scene=True`), toggled on/off by `GUI_Component_Visibility`, verifying bone placement, `shell_visibility()`, and stacked `enabled_*`/`disabled_*` click routing.

#### P0.2 — Retail `Neutralize_Hero` HUD Panel (`target_type_back` / `I_neutralize_hero.alo` + `h_0000..h_0501`)
- **Root Cause on `origin/main`:**
  - `engine/ui/src/gui_info_screens.cpp:103` implements `Neutralize_Hero` via the stand-in RC listbox `IDD_NEUTRALIZE_HERO_DIALOG` (`"name  price"`, sorted alphabetically with `std::stable_sort`). Zero code in `engine/` loads `target_type_back` or populates `h_0000..h_0501`.
  - This breaks `GenericPopup.lua` across both Thrawn's Revenge and Fall of the Republic (missing icons/art, Header/Body sorted alphabetically as clickable choices, `h_0000`/`h_0001` locks ignored, `STORY_CLICK_GUI h_0100` never emitted to unpause).
- **Engineering Design (Mod-Agnostic):**
  - Follow the exact `HudPanel` architecture already proven for `BlackMarketPanel`, `SabotagePanel`, and `CorruptionPanel` (`engine/ui/include/alamo/ui/hud_panels.hpp`, `engine/ui/src/hud_panels.cpp`).
  - Add `NeutralizeHeroPanel : HudPanel`:
    - Shell: `target_type_back` (`I_neutralize_hero.alo`, 46 bones: `frame_ALT0..3`, `h_0000..h_0501`, `h_name_00..`, `h_price_00..`, `h_close`, `h_title`, `text_hero`).
    - **Slot mapping (verify exact retail order against `legacy docs/re/GALAB_ABILITIES_RE.md §7.5` / `0x616740` before merging):** Populate `h_0000`, `h_0001`, `h_0100`, `h_0101`, ..., `h_0501` in retail candidate order (**not** alphabetical listbox order! Note TR spawns `option_table[1] = body`, `option_table[2] = header`, `option_table[3..] = options`, and expects header in `h_0000`, body in `h_0001`, options in `h_0100+`—confirm whether retail reverses or iterates the planet's hero list back-to-front so `header` lands in `h_0000` and `body` in `h_0001`!).
    - Render each slot's `icon_override` (`Icon_Name`), optional name (`h_name_NN`), price (`h_price_NN`, `"$ %d"`), and encyclopedia tooltip (`Text_ID` + `Encyclopedia_Text`).
    - On left-click of an enabled, unblocked slot `h_RRCC`:
      1. Emit `STORY_CLICK_GUI` with component name `"h_RRCC"` (triggers TR's `Lock_Unpause_Event1` → `UNPAUSE_GALACTIC`!), and
      2. Emit `HudAction::NeutralizeHero{candidate}` (triggers `GalacticSim` neutralization → `GameScoring::Galactic_Hero_Neutralized` → `Crossplot`).
    - Clicking `h_close` (or pressing `Esc`) closes the panel.
    - Respect `TUTORIAL_CLICK_GUI` blocks on `h_0000` / `h_0001` so header & body banners cannot be clicked.
  - `engine/apps/game/app/app_screens.cpp`: Open `NeutralizeHeroPanel` whenever `target_type_back` is present in `CommandBarComponents`; keep `IDD_NEUTRALIZE_HERO_DIALOG` only as a headless/missing-art fallback. Update `smoke_campaign` (`app_script.cpp:162`) to detect the open `NeutralizeHeroPanel` as well.
- **Contract:** `Behaviour: none` (UI presentation / input routing; `Neutralize_Hero` sim command unchanged).
- **Tests:** Synthetic `test_gui_screens_b.cpp` test verifying slot order, icon/cost/tooltip binding, `TUTORIAL_CLICK_GUI` lock on `h_0000`/`h_0001`, and dual emission of `STORY_CLICK_GUI h_0100` + `HudAction::NeutralizeHero`. Retail probe confirming exact candidate→slot ordering on FoC Underworld and TR `GenericPopup`.

#### P0.3 — Enforcing `DISABLE_EVENT` / `ENABLE_EVENT` (`TUTORIAL_CLICK_GUI`) in HUD Input
- **Root Cause on `origin/main`:**
  - `StorySession::reward_disable_event` (`engine/apps/sim/src/story_rewards_apply.cpp:435`) populates `StoryTutorialState::{all_allowed, allowed, blocked}` for `TUTORIAL_CLICK_GUI` (kind = 1), saves it, and hashes it—but **zero code in `engine/apps/game/` or `engine/ui/` reads it**.
- **Engineering Design (Mod-Agnostic):**
  - `engine/apps/sim/include/alamo/sim/story_session.hpp`: Add `bool is_gui_click_allowed(std::string_view component_name) const`:
    - If `all_allowed`: return `false` iff `blocked` contains `(kind == 1, name1 iequals component_name)`.
    - If `!all_allowed`: return `true` iff `allowed` contains `(kind == 1, name1 iequals component_name)`.
  - `engine/apps/game/app/app_input.cpp`: Before forwarding a **user-originated** `HudPointerEvent` to `galactic_hud` / `tactical_hud` / `hud_panels` (and before emitting `STORY_CLICK_GUI`), check `story->is_gui_click_allowed(component_name)`. If blocked, suppress the user click (and let hit-testing fall through to unblocked components underneath—see P0.1!).
  - **Critical distinction:** Tag clicks injected by `App::story_forced_clicks()` (`FORCE_CLICK_GUI`, `app_story_present.cpp:586`) with `bool forced = true` on `HudPointerEvent` so script-driven `FORCE_CLICK_GUI` calls **always bypass** `TUTORIAL_CLICK_GUI` user-input blocks (required by `GC_MasterScript_GCMenu.lua` calling `FORCE_CLICK_GUI` on `disabled_faction_01` and `enabled_Start_GC`).
- **Contract:** `Behaviour: none` (sim already stores and hashes `StoryTutorialState`; only host input gating changes).
- **Tests:** Unit tests in `test_hud_stage2.cpp` and `test_story_rewards.cpp` verifying `DISABLE_EVENT` blocks user click, `ENABLE_EVENT` re-enables it, `TUTORIAL_ALL` flips default mode, and `FORCE_CLICK_GUI` bypasses the user lock.

#### P0.4 — `HudButtons` `<Group>` + `<Tab>` + `<Toggle>` Radio Exclusivity
- **Root Cause on `origin/main`:**
  - `engine/ui/src/hud_buttons.cpp:146` only executes `if (c.toggle) r.selected = !r.selected;`. It completely ignores `c.tab` and `c.group`, breaking all 395 `<Toggle>False</Toggle><Tab>True</Tab><Group>...</Group>` buttons in `CommandBarComponents_TR.xml`, `Group=FilterBuilds` (`b_space_filter01..04`), and `Ally_Bubble_*` in `i_EOTH_Allies.alo`.
- **Engineering Design (Mod-Agnostic):**
  - `engine/ui/src/hud_buttons.cpp`: Extract a helper `apply_selection(uint32_t ci)` invoked on both user left-click and `forced` (`FORCE_CLICK_GUI`) left-click:
    - If `c.tab`: set `runtime_[ci].selected = true`. If `!c.group.empty()`, clear `runtime_[j].selected = false` for every other component `j != ci` whose `group` matches `c.group` (ASCII case-insensitive). *(Clicking an already-selected `Tab` keeps it selected, matching retail.)*
    - Else if `c.toggle`: flip `runtime_[ci].selected = !runtime_[ci].selected`; if it became `true` and `!c.group.empty()`, clear `selected` on matching group siblings.
  - Also ensure `App::story_forced_clicks()` (`app_story_present.cpp:586`) processes `FORCE_CLICK_GUI` even when a component's current `ButtonRuntime::disabled` is true or its bone isn't yet hovered (verify retail's `FORCE_CLICK_GUI` bypass of `enabled()` for overlay toggles like `disabled_faction_01`).
- **Contract:** `Behaviour: none` (HUD visual/button state only).
- **Tests:** `test_hud_stage2.cpp` cases covering `<Toggle>False</Toggle><Tab>True</Tab><Group>G</Group>` mutual exclusion, repeated click staying selected, `FORCE_CLICK_GUI` switching `enabled_X`/`disabled_X` pairs, and `Group=FilterBuilds`.

#### P0.5 — `LOAD_CAMPAIGN` `Reward_Param4` (Starting Tech Level Override)
- **Root Cause on `origin/main`:**
  - `engine/apps/game/app/app_session.cpp:639`: `[port] P4 (every player's tech level) is not applied (no shipped data sets it)`.
  - `GC_MasterScript_GCMenu.lua:1852-1858` explicitly writes `loadEvent.Set_Reward_Parameter(3, 4)` (Custom GC Progressive Era) or `5` (Custom GC Learner Mode).
- **Engineering Design (Mod-Agnostic):**
  - `engine/apps/sim/include/alamo/sim/story_session.hpp` (`StoryLoadCampaign`): add `int32_t tech_level = -1;`.
  - `engine/apps/sim/src/story_rewards_apply.cpp` (`reward_load_campaign`): parse optional `params[3]` via `atoi_text` when non-empty.
  - `engine/apps/game/include/alamo/game/session_spec.hpp` (`SessionChoice`, `SessionSpec`): add `int32_t starting_tech_override = -1;` (serialized in save metadata only when `>= 0`, preserving existing base-FoC save bytes).
  - `engine/apps/game/app/app_session.cpp` (`App::load_story_campaign`) & `engine/apps/game/src/game_session.cpp`: pass `lc.tech_level` into `GalacticSim` setup; when `>= 0`, override every player's starting tech level to `starting_tech_override` right after campaign initialization (matching retail `0x44a3f0` / `0x479320`).
- **Contract:** `Behaviour: none` for base FoC (never sets P4; base goldens unchanged). Declared behaviour change only for campaigns launched via `LOAD_CAMPAIGN` with P4 set.
- **Tests:** Synthetic story test in `test_story_rewards.cpp` + `test_game_session.cpp` verifying `LOAD_CAMPAIGN` with P4=4 sets every player's tech level to 4, while omitted P4 keeps campaign XML defaults.

---

### Priority 1 — Build Bar Scalability, Visual Verification & Multi-Faction / Skirmish Modes

#### P1.1 — Galactic Build Bar Horizontal Scrolling (`b_scroll_left` / `b_scroll_right`)
- **Root Cause on `origin/main`:** `engine/ui/src/galactic_hud.cpp:844` drops build options once a row's pads fill (`Strategic_Command_Bar_Buildable_Row_Count = 34`, i.e., 17 columns × 2 rows) and leaves `b_scroll_left` / `b_scroll_right` permanently hidden.
- **Engineering Design:** Add `int32_t build_scroll_ = 0;` per tab/planet selection in `GalacticHud` (reset to 0 when planet or space/land tab changes). Let `cols = max_pads / 2`. When either row has `> cols` options, show `b_scroll_left` (enabled if `build_scroll_ > 0`) and `b_scroll_right` (enabled if `build_scroll_ + cols < max_row_len`), advancing/retreating `build_scroll_` on click and slicing each row from `build_scroll_`. Base FoC never exceeds 13 columns per row, so base-FoC visuals stay identical.
- **Contract:** `Behaviour: none` (HUD presentation only).

#### P1.2 — Tactical Build Bar Beyond 6 Slots (`Build_00..05` vs `Tactical_Command_Bar_Buildable_Row_Count = 24`)
- **Root Cause on `origin/main`:** `engine/ui/include/alamo/ui/tactical_hud.hpp:643` hard-codes `std::array<int32_t, 6> buy_component_` (`Build_00..05`) with 6 hardcoded `kBone[6]` offsets, clamping PR `#1401`'s `Tactical_Command_Bar_Buildable_Row_Count` (24 in TR) to 6. Meanwhile TR's skirmish starbases/factories/pads define 10–131 faction–unit build entries (`Skirmish_Merchant_Dock`, `GroundWar`, `Flagship_Mode`).
- **Engineering Design:** Check retail's tactical starbase/structure build-bar path (`0x31be00`, cited in `#1401`) to confirm how retail displays >6 build options on starbases/factories vs 6-slot build pads (`i_build_buttons.alo` vs pagination/extra rows). Implement dynamic slot discovery + pagination (scroll arrows or multi-row layout matching retail `0x31be00`) so every buildable option up to `Tactical_Command_Bar_Buildable_Row_Count` is reachable in tactical skirmishes.
- **Contract:** `Behaviour: none` (HUD presentation only).

#### P1.3 — Mod-Overridden `kHot[]` Shader Policy & By-Eye Verification
- **Empirical Finding (Already Completed):** Our FXO bytecode/string audit proved that of TR's 10 loose shaders overlapping `kHot[]`:
  - **4 are instruction-identical** to base FoC (`MESHGLOSS`, `MESHGLOSSCOLORIZE`, `TREE`, `RSKINGLOSS`).
  - **6 differ only by D3DX preshader chunks (`PRES`/`PRSI`) and 3ds Max viewport techniques (`max_viewport`/`sph_t0`)** from Petroglyph's 2017 Steam shader recompile (`AlamoEngine.fx` dated `2017/03/22`).
  - TR's genuinely custom shaders (`MESHBUMPSPECCOLORIZE.FXO`, `MESHBUMPLIGHT.FXO`) are **not** in `kHot[]` and already translate and compile cleanly via Track-B with 0 issues.
- **Engineering Design:**
  - **Step 1 (Verification):** Render side-by-side by-eye shots of a TR capital ship (`MESHBUMPCOLORIZE` + `MESHBUMPSPECCOLORIZE`) and TR planet (`PLANET.FXO`) comparing `kHot[]` built-ins vs forced Track-B translation and retail screenshots.
  - **Step 2 (General Mod-Ecosystem Rule):** If by-eye comparison shows any visual delta on TR—or to future-proof TR updates and EAW-Remake—add a `--prefer-mod-shaders` / automatic rule in `engine/materials/src/effect_loader.cpp`: when an effect resolves from a mod layer (`Layer::mod >= 0`) **and** its non-metadata shader instructions differ from base FoC, bypass `kHot[]` and use Track-B translation (base FoC remains 100% on fast `kHot[]` built-ins). Requires amending `docs/DECISIONS.md "Retail shaders are translated at run time"`.

#### P1.4 — Multi-Faction HUD Styling & Special Game Modes (`Flagship_Mode`, `Ground_War`, `InstantAction`, `Survival`)
- **Audit Target:**
  - Verify `GameUi::set_faction` (`game_ui.cpp:209`) across all 10+ playable TR factions (Pentastar, Eriadu, Maldrood, Zsinj, CSA, EotH, Hapes, Hutts, Imperial Proteus) for shell `_ALT` texture selection and faction colors.
  - Verify `SkirmishBuyOptions::multiplayer_list_only` (`docs/MODS.md` interim mod-only rule) on TR's standard skirmish, **Flagship Mode**, and **Ground War** maps.
  - Run automated smoke checks on TR's **InstantAction** (`Campaign_InstantAction_Empire`) and **Survival** (`Campaign_Survival_EMPIRE`) campaigns (which are `Is_Listed=True`!).

---

### Priority 2 — Closing Deferred `[port]` Simulation Mechanics

Four mechanics used by TR were closed as `[port]` stubs/partial implementations on `origin/main` to clear G3 static blockers:

| # | Mechanism | `origin/main` State | TR Usage | Engineering Plan | Sim Contract |
| --- | --- | --- | --- | --- | --- |
| **P2.1** | **`Stay_In_Transport` ground hero garrisoning** (`Can_Contain_Heroes_During_Ground_Battle`) | `#1358` selects the best holder structure, `[port] the unit stays on the field` | 5 ground structure templates (`Templates_Ground_Structures.xml`) | Implement retail `0x2a00b0` ground-battle garrison insertion for `Stay_In_Transport` heroes into the chosen structure's garrison slots; cover in save/CRC and unit tests | `Behaviour: changed` (base FoC goldens checked; retail-parity fix) |
| **P2.2** | **`HARASS` tactical behaviour** (`Harass_Enemy_Exclusion_Range`) | `#1357` reads tag & computes harass point, `[port] no service yet` | `Partisan_Ground_Master.xml` ground units | Implement general `HARASS` behaviour service matching retail `0x58dd10` exclusion-range/harass-point rules | `Behaviour: changed` (only affects units with `HARASS` behaviour) |
| **P2.3** | **`GameObjectWrapper.Get_AI_Power_Vs_Unit`** | `#1405` excluded EmmyLua doc stub; `ScriptCombatHooks::ai_power_vs` still unset (`M = 1 [port]`) | Available to TR submods & future EaWX tactical AI | Wire `ScriptCombatHooks::ai_power_vs` in `battle_script_hooks.cpp` to `CombatSystem`'s armor/damage-type contrast lookup; promote binding from `partial` → `full` | `Behaviour: none` for base FoC (no vanilla script calls it) |
| **P2.4** | **Deferred stubs audit** (`Manual_Hardpoint_Firing_Cooldown_Secs` `#1345`; 4 movement `GameConstants` `#1369`) | Read into structs; `[port]` unused | `GameConstants.xml` sets custom values | Validate during Phase 4 retail differential runs; implement only where Tier-1/Tier-2 traces show divergence | Deferred to G4 evidence |

---

### Priority 3 — True G4 Retail Differential Parity & Deep Runtime Verification (`#79`, `#703`, `#704`)

Passing one 5,400-tick space skirmish (`tr_space`) is necessary for `#704`, but **insufficient** to guarantee that Thrawn's Revenge's defining systems (EaWX DeepCore plugins, `Crossplot` persistence across battles, ground companies, SSD combat, and `GCMenu_Rebel`) behave like retail.

#### 3.1 Proposed 5-Scenario TR Verification Matrix

| Scenario ID | Host & Mode | Duration / Seeds | What It Verifies |
| --- | --- | --- | --- |
| `tr_space` *(exists, `#1395`/`#1416`)* | `tools/parity` (`_MP_SPACE_FIERY`, Empire vs Rebel AI) | 5,400 ticks × 4+ seeds vs retail probe kit (`#703`) | Space combat damage/losses, credits, AI build mix, fighter reserve spawns (`FighterSpawn.lua`), `Multilayer.lua` Z-height |
| `tr_land` *(new)* | `tools/parity` (`_MP_LAND_BLOOD_GULCH`) | 5,400 ticks × 4+ seeds vs retail | Ground companies (`CompanySpawn`), artillery, bunkers/hero garrisons (P2.1), `HARASS` (P2.2), land AI build/attack cadence |
| `tr_galactic_thrawn` *(new)* | `tools/parity` (`Thrawn_Empire`, `--story --scoring --object-scripts`) | 9,000+ ticks vs retail | DeepCore 40-plugin lifecycle, Influence/Infrastructure/Upkeep/Legitimacy numbers, story event firing frames, AI fleet expansion & shipyard upgrades |
| `tr_gc_battle_loop` *(new headless integration test)* | `alamo_headless --economy --story --scoring --battles fight` + `--save-session` | 3,600+ galactic ticks spanning ≥2 real space & land battles + mid-battle & post-battle save/load | End-to-end `Crossplot` persistence across Galactic → Tactical → Galactic: `PersistentDamageTactical` ↔ `persistent-damage-galactic` (including hardpoint-targeted `Take_Damage`), `Boarding.lua` ↔ `BoardingHandler` ↔ `boarding-listener`, `SingleUnitRetreat.lua`, `TacticalCrewHandler`, `HeroSwap`, and bit-identical save/load across mode transitions |
| `tr_gcmenu_smoke` *(new `alamo_game --smoke`)* | `alamo_game --smoke --hidden --audio null` starting in `GCMenu_Rebel` | Automated UI script | Opens `GCMenu_Rebel`, verifies all 8 `Shell`s load & toggle, clicks Progressives/Historicals/Infinities tabs (`<Tab>`/`<Group>`), verifies `TUTORIAL_CLICK_GUI` locks reject clicks on disabled factions, launches an `Is_Listed=False` campaign via `LOAD_CAMPAIGN` (plus Custom GC with `Reward_Param4`), resolves a `GenericPopup` via `target_type_back` (`h_0100`), and toggles EotH's `special_button_25` & `bm_frame` |

#### 3.2 Visual & Audio By-Eye Parity Pass
Capture screenshots and audio logs (`ALAMO_AUDIO_LOG`) from `alamo_game` and compare side-by-side against retail captures on:
1. `GCMenu_Rebel` main screen & submenus (`s_shield_24`, `s_shield_41..47`).
2. `GenericPopup` (`target_type_back` / `I_neutralize_hero.alo` + `h_0000..h_0501`) with artwork, locked header/body, and option tooltips.
3. Galactic HUD with `CategoryFilter` tabs, 34 build pads, `b_scroll_left/right`, holocron `Add_Dialog_Text` panels, and EotH `i_EOTH_Govt_Menu.alo` + `i_EOTH_Allies.alo`.
4. SSD space battle (`Viscount_Star_Defender` 168 hardpoints vs `Executor` 161 hardpoints + carrier fighter swarms + `Multilayer.lua` verticality + `MESHBUMPSPECCOLORIZE` / `PLANET` shaders).

---

### Priority 4 — Scale Performance, VRAM Streaming, Saves & Submod Ecosystem

#### P4.1 — 175-Planet Late-Game Tick Spikes (`FullLarge_Era_1_Empire`) & 168-Hardpoint SSD Stress
- **Measured Baseline (this audit):**
  - `FullLarge_Era_1_Empire` (175 planets, 21 AI slots, 900 ticks, 4 workers): **mean 0.384 ms, p50 0.109 ms, p99 2.291 ms** (well inside the 16.7 ms p99 budget), **but 2 ticks exceeded 33.33 ms**:
    - `frame 747`: **94.221 ms** (`gal.sim = 94.149 ms`)
    - `frame 164`: **36.377 ms** (`T13.end_tick / jobs.for_wait = 36.268 ms`)
  - **Likely hotspot:** `AllPairsMatrices` (`engine/galactic/src/all_pairs.cpp`) already uses per-target reverse Dijkstra (`RadixHeap`) rather than dense Floyd-Warshall, so a 94 ms `gal.sim` spike and 36 ms `jobs.for_wait` spike on 175 planets × 21 AI slots point to either a synchronous `gal.sim` pass over all 175 planets / 3,502 routes / 19,088 types or all 21 un-staggered AI players (`GalacticAiConfig::stagger = false`) hitting background-job join barriers on the same tick.
- **Proposed Fix (Tier-3 — requires focus exception or post-G4 scheduling):**
  - Instrument `gal.sim` sub-zones on `FullLarge_Era_1_Empire` around frames 164 and 747 to isolate the exact serial hotspot before changing code (per `docs/DECISIONS.md "Performance goal": measure first`), then move or amortize the spike off the main sim tick with bit-identical CRCs across worker counts.
  - Add a dedicated headless stress benchmark for **168-hardpoint SSD combat** (`Viscount_Star_Defender` vs `Executor` + fighter reserves) verifying p99 < 16.7 ms and max < 33.3 ms.

#### P4.2 — 25 GB Mod Asset Streaming & Long-Session VRAM Ceiling
- TR ships 13.85 GB `.dds` + 7.82 GB `.alo` (~15× base FoC). Add a multi-battle GPU memory soak test (10 consecutive Space/Land battles across distinct planets and faction rosters in `alamo_game`) verifying `GpuCache` eviction keeps VRAM bounded on 8 GB GPUs with zero leaks or stalls.

#### P4.3 — Saves Across TR Patches & Companion Submods
- **Mod-update saves:** Add a regression test exercising `#144` `TypeRemapScope` on a TR-shaped mod fixture (simulated TR 3.5 → 3.5.1 patch adding/reordering unit types) confirming `Load anyway` succeeds cleanly and clearly reports any removed types.
- **Submod corpus:**
  - Re-run `run_corpus.py --only 2083545253:subA` (**TR Shield Pierce Submod**) to promote it from G2 → **G3** now that `#1409` cleared the shared honour gaps.
  - Keep version-mismatched submods (`2498889654` Infinite Unit Cap, `3489753581` standalone faction data) cleanly flagged in the picker and Command Center (`--conflicts` / unresolved variant diagnostics).
  - Confirm TR's offline `Data\ShipNames\` randomizer (`_Randomiser for ship names.bat`) coexists cleanly with the port's `[port]` Fleet & Ship Names feature (`docs/DECISIONS.md "Fleet and ship names"`).

---

## 4. Concrete PR Slicing & Phased Rollout Plan

Each PR is small, single-concern, independently testable, and ships with synthetic CTest coverage plus local `retail`/`vulkan` evidence where applicable:

| Phase | PR Slice | Target Files | `Behaviour:` | Acceptance Gate |
| --- | --- | --- | --- | --- |
| **Phase 1: Interactive UI Parity** | **PR 1:** `HudButtons` `<Tab>`/`<Group>` radio exclusivity + `forced` click flag (P0.4) | `engine/ui/include/alamo/ui/hud_buttons.hpp`, `engine/ui/src/hud_buttons.cpp`, `engine/ui/tests/test_hud_stage2.cpp` | `none` | `<Toggle>False</Toggle><Tab>True</Tab><Group>G</Group>` switches on click & `FORCE_CLICK_GUI`; `dev.cmd check` passes |
| | **PR 2:** `TUTORIAL_CLICK_GUI` click-gate enforcement + pass-through (P0.3) | `engine/apps/sim/include/alamo/sim/story_session.hpp`, `engine/apps/game/app/app_input.cpp`, `app_story_present.cpp`, `test_hud_stage2.cpp` | `none` | Blocked components reject user clicks & pass through to underlying buttons; `FORCE_CLICK_GUI` bypasses user lock |
| | **PR 3:** Data-driven `Type=Shell` loading, `GUI_Component_Visibility` shell toggling & `bm_frame` coexistence (P0.1) | `engine/apps/game/app/game_ui.cpp`, `engine/ui/src/galactic_hud.cpp`, `engine/ui/src/hud_shell.cpp`, `test_hud_stage2.cpp` | `none` | All 9 TR custom shells + `bm_frame` load & toggle via `GUI_Component_Visibility`; bone-Z hit tie-breaking verified |
| | **PR 4:** `LOAD_CAMPAIGN` `Reward_Param4` starting tech level (P0.5) | `story_session.hpp`, `story_rewards_apply.cpp`, `session_spec.hpp`, `app_session.cpp`, `game_session.cpp`, `test_story_rewards.cpp` | `none` (base FoC) / declared (P4 callers) | Custom GC Progressive (`P4=4`) & Learner (`P4=5`) set starting tech levels; base FoC saves/goldens byte-identical |
| | **PR 5:** Retail `NeutralizeHeroPanel` (`target_type_back` / `h_0000..h_0501`) (P0.2) | `engine/ui/include/alamo/ui/hud_panels.hpp`, `hud_panels.cpp`, `app_screens.cpp`, `app_script.cpp`, `test_gui_screens_b.cpp` | `none` | `GenericPopup.lua` renders artwork, locks `h_0000`/`h_0001`, emits `STORY_CLICK_GUI h_0100` + `NeutralizeHero`; retail slot order verified |
| | **PR 6:** `tr_gcmenu_smoke` UI smoke & by-eye capture | `engine/apps/game/app/app_script.cpp`, `docs/evidence/` | `none` | Automated live UI flow: `GCMenu_Rebel` → pick Progressive/Custom → `LOAD_CAMPAIGN` → `GenericPopup` → EotH menu |
| **Phase 2: Build Bars, Shaders & Modes** | **PR 7:** Galactic `b_scroll_left/right` pagination (P1.1) | `engine/ui/include/alamo/ui/galactic_hud.hpp`, `galactic_hud.cpp`, `test_hud_stage2.cpp` | `none` | Overflow build rows scroll cleanly; base FoC keeps scroll buttons hidden |
| | **PR 8:** Tactical build bar >6 slots / pagination per retail `0x31be00` (P1.2) | `engine/ui/include/alamo/ui/tactical_hud.hpp`, `tactical_hud.cpp`, `test_hud_stage2.cpp` | `none` | TR skirmish starbases/factories/pads expose all options up to `Tactical_Command_Bar_Buildable_Row_Count` (24) |
| | **PR 9:** Shader by-eye audit + optional Track-B routing for mod-altered `kHot[]` (P1.3) + multi-faction/special modes verification (P1.4) | `engine/materials/src/effect_loader.cpp` (if needed), `docs/DECISIONS.md` (if amended) | `none` | By-eye parity on TR ships & planets; Flagship Mode, Ground War, InstantAction, Survival verified |
| **Phase 3: Sim Completeness & Battle Loop** | **PR 10:** `Stay_In_Transport` ground hero garrisoning (P2.1) | `engine/apps/sim/src/tactical_battle*.cpp`, `engine/tactical/garrison/` | `changed` (retail parity) | Heroes garrison inside `Can_Contain_Heroes_During_Ground_Battle` structures; deterministic save/CRC |
| | **PR 11:** `HARASS` tactical behaviour service (P2.2) | `engine/tactical/`, `engine/apps/sim/` | `changed` (units with `HARASS`) | Partisan units execute harass exclusion-range behaviour; unit tests pass |
| | **PR 12:** Wire `ScriptCombatHooks::ai_power_vs` (P2.3) + `tr_gc_battle_loop` integration test | `engine/apps/sim/src/battle_script_hooks.cpp`, `engine/lua/src/binding_table.inc`, `tools/modcorpus/` | `none` (base FoC) | `Get_AI_Power_Vs_Unit` moves `partial` → `full`; GC → Space/Land → GC loop + mid/post-battle save/load passes with 0 Lua errors |
| **Phase 4: G4 Parity & Playtest** | **PR 13:** Retail probe runs (`#703`) + expanded parity scenarios (`tr_space`, `tr_land`, `tr_galactic_thrawn`) (`#704`) + maintainer playtest → **G4** | `tools/parity/scenarios.json`, `tools/modcorpus/corpus.json`, `docs/MODS.md` | `none` | All TR parity scenarios inside retail Tier-1/Tier-2 bounds; maintainer skirmish + GC playtest signed off; TR graded **G4** |
| **Phase 5: Scale & Submods** *(Tier-3)* | **PR 14:** Profile & smooth 175-planet `FullLarge` `gal.sim` / `jobs.for_wait` spikes + 168-hardpoint SSD stress benchmark (P4.1) | `engine/galactic/`, `engine/ai/`, `tools/benchmark/` | `none` (bit-identical CRCs) | 0 ticks > 33.3 ms on `FullLarge_Era_1_Empire` and Viscount vs Executor battle |
| | **PR 15:** Multi-battle VRAM soak check (P4.2) + TR Shield Pierce (`2083545253:subA`) to G3 + TypeRemap save test (P4.3) | `engine/render/`, `tools/modcorpus/corpus.json` | `none` | Bounded VRAM across 10 battles; `2083545253:subA` grades G3 |

---

## 5. Risk Register & Mitigations

| Risk | Likelihood | Impact | Mitigation |
| --- | --- | --- | --- |
| **Stacked `disabled_*` / `enabled_*` buttons in `GCMenu_Rebel` steal clicks from `faction_01` / `era_01` / `Start_GC`** | High (confirmed co-located bones: `Base_Layer 8` over `7`) | High (menu unclickable) | Enforce `TUTORIAL_CLICK_GUI` pass-through + bone `z` tie-breaking in PR 2/3, and gate with `tr_gcmenu_smoke` (PR 6) |
| **Wrong candidate→slot ordering in `NeutralizeHeroPanel` puts `BODY` in `h_0000` and `HEADER` in `h_0001`** | Medium (TR spawns `[1]=body, [2]=header`) | High (locks wrong banner) | Confirm retail `0x616740` candidate iteration order against `StarWarsG.exe` / probe kit before finalizing PR 5 |
| **`GameUi::init` startup RAM/VRAM spike if all 28 `Type=Shell` `.alo`s upload eagerly** | Medium | Low–Medium | Lazy-load / lazy-upload non-core `Type=Shell` models on first visible frame in PR 3 |
| **Retail probe runs (`#703`) remain blocked by Steam shell launch issue** | High (currently open) | High (delays Phase 4 G4) | Phases 1–3 are 100% unblocked and deliver full interactive TR 3.5 playability immediately; Phase 4 runs as soon as Steam probe launching is restored |
| **Base-FoC regression from HUD / `NeutralizeHeroPanel` / `Stay_In_Transport` changes** | Low–Medium | High | Every PR runs `dev.cmd check` (259+ synthetic tests + golden behaviour CRCs) and local `dev.cmd suite retail` / `vulkan` with base-FoC goldens byte-identical |

---

## 6. Decisions Needed for Review

1. **Approve Phase 1–4 Execution Order:** All items in Phases 1–4 are Tier-1/Tier-2 general FoC mechanisms covered by `docs/DECISIONS.md "Mod support: exception to the current focus"`. Confirm starting with **Phase 1 (PRs 1–6)** so TR 3.5's `GCMenu_Rebel`, `GenericPopup`, and EotH UI work end-to-end in `alamo_game`.
2. **Confirm `NeutralizeHeroPanel` Replacement (PR 5):** Confirm replacing the stand-in RC listbox `IDD_NEUTRALIZE_HERO_DIALOG` with retail's `target_type_back` (`I_neutralize_hero.alo`) + `h_0000..h_0501` HUD panel whenever `target_type_back` exists in `CommandBarComponents` (applies cleanly to both base FoC Underworld and mods).
3. **Confirm G4 Parity Scope for Thrawn's Revenge (Phase 4):** Confirm expanding TR's G4 parity bar beyond `tr_space` to include `tr_land`, `tr_galactic_thrawn`, and `tr_gc_battle_loop` (recommended so TR's EaWX galactic/crossplot/battle-persistence loop is verified, not just one space skirmish).
4. **Decide Phase 5 Timing (Tier-3 Scale Hardening):** Should PR 14 (profiling and smoothing the 94 ms `gal.sim` / 36 ms `jobs.for_wait` spikes on 175-planet `FullLarge_Era_1_Empire` and adding the 168-hardpoint SSD stress benchmark) and PR 15 (10-battle VRAM soak check) receive a targeted Tier-3 focus exception now, or wait until after G4?
5. **Confirm `kHot[]` Shader Policy (PR 9):** Since our bytecode audit confirmed TR's 10 overlapping `kHot[]` shaders are 2017 Steam preshader recompiles (while TR's custom shaders `MESHBUMPSPECCOLORIZE` and `MESHBUMPLIGHT` already run on Track-B), confirm doing a by-eye check first and only amending `docs/DECISIONS.md "Retail shaders are translated at run time"` if a real visual delta is observed on TR or another reference mod.

---

**References:** `docs/MODS.md`, `docs/DECISIONS.md` (*Mod support: exception to the current focus*, *Retail shaders are translated at run time*, *Current focus: parity tiers 1 and 2 only*), `docs/SIMULATION.md`, `docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md`, GitHub issues `#78`, `#79`, `#698`, `#703`, `#704`, PRs `#1357`, `#1358`, `#1395`, `#1401`, `#1402`, `#1404`, `#1405`, `#1409`, `#1416`.
