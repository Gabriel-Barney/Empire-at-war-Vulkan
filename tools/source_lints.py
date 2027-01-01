#!/usr/bin/env python3
"""Cross-platform parallel runner for the repo's pure Python source-tree lints and selftests.

  python3 -I tools/source_lints.py [--jobs N] [--root PATH] [--json PATH] [--only NAME ...]
  python3 -I tools/source_lints.py --selftest

Runs every entry listed in tests/source_lints.txt in parallel, each in its own isolated temporary directory and with
the synthetic suite's clean environment (no game data, Vulkan drivers hidden). Uses persistent worker processes with a
shared read-only repository scan/text cache (tools/lint/repo_cache.py), falling back to a fresh subprocess for entries
that require interpreter-level isolation. Standard library only.
"""

from __future__ import annotations

import argparse
from collections.abc import Mapping
from concurrent.futures import ProcessPoolExecutor, as_completed
import contextlib
import io
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import time
import traceback
import unittest

ROOT = Path(__file__).resolve().parent.parent
CREATION_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)
MAX_WORKERS = 8

# Exact Python invocations matching CTest in engine/core, engine/objects, engine/lua, engine/apps, engine/apps/game,
# and tools/parity. Kept 1:1 with tests/source_lints.txt (checked by --selftest).
SOURCE_LINTS: dict[str, list[str]] = {
    "alamo_behaviour_check_selftest": ["-I", "{root}/tools/goldens/behaviour_check.py", "selftest"],
    "alamo_bench_compare_tool": ["-I", "{root}/tools/benchmark/test_compare_results.py", "{workdir}/bench_compare"],
    "alamo_bench_measure_latency_e_tool": ["-I", "{root}/tools/benchmark/test_measure_latency_e.py"],
    "alamo_bench_space_reference_tool": ["-I", "{root}/tools/benchmark/test_space_reference.py"],
    "alamo_bench_worker_sweep_tool": ["-I", "{root}/tools/benchmark/test_worker_sweep.py", "{workdir}/bench_worker_sweep"],
    "alamo_build_report_selftest": ["-I", "{root}/tools/build_report.py", "selftest"],
    "alamo_claude_hooks_selftest": ["-I", "{root}/tools/claude_hooks.py", "selftest"],
    "alamo_core_doc_refs_lint": ["-I", "{root}/tools/lint/check_doc_refs.py", "--root", "{root}"],
    "alamo_core_doc_refs_lint_selftest": ["-I", "{root}/tools/lint/check_doc_refs.py", "--selftest"],
    "alamo_core_frame_casts_lint": ["-I", "{root}/tools/lint/check_frame_casts.py", "--root", "{root}"],
    "alamo_core_frame_casts_lint_selftest": ["-I", "{root}/tools/lint/check_frame_casts.py", "--selftest"],
    "alamo_core_limits_lint": ["-I", "{root}/tools/lint/check_limits.py", "--engine", "{root}/engine"],
    "alamo_core_limits_lint_selftest": ["-I", "{root}/tools/lint/check_limits.py", "--selftest"],
    "alamo_core_maintainability_lint": ["-I", "{root}/tools/lint/check_maintainability.py"],
    "alamo_core_maintainability_lint_selftest": ["-I", "{root}/tools/lint/check_maintainability.py", "--selftest"],
    "alamo_core_mod_names_lint": ["-I", "{root}/tools/lint/check_mod_names.py", "--engine", "{root}/engine"],
    "alamo_core_mod_names_lint_selftest": ["-I", "{root}/tools/lint/check_mod_names.py", "--selftest"],
    "alamo_core_mod_system_lint": ["-I", "{root}/tools/lint/check_mod_system.py", "--root", "{root}"],
    "alamo_core_mod_system_lint_selftest": ["-I", "{root}/tools/lint/check_mod_system.py", "--selftest"],
    "alamo_core_sim_math_lint": ["-I", "{root}/tools/lint/check_sim_math.py", "--root", "{root}"],
    "alamo_core_sim_math_lint_selftest": ["-I", "{root}/tools/lint/check_sim_math.py", "--selftest"],
    "alamo_core_sim_scope_selftest": ["-I", "{root}/tools/lint/sim_scope.py", "--selftest"],
    "alamo_core_simulation_paths_lint": ["-I", "{root}/tools/lint/check_simulation_paths.py", "--root", "{root}"],
    "alamo_core_simulation_paths_lint_selftest": ["-I", "{root}/tools/lint/check_simulation_paths.py", "--selftest"],
    "alamo_core_stderr_lint": ["-I", "{root}/tools/lint/check_stderr.py"],
    "alamo_core_stderr_lint_selftest": ["-I", "{root}/tools/lint/check_stderr.py", "--selftest"],
    "alamo_core_ui_text_lint": ["-I", "{root}/tools/lint/check_ui_text.py", "--engine", "{root}/engine"],
    "alamo_core_ui_text_lint_selftest": ["-I", "{root}/tools/lint/check_ui_text.py", "--selftest"],
    "alamo_game_host_reads_lint": ["-I", "{root}/tools/lint/check_game_host_reads.py", "--root", "{root}"],
    "alamo_game_host_reads_lint_selftest": ["-I", "{root}/tools/lint/check_game_host_reads.py", "--selftest"],
    "alamo_goldens_bench_scenarios_selftest": ["-I", "{root}/tools/goldens/bench_scenarios.py", "--selftest"],
    "alamo_goldens_convert_selftest": ["-I", "{root}/tools/goldens/convert_goldens.py", "--selftest"],
    "alamo_goldens_mod_golden_selftest": ["-I", "{root}/tools/goldens/mod_golden.py", "--selftest"],
    "alamo_injected_evidence": ["-I", "{root}/tools/injected_failures.py", "evidence"],
    "alamo_injected_quarantine": ["-I", "{root}/tools/injected_failures.py", "quarantine"],
    "alamo_injected_wrong_result": ["-I", "{root}/tools/injected_failures.py", "wrong-result"],
    "alamo_land_selftest": ["-I", "{root}/tools/land.py", "selftest"],
    "alamo_landing_gate_selftest": ["-I", "{root}/tools/landing_gate.py", "selftest"],
    "alamo_lua_retail_returns_selftest": ["-I", "{root}/engine/lua/tools/gen_retail_returns.py", "--selftest"],
    "alamo_nightly_record_selftest": ["-I", "{root}/tools/nightly_record.py", "selftest"],
    "alamo_objects_reader_sites_check": ["-I", "{root}/engine/objects/tools/gen_reader_sites.py", "--check"],
    "alamo_objects_reader_sites_selftest": ["-I", "{root}/engine/objects/tools/gen_reader_sites.py", "--selftest"],
    "alamo_objects_tag_ledger_lint": ["-I", "{root}/tools/lint/check_tag_ledger.py"],
    "alamo_objects_tag_ledger_lint_selftest": ["-I", "{root}/tools/lint/check_tag_ledger.py", "--selftest"],
    "alamo_objects_tag_reads_lint": ["-I", "{root}/tools/lint/check_tag_reads.py"],
    "alamo_objects_tag_reads_lint_selftest": ["-I", "{root}/tools/lint/check_tag_reads.py", "--selftest"],
    "alamo_package_smoke_selftest": ["-I", "{root}/tools/package_smoke.py", "selftest"],
    "alamo_pr_cache_selftest": ["-I", "{root}/tools/pr_cache.py", "selftest"],
    "alamo_prune_slim_selftest": ["-I", "{root}/toolchain/prune_slim.py", "selftest"],
    "alamo_roadmap_flow_selftest": ["-I", "{root}/tools/roadmap_flow.py", "selftest"],
    "alamo_sim_ai_orders_lint": ["-I", "{root}/tools/lint/check_ai_orders.py"],
    "alamo_sim_ai_orders_lint_selftest": ["-I", "{root}/tools/lint/check_ai_orders.py", "--selftest"],
    "alamo_sim_battle_ledger_lint": ["-I", "{root}/tools/lint/check_battle_ledger.py"],
    "alamo_sim_battle_ledger_lint_selftest": ["-I", "{root}/tools/lint/check_battle_ledger.py", "--selftest"],
    "alamo_sim_lane_hooks_lint": ["-I", "{root}/tools/lint/check_lane_hooks.py"],
    "alamo_sim_lane_hooks_lint_selftest": ["-I", "{root}/tools/lint/check_lane_hooks.py", "--selftest"],
    "alamo_skills_check": ["-I", "{root}/tools/skills.py", "check"],
    "alamo_skills_selftest": ["-I", "{root}/tools/skills.py", "selftest"],
    "alamo_source_lints_selftest": ["-I", "{root}/tools/source_lints.py", "--selftest"],
    "alamo_test_suite_selftest": ["-I", "{root}/tools/test_suite.py", "--selftest"],
    "parity_autoresolve_selftest": ["-I", "{root}/tools/parity/autoresolve_check.py", "selftest"],
    "parity_harness_selftest": ["-I", "{root}/tools/parity/parity_harness.py", "selftest"],
    "parity_mod_refs_selftest": ["-I", "{root}/tools/parity/mod_refs.py", "selftest"],
}

# Entries that require a fresh Python interpreter (Windows job objects, sys.executable invocations, or testing this runner).
SUBPROCESS_ONLY: frozenset[str] = frozenset({
    "alamo_claude_hooks_selftest",
    "alamo_injected_evidence",
    "alamo_injected_quarantine",
    "alamo_injected_wrong_result",
    "alamo_landing_gate_selftest",
    "alamo_pr_cache_selftest",
    "alamo_source_lints_selftest",
    "alamo_test_suite_selftest",
    "parity_mod_refs_selftest",
})

# Longest-running entries are scheduled first to avoid a tail straggler across workers.
_PRIORITY_ORDER: tuple[str, ...] = (
    "alamo_injected_evidence",
    "alamo_injected_quarantine",
    "alamo_injected_wrong_result",
    "alamo_landing_gate_selftest",
    "alamo_core_maintainability_lint",
    "alamo_core_sim_math_lint",
    "alamo_sim_battle_ledger_lint_selftest",
    "alamo_core_frame_casts_lint",
    "alamo_objects_tag_ledger_lint",
    "alamo_objects_reader_sites_selftest",
    "alamo_core_doc_refs_lint",
    "alamo_objects_tag_reads_lint",
    "parity_harness_selftest",
    "alamo_sim_battle_ledger_lint",
)
_PRIORITY_RANK: dict[str, int] = {name: i for i, name in enumerate(_PRIORITY_ORDER)}


def load_list(path: Path) -> list[str]:
    """Return the first whitespace-delimited token from each non-empty, non-comment line."""
    entries: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        head = line.split("#", 1)[0].strip()
        if head:
            entries.append(head.split()[0])
    return entries


def format_command(args: list[str], root: Path, workdir: Path, python_exe: str = sys.executable) -> list[str]:
    """Expand {root}/{workdir} placeholders and prepend the interpreter with -B to avoid .pyc races."""
    return [python_exe, "-B", *(a.format(root=str(root), workdir=str(workdir)) for a in args)]


def script_path_of(args: list[str], root: Path) -> Path:
    """Return the .py script path referenced by an entry in SOURCE_LINTS."""
    for arg in args:
        if arg.endswith(".py"):
            return Path(arg.format(root=str(root), workdir=""))
    raise ValueError(f"no .py script in {args!r}")


def worker_env(workdir: Path, base_env: Mapping[str, str] | None = None) -> dict[str, str]:
    """Build an isolated synthetic-suite environment pointing TEMP/TMP/TMPDIR at workdir."""
    env = dict(os.environ if base_env is None else base_env)
    tmp = str(workdir)
    env["TEMP"] = tmp
    env["TMP"] = tmp
    env["TMPDIR"] = tmp
    for key in ("ALAMO_FOC_DATA", "ALAMO_EAW_DATA", "ALAMO_Q2_TRACES"):
        env.pop(key, None)
    env["VK_LOADER_DRIVERS_DISABLE"] = "*"
    return env


def run_one(name: str, args: list[str], root: Path) -> tuple[str, int, float, str]:
    """Run one source lint in a fresh subprocess with its own temporary directory."""
    t0 = time.monotonic()
    with tempfile.TemporaryDirectory(prefix=f"alamo_lint_{name}_") as td:
        workdir = Path(td)
        cmd = format_command(args, root, workdir)
        proc = subprocess.run(
            cmd,
            cwd=str(root),
            env=worker_env(workdir),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            creationflags=CREATION_FLAGS,
        )
    return name, proc.returncode, time.monotonic() - t0, proc.stdout


def _enable_repo_cache(root: Path) -> None:
    lint_dir = str(root / "tools" / "lint")
    if os.path.isdir(lint_dir):
        if lint_dir not in sys.path:
            sys.path.insert(0, lint_dir)
        try:
            import repo_cache  # type: ignore[import-not-found]
            repo_cache.enable(root)
        except ImportError:
            pass


def _worker_init(root_str: str) -> None:
    sys.dont_write_bytecode = True
    _enable_repo_cache(Path(root_str))


def _evict_task_modules(before_modules: set[str], root_norm_sep: str) -> None:
    """Remove repo-local modules imported during a task while keeping stdlib and repo_cache warm."""
    keep = {"repo_cache", "__main__", "__mp_main__"}
    for mod_name in list(sys.modules):
        if mod_name in before_modules or mod_name in keep:
            continue
        mod = sys.modules.get(mod_name)
        mod_file = getattr(mod, "__file__", None)
        if mod_file and os.path.normcase(os.path.abspath(mod_file)).startswith(root_norm_sep):
            sys.modules.pop(mod_name, None)


def _expand_script_argv(args: list[str], root: Path, workdir: Path) -> list[str]:
    expanded = [a.format(root=str(root), workdir=str(workdir)) for a in args]
    i = 0
    while i < len(expanded) and expanded[i] in ("-I", "-B"):
        i += 1
    if i >= len(expanded):
        raise ValueError(f"no script in {args!r}")
    return expanded[i:]


def run_one_in_process(name: str, args: list[str], root: Path) -> tuple[str, int, float, str]:
    """Run one source lint in-process inside a persistent worker with per-task isolation."""
    t0 = time.monotonic()
    root_norm_sep = os.path.normcase(str(root)) + os.sep
    saved_env = dict(os.environ)
    saved_cwd = os.getcwd()
    saved_argv = list(sys.argv)
    saved_path = list(sys.path)
    before_modules = set(sys.modules)
    buf = io.StringIO()
    rc = 0
    with tempfile.TemporaryDirectory(prefix=f"alamo_lint_{name}_") as td:
        workdir = Path(td)
        script_argv = _expand_script_argv(args, root, workdir)
        script = script_argv[0]
        script_dir = str(Path(script).resolve().parent)
        try:
            env = worker_env(workdir, saved_env)
            os.environ.clear()
            os.environ.update(env)
            tempfile.tempdir = None
            os.chdir(str(root))
            sys.argv = script_argv
            sys.path = [script_dir] + [p for p in saved_path if p != script_dir]
            with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
                try:
                    runpy.run_path(script, run_name="__main__")
                except SystemExit as exc:
                    code = exc.code
                    if code is None:
                        rc = 0
                    elif isinstance(code, int):
                        rc = code
                    else:
                        buf.write(f"{code}\n")
                        rc = 1
                except BaseException:
                    traceback.print_exc(file=buf)
                    rc = 1
        finally:
            os.chdir(saved_cwd)
            os.environ.clear()
            os.environ.update(saved_env)
            tempfile.tempdir = None
            sys.argv = saved_argv
            sys.path = saved_path
            _evict_task_modules(before_modules, root_norm_sep)
    return name, rc, time.monotonic() - t0, buf.getvalue()


def _worker_task(name: str, args: list[str], root_str: str, use_subprocess: bool) -> tuple[str, int, float, str]:
    root = Path(root_str)
    if use_subprocess:
        return run_one(name, args, root)
    return run_one_in_process(name, args, root)


def parse_only(raw_only: list[list[str]] | None, known: Mapping[str, list[str]]) -> list[str]:
    """Flatten repeatable/comma-separated --only values and validate against `known`."""
    if not raw_only:
        return list(known.keys())
    selected: list[str] = []
    seen: set[str] = set()
    unknown: list[str] = []
    for group in raw_only:
        for item in group:
            for token in item.split(","):
                name = token.strip()
                if not name:
                    continue
                if name not in known:
                    unknown.append(name)
                elif name not in seen:
                    seen.add(name)
                    selected.append(name)
    if unknown:
        raise ValueError(f"unknown source lint entry: {', '.join(unknown)}")
    if not selected:
        raise ValueError("--only selected no source lint entries")
    return selected


def write_results_json(path: Path, results: Mapping[str, tuple[int, float, str]]) -> None:
    payload = {
        name: {
            "status": "passed" if rc == 0 else "failed",
            "exit_code": rc,
            "seconds": round(secs, 4),
            "out": out,
        }
        for name, (rc, secs, out) in sorted(results.items())
    }
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def run_all(
    root: Path,
    jobs: int,
    only: list[str] | None = None,
    json_path: Path | None = None,
    *,
    entries: Mapping[str, list[str]] | None = None,
    subprocess_only: frozenset[str] = SUBPROCESS_ONLY,
    force_subprocess: bool = False,
) -> int:
    """Run selected entries in parallel and print a concise summary."""
    table = SOURCE_LINTS if entries is None else entries
    names = list(table.keys()) if only is None else list(only)
    scheduled = sorted(names, key=lambda n: (_PRIORITY_RANK.get(n, len(_PRIORITY_ORDER)), n))
    t0 = time.monotonic()
    results: dict[str, tuple[int, float, str]] = {}
    total = len(scheduled)
    worker_count = min(max(1, jobs), MAX_WORKERS, max(1, total))

    if worker_count <= 1 or total <= 1:
        sys.dont_write_bytecode = True
        was_cache_enabled = False
        if not force_subprocess:
            lint_dir = str(root / "tools" / "lint")
            if lint_dir not in sys.path:
                sys.path.insert(0, lint_dir)
            import repo_cache  # type: ignore[import-not-found]
            was_cache_enabled = repo_cache.is_enabled()
            _enable_repo_cache(root)
        try:
            for name in scheduled:
                use_sub = force_subprocess or name in subprocess_only
                _, rc, secs, out = _worker_task(name, table[name], str(root), use_sub)
                results[name] = (rc, secs, out)
        finally:
            if not force_subprocess and not was_cache_enabled:
                repo_cache.disable()
    else:
        with ProcessPoolExecutor(
            max_workers=worker_count,
            initializer=_worker_init,
            initargs=(str(root),),
        ) as pool:
            futures = {
                pool.submit(_worker_task, name, table[name], str(root), force_subprocess or name in subprocess_only): name
                for name in scheduled
            }
            for fut in as_completed(futures):
                name, rc, secs, out = fut.result()
                results[name] = (rc, secs, out)

    if json_path is not None:
        write_results_json(json_path, results)

    elapsed = time.monotonic() - t0
    failures = [(name, rc, secs, out) for name, (rc, secs, out) in results.items() if rc != 0]
    passed = total - len(failures)
    if failures:
        for name, rc, secs, out in sorted(failures):
            print(f"FAIL {name} (exit {rc}, {secs:.2f}s):")
            if out.strip():
                print(out.rstrip())
        print(f"{passed}/{total} passed, {len(failures)} failed in {elapsed:.2f}s")
        return 1
    print(f"{passed}/{total} passed in {elapsed:.2f}s")
    return 0


def selftest(root: Path) -> int:
    """Verify manifest parity, script existence, worker isolation, --only, and --json."""

    class SourceLintsTests(unittest.TestCase):
        def test_manifest_matches_command_table(self) -> None:
            entries = load_list(root / "tests" / "source_lints.txt")
            self.assertEqual(len(entries), len(set(entries)), "duplicate entry in tests/source_lints.txt")
            self.assertEqual(entries, sorted(entries), "tests/source_lints.txt must be sorted alphabetically")
            self.assertEqual(set(entries), set(SOURCE_LINTS.keys()), "tests/source_lints.txt and SOURCE_LINTS differ")
            self.assertEqual(list(SOURCE_LINTS.keys()), sorted(SOURCE_LINTS.keys()), "SOURCE_LINTS must be sorted")
            self.assertTrue(SUBPROCESS_ONLY.issubset(SOURCE_LINTS.keys()), "SUBPROCESS_ONLY names unknown entries")

        def test_manifest_subset_of_required_synthetic(self) -> None:
            lints = set(load_list(root / "tests" / "source_lints.txt"))
            required = set(load_list(root / "tests" / "required_synthetic.txt"))
            missing = sorted(lints - required)
            self.assertEqual(missing, [], f"missing from tests/required_synthetic.txt: {missing}")

        def test_scripts_exist(self) -> None:
            for name, args in SOURCE_LINTS.items():
                path = script_path_of(args, root)
                self.assertTrue(path.is_file(), f"{name}: script not found: {path}")

        def test_load_list_ignores_comments_and_trailing_tokens(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                p = Path(td) / "list.txt"
                p.write_text("# header\n\n  alpha  # inline\nbeta slow\ngamma\n", encoding="utf-8")
                self.assertEqual(load_list(p), ["alpha", "beta", "gamma"])

        def test_format_command_and_worker_env(self) -> None:
            fake_root = Path("/repo")
            fake_work = Path("/tmp/w1")
            cmd = format_command(["-I", "{root}/tools/a.py", "{workdir}/out"], fake_root, fake_work, python_exe="py")
            self.assertEqual(cmd, ["py", "-B", "-I", f"{fake_root}/tools/a.py", f"{fake_work}/out"])
            for name, args in SOURCE_LINTS.items():
                self.assertNotIn("-B", args, f"{name}: -B is prepended uniformly by format_command")
            env = worker_env(
                fake_work,
                {"PATH": "/bin", "ALAMO_FOC_DATA": "/foc", "ALAMO_EAW_DATA": "/eaw", "ALAMO_Q2_TRACES": "/tr"},
            )
            self.assertEqual(env["TEMP"], str(fake_work))
            self.assertEqual(env["TMP"], str(fake_work))
            self.assertEqual(env["TMPDIR"], str(fake_work))
            self.assertEqual(env["VK_LOADER_DRIVERS_DISABLE"], "*")
            for key in ("ALAMO_FOC_DATA", "ALAMO_EAW_DATA", "ALAMO_Q2_TRACES"):
                self.assertNotIn(key, env)

        def test_parse_only(self) -> None:
            known = {"a": [], "b": [], "c": []}
            self.assertEqual(parse_only(None, known), ["a", "b", "c"])
            self.assertEqual(parse_only([["c,a"], ["b", "a"]], known), ["c", "a", "b"])
            with self.assertRaises(ValueError):
                parse_only([["a", "missing"]], known)
            with self.assertRaises(ValueError):
                parse_only([[","]], known)

        def test_in_process_isolation_worker_pool_and_json(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fake_root = Path(td) / "repo"
                (fake_root / "scripts").mkdir(parents=True)
                ok_script = fake_root / "scripts" / "ok.py"
                ok_script.write_text(
                    "import os, sys, tempfile\n"
                    "assert os.environ.get('VK_LOADER_DRIVERS_DISABLE') == '*'\n"
                    "assert 'ALAMO_FOC_DATA' not in os.environ\n"
                    "assert os.path.normcase(tempfile.gettempdir()) == os.path.normcase(os.environ['TEMP'])\n"
                    "os.environ['LEAKED_VAR'] = '1'\n"
                    "print('ok-arg=' + sys.argv[1])\n"
                    "sys.exit(0)\n",
                    encoding="utf-8",
                )
                fail_script = fake_root / "scripts" / "fail.py"
                fail_script.write_text(
                    "import os, sys\n"
                    "assert 'LEAKED_VAR' not in os.environ\n"
                    "print('boom', file=sys.stderr)\n"
                    "sys.exit(3)\n",
                    encoding="utf-8",
                )
                entries = {
                    "ok_inproc": ["-I", "{root}/scripts/ok.py", "{workdir}/out"],
                    "fail_inproc": ["-I", "{root}/scripts/fail.py"],
                    "ok_subproc": ["-I", "{root}/scripts/ok.py", "{workdir}/sub"],
                }
                json_out = Path(td) / "results.json"
                saved_foc = os.environ.get("ALAMO_FOC_DATA")
                os.environ["ALAMO_FOC_DATA"] = "/should-be-hidden"
                try:
                    # Sequential in-process check verifies env restoration between consecutive tasks.
                    _, rc1, _, out1 = run_one_in_process("ok_inproc", entries["ok_inproc"], fake_root)
                    _, rc2, _, out2 = run_one_in_process("fail_inproc", entries["fail_inproc"], fake_root)
                    self.assertEqual(rc1, 0, out1)
                    self.assertIn("ok-arg=", out1)
                    self.assertEqual(rc2, 3, out2)
                    self.assertIn("boom", out2)
                    self.assertNotIn("LEAKED_VAR", os.environ)
                    self.assertEqual(os.environ.get("ALAMO_FOC_DATA"), "/should-be-hidden")

                    # Parallel worker pool + subprocess fallback + --only + --json.
                    buf = io.StringIO()
                    with contextlib.redirect_stdout(buf):
                        rc = run_all(
                            fake_root,
                            jobs=2,
                            only=["ok_inproc", "fail_inproc", "ok_subproc"],
                            json_path=json_out,
                            entries=entries,
                            subprocess_only=frozenset({"ok_subproc"}),
                        )
                    self.assertEqual(rc, 1)
                    data = json.loads(json_out.read_text(encoding="utf-8"))
                    self.assertEqual(set(data.keys()), {"ok_inproc", "fail_inproc", "ok_subproc"})
                    self.assertEqual(data["ok_inproc"]["status"], "passed")
                    self.assertEqual(data["ok_inproc"]["exit_code"], 0)
                    self.assertEqual(data["ok_subproc"]["status"], "passed")
                    self.assertEqual(data["fail_inproc"]["status"], "failed")
                    self.assertEqual(data["fail_inproc"]["exit_code"], 3)
                    self.assertIn("boom", data["fail_inproc"]["out"])
                finally:
                    if saved_foc is None:
                        os.environ.pop("ALAMO_FOC_DATA", None)
                    else:
                        os.environ["ALAMO_FOC_DATA"] = saved_foc

        def test_repo_cache_ignores_external_temp_dirs(self) -> None:
            lint_dir = str(root / "tools" / "lint")
            if lint_dir not in sys.path:
                sys.path.insert(0, lint_dir)
            import repo_cache  # type: ignore[import-not-found]
            was_enabled = repo_cache.is_enabled()
            repo_cache.enable(root)
            try:
                with tempfile.TemporaryDirectory() as td:
                    p = Path(td) / "a.cpp"
                    p.write_text("v1", encoding="utf-8")
                    self.assertEqual(repo_cache.read_text(p), "v1")
                    p.write_text("v2", encoding="utf-8")
                    self.assertEqual(repo_cache.read_text(p), "v2")
                    self.assertEqual(repo_cache.walk_files(td, "", (), {".cpp"}), [p])
            finally:
                if not was_enabled:
                    repo_cache.disable()

        def test_repo_cache_ignores_the_build_folder(self) -> None:
            # dev.cmd points TEMP at build/tmp/<run>, so fixtures are written inside the checkout.
            lint_dir = str(root / "tools" / "lint")
            if lint_dir not in sys.path:
                sys.path.insert(0, lint_dir)
            import repo_cache  # type: ignore[import-not-found]
            was_enabled = repo_cache.is_enabled()
            with tempfile.TemporaryDirectory() as td:
                source, fixture = Path(td) / "engine" / "a.cpp", Path(td) / "build" / "tmp" / "run" / "a.cpp"
                for p in (source, fixture):
                    p.parent.mkdir(parents=True)
                    p.write_text("v1", encoding="utf-8")
                repo_cache.enable(td)
                try:
                    for p in (source, fixture):
                        self.assertEqual(repo_cache.read_text(p), "v1")
                        self.assertEqual(repo_cache.walk_files(p.parent, "", (), {".cpp"}), [p])
                        p.write_text("v2", encoding="utf-8")
                        (p.parent / "b.cpp").write_text("", encoding="utf-8")
                    self.assertEqual(repo_cache.read_text(source), "v1", "source files are cached")
                    self.assertEqual(repo_cache.read_text(fixture), "v2")
                    self.assertEqual(len(repo_cache.walk_files(source.parent, "", (), {".cpp"})), 1)
                    self.assertEqual(len(repo_cache.walk_files(fixture.parent, "", (), {".cpp"})), 2)
                finally:
                    repo_cache.enable(root)
                    if not was_enabled:
                        repo_cache.disable()

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(SourceLintsTests)
    return 0 if unittest.TextTestRunner().run(suite).wasSuccessful() else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="verify manifest parity and runner helpers")
    parser.add_argument(
        "--jobs",
        "-j",
        type=int,
        default=os.cpu_count() or 4,
        help="number of parallel worker processes (default: CPU count, capped for cache reuse)",
    )
    parser.add_argument("--root", type=Path, default=ROOT, help="repository root directory")
    parser.add_argument("--json", type=Path, default=None, help="write per-entry results JSON to this path")
    parser.add_argument(
        "--only",
        nargs="+",
        action="append",
        help="run only the named source lint entries (repeatable or comma-separated)",
    )
    parser.add_argument(
        "--subprocess",
        action="store_true",
        help="force fresh subprocesses for every entry (diagnostic fallback)",
    )
    args = parser.parse_args(argv)
    root = args.root.resolve()
    if args.selftest:
        return selftest(root)
    try:
        selected = parse_only(args.only, SOURCE_LINTS)
    except ValueError as exc:
        print(f"source_lints.py: {exc}", file=sys.stderr)
        return 2
    return run_all(root, args.jobs, only=selected, json_path=args.json, force_subprocess=args.subprocess)


if __name__ == "__main__":
    sys.exit(main())
