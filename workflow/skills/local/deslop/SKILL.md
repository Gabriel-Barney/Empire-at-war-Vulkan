---
name: deslop
description: "Inspect the current change for unnecessary code and misleading commentary. Apply small, proven behaviour-preserving edits during implementation. Stay read-only during review."
---

# Clean up the change

Use the caller's diff and scope. During implementation include this task's staged, unstaged and new files
(`git status --short`, `git diff HEAD` and read new files). Keep other work intact. For an audit, inspect
the requested files at the pinned revision and report only. Skip generated output, vendored sources and fixtures.

1. Read the surrounding code, callers and tests. Look for duplicate conversions, redundant branches, stale
   comments, needless wrappers and error handling that obscures an established invariant. Judge the code
   on evidence. Authorship is irrelevant.
2. Prove each deletion safe. For example, remove a second bounds check only if the same index and container
   cannot change between checks. A Lua callback can invalidate that assumption. Keep validation at mod, file,
   save, GPU and public interfaces. Preserve lifetime, evaluation order, diagnostics and observable failures.
3. Preserve retail evidence, addresses, limit and lint tags, parity notes and explanations of unusual ordering.
   Respect `docs/DECISIONS.md`, `docs/SIMULATION.md` and `docs/MODS.md`. Leave uncertain cases in place.
4. In implementation mode make only local edits justified by this task. Keep unrelated formatting, architectural
   work and bug fixes out of the patch. In review mode give the location, redundant operation and proof instead.

Re-read the resulting diff. Report meaningful removals and the test that covers each, or say there were none.
Use the caller's final verification after edits. Standalone edits require the relevant checks in `AGENTS.md`.
