# Project skills

The workflow skills for Claude Code and Codex come from one source (`docs/GROUND_UP_WORKFLOW_DESIGN.md` "One skill
source for Claude Code and Codex").

- `upstream/` is a verbatim copy of the selected skills from [mattpocock/skills](https://github.com/mattpocock/skills)
  at the revision in `manifest.json`, with its MIT `LICENSE`. Do not edit it by hand.
- `local/<name>/` holds a skill written for this repository (`SKILL.md` and Codex's `agents/openai.yaml`); its manifest
  entry says `"source": "local"` instead of an upstream path. Edit these files directly.
- `manifest.json` lists each skill: its upstream path, its invocation policy, and the local adaptations.
  - `"invocation": "user"`: only the user starts it (`/eaw-<name>` in Claude Code, `$eaw-<name>` in Codex). Setup,
    triage, specification, multi-session planning, handoff and retrospectives are user-invoked.
  - `"invocation": "model"`: the agent may also start it when the task calls for it (TDD, diagnosis, design, review,
    ticket creation and implementation).
  - An adaptation is an exact `find` / `replace` in one upstream file, or `append` text. A `find` that matches zero or
    several times fails generation, so an upstream update cannot silently drop a project change.
- `tools/skills.py generate` writes `.claude/skills/eaw-*/` (Claude's `disable-model-invocation`) and
  `.agents/skills/eaw-*/` (Codex's `agents/openai.yaml` policy) as ordinary checked-in files, renaming references
  between skills to their `eaw-` names. Never edit the generated folders.
- `tools/skills.py check` (CTest `alamo_skills_check`, synthetic, so `landing` runs it) fails when a generated file
  differs from the source, a skill's metadata does not parse or disagrees with the manifest, a skill reference does
  not resolve, or a hand-made project skill takes the `eaw-` prefix.

## Code health

Both clients route code changes through these steps automatically. CI checks the generated skills.
The agent makes the design judgements.

- `eaw-implement` runs `eaw-deslop` on the task before verification. After review fixes, it repeats
  cleanup on changed code and verifies the revised work before committing.
- `eaw-code-review` runs `eaw-thermo-nuclear-code-quality-review` read-only within Standards.
  Both reviewers use the same diff. Spec checks the brief independently.
- Each user-invoked `eaw-retro` for a coding session samples one related path for accumulated debt.
  The agent reports findings separately. Wider audits require an explicit request.

For a read-only audit, use `$eaw-thermo-nuclear-code-quality-review` in Codex or
`/eaw-thermo-nuclear-code-quality-review` in Claude Code. Specify the revision and subsystem or the whole
repository. For a local cleanup, use `$eaw-deslop` or `/eaw-deslop` and specify review or edit mode.
[Code health](../../docs/CODE_HEALTH.md) records the baseline and how to refresh it.

## Change a skill

Edit `manifest.json` (an adaptation, or the invocation policy), run `python -I tools/skills.py generate`, and commit the
source and both generated trees together.

## Add a local skill

Write `local/<name>/SKILL.md` (frontmatter `name: <name>` and a `description`) and `local/<name>/agents/openai.yaml`
(`interface.display_name` and `short_description`), add `"<name>": {"source": "local", "invocation": "user"}` to
`manifest.json`, and run `generate`. It becomes `eaw-<name>` in both clients, like the vendored skills. In Claude Code
the hooks in `.claude/settings.json` refuse edits to the generated folders and run `generate` after each edit here.

## Update from upstream

`python -I tools/skills.py vendor --revision <sha>` re-copies `upstream/` and records the revision. Then run `generate`,
fix any adaptation whose `find` no longer matches, and open a pull request with the upstream diff. Before merging,
start one user-invoked and one model-invoked skill in each client you use, and check that no personal or marketplace
skill has the same name.
