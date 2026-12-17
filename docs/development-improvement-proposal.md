# Development Improvement Proposal

Date: 2026-12-12

This proposal covers the seven areas where development loses the most time or quality, ranked by expected return. It is a proposal, not a decision: nothing here is started until Gabriel approves it, and section 9 lists the decisions it needs.

## Summary

The pull-request pipeline is already fast. The median pull request merges 16 minutes after it opens, and hosted CI is about 12 of those minutes. Time and quality are lost in three other places:

- **Before the pipeline:** parity bugs are found by eye after merge, and new issues wait for a person to triage them.
- **Beside the pipeline:** local verification queues behind one test slot, and each worktree builds cold.
- **Under the pipeline:** two files change in more than one commit in eight, and the nightly checks have been red for three weeks.

| # | Area | Proposal in one line | Size | Needs a decision |
| --- | --- | --- | --- | --- |
| 1 | Parity | Scripted scene captures compared against stored retail references | Large | Yes |
| 2 | Triage | Agents triage reproducible parity findings; the chart shows the real backlog | Small | Yes |
| 3 | Local loop | More test slots, parallel outcome tests, a shared compiler cache | Medium | Yes (build speed) |
| 4 | Check reliability | Lints scan tracked files only; honest `slow` labels | Small | No |
| 5 | Code hot spots | Split `tactical_battle.hpp` and the `App` class by responsibility | Large | Yes |
| 6 | Nightly | Make `analyze` fail only on new findings, then keep it green | Small | No |
| 7 | Docs | One tracked proposal per topic; evidence images out of git | Small | Yes (evidence) |

## How the numbers were gathered

Four read-only surveys on 2026-12-12 covered the engine source, the build and test tooling, the documents and skills, and the GitHub history (868 merged pull requests, 787 issues, the last 200 workflow runs, 1,597 local logs in `build\logs\`). I re-checked the figures this proposal leans on most:

- `engine/apps/CMakeLists.txt` passes `--jobs 4` and sets `PROCESSORS 4` on the five outcome tests.
- `tools/test_slots.py` defaults to one slot, and `dev.local.cmd` does not raise it.
- Issue #41 shows `analyze` last passing on 2026-11-22 and `asan` passing on 2026-12-12.
- `git worktree list` shows 18 worktrees; `.claude/worktrees` holds 53 folders, so some are leftovers.

The other figures come from the surveys and were not re-measured.

## 1. Parity: catch regressions before merge

**Problem.** The synthetic suite proves the port agrees with itself. It does not prove the port matches retail. Visual and behavioural differences are found when Gabriel compares video by eye, after the change has merged.

**Evidence.**
- Bugs were 59% of new issues in the week of 7 December, against 15% two weeks earlier.
- 70 of the last 150 merged pull requests (47%) are parity or mod-compatibility fixes.
- Six open issues are titled "TR parity: … still …" (#1597, #1598, #1599, #1604, #1607, #1611). All were filed after three Thrawn's Revenge fix pull requests (#1532, #1549, #1618).
- The retail, Vulkan and trace suites never run in hosted CI. Parity tests skip silently when `ALAMO_Q2_TRACES` is unset.

**Proposal.** Build a scene-parity check from parts the repository already has (`tools/parity/parity_harness.py`, `port_tr.ps1`, `retail_tr.ps1`, `tools/video/framegrab.cpp`, the `eaw-retail-ab` skill):

1. **Reference set.** Record retail once per scene and store the frames outside git (see section 7). Start with the scenes that produced the "still" issues: the main-menu battle, the galactic HUD at campaign start, the planet fleet screen, and reinforcement placement.
2. **Port capture.** A `dev.cmd suite parity-scenes` run drives the port to the same scenes with the existing scripted input and grabs the same frames.
3. **Comparison.** Compare by region, not by whole frame: HUD rectangles by layout (position and size of each element, within a pixel tolerance), and the 3D view by a perceptual score with a loose threshold. Report the regions that moved, with a side-by-side image.
4. **Gate.** Treat it like the retail suite today: a recorded local run on the pull request, required when the change touches the HUD, the galactic map or battle setup. The path list can live beside `tests/simulation_paths.txt`.
5. **Loud skips.** A parity test that skips for a missing trace or reference prints the reason in the suite summary and counts as "not run", not as a pass.

**Done when.** Re-introducing one of the fixed TR HUD bugs on a branch makes the scene check fail and names the region.

**Cost and risk.** This is the largest item. The risk is a noisy comparison that people learn to ignore, so the first version should cover HUD layout only, where the comparison is exact, and add the 3D view later.

## 2. Triage: stop waiting for a person

**Problem.** Issues are opened faster than they are triaged, and only triaged issues feed the agents.

**Evidence.**
- 39 of 47 open issues are `needs-triage`. One is `ready-for-agent`.
- 37 of the 39 were filed on 2026-12-12; 24 are TR parity findings.
- Merges per week fell from 344 to 312 to 171. On 8 to 10 December, 29 issues were opened and 2 closed.
- The roadmap chart (#1206) marks Q6 done while 27 open issues carry `roadmap:Q6`.

**Proposal.**
1. **Agent triage for reproducible findings.** An agent may move an issue from `needs-triage` to `ready-for-agent` when it has a reproduction (mod, scene, steps) and a retail reference to compare against. Anything that needs a judgement call about scope stays for Gabriel.
2. **A finding template.** The by-eye pass files issues with fixed fields (mod, scene, what retail does, what the port does, evidence link), so most findings qualify for agent triage as filed.
3. **Chart honesty.** A roadmap box is not done while open issues carry its label. `tools/roadmap_flow.py` can compute this instead of reading a stored flag.
4. **A standing queue.** A scheduled run picks up `ready-for-agent` issues oldest first, so throughput does not depend on someone starting a run.

**Done when.** The `needs-triage` count stays under ten for a week without Gabriel triaging parity findings by hand.

**Cost and risk.** Small. The risk is agents accepting vague issues; the reproduction requirement is the guard.

## 3. Local loop: stop serialising the machine

**Problem.** Every lane on the machine shares one test slot, and every worktree compiles from nothing.

**Evidence.**
- One slot: a retail suite holds it for about 21 minutes (p90 1,271 s). The lane log records queuing 15 times.
- The five outcome tests are fixed at four jobs each. A saved retail run spent 903 s in them.
- sccache is used only in hosted CI. A full local build took 1,475 s.
- `alamo_game` translation units take 23 to 29 s each, with the PCH.
- `dev.cmd build` and `check` always run `cmake --preset` first, which is about 2.1 s of a 3.4 s no-op build.

**Proposal.**
1. **Two kinds of slot.** Keep one slot for the heavy suites (retail, Vulkan, traces) and allow two or three for `check` and the synthetic suite, which take 89 s at the median and can share 16 cores.
2. **Outcome jobs from the machine.** Replace the fixed `--jobs 4` with a cache variable (`ALAMO_OUTCOME_JOBS`) and make `PROCESSORS` match it. This is item 2 of `docs/development-speed-proposal-v6.md` and is still not done.
3. **A shared local cache.** Trial sccache with one cache directory for all worktrees and measure a second worktree's cold build against the PCH build. Keep whichever is faster; `docs/DECISIONS.md` "Build speed" already records that the two do not combine.
4. **Skip the warm configure.** Run `cmake --preset` only when a configure input changed. This is item 3 of v6.
5. **Worktree cleanup.** Remove the leftover folders under `.claude/worktrees`, junctions first.

**Done when.** Three lanes can run `dev.cmd check` at once without queuing, and the retail suite finishes in about ten minutes.

**Cost and risk.** Medium. Parallel checks can disturb timing-sensitive tests, so the slot change should be trialled on the synthetic suite first.

## 4. Check reliability: a failed check should mean broken code

**Problem.** `dev.cmd check` fails often for reasons that are not the change under test.

**Evidence.**
- 92 of 219 local `check` runs failed. 146 failures stopped in the synthetic suite.
- `alamo_core_doc_refs_lint` appears in 77 failing logs and `alamo_skills_check` in 50. Both scan untracked files, and the main checkout holds 13 untracked entries.
- Only 4 synthetic tests carry the `slow` label, so `--quick` skips almost nothing. Unlabelled tests take 41, 41, 34, 32 and 21 seconds.
- `alamo_test_slots_selftest` is recorded as flaky three times.

**Proposal.**
1. **Tracked files only.** The lints scan tracked files, plus untracked files that are staged. A draft document in the working tree no longer fails a code check.
2. **Lints first.** Run the Python lints before the build, so a lint failure costs seconds, not a build.
3. **Honest `slow` labels.** Label every synthetic test over about ten seconds. `check --quick` then becomes a real inner loop, and the full suite still runs before landing and in CI.
4. **Fix the flaky self-test** or move it out of the required set until it is stable.

**Done when.** The local `check` pass rate is above 85% for a week, and `check --quick` runs the synthetic tests in under 30 seconds.

**Cost and risk.** Small. Lower risk than any other item.

## 5. Code hot spots: two files everything touches

**Problem.** A small number of large files change in a large share of commits. Each change recompiles their includers and collides with other lanes.

**Evidence.**
- `tactical_battle.hpp` is 3,857 lines, has 38 includers and changed in 120 of 882 commits. `TacticalBattle` spans about 11,000 lines across its position-split files.
- `game_app.hpp` changed in 112 commits. `App` has about 309 methods over 17 files. `engine/apps/game` takes 23% of all engine file changes.
- `tag_ledger.inc` is generated and is the most-changed file (136 commits).
- Long functions: `script::make_script` (846 lines), `BattleAi::fill` (541), `TacticalAiWorld::read` (464).
- Layering: `render` includes `apps/sim`; `ai` and `lua` include each other, as do `ui` and `render`.
- `apps/headless` is about 8,000 lines with no tests.

**Proposal.** Split by responsibility, one seam per pull request, each declared as no behaviour change and proven by the CRC goldens:

1. **`TacticalBattle`.** Move state that only one subsystem uses behind that subsystem's own header (reinforcements is already ticketed as #1577). The goal is that a HUD or AI change no longer edits `tactical_battle.hpp`.
2. **`App`.** Continue the direction of the finished architecture boxes: move HUD assembly, input and the script harness into their own types that `App` owns, so `game_app.hpp` stops being the shared edit point.
3. **Tag ledger.** Find out why a generated file conflicts so often. If entries are appended in commit order, sort them by a stable key so parallel additions merge cleanly.
4. **Layering.** Move the two sim headers that `render` reads into a module below both, and break the `ai` and `lua` cycle at `bind_players.cpp`.

**Done when.** No header changes in more than 5% of commits over two weeks.

**Cost and risk.** Large, and it falls under tier-3 internals. `docs/DECISIONS.md` "Current focus: parity tiers 1 and 2 only" bars it without a named exception, in the way "Testable seams in apps/sim: exception to the current focus" granted one. The existing rule in "Big-file splits are by position, with named-namespace helpers" would also need amending, since this proposal splits by responsibility.

## 6. Nightly: a signal that is always red is no signal

**Problem.** The nightly workflow has not had a fully green run since 2026-11-22.

**Evidence.**
- `analyze` last passed on 2026-11-22 (issue #41). `asan` passed on 2026-12-12.
- `tests/analyze_baseline.txt` holds 354 accepted findings, up from 319 cited in `docs/DECISIONS.md`; 291 are C6262 (large stack frame).
- Three pull requests titled "green again" (#751, #900, #967) did not hold.

**Proposal.**
1. **Find the current failure** and fix it in one pull request.
2. **Fail on new findings only.** `analyze` compares against the baseline and fails when a finding is added, not when the count differs. Removing a finding updates the baseline automatically.
3. **Handle C6262 as a class.** Either raise the stack-frame threshold to a value the engine really needs or disable the warning, with the reason recorded. 291 baselined rows of one warning hide the other 63.
4. **Make red visible.** When the nightly fails two nights running, open an issue labelled `bug` and `ready-for-agent`. One issue, updated, not one per night.

**Done when.** Ten consecutive green nightly runs.

**Cost and risk.** Small.

## 7. Documents: one tracked source per topic

**Problem.** Analysis is redone because earlier analysis is untracked, and the repository carries a large weight of images.

**Evidence.**
- Six versions of the development-speed proposal and two of the multithreading proposal are untracked, so agents in other worktrees cannot read them. Four of the six v6 items are still open.
- `docs/research` holds four revisions of one refactoring document and three of another.
- `docs/evidence` tracks 420 files at 51.9 MB, about two thirds of the repository pack.
- About 137 places refer to a root glossary file that does not exist.
- `docs/DECISIONS.md` says decisions change only on Gabriel's word, yet eight sections were taken in unattended runs and one is ratified.
- `docs/GROUND_UP_WORKFLOW_DESIGN.md` is still labelled a proposal after later decisions overrode parts of it.

**Proposal.**
1. **One file per proposal.** Keep the latest version of each proposal, commit it, and delete the older versions. Git history holds the revisions. This file follows the same rule.
2. **A status line on each proposal:** proposed, accepted, done or dropped, with the issue numbers that carry it.
3. **Evidence out of git.** New evidence goes to a GitHub release or issue attachments, with a tracked Markdown index of links. Existing images stay until a history rewrite is judged worth it.
4. **Ratify or revert** the seven unratified unattended decisions in one sitting.
5. **Write the glossary** with the terms the skills already use, or remove the references.

**Done when.** `git status` on `main` shows no untracked documents, and a fresh clone is under 30 MB.

**Cost and risk.** Small. Rewriting history to shrink the pack is disruptive and is not proposed here.

## 8. Order of work

| Step | Items | Why here |
| --- | --- | --- |
| 1 | Section 4 (all), section 6 (items 1 and 2), section 7 (items 1 and 2) | Small, independent, and they make every later step cheaper to verify |
| 2 | Section 3 (items 1, 2 and 5), section 2 (all) | Unblocks parallel lanes and keeps them fed |
| 3 | Section 1, HUD layout only | Largest return; needs the faster loop from step 2 |
| 4 | Section 3 (items 3 and 4), section 6 (items 3 and 4) | Measured trials, kept only if they win |
| 5 | Section 5, then section 1 for the 3D view | Largest risk; wants the parity check in place first as a safety net |

Steps 1 and 2 are about a dozen small pull requests. Step 3 is the first that needs design work.

## 9. Decisions needed from Gabriel

1. **Focus exception for section 5.** Recommended: grant it for `TacticalBattle` and `App` only, since they are the measured hot spots.
2. **Build-speed scope for section 3.** `docs/DECISIONS.md` "Side goals deferred" keeps build speed off the plan. Recommended: allow the local-loop items, since they change tooling and not the engine.
3. **Agent triage (section 2).** Recommended: allow it for findings with a reproduction and a retail reference.
4. **Scene-parity gate (section 1).** Recommended: a recorded local run, matching `docs/DECISIONS.md` "Retail and GPU evidence is a recorded local run", not a hosted CI job.
5. **Evidence storage (section 7).** Recommended: release assets with a tracked index.
6. **The unratified decisions (section 7).** Each needs a yes or a revert.

## What this proposal does not cover

- The simulation thread and snapshot design in `docs/multithreading-rework-proposal-v2.md`.
- Thrawn's Revenge feature gaps in `docs/thrawns-revenge-full-support-proposal.md`.
- The weight of the review workflow itself (deslop, two-axis review, repeated suites). It is a real cost on one-line changes, but it is also what keeps the rework rate from being higher, so it should be revisited after section 1 lands and there is a parity check to lean on.
