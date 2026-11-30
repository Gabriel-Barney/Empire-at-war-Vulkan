#!/usr/bin/env python3
"""Where a build's time went, from the build tree's .ninja_log (dev.cmd build-report).

  build_report.py report --build DIR [--top N] [--json FILE]
                                     the last ninja run in DIR: wall and CPU time, compile / link / archive split,
                                     the targets and files that cost the most CPU
  build_report.py selftest           this script's own unit tests (CTest alamo_build_report_selftest)

Ninja appends one line per finished step (start ms, end ms, mtime, output, hash) and restarts its clock at every
invocation, so end times only fall where a new run begins: the last run is everything after the last fall. (A run
that ended sooner than the next run's first step merges into it; a no-op build writes nothing.) A step with several
outputs is counted once. The whole build is throughput-bound when the average busy count is near the
machine's thread count, and then CPU seconds, not the slowest chain, set the wall time (docs/DECISIONS.md
"Build speed").
Standard library only.
"""

from __future__ import annotations

import collections
import contextlib
import io
import json
import os
import re
import sys
import tempfile
import unittest
from dataclasses import dataclass


@dataclass(frozen=True)
class Step:
    start_ms: int
    end_ms: int
    output: str

    @property
    def ms(self) -> int:
        return self.end_ms - self.start_ms


class ReportError(Exception):
    pass


def parse_runs(text: str) -> list[list[Step]]:
    """The log's runs, oldest first; each run's steps in finishing order, one per command."""
    lines = text.splitlines()
    if not lines or not lines[0].startswith("# ninja log v"):
        raise ReportError("not a ninja log (no '# ninja log vN' header)")
    runs: list[list[Step]] = []
    cur: list[Step] = []
    seen: set[tuple[int, int]] = set()
    for line in lines[1:]:
        parts = line.split("\t")
        if len(parts) < 4 or not parts[0].isdigit() or not parts[1].isdigit():
            continue
        start, end = int(parts[0]), int(parts[1])
        if cur and end < cur[-1].end_ms:
            runs.append(cur)
            cur, seen = [], set()
        if (start, end) in seen:  # another output of the same command
            continue
        seen.add((start, end))
        cur.append(Step(start, end, parts[3]))
    if cur:
        runs.append(cur)
    return runs


def kind(output: str) -> str:
    ext = os.path.splitext(output)[1].lower()
    if ext == ".obj":
        return "compile"
    if ext in (".exe", ".dll"):
        return "link"
    if ext == ".lib":
        return "archive"
    return "other"


_TARGET = re.compile(r"CMakeFiles/([^/]+)\.dir/")


def target(output: str) -> str:
    m = _TARGET.search(output.replace("\\", "/"))
    return m.group(1) if m else os.path.splitext(os.path.basename(output))[0]


def summarize(run: list[Step], top: int = 15) -> dict:
    wall = max(s.end_ms for s in run) - min(s.start_ms for s in run)
    cpu = sum(s.ms for s in run)
    by_kind: collections.Counter[str] = collections.Counter()
    by_target: collections.Counter[str] = collections.Counter()
    files: collections.Counter[str] = collections.Counter()
    for s in run:
        k = kind(s.output)
        by_kind[k] += s.ms
        if k == "compile":
            by_target[target(s.output)] += s.ms
            files[target(s.output)] += 1
    compiles = sorted((s for s in run if kind(s.output) == "compile"), key=lambda s: -s.ms)
    return {
        "steps": len(run),
        "wall_s": round(wall / 1000, 1),
        "cpu_s": round(cpu / 1000, 1),
        "avg_busy": round(cpu / wall, 1) if wall else 0.0,
        "by_kind_s": {k: round(v / 1000, 1) for k, v in sorted(by_kind.items(), key=lambda kv: -kv[1])},
        "targets": [{"target": t, "compile_s": round(v / 1000, 1), "files": files[t]}
                    for t, v in by_target.most_common(top)],
        "files": [{"output": s.output, "s": round(s.ms / 1000, 1)} for s in compiles[:top]],
    }


def format_report(build: str, runs: int, summary: dict) -> str:
    s = summary
    out = [f"build report: {build} (last of {runs} ninja runs in .ninja_log)",
           f"  steps {s['steps']}, wall {s['wall_s']} s, CPU {s['cpu_s']} s, average busy {s['avg_busy']}",
           "  by kind: " + ", ".join(f"{k} {v} s" for k, v in s["by_kind_s"].items()),
           "  targets by compile CPU:"]
    out += [f"    {t['compile_s']:8.1f} s  {t['files']:4d} files  {t['target']}" for t in s["targets"]]
    out.append("  slowest files:")
    out += [f"    {f['s']:8.1f} s  {f['output']}" for f in s["files"]]
    return "\n".join(out)


def report(build: str, top: int, json_path: str | None) -> int:
    log = os.path.join(build, ".ninja_log")
    if not os.path.isfile(log):
        print(f"build_report: {log} not found (build the tree first)", file=sys.stderr)
        return 1
    with open(log, encoding="utf-8", errors="replace") as f:
        try:
            runs = parse_runs(f.read())
        except ReportError as e:
            print(f"build_report: {log}: {e}", file=sys.stderr)
            return 1
    if not runs:
        print(f"build_report: {log} records no steps", file=sys.stderr)
        return 1
    summary = summarize(runs[-1], top)
    print(format_report(build, len(runs), summary))
    if json_path:
        with open(json_path, "w", encoding="utf-8", newline="\n") as f:
            json.dump({"build": build, **summary}, f, indent=1)
            f.write("\n")
    return 0


def main(argv: list[str]) -> int:
    if not argv or argv[0] in ("-h", "--help", "help"):
        print(__doc__)
        return 0 if argv else 2
    if argv[0] == "selftest":
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
        return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1
    if argv[0] != "report":
        print(f"build_report: unknown command '{argv[0]}' (report, selftest)", file=sys.stderr)
        return 2
    build, top, json_path = None, 15, None
    it = iter(argv[1:])
    for a in it:
        if a == "--build":
            build = next(it, None)
        elif a == "--top":
            value = next(it, "")
            if not value.isdigit() or int(value) < 1:
                print("build_report: --top needs a positive number", file=sys.stderr)
                return 2
            top = int(value)
        elif a == "--json":
            json_path = next(it, None)
        else:
            print(f"build_report: unknown argument '{a}'", file=sys.stderr)
            return 2
    if not build:
        print("build_report: --build DIR is required", file=sys.stderr)
        return 2
    return report(build, top, json_path)


# ------------------------------------------------------------------------------------------------- self-test

_LOG = "\n".join([
    "# ninja log v7",
    # an earlier, interrupted run
    "0\t900\t1\tengine/CMakeFiles/a.dir/x.cpp.obj\th",
    "100\t9500\t1\tengine/CMakeFiles/a.dir/y.cpp.obj\th",
    # the last run: the clock restarts, so the end time falls
    "0\t4000\t2\tengine/CMakeFiles/a.dir/x.cpp.obj\th",
    "0\t6000\t2\tCMakeFiles/game.dir/engine/apps/game/app/main.cpp.obj\th",
    "6000\t6500\t2\tengine/a.lib\th",
    "6500\t8000\t2\tbin/game.exe\th",
    "6500\t8000\t2\tbin/game.pdb\th",  # second output of the same link
    "",
])


class _Tests(unittest.TestCase):
    def test_runs_split_where_the_clock_restarts(self):
        runs = parse_runs(_LOG)
        self.assertEqual([len(r) for r in runs], [2, 4])

    def test_second_output_of_a_command_counted_once(self):
        last = parse_runs(_LOG)[-1]
        self.assertEqual(sum(s.ms for s in last), 4000 + 6000 + 500 + 1500)

    def test_kind_and_target(self):
        self.assertEqual(kind("bin/game.exe"), "link")
        self.assertEqual(kind("engine/a.lib"), "archive")
        self.assertEqual(kind("x/CMakeFiles/a.dir/x.cpp.obj"), "compile")
        self.assertEqual(target("CMakeFiles/game.dir/engine/apps/game/app/main.cpp.obj"), "game")
        self.assertEqual(target("engine\\core\\CMakeFiles\\alamo_core.dir\\src\\hash.cpp.obj"), "alamo_core")
        self.assertEqual(target("bin/game.exe"), "game")

    def test_summary(self):
        s = summarize(parse_runs(_LOG)[-1], top=1)
        self.assertEqual(s["steps"], 4)
        self.assertEqual(s["wall_s"], 8.0)
        self.assertEqual(s["cpu_s"], 12.0)
        self.assertEqual(s["avg_busy"], 1.5)
        self.assertEqual(s["by_kind_s"], {"compile": 10.0, "link": 1.5, "archive": 0.5})
        self.assertEqual(s["targets"], [{"target": "game", "compile_s": 6.0, "files": 1}])
        self.assertEqual(s["files"][0]["output"], "CMakeFiles/game.dir/engine/apps/game/app/main.cpp.obj")

    def test_not_a_ninja_log(self):
        with self.assertRaises(ReportError):
            parse_runs("hello\n1\t2\t3\tx.obj\th\n")

    def test_report_and_json(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, ".ninja_log"), "w", encoding="utf-8") as f:
                f.write(_LOG)
            out, js = io.StringIO(), os.path.join(d, "r.json")
            with contextlib.redirect_stdout(out):
                self.assertEqual(main(["report", "--build", d, "--top", "2", "--json", js]), 0)
            self.assertIn("wall 8.0 s, CPU 12.0 s, average busy 1.5", out.getvalue())
            with open(js, encoding="utf-8") as f:
                self.assertEqual(json.load(f)["cpu_s"], 12.0)

    def test_missing_log_and_bad_arguments(self):
        err = io.StringIO()
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stderr(err):
            self.assertEqual(main(["report", "--build", d]), 1)
            self.assertEqual(main(["report"]), 2)
            self.assertEqual(main(["report", "--build", d, "--top", "0"]), 2)
            self.assertEqual(main(["frobnicate"]), 2)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
