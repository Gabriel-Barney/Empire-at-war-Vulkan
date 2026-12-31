#!/usr/bin/env python3
"""The landing gate's logic (docs/GROUND_UP_WORKFLOW_DESIGN.md "Evidence and integration").

  landing_gate.py classify --event E [--base SHA --head SHA --body-file F --pr N --merge-commit --skip-behaviour]
                      which jobs a change needs: prints each path's class and writes code=, launcher= and
                      simulation=true|false to GITHUB_OUTPUT; a simulation change (tests/simulation_paths.txt) whose
                      pull request description F (or --pr N, fetched lazily only when needed) has no 'Behaviour:' line
                      fails, and so does a changed behaviour check reference (tests/goldens/behaviour/, other than a
                      new one) under 'Behaviour: none'. A push to main needs every job unless landing passed on main
                      at base, in which case unchanged launcher/ skips the launcher job and docs/skills-only changes
                      skip both engine and launcher
  landing_gate.py tested-run --tree SHA --repository-id N
                      for a push to main: writes tested_run=<id of the pull request run that already passed on exactly
                      this source tree>, or nothing, to GITHUB_OUTPUT
  landing_gate.py aggregate --classify R --code C --launcher C --docs R --engine R --launcher-job R
                      [--engine-primary R] [--lints R] [--tested-run ID --seed R]
                      [--event E --base SHA --head SHA --candidate SHA]
                      the one "landing" verdict from the job results; the candidate's commits go in the step summary
  landing_gate.py selftest
                      this script's own unit tests (CTest alamo_landing_gate_selftest)

.github/workflows/landing.yml calls it. Every failure prints a GitHub ::error:: line with the reason and exits 1.
Standard library only.
"""

from __future__ import annotations

import argparse
from collections import defaultdict, deque
import contextlib
import fnmatch
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parent.parent

# Only prose checked by the doc lint. docs/re/*.md feeds the tag-ledger lint and stays on the engine path.
_PROSE = re.compile(r"(?:README|AGENTS|CLAUDE|docs/(?:(?:agents|decisions|research|evidence)/)?[^/]+)\.md")
_SKILLS = ("workflow/skills/", ".agents/skills/", ".claude/skills/")
_GLOBAL_REBUILD_FILES = frozenset({"CMakeLists.txt", "CMakePresets.json", "engine/CMakeLists.txt"})
_GLOBAL_REBUILD_PREFIXES = ("cmake/", "engine/pch/", "toolchain/")
_HEADER_EXTS = (".h", ".hpp", ".inl", ".inc")
_SOURCE_EXTS = (".c", ".cc", ".cpp")
_CPP_EXTS = _HEADER_EXTS + _SOURCE_EXTS
_SCAN_ROOTS = ("engine", "tools")
_SCAN_SKIP_DIRS = frozenset({"third_party", "testdata", "build", ".git"})
_INCLUDE_RE = re.compile(rb'^\s*#\s*include\s*["<]([^">]+)[">]', re.M)
# The Command Center launcher (launcher/, Rust) has its own job, never the engine build (docs/DECISIONS.md "Command
# Center launcher"). Both jobs check the documents shared with alamo_game (engine/apps/game/list_check.cmake).
LAUNCHER = "launcher/"
_LAUNCHER_SHARED = frozenset({"launcher/src/testdata/game_flags.json", "launcher/src/testdata/video_options.json"})


class GateError(Exception):
    pass


def path_class(path: str) -> str:
    """'docs', 'skills', 'launcher' or 'code' for a repository-relative path with forward slashes; anything else cannot be
    classified."""
    if not path.strip() or path != path.strip() or path.startswith("/") or "\\" in path or re.match(r"^[A-Za-z]:", path) \
            or ".." in path.split("/"):
        raise GateError(f"cannot classify path {path!r}: expected a repository-relative path with forward slashes")
    if _PROSE.fullmatch(path):
        return "docs"
    if path.startswith(_SKILLS) or path == "tools/skills.py":
        return "skills"
    return "launcher" if path.startswith(LAUNCHER) and path not in _LAUNCHER_SHARED else "code"


def needs_code(files: list[str]) -> bool:
    """True when the change needs the engine job."""
    if not files:
        raise GateError("no changed files: nothing to classify")
    return any(path_class(f) == "code" for f in files)


def needs_launcher(files: list[str]) -> bool:
    """True when the change needs the launcher job: any path under launcher/, a shared one included."""
    return any(f.startswith(LAUNCHER) for f in files)


def _is_global_rebuild_trigger(path: str) -> bool:
    return path in _GLOBAL_REBUILD_FILES or path.startswith(_GLOBAL_REBUILD_PREFIXES)


def affected_translation_units(root: Path | str, files: list[str]) -> tuple[str, set[str]]:
    """Returns ('all', set()) when a global build/PCH/toolchain file changed, else ('affected', sources)
    containing every .c/.cc/.cpp under engine/ or tools/ transitively affected by `files` via `#include`."""
    norm_files = [f.replace("\\", "/") for f in files if f]
    if any(_is_global_rebuild_trigger(f) for f in norm_files):
        return "all", set()

    scan_prefixes = tuple(f"{top}/" for top in _SCAN_ROOTS)
    changed_cpp = [f for f in norm_files if f.startswith(scan_prefixes) and f.lower().endswith(_CPP_EXTS)]
    if not changed_cpp:
        return "affected", set()
    if not any(f.lower().endswith(_HEADER_EXTS) for f in changed_cpp):
        return "affected", {f for f in changed_cpp if f.lower().endswith(_SOURCE_EXTS)}

    root_str = os.fspath(root).rstrip("/\\")
    prefix_len = len(root_str) + 1
    scanned: list[tuple[str, str, str]] = []
    all_files: set[str] = set()
    by_include: dict[str, list[str]] = defaultdict(list)
    by_module_src: dict[tuple[str, str], list[str]] = defaultdict(list)

    for top in _SCAN_ROOTS:
        top_dir = os.path.join(root_str, top)
        if not os.path.isdir(top_dir):
            continue
        for dirpath, dirnames, filenames in os.walk(top_dir):
            dirnames[:] = [d for d in dirnames if d not in _SCAN_SKIP_DIRS]
            rel_dir = dirpath[prefix_len:].replace("\\", "/")
            for fn in filenames:
                if not fn.lower().endswith(_CPP_EXTS):
                    continue
                rel = f"{rel_dir}/{fn}"
                scanned.append((dirpath + os.sep + fn, rel, rel_dir))
                all_files.add(rel)
                inc_idx = rel.find("/include/")
                if inc_idx != -1:
                    by_include[rel[inc_idx + 9:]].append(rel)
                else:
                    src_idx = rel.find("/src/")
                    if src_idx != -1:
                        by_module_src[(rel[:src_idx], rel[src_idx + 5:])].append(rel)

    rev: dict[str, set[str]] = defaultdict(set)
    for full_path, rel, rel_dir in scanned:
        try:
            with open(full_path, "rb") as fh:
                data = fh.read()
        except OSError:
            continue
        if b"include" not in data:
            continue
        for m in _INCLUDE_RE.finditer(data):
            inc = m.group(1).decode("utf-8", "replace")
            if "\\" in inc:
                inc = inc.replace("\\", "/")
            matched = False
            if ".." in inc or inc.startswith("./"):
                cand = os.path.normpath(f"{rel_dir}/{inc}").replace("\\", "/")
            else:
                cand = f"{rel_dir}/{inc}"
            if cand in all_files:
                rev[cand].add(rel)
                matched = True
            if inc in all_files:
                rev[inc].add(rel)
                matched = True
            targets = by_include.get(inc)
            if targets:
                for target in targets:
                    rev[target].add(rel)
                matched = True
            if not matched:
                parts = rel_dir.split("/")
                for k in range(len(parts), 1, -1):
                    stargets = by_module_src.get(("/".join(parts[:k]), inc))
                    if stargets:
                        for target in stargets:
                            rev[target].add(rel)
                        break

    seen = set(changed_cpp)
    queue = deque(changed_cpp)
    while queue:
        cur = queue.popleft()
        for nxt in rev.get(cur, ()):
            if nxt not in seen:
                seen.add(nxt)
                queue.append(nxt)

    return "affected", {p for p in seen if p.lower().endswith(_SOURCE_EXTS)}


def split_plan(event: str, files: list[str], root: Path | None = None) -> tuple[int, str, int]:
    """Returns (shards, scope, affected_count) for sharding the Windows engine build across CI runners."""
    if event != "pull_request" or not files or not needs_code(files):
        return 1, "affected", 0
    scope, affected = affected_translation_units(REPO_ROOT if root is None else root, files)
    if scope == "all":
        return 14, "all", 0
    count = len(affected)
    if count >= 40:
        return min(16, max(2, (count + 27) // 28)), "affected", count
    return 1, "affected", count


def verdict(classify: str, code: str, docs: str, engine: str, launcher: str, launcher_job: str, *,
            tested_run: str = "", seed: str = "", lints: str | None = None,
            engine_primary: str | None = None, engine_test_shards: str | None = None,
            test_shards: int = 1, event: str = "") -> str | None:
    """None when landing passes, else the reason it fails. code and launcher are the classification's outputs, the
    rest GitHub's job results. Code needs the engine job (engine-primary on pull_request when provided, plus
    engine-test-shards when test_shards > 1, else engine) and a launcher path needs the launcher job; a change that
    needs neither needs the docs job (the launcher job runs the doc-reference lint too). The push/manual engine job may
    be skipped only when tested_run already passed on this tree and the seed job saved its compiler objects. When lints
    is not None for a code change, it must also succeed (or be skipped with a passing tested_run + seed on non-PR
    events)."""
    if classify != "success":
        return f"the path classification job is '{classify or 'missing'}'"
    if code not in ("true", "false") or launcher not in ("true", "false"):
        return f"unknown path classification code='{code}' launcher='{launcher}'"
    use_primary = engine_primary is not None and event == "pull_request"
    engine_name, engine_result = ("engine-primary", engine_primary) if use_primary else ("engine", engine)
    needed = [(job, result) for job, result, need in ((engine_name, engine_result, code),
                                                      ("launcher", launcher_job, launcher))
              if need == "true"]
    if use_primary and code == "true" and test_shards > 1 and engine_test_shards is not None:
        needed.append(("engine-test-shards", engine_test_shards))
    for job, result in needed or [("docs", docs)]:
        if job == "engine" and result == "skipped" and tested_run and seed == "success":
            continue
        if result != "success":
            return f"the {job} job is '{result or 'missing'}', and this change needs it"
    if code == "true" and lints is not None:
        if not (not use_primary and lints == "skipped" and tested_run and seed == "success") and lints != "success":
            return f"lints job {lints or 'missing'}"
    return None


SIMULATION_PATHS_FILE = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tests",
                                     "simulation_paths.txt")


def load_simulation_patterns(path: str = SIMULATION_PATHS_FILE) -> list[str]:
    with open(path, encoding="utf-8") as f:
        return [line.strip() for line in f if line.strip() and not line.lstrip().startswith("#")]


def _matches(path: str, pattern: str) -> bool:
    # A pattern ending in / is a folder prefix; otherwise fnmatch, where * also crosses /.
    return path.startswith(pattern) if pattern.endswith("/") else fnmatch.fnmatchcase(path, pattern)


def simulation_paths(files: list[str], patterns: list[str]) -> list[str]:
    """The changed files that are simulation code: matched by a pattern and by no !pattern (tests/simulation_paths.txt)."""
    keep = [p for p in patterns if not p.startswith("!")]
    drop = [p[1:] for p in patterns if p.startswith("!")]
    return [f for f in files if any(_matches(f, p) for p in keep) and not any(_matches(f, p) for p in drop)]


def behaviour_line(body: str) -> str | None:
    """The value of the PR body's first 'Behaviour: ...' line, or None.

    HTML comments (an unclosed one runs to the end) and fenced code blocks do not count. The line may be a list item
    or bold ('- Behaviour: none', '**Behaviour:** none') and the word is matched in any case. An unfilled placeholder
    ('Behaviour: <...>') is not a declaration."""
    text = re.sub(r"<!--.*?(-->|\Z)", "", body or "", flags=re.S)
    text = re.sub(r"^[ \t]*(```|~~~).*?^[ \t]*\1[^\n]*$", "", text, flags=re.S | re.M)
    m = re.search(r"^[ \t]*(?:[-*+][ \t]+)?(?:\*\*|__)?Behaviour:(?:\*\*|__)?[ \t]*(\S.*?)[ \t\r]*$", text,
                  flags=re.M | re.I)
    if not m or m.group(1).startswith("<"):
        return None
    return m.group(1)


def missing_behaviour_error(sim_files: list[str], body: str) -> str | None:
    """The error for a simulation change without a declaration, or None (docs/DECISIONS.md "Simulation changes are
    declared")."""
    if not sim_files or behaviour_line(body) is not None:
        return None
    shown = ", ".join(sim_files[:5]) + (f" and {len(sim_files) - 5} more" if len(sim_files) > 5 else "")
    return (f"this pull request changes simulation code ({shown}) but its description has no 'Behaviour:' line. "
            "Add a line 'Behaviour: none', or 'Behaviour: ' and the scenarios and systems that change, to the "
            "description, then re-run the failed jobs (docs/SIMULATION.md \"Declared behaviour changes\")")


BEHAVIOUR_REFERENCES = "tests/goldens/behaviour/"


def changed_reference_error(files: list[str], body: str, added: frozenset[str] = frozenset()) -> str | None:
    """The error for a pull request that changes or deletes a behaviour check reference without declaring a behaviour
    change, or None (docs/SIMULATION.md "Behaviour check"). A reference in `added` is a new scenario's: no change."""
    refs = sorted(f for f in files if f.startswith(BEHAVIOUR_REFERENCES) and f not in added)
    declared = behaviour_line(body)
    if not refs or (declared is not None and declared.strip().rstrip(".").lower() != "none"):
        return None
    shown = ", ".join(refs[:5]) + (f" and {len(refs) - 5} more" if len(refs) > 5 else "")
    return (f"this pull request changes behaviour check references ({shown}) but its 'Behaviour:' line is "
            f"'{declared or ''}'. A changed reference is a behaviour change: declare it as 'Behaviour: ' and the "
            "scenarios and systems that change, or restore the references (docs/SIMULATION.md \"Behaviour check\")")


TESTED_TREE = "tested-tree-"  # The engine job names its artifact this and the tree it checked (landing.yml).


def tested_run(tree: str, repository_id: int, api) -> str:
    """The id of a landing run of a pull request from this repository that passed on exactly this source tree, or ''.
    api(path) returns the decoded JSON of a repository REST path."""
    for artifact in api(f"actions/artifacts?name={TESTED_TREE}{tree}&per_page=100")["artifacts"]:
        run = artifact["workflow_run"]
        if artifact["expired"] or run["head_repository_id"] != repository_id:
            continue
        details = api(f"actions/runs/{run['id']}")
        if details["event"] != "pull_request" or details["path"] != ".github/workflows/landing.yml":
            continue
        if landing_passed(run["id"], api):
            return str(run["id"])
    return ""


def landing_passed(run_id: int, api) -> bool:
    # The required job, not the run: the run can still be finishing when the merge it allowed is pushed.
    jobs = api(f"actions/runs/{run_id}/jobs?per_page=100")["jobs"]
    return any(j["name"] == "landing" and j["conclusion"] == "success" for j in jobs)


def _main_landing_passed(base: str, api) -> bool:
    if not base or set(base) == {"0"}:
        return False
    runs = api(f"actions/workflows/landing.yml/runs?head_sha={base}&event=push&branch=main")["workflow_runs"]
    return any(landing_passed(run["id"], api) for run in runs)


def classify_push(base: str, head: str, api, changed_files) -> tuple[bool, bool, list[str]]:
    """Returns (code, launcher, files) for a push to main. Fails closed to (True, True, []) unless every changed path
    is classifiable and landing passed on main at base. When landing passed at base:
    - docs/skills-only changes skip both engine and launcher (the docs job runs);
    - changes with no launcher/ or toolchain/ paths skip launcher (docs/DECISIONS.md "A tree is checked once");
    - any launcher/ or toolchain/ change runs both engine (or seed) and launcher so Command Center is verified against
      toolchain changes and the full toolchain-engine-* cache is populated on main."""
    files = changed_files(base, head)
    if not files:
        return True, True, []
    code = needs_code(files)  # also validates every path
    launcher = needs_launcher(files) or any(f.startswith("toolchain/") for f in files)
    if launcher:
        return True, True, files
    if not _main_landing_passed(base, api):
        return True, True, []
    return code, False, files


def _gh_api(path: str) -> dict:
    return json.loads(subprocess.run(["gh", "api", f"repos/{os.environ['GH_REPO']}/{path}"], capture_output=True,
                                     encoding="utf-8", check=True).stdout)


_LOOKUP_ERRORS = (OSError, subprocess.CalledProcessError, ValueError, KeyError, TypeError)


def cmd_tested_run(a: argparse.Namespace, api=_gh_api) -> int:
    try:
        run = tested_run(a.tree, a.repository_id, api)
    except _LOOKUP_ERRORS as e:
        print(f"::warning::cannot look up an earlier run of this tree, so the engine job runs in full: {e!r}")
        run = ""
    print(f"tree {a.tree}: {f'passed in run {run}' if run else 'no passing pull request run, full check'}")
    _append("GITHUB_OUTPUT", f"tested_run={run}\n")
    return 0


def _append(env_var: str, text: str) -> None:
    path = os.environ.get(env_var)
    if path:
        with open(path, "a", encoding="utf-8", newline="\n") as f:
            f.write(text)


def _git_output(args: list[str], *, cwd: Path | str | None = None,
                check: bool = True) -> subprocess.CompletedProcess[str]:
    cmd = ["git"]
    if cwd is not None:
        cmd += ["-C", os.fspath(cwd)]
    cmd += ["-c", "core.quotepath=off", *args]
    return subprocess.run(cmd, capture_output=True, encoding="utf-8", check=check)


def _head_parents(cwd: Path | str | None = None) -> list[str]:
    proc = _git_output(["rev-list", "--parents", "-n", "1", "HEAD"], cwd=cwd, check=False)
    if proc.returncode != 0:
        return []
    parts = proc.stdout.strip().split()
    return parts[1:] if len(parts) > 1 else []


def _resolve_commit(ref: str, cwd: Path | str | None = None) -> str:
    if not ref:
        return ""
    proc = _git_output(["rev-parse", "--verify", f"{ref}^{{commit}}"], cwd=cwd, check=False)
    return proc.stdout.strip() if proc.returncode == 0 else ref


def _has_merge_base(base: str, head: str, cwd: Path | str | None = None) -> bool:
    if not base or not head:
        return False
    return _git_output(["merge-base", base, head], cwd=cwd, check=False).returncode == 0


def _resolve_diff_args(base: str, head: str, *, merge_commit: bool = False,
                       cwd: Path | str | None = None) -> list[str]:
    """Resolve git diff arguments for pull_request merge commits (including fetch-depth: 2) and standard ranges."""
    if merge_commit:
        parents = _head_parents(cwd)
        if len(parents) != 2:
            raise GateError(f"--merge-commit requires HEAD to have 2 parents, found {len(parents)}")
        if head:
            resolved_head = _resolve_commit(head, cwd)
            if parents[1] != resolved_head:
                raise GateError(f"HEAD^2 ({parents[1]}) does not match --head ({resolved_head})")
        return ["HEAD^1", "HEAD"]

    if _has_merge_base(base, head, cwd):
        return [f"{base}...{head}"]

    parents = _head_parents(cwd)
    if len(parents) == 2 and head:
        resolved_head = _resolve_commit(head, cwd)
        resolved_base = _resolve_commit(base, cwd) if base else ""
        base_ok = (not base) or (parents[0] == resolved_base) or (
            _git_output(["cat-file", "-e", f"{base}^{{commit}}"], cwd=cwd, check=False).returncode != 0
        )
        if parents[1] == resolved_head and base_ok:
            return ["HEAD^1", "HEAD"]

    return [f"{base}...{head}"]


def _git_diff_names(diff_args: list[str], *, added_only: bool = False,
                    cwd: Path | str | None = None) -> list[str]:
    # --no-renames lists a moved file at both paths, so moving code out of a simulation folder counts as touching it.
    args = ["diff", "--name-only", "--no-renames"]
    if added_only:
        args.append("--diff-filter=A")
    args.extend(diff_args)
    out = _git_output(args, cwd=cwd, check=True).stdout
    return [f for f in out.splitlines() if f]


def _changed_files(base: str, head: str, *, merge_commit: bool = False,
                   cwd: Path | str | None = None) -> list[str]:
    return _git_diff_names(_resolve_diff_args(base, head, merge_commit=merge_commit, cwd=cwd), cwd=cwd)


def _added_files(base: str, head: str, *, merge_commit: bool = False,
                 cwd: Path | str | None = None) -> list[str]:
    return _git_diff_names(_resolve_diff_args(base, head, merge_commit=merge_commit, cwd=cwd),
                           added_only=True, cwd=cwd)


def _fetch_pr_body(pr: str) -> str:
    try:
        return subprocess.run(["gh", "pr", "view", pr, "--json", "body", "-q", ".body"],
                              capture_output=True, encoding="utf-8", check=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        raise GateError(f"cannot read pull request #{pr} description for Behaviour check: {e}") from None


def cmd_classify(a: argparse.Namespace, changed_files=_changed_files, added_files=_added_files,
                 api=_gh_api, fetch_pr_body=_fetch_pr_body) -> int:
    root = Path(getattr(a, "root", "") or REPO_ROOT)
    merge_commit = bool(getattr(a, "merge_commit", False))
    skip_behaviour = bool(getattr(a, "skip_behaviour", False))
    changed_fn = ((lambda b, h: _changed_files(b, h, merge_commit=merge_commit, cwd=root))
                  if changed_files is _changed_files else changed_files)
    added_fn = ((lambda b, h: _added_files(b, h, merge_commit=merge_commit, cwd=root))
                if added_files is _added_files else added_files)

    files, sim, skills = [], set(), False
    if a.event == "pull_request":
        files = changed_fn(a.base, a.head)
        code, launcher = needs_code(files), needs_launcher(files)
        sim = set(simulation_paths(files, load_simulation_patterns()))
    else:
        # A push to main or a manual run fails closed to the full check. For a push whose previous main commit passed
        # landing, unchanged launcher/ skips the launcher job and docs/skills-only changes also skip the engine job;
        # an earlier pull request run on the same tree (tested_run, verdict) can still stand in for the engine job.
        code, launcher = True, True
        if a.event == "push":
            try:
                code, launcher, files = classify_push(a.base, a.head, api, changed_fn)
            except (GateError, *_LOOKUP_ERRORS) as e:
                print(f"::warning::cannot classify this push, so it gets a full check: {e!r}")
        if code and launcher:
            print("not a pull request: full check")
        elif not code:
            print(f"only docs or skills changed since {a.base}, where landing passed: no engine or launcher job")
            _append("GITHUB_STEP_SUMMARY",
                    f"Engine and launcher checks not repeated: only docs or skills changed since `{a.base}`, "
                    "where `landing` passed.\n")
        else:
            print(f"no launcher/ path changed since {a.base}, where landing passed: no launcher job")
            _append("GITHUB_STEP_SUMMARY",
                    f"Launcher check not repeated: no `launcher/` path changed since `{a.base}`, "
                    "where `landing` passed.\n")
    for f in files:
        shared = " (and launcher)" if f in _LAUNCHER_SHARED else ""
        kind = path_class(f)
        skills |= kind == "skills"
        print(f"{kind}{shared}{' (simulation)' if f in sim else ''}: {f}")
    if a.event == "pull_request" and not skip_behaviour:
        has_ref = any(f.startswith(BEHAVIOUR_REFERENCES) for f in files)
        added = frozenset(added_fn(a.base, a.head)) if has_ref else frozenset()
        changed_refs = any(f.startswith(BEHAVIOUR_REFERENCES) and f not in added for f in files)
        if sim or changed_refs:
            body = ""
            if a.body_file:
                with open(a.body_file, encoding="utf-8") as fh:
                    body = fh.read()
            elif getattr(a, "pr", ""):
                body = fetch_pr_body(a.pr)
            error = missing_behaviour_error(sorted(sim), body) or changed_reference_error(files, body, added)
            if error:
                raise GateError(error)
            if sim:
                declared = behaviour_line(body)
                print(f"Behaviour: {declared}")
                _append("GITHUB_STEP_SUMMARY",
                        f"### Simulation change\n\n`Behaviour: {declared}`\n\nThis run includes the synthetic `determinism` "
                        "entries. The ones that need game data run in the local `dev.cmd suite retail` that the pull "
                        "request records (docs/SIMULATION.md \"Declared behaviour changes\").\n\n")
    flag = lambda v: "true" if v else "false"
    out = f"code={flag(code)}\nlauncher={flag(launcher)}\nsimulation={flag(sim)}\n"
    if skills and not code:  # The engine runs these checks whenever it is selected.
        out += "skills=true\n"
    if a.event == "pull_request" and code:
        shards, split_scope, affected_tus = split_plan(a.event, files, root)
        if shards > 1:
            out += f"split=true\nshards={shards}\nsplit_scope={split_scope}\naffected_tus={affected_tus}\n"
    _append("GITHUB_OUTPUT", out)
    print(out, end="")
    return 0


def cmd_aggregate(a: argparse.Namespace) -> int:
    rows = [("event", a.event), ("head", a.head), ("base", a.base), ("tested candidate", a.candidate)]
    _append("GITHUB_STEP_SUMMARY", "### landing candidate\n\n| | |\n| --- | --- |\n"
            + "".join(f"| {k} | `{v or '-'}` |\n" for k, v in rows) + "\n")
    lints = getattr(a, "lints", None)
    engine_primary = getattr(a, "engine_primary", None)
    engine_test_shards = getattr(a, "engine_test_shards", None)
    test_shards = getattr(a, "test_shards", 1)
    print(f"classify={a.classify} code={a.code} launcher={a.launcher} docs={a.docs}"
          + (f" engine-primary={engine_primary}" if engine_primary is not None else "")
          + (f" engine-test-shards={engine_test_shards} test-shards={test_shards}"
             if engine_test_shards is not None else "")
          + f" engine={a.engine} launcher-job={a.launcher_job} tested-run={a.tested_run} seed={a.seed}"
          + (f" lints={lints}" if lints is not None else ""))
    reason = verdict(a.classify, a.code, a.docs, a.engine, a.launcher, a.launcher_job,
                     tested_run=a.tested_run, seed=a.seed, lints=lints,
                     engine_primary=engine_primary, engine_test_shards=engine_test_shards,
                     test_shards=test_shards, event=a.event)
    if reason:
        raise GateError(reason)
    if a.tested_run and a.engine == "skipped" and a.event != "pull_request":
        _append("GITHUB_STEP_SUMMARY", f"Engine check not repeated: run {a.tested_run} passed on this source tree.\n")
    print("landing: pass")
    return 0


def main(argv: list[str], changed_files=_changed_files, added_files=_added_files,
         api=_gh_api, fetch_pr_body=_fetch_pr_body) -> int:
    if argv == ["selftest"]:
        return selftest()
    p = argparse.ArgumentParser(prog="landing_gate.py", description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="command", required=True)
    c = sub.add_parser("classify")
    c.add_argument("--event", required=True)
    c.add_argument("--base", default="")
    c.add_argument("--head", default="")
    c.add_argument("--body-file", default="", help="the pull request description, for the Behaviour: line")
    c.add_argument("--pr", default="", help="pull request number; fetched lazily via gh pr view only when needed")
    c.add_argument("--merge-commit", action="store_true",
                   help="diff HEAD^1..HEAD on GitHub's 2-parent merge commit (fetch-depth: 2)")
    c.add_argument("--skip-behaviour", action="store_true",
                   help="skip PR Behaviour: validation (used by speculative engine-primary while classify enforces it)")
    c.add_argument("--root", default=str(REPO_ROOT), help="repository root for reverse #include impact analysis")
    t = sub.add_parser("tested-run")
    t.add_argument("--tree", required=True)
    t.add_argument("--repository-id", type=int, required=True)
    g = sub.add_parser("aggregate")
    for name in ("classify", "code", "launcher", "docs", "engine", "launcher-job", "tested-run", "seed",
                 "event", "base", "head", "candidate"):
        g.add_argument(f"--{name}", default="")
    g.add_argument("--engine-primary", default=None)
    g.add_argument("--engine-test-shards", default=None)
    g.add_argument("--test-shards", type=int, default=1)
    g.add_argument("--lints", default=None)
    a = p.parse_args(argv)
    try:
        if a.command == "classify":
            return cmd_classify(a, changed_files, added_files, api, fetch_pr_body)
        if a.command == "tested-run":
            return cmd_tested_run(a, api)
        return cmd_aggregate(a)
    except GateError as e:
        print(f"::error::{e}")
        return 1


# ------------------------------------------------------------------------------------------------- self-test

class _RunsMain:
    def run_main(self, argv: list[str], files: list[str] | None = None,
                 added: list[str] | None = None, api=None, fetch_pr_body=None,
                 use_real_git: bool = False) -> tuple[int, str, str, str]:
        """Runs main() as the workflow does; returns exit code, stdout, GITHUB_OUTPUT and GITHUB_STEP_SUMMARY."""
        with tempfile.TemporaryDirectory() as d:
            out_path, summary_path = os.path.join(d, "output"), os.path.join(d, "summary")
            old = {k: os.environ.get(k) for k in ("GITHUB_OUTPUT", "GITHUB_STEP_SUMMARY")}
            os.environ["GITHUB_OUTPUT"], os.environ["GITHUB_STEP_SUMMARY"] = out_path, summary_path
            buf = io.StringIO()
            changed_fn = _changed_files if use_real_git else (lambda base, head: list(files or []))
            added_fn = _added_files if use_real_git else (lambda base, head: list(added or []))
            pr_fn = _fetch_pr_body if fetch_pr_body is None else fetch_pr_body
            try:
                with contextlib.redirect_stdout(buf):
                    code = main(argv, changed_files=changed_fn, added_files=added_fn,
                                api=api, fetch_pr_body=pr_fn)
            finally:
                for k, v in old.items():
                    if v is None:
                        os.environ.pop(k, None)
                    else:
                        os.environ[k] = v
            read = lambda p: open(p, encoding="utf-8").read() if os.path.exists(p) else ""
            return code, buf.getvalue(), read(out_path), read(summary_path)


class _Tests(_RunsMain, unittest.TestCase):
    # classify
    def test_split_only_for_expensive_headers_on_pull_requests(self):
        with tempfile.TemporaryDirectory() as d:
            body = os.path.join(d, "body.md")
            with open(body, "w", encoding="utf-8") as f:
                f.write("Behaviour: none\n")
            for path, expected in [("engine/galactic/include/alamo/galactic/conflicts.hpp", True),
                                   ("engine/apps/sim/include/alamo/sim/battle/orders.inl", True),
                                   ("engine/apps/game/include/alamo/game/live_session_host.hpp", True),
                                   ("engine/apps/game/include/alamo/game/tactical_hud_feed.hpp", True),
                                   ("engine/galactic/src/conflicts.cpp", False)]:
                result, out, flags, _ = self.run_main(["classify", "--event", "pull_request", "--body-file", body],
                                                      [path])
                self.assertEqual(result, 0, out)
                self.assertEqual("split=true" in flags, expected, (path, flags))
                if expected:
                    self.assertIn("split_scope=affected\n", flags)
                    shards_line = [l for l in flags.splitlines() if l.startswith("shards=")]
                    self.assertEqual(len(shards_line), 1, flags)
                    self.assertGreaterEqual(int(shards_line[0].split("=", 1)[1]), 2)
                else:
                    self.assertNotIn("shards=", flags)
        self.assertNotIn("split=true", self.run_main(["classify", "--event", "push"])[2])

    def test_affected_translation_units_and_split_plan(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            def write(rel: str, text: str) -> None:
                p = root / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(text, encoding="utf-8")

            # Multi-hop: base.inl -> sibling mid.hpp -> /include/alamo/foo/pub.hpp -> a.cpp, b.cpp, c.cpp (<alamo/...>)
            write("engine/foo/include/alamo/foo/base.inl", "// leaf\n")
            write("engine/foo/include/alamo/foo/mid.hpp", '#include "base.inl"\n')
            write("engine/foo/include/alamo/foo/pub.hpp", '#include "mid.hpp"\n')
            write("engine/foo/src/a.cpp", '#include "alamo/foo/pub.hpp"\n')
            write("engine/bar/src/b.cpp", '#include "alamo/foo/pub.hpp"\n')
            write("engine/bar/include/alamo/bar/fixture.hpp", "#include <alamo/foo/pub.hpp>\n")
            write("engine/bar/src/c.cpp", "#include <alamo/bar/fixture.hpp>\n")
            write("engine/bar/src/unrelated.cpp", "#include <vector>\n")
            write("engine/foo/third_party/ignored.cpp", '#include "alamo/foo/pub.hpp"\n')

            scope, affected = affected_translation_units(root, ["engine/foo/include/alamo/foo/base.inl"])
            self.assertEqual(scope, "affected")
            self.assertEqual(affected, {"engine/foo/src/a.cpp", "engine/bar/src/b.cpp", "engine/bar/src/c.cpp"})

            # 1-hop sibling include and direct source change
            scope, affected = affected_translation_units(root, ["engine/bar/src/unrelated.cpp"])
            self.assertEqual((scope, affected), ("affected", {"engine/bar/src/unrelated.cpp"}))

            # Global rebuild triggers -> scope="all" & shards=14
            for trig in ("CMakeLists.txt", "CMakePresets.json", "cmake/clang-cl.cmake",
                         "engine/CMakeLists.txt", "engine/pch/pch.hpp", "toolchain/14_llvm.cmd"):
                self.assertEqual(affected_translation_units(root, [trig]), ("all", set()), trig)
                self.assertEqual(split_plan("pull_request", [trig], root), (14, "all", 0), trig)
                self.assertEqual(split_plan("push", [trig], root), (1, "affected", 0), trig)

            # Module CMakeLists.txt is NOT a global trigger
            self.assertEqual(affected_translation_units(root, ["engine/foo/CMakeLists.txt"]), ("affected", set()))

            # Missing engine/ and tools/ directories handled gracefully
            with tempfile.TemporaryDirectory() as empty:
                self.assertEqual(affected_translation_units(Path(empty), ["engine/foo/a.hpp"]), ("affected", set()))

            # Shard count scaling thresholds: <40 -> 1, 40 -> 2, 112 -> 4, 224 -> 8, 336 -> 12, 448 -> 16, 500 -> 16
            write("engine/scale/include/alamo/scale/big.hpp", "// big\n")
            for total, want_shards in ((39, 1), (40, 2), (112, 4), (224, 8), (336, 12), (448, 16), (500, 16)):
                for i in range(total):
                    p = root / f"engine/scale/src/tu_{i:03d}.cpp"
                    if not p.exists():
                        write(f"engine/scale/src/tu_{i:03d}.cpp", '#include "alamo/scale/big.hpp"\n')
                self.assertEqual(split_plan("pull_request", ["engine/scale/include/alamo/scale/big.hpp"], root),
                                 (want_shards, "affected", total), total)
            self.assertEqual(split_plan("push", ["engine/scale/include/alamo/scale/big.hpp"], root),
                             (1, "affected", 0))

            # --root flag in cmd_classify emits split outputs for synthetic root
            code, out, flags, _ = self.run_main(
                ["classify", "--event", "pull_request", "--root", str(root)],
                ["engine/scale/include/alamo/scale/big.hpp"])
            self.assertEqual(code, 0, out)
            self.assertIn("split=true\nshards=16\nsplit_scope=affected\naffected_tus=500\n", flags)

    def test_docs_only_change_needs_docs_job(self):
        self.assertFalse(needs_code(["README.md", "docs/DECISIONS.md", "docs/decisions/build.md",
                                     "docs/agents/preplanning.md"]))

    def test_skills_and_prose_require_the_docs_checks(self):
        files = ["workflow/skills/manifest.json", "workflow/skills/local/suite-record/SKILL.md",
                 ".agents/skills/eaw-review/agents/openai.yaml", ".claude/skills/eaw-review/SKILL.md",
                 "tools/skills.py", "docs/research/architecture-improvement-plan.md",
                 "docs/evidence/tr-map-layout-audit.md", "README.md"]
        result, out, flags, _ = self.run_main(["classify", "--event", "pull_request"], files)
        self.assertEqual((result, flags), (0, "code=false\nlauncher=false\nsimulation=false\nskills=true\n"), out)
        result, out, flags, _ = self.run_main(["classify", "--event", "pull_request"], files + ["launcher/src/mods.rs"])
        self.assertEqual((result, flags), (0, "code=false\nlauncher=true\nsimulation=false\nskills=true\n"), out)
        for other in ("tools/dev.py", "unknown.py", "engine/core/src/log.cpp", "launcher/src/testdata/game_flags.json",
                      "docs/evidence/fixture.json", ".github/workflows/landing.yml"):
            self.assertTrue(needs_code(files + [other]), other)

    def test_any_other_path_needs_engine_job(self):
        self.assertTrue(needs_code(["docs/DECISIONS.md", "tools/dev.py"]))
        self.assertTrue(needs_code(["docs/re/xml_tags.md"]))  # feeds the tag-ledger lint
        self.assertTrue(needs_code(["docs/shaders/catalog.json"]))

    def test_launcher_paths_need_the_launcher_job_only(self):
        launcher = ["launcher/src/mods.rs", "launcher/Cargo.lock", "launcher/assets/icon.png", "docs/DECISIONS.md"]
        self.assertEqual((needs_code(launcher), needs_launcher(launcher)), (False, True))
        self.assertEqual(path_class("launcher/src/pages/play.rs"), "launcher")
        mixed = ["launcher/x.rs", "tools/dev.py"]
        self.assertEqual((needs_code(mixed), needs_launcher(mixed)), (True, True))
        self.assertFalse(needs_launcher(["engine/apps/game/launcher/play_main.cpp", "README.md"]))

    def test_launcher_file_the_engine_tests_read_needs_both_jobs(self):
        for path in ("launcher/src/testdata/game_flags.json", "launcher/src/testdata/video_options.json"):
            self.assertEqual((path_class(path), needs_code([path]), needs_launcher([path])), ("code", True, True))

    def test_empty_change_list_fails(self):
        with self.assertRaises(GateError):
            needs_code([])

    def test_unclassifiable_path_fails(self):
        for bad in ("", " README.md", "/etc/passwd", "C:/x.md", "tools\\dev.py", "tools/../dev.py"):
            with self.assertRaises(GateError, msg=bad):
                needs_code(["README.md", bad])

    def test_classify_writes_the_job_output(self):
        code, out, output, _ = self.run_main(["classify", "--event", "pull_request", "--base", "b", "--head", "h"],
                                             ["README.md", "tools/dev.py"])
        self.assertEqual((code, output), (0, "code=true\nlauncher=false\nsimulation=false\n"))
        self.assertIn("code: tools/dev.py", out)
        self.assertEqual(self.run_main(["classify", "--event", "pull_request"], ["docs/SIMULATION.md"])[2],
                         "code=false\nlauncher=false\nsimulation=false\n")
        code, out, output, _ = self.run_main(["classify", "--event", "pull_request"],
                                             ["launcher/src/mods.rs", "launcher/src/testdata/game_flags.json"])
        self.assertEqual(output, "code=true\nlauncher=true\nsimulation=false\n")
        self.assertIn("launcher: launcher/src/mods.rs", out)
        self.assertIn("code (and launcher): launcher/src/testdata/game_flags.json", out)
        self.assertEqual(self.run_main(["classify", "--event", "pull_request"], ["launcher/src/mods.rs"])[2],
                         "code=false\nlauncher=true\nsimulation=false\n")
        self.assertEqual(self.run_main(["classify", "--event", "push"])[2],
                         "code=true\nlauncher=true\nsimulation=false\n")

    def test_push_classification_skips_unchanged_launcher_and_docs_only_engine(self):
        def push(files, landing="success", runs=({"id": 7},), base="b"):
            replies = {f"actions/workflows/landing.yml/runs?head_sha={base}&event=push&branch=main":
                           {"workflow_runs": list(runs)},
                       "actions/runs/7/jobs?per_page=100": {"jobs": [{"name": "launcher", "conclusion": "success"},
                                                                     {"name": "landing", "conclusion": landing}]}}
            code, out, output, summary = self.run_main(
                ["classify", "--event", "push", "--base", base, "--head", "h"], files, api=replies.__getitem__)
            self.assertEqual(code, 0, out)
            return output, summary
        docs_only = "code=false\nlauncher=false\nsimulation=false\n"
        code_only = "code=true\nlauncher=false\nsimulation=false\n"
        full = "code=true\nlauncher=true\nsimulation=false\n"

        out, summary = push(["README.md", "docs/DECISIONS.md"])
        self.assertEqual(out, docs_only)
        self.assertIn("Engine and launcher checks not repeated", summary)

        out, _ = push(["docs/DECISIONS.md", "tools/skills.py"])
        self.assertEqual(out, docs_only + "skills=true\n")

        for code_file in ("tools/dev.py", "docs/re/xml_tags.md", "engine/core/src/log.cpp"):
            out, summary = push(["README.md", code_file])
            self.assertEqual(out, code_only, code_file)
            self.assertIn("Launcher check not repeated", summary)

        # Any launcher/ or toolchain/ path keeps both engine (or seed) and launcher active; unclassifiable/empty fails closed.
        for other in ("launcher/src/mods.rs", "launcher/Cargo.toml", "launcher/src/testdata/game_flags.json",
                      "toolchain/12_rust.cmd", "toolchain/portable-msvc.py", "tools\\x.py"):
            self.assertEqual(push(["README.md", other])[0], full, other)
        self.assertEqual(push(["tools/dev.py", "launcher/src/mods.rs"])[0], full)
        self.assertEqual(push([])[0], full)
        self.assertEqual(push(["README.md"], landing="failure")[0], full)
        self.assertEqual(push(["tools/dev.py"], landing="failure")[0], full)
        self.assertEqual(push(["README.md"], landing=None)[0], full)  # still running
        self.assertEqual(push(["tools/dev.py"], landing=None)[0], full)
        self.assertEqual(push(["README.md"], runs=())[0], full)
        self.assertEqual(push(["tools/dev.py"], runs=())[0], full)
        self.assertEqual(push(["tools/dev.py"], base="0" * 40)[0], full)
        self.assertEqual(push(["tools/dev.py"], base="")[0], full)

        def broken(path):
            raise subprocess.CalledProcessError(1, "gh")
        self.assertEqual(self.run_main(["classify", "--event", "push", "--base", "b", "--head", "h"],
                                       ["README.md"], api=broken)[2], full)
        self.assertEqual(self.run_main(["classify", "--event", "push", "--base", "b", "--head", "h"],
                                       ["tools/dev.py"], api=broken)[2], full)
        self.assertEqual(self.run_main(["classify", "--event", "workflow_dispatch"], ["README.md"])[2], full)
        self.assertEqual(self.run_main(["classify", "--event", "workflow_dispatch"], ["tools/dev.py"])[2], full)

    def test_classify_fails_closed_without_output(self):
        for files in ([], ["tools\\x.py"]):
            code, out, output, _ = self.run_main(["classify", "--event", "pull_request"], files)
            self.assertEqual((code, output), (1, ""))
            self.assertIn("::error::", out)

    # aggregate
    # verdict(classify, code, docs, engine, launcher, launcher_job)
    def test_code_change_passes_only_on_engine_success(self):
        self.assertIsNone(verdict("success", "true", "skipped", "success", "false", "skipped"))
        for result in ("failure", "cancelled", "skipped", ""):
            self.assertIn("the engine job is", verdict("success", "true", "skipped", result, "false", "skipped"))

    def test_lints_job_verdict_when_provided(self):
        self.assertIsNone(verdict("success", "true", "skipped", "success", "false", "skipped", lints="success"))
        for result in ("failure", "cancelled", "skipped"):
            self.assertEqual(verdict("success", "true", "skipped", "success", "false", "skipped", lints=result),
                             f"lints job {result}")
        # Empty string fails closed as missing, while omitting lints (None) keeps legacy callers passing.
        self.assertEqual(verdict("success", "true", "skipped", "success", "false", "skipped", lints=""),
                         "lints job missing")
        # Non-code changes do not need lints even if skipped or empty.
        self.assertIsNone(verdict("success", "false", "success", "skipped", "false", "skipped", lints="skipped"))
        self.assertIsNone(verdict("success", "false", "success", "skipped", "false", "skipped", lints=""))
        # Tested-tree seed skips both engine and lints if lints was skipped, but still fails if lints failed or missing.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "true", "success",
                                  tested_run="7", seed="success", lints="skipped"))
        self.assertEqual(verdict("success", "true", "skipped", "skipped", "true", "success",
                                 tested_run="7", seed="success", lints="failure"),
                         "lints job failure")
        # CLI --lints flag propagates to aggregate and fails closed on empty string.
        code, out, _, _ = self.run_main(["aggregate", "--classify", "success", "--code", "true", "--launcher", "false",
                                         "--docs", "skipped", "--engine", "success", "--launcher-job", "skipped",
                                         "--lints", "failure"])
        self.assertEqual(code, 1)
        self.assertIn("::error::lints job failure", out)
        code, out, _, _ = self.run_main(["aggregate", "--classify", "success", "--code", "true", "--launcher", "false",
                                         "--docs", "skipped", "--engine", "success", "--launcher-job", "skipped",
                                         "--lints", ""])
        self.assertEqual(code, 1)
        self.assertIn("::error::lints job missing", out)

    def test_docs_change_passes_only_on_docs_success(self):
        self.assertIsNone(verdict("success", "false", "success", "skipped", "false", "skipped"))
        for result in ("failure", "cancelled", "skipped", ""):
            self.assertIn("the docs job is", verdict("success", "false", result, "skipped", "false", "skipped"))

    def test_launcher_change_passes_only_on_launcher_success(self):
        self.assertIsNone(verdict("success", "false", "skipped", "skipped", "true", "success"))
        for result in ("failure", "cancelled", "skipped", ""):
            self.assertIn("the launcher job is", verdict("success", "false", "success", "skipped", "true", result))

    def test_code_and_launcher_change_needs_both_jobs(self):
        self.assertIsNone(verdict("success", "true", "skipped", "success", "true", "success"))
        self.assertIn("the engine job is", verdict("success", "true", "skipped", "failure", "true", "success"))
        self.assertIn("the launcher job is", verdict("success", "true", "skipped", "success", "true", "failure"))

    def test_engine_may_be_skipped_only_for_a_tested_and_seeded_tree(self):
        def check(engine, tested, seed, launcher_job="success"):
            return verdict("success", "true", "skipped", engine, "true", launcher_job,
                           tested_run=tested, seed=seed)
        self.assertIsNone(check("skipped", "7", "success"))
        self.assertIsNone(check("success", "7", "failure"))  # the full check ran because seeding failed
        for engine, tested, seed in (("skipped", "", "success"), ("skipped", "7", "failure"), ("skipped", "7", ""),
                                     ("failure", "7", "success"), ("cancelled", "7", "success")):
            self.assertIn("the engine job is", check(engine, tested, seed))
        self.assertIn("the launcher job is", check("skipped", "7", "success", "failure"))

    def test_push_with_unchanged_launcher_skipped_verdicts(self):
        # Option 7B push: code=true, launcher=false, engine + lints skipped via tested_run + seed.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                  tested_run="7", seed="success", lints="skipped"))
        # Option 7B push where seed failed and engine + lints ran in full.
        self.assertIsNone(verdict("success", "true", "skipped", "success", "false", "skipped",
                                  tested_run="7", seed="failure", lints="success"))
        # Option 7B push with no tested_run: engine + lints must succeed; launcher skipped is fine.
        self.assertIsNone(verdict("success", "true", "skipped", "success", "false", "skipped",
                                  tested_run="", seed="skipped", lints="success"))
        self.assertIn("the engine job is", verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                                   tested_run="7", seed="failure", lints="skipped"))
        self.assertEqual(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                 tested_run="7", seed="success", lints="failure"), "lints job failure")
        # Option 7B docs-only push: code=false, launcher=false -> docs job decides landing.
        self.assertIsNone(verdict("success", "false", "success", "skipped", "false", "skipped",
                                  tested_run="", seed="skipped", lints="skipped"))
        self.assertIn("the docs job is", verdict("success", "false", "failure", "skipped", "false", "skipped",
                                                 tested_run="", seed="skipped", lints="skipped"))

    def test_tested_run_needs_a_passing_pull_request_run_of_this_repository(self):
        def find(expired=False, owner=1, event="pull_request", path=".github/workflows/landing.yml",
                 landing="success"):
            replies = {
                "actions/artifacts?name=tested-tree-abc&per_page=100":
                    {"artifacts": [{"expired": expired, "workflow_run": {"id": 7, "head_repository_id": owner}}]},
                "actions/runs/7": {"event": event, "path": path},
                "actions/runs/7/jobs?per_page=100": {"jobs": [{"name": "engine (primary)", "conclusion": "success"},
                                                              {"name": "landing", "conclusion": landing}]}}
            return tested_run("abc", 1, replies.__getitem__)
        self.assertEqual(find(), "7")
        for reason in ({"expired": True}, {"owner": 2}, {"owner": None}, {"event": "push"},
                       {"path": ".github/workflows/other.yml"}, {"landing": "failure"}, {"landing": None}):
            self.assertEqual(find(**reason), "", reason)
        self.assertEqual(tested_run("abc", 1, lambda path: {"artifacts": []}), "")

    def test_failed_lookup_means_a_full_check(self):
        def broken(path):
            raise subprocess.CalledProcessError(1, "gh")
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(cmd_tested_run(argparse.Namespace(tree="abc", repository_id=1), broken), 0)
        self.assertIn("full check", out.getvalue())

    def test_failed_missing_or_unknown_classification_fails(self):
        for result in ("failure", "cancelled", "skipped", ""):
            self.assertIn("the path classification job is",
                          verdict(result, "true", "skipped", "success", "false", "skipped"))
        for code, launcher in (("", "false"), ("maybe", "false"), ("true", ""), ("false", "maybe")):
            self.assertIn("unknown path classification",
                          verdict("success", code, "success", "success", launcher, "success"))

    def test_aggregate_exit_code_error_line_and_candidate_summary(self):
        ok = ["aggregate", "--classify", "success", "--code", "true", "--launcher", "false", "--docs", "skipped",
              "--engine", "success", "--launcher-job", "skipped",
              "--event", "pull_request", "--head", "h1", "--base", "b1", "--candidate", "m1"]
        code, out, _, summary = self.run_main(ok)
        self.assertEqual(code, 0)
        for row in ("| head | `h1` |", "| base | `b1` |", "| tested candidate | `m1` |"):
            self.assertIn(row, summary)
        code, out, _, summary = self.run_main(["aggregate", "--classify", "success", "--code", "true",
                                               "--launcher", "false", "--engine", "cancelled"])
        self.assertEqual(code, 1)
        self.assertIn("::error::the engine job is 'cancelled'", out)
        self.assertIn("| head | `-` |", summary)

    def test_speculative_engine_primary_and_engine_aggregation(self):
        # PR code change: engine-primary + lints decide landing; engine is skipped.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                  lints="success", engine_primary="success", event="pull_request"))
        # PR code + launcher change: engine-primary, lints, and launcher must all succeed.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "true", "success",
                                  lints="success", engine_primary="success", event="pull_request"))
        self.assertIn("the launcher job is", verdict("success", "true", "skipped", "skipped", "true", "failure",
                                                     lints="success", engine_primary="success", event="pull_request"))
        # PR code failure/cancelled/skipped/missing on engine-primary fails closed, even if engine or seed succeeded.
        for bad in ("failure", "cancelled", "skipped", ""):
            self.assertIn("the engine-primary job is",
                          verdict("success", "true", "skipped", "success", "false", "skipped",
                                  tested_run="7", seed="success", lints="success",
                                  engine_primary=bad, event="pull_request"), bad)
        # Seed cannot bypass lints on pull_request either.
        self.assertEqual(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                 tested_run="7", seed="success", lints="skipped",
                                 engine_primary="success", event="pull_request"),
                         "lints job skipped")
        # PR docs-only: engine-primary exited early (success) or skipped; docs decides landing.
        for primary_res in ("success", "skipped"):
            self.assertIsNone(verdict("success", "false", "success", "skipped", "false", "skipped",
                                      lints="skipped", engine_primary=primary_res, event="pull_request"))
            self.assertIn("the docs job is",
                          verdict("success", "false", "failure", "skipped", "false", "skipped",
                                  lints="skipped", engine_primary=primary_res, event="pull_request"))
        # PR launcher-only: engine-primary exited early (success) or skipped; launcher decides landing.
        for primary_res in ("success", "skipped"):
            self.assertIsNone(verdict("success", "false", "skipped", "skipped", "true", "success",
                                      lints="skipped", engine_primary=primary_res, event="pull_request"))
            self.assertIn("the launcher job is",
                          verdict("success", "false", "skipped", "skipped", "true", "failure",
                                  lints="skipped", engine_primary=primary_res, event="pull_request"))
        # Push seeded: engine-primary is skipped; seed stands in for engine and lints.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                  tested_run="9", seed="success", lints="skipped",
                                  engine_primary="skipped", event="push"))
        # Push full (and workflow_dispatch): engine-primary is skipped; engine + lints decide landing.
        for ev in ("push", "workflow_dispatch"):
            self.assertIsNone(verdict("success", "true", "skipped", "success", "true", "success",
                                      lints="success", engine_primary="skipped", event=ev))
            for bad in ("failure", "cancelled", "skipped", ""):
                self.assertIn("the engine job is",
                              verdict("success", "true", "skipped", bad, "true", "success",
                                      lints="success", engine_primary="skipped", event=ev), (ev, bad))
        # CLI --engine-primary wiring for PR pass/fail and push seeded summary.
        code, out, _, _ = self.run_main([
            "aggregate", "--classify", "success", "--code", "true", "--launcher", "false",
            "--docs", "skipped", "--lints", "success", "--engine-primary", "success",
            "--engine", "skipped", "--launcher-job", "skipped", "--event", "pull_request",
        ])
        self.assertEqual(code, 0, out)
        self.assertIn("engine-primary=success", out)
        code, out, _, _ = self.run_main([
            "aggregate", "--classify", "success", "--code", "true", "--launcher", "false",
            "--docs", "skipped", "--lints", "success", "--engine-primary", "failure",
            "--engine", "skipped", "--launcher-job", "skipped", "--event", "pull_request",
        ])
        self.assertEqual(code, 1, out)
        self.assertIn("::error::the engine-primary job is 'failure'", out)
        code, out, _, summary = self.run_main([
            "aggregate", "--classify", "success", "--code", "true", "--launcher", "false",
            "--docs", "skipped", "--lints", "skipped", "--engine-primary", "skipped",
            "--engine", "skipped", "--launcher-job", "skipped", "--tested-run", "42",
            "--seed", "success", "--event", "push",
        ])
        self.assertEqual(code, 0, out)
        self.assertIn("Engine check not repeated: run 42", summary)

    def test_lazy_pr_body_and_skip_behaviour(self):
        calls: list[str] = []

        def fake_fetch(pr: str) -> str:
            calls.append(pr)
            return body_text[0]

        body_text = [""]
        # Non-simulation PR skips gh pr view completely.
        code, out, flags, _ = self.run_main(
            ["classify", "--event", "pull_request", "--pr", "101"],
            ["engine/render/src/jam_fx.cpp"], fetch_pr_body=fake_fetch)
        self.assertEqual((code, calls), (0, []), out)
        self.assertIn("code=true\n", flags)

        # Simulation PR fetches PR body lazily and enforces Behaviour:.
        code, out, _, _ = self.run_main(
            ["classify", "--event", "pull_request", "--pr", "102"],
            ["engine/core/src/sim_rng.cpp"], fetch_pr_body=fake_fetch)
        self.assertEqual((code, calls), (1, ["102"]), out)
        self.assertIn("::error::this pull request changes simulation code", out)

        calls.clear()
        body_text[0] = "Behaviour: none\n"
        code, out, flags, summary = self.run_main(
            ["classify", "--event", "pull_request", "--pr", "103"],
            ["engine/core/src/sim_rng.cpp"], fetch_pr_body=fake_fetch)
        self.assertEqual((code, calls), (0, ["103"]), out)
        self.assertIn("simulation=true\n", flags)
        self.assertIn("Behaviour: none", summary)

        # Changed behaviour reference fetches PR body and rejects Behaviour: none.
        calls.clear()
        code, out, _, _ = self.run_main(
            ["classify", "--event", "pull_request", "--pr", "104"],
            ["tests/goldens/behaviour/alamo_headless_replay_workers.crc"],
            added=[], fetch_pr_body=fake_fetch)
        self.assertEqual((code, calls), (1, ["104"]), out)
        self.assertIn("changes behaviour check references", out)

        # --skip-behaviour skips PR body lookup and Behaviour validation (for speculative engine-primary).
        calls.clear()
        body_text[0] = ""
        code, out, flags, summary = self.run_main(
            ["classify", "--event", "pull_request", "--pr", "105", "--skip-behaviour"],
            ["engine/core/src/sim_rng.cpp"], fetch_pr_body=fake_fetch)
        self.assertEqual((code, calls), (0, []), out)
        self.assertIn("code=true\nlauncher=false\nsimulation=true\n", flags)
        self.assertEqual(summary, "")

    def test_shallow_depth_2_merge_commit_and_push_diff_resolution(self):
        with tempfile.TemporaryDirectory(prefix="lg_") as d:
            origin = Path(d) / "o"
            origin.mkdir()

            def git(repo: Path, *args: str) -> str:
                return subprocess.run(
                    ["git", "-C", str(repo), "-c", "core.longpaths=true", *args],
                    capture_output=True, encoding="utf-8", check=True,
                ).stdout.strip()

            def commit(repo: Path, files: dict[str, str], msg: str) -> str:
                for rel, text in files.items():
                    p = repo / rel
                    p.parent.mkdir(parents=True, exist_ok=True)
                    p.write_text(text, encoding="utf-8")
                git(repo, "add", "-A")
                git(repo, "commit", "-q", "-m", msg)
                return git(repo, "rev-parse", "HEAD")

            git(origin, "init", "-q", "-b", "main")
            git(origin, "config", "core.longpaths", "true")
            git(origin, "config", "user.email", "ci@example.com")
            git(origin, "config", "user.name", "CI")
            c0 = commit(origin, {
                "README.md": "v0\n",
                "tests/goldens/behaviour/existing.crc": "1\n",
            }, "initial")
            c1 = commit(origin, {"README.md": "v1\n"}, "main-1")
            git(origin, "checkout", "-q", "-b", "pr-branch")
            commit(origin, {"tools/dev.py": "# pr1\n"}, "pr-1")
            pr_head = commit(origin, {
                "tools/dev.py": "# pr2\n",
                "tests/goldens/behaviour/new_case.crc": "2\n",
            }, "pr-2")
            git(origin, "checkout", "-q", "main")
            base_tip = commit(origin, {"docs/DECISIONS.md": "main-2\n"}, "main-2")
            # Create GitHub-style merge candidate: HEAD^1 = base_tip, HEAD^2 = pr_head.
            git(origin, "checkout", "-q", "-b", "pr-merge", base_tip)
            git(origin, "merge", "-q", "--no-ff", "-m", "Merge PR", pr_head)

            # Full repo: base...head still resolves cleanly without --merge-commit.
            self.assertEqual(sorted(_changed_files(base_tip, pr_head, cwd=origin)),
                             ["tests/goldens/behaviour/new_case.crc", "tools/dev.py"])
            self.assertEqual(sorted(_added_files(base_tip, pr_head, cwd=origin)),
                             ["tests/goldens/behaviour/new_case.crc", "tools/dev.py"])

            # Shallow fetch-depth: 2 clone of the merge commit (merge-base between HEAD^1 and HEAD^2 is absent).
            shallow_pr = Path(d) / "sp"
            subprocess.run(["git", "-c", "core.longpaths=true", "clone", "-q", "--depth=2", "--branch", "pr-merge",
                            origin.as_uri(), str(shallow_pr)], check=True)
            self.assertFalse(_has_merge_base(base_tip, pr_head, cwd=shallow_pr))

            # --merge-commit resolves HEAD^1..HEAD (both with and without --base/--head).
            self.assertEqual(sorted(_changed_files(base_tip, pr_head, merge_commit=True, cwd=shallow_pr)),
                             ["tests/goldens/behaviour/new_case.crc", "tools/dev.py"])
            self.assertEqual(sorted(_changed_files("", "", merge_commit=True, cwd=shallow_pr)),
                             ["tests/goldens/behaviour/new_case.crc", "tools/dev.py"])
            self.assertEqual(sorted(_added_files(base_tip, pr_head, merge_commit=True, cwd=shallow_pr)),
                             ["tests/goldens/behaviour/new_case.crc", "tools/dev.py"])

            # Without --merge-commit, shallow depth-2 merge commit still falls back cleanly when parents match.
            self.assertEqual(sorted(_changed_files(base_tip, pr_head, cwd=shallow_pr)),
                             ["tests/goldens/behaviour/new_case.crc", "tools/dev.py"])
            self.assertEqual(sorted(_added_files(base_tip, pr_head, cwd=shallow_pr)),
                             ["tests/goldens/behaviour/new_case.crc", "tools/dev.py"])

            # End-to-end classify on the shallow depth-2 checkout with --merge-commit + --skip-behaviour.
            code, out, flags, _ = self.run_main(
                ["classify", "--event", "pull_request", "--base", base_tip, "--head", pr_head,
                 "--merge-commit", "--skip-behaviour", "--root", str(shallow_pr)],
                use_real_git=True)
            self.assertEqual(code, 0, out)
            self.assertIn("code=true\nlauncher=false\nsimulation=true\n", flags)

            # --merge-commit rejects a mismatched --head.
            with self.assertRaises(GateError):
                _changed_files(base_tip, c1, merge_commit=True, cwd=shallow_pr)

            # Shallow fetch-depth: 2 clone of main (single-parent commit).
            shallow_push = Path(d) / "su"
            subprocess.run(["git", "-c", "core.longpaths=true", "clone", "-q", "--depth=2", "--branch", "main",
                            origin.as_uri(), str(shallow_push)], check=True)
            # --merge-commit fails closed on a 1-parent commit.
            with self.assertRaises(GateError):
                _changed_files(c1, base_tip, merge_commit=True, cwd=shallow_push)
            # Single-commit push (base == HEAD^1): base...head works at depth 2.
            self.assertEqual(_changed_files(c1, base_tip, cwd=shallow_push), ["docs/DECISIONS.md"])
            # Multi-commit push where base (c0) is beyond depth 2: push classify fails closed to full check.
            code, out, flags, _ = self.run_main(
                ["classify", "--event", "push", "--base", c0, "--head", base_tip,
                 "--root", str(shallow_push)],
                api=lambda p: {"workflow_runs": []}, use_real_git=True)
            self.assertEqual((code, flags), (0, "code=true\nlauncher=true\nsimulation=false\n"), out)
            self.assertIn("cannot classify this push", out)


class _BehaviourTests(_RunsMain, unittest.TestCase):
    PATTERNS = ["engine/tactical/", "engine/core/src/sim_*.cpp", "tests/goldens/", "!*/tests/*"]

    def test_simulation_paths_come_from_the_list_minus_tests(self):
        sim = simulation_paths(["engine/tactical/combat/src/a.cpp", "engine/tactical/combat/tests/test_a.cpp",
                                "engine/core/src/sim_rng.cpp", "engine/core/src/log.cpp", "tests/goldens/x.crc",
                                "tools/dev.py"], self.PATTERNS)
        self.assertEqual(sim, ["engine/tactical/combat/src/a.cpp", "engine/core/src/sim_rng.cpp", "tests/goldens/x.crc"])

    def test_checked_in_list_parses_and_covers_simulation_modules(self):
        patterns = load_simulation_patterns()
        self.assertTrue(simulation_paths(["engine/tactical/combat/src/combat_system_damage.cpp"], patterns))
        self.assertTrue(simulation_paths(["engine/core/src/sim_crc.cpp"], patterns))
        self.assertTrue(simulation_paths(["engine/apps/game/rules/skirmish_rules.cpp",
                                          "engine/core/include/alamo/core/save_file.hpp"], patterns))
        self.assertFalse(simulation_paths(["engine/render/src/jam_fx.cpp", "tools/dev.py",
                                           "engine/galactic/tests/test_economy.cpp", "engine/jobs/bench/b.cpp",
                                           "engine/lua/tools/gen_bindings.py"], patterns))

    def test_behaviour_line(self):
        self.assertEqual(behaviour_line("## Behaviour\n\nBehaviour: none\n"), "none")
        self.assertEqual(behaviour_line("Behaviour:  battle tie-break (combat), skirmish_ai_a1 \r\n"),
                         "battle tie-break (combat), skirmish_ai_a1")
        for written in ("- Behaviour: none", "**Behaviour:** none", "behaviour: none", "* __Behaviour:__ none"):
            self.assertEqual(behaviour_line(written + "\n"), "none", written)
        self.assertIsNone(behaviour_line("## Behaviour\n\nnothing here\n"))
        self.assertIsNone(behaviour_line("Behaviour:\n"))
        self.assertIsNone(behaviour_line("Behaviour: <scenarios and systems>\n"))  # the unfilled placeholder
        # The template's example inside an HTML comment, an unclosed comment or a code block does not count.
        self.assertIsNone(behaviour_line("<!-- e.g.\nBehaviour: none\n-->\n"))
        self.assertIsNone(behaviour_line("text <!-- unclosed\nBehaviour: none\n"))
        self.assertIsNone(behaviour_line("```\nBehaviour: none\n```\n"))
        self.assertEqual(behaviour_line("```\nx\n```\nBehaviour: none\n"), "none")

    def test_simulation_change_needs_a_declaration(self):
        sim = ["engine/tactical/combat/src/a.cpp"]
        reason = missing_behaviour_error(sim, "## Behaviour\n\n<!-- Behaviour: none -->\n")
        self.assertIn("Behaviour:", reason)
        self.assertIn("engine/tactical/combat/src/a.cpp", reason)
        self.assertIsNone(missing_behaviour_error(sim, "Behaviour: none"))
        self.assertIsNone(missing_behaviour_error(sim, "Behaviour: unit pathing (movement), space_ai_b2"))
        self.assertIsNone(missing_behaviour_error([], ""))  # no simulation path: no line needed

    def test_changed_reference_needs_a_declared_change(self):
        ref = ["tests/goldens/behaviour/alamo_headless_replay_workers.crc", "engine/core/src/sim_rng.cpp"]
        for body in ("Behaviour: none\n", "**Behaviour:** None.\n", ""):
            reason = changed_reference_error(ref, body)
            self.assertIn("alamo_headless_replay_workers.crc", reason, body)
            self.assertIn("Behaviour check", reason)
        self.assertIsNone(changed_reference_error(ref, "Behaviour: rng stream order (combat), replay\n"))
        self.assertIsNone(changed_reference_error(["tests/goldens/mods/x.json"], "Behaviour: none\n"))
        self.assertIsNone(changed_reference_error(ref, "Behaviour: none\n", frozenset(ref[:1])))  # a new scenario
        with tempfile.TemporaryDirectory() as d:
            body = os.path.join(d, "body.md")
            for text, want in (("Behaviour: none\n", 1), ("Behaviour: rng stream order (combat), replay\n", 0)):
                with open(body, "w", encoding="utf-8") as f:
                    f.write(text)
                code, out, _, _ = self.run_main(["classify", "--event", "pull_request", "--body-file", body], ref)
                self.assertEqual(code, want, out)
                if want:
                    self.assertIn("::error::this pull request changes behaviour check references", out)
                    self.assertEqual(self.run_main(["classify", "--event", "pull_request", "--body-file", body], ref,
                                                   added=ref[:1])[0], 0)  # added, not changed

    def test_classify_undeclared_declared_and_non_simulation_changes(self):
        sim, other = ["engine/core/src/sim_rng.cpp"], ["engine/render/src/jam_fx.cpp"]
        with tempfile.TemporaryDirectory() as d:
            body = os.path.join(d, "body.md")
            for text, files, want, output_want in (
                    ("## Behaviour\n", sim, 1, ""),
                    ("Behaviour: none\n", sim, 0, "code=true\nlauncher=false\nsimulation=true\n"),
                    ("Behaviour: rng stream order (combat), skirmish_ai_a1\n", sim, 0,
                     "code=true\nlauncher=false\nsimulation=true\n"),
                    ("", other, 0, "code=true\nlauncher=false\nsimulation=false\n")):
                with open(body, "w", encoding="utf-8") as f:
                    f.write(text)
                code, out, output, summary = self.run_main(
                    ["classify", "--event", "pull_request", "--body-file", body], files)
                self.assertEqual((code, output), (want, output_want), out)
                if want:
                    self.assertIn("::error::", out)
                    self.assertIn("sim_rng.cpp", out)
                elif files is sim:
                    self.assertIn("code (simulation): engine/core/src/sim_rng.cpp", out)
                    self.assertIn("Simulation change", summary)
                    self.assertIn("determinism", summary)
                else:
                    self.assertNotIn("Simulation change", summary)

    def test_aggregate_with_engine_test_shards(self):
        # PR code change with test_shards=3 requires both engine-primary and engine-test-shards.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                  lints="success", engine_primary="success", engine_test_shards="success",
                                  test_shards=3, event="pull_request"))
        for bad in ("failure", "cancelled", "skipped", ""):
            reason = verdict("success", "true", "skipped", "skipped", "false", "skipped",
                             lints="success", engine_primary="success", engine_test_shards=bad,
                             test_shards=3, event="pull_request")
            self.assertIn("the engine-test-shards job is", reason, bad)
        # Single-shard PR (test_shards=1) ignores skipped engine-test-shards.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                  lints="success", engine_primary="success", engine_test_shards="skipped",
                                  test_shards=1, event="pull_request"))
        # Docs-only PR ignores skipped engine-test-shards.
        self.assertIsNone(verdict("success", "false", "success", "skipped", "false", "skipped",
                                  lints="skipped", engine_primary="success", engine_test_shards="skipped",
                                  test_shards=1, event="pull_request"))
        # Push to main uses engine/seed, ignoring skipped engine-test-shards.
        self.assertIsNone(verdict("success", "true", "skipped", "skipped", "false", "skipped",
                                  tested_run="7", seed="success", lints="skipped",
                                  engine_primary="skipped", engine_test_shards="skipped",
                                  test_shards=1, event="push"))
        # CLI flags propagate through cmd_aggregate.
        code, out, _, _ = self.run_main([
            "aggregate", "--classify", "success", "--code", "true", "--launcher", "false",
            "--docs", "skipped", "--lints", "success", "--engine-primary", "success",
            "--engine-test-shards", "failure", "--test-shards", "3",
            "--engine", "skipped", "--launcher-job", "skipped", "--event", "pull_request",
        ])
        self.assertEqual(code, 1)
        self.assertIn("::error::the engine-test-shards job is 'failure'", out)


def selftest() -> int:
    suite = unittest.TestSuite(unittest.defaultTestLoader.loadTestsFromTestCase(c) for c in (_Tests, _BehaviourTests))
    return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
