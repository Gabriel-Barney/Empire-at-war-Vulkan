---
name: thermo-nuclear-code-quality-review
description: "Read-only structural review of a change, subsystem or repository. Find repeated decisions and unnecessary state, then rank concrete simplifications by benefit, effort and regression risk."
---

# Structural review

**Read only.** Use the caller's pinned diff for a change. Follow callers and tests for context and report
problems the change introduces or worsens. If scope is unclear, establish it before reviewing. Never expand
a routine review into a repository audit.

For a retrospective, trace one path in the selected subsystem using the supplied session snapshot.
Include existing code beyond the diff. Report the revision, path and at most one material finding,
checking for overlap with `docs/CODE_HEALTH.md`.

For an explicit audit pin the revision, inventory tracked first-party code by subsystem and sample both busy
and stable areas. Exclude generated and vendored output. Use recent change frequency, repeated blocks and
files crossing 1,000 lines as leads. Inspect actual paths before making claims. Record coverage and gaps.

## Test the design

- Trace one input through its owner, state updates, consumers and tests. Look for decisions repeated across
  layers, partially applied updates, nullable modes, scattered special cases and flags that can disagree.
- Try deleting a state copy, branch or forwarding layer. Compare the simpler path with the current one.
  Identify what becomes impossible to get wrong. Reject extra indirection that only relocates complexity.
- Compare apparently identical paths for differences in defaults, ordering, failure, ownership and lifetime.
  Keep independent test oracles. A repeated constant with a retail citation may be evidence worth preserving.
- Apply `docs/DECISIONS.md` including current focus and "Big-file splits are by position, with named-namespace
  helpers". Size alone never warrants a finding. Check `docs/SIMULATION.md` and `docs/MODS.md` where relevant.
  Preserve worker-count determinism, RNG and tick order, CRCs, save layout, retail behaviour and data-driven
  loading. Require evidence for parallelism and hot-path changes.

## Report

Lead with the most consequential verified findings. Cite the file and symbol, maintenance cost or failure
example, smallest change that removes it, expected benefit, regression risk and a test that could falsify it.
Distinguish rule violations from judgement calls. Skip lint findings, duplicates and speculative rewrites.
Say when no material finding survives inspection.

In a Standards review return findings to that pass within its budget. Keep Spec independent. For an audit
include estimated effort, blockers, existing issues and priority as in `docs/CODE_HEALTH.md`. Separate
eligible work from deferred proposals. Do not edit, publish tickets or run a second review from this skill.
