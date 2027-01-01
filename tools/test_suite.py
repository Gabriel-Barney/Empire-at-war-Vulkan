#!/usr/bin/env python3
"""Run one test suite (or all) and report passed / failed / skipped counts by suite, with the reason for every skip.

  python -I tools/test_suite.py [--suite synthetic|retail|vulkan|traces|validation|all] [--build <dir>] [--fast]
                                [--no-retry] [--ctest-source-lints] [--require <suite>,...] [--archive <dir>]
                                [--shard i/T [--pin-shard0 a,b] [--plan-targets]] [-- <extra ctest args>]
  python -I tools/test_suite.py --merge-shards <dir> --expected-shards T [--exclude-file <path>]
                                [--required-file <path>] [--summary-out <path>]
  python -I tools/test_suite.py --write-required [--build <dir>]   regenerate tests/required_synthetic.txt
  python -I tools/test_suite.py --selftest

dev.cmd suite <name> [...] calls this. Suites are CTest labels (cmake/AlamoTestSuites.cmake, docs/DEVELOPMENT.md "Test suites").

What makes a run fail (exit 1):
  - a failed test (after the one retry below);
  - --suite retail / vulkan / traces / validation: a missing prerequisite or a skipped part. The suite named on the
    command line is required (ALAMO_TEST_REQUIRE, read by alamo_test_gate), so it cannot pass by skipping. --require adds others,
    e.g. --suite all --require retail on a machine that must have the game installed;
  - --suite synthetic or all without a test filter: an entry listed in tests/required_synthetic.txt that this build
    tree does not have (a module left out of ALAMO_ENGINE_MODULES, python missing for the lints, a renamed test);
  - no tests selected.

Retry: a failed test is run once more on its own unless it is a determinism check (label "determinism", or a name that
says so: worker-count entries _w<N>, goldens, CRC, replay, selfcheck, parity harness) or in the validation suite, where a
hazard may be reported only now and then: rerunning those proves nothing.
A test that passes on the retry counts as passed but is listed as flaky in the report, and its first failing output
is appended to <build>/test-results/flaky.jsonl, so the evidence of the first failure is kept.

Quarantine: tests/quarantine.txt lists known flaky, non-critical tests with a tracking issue, an owner and an expiry
date. A listed test that still fails after the retry is reported as quarantined and does not fail the run until the
entry expires; then it fails again, and the run says which entry expired. A test that is never retried cannot be
listed, and a malformed list fails the run.

Evidence: the engine logs and crash reports of a failed attempt are kept in <results>/evidence/<entry>/first and /retry,
and the console, the report and flaky.jsonl name the folder. Of a passed or skipped attempt only crash reports stay. The
report lists the run's crashes by fault, which never changes its result.

Outputs: <build>/test-results/<suite>.xml (CTest JUnit), <build>/test-results/report-<suite>.md (the report printed at
the end), flaky.jsonl, evidence. Standard library only.
"""

from __future__ import annotations

from collections.abc import Callable, Collection, Iterable, Iterator
import contextlib
import dataclasses
import datetime
import json
import os
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SUITES = ("synthetic", "retail", "vulkan", "traces", "validation")
REQUIRED_FILE = os.path.join(ROOT, "tests", "required_synthetic.txt")
CTEST_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)
DETERMINISM = re.compile(r"(_w\d+|_wmax|_k\d+_w\d+)$|golden|_crc|crc_|replay|selfcheck|determinism|^parity_harness", re.I)
FILTER_ARGS = {"-R", "--tests-regex", "-E", "--exclude-regex", "-L", "--label-regex", "-LE", "--label-exclude", "-I",
               "--tests-information", "-U", "--union", "--rerun-failed"}
# Tests pinned to shard 0 (primary) when sharding the synthetic suite so helper shards 1..T-1 never need to link
# alamo_game.exe, Play.exe, or run directory-scanning corpus checks against build/bin.
DEFAULT_SHARD0_PINS: tuple[str, ...] = (
    "alamo_modcorpus_tests",
    "alamo_cpu_check_tests",
    "alamo_game_list_flags",
    "alamo_game_list_video_options",
    "alamo_game_bench_scenario_headless",
)


def parse_shard_spec(spec: str) -> tuple[int, int]:
    """Parse '<index>/<total>' into (index, total), validating 0 <= index < total and total >= 1."""
    m = re.fullmatch(r"(\d+)/(\d+)", (spec or "").strip())
    if not m:
        raise ValueError(f"invalid shard spec {spec!r}: expected '<index>/<total>' (e.g. '0/3')")
    idx, total = int(m.group(1)), int(m.group(2))
    if total < 1 or not (0 <= idx < total):
        raise ValueError(f"shard spec {spec!r} out of range (need 0 <= index < total and total >= 1)")
    return idx, total


def ctest_exe() -> str:
    exe = shutil.which("ctest")
    if not exe:
        raise SystemExit("test_suite.py: ctest not found on PATH (run through dev.cmd)")
    return exe


def show_test_metadata(build: str, filters: list[str]) -> dict[str, dict]:
    """name -> {labels, cost, fixtures_setup, fixtures_required, fixtures_cleanup, depends, command}."""
    p = subprocess.run([ctest_exe(), "--test-dir", build, "--show-only=json-v1", *filters], capture_output=True,
                       text=True, errors="replace", creationflags=CTEST_FLAGS)
    try:
        tests = json.loads(p.stdout).get("tests", [])
    except ValueError:
        raise SystemExit(f"test_suite.py: ctest --show-only failed:\n{p.stdout}\n{p.stderr}")
    out: dict[str, dict] = {}
    for t in tests:
        props = {x.get("name"): x.get("value") for x in t.get("properties", []) if x.get("name")}
        raw_cost = props.get("COST")
        try:
            cost = float(raw_cost) if raw_cost is not None else 1.0
            if cost <= 0.0:
                cost = 1.0
        except (TypeError, ValueError):
            cost = 1.0
        out[t["name"]] = {
            "labels": list(props.get("LABELS") or []),
            "cost": cost,
            "fixtures_setup": list(props.get("FIXTURES_SETUP") or []),
            "fixtures_required": list(props.get("FIXTURES_REQUIRED") or []),
            "fixtures_cleanup": list(props.get("FIXTURES_CLEANUP") or []),
            "depends": list(props.get("DEPENDS") or []),
            "command": list(t.get("command") or []),
        }
    return out


def show_tests(build: str, filters: list[str]) -> dict[str, list[str]]:
    """name -> labels of the tests the filters select."""
    return {name: info["labels"] for name, info in show_test_metadata(build, filters).items()}


def contract_fixture_groups(
    metadata: dict[str, dict],
    pin_shard0: set[str] | frozenset[str] = frozenset(),
) -> list[dict]:
    """Contract FIXTURES_SETUP / FIXTURES_REQUIRED / FIXTURES_CLEANUP / DEPENDS connected components into atomic
    groups: [{tests: sorted list[str], weight: float, pinned: bool, key: str}]."""
    names = sorted(metadata)
    parent = {n: n for n in names}

    def find(x: str) -> str:
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    def union(a: str, b: str) -> None:
        ra, rb = find(a), find(b)
        if ra != rb:
            if ra < rb:
                parent[rb] = ra
            else:
                parent[ra] = rb

    by_fixture: dict[str, list[str]] = {}
    for n in names:
        info = metadata[n]
        for key in ("fixtures_setup", "fixtures_required", "fixtures_cleanup"):
            for fx in info.get(key) or ():
                by_fixture.setdefault(fx, []).append(n)
        for dep in info.get("depends") or ():
            if dep in parent:
                union(n, dep)
    for members in by_fixture.values():
        first = members[0]
        for other in members[1:]:
            union(first, other)

    comps: dict[str, list[str]] = {}
    for n in names:
        comps.setdefault(find(n), []).append(n)

    groups: list[dict] = []
    for members in comps.values():
        members.sort()
        weight = sum(float(metadata[n].get("cost", 1.0) or 1.0) for n in members)
        groups.append({
            "tests": members,
            "weight": weight,
            "pinned": any(n in pin_shard0 for n in members),
            "key": members[0],
        })
    return groups


def plan_shards(
    metadata: dict[str, dict],
    total_shards: int,
    pin_shard0: tuple[str, ...] | set[str] | frozenset[str] = DEFAULT_SHARD0_PINS,
) -> tuple[list[list[str]], list[float]]:
    """Deterministic fixture-preserving LPT partition across `total_shards` shards.
    Returns (shards, weights) where shards[i] is the sorted list of test names on shard i."""
    if total_shards < 1:
        raise ValueError(f"total_shards must be >= 1, got {total_shards}")
    pin_set = frozenset(pin_shard0)
    groups = contract_fixture_groups(metadata, pin_set)
    shards: list[list[str]] = [[] for _ in range(total_shards)]
    weights: list[float] = [0.0] * total_shards

    pinned = sorted((g for g in groups if g["pinned"]), key=lambda g: g["key"])
    for g in pinned:
        shards[0].extend(g["tests"])
        weights[0] += g["weight"]

    unpinned = sorted((g for g in groups if not g["pinned"]), key=lambda g: (-g["weight"], g["key"]))
    for g in unpinned:
        best = min(range(total_shards), key=lambda i: (weights[i], i))
        shards[best].extend(g["tests"])
        weights[best] += g["weight"]

    for s in shards:
        s.sort()
    return shards, weights


_ADD_TEST_RE = re.compile(r"^add_test\((.+)\)\s*$", re.M)
_CMAKE_TOKEN_RE = re.compile(r'"([^"]*)"|([^\s"]+)')


def parse_ctest_testfile_commands(build: str) -> dict[str, list[str]]:
    """Parse add_test(...) commands from all CTestTestfile.cmake files under `build`.
    CTest --show-only=json-v1 omits `command` for targets not yet built; CTestTestfile.cmake always has them."""
    commands: dict[str, list[str]] = {}
    for root, _, files in os.walk(build):
        if "CTestTestfile.cmake" not in files:
            continue
        path = os.path.join(root, "CTestTestfile.cmake")
        try:
            text = open(path, encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        for m in _ADD_TEST_RE.finditer(text):
            toks = [a or b for a, b in _CMAKE_TOKEN_RE.findall(m.group(1))]
            if toks:
                commands[toks[0]] = toks[1:]
    return commands


def extract_bin_exe_targets(
    build: str,
    test_names: list[str],
    *,
    test_commands: dict[str, list[str]] | None = None,
    metadata: dict[str, dict] | None = None,
) -> list[str]:
    """Return sorted unique build-relative `bin/<name>.exe` paths referenced by `test_names`."""
    if test_commands is None:
        test_commands = parse_ctest_testfile_commands(build)
    build_norm = os.path.abspath(build).replace("\\", "/").rstrip("/")
    bin_prefix_re = re.compile(
        r"(?:" + re.escape(build_norm + "/bin/") + r"|(?:^|[=])bin/)([^/\"\s]+\.exe)(?=$|[\"\s;])",
        re.IGNORECASE,
    )
    seen_lower: dict[str, str] = {}
    for name in test_names:
        tokens = list(test_commands.get(name) or ())
        if not tokens and metadata and name in metadata:
            tokens = list(metadata[name].get("command") or ())
        for tok in tokens:
            norm = tok.replace("\\", "/")
            for m in bin_prefix_re.finditer(norm):
                exe = m.group(1)
                key = exe.lower()
                if key not in seen_lower:
                    seen_lower[key] = f"bin/{exe}"
    return sorted(seen_lower.values(), key=str.lower)


def read_test_list(path: str) -> dict[str, bool] | None:
    """name -> slow, from a newline-delimited test list file; None when the file cannot be read."""
    out: dict[str, bool] = {}
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                parts = line.split("#", 1)[0].split()
                if parts:
                    out[parts[0]] = "slow" in parts[1:]
    except OSError:
        return None
    return out


def merge_shards(
    shards_dir: str,
    expected_shards: int,
    *,
    exclude_file: str | None = None,
    required_file: str = REQUIRED_FILE,
    fast: bool = False,
    summary_out: str | None = None,
) -> tuple[int, str]:
    """Fail-closed verification of all `0..expected_shards-1` shard-<i>.json files against `required_file`.
    Returns (exit_code, markdown_report)."""
    errors: list[str] = []
    if expected_shards < 1:
        errors.append(f"--expected-shards must be >= 1, got {expected_shards}")

    required = read_test_list(required_file)
    if not required:
        errors.append(f"required synthetic list is missing or empty: {required_file}")
        required = {}

    excluded: set[str] = set()
    if exclude_file:
        exc_map = read_test_list(exclude_file)
        if exc_map is None:
            errors.append(f"exclude file not found: {exclude_file}")
        else:
            excluded = set(exc_map)

    rows: list[str] = [
        f"### Synthetic CTest Shard Merge ({expected_shards} shard{'s' if expected_shards != 1 else ''})",
        "",
        "| Shard | Passed | Failed | Skipped | Quarantined | Flaky | Status |",
        "| --- | --- | --- | --- | --- | --- | --- |",
    ]
    covered: set[str] = set(excluded)
    tot_p = tot_f = tot_s = tot_q = tot_fl = 0

    for idx in range(max(0, expected_shards)):
        candidates = [
            os.path.join(shards_dir, f"shard-{idx}.json"),
            os.path.join(shards_dir, f"ctest-shard-{idx}", f"shard-{idx}.json"),
        ]
        path = next((p for p in candidates if os.path.isfile(p)), None)
        if path is None:
            errors.append(f"missing shard {idx} result JSON (expected shard-{idx}.json in {shards_dir})")
            rows.append(f"| {idx} | - | - | - | - | - | MISSING |")
            continue
        try:
            with open(path, encoding="utf-8") as f:
                data = json.load(f)
            if not isinstance(data, dict):
                raise ValueError("top-level JSON is not an object")
        except (OSError, ValueError) as exc:
            errors.append(f"shard {idx}: unreadable JSON ({exc})")
            rows.append(f"| {idx} | - | - | - | - | - | CORRUPT |")
            continue

        if data.get("shard") != idx or data.get("total_shards") != expected_shards:
            errors.append(
                f"shard {idx}: metadata mismatch (got shard={data.get('shard')!r}, "
                f"total_shards={data.get('total_shards')!r}, expected {idx}/{expected_shards})"
            )

        fields: dict[str, list[str]] = {}
        bad_schema = False
        for key in ("passed", "failed", "skipped", "quarantined", "flaky"):
            val = data.get(key)
            if not isinstance(val, list) or not all(isinstance(x, str) for x in val):
                errors.append(f"shard {idx}: invalid or missing list field '{key}'")
                bad_schema = True
                fields[key] = []
            else:
                fields[key] = val

        exit_code = data.get("exit_code")
        if exit_code != 0:
            errors.append(f"shard {idx}: non-zero exit_code={exit_code!r}")
        if fields["failed"]:
            errors.append(f"shard {idx}: {len(fields['failed'])} failed test(s): {', '.join(sorted(fields['failed'])[:10])}")
        if fields["skipped"]:
            errors.append(f"shard {idx}: {len(fields['skipped'])} unexpected skipped test(s): {', '.join(sorted(fields['skipped'])[:10])}")

        shard_ok = not bad_schema and exit_code == 0 and not fields["failed"] and not fields["skipped"] \
            and data.get("shard") == idx and data.get("total_shards") == expected_shards
        tot_p += len(fields["passed"])
        tot_f += len(fields["failed"])
        tot_s += len(fields["skipped"])
        tot_q += len(fields["quarantined"])
        tot_fl += len(fields["flaky"])
        covered.update(fields["passed"])
        covered.update(fields["quarantined"])
        rows.append(
            f"| {idx} | {len(fields['passed'])} | {len(fields['failed'])} | {len(fields['skipped'])} "
            f"| {len(fields['quarantined'])} | {len(fields['flaky'])} | {'PASS' if shard_ok else 'FAIL'} |"
        )

    rows.append(f"| **Total** | **{tot_p}** | **{tot_f}** | **{tot_s}** | **{tot_q}** | **{tot_fl}** | |")

    expected_required = {n for n, slow in required.items() if not (fast and slow)}
    missing = sorted(expected_required - covered)
    if missing:
        errors.append(
            f"{len(missing)} required synthetic test(s) missing from shard union + excludes: "
            + ", ".join(missing[:15]) + (" ..." if len(missing) > 15 else "")
        )

    covered_req = len(expected_required) - len(missing)
    rows += [
        "",
        f"Required synthetic coverage: {covered_req}/{len(expected_required)}"
        + (f" (excluded source lints: {len(excluded)})" if excluded else ""),
    ]
    if errors:
        rows += ["", "#### Shard merge errors", *(f"- {e}" for e in errors)]

    text = "\n".join(rows) + "\n"
    if summary_out:
        parent = os.path.dirname(os.path.abspath(summary_out))
        if parent:
            os.makedirs(parent, exist_ok=True)
        with open(summary_out, "a", encoding="utf-8", newline="\n") as f:
            f.write(text)
    return (1 if errors else 0), text


def suite_of(labels: list[str]) -> str:
    """The entry's suite label ("retail+vulkan" for a combined companion); "unlabelled" if it has none."""
    s = [x for x in SUITES if x in labels]
    return "+".join(s) if s else "unlabelled"


def parse_junit(path: str) -> dict[str, dict]:
    """name -> {status: passed|failed|skipped, out: text, skip: ctest skip message}."""
    out = {}
    try:
        root = ET.parse(path).getroot()
    except (OSError, ET.ParseError):
        return out
    for c in root.iter("testcase"):
        st = c.get("status", "")
        skipped = c.find("skipped")
        text = c.findtext("system-out") or ""
        if skipped is not None:
            status = "skipped"
        elif st == "run":
            status = "passed"
        else:
            status = "failed"  # fail, notrun without a skip (executable missing), disabled
        out[c.get("name")] = {"status": status, "out": text,
                              "skip": skipped.get("message", "") if skipped is not None else ""}
    return out


def say(text: str) -> None:
    """Prints text whatever the console's encoding: a path may hold characters it lacks."""
    encoding = sys.stdout.encoding or "utf-8"
    print(text.encode(encoding, "backslashreplace").decode(encoding), flush=True)


def is_link(path: str) -> bool:
    return os.path.islink(path) or os.path.isjunction(path)


def files_below(path: str) -> Iterator[str]:
    """The files in a folder and its subfolders, without following links or junctions."""
    if is_link(path):
        return
    if not os.path.isdir(path):
        yield path
        return
    for name in sorted(os.listdir(path)):
        yield from files_below(os.path.join(path, name))


def remove_tree(path: str) -> None:
    """Removes as much of a folder as it can, never what a link or junction leads to, then raises the first problem."""
    if is_link(path):
        os.unlink(path)
    elif os.path.exists(path):
        problems: list[BaseException] = []
        shutil.rmtree(path, onexc=lambda _function, _path, problem: problems.append(problem))
        if problems:
            raise problems[0]


# The files of one crash, hang or GPU loss: <program>_<time>_<pid>.dmp and .txt, <program>-hang-<time>_<pid> or
# <program>_<time>_<pid>_gpu (engine/apps/crash/src/crash_handler.cpp).
CRASH_FILE = re.compile(r"(?P<program>.+?)(?:_|-hang-)(?P<day>\d{8})-(?P<time>\d{6})_\d+(?:_gpu)?\.(?:dmp|txt|bin)")


@dataclasses.dataclass(frozen=True)
class Crash:
    program: str
    build: str
    place: str
    title: str  # program, place and kind as messages show them
    time: str
    path: str

    @property
    def fault(self) -> tuple[str, str, str]:
        return self.program, self.build, self.place


def read_crash(path: str) -> Crash:
    """A crash from its text report. A dump without a report, or a report cut short, tells only what its name says."""
    name = CRASH_FILE.fullmatch(os.path.basename(path))
    text = ""
    if path.endswith(".txt"):
        with contextlib.suppress(OSError), open(path, "rb") as f:
            text = f.read(16384).decode("utf-8", "replace")  # the fields stand before the mod list and the log
    text = re.split(r"^(?:recent log|last \d+ log lines):", text, maxsplit=1, flags=re.M)[0]

    def field(pattern: str) -> str:
        found = re.search(pattern, text, re.M)
        return found[1].strip() if found else ""

    program, build = name["program"], field(r"^(?:thread: \d+)?build: ([0-9A-Fa-f]{8}-[0-9A-Fa-f]+)\n")
    reason = field(r"^reason: (.+)") or "no readable report"
    address = re.search(r"^address: ([0-9A-Fa-f]+) \((.+)\+(0x[0-9A-Fa-f]+)\)", text, re.M)
    if address:
        place = address[3]
        if address[2] == "?":
            place = f"0x{address[1]} outside any module"
        else:
            program = address[2]
        title = f"{program}+{place} ({field(r'^exception: .+ [(](.+)[)]') or reason})"
    elif reason == "unhandled exception":  # cut short, or the handler could not write the name of the module
        place = f"{reason}, address not recorded"
        title = f"{program}: {place}"
    else:
        stalled, call = field(r"^stalled: (.+) for \d+ s"), field(r"^call: (.+)")
        # The first text outside quotation marks. What stands in them is often a path.
        message = next(filter(None, (part.strip(" :,") for part in field(r"^message: (.+)").split('"')[::2])), "")
        place = (reason + (f" of the {stalled} thread" if stalled else "") + (f" in {call}" if call else "")
                 + (f": {message}" if message else ""))
        title = f"{program}: {place}"
    day, time = name["day"], name["time"]
    return Crash(program, build, place, "".join(c if c.isprintable() else "?" for c in title),
                 f"{day[:4]}-{day[4:6]}-{day[6:]} {time[:2]}:{time[2:4]}:{time[4:]}", path)


def read_crashes(paths: Iterable[str]) -> list[Crash]:
    """The crashes among some files, one for each report and for each dump without one."""
    found = {path: os.path.basename(path) for path in paths if CRASH_FILE.fullmatch(os.path.basename(path))}
    reports = {name for name in found.values() if name.endswith(".txt")}
    return [read_crash(path) for path, name in sorted(found.items())
            if name in reports or name.endswith(".dmp") and name[:-4] + ".txt" not in reports]


def crash_lines(crashes: list[Crash]) -> list[str]:
    """One line for each fault, the newest first, with its newest report. Report text is shown, never acted on."""
    faults: dict[tuple[str, str, str], list[Crash]] = {}
    for crash in sorted(crashes, key=lambda c: (c.time, c.path), reverse=True):
        faults.setdefault(crash.fault, []).append(crash)
    return [f"- {len(same)} x {same[0].title}, build {same[0].build or 'unknown'}, newest {same[0].time}: "
            f"{shown_path(same[0].path)}" for same in faults.values()]


class Evidence:
    """The engine logs and crash reports of failed entries (docs/DEVELOPMENT.md "Evidence of a failed test"), and the crash
    reports of the others.

    An entry's processes write to <build>/test-results/live/<entry> (cmake/AlamoTestSuites.cmake). After each attempt the
    files to keep move to <results>/evidence/<entry>/<attempt>. Nothing here may change a run's result, so every problem is
    printed and the run goes on."""

    def __init__(self, build: str, results_dir: str, say: Callable[[str], None] = say):
        self.live = os.path.join(build, "test-results", "live")
        self.kept = os.path.join(results_dir, "evidence")
        self.folders: dict[str, str] = {}  # failed entry -> where its files are, as messages show it
        self._kept_files: list[str] = []
        self._left: set[str] = set()  # live files of an earlier attempt or run that could not be moved away
        self._unkept: set[str] = set()  # entries with a live file that could not be copied either
        self._say = say

    @contextlib.contextmanager
    def _report_problems(self, what: str) -> Iterator[None]:
        try:
            yield
        except Exception as e:  # any kind: the results of the run matter more than its evidence
            self._say(f"evidence: {what}: {e}")

    def clear(self) -> None:
        """Before a run: removes what an interrupted run left behind."""
        for folder in (self.live, self.kept):
            with self._report_problems(f"could not clear {shown_path(folder)}"):
                remove_tree(folder)
        if os.path.isdir(self.live):
            with self._report_problems(f"could not list {shown_path(self.live)}"):
                self._left.update(files_below(self.live))

    def crash_report(self) -> list[str]:
        """What to print about the run's crashes, if any. Those a test causes on purpose are not among them: it gives the
        crashing process a folder of its own."""
        with self._report_problems("could not read the crash reports"):
            if lines := crash_lines(read_crashes(self._kept_files)):
                return ["## New crash reports (also those of tests that passed; they do not change the result)", *lines]
        return []

    @contextlib.contextmanager
    def attempt(self, name: str, junit: str, entries: Collection[str] | None = None) -> Iterator[None]:
        """Around one CTest run that writes `junit`, of `entries` when it is a retry. Only the entries it reports as
        passed or skipped lose their files, except crash reports."""
        before = file_stamp(junit)
        try:
            yield
        finally:
            with self._report_problems("could not collect the engine logs and crash reports"):
                written = file_stamp(junit) not in (None, before)  # else the file is an earlier run's
                results = parse_junit(junit) if written else {}
                self._collect(name, {n for n, r in results.items() if r["status"] in ("passed", "skipped")}, entries)

    def _collect(self, attempt: str, finished: set[str], entries: Collection[str] | None) -> None:
        if is_link(self.live) or not os.path.isdir(self.live):
            return
        for entry in sorted(os.listdir(self.live)):
            if entries is not None and entry not in entries:
                continue
            folder = os.path.join(self.live, entry)
            with self._report_problems(f"{entry}: could not clear {shown_path(folder)}"):
                self._keep(entry, folder, attempt, failed=entry not in finished)
                if entry not in self._unkept:
                    remove_tree(folder)
        with contextlib.suppress(OSError):
            os.rmdir(self.live)  # when empty

    def _keep(self, entry: str, folder: str, attempt: str, failed: bool) -> None:
        try:
            paths = [path for path in files_below(folder) if path not in self._left
                     and (failed or CRASH_FILE.fullmatch(os.path.basename(path)))]
        except OSError:
            self._unkept.add(entry)
            raise
        for path in paths:
            target = os.path.join(self.kept, entry, attempt, os.path.relpath(path, folder))
            try:
                os.makedirs(os.path.dirname(target), exist_ok=True)
                self._move(path, target)
                self._kept_files.append(target)
                place = os.path.join(self.kept, entry)
            except OSError as e:
                self._left.add(path)
                self._unkept.add(entry)
                self._kept_files.append(path)
                place = folder
                self._say(f"evidence: {entry}: could not keep {shown_path(path)}: {e}")
            if failed:
                self.folders.setdefault(entry, shown_path(place))
        if failed and entry in self.folders:
            self._say(f"evidence: {entry}: {self.folders[entry]}")

    def _move(self, path: str, target: str) -> None:
        try:
            os.replace(path, target)
        except OSError:  # a leftover process has it open, or the results are on another drive
            shutil.copy2(path, target)
            try:
                os.unlink(path)
            except OSError:
                self._left.add(path)
                self._say(f"evidence: {shown_path(path)} is still open in another process; kept what it held so far")


def file_stamp(path: str) -> tuple[int, int] | None:
    try:
        st = os.stat(path)
    except OSError:
        return None
    return st.st_mtime_ns, st.st_size


def skip_reasons(case: dict) -> list[str]:
    """The reasons a skipped entry gives: the gate's SKIP-PREREQ / SKIP-PART lines, else the test's own SKIP lines."""
    lines = case["out"].splitlines()
    r = [re.sub(r"^SKIP-(PREREQ|PART) \S+ ?", "", l).strip() for l in lines if l.startswith(("SKIP-PREREQ", "SKIP-PART"))]
    r = [x for x in r if "exited with the skip code" not in x] or r
    if not r:
        r = [l.strip() for l in lines if re.match(r"^\s*(--\s*)?SKIP\b", l)]
    return r or [case["skip"] or "skipped (no reason printed)"]


def retryable(name: str, labels: list[str]) -> bool:
    return not {"determinism", "validation"} & set(labels) and not DETERMINISM.search(name)


def required_tests() -> dict[str, bool] | None:
    """name -> slow, from tests/required_synthetic.txt; None when the file is missing (the run then fails)."""
    return read_test_list(REQUIRED_FILE)


def write_required(build: str) -> int:
    tests = show_tests(build, ["-L", "^synthetic$"])
    with open(REQUIRED_FILE, "w", encoding="utf-8", newline="\n") as f:
        f.write("# The synthetic CTest entries a full configure must produce (every engine module, python found).\n"
                "# tools/test_suite.py fails a synthetic run that is missing one. Regenerate after adding or renaming a\n"
                "# synthetic test: dev.cmd suite --write-required (then review the diff).\n")
        for name in sorted(tests):
            f.write(name + (" slow" if "slow" in tests[name] else "") + "\n")
    print(f"wrote {len(tests)} entries to {os.path.relpath(REQUIRED_FILE, ROOT)}")
    return 0


def game_resources(args: list[str]) -> list[str]:
    if any(arg.split("=", 1)[0] == "--resource-spec-file" for arg in args):
        return []
    return ["--resource-spec-file", os.path.join(ROOT, "tests", "game-resources.json")]


def merge_label_exclude(filters: list[str], extra_pattern: str) -> list[str]:
    """Merge any -LE / --label-exclude patterns in `filters` with `extra_pattern` into one -LE flag.
    CTest only honors a single -LE argument."""
    out: list[str] = []
    patterns: list[str] = []
    i = 0
    while i < len(filters):
        arg = filters[i]
        if arg in ("-LE", "--label-exclude") and i + 1 < len(filters):
            patterns.append(filters[i + 1])
            i += 2
        elif arg.startswith("--label-exclude="):
            patterns.append(arg.split("=", 1)[1])
            i += 1
        else:
            out.append(arg)
            i += 1
    if extra_pattern:
        patterns.append(extra_pattern)
    unique = list(dict.fromkeys(patterns))
    if len(unique) == 1:
        out += ["-LE", unique[0]]
    elif len(unique) > 1:
        # CMake's cmsys::RegularExpression does not support non-capturing (?:...) groups.
        out += ["-LE", "|".join(f"({p})" for p in unique)]
    return out


def merge_source_lint_results(
    results: dict[str, dict],
    expected: list[str],
    json_path: str,
    lint_rc: int,
    lint_out: str,
) -> dict[str, dict]:
    """Merge `source-lints.json` into `results`, failing closed on missing/corrupt JSON, omitted entries, or exit mismatch."""
    merged = dict(results)
    try:
        with open(json_path, encoding="utf-8") as f:
            data = json.load(f)
        if not isinstance(data, dict):
            raise ValueError("top-level JSON is not an object")
    except (OSError, ValueError) as exc:
        msg = f"source_lints.py did not produce valid results JSON ({exc}; exit {lint_rc})\n{lint_out}"
        for name in expected:
            merged[name] = {"status": "failed", "out": msg, "skip": ""}
        return merged

    for name in expected:
        entry = data.get(name)
        if not isinstance(entry, dict):
            merged[name] = {
                "status": "failed",
                "out": f"source_lints.py omitted expected entry '{name}' (exit {lint_rc})\n{lint_out}",
                "skip": "",
            }
            continue
        raw_status = entry.get("status")
        exit_code = entry.get("exit_code")
        out_text = entry.get("out") if isinstance(entry.get("out"), str) else ""
        if raw_status == "passed" and exit_code == 0:
            merged[name] = {"status": "passed", "out": out_text, "skip": ""}
        else:
            if raw_status == "passed" and exit_code != 0:
                out_text = f"source_lints.py reported status=passed with exit_code={exit_code}\n{out_text}"
            merged[name] = {"status": "failed", "out": out_text, "skip": ""}

    if lint_rc != 0 and all(merged[name]["status"] == "passed" for name in expected):
        msg = f"source_lints.py exited {lint_rc} despite passing JSON entries\n{lint_out}"
        for name in expected:
            merged[name] = {"status": "failed", "out": msg, "skip": ""}
    return merged


def split_label_includes(args: list[str]) -> tuple[list[str], list[str]]:
    """Separate -L/--label-regex patterns from other CTest args so suite + subsystem -L filters intersect."""
    patterns: list[str] = []
    rest: list[str] = []
    i = 0
    while i < len(args):
        a = args[i]
        if a in ("-L", "--label-regex") and i + 1 < len(args):
            patterns.append(args[i + 1])
            i += 2
            continue
        if a.startswith("--label-regex="):
            patterns.append(a.split("=", 1)[1])
            i += 1
            continue
        rest.append(a)
        i += 1
    return patterns, rest


def filter_by_label_regexes(tests: dict[str, list[str]], patterns: list[str]) -> dict[str, list[str]]:
    """Keep tests whose labels match every regex in `patterns` (CTest -L AND intersection)."""
    if not patterns:
        return tests
    compiled = [re.compile(p) for p in patterns]
    return {
        name: lbls
        for name, lbls in tests.items()
        if all(any(rx.search(lbl) for lbl in lbls) for rx in compiled)
    }


def is_fast_skipped_lint(name: str) -> bool:
    """Source-lint selftests and injected-failure fixtures skipped under --fast (dev.cmd check --quick)."""
    return name.endswith("_selftest") or name.startswith("alamo_injected_")


def default_ctest_parallel(suite: str, env: dict[str, str], cpu_count: int | None = None) -> str:
    """Choose a sensible default CTEST_PARALLEL_LEVEL when unset so checkouts without dev.local.cmd never run -j 1."""
    cores = max(1, cpu_count if cpu_count is not None else (os.cpu_count() or 8))
    if suite == "retail":
        if env.get("ALAMO_RETAIL_JOBS"):
            return env["ALAMO_RETAIL_JOBS"]
        if env.get("CTEST_PARALLEL_LEVEL"):
            return env["CTEST_PARALLEL_LEVEL"]
        return str(cores)
    if env.get("CTEST_PARALLEL_LEVEL"):
        return env["CTEST_PARALLEL_LEVEL"]
    return str(max(4, min(12, cores)))


def run_ctest(args: list[str], env: dict) -> int:
    args = [*args, *game_resources(args)]
    print("+ " + " ".join(args), flush=True)
    # Forward the hidden console's output even when invoked directly from a terminal.
    with subprocess.Popen(args, env=env, creationflags=CTEST_FLAGS, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT) as proc:
        for line in proc.stdout:
            sys.stdout.buffer.write(line)
            sys.stdout.buffer.flush()
        return proc.wait()


def main(argv: list[str]) -> int:
    if "--selftest" in argv:
        return selftest()
    extra = argv[argv.index("--") + 1:] if "--" in argv else []
    opts = argv[:argv.index("--")] if "--" in argv else argv

    def opt(name, default=None):
        return opts[opts.index(name) + 1] if name in opts else default

    if "--merge-shards" in opts:
        shards_dir = opt("--merge-shards")
        raw_expected = opt("--expected-shards")
        if not shards_dir or not raw_expected:
            print("test_suite.py: --merge-shards requires <dir> and --expected-shards <T>")
            return 2
        try:
            expected_shards = int(raw_expected)
        except ValueError:
            print(f"test_suite.py: --expected-shards expects an integer, got {raw_expected!r}")
            return 2
        rc, text = merge_shards(
            shards_dir,
            expected_shards,
            exclude_file=opt("--exclude-file"),
            required_file=opt("--required-file", REQUIRED_FILE),
            fast="--fast" in opts,
            summary_out=opt("--summary-out"),
        )
        print(text, end="")
        return rc

    build = os.path.abspath(opt("--build", os.path.join(ROOT, "build")))
    if "--write-required" in opts:
        return write_required(build)
    suite = opt("--suite", "synthetic")
    if suite not in SUITES + ("all",):
        print(f"test_suite.py: unknown suite '{suite}' ({', '.join(SUITES)}, all)")
        return 2
    require = [s for s in (opt("--require", "") or "").split(",") if s]
    if suite != "all" and suite != "synthetic":
        require.append(suite)
    fast = "--fast" in opts

    shard_spec = opt("--shard")
    shard_info: tuple[int, int] | None = None
    if shard_spec is not None:
        try:
            shard_info = parse_shard_spec(shard_spec)
        except ValueError as e:
            print(f"test_suite.py: {e}")
            return 2
    pin_arg = opt("--pin-shard0")
    pin_shard0 = tuple(p.strip() for p in pin_arg.split(",") if p.strip()) if pin_arg is not None else DEFAULT_SHARD0_PINS
    plan_targets_only = "--plan-targets" in opts

    # Excluding by label (dev.cmd check --preset asan: -LE ^no_asan$) is not a selection: the required-entry check still
    # runs, without the entries the label excludes.
    label_excludes = []
    for i, a in enumerate(extra):
        if a in ("-LE", "--label-exclude") and i + 1 < len(extra):
            label_excludes.append(extra[i + 1])
        elif a.startswith("--label-exclude="):
            label_excludes.append(a.split("=", 1)[1])
    filtered = any(
        a.split("=", 1)[0] in FILTER_ARGS and a.split("=", 1)[0] not in ("-LE", "--label-exclude")
        for a in extra
    )

    extra_label_includes, extra_no_l = split_label_includes(extra)
    if suite != "all" and extra_label_includes:
        # CTest honors only the last -L flag; intersect the suite's entries with the caller's -L regexes so
        # `dev.cmd suite retail -- -L render` selects only tests in both `retail` and `render`.
        base_filters = ["-L", f"^{suite}$"] + (["-LE", "^slow$"] if fast else []) + extra_no_l
        base_meta = show_test_metadata(build, base_filters)
        base_selected = {n: info["labels"] for n, info in base_meta.items()}
        selected = filter_by_label_regexes(base_selected, extra_label_includes)
        selected_meta = {n: base_meta[n] for n in selected}
        if not selected:
            joined = " ".join(base_filters + [x for p in extra_label_includes for x in ("-L", p)])
            print(f"test_suite.py: no tests selected ({joined}): configure and build first")
            return 1
        name_regex = "^(" + "|".join(re.escape(n) for n in sorted(selected)) + ")$"
        filters = base_filters + ["-R", name_regex]
    else:
        filters = ([] if suite == "all" else ["-L", f"^{suite}$"]) + (["-LE", "^slow$"] if fast else []) + extra
        if shard_info is not None and suite == "synthetic" and "--ctest-source-lints" not in opts:
            filters = merge_label_exclude(filters, "^source_lint$")
        selected_meta = show_test_metadata(build, filters)
        selected = {n: info["labels"] for n, info in selected_meta.items()}
        if not selected:
            print(f"test_suite.py: no tests selected ({' '.join(filters) or 'no filter'}): configure and build first")
            return 1

    shard_assigned: list[str] | None = None
    if shard_info is not None:
        shard_idx, total_shards = shard_info
        shards, weights = plan_shards(selected_meta, total_shards, pin_shard0=pin_shard0)
        shard_assigned = shards[shard_idx]
        if plan_targets_only:
            for target in extract_bin_exe_targets(build, shard_assigned, metadata=selected_meta):
                print(target)
            return 0
        print(
            f"test_suite.py: shard {shard_idx}/{total_shards} assigned {len(shard_assigned)}/{len(selected)} tests "
            f"(estimated cost {weights[shard_idx]:.1f} / total {sum(weights):.1f})",
            flush=True,
        )
        selected = {n: selected[n] for n in shard_assigned}
        if not shard_assigned:
            print(f"test_suite.py: warning: shard {shard_idx}/{total_shards} has 0 assigned tests", flush=True)
        else:
            shard_regex = "^(" + "|".join(re.escape(n) for n in shard_assigned) + ")$"
            filters = [*filters, "-R", shard_regex]
    elif plan_targets_only:
        for target in extract_bin_exe_targets(build, sorted(selected), metadata=selected_meta):
            print(target)
        return 0

    try:  # checked before the run, so a bad list fails at once
        quarantine = load_quarantine()
        if quarantine:
            check_quarantine(quarantine, show_tests(build, []))
    except QuarantineError as e:
        print(f"test_suite.py: error: {e}")
        return 1

    latest_dir = os.path.join(build, "test-results")
    # With --archive (dev.cmd: <build>\test-results\runs\<run>) this run writes its JUnit and report there, then
    # copies them up as the latest, so concurrent runs on one tree never read each other's files.
    results_dir = opt("--archive") or latest_dir
    os.makedirs(results_dir, exist_ok=True)
    evidence = Evidence(build, results_dir)
    evidence.clear()
    run_tag = f"shard-{shard_info[0]}" if shard_info is not None else suite
    junit = os.path.join(results_dir, f"{run_tag}.xml")
    env = dict(os.environ)
    env["CTEST_PARALLEL_LEVEL"] = default_ctest_parallel(suite, env)
    if require:
        env["ALAMO_TEST_REQUIRE"] = ",".join(sorted(set(require)))
    elif "ALAMO_TEST_REQUIRE" in env and suite == "synthetic":
        del env["ALAMO_TEST_REQUIRE"]

    use_source_lints = (
        shard_info is None and suite in ("synthetic", "all") and not filtered and "--ctest-source-lints" not in opts
    )
    fast_skipped_lints = {
        n for n, lbls in selected.items()
        if "source_lint" in lbls and fast and is_fast_skipped_lint(n)
    } if use_source_lints else set()
    selected_lints = sorted(
        n for n, lbls in selected.items()
        if "source_lint" in lbls and n not in fast_skipped_lints
    ) if use_source_lints else []
    ctest_has_tests = bool(selected) and (any("source_lint" not in lbls for lbls in selected.values()) if use_source_lints else True)

    lint_proc = None
    lint_log_file = None
    lint_json = os.path.join(results_dir, "source-lints.json")
    lint_log = os.path.join(results_dir, "source-lints.log")
    if selected_lints:
        if os.path.isfile(lint_json):
            os.remove(lint_json)
        lint_jobs = max(2, min(6, (os.cpu_count() or 4) // 2))
        lint_cmd = [
            sys.executable, "-B", "-I",
            os.path.join(ROOT, "tools", "source_lints.py"),
            "--root", ROOT,
            "--json", lint_json,
            "--jobs", str(lint_jobs),
            "--only", *selected_lints,
        ]
        lint_log_file = open(lint_log, "w", encoding="utf-8")
        try:
            lint_proc = subprocess.Popen(
                lint_cmd,
                env=env,
                creationflags=CTEST_FLAGS,
                stdout=lint_log_file,
                stderr=subprocess.STDOUT,
            )
        except BaseException:
            lint_log_file.close()
            raise

    rc = 0
    results: dict[str, dict] = {}
    try:
        if ctest_has_tests:
            ctest_filters = merge_label_exclude(filters, "^source_lint$") if (selected_lints or (use_source_lints and fast)) else filters
            with evidence.attempt("first", junit):
                rc = run_ctest([ctest_exe(), "--test-dir", build, "--output-on-failure", "--no-tests=error",
                                "--output-junit", junit, *ctest_filters], env)
            results = parse_junit(junit)
    finally:
        if lint_proc is not None:
            lint_rc = lint_proc.wait()
            if lint_log_file is not None:
                lint_log_file.close()
            try:
                with open(lint_log, encoding="utf-8", errors="replace") as f:
                    lint_out = f.read()
            except OSError:
                lint_out = ""
            print(f"\n+ source_lints.py ({len(selected_lints)} entries)", flush=True)
            if lint_out.strip():
                print(lint_out.rstrip(), flush=True)
            results = merge_source_lint_results(results, selected_lints, lint_json, lint_rc, lint_out)

    selected_lints_set = set(selected_lints)
    if (ctest_has_tests and not any(n not in selected_lints_set for n in results)) or (not ctest_has_tests and not results and shard_info is None):
        print(f"test_suite.py: ctest wrote no results (exit {rc})")
        for line in evidence.crash_report():
            say(line)
        if shard_info is not None:
            _write_shard_json(results_dir, latest_dir, shard_info, suite, results, [], exit_code=1, copy_latest=True)
        return 1

    if shard_assigned is not None:
        for n in shard_assigned:
            if n not in results:
                results[n] = {"status": "failed", "out": "assigned to shard but absent from CTest JUnit", "skip": ""}

    flaky = []
    failed = [n for n, r in results.items() if r["status"] == "failed"]
    if failed and "--no-retry" not in opts:
        retry = [n for n in failed if retryable(n, selected.get(n, []))]
        if retry:
            print(f"\nretry: running {len(retry)} failed test(s) once more: {', '.join(retry)}", flush=True)
            junit2 = os.path.join(results_dir, f"{run_tag}-retry.xml")
            with evidence.attempt("retry", junit2, retry):
                run_ctest([ctest_exe(), "--test-dir", build, "--output-on-failure", "--output-junit", junit2, "-R",
                           "^(" + "|".join(re.escape(n) for n in retry) + ")$"], env)
            again = parse_junit(junit2)
            now = datetime.datetime.now().isoformat(timespec="seconds")
            with open(os.path.join(latest_dir, "flaky.jsonl"), "a", encoding="utf-8") as f:
                for n in retry:
                    if again.get(n, {}).get("status") == "passed":
                        flaky.append(n)
                        f.write(json.dumps({"at": now, "test": n, "suite": suite,
                                            "first_output": results[n]["out"][-6000:],
                                            "evidence": evidence.folders.get(n)}) + "\n")
                        results[n] = dict(again[n], flaky=True)

    results, expired = apply_quarantine(results, quarantine, datetime.date.today())
    for note in expired:
        print(f"test_suite.py: {note}; the failure counts again (renew or remove the entry)")

    missing = []
    if shard_info is None and suite in ("synthetic", "all") and not filtered:
        required = required_tests()
        if required is None:  # without the list the check would pass vacuously
            missing = [f"(tests/required_synthetic.txt is missing: regenerate it with dev.cmd suite --write-required)"]
        else:
            excluded = excluded_by_labels(show_tests(build, []), label_excludes) if label_excludes else set()
            missing = sorted(n for n, slow in required.items()
                             if n not in results and not (fast and slow) and n not in fast_skipped_lints and n not in excluded)

    unexpected_skips = (
        sorted(n for n, r in results.items() if r["status"] == "skipped")
        if shard_info is not None and suite == "synthetic"
        else []
    )
    bad = any(r["status"] == "failed" for r in results.values()) or bool(missing) or bool(unexpected_skips)
    exit_code = 1 if bad else 0

    lines = report(suite, results, selected, flaky, missing, require, fast, shard_info=shard_info, evidence=evidence.folders,
                   crashes=evidence.crash_report())
    path = os.path.join(results_dir, f"report-{run_tag}.md")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    if shard_info is not None:
        _write_shard_json(results_dir, latest_dir, shard_info, suite, results, flaky, exit_code=exit_code)
    say("\n" + "\n".join(lines))
    print(f"\n(report: {path})")
    if results_dir != latest_dir:
        publish_latest(results_dir, latest_dir, run_tag)
        print(f"(this run's own copy: {results_dir})")
    return exit_code


def _write_shard_json(
    results_dir: str,
    latest_dir: str,
    shard_info: tuple[int, int],
    suite: str,
    results: dict[str, dict],
    flaky: list[str],
    *,
    exit_code: int,
    copy_latest: bool = False,
) -> str:
    shard_idx, total_shards = shard_info
    payload = {
        "shard": shard_idx,
        "total_shards": total_shards,
        "suite": suite,
        "passed": sorted(n for n, r in results.items() if r["status"] == "passed"),
        "failed": sorted(n for n, r in results.items() if r["status"] == "failed"),
        "skipped": sorted(n for n, r in results.items() if r["status"] == "skipped"),
        "quarantined": sorted(n for n, r in results.items() if r["status"] == "quarantined"),
        "flaky": sorted(flaky),
        "exit_code": exit_code,
    }
    name = f"shard-{shard_idx}.json"
    out_path = os.path.join(results_dir, name)
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(payload, f, indent=2)
        f.write("\n")
    if copy_latest and results_dir != latest_dir:
        shutil.copy2(out_path, os.path.join(latest_dir, name))
    return out_path


def report(suite, results, selected, flaky, missing, require, fast, *, shard_info: tuple[int, int] | None = None,
           evidence: dict[str, str] | None = None, crashes: Collection[str] = ()) -> list[str]:
    by_suite: dict[str, dict[str, list[str]]] = {}
    for n, r in results.items():
        s = suite_of(selected.get(n, []))
        by_suite.setdefault(s, {"passed": [], "failed": [], "skipped": [], "quarantined": []})[r["status"]].append(n)
    shard_note = f" (shard {shard_info[0]}/{shard_info[1]})" if shard_info is not None else ""
    lines = [f"# Test report: suite {suite}{shard_note}" + (" (fast tier: slow tests excluded)" if fast else ""), ""]
    if require:
        lines.append(f"Required in this run: {', '.join(sorted(set(require)))} (a missing prerequisite fails).")
    lines += ["", "| Suite | Passed | Failed | Skipped | Flaky (passed on retry) |", "| --- | --- | --- | --- | --- |"]
    order = list(SUITES) + sorted(s for s in by_suite if s not in SUITES)
    for s in order:
        if s not in by_suite:
            continue
        c = by_suite[s]
        nf = sum(1 for n in c["passed"] if n in flaky)
        lines.append(f"| {s} | {len(c['passed'])} | {len(c['failed'])} | {len(c['skipped'])} | {nf} |")
    for s in order:
        if s not in by_suite or not by_suite[s]["skipped"]:
            continue
        reasons: dict[str, list[str]] = {}
        for n in by_suite[s]["skipped"]:
            for why in sorted(set(skip_reasons(results[n]))):
                reasons.setdefault(why, []).append(n)
        lines += ["", f"## Skipped in {s} (outside this run)"]
        for why, names in sorted(reasons.items(), key=lambda kv: (-len(kv[1]), kv[0])):
            shown = ", ".join(sorted(names)[:8]) + (f", ... ({len(names)} entries)" if len(names) > 8 else "")
            lines.append(f"- {why}: {shown}")
    if suite in ("synthetic", "all") and shard_info is None:
        configured = {suite_of(l) for n, l in show_all_labels().items()}
        outside = sorted(configured - set(by_suite) - {"unlabelled"})
        empty = [s for s in SUITES if not any(s in c.split("+") for c in configured)]
        if suite == "synthetic":
            lines += ["", "Not selected by this run: the retail, vulkan, traces and validation suites (dev.cmd suite all shows"
                      " them, skipped with their reasons where the machine lacks them)."]
        elif outside:
            lines += ["", f"Suites with no entries in this run: {', '.join(outside)}"]
        if empty:
            lines += ["", f"Suites with no configured entries at all: {', '.join(empty)}"]
    failed = sorted(n for c in by_suite.values() for n in c["failed"])
    if failed:
        lines += ["", "## Failed", *[f"- {n}" for n in failed]]
    quarantined = sorted(n for c in by_suite.values() for n in c["quarantined"])
    if quarantined:
        lines += ["", "## Quarantined (failed; reported, not failing the run, until the entry expires: tests/quarantine.txt)",
                  *[f"- {n} ({results[n]['quarantine']['issue']}, {results[n]['quarantine']['owner']}, until "
                    f"{results[n]['quarantine']['expires']})" for n in quarantined]]
    if flaky:
        lines += ["", "## Flaky (failed, then passed on one retry; first output in test-results/flaky.jsonl)",
                  *[f"- {n}" for n in sorted(flaky)]]
    if evidence:
        lines += ["", "## Engine logs and crash reports of failed attempts (crash output names where they were written: test-results/live)",
                  *[f"- {n}: {folder}" for n, folder in sorted(evidence.items())]]
    if missing:
        lines += ["", "## Required synthetic entries missing from this build tree (fails the run)",
                  *[f"- {n}" for n in missing],
                  "", "Configure every module (ALAMO_ENGINE_MODULES), make sure python was found, or regenerate "
                      "tests/required_synthetic.txt if a test was renamed on purpose."]
    unl = by_suite.get("unlabelled")
    if unl:
        lines += ["", "Unlabelled entries (not created through cmake/AlamoTestSuites.cmake): " +
                  ", ".join(sorted(n for v in unl.values() for n in v))]
    if crashes:
        lines += ["", *crashes]
    total = {k: sum(len(c[k]) for c in by_suite.values()) for k in ("passed", "failed", "skipped")}
    lines += ["", f"Total: {total['passed']} passed, {total['failed']} failed, {total['skipped']} skipped"
              + (f", {len(quarantined)} quarantined" if quarantined else "")
              + (f", {len(missing)} required entries missing" if missing else "")]
    return lines


QUARANTINE_FILE = os.path.join(ROOT, "tests", "quarantine.txt")


class QuarantineError(Exception):
    pass


def parse_quarantine(lines: list[str], source: str = "tests/quarantine.txt") -> dict[str, dict]:
    """One tab-separated entry per line: test, #issue, owner, expiry (YYYY-MM-DD). Errors name `source`."""
    entries: dict[str, dict] = {}
    for no, line in enumerate(lines, 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        where = f"{source}:{no}"
        parts = [p.strip() for p in line.rstrip("\r\n").split("\t")]
        if len(parts) != 4 or not all(parts):
            raise QuarantineError(f"{where}: need test, #issue, owner and expiry, tab-separated: {line!r}")
        name, issue, owner, expires = parts
        if not re.fullmatch(r"#\d+", issue):
            raise QuarantineError(f"{where}: the issue is written #<number>, got {issue!r}")
        try:
            day = datetime.date.fromisoformat(expires)
        except ValueError:
            raise QuarantineError(f"{where}: the expiry is a date YYYY-MM-DD, got {expires!r}") from None
        if name in entries:
            raise QuarantineError(f"{where}: {name} is already listed")
        entries[name] = {"issue": issue, "owner": owner, "expires": day.isoformat(), "day": day, "source": source}
    return entries


def load_quarantine() -> dict[str, dict]:
    """The quarantine list; ALAMO_QUARANTINE_FILE points elsewhere (tools/injected_failures.py quarantine)."""
    path = os.environ.get("ALAMO_QUARANTINE_FILE") or QUARANTINE_FILE
    if not os.path.isfile(path):
        return {}
    with open(path, encoding="utf-8") as f:
        return parse_quarantine(f.read().splitlines(), shown_path(path))


def shown_path(path: str) -> str:
    """`path` as messages show it: relative to the checkout when inside it."""
    path = os.path.abspath(path)
    inside = os.path.normcase(path).startswith(os.path.normcase(ROOT) + os.sep)
    return os.path.relpath(path, ROOT).replace(os.sep, "/") if inside else path


def check_quarantine(entries: dict, labels: dict) -> None:
    """A test that is never retried cannot be quarantined: rerunning or excusing those proves nothing. `labels` holds
    every configured test, not only this run's, so a listed one is refused whatever the run selects."""
    for name, entry in entries.items():
        if not retryable(name, labels.get(name, [])):
            raise QuarantineError(f"{entry['source']}: {name} is a determinism or validation check and cannot be quarantined")


def apply_quarantine(results: dict, entries: dict, today: datetime.date) -> tuple[dict, list[str]]:
    """Failed tests under a current quarantine (through its expiry date, local time) become 'quarantined'; an expired
    entry leaves the failure standing and says so."""
    out, notes = dict(results), []
    for name, entry in entries.items():
        r = out.get(name)
        if not r or r["status"] != "failed":
            continue
        if entry["day"] >= today:
            out[name] = dict(r, status="quarantined", quarantine=entry)
        else:
            notes.append(f"{name}: its quarantine ({entry['issue']}, {entry['owner']}) expired on {entry['expires']}")
    return out, notes


_ALL = None


def show_all_labels():
    global _ALL
    if _ALL is None:
        _ALL = show_tests(_BUILD[0], [])
    return _ALL


_BUILD = [os.path.join(ROOT, "build")]


def excluded_by_labels(tests: dict[str, list[str]], patterns: list[str]) -> set[str]:
    """The tests with a label matching one of the CTest -LE regular expressions."""
    return {n for n, labels in tests.items() if any(re.search(p, label) for p in patterns for label in labels)}


def publish_latest(run_dir: str, latest_dir: str, tag: str) -> None:
    """Copies a run's report, JUnit, and shard JSON files from its own folder to <build>\\test-results."""
    for name in (f"report-{tag}.md", f"{tag}.xml", f"{tag}-retry.xml", f"{tag}.json", "source-lints.json"):
        src = os.path.join(run_dir, name)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(latest_dir, name))


def selftest_crashes(ok: Callable[[bool, str], None]) -> None:
    """The fault lines of a folder of made-up crash reports."""
    import tempfile

    address = "reason: unhandled exception\nthread: 7\nexception: 0xC0000005 (access violation)\naddress: 00007FF6 ({})\n"
    first, second = "build: 6B37087A-1410000\n", "build: 6B370900-1410000\n"
    thrown = "reason: std::terminate\nmessage: {}\nthread: 7\n"
    log = "recent log:\naddress: 00007FF6 (log.exe+0x1)\nbuild: 11111111-1\nmessage: log\n"
    files = {
        "app_20261231-210000_1.txt": address.format("lib.dll+0x4047D") + first + log,
        "app_20261231-210000_1.dmp": "MDMP",
        "sub/app_20261231-220000_2.dmp": "MDMP",  # its report could be moved, it could not
        "app_20261231-220000_2.txt": address.format("lib.dll+0x4047D").replace("7FF6", "7ff6") + first,
        "app_20261231-210500_3.txt": address.format("lib.dll+0x4047D") + second,
        "app_20261230-120000_4.txt": address.format("?+0x0") + first,
        "app_20261229-120000_5.txt": "reason: abort\nthread: 7\n" + first + log,
        "app_20261229-110000_14.txt": "reason: abort\nthread: 7\nbuild: 6B37087A-14",  # cut short
        "app-hang-20261228-120000_6.txt": "reason: hang\nthread: 7\n" + first + "stalled: Simulation for 10 s\n",
        "app_20261227-120000_7_gpu.txt": "reason: GPU device lost\ncall: vkQueueSubmit2\nlast 1 log lines:\n  build: 11111111-1\n",
        "app_20261227-120000_7_gpu.bin": "vendor",
        "app_20261226-120000_8.txt": "reason: unhandled exception\naddress: 00007FF6 (lib.dll+0x40",  # cut short
        "app_20261225-120000_9.txt": "",
        "app_20261224-120000_10.dmp": "MDMP",
        "app_20261223-120000_11.txt": address.format("\x1b[2J\u05d0.exe+0x1"),
        # Older handlers could not write some program names. The report then lacks the address line and the line break before it.
        "sub/app_20261222-120000_12.txt": "reason: unhandled exception\nthread: 7access: write 0x0\n" + first,
        "sub/app_20261222-110000_15.txt": "reason: unhandled exception\nthread: 7" + first,
        # Uncaught exceptions: the text before the first quote names the fault, or the text after a path at the start.
        "app_20261220-120000_16.txt": thrown.format('open: too long: "C:\\one", "D:\\one"') + first + log,
        "app_20261220-110000_17.txt": thrown.format('open: too long: "C:\\two"') + first,
        "app_20261220-100000_18.txt": thrown.format("open: denied, build: 11111111-1") + first,
        "app_20261220-090000_19.txt": thrown.format('"C:\\one" is missing') + first,
        "notes.txt": address.format("lib.dll+0x1"),
        "engine-20261231-210000-1.log": "run",
    }
    with tempfile.TemporaryDirectory() as d:
        for name, text in files.items():
            path = os.path.join(d, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
        with open(os.path.join(d, "app_20261221-120000_13.txt"), "wb") as f:
            f.write(b"reason: \xff\xfe\n")
        crashes = read_crashes(files_below(d))
        gone = read_crashes([os.path.join(d, "app_20261231-210000_99.txt")])
        lines = crash_lines(crashes)
        got = [line.replace(shown_path(d), "D").replace(os.sep, "/") for line in lines]
    old, new, none = "build 6B37087A-1410000", "build 6B370900-1410000", "build unknown"
    want = [
        f"- 2 x lib.dll+0x4047D (access violation), {old}, newest 2026-12-31 22:00:00: D/app_20261231-220000_2.txt",
        f"- 1 x lib.dll+0x4047D (access violation), {new}, newest 2026-12-31 21:05:00: D/app_20261231-210500_3.txt",
        f"- 1 x app+0x00007FF6 outside any module (access violation), {old}, newest 2026-12-30 12:00:00: D/app_20261230-120000_4.txt",
        f"- 1 x app: abort, {old}, newest 2026-12-29 12:00:00: D/app_20261229-120000_5.txt",
        f"- 1 x app: abort, {none}, newest 2026-12-29 11:00:00: D/app_20261229-110000_14.txt",
        f"- 1 x app: hang of the Simulation thread, {old}, newest 2026-12-28 12:00:00: D/app-hang-20261228-120000_6.txt",
        f"- 1 x app: GPU device lost in vkQueueSubmit2, {none}, newest 2026-12-27 12:00:00: D/app_20261227-120000_7_gpu.txt",
        f"- 1 x app: unhandled exception, address not recorded, {none}, newest 2026-12-26 12:00:00: D/app_20261226-120000_8.txt",
        f"- 2 x app: no readable report, {none}, newest 2026-12-25 12:00:00: D/app_20261225-120000_9.txt",
        f"- 1 x ?[2J\u05d0.exe+0x1 (access violation), {none}, newest 2026-12-23 12:00:00: D/app_20261223-120000_11.txt",
        f"- 2 x app: unhandled exception, address not recorded, {old}, newest 2026-12-22 12:00:00: D/sub/app_20261222-120000_12.txt",
        f"- 1 x app: \ufffd\ufffd, {none}, newest 2026-12-21 12:00:00: D/app_20261221-120000_13.txt",
        f"- 2 x app: std::terminate: open: too long, {old}, newest 2026-12-20 12:00:00: D/app_20261220-120000_16.txt",
        f"- 1 x app: std::terminate: open: denied, build: 11111111-1, {old}, newest 2026-12-20 10:00:00: D/app_20261220-100000_18.txt",
        f"- 1 x app: std::terminate: is missing, {old}, newest 2026-12-20 09:00:00: D/app_20261220-090000_19.txt",
    ]
    ok(got == want, "crash faults:\n" + "\n".join(got))
    ok(len(crashes) == 19 and len(gone) == 1, f"one crash per report, or per dump without one: {len(crashes)} {len(gone)}")
    ok(crash_lines([]) == [], "no crashes, no lines")


def selftest_evidence(ok: Callable[[bool, str], None]) -> None:
    """Evidence through main(), with a stand-in for CTest: each attempt writes an engine log per entry, then the JUnit."""
    import io
    import tempfile
    from unittest import mock

    def suite_run(folder: str, attempts: list[dict[str, str]], *, before: Callable[[str], None] = lambda live: None,
                  written: Callable[[str], None] = lambda live: None, junit: bool = True) -> tuple[int, str, dict, dict]:
        """Runs shard 0/1; `attempts` is entry -> JUnit status for each CTest run. Returns the exit code, the output, the
        shard JSON and the kept files."""
        build = os.path.join(folder, "build")
        results = os.path.join(build, "test-results")
        live = os.path.join(results, "live")
        runs = iter(enumerate(attempts, 1))

        def ctest(args: list[str], env: dict) -> int:
            number, statuses = next(runs)
            for entry in statuses:
                os.makedirs(os.path.join(live, entry), exist_ok=True)
                with open(os.path.join(live, entry, f"engine-{number}.log"), "w", encoding="utf-8") as f:
                    f.write(f"run {number}")
            written(live)
            if junit:
                with open(args[args.index("--output-junit") + 1], "w", encoding="utf-8") as f:
                    f.write("<testsuite>" + "".join(f'<testcase name="{n}" status="{s}"/>' for n, s in statuses.items())
                            + "</testsuite>")
            return 0

        before(live)
        meta = {n: {"labels": ["synthetic"], "cost": 1.0} for n in attempts[0]}
        out = io.StringIO()
        with mock.patch.dict(globals(), run_ctest=ctest, ctest_exe=lambda: "ctest",
                             show_test_metadata=lambda build, filters: meta), \
             mock.patch.dict(os.environ, ALAMO_QUARANTINE_FILE=os.path.join(folder, "none")), \
             contextlib.redirect_stdout(out):
            code = main(["--build", build, "--suite", "synthetic", "--shard", "0/1"])
        with open(os.path.join(results, "shard-0.json"), encoding="utf-8") as f:
            shard = json.load(f)
        kept = {}
        root = os.path.join(results, "evidence")
        for path in files_below(root) if os.path.isdir(root) else ():
            with open(path, encoding="utf-8") as f:
                kept[os.path.relpath(path, root).replace(os.sep, "/")] = f.read()
        return code, out.getvalue(), shard, kept

    def refuse(*args, **kwargs):
        raise PermissionError(13, "in use")

    def refuse_passed(path, real=shutil.rmtree, **kwargs):
        refuse() if os.path.basename(path) == "t_pass" else real(path, **kwargs)

    flaky = [{"t_pass": "run", "t_odd": "fail"}, {"t_odd": "run"}]
    broken = [{"t_pass": "run", "t_odd": "fail"}, {"t_odd": "fail"}]
    for attempts, expected in ((flaky, 0), (broken, 1)):
        with tempfile.TemporaryDirectory() as d:
            code, out, shard, kept = suite_run(d, attempts)
            files = {"t_odd/first/engine-1.log": "run 1"} | ({"t_odd/retry/engine-2.log": "run 2"} if expected else {})
            ok(code == expected and kept == files and "could not" not in out, f"evidence kept: {code} {kept}\n{out}")
            ok(not os.path.exists(os.path.join(d, "build", "test-results", "live")), "nothing stays in the live folder")
        # Files that can be neither moved nor removed change no result, and the output says where they still are.
        with tempfile.TemporaryDirectory() as d, mock.patch.object(os, "replace", refuse), \
             mock.patch.object(shutil, "copy2", refuse), mock.patch.object(shutil, "rmtree", refuse_passed):
            stuck = suite_run(d, attempts)
            ok(stuck[0] == code and stuck[2] == shard, f"a failed move changed the result: {stuck}")
            left = os.path.join(d, "build", "test-results", "live", "t_odd")
            ok("could not keep" in stuck[1] and "t_pass: could not clear" in stuck[1] and f"evidence: t_odd: {shown_path(left)}" in stuck[1] and not stuck[3]
               and os.path.isfile(os.path.join(left, "engine-1.log")), f"a failed move is reported: {stuck[1]}")

        # Only the first attempt's file is stuck: it does not turn up among the retry's.
        def refuse_first(path, target, real=os.replace):
            refuse() if path.endswith("engine-1.log") else real(path, target)

        with tempfile.TemporaryDirectory() as d, mock.patch.object(os, "replace", refuse_first), \
             mock.patch.object(shutil, "copy2", refuse):
            _, out, _, kept = suite_run(d, attempts)
            ok(kept == {k: v for k, v in files.items() if "/retry/" in k}
               and os.path.isfile(os.path.join(d, "build", "test-results", "live", "t_odd", "engine-1.log")),
               f"a file left from the first attempt: {kept}\n{out}")
        # Leftover processes have both logs open. Windows then refuses to move or delete them: the failed entry's is
        # copied once, and the passed entry's is not taken for a failure's.
        with tempfile.TemporaryDirectory() as d, contextlib.ExitStack() as stack:
            def hold_first_logs(live: str) -> None:
                for entry in ("t_pass", "t_odd"):
                    with contextlib.suppress(FileNotFoundError):  # gone by the retry where open files can be moved
                        stack.enter_context(open(os.path.join(live, entry, "engine-1.log"), encoding="utf-8"))

            code, out, _, kept = suite_run(d, attempts, written=hold_first_logs)
            ok(code == expected and kept == files and "- t_pass: " not in out, f"open logs: {code} {kept}\n{out}")

    with tempfile.TemporaryDirectory() as d:
        outside = os.path.join(d, "outside")
        os.makedirs(outside)
        with open(os.path.join(outside, "mine.txt"), "w", encoding="utf-8") as f:
            f.write("keep")

        def link(path: str) -> None:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            if os.name == "nt":
                import _winapi
                _winapi.CreateJunction(outside, path)
            else:
                os.symlink(outside, path)

        def link_entries(live: str) -> None:
            for entry in ("t_pass", "t_odd"):
                if not os.path.lexists(os.path.join(live, entry, "link")):
                    link(os.path.join(live, entry, "link"))

        for before in (link, lambda live: link(os.path.join(live, "t_old"))):  # the live folder itself, and an entry's
            code, out, _, kept = suite_run(d, flaky, before=before, written=link_entries)
            ok(code == 0 and kept == {"t_odd/first/engine-1.log": "run 1"} and os.listdir(outside) == ["mine.txt"],
               f"links are not followed: {kept} {os.listdir(outside)}\n{out}")

    # CTest wrote no results, and the JUnit file in the folder is an earlier run's, which had both entries pass.
    with tempfile.TemporaryDirectory() as d:
        suite_run(d, [{"t_pass": "run", "t_odd": "run"}])
        _, out, _, kept = suite_run(d, [{"t_pass": "run", "t_odd": "run"}], junit=False)
        ok(set(kept) == {"t_pass/first/engine-1.log", "t_odd/first/engine-1.log"}, f"unreported entries: {kept}\n{out}")
    with tempfile.TemporaryDirectory() as d:
        code, out, _, kept = suite_run(d, [{"t_pass": "run"}], junit=False)
        ok(code == 1 and set(kept) == {"t_pass/first/engine-1.log"}, f"no results: {code} {kept}\n{out}")
        code, out, _, kept = suite_run(d, [{"t_pass": "run"}], before=lambda live: os.makedirs(os.path.join(live, "t_old")))
        ok(code == 0 and not kept and not os.path.exists(os.path.join(d, "build", "test-results", "live")),
           f"a run starts without an earlier run's files: {kept}\n{out}")

    # Crash reports: those of passed entries are kept and named too, and change no result.
    def crash(entry: str, pid: int) -> Callable[[str], None]:
        def write(live: str) -> None:
            os.makedirs(os.path.join(live, entry), exist_ok=True)
            with open(os.path.join(live, entry, f"app_20261231-210000_{pid}.txt"), "w", encoding="utf-8") as f:
                f.write("reason: unhandled exception\naddress: 00007FF6 (\u05d0.exe+0x1F)\n")
        return write

    def faults(out: str) -> list[str]:
        return re.findall(r"^- (\d+) x \S+\+0x1F \(unhandled exception\), build unknown, newest 2026-12-31 21:00:00: (.+)$", out, re.M)

    passed = [{"t_pass": "run", "t_odd": "run"}]
    with tempfile.TemporaryDirectory() as d:
        clean = suite_run(d, passed)
        ok("crash" not in clean[1] and not clean[3], f"a run without crashes says nothing of them: {clean[1]}")
        code, out, shard, kept = suite_run(d, passed, written=lambda live: (crash("t_pass", 1)(live), crash("t_odd", 2)(live)))
        ok((code, shard) == (0, clean[2]) and set(kept) == {"t_pass/first/app_20261231-210000_1.txt", "t_odd/first/app_20261231-210000_2.txt"},
           f"crashes of passed entries: {code} {kept}\n{out}")
        found = faults(out)
        ok(len(found) == 1 and found[0][0] == "2" and os.path.isfile(os.path.join(ROOT, found[0][1])), f"one line per fault: {found}\n{out}")
        with open(os.path.join(d, "build", "test-results", "report-shard-0.md"), encoding="utf-8") as f:
            ok(len(faults(f.read())) == 1, "the report file names the crashes")
        ok("evidence: " not in out and "of failed attempts" not in out, f"a passed entry is not a failed one: {out}")
    with tempfile.TemporaryDirectory() as d:  # flaky: a crash in each attempt
        code, out, _, kept = suite_run(d, flaky, written=lambda live: crash("t_odd", len(os.listdir(live)))(live))
        ok(code == 0 and faults(out)[0][0] == "2" and set(kept) == {"t_odd/first/engine-1.log", "t_odd/first/app_20261231-210000_2.txt",
                                                                 "t_odd/retry/app_20261231-210000_1.txt"}, f"both attempts: {kept}\n{out}")
    with tempfile.TemporaryDirectory() as d:  # no results: the run fails, and still names the crash
        code, out, _, _ = suite_run(d, [{"t_pass": "run"}], written=crash("t_pass", 1), junit=False)
        ok(code == 1 and len(faults(out)) == 1, f"a crash without results: {code}\n{out}")
    with tempfile.TemporaryDirectory() as d, mock.patch.dict(globals(), read_crashes=refuse):
        broken_report = suite_run(d, passed, written=crash("t_pass", 1))
        ok((broken_report[0], broken_report[2]) == (0, clean[2]) and "could not read the crash reports" in broken_report[1],
           f"a problem with the crash reports changes no result: {broken_report}")
    with tempfile.TemporaryDirectory() as d, mock.patch.object(shutil, "copy2", refuse), mock.patch.object(os, "replace", refuse):
        code, out, _, kept = suite_run(d, passed, written=crash("t_pass", 1))
        found = faults(out)
        ok(code == 0 and not kept and len(found) == 1 and os.path.isfile(os.path.join(ROOT, found[0][1])),
           f"a report that cannot be moved is named where it is: {code}\n{out}")

    # An earlier run's report that cannot be removed is not this run's.
    def refuse_live(path, real=shutil.rmtree, **kwargs):
        refuse() if os.path.basename(path) == "live" else real(path, **kwargs)

    with tempfile.TemporaryDirectory() as d, mock.patch.object(shutil, "rmtree", refuse_live):
        code, out, _, kept = suite_run(d, passed, before=crash("t_pass", 1))
        ok(code == 0 and not kept and not faults(out), f"an earlier run's crash: {kept}\n{out}")


def selftest() -> int:
    bad = []

    def ok(c, what):
        if not c:
            bad.append(what)

    ok(suite_of(["slow", "retail", "vulkan"]) == "retail+vulkan", "combined suite label")
    ok(suite_of(["synthetic"]) == "synthetic", "synthetic label")
    ok(not retryable("alamo_sim_save_continue_w4", []), "worker-count entries are never retried")
    ok(not retryable("alamo_x_tests", ["determinism"]), "the determinism label is never retried")
    ok(not retryable("alamo_game_validation_sync_land", ["validation", "slow"]), "a hazard seen once is not retried away")
    ok(retryable("alamo_jobs_tests", ["synthetic"]), "a plain test is retried")
    case = {"out": "SKIP-PREREQ retail foc: ALAMO_FOC_DATA not set\n", "skip": "SKIP_RETURN_CODE=77"}
    ok(skip_reasons(case) == ["foc: ALAMO_FOC_DATA not set"], f"gate reason: {skip_reasons(case)}")
    case = {"out": "SKIP-PART vulkan: SKIP gpu: no suitable Vulkan 1.3 device\n"
                   "SKIP-PART vulkan: the test exited with the skip code\n", "skip": ""}
    ok(skip_reasons(case) == ["SKIP gpu: no suitable Vulkan 1.3 device"], f"part reason: {skip_reasons(case)}")
    case = {"out": "-- SKIP: ALAMO_FOC_DATA is not set\n", "skip": "SKIP_REGULAR_EXPRESSION_MATCHED"}
    ok(skip_reasons(case) == ["-- SKIP: ALAMO_FOC_DATA is not set"], f"own reason: {skip_reasons(case)}")
    sel = {"a": ["synthetic"], "b": ["retail"], "c": ["retail", "vulkan"]}
    res = {"a": {"status": "passed", "out": ""}, "b": {"status": "skipped", "out": "SKIP-PREREQ retail foc: x\n", "skip": ""},
           "c": {"status": "failed", "out": ""}}
    _BUILD[0] = "__none__"
    global _ALL
    _ALL = sel
    rep = "\n".join(report("all", res, sel, [], ["gone_test"], [], False))
    ok("| retail | 0 | 0 | 1 | 0 |" in rep and "| retail+vulkan | 0 | 1 | 0 | 0 |" in rep, "per-suite table")
    ok("- foc: x: b" in rep, "skip reason listed")
    ok("gone_test" in rep, "missing required entry listed")
    tests = {"a": ["synthetic"], "crash": ["synthetic", "no_asan"], "b": ["synthetic", "slow"]}
    ok(excluded_by_labels(tests, ["^no_asan$"]) == {"crash"}, "a -LE label excludes only its entries")
    ok(excluded_by_labels(tests, []) == set(), "no -LE excludes nothing")
    # Merging -LE flags so CTest sees a single combined label-exclude regex.
    ok(merge_label_exclude(["-L", "^synthetic$"], "^source_lint$") == ["-L", "^synthetic$", "-LE", "^source_lint$"],
       "merge_label_exclude adds -LE when absent")
    ok(merge_label_exclude(["-L", "^synthetic$", "-LE", "^source_lint$"], "^source_lint$")
       == ["-L", "^synthetic$", "-LE", "^source_lint$"],
       "merge_label_exclude deduplicates identical -LE patterns")
    merged_one = merge_label_exclude(["-L", "^synthetic$", "-LE", "^no_asan$"], "^source_lint$")
    ok(merged_one == ["-L", "^synthetic$", "-LE", "(^no_asan$)|(^source_lint$)"],
       f"merge_label_exclude combines existing -LE: {merged_one}")
    merged_multi = merge_label_exclude(
        ["-L", "^synthetic$", "-LE", "^slow$", "--label-exclude", "^no_asan$", "--label-exclude=^extra$"],
        "^source_lint$",
    )
    ok(merged_multi == ["-L", "^synthetic$", "-LE", "(^slow$)|(^no_asan$)|(^extra$)|(^source_lint$)"],
       f"merge_label_exclude combines multiple forms: {merged_multi}")
    combined_rx = re.compile(merged_multi[-1])
    ok(all(combined_rx.search(lbl) for lbl in ("slow", "no_asan", "extra", "source_lint"))
       and not combined_rx.search("synthetic"), "merged -LE regex matches expected labels only")
    # Quarantine (tests/quarantine.txt): test, issue, owner, expiry.
    import tempfile
    from unittest import mock
    # Merging source-lints.json into unified results (and failing closed on missing/corrupt/mismatched data).
    with tempfile.TemporaryDirectory() as d:
        jpath = os.path.join(d, "source-lints.json")
        base_res = {"compiled_test": {"status": "passed", "out": "", "skip": ""}}
        with open(jpath, "w", encoding="utf-8") as f:
            json.dump({
                "lint_a": {"status": "passed", "exit_code": 0, "seconds": 0.1, "out": "ok\n"},
                "lint_b": {"status": "failed", "exit_code": 1, "seconds": 0.2, "out": "bad\n"},
            }, f)
        m1 = merge_source_lint_results(base_res, ["lint_a", "lint_b"], jpath, 1, "FAIL lint_b\n")
        ok(m1["compiled_test"]["status"] == "passed" and m1["lint_a"]["status"] == "passed"
           and m1["lint_b"]["status"] == "failed" and "bad" in m1["lint_b"]["out"],
           f"merge_source_lint_results mixed pass/fail: {m1}")
        # Missing expected entry fails closed.
        m2 = merge_source_lint_results(base_res, ["lint_a", "lint_missing"], jpath, 0, "")
        ok(m2["lint_a"]["status"] == "passed" and m2["lint_missing"]["status"] == "failed"
           and "omitted" in m2["lint_missing"]["out"],
           f"merge_source_lint_results missing entry: {m2}")
        # Non-zero exit code with all-passing JSON fails closed.
        with open(jpath, "w", encoding="utf-8") as f:
            json.dump({"lint_a": {"status": "passed", "exit_code": 0, "seconds": 0.1, "out": ""}}, f)
        m3 = merge_source_lint_results(base_res, ["lint_a"], jpath, 2, "crash\n")
        ok(m3["lint_a"]["status"] == "failed" and "exited 2" in m3["lint_a"]["out"],
           f"merge_source_lint_results exit mismatch: {m3}")
        # Status/exit_code disagreement fails closed.
        with open(jpath, "w", encoding="utf-8") as f:
            json.dump({"lint_a": {"status": "passed", "exit_code": 1, "seconds": 0.1, "out": ""}}, f)
        m4 = merge_source_lint_results(base_res, ["lint_a"], jpath, 0, "")
        ok(m4["lint_a"]["status"] == "failed", f"merge_source_lint_results status/exit_code mismatch: {m4}")
        # Missing JSON file fails closed for all expected entries.
        os.remove(jpath)
        m5 = merge_source_lint_results(base_res, ["lint_a", "lint_b"], jpath, 1, "err\n")
        ok(m5["lint_a"]["status"] == "failed" and m5["lint_b"]["status"] == "failed",
           f"merge_source_lint_results missing JSON file: {m5}")
    pats, rest = split_label_includes(["-L", "render", "--label-regex=^ai$", "-R", "foo"])
    ok(pats == ["render", "^ai$"] and rest == ["-R", "foo"], f"split_label_includes: {pats!r} {rest!r}")
    inter = filter_by_label_regexes(
        {"t_render": ["retail", "render"], "t_ai": ["retail", "ai"], "t_syn_render": ["synthetic", "render"]},
        ["^retail$", "render"],
    )
    ok(list(inter.keys()) == ["t_render"], f"filter_by_label_regexes: {inter!r}")
    inter_ai = filter_by_label_regexes(
        {"t_render": ["retail", "render"], "t_ai": ["retail", "ai"]},
        ["^retail$", "^ai$"],
    )
    ok(list(inter_ai.keys()) == ["t_ai"], f"filter_by_label_regexes anchored ai: {inter_ai!r}")
    today = datetime.date(2026, 11, 22)
    entries = parse_quarantine(["# comment", "", "alamo_flaky_tests\t#40\tGabriel\t2026-12-01",
                                "alamo_old_tests\t#41\tGabriel\t2026-11-21"])
    ok(set(entries) == {"alamo_flaky_tests", "alamo_old_tests"}, "quarantine entries parsed")
    for bad_lines in (["alamo_x_tests\t#40\t\t2026-12-01"], ["alamo_x_tests\t40\tGabriel\t2026-12-01"],
                      ["alamo_x_tests\t#40\tGabriel\t2026-13-01"], ["alamo_x_tests\t#40\tGabriel"],
                      ["alamo_x_tests\t#40\tGabriel\t2026-12-01", "alamo_x_tests\t#41\tGabriel\t2026-12-01"]):
        try:
            parse_quarantine(bad_lines)
            ok(False, f"malformed quarantine list accepted: {bad_lines!r}")
        except QuarantineError:
            pass
    res = {"alamo_flaky_tests": {"status": "failed", "out": ""}, "alamo_old_tests": {"status": "failed", "out": ""},
           "alamo_other_tests": {"status": "failed", "out": ""}, "alamo_ok_tests": {"status": "passed", "out": ""}}
    labels = {n: ["synthetic"] for n in res}
    res2, notes = apply_quarantine(res, entries, today)
    ok(res2["alamo_flaky_tests"]["status"] == "quarantined", "a quarantined failure is reported, not failed")
    ok(res2["alamo_old_tests"]["status"] == "failed", "an expired quarantine fails again")
    ok(any("alamo_old_tests" in n and "expired" in n for n in notes), "the expired entry is named")
    ok(res2["alamo_other_tests"]["status"] == "failed" and res2["alamo_ok_tests"]["status"] == "passed",
       "other results unchanged")
    check_quarantine(entries, labels)
    for name, test_labels in (("alamo_x_w4", []), ("alamo_x_tests", ["synthetic", "determinism"])):
        try:  # by name, and by label (main passes every configured test's labels, not only this run's)
            check_quarantine(parse_quarantine([f"{name}\t#40\tGabriel\t2026-12-01"]), {name: test_labels})
            ok(False, f"a determinism check was quarantined: {name}")
        except QuarantineError as e:
            ok(str(e).startswith("tests/quarantine.txt:") and name in str(e), f"determinism refusal message: {e}")
    with tempfile.TemporaryDirectory() as d, mock.patch.dict(os.environ):
        listing = os.path.join(d, "q.txt")
        with open(listing, "w", encoding="utf-8") as f:
            f.write("alamo_x_tests\t#40\tGabriel\t2026-12-01\nalamo_y_tests\t#40\tGabriel\t2026-12-01\n")
        os.environ["ALAMO_QUARANTINE_FILE"] = listing
        ok(set(load_quarantine()) == {"alamo_x_tests", "alamo_y_tests"}, "ALAMO_QUARANTINE_FILE is read")
        with open(listing, "a", encoding="utf-8") as f:
            f.write("alamo_z_tests\t41\tGabriel\t2026-12-01\n")
        try:
            load_quarantine()
            ok(False, "a malformed quarantine file was accepted")
        except QuarantineError as e:
            ok(str(e).startswith(shown_path(listing) + ":3:"),
               f"errors name the file actually read: {e}")
    rep = "\n".join(report("synthetic", res2, labels, [], [], [], False))
    ok("## Quarantined" in rep and "alamo_flaky_tests (#40, Gabriel, until 2026-12-01)" in rep, "quarantine listed")
    ok("1 quarantined" in rep, "quarantined count in the total")
    with tempfile.TemporaryDirectory() as d:
        latest = os.path.join(d, "test-results")
        for run, text in (("r1", "first"), ("r2", "second")):
            run_dir = os.path.join(latest, "runs", run)
            os.makedirs(run_dir)
            for name in ("report-synthetic.md", "synthetic.xml"):
                with open(os.path.join(run_dir, name), "w", encoding="utf-8") as f:
                    f.write(text)
            publish_latest(run_dir, latest, "synthetic")
        with open(os.path.join(latest, "runs", "r1", "report-synthetic.md"), encoding="utf-8") as f:
            ok(f.read() == "first", "the first run's own report survives the second run")
        with open(os.path.join(latest, "synthetic.xml"), encoding="utf-8") as f:
            ok(f.read() == "second", "the latest run's JUnit is published")

    # Shard spec parsing, fixture connected-component contraction, shard-0 pinning, LPT balance, target extraction,
    # and fail-closed --merge-shards verification.
    ok(parse_shard_spec("0/3") == (0, 3) and parse_shard_spec("2/3") == (2, 3), "parse_shard_spec valid")
    for bad_spec in ("", "0/0", "3/3", "-1/3", "1", "a/b"):
        try:
            parse_shard_spec(bad_spec)
            ok(False, f"parse_shard_spec accepted {bad_spec!r}")
        except ValueError:
            pass

    meta = {
        "fx_setup_0": {"cost": 10.0, "fixtures_setup": ["fx0"]},
        "fx_req_0a": {"cost": 6.0, "fixtures_required": ["fx0"]},
        "fx_req_0b": {"cost": 4.0, "fixtures_required": ["fx0"]},
        "fx_setup_1": {"cost": 10.0, "fixtures_setup": ["fx1"]},
        "fx_req_1a": {"cost": 5.0, "fixtures_required": ["fx1"]},
        "fx_bridge": {"cost": 1.0, "fixtures_required": ["fx0", "fx1"]},  # merges fx0 and fx1 transitively
        "dep_base": {"cost": 7.0},
        "dep_child": {"cost": 3.0, "depends": ["dep_base"]},
        "heavy_a": {"cost": 18.0},
        "heavy_b": {"cost": 16.0},
        "heavy_c": {"cost": 14.0},
        "medium_a": {"cost": 8.0},
        "medium_b": {"cost": 6.0},
        "alamo_game_list_flags": {"cost": 2.0},
        "alamo_cpu_check_tests": {"cost": 3.0},
        "tiny_1": {"cost": 1.0},
        "tiny_2": {"cost": 1.0},
    }
    shards, weights = plan_shards(meta, 3)
    flat = [n for s in shards for n in s]
    ok(sorted(flat) == sorted(meta.keys()) and len(flat) == len(set(flat)),
       "plan_shards partitions all tests disjointly and exhaustively")
    # Deterministic across input dict ordering.
    rev_meta = {k: meta[k] for k in reversed(list(meta.keys()))}
    ok(plan_shards(rev_meta, 3) == (shards, weights), "plan_shards is order-independent")
    # Transitive fixture component (fx0 + fx1 + fx_bridge) stays intact on a single shard.
    fx_members = {"fx_setup_0", "fx_req_0a", "fx_req_0b", "fx_setup_1", "fx_req_1a", "fx_bridge"}
    fx_shards = {i for i, s in enumerate(shards) if fx_members & set(s)}
    ok(len(fx_shards) == 1, f"transitive fixture component split across shards: {fx_shards}")
    # DEPENDS edge stays on a single shard.
    dep_shards = {i for i, s in enumerate(shards) if {"dep_base", "dep_child"} & set(s)}
    ok(len(dep_shards) == 1, f"DEPENDS component split across shards: {dep_shards}")
    # Pinned tests stay on shard 0.
    ok("alamo_game_list_flags" in shards[0] and "alamo_cpu_check_tests" in shards[0],
       f"shard-0 pins misplaced: {shards[0]}")
    # LPT balance: max/min shard weight stays well balanced (total=106 -> ideal 35.3; fx component alone is 36).
    ok(max(weights) - min(weights) <= 8.0, f"LPT weights imbalanced: {weights}")

    # Target extraction from CTestTestfile.cmake (works even when .exe binaries are not yet built).
    with tempfile.TemporaryDirectory() as td:
        bdir = os.path.join(td, "build")
        sub = os.path.join(bdir, "engine", "sim")
        os.makedirs(sub)
        bdir_posix = bdir.replace("\\", "/")
        with open(os.path.join(sub, "CTestTestfile.cmake"), "w", encoding="utf-8") as f:
            f.write(
                f'add_test("t_sim" "{bdir_posix}/bin/alamo_sim_unit_tests.exe" "--case" "t_sim")\n'
                f'add_test("t_flags" "cmake.exe" "-DGAME={bdir_posix}/bin/alamo_game.exe" "-P" "x.cmake")\n'
                f'add_test("t_py" "python.exe" "-I" "tool.py")\n'
            )
        ok(extract_bin_exe_targets(bdir, ["t_sim", "t_py"]) == ["bin/alamo_sim_unit_tests.exe"],
           "extract_bin_exe_targets extracts only shard executables")
        ok(extract_bin_exe_targets(bdir, ["t_sim", "t_flags", "t_py"])
           == ["bin/alamo_game.exe", "bin/alamo_sim_unit_tests.exe"],
           "extract_bin_exe_targets extracts -DARG=.../bin/*.exe executables")

    # Fail-closed --merge-shards verification.
    with tempfile.TemporaryDirectory() as td:
        req_file = os.path.join(td, "required.txt")
        exc_file = os.path.join(td, "lints.txt")
        sdir = os.path.join(td, "shards")
        os.makedirs(sdir)
        with open(req_file, "w", encoding="utf-8") as f:
            f.write("t1\nt2\nt3 slow\nt_q\nt_lint\n")
        with open(exc_file, "w", encoding="utf-8") as f:
            f.write("t_lint\n")

        def write_shard(i: int, total: int, **kw):
            payload = {
                "shard": i, "total_shards": total, "suite": "synthetic",
                "passed": [], "failed": [], "skipped": [], "quarantined": [], "flaky": [], "exit_code": 0,
            }
            payload.update(kw)
            with open(os.path.join(sdir, f"shard-{i}.json"), "w", encoding="utf-8") as f:
                json.dump(payload, f)

        write_shard(0, 2, passed=["t1", "t2"])
        write_shard(1, 2, passed=["t3"], quarantined=["t_q"])
        summary_md = os.path.join(td, "summary.md")
        rc_ok, txt_ok = merge_shards(sdir, 2, exclude_file=exc_file, required_file=req_file, summary_out=summary_md)
        ok(rc_ok == 0 and "5/5" in txt_ok and os.path.isfile(summary_md),
           f"merge_shards valid case failed: rc={rc_ok} {txt_ok}")
        # Missing shard fails closed.
        rc_miss_shard, txt_miss_shard = merge_shards(sdir, 3, exclude_file=exc_file, required_file=req_file)
        ok(rc_miss_shard == 1 and "missing shard 2" in txt_miss_shard, "merge_shards catches missing shard")
        # Missing required test fails closed.
        write_shard(1, 2, passed=[], quarantined=["t_q"])
        rc_miss_test, txt_miss_test = merge_shards(sdir, 2, exclude_file=exc_file, required_file=req_file)
        ok(rc_miss_test == 1 and "t3" in txt_miss_test, "merge_shards catches omitted required test")
        # Failed test fails closed.
        write_shard(1, 2, passed=["t3"], failed=["t_bad"], quarantined=["t_q"], exit_code=1)
        rc_fail, txt_fail = merge_shards(sdir, 2, exclude_file=exc_file, required_file=req_file)
        ok(rc_fail == 1 and "t_bad" in txt_fail, "merge_shards catches failed test")
        # Unexpected skip fails closed even if exit_code was forced 0.
        write_shard(1, 2, passed=["t3"], skipped=["t_skip"], quarantined=["t_q"], exit_code=0)
        rc_skip, txt_skip = merge_shards(sdir, 2, exclude_file=exc_file, required_file=req_file)
        ok(rc_skip == 1 and "t_skip" in txt_skip, "merge_shards catches unexpected skip")

    # Default CTEST_PARALLEL_LEVEL and --fast source-lint filtering.
    ok(default_ctest_parallel("synthetic", {}, cpu_count=16) == "12", "synthetic defaults to capped 12 on 16-thread host")
    ok(default_ctest_parallel("synthetic", {}, cpu_count=4) == "4", "synthetic defaults to 4 on 4-thread host")
    ok(default_ctest_parallel("synthetic", {"CTEST_PARALLEL_LEVEL": "6"}, cpu_count=16) == "6",
       "explicit CTEST_PARALLEL_LEVEL wins")
    ok(default_ctest_parallel("retail", {}, cpu_count=16) == "16", "retail defaults to full core count")
    ok(default_ctest_parallel("retail", {"ALAMO_RETAIL_JOBS": "10", "CTEST_PARALLEL_LEVEL": "8"}, cpu_count=16) == "10",
       "ALAMO_RETAIL_JOBS wins for retail")
    ok(is_fast_skipped_lint("alamo_dev_selftest") and is_fast_skipped_lint("alamo_injected_quarantine"),
       "selftests and injected fixtures skipped in --fast")
    ok(not is_fast_skipped_lint("alamo_core_maintainability_lint"), "real lints stay active in --fast")

    selftest_crashes(ok)
    selftest_evidence(ok)

    for b in bad:
        print("test_suite selftest FAIL: " + b)
    if bad:
        return 1
    print("test_suite selftest: ok")
    return 0


if __name__ == "__main__":
    if os.name == "nt":
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import dev_job
        dev_job.start()
    if "--build" in sys.argv:
        _BUILD[0] = os.path.abspath(sys.argv[sys.argv.index("--build") + 1])
    sys.exit(main(sys.argv[1:]))
