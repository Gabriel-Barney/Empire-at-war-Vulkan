## Outcome

Closes #<issue>. <!-- What is now true, in one or two sentences. -->

## Evidence

| Check | Where (commit) | Result |
| --- | --- | --- |
| `dev.cmd check` | local, `<sha>` | |
| `landing` | this pull request | |
<!-- A change with a game-data or GPU part: add the local dev.cmd suite retail / vulkan run with its counts and skip
     reasons (docs/DECISIONS.md "Retail and GPU evidence is a recorded local run"). -->

<!-- A mod fix needs a line "Mod fix: " and the issue and mod gap, written outside this comment, and the
     dev.cmd suite retail row at the head commit; landing fails without the row (docs/MODS.md "Mod fixes run the
     retail suite"). -->

## Behaviour

<!-- Required when the change touches a path in tests/simulation_paths.txt (landing fails without it): one line,
     "Behaviour: none", or "Behaviour: " and the scenarios and systems whose behaviour changes, with the test that
     shows it (docs/SIMULATION.md "Declared behaviour changes"). Write the line outside this comment. -->

## Merge danger

<!-- One-way or two-way door, and the blast radius: save format, determinism, shared interfaces, build or CI. -->
