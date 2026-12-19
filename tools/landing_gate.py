#!/usr/bin/env python3
"""The landing gate's logic (docs/GROUND_UP_WORKFLOW_DESIGN.md "Evidence and integration").

  landing_gate.py classify --event E [--base SHA --head SHA --body-file F]
                      which jobs a change needs: prints each path's class and writes code=, launcher= and
                      simulation=true|false to GITHUB_OUTPUT; a simulation change (tests/simulation_paths.txt) whose
                      pull request description F has no 'Behaviour:' line fails, and so does a changed behaviour check
                      reference (tests/goldens/behaviour/, other than a new one) under 'Behaviour: none', and a mod fix
                      (a 'Mod fix:' line) or a mod golden change (tests/goldens/mods/) without a `dev.cmd suite retail`
                      line naming the head commit
  landing_gate.py aggregate --classify R --code C --launcher C --docs R --engine R --launcher-job R
                      [--event E --base SHA --head SHA --candidate SHA]
                      the one "landing" verdict from the job results; the candidate's commits go in the step summary
  landing_gate.py selftest
                      this script's own unit tests (CTest alamo_landing_gate_selftest)

.github/workflows/landing.yml calls it. Every failure prints a GitHub ::error:: line with the reason and exits 1.
Standard library only.
"""

from __future__ import annotations

import argparse
import contextlib
import fnmatch
import io
import os
import re
import subprocess
import sys
import tempfile
import unittest

# Only prose checked by the doc lint. docs/re/*.md feeds the tag-ledger lint and stays on the engine path.
_PROSE = re.compile(r"(?:README|AGENTS|CLAUDE|docs/(?:(?:agents|research|evidence)/)?[^/]+)\.md")
_SKILLS = ("workflow/skills/", ".agents/skills/", ".claude/skills/")
# Each of these changed frequently or reached over 100 objects in the fast build.
_BROAD_HEADERS = {
    "engine/galactic/include/alamo/galactic/campaign.hpp",
    "engine/galactic/include/alamo/galactic/conflicts.hpp",
    "engine/apps/sim/include/alamo/sim/tactical_battle.hpp",
    "engine/tactical/movement/include/alamo/tactical/movement/movement_system.hpp",
}
# The Command Center launcher (launcher/, Rust) has its own job, never the engine build (docs/DECISIONS.md "Command
# Center launcher"). The engine's tests read the files in _LAUNCHER_SHARED, so those are code too: the alamo_game flag
# list the launcher reads (engine/apps/game/list_flags_check.cmake, tools/package_smoke.py).
LAUNCHER = "launcher/"
_LAUNCHER_SHARED = frozenset({"launcher/src/testdata/game_flags.json"})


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


def verdict(classify: str, code: str, docs: str, engine: str, launcher: str, launcher_job: str) -> str | None:
    """None when landing passes, else the reason it fails. code and launcher are the classification's outputs, the
    rest GitHub's job results. Code needs the engine job and a launcher path the launcher job; a change that needs
    neither needs the docs job (the launcher job runs the doc-reference lint too)."""
    if classify != "success":
        return f"the path classification job is '{classify or 'missing'}'"
    if code not in ("true", "false") or launcher not in ("true", "false"):
        return f"unknown path classification code='{code}' launcher='{launcher}'"
    needed = [(job, result) for job, result, need in (("engine", engine, code), ("launcher", launcher_job, launcher))
              if need == "true"]
    for job, result in needed or [("docs", docs)]:
        if result != "success":
            return f"the {job} job is '{result or 'missing'}', and this change needs it"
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


def _visible_text(body: str) -> str:
    """The PR body without HTML comments (an unclosed one runs to the end) and fenced code blocks."""
    text = re.sub(r"<!--.*?(-->|\Z)", "", body or "", flags=re.S)
    return re.sub(r"^[ \t]*(```|~~~).*?^[ \t]*\1[^\n]*$", "", text, flags=re.S | re.M)


def _declared_line(body: str, word: str) -> str | None:
    """The value of the PR body's first '<word>: ...' line outside comments and code blocks, or None. The line may be
    a list item or bold ('- Behaviour: none', '**Behaviour:** none') and the word is matched in any case. An unfilled
    placeholder ('Behaviour: <...>') is not a declaration."""
    m = re.search(r"^[ \t]*(?:[-*+][ \t]+)?(?:\*\*|__)?" + re.escape(word) + r":(?:\*\*|__)?[ \t]*(\S.*?)[ \t\r]*$",
                  _visible_text(body), flags=re.M | re.I)
    if not m or m.group(1).startswith("<"):
        return None
    return m.group(1)


def behaviour_line(body: str) -> str | None:
    """The value of the PR body's first 'Behaviour: ...' line, or None (see _declared_line)."""
    return _declared_line(body, "Behaviour")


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


MOD_GOLDENS = "tests/goldens/mods/"


def mod_fix_line(body: str) -> str | None:
    """The value of the PR body's 'Mod fix: ...' line, or None; 'none' and 'no' declare that the change is not one."""
    value = _declared_line(body, "Mod fix")
    return None if value is None or value.strip().rstrip(".").lower() in ("none", "no") else value


def retail_suite_commits(body: str) -> list[str]:
    """The commits named on the PR body's `dev.cmd suite retail` lines (a backticked 7 to 40 digit hex), outside
    comments and code blocks."""
    return [sha.lower() for line in _visible_text(body).splitlines() if re.search(r"dev\.cmd suite retail\b", line)
            for sha in re.findall(r"`([0-9a-fA-F]{7,40})`", line)]


def missing_retail_suite_error(files: list[str], body: str, head: str) -> str | None:
    """The error for a mod fix, or a change to the mod goldens, whose description records no local `dev.cmd suite
    retail` run at the pull request's head, or None (docs/MODS.md "Mod fixes run the retail suite")."""
    goldens = sorted(f for f in files if f.startswith(MOD_GOLDENS))
    declared = mod_fix_line(body)
    if declared is None and not goldens:
        return None
    if head and any(head.lower().startswith(sha) for sha in retail_suite_commits(body)):
        return None
    why = f"is a mod fix ('Mod fix: {declared}')" if declared is not None else \
        f"changes the mod goldens ({', '.join(goldens[:5])}{' and more' if len(goldens) > 5 else ''})"
    return (f"this pull request {why} but its description records no local `dev.cmd suite retail` run at its head "
            f"commit `{head[:12] or '-'}`. Run `dev.cmd suite retail` at the head and add its Evidence row "
            "`` `dev.cmd suite retail` | local, `<sha>` | <counts and skip reasons> ``, then re-run the failed jobs "
            "(docs/MODS.md \"Mod fixes run the retail suite\")")


def _append(env_var: str, text: str) -> None:
    path = os.environ.get(env_var)
    if path:
        with open(path, "a", encoding="utf-8", newline="\n") as f:
            f.write(text)


def _changed_files(base: str, head: str) -> list[str]:
    # --no-renames lists a moved file at both paths, so moving code out of a simulation folder counts as touching it.
    out = subprocess.run(["git", "-c", "core.quotepath=off", "diff", "--name-only", "--no-renames",
                          f"{base}...{head}"], capture_output=True, encoding="utf-8", check=True).stdout
    return [f for f in out.splitlines() if f]


def _added_files(base: str, head: str) -> list[str]:
    out = subprocess.run(["git", "-c", "core.quotepath=off", "diff", "--name-only", "--no-renames", "--diff-filter=A",
                          f"{base}...{head}"], capture_output=True, encoding="utf-8", check=True).stdout
    return [f for f in out.splitlines() if f]


def cmd_classify(a: argparse.Namespace, changed_files=_changed_files, added_files=_added_files) -> int:
    skills = False
    if a.event != "pull_request":
        # A push to main runs the engine and launcher jobs both: every commit of main is fully tested, and its run
        # seeds the caches pull requests restore.
        code, launcher, sim = True, True, []
        print("not a pull request: full check")
    else:
        files = changed_files(a.base, a.head)
        code, launcher = needs_code(files), needs_launcher(files)
        sim = set(simulation_paths(files, load_simulation_patterns()))
        for f in files:
            shared = " (and launcher)" if f in _LAUNCHER_SHARED else ""
            kind = path_class(f)
            skills |= kind == "skills"
            print(f"{kind}{shared}{' (simulation)' if f in sim else ''}: {f}")
        body = ""
        if a.body_file:
            with open(a.body_file, encoding="utf-8") as fh:
                body = fh.read()
        error = missing_behaviour_error(sorted(sim), body) or changed_reference_error(
            files, body, frozenset(added_files(a.base, a.head))) or missing_retail_suite_error(files, body, a.head)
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
    if a.event == "pull_request" and any(
            f in _BROAD_HEADERS or f.startswith("engine/apps/sim/include/alamo/sim/battle/") for f in files):
        out += "split=true\n"
    _append("GITHUB_OUTPUT", out)
    print(out, end="")
    return 0


def cmd_aggregate(a: argparse.Namespace) -> int:
    rows = [("event", a.event), ("head", a.head), ("base", a.base), ("tested candidate", a.candidate)]
    _append("GITHUB_STEP_SUMMARY", "### landing candidate\n\n| | |\n| --- | --- |\n"
            + "".join(f"| {k} | `{v or '-'}` |\n" for k, v in rows) + "\n")
    print(f"classify={a.classify} code={a.code} launcher={a.launcher} docs={a.docs} engine={a.engine} "
          f"launcher-job={a.launcher_job}")
    reason = verdict(a.classify, a.code, a.docs, a.engine, a.launcher, a.launcher_job)
    if reason:
        raise GateError(reason)
    print("landing: pass")
    return 0


def main(argv: list[str], changed_files=_changed_files, added_files=_added_files) -> int:
    if argv == ["selftest"]:
        return selftest()
    p = argparse.ArgumentParser(prog="landing_gate.py", description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="command", required=True)
    c = sub.add_parser("classify")
    c.add_argument("--event", required=True)
    c.add_argument("--base", default="")
    c.add_argument("--head", default="")
    c.add_argument("--body-file", default="",
                   help="the pull request description, for its Behaviour: and Mod fix: lines and suite rows")
    g = sub.add_parser("aggregate")
    for name in ("classify", "code", "launcher", "docs", "engine", "launcher-job", "event", "base", "head",
                 "candidate"):
        g.add_argument(f"--{name}", default="")
    a = p.parse_args(argv)
    try:
        if a.command == "classify":
            return cmd_classify(a, changed_files, added_files)
        return cmd_aggregate(a)
    except GateError as e:
        print(f"::error::{e}")
        return 1


# ------------------------------------------------------------------------------------------------- self-test

class _RunsMain:
    def run_main(self, argv: list[str], files: list[str] | None = None,
                 added: list[str] | None = None) -> tuple[int, str, str, str]:
        """Runs main() as the workflow does; returns exit code, stdout, GITHUB_OUTPUT and GITHUB_STEP_SUMMARY."""
        with tempfile.TemporaryDirectory() as d:
            out_path, summary_path = os.path.join(d, "output"), os.path.join(d, "summary")
            old = {k: os.environ.get(k) for k in ("GITHUB_OUTPUT", "GITHUB_STEP_SUMMARY")}
            os.environ["GITHUB_OUTPUT"], os.environ["GITHUB_STEP_SUMMARY"] = out_path, summary_path
            buf = io.StringIO()
            try:
                with contextlib.redirect_stdout(buf):
                    code = main(argv, changed_files=lambda base, head: list(files or []),
                                added_files=lambda base, head: list(added or []))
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
                                   ("engine/galactic/src/conflicts.cpp", False)]:
                result, out, flags, _ = self.run_main(["classify", "--event", "pull_request", "--body-file", body],
                                                      [path])
                self.assertEqual(result, 0, out)
                self.assertEqual("split=true" in flags, expected)
        self.assertNotIn("split=true", self.run_main(["classify", "--event", "push"])[2])

    def test_docs_only_change_needs_docs_job(self):
        self.assertFalse(needs_code(["README.md", "docs/DECISIONS.md", "docs/agents/preplanning.md"]))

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
        shared = ["launcher/src/testdata/game_flags.json"]
        self.assertEqual((path_class(shared[0]), needs_code(shared), needs_launcher(shared)), ("code", True, True))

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


class _ModFixTests(_RunsMain, unittest.TestCase):
    HEAD = "0123456789abcdef0123456789abcdef01234567"
    ROW = "| `dev.cmd suite retail` | local, `0123456789ab` | 213 passed, 0 failed |\n"

    def test_mod_fix_line(self):
        self.assertEqual(mod_fix_line("Mod fix: #1900 hardpoint tag in Thrawn's Revenge\n"),
                         "#1900 hardpoint tag in Thrawn's Revenge")
        self.assertEqual(mod_fix_line("**Mod fix:** #1900\n"), "#1900")
        for body in ("", "Mod fix: none\n", "- Mod fix: No.\n", "Mod fix: <the mod gap>\n", "<!-- Mod fix: #1 -->\n"):
            self.assertIsNone(mod_fix_line(body), body)

    def test_retail_suite_commits(self):
        self.assertEqual(retail_suite_commits(self.ROW), ["0123456789ab"])
        self.assertEqual(retail_suite_commits("| `dev.cmd suite vulkan` | local, `0123456` | |\n"), [])
        self.assertEqual(retail_suite_commits("<!--\n" + self.ROW + "-->\n"), [])
        self.assertEqual(retail_suite_commits("dev.cmd suite retail at `ABCDEF1`\n"), ["abcdef1"])

    def test_mod_fix_needs_a_retail_row_at_the_head(self):
        fix = "Mod fix: #1900\n"
        self.assertIsNone(missing_retail_suite_error(["engine/data/src/a.cpp"], fix + self.ROW, self.HEAD))
        for body, head in ((fix, self.HEAD),  # no row
                           (fix + self.ROW, "fedcba9876543210fedcba9876543210fedcba98"),  # a row at an older commit
                           (fix + self.ROW, "")):  # no head to check against
            reason = missing_retail_suite_error(["engine/data/src/a.cpp"], body, head)
            self.assertIn("Mod fix: #1900", reason)
            self.assertIn("Mod fixes run the retail suite", reason)
        self.assertIsNone(missing_retail_suite_error(["engine/data/src/a.cpp"], "Mod fix: none\n", self.HEAD))
        self.assertIsNone(missing_retail_suite_error(["engine/data/src/a.cpp"], "", self.HEAD))

    def test_mod_golden_change_needs_a_retail_row(self):
        files = ["tests/goldens/mods/tr_space.json"]
        self.assertIn("tr_space.json", missing_retail_suite_error(files, "", self.HEAD))
        self.assertIsNone(missing_retail_suite_error(files, self.ROW, self.HEAD))

    def test_classify_fails_a_mod_fix_without_the_row(self):
        with tempfile.TemporaryDirectory() as d:
            body = os.path.join(d, "body.md")
            for text, want in (("Mod fix: #1900\n", 1), ("Mod fix: #1900\n" + self.ROW, 0), ("", 0)):
                with open(body, "w", encoding="utf-8") as f:
                    f.write(text)
                code, out, _, _ = self.run_main(["classify", "--event", "pull_request", "--head", self.HEAD,
                                                 "--body-file", body], ["engine/render/src/jam_fx.cpp"])
                self.assertEqual(code, want, out)
                if want:
                    self.assertIn("::error::this pull request is a mod fix", out)


def selftest() -> int:
    suite = unittest.TestSuite(unittest.defaultTestLoader.loadTestsFromTestCase(c)
                               for c in (_Tests, _BehaviourTests, _ModFixTests))
    return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
