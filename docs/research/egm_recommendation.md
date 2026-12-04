# Evaluation & Recommendation: `google/elephant-goldfish-model` (EGM)

**Evaluated for:** Empire at War Vulkan  
**Repository:** [google/elephant-goldfish-model](https://github.com/google/elephant-goldfish-model) (Apache 2.0)  
**Date:** 2026-12-03

> [!IMPORTANT]
> **Summary verdict:** Do **not** adopt EGM wholesale as the repository's workflow—your existing `eaw-*` pipeline already covers most of EGM's mechanics and is tightly tailored to GitHub Issues, MSVC, and determinism rules. Instead, **borrow its strongest missing piece** (an iterative, zero-context adversarial review pass on written *specs* before ticket slicing), either as a small local `eaw-spec-review` skill or via opt-in personal plugin use on rare, large architectural designs.

---

## 1. What EGM Does

The **Elephant-Goldfish Model (EGM)** is a cross-client plugin/skill layer (Claude Code, Codex, Antigravity) for spec-driven design before coding. It combats long-session context pollution and confirmation bias by splitting design into two roles:

- **Elephant:** A long-context session that retains project history and drafts a design spec section-by-section with the human (writing no code).
- **Goldfish:** Fresh, zero-context reviewer subagents that inspect the draft and referenced files cold across adversarial lenses (scope, simplicity, comprehension, critique, implementation readiness) to expose unstated assumptions and gaps.

### Core EGM commands

| Command | Purpose |
| --- | --- |
| `/egm-bootstrap` | Walks an existing repo folder-by-folder to generate summary docs for the Elephant |
| `/egm-brainstorm` | Interactive clarifying questions → `concepts_brief.md` |
| `/egm-draft` | Section-by-section spec drafting → `docs/designs/` |
| `/egm-review` / `/egm-review-loop` | Multi-pass cold Goldfish review against qualitative rubrics |
| `/egm-resolve` | Interactive triage and patching of Goldfish findings in the Elephant session |
| `/egm-drift-report` | Compares checked-in design docs (`docs/designs/`) against live source code |

---

## 2. Overlap With Your Current Workflow

Your workflow in [GROUND_UP_WORKFLOW_DESIGN.md](file:///e:/Empire%20at%20war%20Vulkan/docs/GROUND_UP_WORKFLOW_DESIGN.md) and [workflow/skills/README.md](file:///e:/Empire%20at%20war%20Vulkan/workflow/skills/README.md) already implements most of EGM's core ideas:

| EGM capability | Already covered in Empire at War Vulkan |
| --- | --- |
| Ideation & clarifying interviews (`/egm-brainstorm`) | `eaw-grilling`, `eaw-grill-with-docs`, `eaw-wayfinder` |
| Spec & slice authoring (`/egm-draft`) | [eaw-to-spec/SKILL.md](file:///e:/Empire%20at%20war%20Vulkan/.agents/skills/eaw-to-spec/SKILL.md), `eaw-to-tickets`, `eaw-codebase-design` |
| Fresh-context "Goldfish" check on risky plans | [preplanning.md](file:///e:/Empire%20at%20war%20Vulkan/docs/agents/preplanning.md#L22-L24) already mandates a fresh read-only subagent (given the issue and steps, *not* your conclusions) whenever a change touches a shared API, simulation contract, save format, or build gate |
| Zero-context parallel review | [eaw-code-review/SKILL.md](file:///e:/Empire%20at%20war%20Vulkan/.agents/skills/eaw-code-review/SKILL.md#L13) runs two fresh-context parallel subagents (**Standards** vs. **Spec**) on diffs |

---

## 3. Where EGM Adds Genuine Value

1. **Adversarial review of *specs* before slicing tickets (`egm-review-loop` + `egm-resolve`)**  
   Currently, [eaw-to-spec/SKILL.md](file:///e:/Empire%20at%20war%20Vulkan/.agents/skills/eaw-to-spec/SKILL.md) synthesizes the conversation and publishes directly to GitHub Issues. Fresh-context subagents run during *preplanning* and post-code *diff review*, not iteratively on the spec itself. For large remaining systems ([README.md](file:///e:/Empire%20at%20war%20Vulkan/README.md#L49))—such as end-to-end story campaigns, animation state machines, map loading, audio hookups, or multi-module refactors—a cold Goldfish pass on the spec can catch missing determinism, save-format, or mod-compatibility edge cases before tickets and code are written.
2. **Periodic doc-vs-code drift auditing (`egm-drift-report`)**  
   In a ~555k-LOC AI-authored C++ engine governed by standing contracts ([DECISIONS.md](file:///e:/Empire%20at%20war%20Vulkan/docs/DECISIONS.md), `docs/SIMULATION.md`, `docs/MODS.md`), periodic cold drift audits can surface subtle divergence that unit tests and link lints do not catch.
3. **Multi-client parity**  
   EGM supports Claude Code, Codex, and Antigravity, matching the clients used on this repository.

---

## 4. Where EGM Would Hurt or Create Friction

- **Source-of-truth split:** This repo's workflow intentionally centers on GitHub Issues ([GROUND_UP_WORKFLOW_DESIGN.md](file:///e:/Empire%20at%20war%20Vulkan/docs/GROUND_UP_WORKFLOW_DESIGN.md#L13)) and [DECISIONS.md](file:///e:/Empire%20at%20war%20Vulkan/docs/DECISIONS.md), whereas EGM assumes checked-in `docs/designs/` specs. Running both creates duplicate planning stores and risks confusing agents.
- **Overhead on routine parity work:** Current focus is T1/T2 retail parity fixes and small vertical slices ([README.md](file:///e:/Empire%20at%20war%20Vulkan/README.md#L54-L56)). Multi-round Goldfish review loops on routine tickets burn tokens and work against the lead-time targets in [GROUND_UP_WORKFLOW_DESIGN.md](file:///e:/Empire%20at%20war%20Vulkan/docs/GROUND_UP_WORKFLOW_DESIGN.md#L141-L143).
- **Avoid `/egm-bootstrap`:** Walking a ~555k-LOC C++ engine directory-by-directory to generate summary docs is token-expensive and redundant with your existing architecture docs and doc-reference lint.

---

## 5. Recommended Options

### Option A (Recommended): Borrow the pattern as a local `eaw-spec-review` skill

Keep your single `eaw-*` workflow and GitHub Issues source of truth, and add one small user-invoked local skill under `workflow/skills/local/eaw-spec-review/` (registered in `workflow/skills/manifest.json` and generated via `python -I tools/skills.py generate`).

**What it would do:**
1. Take a GitHub Issue spec number (or draft spec text) before running `eaw-to-tickets`.
2. Spawn a **fresh, zero-context read-only subagent** given *only* the spec, `docs/DECISIONS.md`, `docs/SIMULATION.md`, `docs/MODS.md`, and the relevant source files—never the prior chat history.
3. Have the subagent critique strictly on concrete risks:
   - Unstated assumptions or missing edge cases
   - Simulation determinism, worker-count invariance, and CRC / `Behaviour:` impact
   - Save-format versioning and backward compatibility
   - Mod compatibility (no mod-specific special cases)
   - Test seams (whether the proposed seam is actually the highest/cleanest testable boundary)
4. Return findings to the main session for interactive triage with the maintainer, update the GitHub Issue spec, and optionally re-run once if major changes were made.

**Why this is highest ROI:** Zero extra plugin dependencies, no `docs/designs/` split, passes `tools/skills.py check`, and only runs when you invoke it on big/high-risk specs.

---

### Option B (Low-effort trial): Install EGM personally for selective use

Install EGM locally without changing repo files, and use it *only* on rare, large multi-subsystem RFCs or occasional doc drift audits:

- **Antigravity:** `agy plugin install https://github.com/google/elephant-goldfish-model`
- **Claude Code:**
  ```bash
  claude plugin marketplace add google/elephant-goldfish-model
  claude plugin install egm@egm
  ```
- **Codex CLI:**
  ```bash
  codex plugin marketplace add google/elephant-goldfish-model
  codex plugin add egm@egm
  ```

**Guardrails if using Option B:**
- Never run `/egm-bootstrap` on the repo.
- Keep `eaw-*` + GitHub Issues as the default workflow for all routine tickets.
- Use `/egm-review-loop` + `/egm-resolve` only for major architectural specs, then publish the settled outcome to GitHub Issues and [DECISIONS.md](file:///e:/Empire%20at%20war%20Vulkan/docs/DECISIONS.md).
- Use `/egm-drift-report` occasionally to check whether key docs have drifted from `engine/`.
