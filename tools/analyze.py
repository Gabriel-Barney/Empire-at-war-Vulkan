#!/usr/bin/env python3
"""clang-tidy and large stack frames against a checked-in baseline (dev.cmd check --preset analyze).

  analyze.py check --build DIR [PATH...]    fail on a finding the baseline does not have; list fixed ones
  analyze.py write-baseline --build DIR     rewrite tests/analyze_baseline.txt from DIR's findings
  analyze.py selftest                       this script's own unit tests (CTest alamo_analyze_selftest)

DIR is a finished build of the analyze preset: clang-tidy reads its compile_commands.json and generated headers, and the
compiler wrote each function's stack frame size to <object>.su (ALAMO_STACK_USAGE in CMakeLists.txt). The checks are the ones
.clang-tidy lists. PATH limits clang-tidy to the sources whose path contains it.

Only this repository's own sources are read; vendored and generated ones are not. A finding is keyed by check, path and
message, not by line, so unrelated edits do not churn the baseline. A frame over 16 KB is a finding in engine and tool
code but not in test sources (a path with a tests/ folder), which build whole sessions and battles as locals (#1834).
Standard library only.
"""

from __future__ import annotations

import collections
import concurrent.futures
import ctypes
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASELINE = os.path.join(ROOT, "tests", "analyze_baseline.txt")
FRAME_LIMIT = 16 * 1024

Key = tuple[str, str, str]  # (check, repository-relative path, message or function)


class AnalyzeError(Exception):
    pass


def own_source(path: str, root: str = ROOT) -> str | None:
    """The repository-relative path of a project source or header; None for vendored, generated and system files."""
    full = os.path.abspath(path)
    if not os.path.normcase(full).startswith(os.path.normcase(os.path.abspath(root)) + os.sep):
        return None
    rel = os.path.relpath(full, root).replace("\\", "/")
    return rel if rel.split("/")[0] in ("engine", "tools") else None


def sources(build_dir: str, root: str = ROOT) -> list[str]:
    """The project sources of compile_commands.json, each once although several targets may compile it."""
    with open(os.path.join(build_dir, "compile_commands.json"), encoding="utf-8") as f:
        files = {os.path.abspath(os.path.join(c["directory"], c["file"])) for c in json.load(f)}
    return sorted(p for p in files if own_source(p, root))


_FINDING = re.compile(r"^(?P<path>.+?):(?P<line>\d+):\d+: (?P<kind>warning|error): (?P<text>.*) \[(?P<check>[\w.,-]+)\]$")


def parse_tidy(text: str, root: str = ROOT) -> list[tuple[Key, str]]:
    """clang-tidy's findings in project files as (key, 'path(line): check: message'). A compile error raises: the file
    was not analysed."""
    out = []
    for m in filter(None, map(_FINDING.match, text.splitlines())):
        check = m["check"].split(",")[0]
        if m["kind"] == "error" and check.startswith("clang-diagnostic"):
            raise AnalyzeError(m.group(0))
        rel = own_source(m["path"], root)
        if rel:
            out.append(((check, rel, m["text"]), f"{rel}({m['line']}): {check}: {m['text']}"))
    return out


def run_tidy(tidy: str, build_dir: str, files: list[str]) -> list[tuple[Key, str]]:
    def one(path: str) -> list[tuple[Key, str]]:
        p = subprocess.run([tidy, "-p", build_dir, "--quiet", path], capture_output=True, text=True, encoding="utf-8",
                           errors="replace", cwd=ROOT)
        found = parse_tidy(p.stdout)
        if p.returncode != 0:
            raise AnalyzeError(f"clang-tidy failed on {path} (exit {p.returncode}):\n{(p.stdout + p.stderr)[-2000:]}")
        return found

    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        # A header's finding appears once per file that includes it: the set keeps one.
        return sorted({f for found in pool.map(one, files) for f in found})


def current_objects(build_dir: str) -> set[str]:
    """The object files build.ninja builds now. A .su file whose object is not among them is a deleted source's."""
    with open(os.path.join(build_dir, "build.ninja"), encoding="utf-8", errors="replace") as f:
        return {os.path.normcase(os.path.normpath(m.group(1).replace("$ ", " ").replace("$:", ":")))
                for m in re.finditer(r"^build ((?:[^:$\n]|\$.)+\.obj):", f.read(), flags=re.M)}


def undecorated(symbol: str) -> str:
    """A function's readable name, from Windows' own demangler. Lambda numbers are dropped, since any edit moves them."""
    name = ctypes.create_string_buffer(4096)
    ctypes.windll.dbghelp.UnDecorateSymbolName(symbol.encode(), name, len(name), 0x1000)  # UNDNAME_NAME_ONLY
    return re.sub(r"<lambda_\d+>", "<lambda>", name.value.decode("utf-8", "replace") or symbol)


def large_frames(build_dir: str, root: str = ROOT) -> tuple[list[tuple[Key, str]], int]:
    """The functions whose frame passes FRAME_LIMIT outside test sources, and the number of .su files read."""
    objects, found, files = current_objects(build_dir), set(), 0
    for dirpath, _, names in os.walk(build_dir):
        for name in (n for n in names if n.endswith(".su")):
            path = os.path.join(dirpath, name)
            if os.path.normcase(os.path.relpath(path, build_dir)[:-len(".su")]) not in objects:
                continue
            files += 1
            with open(path, encoding="utf-8", errors="replace") as f:
                for line in f:
                    where, size, _ = line.rstrip("\n").rsplit("\t", 2)
                    if int(size) <= FRAME_LIMIT:
                        continue
                    source, lineno, function = re.match(r"(.+?):(\d+):(.*)$", where).groups()
                    rel = own_source(os.path.join(root, source), root)
                    # A generated source is named relative to the build tree, so it is not in the repository.
                    if rel and os.path.isfile(os.path.join(root, rel)) and "tests" not in rel.split("/")[:-1]:
                        function = undecorated(function)
                        found.add((("stack-frame", rel, function),
                                   f"{rel}({lineno}): stack-frame: {function} uses {size} bytes of stack"))
    return sorted(found), files


def load_baseline(path: str = BASELINE) -> collections.Counter:
    with open(path, encoding="utf-8") as f:
        return collections.Counter(tuple(line.rstrip("\n").split("\t")) for line in f
                                   if line.strip() and not line.startswith("#"))


def write_baseline(found: collections.Counter, path: str = BASELINE) -> None:
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# clang-tidy findings and large stack frames accepted on purpose by dev.cmd check --preset analyze, one per line:\n"
                "# check, path, message or function (tab-separated). A real bug is fixed or filed, not listed. Regenerate it with\n"
                "# python -I tools/analyze.py write-baseline --build build-analyze\n")
        f.writelines("\t".join(key) + "\n" for key in sorted(found.elements()))


def main(argv: list[str]) -> int:
    if argv == ["selftest"]:
        return selftest()
    if len(argv) < 3 or argv[0] not in ("check", "write-baseline") or argv[1] != "--build" or (
            argv[0] == "write-baseline" and len(argv) > 3):  # a baseline of some sources would drop the others' entries
        print(__doc__)
        return 2
    build_dir, only = os.path.abspath(argv[2]), argv[3:]
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import dev
    files = [f for f in sources(build_dir) if not only or any(o in f.replace("\\", "/") for o in only)]
    frames, su_files = large_frames(build_dir)
    if not files or su_files == 0:  # a pass here would be vacuous
        print(f"error: nothing to analyse in {build_dir}: was it built with the analyze preset?")
        return 1
    try:
        findings = frames + run_tidy(os.path.join(dev.LLVM, "bin", "clang-tidy.exe"), build_dir, files)
    except AnalyzeError as e:
        print(f"error: {e}")
        return 1
    found = collections.Counter(key for key, _ in findings)
    if argv[0] == "write-baseline":
        write_baseline(found)
        print(f"analyze: wrote {len(findings)} findings to {os.path.relpath(BASELINE, ROOT)}")
        return 0
    baseline = load_baseline()
    new, gone = found - baseline, collections.Counter() if only else baseline - found
    print(f"analyze: {len(files)} sources, {su_files} stack-usage files, {len(findings)} findings, "
          f"{new.total()} not in the baseline, {gone.total()} fixed")
    for key in sorted(gone.elements()):
        print(f"  fixed (remove from tests/analyze_baseline.txt): {' '.join(key)}")
    for key, text in findings:
        if key in new:
            print(f"error: new finding: {text}")
    return 1 if new else 0


# ------------------------------------------------------------------------------------------------- self-test


class _Tests(unittest.TestCase):
    def test_findings_of_project_files_only(self):
        with tempfile.TemporaryDirectory() as root:
            p = os.path.join(root, "engine", "x", "a.cpp")
            text = (f"{p}:12:5: warning: 'v' used after it was moved [bugprone-use-after-move]\n"
                    f"{p}:11:5: note: move occurred here\n"
                    f"{root}\\toolchain\\sdk\\h.h:1:1: warning: null [clang-analyzer-core.NullDereference]\n"
                    f"{root}\\build-analyze\\gen.hpp:1:1: warning: null [clang-analyzer-core.NullDereference]\n")
            self.assertEqual(parse_tidy(text, root),
                             [(("bugprone-use-after-move", "engine/x/a.cpp", "'v' used after it was moved"),
                               "engine/x/a.cpp(12): bugprone-use-after-move: 'v' used after it was moved")])

    def test_a_file_that_does_not_compile_is_an_error(self):
        with self.assertRaises(AnalyzeError):
            parse_tidy(f"{ROOT}\\engine\\a.cpp:1:1: error: unknown type name 'x' [clang-diagnostic-error]\n")

    def test_sources_are_listed_once_without_vendored_ones(self):
        with tempfile.TemporaryDirectory() as root:
            build = os.path.join(root, "build-analyze")
            os.makedirs(build)
            files = [os.path.join(root, *p.split("/")) for p in
                     ("engine/b.cpp", "engine/a.cpp", "engine/a.cpp", "toolchain/v.cpp", "build-analyze/lua/lvm.c")]
            with open(os.path.join(build, "compile_commands.json"), "w", encoding="utf-8") as f:
                json.dump([{"directory": build, "file": p} for p in files], f)
            self.assertEqual(sources(build, root), [files[1], files[0]])

    def test_large_frames_skip_tests_generated_and_deleted_sources(self):
        with tempfile.TemporaryDirectory() as root:
            build = os.path.join(root, "build-analyze")
            os.makedirs(os.path.join(build, "obj"))
            with open(os.path.join(build, "build.ninja"), "w", encoding="utf-8") as f:
                f.write("build obj\\a.cpp.obj: CXX E$:\\x\\a.cpp\nbuild obj\\t.cpp.obj: CXX E$:\\x\\t.cpp\n"
                        "build obj\\lua.cpp.obj: CXX engine\\lua_src\\lua.cpp\n")
            for name, source, size in (("a", "engine/src/a.cpp", 20000), ("t", "engine/tests/t.cpp", 20000),
                                       ("gone", "engine/src/gone.cpp", 20000), ("lua", "engine/lua_src/lua.cpp", 20000)):
                if name != "lua":
                    os.makedirs(os.path.dirname(os.path.join(root, source)), exist_ok=True)
                    open(os.path.join(root, source), "w").close()
                with open(os.path.join(build, "obj", name + ".cpp.obj.su"), "w", encoding="utf-8") as f:
                    f.write(f"{source}:7:?f@x@@YAXH@Z\t{size}\tstatic\n{source}:9:g\t{FRAME_LIMIT}\tstatic\n")
            found, files = large_frames(build, root)
            self.assertEqual(files, 3)
            self.assertEqual([key for key, _ in found], [("stack-frame", "engine/src/a.cpp", "x::f")])

    def test_baseline_round_trip(self):
        found = collections.Counter({("bugprone-x", "p.cpp", "message, with 'quotes'"): 2, ("stack-frame", "q.cpp", "g"): 1})
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "baseline.txt")
            write_baseline(found, path)
            self.assertEqual(load_baseline(path), found)

    def test_checked_in_baseline_parses(self):
        self.assertTrue(all(len(key) == 3 for key in load_baseline()))


def selftest() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
    return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
