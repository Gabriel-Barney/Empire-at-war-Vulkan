---
name: suite-record
description: Classify a change's game-data or GPU tests, run the retail / vulkan / traces suite locally at the pull request's head, and record the run on the pull request.
---

# Suite record

Hosted CI runs only the synthetic suite, so a test with a game-data or GPU part carries its evidence as a local run
recorded on the pull request (`docs/DECISIONS.md` "Retail and GPU evidence is a recorded local run"). Each step ends
on its completion criterion; the next step starts only once it holds.

1. **Classify.** List every test the change adds or touches. For each, decide its suites the way the header of
   `tests/test_suites.txt` describes: run it with and without game data and Vulkan drivers, and a prerequisite it uses
   changes its output or prints a `SKIP` line. Give a test with a data or GPU part its line in `tests/test_suites.txt`.
   After adding or renaming a synthetic test, run `dev.cmd suite synthetic --write-required` and review the diff of
   `tests/required_synthetic.txt`. Done when every touched test is either listed with its suites or confirmed purely
   synthetic, and the list says which suites this change needs.
2. **Run at the head.** Commit and push, so the run's commit is the pull request's head with a clean tree. Run
   `dev.cmd suite <name>` for each needed suite (`retail`, `vulkan`, `traces`); `retail` is a required suite there, so
   missing game data fails the run instead of skipping. When a change is confined to a single non-simulation subsystem
   (`render`, `ui`, `audio`, `mods`, or `saves`) and touches no simulation, AI, or shared core paths, you may run the
   matching subsystem-scoped suite instead (for example `dev.cmd suite retail -- -L render` and
   `dev.cmd suite vulkan -- -L render`; see `docs/DEVELOPMENT.md` "Test suites"). Changes that touch simulation, AI,
   or shared core paths still record the full `retail` / `vulkan` suite. Done when each run has finished and its
   `build\test-results\report-<suite>.md` names the head commit.
3. **Record.** Add one row per suite to the pull request's Evidence table:
   `` `dev.cmd suite <name> [filter]` | local, `<sha>` | <passed / failed / skipped / flaky counts>; <each skip reason> ``.
   A failed or flaky entry gets its name and first failing line under the table. Write the whole body to a file and
   update it with `gh pr edit <n> --body-file <file>`. Done when the pull request's body shows a row for every needed
   suite at its current head commit.

A push after recording moves the head: run step 2 again for the suites the new commits can affect, and update the
rows.
