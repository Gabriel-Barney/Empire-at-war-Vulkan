# Interactive Roadmap Audit Report (revision 4)

**Audited:** 2026-12-01 against `Gabriel-Barney/Empire-at-war-Vulkan` (`origin/main` at `d7582f05`, live GitHub snapshot of 516 issues: 109 open, 407 closed / 36 closed `not_planned`).  
**Scope:** [flow.json](../roadmap/flow.json), [index.html](../roadmap/index.html), [roadmap_flow.py](../../tools/roadmap_flow.py), [DECISIONS.md](../DECISIONS.md), all 516 GitHub issues, live [check_tag_ledger.py](../../tools/lint/check_tag_ledger.py) gaps, [corpus.json](../../tools/modcorpus/corpus.json), and recent `git log` commits.  
**Self-contained:** Supersedes rev1, [rev2](interactive-roadmap-audit-2026-12-01-rev2.md) and [rev3](interactive-roadmap-audit-2026-12-01-rev3.md).
**Verification:** rev3 reported every number and finding as verified. An independent second pass on 2026-12-01 confirmed the scorecard counts, Findings 1 to 5, the `#711`/`#716`/`#879` items, and the `index.html` and `flow.json` line citations. It did **not** repeat four things, which rest on rev3's check alone: the "22 of 25" count in Finding 11, the per-issue table in Finding 6, the path list in Finding 12, and the claim that `#717`/`#718` document an `App` test boundary.

## What changed from revision 3

| Change | Why |
| --- | --- |
| One exclusion label (`chart-exclude`) replaces `status-log` plus `tracker` | rev3 had two labels with two mechanisms: `#41` lost its roadmap label, `#794` kept it. An excluded issue that keeps its `roadmap:*` label is still "on the chart" by the page's own test, so `unsorted` needs no change and one rule covers both cases. |
| The exclusion applies to five issues, not ten | `#73`, `#77`, `#78`, `#79` and `#100` each have acceptance criteria no child ticket closes (listed in Finding 8). Excluding them would let `UIART`, `MCX2`, `MCX6` or `SIMP` show done with that work open. |
| `#717`/`#718` box choice is stated as a judgement call | Both bodies name their parent as `#77` via `#688`, which is `MCX2`. rev3 assigned `UIART` without saying it broke its own parent-box rule. |
| The header no longer claims every finding is verified | See **Verification** above. |
| Scorecard says 7 wrong `ready-for-agent` labels | rev3 said "5–7"; Finding 3 lists exactly seven. |
| Batch 3 decision 1 (`#688`) carries a recommendation | Accepting the `App` boundary and closing is the cheaper option unless those two hooks are moving anyway. |

---

## 1. Scorecard

| Metric (matching [index.html](../roadmap/index.html)) | Current Value | Verdict |
| --- | --- | --- |
| Schema check (`python -I tools/roadmap_flow.py check`) | 43 boxes, well formed, 0 cycles | **Pass** |
| `roadmap:*` labels vs `flow.json` | 43/43 matched, 0 orphaned, 0 multi-box | **Pass** |
| Open issues not on the chart | **0** of 109 | **Pass** |
| Reported current stage | **Stage 0 · Foundations** (`5/6` boxes) | **Broken:** held there by evergreen CI log `#41` |
| Boxes done | **21 / 43** (49%) | **Skewed:** `#41` holds `PROC` open; `#794` holds `ARCH0` open |
| Tasks on chart | **646 / 884** (73%) | **Skewed:** 114 closed issues lack `roadmap:*`; 4 pure index issues (`#689`, `#690`, `#794`, `#909`) add to the counts |
| Closed issues without `roadmap:*` | **114 / 407** (28%) | **Distorts progress:** `MCX2` renders as `0/56` ("Not started") |
| Open issues by tier | `T1`: 58, `T2`: 8, `T3`: 30, untiered: 13 (4 `[no tier]`, 9 missing prefix) | **Needs cleanup:** `#562` (`ready-for-agent` T1 UI) is hidden from "Most important" |
| Open issues by role | `ready-for-agent`: 50, `ready-for-human`: 44, `needs-info`: 13, `needs-triage`: 1 (`#879`), none: 1 (`#41`) | **Action needed:** 7 `ready-for-agent` issues are traps or design-blocked (Finding 3) |
| Open issues by category | `enhancement`: 103, `bug`: 5, none: 1 (`#41`) | **Mostly clean** |
| Live tag-ledger gaps (base FoC, `check_tag_ledger.py --gaps`) | **205:** render 109, ui 83, movement 6, tactical 4, ai 3, audio **0** | **Verified** |
| Open pull requests | **0** | **Clean** |

---

## 2. Findings

### P0: Actively Misleading Users or Agents

#### 1. Evergreen CI status log `#41` traps Stage 0 as the "Current stage"
- `#41` (*Nightly checks: last passing*) is the only open issue in `PROC` (Stage 0) and the only open issue in the repository missing both a role and a category label (`labels: ['roadmap:PROC']`).
- [index.html](../roadmap/index.html) marks the first stage with an unfinished box as current (lines 435–446). Because `#41` is a bot-updated status table that never closes, `PROC` stays `active`, locking the top bar and **Now** button onto **Stage 0 · Foundations** instead of **Stage 2 · Finish the core systems**.
- **Important trap to avoid:** Simply removing `roadmap:PROC` from `#41` without touching [index.html](../roadmap/index.html) moves `#41` directly into `"Not on the chart"` (lines 465, 571), flipping the counter from `0` to `1` and prompting future triage to re-attach `roadmap:PROC`.
- **Fix:** Add the `chart-exclude` label (Finding 8) to `#41` and **keep** `roadmap:PROC` on it. [index.html](../roadmap/index.html) skips `chart-exclude` issues when filling boxes, so `PROC` and Stage 0 finish; `#41` still has a known box, so `"Not on the chart"` stays `0` with no change to `unsorted`.

#### 2. `MCX2` renders as "Not started (`0/56`)" despite 9 completed child tickets
- **Zero** closed issues carry `roadmap:MCX2`, so `MCX2` displays `0/56` ("Not started" / "Can start now") on the chart.
- Nine completed tag-ledger tickets belong to `MCX2` and lack `roadmap:MCX2`: `#691`, `#710`, `#713`, `#714`, `#715`, `#722`, `#723`, `#763`, `#767` (plus `#686` closed `not_planned`).
- The same gap affects `MCX6` (4 completed `#78` children lack `roadmap:MCX6`: `#692`, `#694`, `#695`, `#702`) and `UIART` (closed `#717` and `#718` — tactical HUD switches that also closed 2 audio ledger rows — plus 7+ other completed `UIART` children). Across the repo, **114 of 407 closed issues (28%)** have no `roadmap:*` label.
- **Fix:** Backfill `roadmap:MCX2` onto `#691`, `#710`, `#713`, `#714`, `#715`, `#722`, `#723`, `#763`, `#767` and `roadmap:MCX6` onto `#692`, `#694`, `#695`, `#702`.
- **`#717`, `#718` are a judgement call.** Both bodies name their parent as `#77` via `#688`, which puts them in `MCX2` by the parent-box rule used for every other backfill here. Their content is tactical HUD features (orbital bombardment targeting, the super weapon fire button), which reads as `UIART`. Recommended: `roadmap:UIART`, because the box should describe the work done, with the two closed ledger rows already credited through `#688`. Pick one; do not leave them unlabelled.

#### 3. `ready-for-agent` labels that invite duplicate, out-of-focus, or design-blocked work
Every issue below was verified against live GitHub labels, issue comments, and repository code:

| Issue | Box | Verified Problem | Action |
| --- | --- | --- | --- |
| `#689`, `#690` | `MCX2` | Split parent trackers whose work already lives in `#722`–`#734` (2 closed, 11 open `ready-for-agent`). Leaving `ready-for-agent` on the parents invites agents polling GitHub to re-split or duplicate child work. | **Mandatory:** Relabel `ready-for-human` (matching `#73`, `#77`, `#78`, `#79`, `#909`), check off criterion 1 ("split recorded"), and update gap counts (UI: 83, Render: 109). |
| `#688` | `MCX2` | Criterion 1 is met (`check_tag_ledger.py --gaps --group audio` is **0**). For criterion 2 ("audio-event test per row"): **`SFXEvent_Cough_Override` IS tested** (`test_cough_event()` in `engine/apps/game/tests/test_game_audio_host.cpp:595` and `engine/tactical/abilities/tests/test_abilities_common.hpp:1300-1329`, PR `#737`). **`SFXEvent_Bombard_Cancelled`** (`app_input.cpp:1436`, PR `#743`/`#717`) and **`TSW_SFXEvent_GUI_Bttton_Press`** (`app_input.cpp:1485`, PR `#750`/`#718`) lack tests specifically because both still live inside executable-only `App` (`App::bombard_end`, `App::tsw_press`), which no synthetic CTest links. | Check off criterion 1, rewrite body to reflect only the 2 `App`-hosted rows, and relabel `ready-for-human` until Batch 3 decision 1. Recommended there: accept the `App` boundary and close `#688`. |
| `#132` | `OPT` | `[T3]` performance target (`W7 / W0 <= 0.6`, measured `0.637`). Outside the standing focus ([DECISIONS.md](../DECISIONS.md), "Current focus: parity tiers 1 and 2 only"); the focus lift was only for the 2026-11-27 run, and two attempted cuts made W7 slower and were reverted. | Relabel `ready-for-human`, or close in Batch 3 accepting `0.637`. |
| `#712` | `MCX2` | Comment 1 confirms the port has no land time-sliced tracking layer and explicitly recommends marking `LandObjectTrackingInterval` / `LandObjectTrackingTreeCount` `out_of_scope` ("Not changed in this lane run. It is left for that decision."). | Relabel `ready-for-human` (decision in Batch 3). |
| `#711` | `MCX2` | Comment 0 notes all 6 installed mods use FoC's default (`10`). Comment 1 confirms the port has no persistent space coordinator and recommends a 5-slice flag-gated design the size of `#710`. | Relabel `ready-for-human` until split/scope is approved (Batch 3). |
| `#716` | `MCX2` | Comment 0 confirms the port does not draw `st_grab_bar` / `st_health_bar` (using a `[port: Gabriel]` stand-in) and needs a HUD design decision before porting retail's dogfight grid. | Relabel `ready-for-human` (decision in Batch 3). |

---

### P1: Chart Accuracy, Graph Semantics & Codebase Drift

#### 4. Tracker `#794` holds `ARCH0` open and blocks `ARCH4`
- All 8 real `ARCH0` tickets (`#795`–`#801`, etc.) are closed; `#794` (*Architecture improvement roadmap*) is the sole open issue in `ARCH0`.
- Because `ARCH0` has solid edges to `ARCH2`, `ARCH3`, and `ARCH4`, keeping `#794` counted in `ARCH0` prevents `ARCH0` from finishing and keeps `ARCH4` (`#879`) out of `"Can start now"`.
- **Fix:** Add `chart-exclude` to `#794` and keep `roadmap:ARCH0` (Finding 8). `#794` has no checkboxes of its own, so nothing is hidden. Do **not** strip `roadmap:ARCH0`, or `#794` lands in `"Not on the chart"`.

#### 5. Honest reopened-prerequisite states (`ARCH1 -> ARCH2` and `MOVE -> OPT`)
- **`ARCH1 (active) --solid--> ARCH2 (done)`:** `#926` (*Galactic fleet picking and drag-to-move*, `ready-for-agent`) was added to `ARCH1` after `ARCH2` finished. `ARCH1` is titled *"A1 Tactical HUD path out of App"*, whereas `#926` is galactic input.
- **`MOVE (active) --solid--> OPT (active)`:** `#905` (*Land flyers: retail's strafing attack run*, `bug`, `ready-for-agent`) reopened `MOVE`, which sets `OPT.start = false` (excluding `OPT` from `"boxes can start now"` and lowering `OPT` issues in "Most important").
- **Recommendation:** Leave **both** edges solid. Do not relax graph edges to hide late or reopened tickets. For `#926`, decide in Batch 3 whether it stays in `ARCH1` (optionally broadening `ARCH1`'s title) or moves to another box.

#### 6. Open issues whose bodies, titles, or checkboxes lag `main`
Verified against `git log`, `check_tag_ledger.py --gaps`, and [corpus.json](../../tools/modcorpus/corpus.json):

| Issue | Box | Verified State on `main` | Stale on the Issue |
| --- | --- | --- | --- |
| `#75` | `UIART` | PR `#793` (`6cbba6f6`, 2026-11-29) fixed **6 of 7** defects (saved emblem, Display dialog, fullscreen monitor restore, stale tooltip, fleet header emblem, rename preview). | 0 comments; title and body still read as if all 7 defects are unfixed. Only planet-panel spacing + live 4K/multi-monitor verification remain. |
| `#727` | `MCX2` | **10 of 31** rows resolved across `#769`, `#784`, `#788`, `#789`, `#790`, `#791` (`Animate_During_Galactic_Mode_Pause`, `Left/Right_Queue_Tint`, `Min_Accuracy/Sight_Range_For_Icon`, `SpaceReinforceFeedbackOnlyWhileDragging`, `WaypointLineLand*`, `Use_Event_System`). | Body table still lists all 31 rows; 21 remain. |
| `#725` | `MCX2` | `Campaign.Is_Multiplayer` resolved (`#749`); **5 of the remaining 16 rows** (`MP_Default_*`, `Multiplayer_Losing_Team_Bonus_Credit_Percentage`) are multiplayer-only, outside scope per [DECISIONS.md](../DECISIONS.md) ("Single player only"). | Body table lists all 17 rows as live work. |
| `#729` | `MCX2` | `GameObjectType.Glory_Cinematics` resolved. | 5 of 6 rows remain. |
| `#731` | `MCX2` | `Faction.Bombardment_Blob_Size` and `Bombardment_Shadow_Blob_Material_Name` resolved (`#717`). | 15 of 17 rows remain. |
| `#296` | `UIART` | `lt_weather_icon` landed in PR `#769` (`98be3003`). | Body still lists all 6 original families; only 3 items remain (`cs_ability_button/text`, `surface_mod_icon`, `bribe_display`). |
| `#157` | `FLEETG` | Fleet groups Phases 2–3 (`#172`, `#173`, `#645`) are all closed. | Checkbox 1 (`#172`/`#173`) is unchecked; title still leads with phases 2–3; Blockers cites the settled Phase 3 question. Only parked cohesion/naming follow-ups remain. |
| `#73` | `UIART` | 8 of 12 children closed (`#423`, `#426`, `#428`–`#431`, `#439`, `#452`); 4 retail captures open (`#422`, `#424`, `#425`, `#427`). | Checkbox 2 (single-player dialogs, done by `#423` / PR `#484`) is unchecked. |
| `#77` | `MCX2` | `Add_Objective(text, true)` done in `#691`; base-FoC gaps dropped 236 → 205. | Checkbox 2 is unchecked; audit notes claim `battle_info` has no hit. |
| `#78` | `MCX6` | Galactic AI tokens done in `#692`; FotR (`#699`) and AoL (`#701`) already graded G2 in [corpus.json](../../tools/modcorpus/corpus.json). | Checkbox 2 is unchecked; audit notes still say all grades are `null`. |
| `#95` | `Q4` | `geonosis_skirmish` passed **19/19** on 2026-11-27 (Comment 0). | Checkbox 1 (`combat.first_shot_frame`) is unchecked; Blockers still list closed `#96`–`#98` instead of `#401`, `#446`, `#448`, `#693`. |
| `#318`, `#321`, `#329`, `#331` | `UIART`, `MAP`, `AUDIO` | All split-out agent children closed (`#437`/`#455`, `#575`, `#577`, `#576`). | Titles still name the finished halves (e.g. `#329` "old environment format scope", `#321` "galactic radar extent", `#331` "slider thumb"). |

#### 7. Parked & out-of-focus issues awaiting a maintainer call
- **`#879` (`ARCH4`, `[T3]`):** The **only** remaining `needs-triage` issue in the repo. Decide whether to build a narrow `BattleGalaxyView` (~30 read sites) to construct `TacticalBattle` without `GalacticSim`, or close as `not_planned`.
- **`#102` (`SIMP`, `[T2]`):** Blocker `#101` (full galactic lane) was closed `not_planned`; Comment 2 measures the total gain at ~0.5 ms on a 0.84 ms galactic tick against a heavy sim-contract rewrite and recommends closing as `not_planned`.
- **`#745` (`SIMP`, untiered):** Option 1 was prototyped locally (`simp/745-galaxy-fence`, unpushed) and parked because `Script_` tokens would abort `LuaVm::check_owner()` on a foreign thread. Decide whether to accept `#636`'s inline carve-out and close, or design a galactic snapshot.
- **`#638` (`SIMP`, untiered):** Blocked on speed (-11% vs -20% criterion), a lane-caused retail parity failure (`combat.damage_taken[Rebel]` 397 vs retail 200; lane off passes at 333), and sign-off on `#100`.
- **`#80` (`AUDIO`, `[T1]`):** Build retail's startup splash screen with `Splash_E3_Music_Event`, or record "no splash screen" in [DECISIONS.md](../DECISIONS.md) and remove dead `GameAudio::splash_screen`.
- **`#655` (`AUDIO`, untiered, `needs-info`):** Shipped data sets `Play_Conversation_Events = No`; enabling it for mods would require sim state and a deterministic timing rule. Decide whether to port for mods (and assign `[T3]`) or close as out-of-scope.
- **Properly parked already (`ready-for-human` / `needs-info`):** `#109`, `#144`, `#347`, `#414`, `#157`, `#160`.

---

### P2: Hygiene, References & Page Improvements

#### 8. One `chart-exclude` label for issues that are not work
- Some open issues sit in a box without being a unit of work: a status log (`#41`) and index issues whose whole content is a list of children (`#689`, `#690`, `#794`, `#909`). They keep boxes open (`#41`, `#794`), add to task totals, and compete in "Most important".
- **Fix in [index.html](../roadmap/index.html):** one label, `chart-exclude`. An issue carrying it keeps its `roadmap:*` label and is skipped in three places: when issues are pushed into boxes in `computeBoxes()` (so box status and task counts ignore it), in the `onChart` totals, and in "Most important". Nothing else changes: the issue still has a known box, so it never appears under "Not on the chart", and it stays in "All issues". Optionally list it in its box's detail panel under a "tracking" heading.
- **Apply it to exactly five issues:**

  | Issue | Why it is safe to exclude |
  | --- | --- |
  | `#41` | Bot-updated status table; never closes. |
  | `#794` | No checkboxes; indexes the `side6` lane. |
  | `#909` | No checkboxes; indexes the `SAVE` tickets. |
  | `#689`, `#690` | Criteria are "split recorded" and "gaps reach 0 when those tickets are done"; both follow from the children. |

- **Do not apply it to these five parents.** Each has an acceptance criterion that no child ticket closes, so excluding it would let its box show done with that work open:

  | Issue | Box | Criterion of its own |
  | --- | --- | --- |
  | `#73` | `UIART` | A retail screenshot settles bracket size and health-bar placement. |
  | `#77` | `MCX2` | `check_tag_ledger.py --gaps --group tactical` lists no unhandled base-used row. |
  | `#78` | `MCX6` | `run_corpus.py --only 1125571106` grades Thrawn's Revenge G3. |
  | `#79` | `MCX6` | The maintainer plays an EAW-Remake space skirmish to a result. |
  | `#100` | `SIMP` | `land_battle.abench` tick median at least 20% below flag off (the criterion that blocks `#638`). |

  Their two-item checklists stay in the task totals. That is accurate: they are real remaining tasks.
- **Guardrails:** never apply `chart-exclude` to a box's only real issue (`#95` in `Q4`, `#157` in `FLEETG`, `#159` in `QAFULL`). The label affects the page only; it does **not** replace relabelling `#689`/`#690` off `ready-for-agent`, because agents query GitHub directly.

#### 9. Missing tier prefixes hide active issues from "Most important"
[index.html](../roadmap/index.html) filters "Most important" on `i.tier !== "none"` (line 494). Nine open issues lack a prefix:
- **Assign a tier:** `#562` (`[T1]`, `ready-for-agent`, preplanned — currently invisible in "Most important"!), `#379` (`[T1]`), `#638` and `#745` (`[T2]`), `#655` (pending Batch 3 decision: `[T3]` mod-only or closed).
- **Assign `[no tier]` for consistency:** `#794`, `#909`, `#955`. (`#41` is excluded from the panel via Finding 8.)

#### 10. `flow.json` tidy-up
- Remove cosmetic `"done": true` from `MOVE` and `ABIL` (lines 102, 112).
- Refresh stale notes: `ABIL` (`"OI abilities done; probe confirmed 2026-11-04"` while `#414` is open), `FLEETG` (`"phases 1-3 done"` while `#157` holds cohesion/naming follow-ups), and `ARCH5` (`"A5 Later: each needs a decision"` on a finished box).

#### 11. `index.html` improvements
- **Bug fix (1 line):** Line 458 (`onChart`) checks `i.box && !i.dropped` without `state.boxes.has(i.box)` (unlike line 465 `unsorted`). Add `&& state.boxes.has(i.box)` so a mistyped `roadmap:` label cannot count on both sides.
- **Latent edge case:** Line 364 uses `labels.find(...)`, silently ignoring a second `roadmap:*` label (0 occurrences today).
- **Role filter (high value):** per rev3 (count not independently repeated), **22 of the top 25** "Most important" entries are `ready-for-human` or `needs-info`; only **2** (`#905`, `#544`) are `ready-for-agent`. Adding an `All / Agent / Human` filter to "Most important" and "All issues" makes the page directly usable for picking work.
- **API rate limit (Low / Watchlist):** A fresh load makes 10 unauthenticated requests (516 issues + 448 PRs = 964 items at 100/page) against GitHub's 60 req/hr IP cap. Today this is mitigated by the 5-minute `localStorage` cache (line 892), stale-cache fallback (lines 899–903), and `?issues=` support (line 379). Watchlist caveat: the repo is ~36 items from 1,000 (11 pages = 5 manual **Reload** clicks/hr before 403, since **Reload** bypasses cache). If the page gains more readers, publish a CI-refreshed `issues.json` beside GitHub Pages.

#### 12. Broken legacy paths & minor `SAVE` / reference notes
- **7 open issues cite non-existent repo paths** (legacy checkout files): `#313` (`docs/shaders/shaders_decompiled.zip`), `#414` (`tools/probe_mod/cu8h_probes/out/.../trace.log`), `#709`, `#711`, `#712`, `#716` (`legacy docs/re/MCX4_T11_T12_RE_ANSWERS.md`), `#905` (`legacy docs/re/FIGHTER_FLYING.md`, `tools/probe_mod/air651_speeders/`).
- **Retired concepts:** `"Modern HUD"` still appears in `#794`'s body (removed 2026-11-28); 5 multiplayer GameConstants rows remain in `#725`.
- **`SAVE` box (`#909`, `#925`, `#942`–`#963`):** Clean overall; `#958`–`#962` (removing old save readers) lack a `Blocked by: #956` line in their body text despite [DECISIONS.md](../DECISIONS.md) ("Save versions: only the current one until 1.0") gating removal on `#956`, and `#925` still says `"once #910 is fixed"` (`#910` is merged).

---

## 3. Box-by-Box Audit Table (All 8 Stages, 43 Boxes)

| Stage | Box | UI Status | `flow.json` `done` | Open / Closed (Drop) | Tasks Done / Total | Audit Notes |
| --- | --- | --- | --- | --- | --- | --- |
| **st0** Foundations | `LAND` | Done | `true` | 0 / 1 (0) | 1 / 1 | Clean. |
| | `HOSTUI` | Done | `true` | 0 / 0 (1) | 0 / 0 | Clean (Interface page dropped `#518`). |
| | `N1` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean (done pre-issues). |
| | `G1` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean (done pre-issues). |
| | `Q2` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean (done pre-issues). |
| | `PROC` | **Active** | — | **1** / 7 (6) | 28 / 29 | **P0:** Only `#41` (evergreen CI log, no role/cat/tier). Traps Stage 0 as Current Stage. |
| **st2** Core systems | `FOLLOW` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `SAVE` | Active | — | **24** / 12 (1) | 27 / 99 | Fresh 2026-12-01 audit (`#909` + `#925`, `#942`–`#963`). Note `#955` untiered, `#958`–`#962` missing `Blocked by: #956` in body, `#925` mentions merged `#910`. |
| | `RE` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `MOVE` | Active | `true` | **1** / 17 (2) | 33 / 34 | `#905` (`[T1]` land flyer strafing, `ready-for-agent`) reopens `MOVE` and sets `OPT.start = false` (honest graph state); `done: true` is cosmetic; cites `legacy docs/re/FIGHTER_FLYING.md`. |
| | `ABIL` | Active | `true` | **1** / 8 (0) | 15 / 18 | `#414` (`[T3]` Endor load RNG draw, `needs-info`, parked); `done: true` is cosmetic; stale note; cites legacy trace log. |
| | `ANIM` | Done | — | 0 / 5 (0) | 8 / 8 | Clean (4 more completed children lack `roadmap:ANIM`). |
| | `AIVIEW` | Done | — | 0 / 5 (3) | 7 / 7 | Clean. |
| | `Q2F` | Active | — | **5** / 43 (1) | 95 / 100 | Five `[T2]` `needs-info` HotM galactic AI parity issues (`#401`, `#444`, `#446`, `#448`, `#495`); `#446`/`#448` comments note retail refs now exist locally. |
| | `MAP` | Active | — | **2** / 3 (0) | 6 / 8 | `#329` (baked terrain daytime review; title still names finished `#577`), `#335` (Euler placements & mini 0x2B ALT daytime review). |
| **st3** Campaigns & menus | `UIART` | Active | — | **17** / 67 (5) | 137 / 162 | 15 `ready-for-human` (playtests `#48`, `#52`, `#158`; `#73` + captures `#422`, `#424`, `#425`, `#427`; visual reviews `#313`, `#315`, `#318`, `#319`, `#321`; polish `#74`, `#75` 6/7 fixed in `#793`), 1 `needs-info` (`#296`, `lt_weather_icon` landed in `#769`), 1 `ready-for-agent` (`#562`, **missing `[T1]`**). Closed `#717`/`#718` carry no roadmap label (`UIART` recommended; parent chain says `MCX2`). |
| | `AUDIO` | Active | — | **5** / 14 (0) | 32 / 41 | `#49` (`[T1]` playtest), `#80` (`[T1]` splash screen decision), `#331` (`[T1]` visuals; title still names finished `#576`), `#379` (**missing `[T1]`**, playtest), `#655` (**missing tier**, `needs-info` mod-only hero clash dialogue). |
| | `STORY` | Active | — | **2** / 1 (0) | 2 / 5 | `#46` (`[T1]` playtest), `#544` (`[T1]` `ready-for-agent`, preplanned campaign tactical production). |
| | `FLEETG` | Active | — | **1** / 10 (0) | 46 / 49 | `#157` (`[no tier]` `ready-for-human`): phases 2–3 (`#172`, `#173`, `#645`) done, checkbox 1 unchecked; only parked cohesion/naming follow-ups remain. |
| **side5** Benchmark | `BMS` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `BMR` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `BMC` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `BMU` | Todo | — | **1** / 0 (0) | 0 / 3 | `#160` (`[no tier]` `ready-for-human`, parked port feature). Clean. |
| **side6** Architecture | `ARCH0` | **Active** | — | **1** / 8 (0) | 30 / 31 | **P1:** Only epic `#794` open (all 8 real `ARCH0` tickets closed); blocks `ARCH4` from `Can start now`. |
| | `ARCH1` | Active | — | **1** / 6 (0) | 25 / 31 | `#926` (`[no tier]` `ready-for-agent`, galactic fleet pick/drag test); late ticket after `ARCH2` finished (not a graph bug; check box fit in Batch 3). |
| | `ARCH2` | Done | — | 0 / 5 (0) | 18 / 18 | Clean. |
| | `ARCH3` | Done | — | 0 / 7 (0) | 23 / 23 | Clean. |
| | `ARCH4` | Active | — | **1** / 7 (0) | 23 / 24 | **P1:** `#879` (`[T3]` `BattleGalaxyView`) is the sole `needs-triage` open issue in the repo. |
| | `ARCH5` | Done | — | 0 / 5 (5) | 14 / 14 | All 10 items settled (5 done, 5 dropped); refresh box label/note. |
| **st5** Graphics & Perf | `OPT` | Active | — | **2** / 5 (8) | 11 / 15 | `#109` (`[T3]` parked first tick < 33.3 ms; space 31.3 ms, land 88.7 ms); **P0:** `#132` (`[T3]` W7/W0 <= 0.6) still `ready-for-agent` despite focus pause & reverted cuts. `start = false` while `MOVE` (`#905`) is open. |
| | `SIMP` | Active | — | **5** / 13 (1) | 44 / 55 | `#100` (`[T2]` AI lane epic), `#102` (`[T2]` recommend close `not_planned`), `#347` (`[T3]` held until `#95`), `#638` (**missing `[T2]`**, blocked on speed + parity), `#745` (**missing `[T2]`**, Option 1 parked on Lua thread safety). |
| | `FSR` | Todo | — | **1** / 0 (0) | 0 / 2 | `#107` (`[T3]` `ready-for-human`, code & tests done, awaiting in-game look). |
| | `XESS` | Todo | — | **1** / 0 (0) | 0 / 2 | `#108` (`[T3]` `ready-for-human`, code & tests done, awaiting in-game look). |
| **st6** Parity & QA | `Q4` | Todo | — | **1** / 0 (0) | 0 / 2 | `#95` (`[T2]` `ready-for-human`): checkbox 1 (`geonosis_skirmish`) passed 19/19; Blockers still list closed `#96`–`#98`. |
| | `QAFULL` | Todo | — | **1** / 0 (0) | 0 / 2 | `#159` (`[no tier]` `ready-for-human`, full QA & 4K capture pass). Clean. |
| **st9** Mod system | `Q5` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `Q6` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `MCX1` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `MCX2` | **Todo (0/56)** | — | **21** / **0** (0) | **0** / 56 | **P0 hotspot:** 9 closed children lack `roadmap:MCX2`; `#688` has 0 ledger gaps & 1/3 tested (2 in `App`); `#689`/`#690` are split trackers still `ready-for-agent`; `#711`/`#712`/`#716` are design-blocked yet `ready-for-agent`; `#727` 10/31 done; `#725` 5 MP-only rows; `#709`–`#716` cite legacy RE doc. |
| | `MCX3` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `MCX4` | Done | — | 0 / 1 (0) | 2 / 2 | Clean. |
| | `MCX5` | Done | `true` | 0 / 0 (0) | 0 / 0 | Clean. |
| | `MCX6` | Active | — | **14** / 9 (1) | 19 / 43 | `#78`/`#79` trackers (4 closed `#78` children lack `roadmap:MCX6`; `#78` checkbox 2 done in `#692`), `#144` (parked T3), `#693`/`#697` (`needs-info`), `#696`/`#703`/`#706` (`ready-for-human`), `#698`–`#701` (4 ref mods to G3; `#699`/`#701` already G2), `#704`–`#705` (G4 harness/runner). |

---

## 4. Cleanup Plan

### Batch 1: GitHub Labels & Issue Hygiene (No Code)

1. **Backfill closed labels:** Add `roadmap:MCX2` to `#691`, `#710`, `#713`, `#714`, `#715`, `#722`, `#723`, `#763`, `#767`; add `roadmap:MCX6` to `#692`, `#694`, `#695`, `#702`; add `roadmap:UIART` (recommended) or `roadmap:MCX2` to `#717`, `#718` (Finding 2).
2. **Fix `ready-for-agent` traps (mandatory regardless of Batch 2):**
   - Relabel `#689`, `#690`, `#132`, `#711`, `#712`, `#716` from `ready-for-agent` → `ready-for-human`.
   - On `#688`: check off criterion 1 (0 audio gaps), note `SFXEvent_Cough_Override` is already tested (`test_cough_event` + `test_abilities_common.hpp`), narrow the remaining scope to the 2 `App`-hosted rows (`SFXEvent_Bombard_Cancelled`, `TSW_SFXEvent_GUI_Bttton_Press`), and relabel `ready-for-human` pending Batch 3 decision 1.
3. **Add missing tier prefixes:** `#562` and `#379` → `[T1]`; `#638` and `#745` → `[T2]`; `#794`, `#909`, `#955` → `[no tier]`. (`#655` waits on Batch 3 decision 7.)
4. **Sync stale bodies, titles & checkboxes:**
   - Check off completed items on `#73` (item 2), `#77` (item 2), `#78` (item 2), `#95` (item 1 + update blockers to `#401`, `#446`, `#448`, `#693`), `#157` (item 1 + retitle to cohesion/names follow-ups), `#689` (item 1), `#690` (item 1).
   - Post status comments / trim remaining lists on `#75` (6/7 fixed by `#793`), `#296` (`lt_weather_icon` done in `#769`), `#727` (10/31 done), `#729` (1/6 done), `#731` (2/17 done), and trim finished halves from the titles of `#321`, `#329`, `#331`.
   - Note `Blocked by: #956` on `#958`–`#962` and update `#925` (`#910` is merged).
5. **Create the `chart-exclude` label and add it to `#41`, `#689`, `#690`, `#794`, `#909`.** Safe to do before Batch 2: the page ignores the label until then. Leave every `roadmap:*` label in place.

### Batch 2: One Small Pull Request (`flow.json` + `index.html`)

1. [index.html](../roadmap/index.html):
   - Require `state.boxes.has(i.box)` in `onChart` (line 458).
   - Skip issues labelled `chart-exclude` when filling boxes in `computeBoxes()`, in the `onChart` totals, and in "Most important" (Finding 8). No change to `unsorted`. Expected result once it lands: `PROC`, Stage 0 and `ARCH0` show done, the current stage is Stage 2, and `"Not on the chart"` is still `0`.
   - Add an `All / Agent / Human` role filter to "Most important" and "All issues".
2. [flow.json](../roadmap/flow.json):
   - Drop cosmetic `"done": true` from `MOVE` and `ABIL`.
   - Refresh stale notes on `ABIL`, `FLEETG`, and `ARCH5`.
   - Keep `ARCH1 -> ARCH2` and `MOVE -> OPT` solid.

### Batch 3: Maintainer Decisions

1. **`#688` (`MCX2` audio tests):** Extract `SFXEvent_Bombard_Cancelled` and `TSW_SFXEvent_GUI_Bttton_Press` out of `App` into `alamo_game_core` to add synthetic tests, or accept `#717`/`#718`'s documented `App` test boundary and close `#688`? **Recommended: accept and close**, unless those two hooks are already due to move out of `App` under the `ARCH` work; the rows are read, the ledger is clean, and a test would only cover a one-line sound call.
2. **`#879` (`ARCH4`, `needs-triage`):** Build `BattleGalaxyView` to construct `TacticalBattle` without `GalacticSim`, or close as `not_planned`?
3. **`#102` (`SIMP`):** Close as `not_planned` alongside `#101` (~0.5 ms gain on a 0.84 ms tick)?
4. **`#745` (`SIMP`):** Accept `#636`'s inline carve-out for campaign battles and close, or design a galactic snapshot?
5. **`#711`, `#712`, `#716`, `#725` (`MCX2`):** Mark `LandObjectTracking*` (`#712`) and `MP_Default_*` (`#725`) `out_of_scope` in the tag ledger; decide whether to build a persistent space coordinator (`#711`) and `st_grab_bar` dogfight grid (`#716`) or mark `out_of_scope`?
6. **`#80` (`AUDIO`):** Build retail's startup splash screen, or record "no splash screen" in [DECISIONS.md](../DECISIONS.md) and remove dead `GameAudio::splash_screen`?
7. **`#655` (`AUDIO`, `needs-info`):** Port Obi-Wan / Vader hero clash dialogue for mods with a deterministic duration rule (assign `[T3]`), or close as out of scope?
8. **`#926` (`ARCH1`):** Keep in `ARCH1` (galactic continuation of phase 1) or move?
9. **`#132` (`OPT`):** Keep the `0.6` services-zone W7/W0 target parked until focus lifts, or accept `0.637` and close?
10. **Human playtest & retail-capture session:** Batch the ~20 open `ready-for-human` playtest/capture tickets (`#46`, `#48`, `#49`, `#52`, `#107`, `#108`, `#158`, `#318`, `#379`, `#422`, `#424`, `#425`, `#427`, etc.) into one combined session.
