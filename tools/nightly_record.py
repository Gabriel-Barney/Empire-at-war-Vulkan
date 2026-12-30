#!/usr/bin/env python3
"""The nightly checks' record: the issue whose body holds each preset's dated last-passing commit, and one bug issue for
each preset that fails.

  nightly_record.py update --body-file F --results analyze=success[,asan=failure] --sha SHA --date YYYY-MM-DD --run URL
                     prints F's body with each successful preset's row replaced and each preset's last result set
  nightly_record.py issues --results analyze=success[,asan=failure] --logs DIR --sha SHA --run URL
                     through gh: opens the issue "Nightly check failing: <preset>" for each preset that did not pass, or
                     rewrites its body when it is open already, and closes it when the preset passes. DIR holds the run's
                     artifacts, whose dev.cmd logs give the diagnostics
  nightly_record.py selftest
                     this script's own unit tests (CTest alamo_nightly_record_selftest)

.github/workflows/nightly.yml runs it after the checks and writes the result back to the issue titled
"Nightly checks: last passing" (docs/DECISIONS.md "clang-cl is the only compiler"). A failed or cancelled preset keeps its
last-passing row; only its "last run" column changes. Any result but success opens the issue, because a job that ran
out of time can end as cancelled. Standard library only.
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TITLE = "Nightly checks: last passing"
HEADER = ("Updated by `.github/workflows/nightly.yml` (`tools/nightly_record.py`); do not edit by hand.\n\n"
          "| Preset | Last passing | Commit | Run | Last run |\n| --- | --- | --- | --- | --- |\n")
_ROW = re.compile(r"^\| `(?P<preset>[\w-]+)` \| (?P<date>[^|]*) \| (?P<sha>[^|]*) \| (?P<run>[^|]*) \| (?P<last>[^|]*) \|$")


def parse(body: str) -> dict[str, dict[str, str]]:
    rows = {}
    for line in (body or "").splitlines():
        m = _ROW.match(line.strip())
        if m:
            rows[m["preset"]] = {k: m[k].strip() for k in ("date", "sha", "run", "last")}
    return rows


def update(body: str, results: dict[str, str], sha: str, date: str, run: str) -> str:
    rows = parse(body)
    for preset, result in results.items():
        row = rows.setdefault(preset, {"date": "never", "sha": "-", "run": "-", "last": "-"})
        if result == "success":
            row.update(date=date, sha=f"`{sha[:12]}`", run=f"[run]({run})")
        row["last"] = f"{result} {date} ([run]({run}))"
    return HEADER + "".join(f"| `{p}` | {r['date']} | {r['sha']} | {r['run']} | {r['last']} |\n"
                            for p, r in sorted(rows.items()))


FAILING = "Nightly check failing: "
LABELS = "bug,needs-triage,roadmap:PROC"  # docs/agents/triage-labels.md
_DIAGNOSTIC = re.compile(r'^[^"]*(\berror: |\*\*\*(Failed|Timeout|Exception))')
MAX_DIAGNOSTICS = 20


def gh(*args: str) -> str:
    p = subprocess.run(["gh", *args], capture_output=True, text=True, encoding="utf-8")
    if p.returncode:
        raise SystemExit(f"nightly_record.py: gh {' '.join(args[:2])} failed: {p.stderr.strip()}")
    return p.stdout


def diagnostics(logs: str, preset: str) -> list[str]:
    """The first diagnostics of the preset's failed dev.cmd run; none when it stopped before or outside dev.cmd."""
    # nightly-<preset>-<run>-<attempt>: a rerun leaves the earlier attempts' artifacts
    attempts = sorted(Path(logs).glob(f"nightly-{preset}-*"), key=lambda p: int(p.name.rsplit("-", 1)[1]))
    last = next(attempts[-1].rglob("dev-last.json"), None) if attempts else None
    result = json.loads(last.read_text(encoding="utf-8")) if last else {"ok": True}
    if result["ok"]:
        return []
    found = [result["first_diagnostic"]]
    log = last.with_name(result["log"].replace("\\", "/").rsplit("/", 1)[1])
    if log.is_file():
        found += [line.strip() for line in log.read_text(encoding="utf-8", errors="replace").splitlines()
                  if _DIAGNOSTIC.match(line)]
    return [line[:400] for line in dict.fromkeys(found)][:MAX_DIAGNOSTICS]


def failure_body(preset: str, result: str, found: list[str], sha: str, run: str) -> str:
    first = "\n".join(found) or "(no diagnostic from dev.cmd: read the run)"
    return (f"`dev.cmd check --preset {preset}` ended as `{result}` in the last nightly run on `main`: [run]({run}), commit "
            f"`{sha[:12]}`.\n\nFirst diagnostics:\n\n````text\n{first}\n````\n\n"
            f"`tools/nightly_record.py` rewrites this text after each failing night and closes the issue when the preset "
            f"passes. Put notes in comments.\n")


def file_issues(results: dict[str, str], logs: str, sha: str, run: str, gh=gh) -> None:
    # The REST list, not `gh issue list`: that one searches, and search lags a just-created issue.
    issues = json.loads(gh("api", "repos/{owner}/{repo}/issues?state=open&creator=github-actions%5Bbot%5D&per_page=100"))
    number = {i["title"]: str(i["number"]) for i in issues}
    for preset, result in results.items():
        title = FAILING + preset
        if result == "success":
            if title in number:
                gh("issue", "close", number[title], "--comment", f"Passes again: [run]({run}), commit `{sha[:12]}`.")
                print(f"closed #{number[title]} ({preset} passes)")
            continue
        with tempfile.TemporaryDirectory() as d:
            body = os.path.join(d, "body.md")
            Path(body).write_text(failure_body(preset, result, diagnostics(logs, preset), sha, run), encoding="utf-8")
            if title in number:
                gh("issue", "edit", number[title], "--body-file", body)
                print(f"updated #{number[title]} ({preset}: {result})")
            else:
                print(f"opened {gh('issue', 'create', '--title', title, '--label', LABELS, '--body-file', body).strip()}")


def main(argv: list[str]) -> int:
    if argv == ["selftest"]:
        return selftest()
    need = {"update": ("--body-file", "--results", "--sha", "--date", "--run"),
            "issues": ("--results", "--logs", "--sha", "--run")}.get(argv[0] if argv else "")
    opts = dict(zip(argv[1::2], argv[2::2]))
    if not need or any(k not in opts for k in need):
        print(__doc__)
        return 2
    results = dict(item.split("=", 1) for item in opts["--results"].split(",") if item)
    if argv[0] == "issues":
        file_issues(results, opts["--logs"], opts["--sha"], opts["--run"])
        return 0
    with open(opts["--body-file"], encoding="utf-8") as f:
        body = f.read()
    sys.stdout.write(update(body, results, opts["--sha"], opts["--date"], opts["--run"]))
    return 0


# ------------------------------------------------------------------------------------------------- self-test

class _Tests(unittest.TestCase):
    def test_first_success_creates_the_table(self):
        body = update("", {"analyze": "success"}, "0123456789abcdef", "2026-11-22", "https://x/runs/1")
        self.assertTrue(body.startswith(HEADER))
        self.assertEqual(parse(body)["analyze"], {"date": "2026-11-22", "sha": "`0123456789ab`",
                                                  "run": "[run](https://x/runs/1)",
                                                  "last": "success 2026-11-22 ([run](https://x/runs/1))"})

    def test_failure_keeps_the_last_passing_row(self):
        body = update("", {"analyze": "success", "asan": "success"}, "aaaaaaaaaaaaaaaa", "2026-11-22", "u1")
        body = update(body, {"analyze": "failure", "asan": "success"}, "bbbbbbbbbbbbbbbb", "2026-11-23", "u2")
        rows = parse(body)
        self.assertEqual((rows["analyze"]["date"], rows["analyze"]["sha"]), ("2026-11-22", "`aaaaaaaaaaaa`"))
        self.assertEqual(rows["analyze"]["last"], "failure 2026-11-23 ([run](u2))")
        self.assertEqual((rows["asan"]["date"], rows["asan"]["sha"]), ("2026-11-23", "`bbbbbbbbbbbb`"))

    def test_never_passed(self):
        rows = parse(update("", {"asan": "cancelled"}, "c" * 16, "2026-11-22", "u"))
        self.assertEqual((rows["asan"]["date"], rows["asan"]["sha"]), ("never", "-"))

    def test_cli(self):
        import contextlib, io
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "body.md")
            open(p, "w", encoding="utf-8").close()
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = main(["update", "--body-file", p, "--results", "analyze=success", "--sha", "f" * 40,
                             "--date", "2026-11-22", "--run", "u"])
            self.assertEqual(code, 0)
            self.assertIn("| `analyze` | 2026-11-22 | `ffffffffffff` |", out.getvalue())
            self.assertEqual(main(["update", "--body-file", p]), 2)
            self.assertEqual(main(["issues", "--results", "analyze=success"]), 2)

    def file(self, results: dict[str, str], open_issues: list[dict], logs: str = "missing") -> list[tuple[str, ...]]:
        """The gh calls that change something, with the body file's text in place of its path."""
        import contextlib, io
        calls = []

        def fake(*args: str) -> str:
            if args[0] == "api":
                return json.dumps(open_issues)
            calls.append(tuple(Path(a).read_text(encoding="utf-8") if a.endswith("body.md") else a for a in args))
            return "https://x/issues/9\n"

        with contextlib.redirect_stdout(io.StringIO()):
            file_issues(results, logs, "0123456789abcdef", "https://x/runs/1", fake)
        return calls

    def test_a_new_failure_opens_one_triage_issue(self):
        (call,) = self.file({"analyze": "failure", "asan": "success"}, [{"number": 41, "title": TITLE}])
        self.assertEqual(call[:6], ("issue", "create", "--title", "Nightly check failing: analyze", "--label", LABELS))
        self.assertIn("[run](https://x/runs/1), commit `0123456789ab`", call[-1])
        self.assertIn("(no diagnostic from dev.cmd", call[-1])

    def test_a_repeated_failure_updates_the_open_issue(self):
        (call,) = self.file({"asan": "cancelled"}, [{"number": 7, "title": FAILING + "asan"}])
        self.assertEqual(call[:4], ("issue", "edit", "7", "--body-file"))
        self.assertIn("ended as `cancelled`", call[-1])

    def test_a_pass_closes_only_its_own_issue(self):
        calls = self.file({"analyze": "success", "asan": "success"}, [{"number": 7, "title": FAILING + "asan"}])
        self.assertEqual([c[:3] for c in calls], [("issue", "close", "7")])

    def test_diagnostics_come_from_the_last_attempt(self):
        with tempfile.TemporaryDirectory() as d:
            for attempt, message in ((2, "old"), (10, "new")):
                folder = Path(d, f"nightly-analyze-5-{attempt}", "build", "logs")
                folder.mkdir(parents=True)
                last = json.dumps({"ok": False, "log": "build\\logs\\dev-1-check.log",
                                   "first_diagnostic": f"error: {message} 1"}, indent=1)
                (folder / "dev-last.json").write_text(last, encoding="utf-8")
                (folder / "dev-1-check.log").write_text(
                    f"[1/2] Building error_text.cpp\nerror: {message} 1\na.cpp(1,2): error: {message} 2\n"
                    f"1/9 Test #1: alamo_x ...***Failed  0.1 sec\n{last}\n", encoding="utf-8")
            self.assertEqual(diagnostics(d, "analyze"),
                             ["error: new 1", "a.cpp(1,2): error: new 2", "1/9 Test #1: alamo_x ...***Failed  0.1 sec"])
            self.assertEqual(diagnostics(d, "asan"), [])


def selftest() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
    return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
