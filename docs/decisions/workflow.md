# Workflow, landing and evidence

How work is planned, checked, recorded and landed. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## One development entry point

Gabriel, 2026-11-21.

`dev.cmd` at the repository root is the only development command, for people, agents and CI alike. It stays a thin
shim: it checks that `toolchain\venv\Scripts\python.exe` exists (printing the remediation if not) and passes every
argument unchanged to `tools/dev.py`. The logic (doctor, check presets, suite, package, reports) lives in Python, not
in batch, and there is no `dev.ps1`. This replaces the PowerShell entry point proposed in
`docs/GROUND_UP_WORKFLOW_DESIGN.md`.

Why: the rest of the automation (`tools/test_suite.py`, the lints, the gate checks) is already Python, so the entry
point can share its code and test itself with `unittest`. Every caller (cmd, PowerShell, Git Bash, GitHub Actions,
Claude Code, Codex) runs the same command with exact argument lists and no execution-policy setup. Batch keeps only
what it does best: running on a bare machine and reporting a missing Python.

## Retail and GPU evidence is a recorded local run

Gabriel, 2026-11-21.

The GitHub repository is public. Hosted CI runs the synthetic suite only, and no self-hosted runner executes
pull-request code. Game data, retail captures and private mods never reach hosted CI. A change that needs the retail,
vulkan or traces suite (the evidence table of `docs/GROUND_UP_WORKFLOW_DESIGN.md`) is checked on the maintainer's
Windows machine with `dev.cmd suite <name>` at the pull request's head commit. The pull request records that commit,
the suite, and the counts and skip reasons from `build\test-results\report-<suite>.md`.

Why: a self-hosted runner on a public repository would run untrusted pull-request code on the machine that holds the
game install, and the retail data may not be copied to hosted runners.

Amended 2026-12-30 (Gabriel): changes confined to a single non-simulation subsystem (`render`, `ui`, `audio`, `mods`, or
`saves`) that touch no simulation, AI, or shared core paths may record the matching subsystem-scoped run
(`dev.cmd suite retail -- -L <subsystem>` / `dev.cmd suite vulkan -- -L <subsystem>`) on the pull request instead of
the full suite (`eaw-suite-record`). Changes to simulation, AI, or shared core still record the full suite.

## Separate capture runs

Gabriel, 2026-12-12.

Record retail and the port one game at a time. Finish one run before starting the next.
Use the same mod version, settings, resolution and starting state. Match the captures by
game event or elapsed time in the sequence. Keep the original files and timestamps separate.
Launch the port without a visible terminal window and retain its diagnostics in a log.

Running the games separately avoids competition for frame time and changes in window focus.
See `docs/MODS.md` under "Comparing retail and the port".

## Codex skills are generated, not acceptance-tested

Gabriel, 2026-11-21.

`tools/skills.py` keeps generating `.agents/skills/` for Codex from the same source as `.claude/skills/`, and
`alamo_skills_check` keeps checking both trees. The workflow is acceptance-tested in Claude Code only: no sample issue
is run in Codex, and no cross-client resume (one client plans, the other implements) is required. When Codex comes into
use, run one user-invoked and one model-invoked skill in it first and check for name clashes. Codex is in occasional
use since 2026-11-30 (Gabriel, 2026-12-01); those two checks are still to be run and their result recorded here.

Why: the cross-client proofs cost more than they buy for one maintainer working in Claude Code.

## Decisions live in DECISIONS.md

Gabriel, 2026-11-21. Split by topic on 2026-12-30, the recommended option of #2466, pending Gabriel's review.

The architecture decision records (ADRs) of `docs/GROUND_UP_WORKFLOW_DESIGN.md` are sections of `docs/decisions/<topic>.md`,
written as the introduction of `docs/DECISIONS.md` says; there is no `docs/adr/` folder. `docs/DECISIONS.md` is their
index: one line per section, which `tools/lint/check_doc_refs.py` keeps complete. Code cites a decision by its heading
in `docs/DECISIONS.md` whichever file holds it, so a section can move between files without touching code.
Simulation and mod rules stay in `docs/SIMULATION.md` and `docs/MODS.md`. Terms go in `GLOSSARY.md`, created when the
first term is settled.

Why: code already cites these headings and the lint checks them, so the index keeps every decision findable by its
heading. One file had grown to 116 KB, which every agent that needed one decision had to load or search.

## Simulation changes are declared

Gabriel, 2026-11-21 (#10).

A pull request that changes a path listed in `tests/simulation_paths.txt` has a `Behaviour:` line in its description,
`none` or the scenarios and systems whose behaviour changes, and `landing` fails one without it
(`docs/SIMULATION.md` "Declared behaviour changes"). This replaces the `Behaviour:` trailers on the head commit that
`docs/GROUND_UP_WORKFLOW_DESIGN.md` first proposed. The list is the definition of simulation code; a pull request that
moves code into or out of the simulation updates it.

Why: pull requests land squashed, and the squashed commit takes the pull request's title and description, not the head
commit's trailers. The description is where the declaration survives and where a reviewer reads it. A checked-in path
list can be checked against the diff; the issue's Risk field cannot.

## Pull requests land squashed without an up-to-date rule

Gabriel, 2026-11-21.

The `main` ruleset requires `landing` to pass but not that the branch be up to date with `main`. Pull requests land
by squash only, with linear history, and the branch is deleted after the merge. A break between two changes that
landed close together shows up in the `landing` run on the push to `main` and is fixed by a follow-up pull request.

Why: with the up-to-date rule, every landing forced a merge of `main` into each other open pull request and another
full `landing` run. The pull request run already tests the merge with `main` as it was then, so for one maintainer
the extra merges cost more than the rare break they catch. A merge queue would cover both, but GitHub offers it only
to repositories owned by an organization.

## A tree is checked once

Gabriel, 2026-12-24.

A push to `main` skips the engine job when a pull request run of `landing` from this repository already passed on
exactly the same git tree. A short `seed` job adds that run's compiler objects to `main`'s cache instead. The launcher
job still runs. A different tree, a failed lookup or a failed `seed` runs the engine job in full, and so does a manual
run. This replaces the rule that every push to `main` runs the engine job.

Why: pull requests land one at a time and up to date, so `main` rebuilt what had just passed. On 2026-12-24 all five
merges had the pull request's tree, and `main`'s runs took 54 of the 123 minutes. The seed trusts objects compiled by a
same-repository branch, whose authors can already land code here. Forks are excluded.

Extended the same day (Gabriel): a push that adds only prose or skills to a commit of `main` whose own `landing` passed
also skips the engine job, as such a pull request already does. If that earlier run is unfinished or failed, the push
gets the full run.

Amended 2026-12-30 (Gabriel, #2435, Option 7B): a push to `main` also skips the `launcher` job when no `launcher/` or
`toolchain/` path changed since `github.event.before` and `before`'s `landing` passed on `main`. On a seeded `main`
push, `seed` checks and ensures `main`'s slim engine toolchain cache (and, when `launcher` is skipped, the full engine
toolchain cache) exists for subsequent pull requests. Any push that touches `launcher/` or `toolchain/`, lacks a passing
`landing` on `before`, fails the lookup, or runs via `workflow_dispatch` still runs `launcher` in full. Why: unchanged
`main` pushes were spinning up a Windows runner and rebuilding the launcher crate on every non-launcher merge despite
nothing under `launcher/` or `toolchain/` changing.

## A branch is updated only when its files overlap

Gabriel, 2026-12-30.

A finished pull request is pushed at once and lands without taking in `main` first. `dev.cmd land` stops it for an
update only when `main` changed a code file the pull request also changes after its `landing` run started. Lists such as
`CMakeLists.txt` and `tests/required_synthetic.txt` count only when they conflict: many pull requests add a line. So does
prose. Merges still happen one at a time, but the next one does not wait for `main`'s run; it stops only while `main`'s
last finished run did not pass. Dependent tickets share a pull request instead of stacking. This replaces the instruction of
2026-12-24 to bring in `main` before every push. "A tree is checked once" still applies when `main` has not moved.

Why: the last 100 pull requests held 53 separate merges of `main`. 24 had no conflict, 14 conflicted only because a
stacked branch had been squashed below them, 5 only in shared lists or prose (4 in `tools/lint/maintainability.txt`),
and 10 in code. The cost is that two changes in different files can each pass and break `main` together. None of the 15
merges since 2026-12-18 that landed after `main` had moved did so. `main`'s full run catches such a break.

Budgets in `tools/lint/maintainability.txt` are lowered in a pull request of their own for the same reason: 22 of the 26
commits among the last 160 that changed the file only lowered one.

GitHub's merge queue would test each combination before it lands. It needs a repository owned by an organization, which
can be a free one now that this repository is public. Reconsider it if `main` starts breaking: the move changes the
roadmap page's address and needs a `merge_group` run, and a queue does not resolve conflicts either.

## The roadmap is the issue tracker

Gabriel, 2026-11-22 ("Import everything"; GitHub Pages for the roadmap page).

All open work of the old roadmap store became GitHub issues (#44-#163), and the store is no longer updated. The roadmap
page (docs/DEVELOPMENT.md "Roadmap") draws the flowchart from `docs/roadmap/flow.json` and reads the issues live, joining them to
boxes through `roadmap:<box>` labels; it is published with GitHub Pages.

Amended 2026-12-05 (Gabriel: the roadmap should update itself when work completes, without a landing for each change):
the chart moved from `docs/roadmap/flow.json` into the open issue labelled `roadmap-chart`, which the page reads with
the other issues, and the README keeps no copy of the progress. A box is done when its issues are closed; a chart change
is an issue edit (`tools/roadmap_flow.py pull` / `push`). Only a change to the page itself needs a pull request.

Amended 2026-12-30 (Gabriel: issues are sorted into boxes automatically, without being asked): whoever files an issue
labels its box, and `.github/workflows/sort-issues.yml` gives every open issue without one the box of the earlier issues
most like it, or a new box when none is, marked `box-auto` until triage confirms it (`tools/roadmap_flow.py sort`).

## Ticket creation and implementation are model-invoked

Gabriel, 2026-12-11.

`eaw-to-tickets` and `eaw-implement` are `"invocation": "model"` in `workflow/skills/manifest.json`, so the agent may
start them when the work calls for it instead of waiting for `/eaw-to-tickets` or `/eaw-implement`. Setup, triage,
specification, multi-session planning, handoff and retrospectives stay user-invoked.

Why: the user drives most work in unattended runs that break plans into tickets and implement them, and a user-only
gate on those two steps only added a round trip. Publishing issues and opening pull requests still go through the
client's permissions.

## Implementation tasks land automatically

Gabriel, 2026-12-12.

By default, the implementing agent takes verified work through a pull request, waits for `landing`,
squash-merges the checked commit into `main` and syncs local `main`. A user request to stop earlier
takes precedence. Client permissions and repository protections still apply.

This lets an unattended run finish the task without a separate handoff after commit or CI.
The agent follows `docs/DEVELOPMENT.md` "Automatic landing" for its own work. Other pull requests
keep their existing merge process.
