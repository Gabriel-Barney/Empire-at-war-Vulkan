# Ponytail recommendation

December 3, 2026 · Empire at War Vulkan

## Decision

**Try Ponytail’s review approach on two pull requests. Keep the plugin out of the default setup.** Use the prompt below for a second pass after `eaw-code-review`. The trial needs only the prompt and the two diffs. [Ponytail review skill](https://github.com/DietrichGebert/ponytail/blob/main/skills/ponytail-review/SKILL.md) · [Project review skill](../../.agents/skills/eaw-code-review/SKILL.md)

The most useful idea is to trace the affected callers and look for existing code before adding another helper, option, or dependency. Our review already checks for speculative abstractions and duplication, so the extra pass earns its place by finding something actionable the first pass missed. The plugin’s automatic codebase map omits C++ and Lua, and its Node hooks add setup and session-wide instructions. [Codebase map](https://github.com/DietrichGebert/ponytail/blob/main/hooks/ponytail-map.js) · [Codex installation](https://github.com/DietrichGebert/ponytail/blob/main/INSTALL.md#codex)

The author’s benchmark reports 53% fewer source lines and 41% less time across 39 tasks in headless Claude Code with shell access disabled. Hidden checks passed in 87 of 90 runs with Ponytail and 86 of 90 without it. The effect on our Codex and Windows/MSVC workflow is unknown. This recommendation is based on source review and the published benchmark. [Upstream benchmark](https://github.com/DietrichGebert/ponytail/blob/main/benchmarks/results/2026-10-07-agentic.md) · [Full assessment](ponytail-assessment-2026-12-03.md)

## Trial

1. Pick one tooling or launcher PR and one tightly scoped engine fix. Run the usual review and project checks for each. [Build and test](../../README.md#build-and-test) · [Simulation rules](../SIMULATION.md)
2. Run the prompt below against the same diff and issue. Record which findings are new, which you would act on, and how much review time the pass adds.
3. Keep the prompt available on demand if the extra pass finds worthwhile changes with reasonable review effort. End the trial if it mostly repeats existing findings or prefers smaller diffs at the expense of required behavior or coverage.

## Prompt to try

> Review this diff against its issue and the repository rules. Trace the affected callers and look for existing helpers or patterns that could simplify the patch. Flag duplicate logic, unnecessary options or dependencies, and test gaps tied to a concrete regression. For each finding, cite the relevant file and line and describe the smallest change that preserves behavior. Report findings without editing files.
