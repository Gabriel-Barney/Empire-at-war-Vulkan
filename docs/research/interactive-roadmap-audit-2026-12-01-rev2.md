# Interactive Roadmap Audit Report (revision 2)

**Original audit:** 2026-12-01 against `Gabriel-Barney/Empire-at-war-Vulkan` at `8b1dd56f` (branch `docs/decisions-corrections`).
**This revision:** 2026-12-01, re-checked against `origin/main` at `d7582f05` and live GitHub.
**Scope:** [flow.json](../roadmap/flow.json), [index.html](../roadmap/index.html), [roadmap_flow.py](../../tools/roadmap_flow.py), [DECISIONS.md](../DECISIONS.md), all 516 GitHub issues (109 open, 407 closed), the live [check_tag_ledger.py](../../tools/lint/check_tag_ledger.py) gaps, and [corpus.json](../../tools/modcorpus/corpus.json).

## What changed in this revision

| Change | Why |
| --- | --- |
| `#688` is no longer "100% done, close it" | Only one of its two acceptance criteria is met. No test file mentions any of the three audio rows. |
| The `MCX2` "0/56, not started" display moved from P1 to P0 | It misleads more than most P0 items and the fix is a label backfill. |
| The API rate-limit finding dropped from High to Low | The page already caches the fetch for 5 minutes and accepts an `?issues=` file. The original did not mention either. |
| Removing `"done": true` from `MOVE` and `ABIL` dropped to hygiene | The page already shows a box with any open issue as active, so the flag changes nothing on screen. |
| The `ARCH1 -> ARCH2` "relax to dashed" recommendation is withdrawn | It edits the graph to hide a symptom. The question is whether `#926` belongs in `ARCH1`. |
| Relabelling `#689`/`#690` is marked as a stopgap | The underlying problem is that the page counts tracker issues on top of their children. |
| Every finding now says whether it was re-verified | Findings 6 and 9 of the original (per-issue staleness, broken paths) were not re-checked. |

## 1. Scorecard

| Metric | Value | Verdict | Re-verified |
| --- | --- | --- | --- |
| Schema check (`roadmap_flow.py check`) | 43 boxes, well formed, 0 cycles | Pass | No |
| `roadmap:*` labels against `flow.json` | 43/43 matched, 0 orphaned | Pass | No |
| Open issues not on the chart | 0 of 109 | Pass | Yes |
| Reported current stage | Stage 0 · Foundations | **Wrong**: held there by `#41` | Yes |
| Closed issues with no `roadmap:*` label | 114 of 407 (28%) | **Skews progress**: `MCX2` shows 0/56 | Yes |
| Open issues with no tier prefix | 9 (`#41`, `#379`, `#562`, `#638`, `#655`, `#745`, `#794`, `#909`, `#955`) | Needs cleanup | Yes |
| Open issues by role | `ready-for-agent` 50, `ready-for-human` 44, `needs-info` 13, `needs-triage` 1, none 1 | Five `ready-for-agent` labels are wrong (section 2) | Partly: the five named issues |
| Tag-ledger gaps (base FoC) | 205: render 109, ui 83, movement 6, tactical 4, ai 3, audio 0 | Matches | Yes |
| Open pull requests | 0 | Clean | No |

## 2. Findings

### P0: actively misleading

#### 1. `#41` holds Stage 0 as the current stage

- **Verified.** `#41` (*Nightly checks: last passing*) carries only `roadmap:PROC`: no role, no category, no tier.
- [index.html](../roadmap/index.html) marks the first stage with an unfinished box as current (lines 435 to 446). `#41` is a bot-updated status table that never closes, so `PROC` never finishes and the header and the **Now** button point at Stage 0 instead of Stage 2.
- **Fix:** remove `roadmap:PROC` from `#41`. One label change; `PROC` and Stage 0 then finish and the current stage becomes Stage 2.
- The alternative (a `status-log` label the page ignores) is more code for the same result. Use it only if `#41` should stay visible on the chart.

#### 2. `MCX2` shows "Not started, 0/56" with real work done

- **Verified.** No closed issue carries `roadmap:MCX2`. Nine completed tag-ledger issues belong there and are unlabelled: `#691`, `#710`, `#713`, `#714`, `#715`, `#722`, `#723`, `#763`, `#767`.
- `MCX6` has the same gap for `#692`, `#694`, `#695`, `#702` (all closed as completed, no roadmap label).
- **Fix:** add `roadmap:MCX2` to the nine and `roadmap:MCX6` to the four.
- The original also reported unlabelled closed children under `UIART` (7+), `Q2F` (5), `STORY` (4), `AUDIO` (4), `ANIM` (4) and `MAP` (3), plus 69 older unlinked issues. The total of 114 is verified; the per-box split is not. Those boxes already show as active or done, so the distortion is smaller there.

#### 3. Five `ready-for-agent` labels invite wasted or duplicate work

All five labels verified on GitHub.

| Issue | Problem | Action |
| --- | --- | --- |
| `#688` (`MCX2`) | Criterion 1 is met: the ledger has no audio gaps. Criterion 2 ("each consumed row has an audio-event test") has no evidence: `SFXEvent_Bombard_Cancelled`, `SFXEvent_Cough_Override` and `TSW_SFXEvent_GUI_Bttton_Press` are read in engine code and appear in no test file. | **Do not close yet.** Check off criterion 1, rewrite the body so the only remaining work is the tests (or decide the tests are not wanted and close). |
| `#689`, `#690` (`MCX2`) | Split parents: their work now lives in `#722` to `#734`. An agent picking one up would re-split or duplicate it. | Relabel `ready-for-human` to match `#73`, `#77`, `#78`, `#79`, `#909`, and check off the "split recorded" box. This is a stopgap; see finding 8. |
| `#132` (`OPT`, `[T3]`) | Tier 3 performance work, outside the current focus ([DECISIONS.md](../DECISIONS.md), "Current focus: parity tiers 1 and 2 only"). Two cuts were tried and reverted. | Relabel `ready-for-human`, or close with the measured 0.637 as the accepted result. |
| `#712` (`MCX2`) | Its own comment recommends marking both rows `out_of_scope` and leaves that to the maintainer. | Relabel `ready-for-human`. |

Not re-verified, same pattern per the original: `#711` (needs a persistent space coordinator the port lacks) and `#716` (needs a HUD decision on `st_grab_bar`). Read their comments before relabelling.

### P1: accuracy of the chart and the issues

#### 4. Tracker `#794` keeps `ARCH0` open

- **Verified** that `#794` is the only open `ARCH0` issue and that `ARCH0` has solid edges to `ARCH2`, `ARCH3` and `ARCH4`.
- Effect: `ARCH0` shows as active although its eight real tickets are closed, and `ARCH4` cannot show "Can start now".
- **Fix:** take `roadmap:ARCH0` off `#794`. It tracks the whole `side6` lane, not box `ARCH0`.

#### 5. `#926` reopened `ARCH1` after `ARCH2` finished

- **Verified.** `#926` (galactic fleet picking, `ready-for-agent`) is labelled `roadmap:ARCH1` and describes itself as "continuing phase 1 on the galactic side". `ARCH1` has a solid edge to `ARCH2`, which is done.
- This is not a graph error. A late ticket landed in a box whose successor had already finished, and the chart reports that honestly.
- **Recommendation:** leave the edge solid. Either accept that `ARCH1` shows active until `#926` lands, or move `#926` to the box whose scope it fits if it is not a prerequisite of the battle read view. Withdrawn: the original's "relax to dashed".

#### 6. Open issues whose bodies lag `main` (not re-verified)

Carried over from the original as reported. Spot-check each before editing.

| Issue | Box | Reported as done on `main` | Reported as stale on the issue |
| --- | --- | --- | --- |
| `#75` | `UIART` | PR `#793` fixed 6 of 7 defects | No comment; body reads as if all 7 are open |
| `#727` | `MCX2` | 10 of 31 rows resolved across `#769`, `#784`, `#788` to `#791` | Body lists all 31 |
| `#725` | `MCX2` | `Campaign.Is_Multiplayer` resolved (`#749`) | 5 remaining rows are multiplayer-only, against "Single player only" in [DECISIONS.md](../DECISIONS.md) |
| `#729` | `MCX2` | `Glory_Cinematics` resolved | 5 of 6 remain |
| `#731` | `MCX2` | Two bombardment-blob rows resolved | 15 of 17 remain |
| `#296` | `UIART` | `lt_weather_icon` landed in PR `#769` | Body lists all 6 families; 3 remain |
| `#157` | `FLEETG` | Phases 2 and 3 closed (`#172`, `#173`, `#645`) | Checkbox 1 unchecked; title still leads with phases 2 and 3 |
| `#73` | `UIART` | 8 of 12 children closed | Checkbox 2 unchecked |
| `#77` | `MCX2` | `Add_Objective(text, true)` done in `#691`; gaps 236 to 205 | Checkbox 2 unchecked |
| `#78` | `MCX6` | Galactic AI tokens done in `#692` | Checkbox 2 unchecked; notes say all grades are null |
| `#95` | `Q4` | `geonosis_skirmish` passed 19/19 on 2026-11-27 | Checkbox 1 unchecked; blockers list closed `#96` to `#98` |
| `#318`, `#321`, `#329`, `#331` | `UIART`, `MAP`, `AUDIO` | Split-out agent halves closed | Titles still name the finished halves |

#### 7. Parked and out-of-focus issues that need a decision (not re-verified, except `#879`)

- **`#879` (`ARCH4`, `[T3]`):** verified as the only `needs-triage` issue. Build a narrow `BattleGalaxyView` so `TacticalBattle` can be built without `GalacticSim`, or close as not planned.
- **`#102` (`SIMP`, `[T2]`):** blocker `#101` was closed not planned; a comment measures the whole gain at about 0.5 ms on a 0.84 ms tick and recommends closing.
- **`#745` (`SIMP`):** option 1 was prototyped and parked on a Lua thread-ownership abort. Accept `#636`'s inline carve-out and close, or design a snapshot.
- **`#638` (`SIMP`):** blocked on speed (-11% against a -20% target), a lane-induced parity failure, and sign-off on `#100`.
- **`#80` (`AUDIO`):** build retail's splash screen, or record "no splash screen" and remove the dead `GameAudio::splash_screen`.
- Correctly parked already: `#109`, `#144`, `#347`, `#414`, `#157`, `#160`.

### P2: hygiene and page improvements

#### 8. Tracker issues are counted on top of their children

- Nine open trackers (`#73`, `#77`, `#78`, `#79`, `#100`, `#689`, `#690`, `#794`, `#909`) sit in the same boxes as their children. Their own checklists add to `tasksTotal`, and they appear in "Most important" beside the work they track.
- This is the cause behind the `#689`/`#690` relabel in finding 3 and the `#794` label removal in finding 4.
- **Fix worth considering:** one `tracker` label that [index.html](../roadmap/index.html) excludes from task counts and from "Most important". It replaces three separate workarounds.

#### 9. Missing tier prefixes hide issues from "Most important"

- **Verified**: the panel filters on `i.tier !== "none"` (line 494) and nine open issues have no prefix.
- Give a tier: `#562` (`[T1]`, `ready-for-agent`, currently invisible in the panel), `#379` (`[T1]`), `#638` and `#745` (`[T2]`), `#655` (`[T1]` or `[T3]`, pending its decision).
- Give `[no tier]` for consistency: `#794`, `#909`, `#955`. `#41` leaves the chart under finding 1.

#### 10. `flow.json` tidy-up

- `MOVE` and `ABIL` have `"done": true` with `#905` and `#414` open (verified). The page ignores the flag while any issue is open (line 429), so this is cosmetic. Remove the flag for consistency.
- Stale notes (verified in the file): `ABIL` "OI abilities done; probe confirmed 2026-11-04", `FLEETG` "phases 1-3 done" while `#157` is open, `ARCH5` label "Later: each needs a decision" on a finished box.

#### 11. `index.html` edge cases

- **Verified:** line 458 (`onChart`) accepts any `roadmap:*` label, while line 465 (`unsorted`) requires a known box. A mistyped label would count on both sides. One-line fix: add `state.boxes.has(i.box)`.
- **Verified:** line 364 takes the first `roadmap:*` label and ignores a second. No issue has two today.
- **Role filter (worth doing):** the original reports 22 of the top 25 "Most important" entries as `ready-for-human` or `needs-info`. An All / agent / human filter on that panel and on "All issues" would make it usable for picking work. Count not re-verified.
- **API rate limit (Low, was High):** a fresh fetch is 10 unauthenticated requests (516 issues plus 448 pull requests, 100 per page) against a limit of 60 an hour. The page caches the result for 5 minutes (line 892) and reads a local file through `?issues=` (line 379). It matters only if the page gets a wider audience; a nightly `issues.json` built by CI would then remove it.

#### 12. Broken references in open issues (not re-verified)

- Paths that do not exist in this repository: `#313` (`docs/shaders/shaders_decompiled.zip`), `#414` (a `tools/probe_mod/` trace log), `#709`, `#711`, `#712`, `#716` (`legacy docs/re/MCX4_T11_T12_RE_ANSWERS.md`), `#905` (`legacy docs/re/FIGHTER_FLYING.md`, `tools/probe_mod/air651_speeders/`).
- Retired concepts: "Modern HUD" in `#794`; multiplayer rows in `#725`.
- `SAVE`: `#958` to `#962` do not state `Blocked by: #956`; `#925` still says "once #910 is fixed".

## 3. Box-by-box table

The original's section 3 table stands as written, with three corrections:

| Box | Correction |
| --- | --- |
| `MCX2` | `#688` is half done (ledger clean, tests missing), not 100% done. |
| `MOVE`, `ABIL` | The `done: true` mismatch is cosmetic, not P1. |
| `ARCH1` | The `ARCH1 -> ARCH2` state is a late ticket, not a graph inversion. |

## 4. Cleanup plan

### Batch 1: GitHub labels and issue text, no code

1. Remove `roadmap:PROC` from `#41`.
2. Add `roadmap:MCX2` to `#691`, `#710`, `#713`, `#714`, `#715`, `#722`, `#723`, `#763`, `#767`; add `roadmap:MCX6` to `#692`, `#694`, `#695`, `#702`.
3. Relabel `#689`, `#690`, `#132`, `#712` from `ready-for-agent` to `ready-for-human`. Read `#711` and `#716` and do the same if their comments say what the original reports.
4. `#688`: check off criterion 1, narrow the body to the missing audio-event tests. Keep it open and `ready-for-agent`.
5. Remove `roadmap:ARCH0` from `#794`.
6. Add tier prefixes: `#562` and `#379` `[T1]`, `#638` and `#745` `[T2]`, `#794`, `#909`, `#955` `[no tier]`.
7. After a spot-check of each, sync the stale checkboxes, bodies and titles in finding 6, and the `SAVE` notes in finding 12.

### Batch 2: one small pull request

1. [index.html](../roadmap/index.html): require a known box in `onChart`; add the role filter.
2. [flow.json](../roadmap/flow.json): drop `"done": true` from `MOVE` and `ABIL`; refresh the `ABIL`, `FLEETG` and `ARCH5` notes.
3. Optional: a `tracker` label excluded from counts (finding 8). If adopted, it replaces Batch 1 steps 3 (for `#689`/`#690`) and 5.

Dropped from the original plan: the `ARCH1 -> ARCH2` edge change and the cached `issues.json` snapshot.

### Batch 3: maintainer decisions

1. `#879`: build `BattleGalaxyView`, or close as not planned.
2. `#102`: close as not planned alongside `#101`.
3. `#745`: accept `#636`'s inline carve-out and close, or design a galactic snapshot.
4. `#712` and `#725`: mark `LandObjectTracking*` and the `MP_Default_*` rows out of scope in the tag ledger. `#711` and `#716`: build the space coordinator and the dogfight grid, or mark out of scope.
5. `#80`: splash screen, or a recorded "no splash screen".
6. `#926`: stays in `ARCH1`, or moves.
7. `#132`: keep the 0.6 target, or accept 0.637 and close.
8. The human playtest and retail-capture backlog (`#46`, `#48`, `#49`, `#52`, `#107`, `#108`, `#158`, `#318`, `#379`, `#422`, `#424`, `#425`, `#427` and others) can be one combined session.
