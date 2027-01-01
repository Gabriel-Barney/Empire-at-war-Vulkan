#!/usr/bin/env python3
"""The development command behind dev.cmd (docs/DECISIONS.md "One development entry point").

  dev.cmd doctor [--engine-only] [--slim] toolchain, SDK, dependencies and game data, with remediation;
                                          warns when the shell is elevated (suppressed with --slim)
  dev.cmd configure [--preset P]          configure the preset's build tree (CMakePresets.json; default: fast)
  dev.cmd build [TARGET] [--preset P] [--reconfigure]
                                          build TARGET (default: everything), configuring only when needed
  dev.cmd build-objects primary|helper [--shard N] [--shards K] [--scope all|affected] [--base REF]
                                          compile one shard of the fast build's objects for CI
  dev.cmd check [--preset P] [--target T] [--quick] [--no-source-lints] [--skip-configure] [--reconfigure] [--test-shard i/T]
                                          build, then run the preset's tests:
                                            fast  build\\       suite synthetic (--quick: without slow tests;
                                                               --target T: only T and the tests named T*)
                                            debug  build\\debug\\  Debug build, suite synthetic
                                            package  build-package\\  the configuration dev.cmd package ships, suite
                                                     synthetic (then dev.cmd suite retail --preset package)
                                            full  build-full\\  fresh configure, clean build, suite all
                                            analyze  build-analyze\\  build, run clang-tidy, then fail on a
                                                     finding not in tests\\analyze_baseline.txt (no suite)
                                            asan  build-asan\\  build with AddressSanitizer and PDBs, suite
                                                  synthetic without the tests labelled no_asan
  dev.cmd test [--preset P] [CTEST ARGS]  run CTest on the preset's tree with any CTest options
  dev.cmd suite [NAME] [--preset P] [tools/test_suite.py options] [-- CTEST ARGS]
  dev.cmd package --commit SHA [--out DIR]
                                          build HEAD (it must be SHA, with a clean tree) in build-package\\ with
                                          PDBs, and Command Center with cargo (needs toolchain\\12_rust.cmd),
                                          and stage an internal package outside the checkout (default
                                          %LOCALAPPDATA%\\alamo-dev\\packages): alamo-<sha>\\ with MANIFEST.json and
                                          SHA256SUMS, alamo-<sha>.zip, and the PDBs in alamo-<sha>-pdb.zip
  dev.cmd train-profile [--scene NAME]    build a counting game in build-profile\\, play the training scenes and write
                                          cmake\\package.profdata, which dev.cmd package optimises with. Needs
                                          ALAMO_FOC_DATA, ALAMO_EAW_DATA and Thrawn's Revenge (Steam Workshop).
                                          --scene (repeatable) tries single scenes and leaves that file alone
  dev.cmd build-report [--preset P] [--top N] [--json FILE]
                                          where the preset tree's last build spent its time, from its .ninja_log:
                                          wall and CPU time, compile / link / archive, the costliest targets and
                                          files (tools\\build_report.py)
  dev.cmd crashes [FOLDER]                the crash, hang and GPU-loss reports of a folder, one line per fault, newest
                                          first (default: ALAMO_CRASHDUMP_DIR, else %LOCALAPPDATA%\\alamo\\crashes); only
                                          reads the folder
  dev.cmd launcher | launcher-test        build (and stage into build\\bin\\) or test the Rust Command Center launcher
  dev.cmd ab COMMAND [OPTIONS]            start retail|port, status, snap, stop, list-monitors, refs, extract-video, compare, verify
  dev.cmd retail-tr | port-tr [OPTIONS]   A/B shortcuts, defaulting to Thrawn's Revenge
  dev.cmd play [--preset P] [--build] [-- COMMAND-CENTER ARGS]
                                          launch Command Center from <preset>\\bin\\ against its alamo_game.exe
                                          (builds missing game/launcher binaries first, or always with --build)
  dev.cmd sync [--no-build] [--preset P]  fast-forward local main to origin/main and rebuild build\\bin\\
                                          (alamo_game, alamo_mod_check, Play.exe and command-center.exe)
  dev.cmd land [PR] [--no-build | --build] [--fix-main]
                                          wait for the pull request's landing run, squash-merge the checked head and
                                          sync main; refuses when main has since changed the same code files
                                          (tools\\land.py)
  dev.cmd worktree take BRANCH [--for TASK] | release [N] | status | audit
                                          a few permanent worktrees that keep their build trees between tasks
                                          (tools\\worktree_pool.py; docs/DEVELOPMENT.md "Worktree pool")
  dev.cmd selftest                        this script's own unit tests

check, test and suite run their tests inside one of the machine's test slots, and every build of more than a few steps
takes a build slot (tools\\test_slots.py, ALAMO_TEST_SLOTS, ALAMO_BUILD_SLOTS; docs/DEVELOPMENT.md "Test slots"): a job
that finds none free waits and says which job it waits for.

dev.cmd loads dev.local.cmd (machine settings such as ALAMO_FOC_DATA) and passes every argument here unchanged.
Arguments reach CMake, CTest and tools/test_suite.py as exact argument lists. cmd reads | & < > before this script
does, so the double quotes around such an argument must reach cmd: in cmd, dev.cmd test -R "^(a|b)$"; in PowerShell,
.\\dev.cmd test -R '"^(a|b)$"'.

Build and test output goes to the console and to build\\logs\\dev-<time>-<pid>-<command>.log. A failed step prints the step,
the first meaningful diagnostic, the toolchain and source identity, a reproduction command, the elapsed time and the
log path; build\\logs\\dev-last.json holds the same for CI and agents. Standard library only.
"""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # python -I omits the script's folder

# Frequent A/B calls avoid loading the build and test runners or opening a dev log per frame.
if __name__ == "__main__" and len(sys.argv) > 1 and sys.argv[1] in ("ab", "retail-tr", "port-tr"):
    import ab
    import dev_job

    options = ab.parse(sys.argv[1:])
    job = dev_job.start() if options.action not in ("status", "list-monitors", "stop") else None
    code = ab.main(options)
    if options.action == "start" and code == 0:
        dev_job.keep_launched_session(job)
    sys.exit(code)

import contextlib
import datetime
import difflib
import glob
import filecmp
from functools import partial
import hashlib
import io
import json
import re
import shutil
import subprocess
import tempfile
import time
import unittest
import zipfile

import dev_job  # noqa: E402
import test_slots  # noqa: E402
from test_suite import (Evidence, crash_lines, files_below, game_resources, is_link, parse_shard_spec,  # noqa: E402
                        read_crashes, say, shown_path)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLCHAIN = os.path.join(ROOT, "toolchain")
LLVM_VERSION = "22.1.8"  # toolchain\\14_llvm.cmd installs it
CCACHE_VERSION = "4.14.4"  # toolchain\\15_ccache.cmd installs it
LLVM = os.path.join(TOOLCHAIN, f"llvm-{LLVM_VERSION}")
CMAKE_TOOLCHAIN = os.path.join(ROOT, "cmake", "clang-cl.cmake")
PRESETS_FILE = os.path.join(ROOT, "CMakePresets.json")
DEFAULT_PRESET = "fast"
LOG_DIR = os.path.join(ROOT, "build", "logs")
SMALL_BUILD_STEPS = 60  # a build this small does not wait for a build slot
run_captured = partial(subprocess.run, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)

# First meaningful diagnostic, most specific first.
_DIAG = [
    re.compile(r"\(\d+,\d+\): (fatal )?error: |^lld-link: error: "),  # clang-cl, lld-link
    re.compile(r"\berror (C|LNK|RC|D)\d{4}\b"),
    re.compile(r"\bfatal error\b", re.I),
    re.compile(r"^CMake Error\b"),
    re.compile(r"^\s*(FAIL|FAILED)\b[: ]"),
    re.compile(r"\*\*\*(Failed|Timeout|Exception)"),
    re.compile(r"^Total: .*(\b[1-9]\d* failed|required entries missing)"),
    re.compile(r"^Traceback \(most recent call last\)"),
    re.compile(r"(^|\s)error[: ]", re.I),
]


class StepFailed(Exception):
    def __init__(self, step: str, code: int, lines: list[str], remediation: str = ""):
        super().__init__(step)
        self.step, self.code, self.lines, self.remediation = step, code, lines, remediation


def first_diagnostic(lines: list[str]) -> str:
    for pat in _DIAG:
        for line in lines:
            if pat.search(line):
                return line.strip()
    tail = [line.strip() for line in lines if line.strip()]
    return tail[-1] if tail else "(no output)"


# ------------------------------------------------------------------------------------------------- presets

def load_presets(path: str = PRESETS_FILE) -> dict[str, str]:
    """Visible configure preset name -> absolute build directory."""
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    by_name = {p["name"]: p for p in data.get("configurePresets", [])}

    def binary_dir(p: dict) -> str | None:
        if "binaryDir" in p:
            return p["binaryDir"]
        for parent in ([p["inherits"]] if isinstance(p.get("inherits"), str) else p.get("inherits", [])):
            d = binary_dir(by_name[parent])
            if d:
                return d
        return None

    out = {}
    for name, p in by_name.items():
        d = binary_dir(p)
        if p.get("hidden") or not d:
            continue
        out[name] = os.path.normpath(d.replace("${sourceDir}", ROOT))
    return out


def take_preset(args: list[str]) -> tuple[str, list[str]]:
    """Removes a leading --preset P (or --preset=P) and returns (preset, remaining args)."""
    if args and args[0] == "--preset":
        if len(args) < 2:
            raise SystemExit("dev.cmd: --preset needs a name")
        return args[1], args[2:]
    if args and args[0].startswith("--preset="):
        return args[0].split("=", 1)[1], args[1:]
    return DEFAULT_PRESET, args


def build_dir(preset: str) -> str:
    presets = load_presets()
    if preset not in presets:
        raise SystemExit(f"dev.cmd: unknown preset '{preset}' (CMakePresets.json has: {', '.join(sorted(presets))})")
    return presets[preset]


# ------------------------------------------------------------------------------------------------- environment

def _find_key(env: dict, name: str) -> str:
    return next((k for k in env if k.upper() == name.upper()), name)


def _env_get(env: dict[str, str], name: str, default: str = "") -> str:
    return env.get(_find_key(env, name), default)


def _env_set(env: dict[str, str], name: str, value: str) -> None:
    env[_find_key(env, name)] = value


def _env_setdefault(env: dict[str, str], name: str, value: str) -> None:
    key = _find_key(env, name)
    if not env.get(key):
        env[key] = value


def _is_ci(env: dict[str, str] | None = None) -> bool:
    source = os.environ if env is None else env
    return _env_get(source, "GITHUB_ACTIONS").lower() == "true" or _env_get(source, "CI").lower() == "true"


def ensure_worktree_toolchain(root: str = ROOT) -> None:
    """In a linked worktree, auto-junction any missing toolchain folders and extracted\\ from the main checkout."""
    if not os.path.isfile(os.path.join(root, ".git")):
        return
    tc = os.path.join(root, "toolchain")
    if not os.path.isdir(tc):
        return
    main_root = os.environ.get("ALAMO_MAIN_ROOT", "").strip()
    if not main_root:
        p = run_captured(["git", "-C", root, "rev-parse", "--path-format=absolute", "--git-common-dir"], text=True)
        if p.returncode != 0 or not p.stdout.strip():
            return
        main_root = os.path.dirname(os.path.normpath(p.stdout.strip()))
    main_tc = os.path.join(main_root, "toolchain")
    if os.path.normcase(main_root) == os.path.normcase(root) or not os.path.isdir(main_tc):
        return
    try:
        import _winapi
    except ImportError:
        return
    for entry in os.scandir(main_tc):
        if entry.is_dir():
            dest = os.path.join(tc, entry.name)
            if not os.path.lexists(dest):
                with contextlib.suppress(OSError):
                    _winapi.CreateJunction(entry.path, dest)
    main_ext = os.path.join(main_root, "extracted")
    dest_ext = os.path.join(root, "extracted")
    if os.path.isdir(main_ext) and not os.path.lexists(dest_ext):
        with contextlib.suppress(OSError):
            _winapi.CreateJunction(main_ext, dest_ext)


def toolchain_scripts_hash(toolchain_dir: str = TOOLCHAIN) -> str:
    """Stable short hash of pinned toolchain setup scripts for CCACHE_COMPILERCHECK."""
    h = hashlib.sha256()
    paths: list[str] = []
    for ext in ("*.cmd", "*.sh", "*.py"):
        paths.extend(glob.glob(os.path.join(glob.escape(toolchain_dir), ext)))
    for path in sorted(paths):
        h.update(os.path.basename(path).lower().encode("utf-8"))
        h.update(b"\0")
        with contextlib.suppress(OSError), open(path, "rb") as f:
            h.update(f.read())
        h.update(b"\0")
    return h.hexdigest()[:16]


def use_local_ccache(preset: str, env: dict[str, str] | None = None, toolchain_dir: str = TOOLCHAIN) -> bool:
    """Whether to enable local cross-worktree ccache automatically (never alters hosted CI or analyze/package/profile)."""
    source = os.environ if env is None else env
    if _is_ci(source):
        return False
    if _env_get(source, "ALAMO_NO_CCACHE").strip().lower() in ("1", "true", "yes"):
        return False
    if preset in ("analyze", "package", "profile"):
        return False
    return os.path.isfile(os.path.join(toolchain_dir, f"ccache-{CCACHE_VERSION}", "bin", "ccache.exe"))


def apply_local_ccache(env: dict[str, str], preset: str, *, root: str = ROOT, toolchain_dir: str = TOOLCHAIN) -> dict[str, str]:
    """Configures local cross-worktree ccache environment variables on top of `env` when enabled."""
    if not use_local_ccache(preset, env, toolchain_dir):
        return env
    out = dict(env)
    _env_setdefault(out, "CMAKE_C_COMPILER_LAUNCHER", "ccache")
    _env_setdefault(out, "CMAKE_CXX_COMPILER_LAUNCHER", "ccache")
    if not _env_get(out, "CCACHE_DIR"):
        base = _env_get(out, "ProgramData") or _env_get(out, "LOCALAPPDATA") or tempfile.gettempdir()
        _env_set(out, "CCACHE_DIR", os.path.join(base, "alamo-dev", "ccache"))
    _env_set(out, "CCACHE_BASEDIR", root)
    _env_setdefault(out, "CCACHE_NOHASHDIR", "1")
    _env_setdefault(out, "CCACHE_DEPEND", "1")
    _env_setdefault(out, "CCACHE_MAXSIZE", "20G")
    _env_setdefault(out, "CCACHE_SLOPPINESS", "include_file_mtime,include_file_ctime,time_macros,pch_defines")
    _env_setdefault(out, "CCACHE_COMPILERCHECK", f"string:{toolchain_scripts_hash(toolchain_dir)}")
    return out


def _msvc_env_cache_path() -> str:
    return os.path.join(ROOT, "build", ".msvc_env_cache.json")


def _atomic_write_json(path: str, payload: dict) -> None:
    tmp = f"{path}.{os.getpid()}"
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(payload, f)
        os.replace(tmp, path)
    except OSError:
        with contextlib.suppress(OSError):
            os.remove(tmp)


def msvc_env() -> dict[str, str]:
    """The current environment plus toolchain\\msvc\\setup_x64.bat, the local CMake / Ninja and the venv."""
    raw_bat = os.path.join(TOOLCHAIN, "msvc", "setup_x64.bat")
    if not os.path.isfile(raw_bat):
        raise SystemExit(f"dev.cmd: {raw_bat} not found. Run toolchain\\2_setup.cmd (dev.cmd doctor lists what is missing).")
    # Resolve junctions so every worktree gets identical VCToolsInstallDir / INCLUDE / LIB paths for ccache.
    bat = os.path.realpath(raw_bat)
    st = os.stat(bat)
    cache_path = _msvc_env_cache_path()
    added: dict[str, str] | None = None
    path_prefix: list[str] | None = None
    with contextlib.suppress(OSError, ValueError, KeyError):
        with open(cache_path, encoding="utf-8") as f:
            cached = json.load(f)
        if (cached.get("bat") == bat and cached.get("mtime_ns") == st.st_mtime_ns
                and cached.get("size") == st.st_size
                and isinstance(cached.get("added"), dict) and isinstance(cached.get("path_prefix"), list)):
            added, path_prefix = cached["added"], cached["path_prefix"]
    if added is None or path_prefix is None:
        # Capture setup_x64.bat against a clean minimal baseline so pre-set INCLUDE/LIB in a VS shell never corrupt the cache.
        sys_root = os.environ.get("SystemRoot", r"C:\Windows")
        clean_path = os.pathsep.join([os.path.join(sys_root, "System32"), sys_root])
        clean_base = {
            "SystemRoot": sys_root,
            "COMSPEC": os.environ.get("COMSPEC", os.path.join(sys_root, "System32", "cmd.exe")),
            "PATH": clean_path,
        }
        p = run_captured(f'"{bat}" >nul && set', shell=True, env=clean_base)
        if p.returncode != 0:
            raise SystemExit(f"dev.cmd: {bat} failed:\n{p.stdout.decode('oem', 'replace')}{p.stderr.decode('oem', 'replace')}")
        captured: dict[str, str] = {}
        for line in p.stdout.decode("oem", "replace").splitlines():
            k, sep, v = line.partition("=")
            if sep and k:
                captured[k] = v
        clean_upper = {k.upper(): v for k, v in clean_base.items()}
        new_path = _env_get(captured, "PATH")
        added = {k: v for k, v in captured.items() if k.upper() != "PATH" and clean_upper.get(k.upper()) != v}
        clean_parts = {os.path.normcase(d) for d in clean_path.split(os.pathsep) if d}
        path_prefix = [d for d in new_path.split(os.pathsep) if d and os.path.normcase(d) not in clean_parts]
        _atomic_write_json(cache_path, {"bat": bat, "mtime_ns": st.st_mtime_ns, "size": st.st_size,
                                        "added": added, "path_prefix": path_prefix})
    env = dict(os.environ)
    for k, v in added.items():
        _env_set(env, k, v)
    path_key = _find_key(env, "PATH")
    extra = [
        os.path.join(TOOLCHAIN, "cmake", "bin"),
        os.path.join(TOOLCHAIN, "venv", "Scripts"),
        os.path.join(TOOLCHAIN, f"ccache-{CCACHE_VERSION}", "bin"),
    ]
    env[path_key] = os.pathsep.join([d for d in extra if os.path.isdir(d)] + [*path_prefix, env.get(path_key, "")])
    _env_set(env, "VSLANG", "1033")  # English compiler messages, so diagnostics match the patterns above
    return env


def resolve(cmd: list[str], env: dict[str, str] | None) -> list[str]:
    """Windows looks a bare program name up in this process's PATH, not the child's; look it up in the child's."""
    if not env or not cmd or os.path.dirname(cmd[0]):
        return cmd
    found = shutil.which(cmd[0], path=env.get(_find_key(env, "PATH"), ""))
    return [found or cmd[0], *cmd[1:]]


def test_env(env: dict[str, str], run_id: str) -> dict[str, str]:
    """Tests write temporary files under build\\tmp\\<run>, never the user's TEMP, and never into another run's."""
    tmp = os.path.join(ROOT, "build", "tmp", run_id)
    os.makedirs(tmp, exist_ok=True)
    env = dict(env)
    env[_find_key(env, "TEMP")] = tmp
    env[_find_key(env, "TMP")] = tmp
    return env


def _cached_tool_version(key: str, exe: str, cmd: list[str], env: dict[str, str]) -> str:
    """Caches --version output by (resolved exe path, mtime_ns, size) in build\\.tool_versions.json."""
    resolved = resolve([exe], env)[0]
    sig = None
    with contextlib.suppress(OSError):
        real = os.path.realpath(resolved)
        st = os.stat(real)
        sig = [real, st.st_mtime_ns, st.st_size]
    cache_path = os.path.join(ROOT, "build", ".tool_versions.json")
    data: dict = {}
    if sig is not None:
        with contextlib.suppress(OSError, ValueError), open(cache_path, encoding="utf-8") as f:
            loaded = json.load(f)
            if isinstance(loaded, dict):
                data = loaded
        entry = data.get(key)
        if isinstance(entry, dict) and entry.get("sig") == sig and isinstance(entry.get("value"), str):
            return entry["value"]
    try:
        p = run_captured(resolve(cmd, env), text=True, env=env, cwd=ROOT)
        value = (p.stdout or p.stderr).strip().splitlines()[0]
    except (OSError, IndexError):
        return "unavailable"
    if sig is not None:
        data[key] = {"sig": sig, "value": value}
        _atomic_write_json(cache_path, data)
    return value


def tool_identity(env: dict[str, str]) -> dict[str, str]:
    def first_line(cmd: list[str]) -> str:
        try:
            p = run_captured(resolve(cmd, env), text=True, env=env, cwd=ROOT)
            return (p.stdout or p.stderr).strip().splitlines()[0]
        except (OSError, IndexError):
            return "unavailable"

    sha = first_line(["git", "rev-parse", "--short=12", "HEAD"])
    dirty = run_captured(["git", "status", "--porcelain"], text=True, cwd=ROOT).stdout.strip()
    clang_exe = os.path.join(LLVM, "bin", "clang-cl.exe")
    clang_line = _cached_tool_version("clang", clang_exe, [clang_exe, "--version"], env)
    cmake_line = _cached_tool_version("cmake", "cmake", ["cmake", "--version"], env)
    clang = re.search(r"clang version (\S+)", clang_line)
    return {
        "llvm": clang.group(1) if clang else "unavailable",
        "msvc": env.get(_find_key(env, "VCToolsVersion"), "unknown"),
        "windows_sdk": env.get(_find_key(env, "WindowsSDKVersion"), "unknown").rstrip("\\"),
        "cmake": cmake_line.replace("cmake version ", ""),
        "source": sha + (" (uncommitted changes)" if dirty else ""),
    }


# ------------------------------------------------------------------------------------------------- running steps

class Runner:
    def __init__(self, command: str, argv: list[str]):
        self.command, self.argv = command, argv
        self.start = time.monotonic()
        os.makedirs(LOG_DIR, exist_ok=True)
        stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        self.run_id = f"{stamp}-{os.getpid()}"  # this run's log, temp and result folders: unique per process
        self.log_path = os.path.join(LOG_DIR, f"dev-{self.run_id}-{command}.log")
        self.log = open(self.log_path, "w", encoding="utf-8", newline="\n")
        self.env: dict[str, str] | None = None

    def note(self, line: str) -> None:
        """Prints a line, and writes it to the log."""
        say(line)
        self.log.write(line + "\n")

    def run(self, step: str, cmd: list[str], env: dict[str, str] | None = None, cwd: str = ROOT) -> None:
        self.log.write(f"\n=== {step}: {subprocess.list2cmdline(cmd)}\n")
        self.log.flush()
        print(f"dev.cmd: {step}", flush=True)
        lines: list[str] = []
        cmd = resolve(cmd, env)
        try:
            # Workers must not attach to a terminal that can disappear during cancellation.
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=cwd,
                                 creationflags=subprocess.CREATE_NO_WINDOW)
        except OSError as e:
            raise StepFailed(step, 127, [f"cannot run {cmd[0]}: {e}"]) from None
        assert p.stdout is not None
        for raw in p.stdout:
            line = raw.decode("utf-8", "replace").rstrip("\r\n")
            lines.append(line)
            print(line, flush=True)
            self.log.write(line + "\n")
        code = p.wait()
        if code != 0:
            raise StepFailed(step, code, lines)

    def finish(self, failure: StepFailed | None) -> int:
        elapsed = round(time.monotonic() - self.start, 1)
        ident = tool_identity(self.env) if self.env else {}
        rel_log = os.path.relpath(self.log_path, ROOT)
        result = {
            "command": self.command, "args": self.argv, "ok": failure is None, "elapsed_s": elapsed,
            "log": rel_log, "toolchain": ident,
            "reproduce": "dev.cmd " + subprocess.list2cmdline([self.command, *self.argv]),
        }
        if failure:
            result.update({"failed_step": failure.step, "exit_code": failure.code,
                           "first_diagnostic": first_diagnostic(failure.lines), "remediation": failure.remediation})
        self.log.write("\n" + json.dumps(result, indent=1) + "\n")
        self.log.close()
        with open(os.path.join(LOG_DIR, "dev-last.json"), "w", encoding="utf-8") as f:
            json.dump(result, f, indent=1)
        if failure:
            print(f"\ndev.cmd: FAILED at step '{failure.step}' (exit {failure.code}) after {elapsed} s")
            print(f"  first diagnostic: {result['first_diagnostic']}")
            if failure.remediation:
                print(f"  remediation: {failure.remediation}")
            if ident:
                print(f"  toolchain: LLVM {ident['llvm']}, MSVC {ident['msvc']}, Windows SDK {ident['windows_sdk']}, CMake {ident['cmake']}")
                print(f"  source: {ident['source']}")
            print(f"  reproduce: {result['reproduce']}")
            print(f"  log: {rel_log}")
            return failure.code or 1
        print(f"dev.cmd: {self.command} passed in {elapsed} s (log: {rel_log})")
        return 0


def other_compiler(bdir: str) -> bool:
    """Whether a build tree was made with another compiler or LLVM version, which CMake cannot switch in place."""
    for path in glob.glob(os.path.join(glob.escape(bdir), "CMakeFiles", "*", "CMakeCXXCompiler.cmake")):
        with open(path, encoding="utf-8", errors="replace") as f:
            m = re.search(r'^set\(CMAKE_CXX_COMPILER "(.*)"\)', f.read(), re.M)
        if m and os.path.normcase(os.path.normpath(m.group(1))) != os.path.normcase(os.path.join(LLVM, "bin", "clang-cl.exe")):
            return True
    return False


def require_built(bdir: str) -> None:
    if not os.path.isfile(os.path.join(bdir, "CTestTestfile.cmake")):
        raise SystemExit(f"dev.cmd: {bdir} is not configured. Run dev.cmd build first.")
    if other_compiler(bdir):
        raise SystemExit(f"dev.cmd: {bdir} was built with another compiler. Run dev.cmd build first.")


def _read_cmake_cache(bdir: str) -> dict[str, str]:
    """Parses CMakeCache.txt into {VAR: value}, or {} if absent."""
    path = os.path.join(bdir, "CMakeCache.txt")
    if not os.path.isfile(path):
        return {}
    out: dict[str, str] = {}
    with contextlib.suppress(OSError), open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if not line or line[0] in ("#", "/") or "=" not in line:
                continue
            key, val = line.rstrip("\r\n").split("=", 1)
            name = key.split(":", 1)[0]
            out[name] = val
    return out


def needs_configure(bdir: str, preset: str, env: dict[str, str] | None = None) -> bool:
    """True when the build tree must run cmake --preset before Ninja can build it."""
    if not os.path.isfile(os.path.join(bdir, "build.ninja")) or other_compiler(bdir):
        return True
    cache = _read_cmake_cache(bdir)
    if not cache:
        return True
    source = env if env is not None else {}
    want_launcher = _env_get(source, "CMAKE_CXX_COMPILER_LAUNCHER")
    have_launcher = cache.get("CMAKE_CXX_COMPILER_LAUNCHER", "")
    if want_launcher != have_launcher:
        return True
    if use_local_ccache(preset, source) and cache.get("ALAMO_PCH", "").upper() == "ON":
        return True
    return False


def configure(r: Runner, preset: str, fresh: bool = False) -> str:
    bdir = build_dir(preset)
    fresh = fresh or other_compiler(bdir)
    extra: list[str] = []
    # ccache 4.x disables base_dir path rewriting whenever clang-cl uses a PCH, preventing cross-worktree hits.
    # Hosted CI checks out to one fixed path and keeps ALAMO_PCH=ON; local cross-worktree ccache builds with OFF.
    env = r.env or {}
    if use_local_ccache(preset, env):
        c_launcher = _env_get(env, "CMAKE_C_COMPILER_LAUNCHER", "ccache")
        cxx_launcher = _env_get(env, "CMAKE_CXX_COMPILER_LAUNCHER", "ccache")
        extra.extend([
            f"-DCMAKE_C_COMPILER_LAUNCHER={c_launcher}",
            f"-DCMAKE_CXX_COMPILER_LAUNCHER={cxx_launcher}",
            "-DALAMO_PCH=OFF",
        ])
    elif not _is_ci(env) and preset not in ("analyze", "package", "profile"):
        cache = _read_cmake_cache(bdir)
        if cache.get("CMAKE_CXX_COMPILER_LAUNCHER") == "ccache" and not _env_get(env, "CMAKE_CXX_COMPILER_LAUNCHER"):
            extra.extend(["-DCMAKE_C_COMPILER_LAUNCHER=", "-DCMAKE_CXX_COMPILER_LAUNCHER=", "-DALAMO_PCH=ON"])
    r.run(f"configure ({preset})", ["cmake", "--preset", preset, *(["--fresh"] if fresh else []), *extra], r.env)
    return bdir


def ninja_targets(r: Runner, bdir: str) -> set[str]:
    p = run_captured(resolve(["cmake", "--build", bdir, "--", "-t", "targets", "all"], r.env),
                     text=True, env=r.env, cwd=ROOT)
    return {line.split(":", 1)[0].strip() for line in p.stdout.splitlines() if ":" in line}


def _target_list(target: str | list[str] | tuple[str, ...] | None) -> list[str]:
    if not target:
        return []
    return [target] if isinstance(target, str) else list(target)


def pending_steps(r: Runner, bdir: str, target: str | list[str] | tuple[str, ...] | None) -> int | None:
    """How many steps a build would run at most (Ninja's dry run), or None when it cannot tell. A dry run of
    build.ninja itself ends at the CMake rerun that its globbed directories always ask for, so this one reads a manifest
    that includes it."""
    with open(os.path.join(bdir, "pending_steps.ninja"), "w", encoding="utf-8", newline="\n") as f:
        f.write("include build.ninja\n")
    cmd = ["ninja", "-C", bdir, "-f", "pending_steps.ninja", "-n", *_target_list(target)]
    p = run_captured(resolve(cmd, r.env), text=True, errors="replace", env=r.env, cwd=ROOT)
    if p.returncode:
        return None
    steps = re.findall(r"^\[\d+/(\d+)\]", p.stdout, re.M)
    return int(steps[-1]) if steps else 0


@contextlib.contextmanager
def build_slot(r: Runner, bdir: str, target: str | list[str] | tuple[str, ...] | None, clean: bool = False):
    """Holds one of the machine's build slots while Ninja compiles (docs/DEVELOPMENT.md "Test slots"). When none is free,
    a build of at most SMALL_BUILD_STEPS steps goes ahead without one. Never call it around a wait for a test slot."""
    name = f"dev.cmd {subprocess.list2cmdline([r.command, *r.argv])}"
    slot = test_slots.try_acquire(name, test_slots.build_slot_dir(), test_slots.build_slot_count())
    if not slot:
        steps = None if clean else pending_steps(r, bdir, target)
        if steps is not None and steps <= SMALL_BUILD_STEPS:
            print(f"dev.cmd: no build slot is free; going ahead without one for {steps} step(s)", flush=True)
        else:
            slot = test_slots.acquire(name, test_slots.build_slot_dir(), test_slots.build_slot_count(),
                                      what="a build slot", source=", ALAMO_BUILD_SLOTS")
    try:
        yield
    finally:
        if slot:
            slot.release()


def build(r: Runner, bdir: str, target: str | list[str] | tuple[str, ...] | None, clean: bool = False) -> None:
    targets = _target_list(target)
    label = " ".join(targets) if targets else "all"
    cmd = ["cmake", "--build", bdir, *(["--clean-first"] if clean else []),
           *(["--target", *targets] if targets else [])]
    with build_slot(r, bdir, targets or None, clean):
        try:
            r.run(f"build {label}", cmd, r.env)
        except StepFailed as e:
            if targets and any("unknown target" in line.lower() for line in e.lines):
                known = ninja_targets(r, bdir)
                missing = [t for t in targets if known and t not in known]
                if missing:
                    bad = missing[0]
                    near = difflib.get_close_matches(bad, sorted(known), n=5)
                    raise StepFailed("check target", 2, [f"error: no build target '{bad}'"
                                                         + (f"; close matches: {', '.join(near)}" if near else "")]) from None
            raise


def run_results_dir(bdir: str, run_id: str) -> str:
    """Where a run's own copy of its reports goes; <build>\\test-results keeps the latest run's."""
    return os.path.join(bdir, "test-results", "runs", run_id)


_RUN_ID = re.compile(r"^\d{8}-\d{6}-\d+$")


def prune_runs(parent: str, keep: int = 20) -> None:
    """Removes all but the newest `keep` run folders (named <date>-<time>-<pid>) under parent."""
    try:
        runs = sorted(n for n in os.listdir(parent) if _RUN_ID.match(n) and os.path.isdir(os.path.join(parent, n)))
    except OSError:
        return
    for n in runs[:-keep] if len(runs) > keep else []:
        shutil.rmtree(os.path.join(parent, n), ignore_errors=True)


def option_values(args: list[str], name: str) -> list[str]:
    """The values a CTest option is given, in either form. CTest uses the last one."""
    out = []
    for i, arg in enumerate(args):
        if arg == name and i + 1 < len(args):
            out.append(args[i + 1])
        elif arg.startswith(name + "="):
            out.append(arg.split("=", 1)[1])
    return out


def test_directories(bdir: str, args: list[str]) -> list[str]:
    """All presets prune build/tmp. CTest can also be redirected to another tree. Lock in a stable order."""
    paths = [os.path.join(ROOT, "build"), bdir, *option_values(args, "--test-dir")]
    return sorted({os.path.normcase(os.path.realpath(os.path.join(ROOT, path))) for path in paths})


@contextlib.contextmanager
def test_slot(r: Runner, bdir: str, filters: list[str] | None = None):
    """Serialize CTest's shared files before choosing a machine-wide slot. Only dev.cmd test passes filters."""
    command = f"dev.cmd {subprocess.list2cmdline([r.command, *r.argv])}"
    with contextlib.ExitStack() as stack:
        for directory in test_directories(bdir, r.argv):
            stack.callback(test_slots.acquire_test_tree(command, directory).release)
        small = filters is not None and small_test_run(bdir, filters, r.env)
        stack.callback(test_slots.acquire_test(command, small).release)
        prune_runs(os.path.join(ROOT, "build", "tmp"))
        prune_runs(os.path.join(bdir, "test-results", "runs"))
        yield small


def test_suite(r: Runner, bdir: str, args: list[str]) -> None:
    py = os.path.join(TOOLCHAIN, "venv", "Scripts", "python.exe")
    suite = args[0] if args and not args[0].startswith("-") else "synthetic"
    rest = args[1:] if args and not args[0].startswith("-") else args
    with test_slot(r, bdir):
        r.run(f"suite {suite}", [py, "-I", os.path.join(ROOT, "tools", "test_suite.py"), "--build", bdir,
                                 "--suite", suite, "--archive", run_results_dir(bdir, r.run_id), *rest],
              test_env(r.env or {}, r.run_id))


# ------------------------------------------------------------------------------------------------- commands

def is_elevated() -> bool:
    try:
        import ctypes
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except (AttributeError, OSError):
        return False


def elevation_warning(elevated: bool) -> str:
    """What doctor prints about an elevated shell, given whether it runs elevated."""
    if not elevated:
        return ""
    return ("warning: this shell is elevated (Administrator). The Vulkan loader ignores VK_LAYER_PATH in an elevated\n"
            "  process, so the pinned validation layer in toolchain\\vvl\\bin cannot be enabled and the GPU tests'\n"
            "  validation-layer check fails (alamo_rhi_gpu_tests, alamo_shaderxlat_gpu_tests).\n"
            "  Fix: run dev.cmd from an unelevated shell, or register toolchain\\vvl\\bin\\VkLayer_khronos_validation.json\n"
            "  under HKLM\\SOFTWARE\\Khronos\\Vulkan\\ExplicitLayers (as .github/workflows/nightly.yml does).")


def cmd_doctor(r: Runner, args: list[str]) -> None:
    engine_only = "--engine-only" in args
    slim = "--slim" in args
    unknown = [a for a in args if a not in ("--engine-only", "--slim")]
    if unknown:
        raise SystemExit(f"dev.cmd doctor: unknown argument(s) {' '.join(unknown)}")
    print(f"python: {sys.version.split()[0]} ({sys.executable})")
    warning = elevation_warning(is_elevated() and not slim)
    if warning:
        print(warning)
    flags = [*(["--engine-only"] if engine_only else []), *(["--slim"] if slim else [])]
    check = [os.path.join(TOOLCHAIN, "2_setup.cmd"), "--check", *flags]
    try:
        r.run("toolchain check", check)
    except StepFailed as e:
        e.remediation = "run toolchain\\2_setup.cmd" + (" " + " ".join(flags) if flags else "")
        raise
    r.env = apply_local_ccache(msvc_env(), DEFAULT_PRESET)
    for k, v in tool_identity(r.env).items():
        print(f"{k}: {v}")
    if use_local_ccache(DEFAULT_PRESET, r.env):
        cc_dir = _env_get(r.env, "CCACHE_DIR")
        stats_note = ""
        cc_exe = shutil.which("ccache", path=_env_get(r.env, "PATH"))
        if cc_exe:
            with contextlib.suppress(OSError):
                p_cc = run_captured([cc_exe, "-s"], text=True, env=r.env, cwd=ROOT)
                if p_cc.returncode == 0:
                    picked = [l.strip() for l in p_cc.stdout.splitlines() if l.strip().startswith(("Hits:", "Cache size"))]
                    if picked:
                        stats_note = "; " + ", ".join(picked[:2])
        print(f"ccache: {CCACHE_VERSION} (active locally, dir: {cc_dir}{stats_note})")
    elif _env_get(r.env, "ALAMO_NO_CCACHE").strip().lower() in ("1", "true", "yes"):
        print("ccache: disabled via ALAMO_NO_CCACHE=1")
    elif _is_ci(r.env):
        print("ccache: managed by CI")
    else:
        print("ccache: not installed (run toolchain\\15_ccache.cmd to enable local cross-worktree caching)")
    for var, what in (("ALAMO_FOC_DATA", "retail suite (Forces of Corruption)"), ("ALAMO_EAW_DATA", "retail suite (base game)"),
                      ("ALAMO_Q2_TRACES", "traces suite")):
        v = os.environ.get(var, "")
        state = "not set" if not v else ("ok" if os.path.isdir(v) else f"MISSING folder {v}")
        print(f"{var}: {state} ({what})")
    for rel, what in (("extracted/foc_data_text.zip", "XML conformance checks"),
                      ("extracted/format_examples", "glTF reference checks")):
        print(f"{rel}: {'ok' if os.path.exists(os.path.join(ROOT, rel)) else 'absent'} ({what})")
    print("vulkan: checked per test by alamo_test_gate (vulkan suite)")


def cmd_configure(r: Runner, args: list[str]) -> None:
    preset, rest = take_preset(args)
    if rest:
        raise SystemExit(f"dev.cmd configure: unexpected arguments {rest}")
    r.env = apply_local_ccache(msvc_env(), preset)
    configure(r, preset)


def cmd_build(r: Runner, args: list[str]) -> None:
    preset, rest = take_preset(args)
    reconfigure = False
    filtered: list[str] = []
    for a in rest:
        if a == "--reconfigure":
            reconfigure = True
        elif a == "--skip-configure":
            continue
        else:
            filtered.append(a)
    if filtered and filtered[0] == "--preset":
        raise SystemExit("dev.cmd build: put --preset before the target")
    target = filtered[0] if filtered else None
    if len(filtered) > 1:
        raise SystemExit(f"dev.cmd build: one target at most, got {filtered}")
    r.env = apply_local_ccache(msvc_env(), preset)
    bdir = build_dir(preset)
    if reconfigure or needs_configure(bdir, preset, r.env):
        bdir = configure(r, preset)
    build(r, bdir, target)


def _split_ninja_paths(text: str) -> list[str]:
    """Splits a Ninja path list on unescaped whitespace and unescapes $$, '$ ' and '$:'."""
    out: list[str] = []
    cur: list[str] = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "$" and i + 1 < n and text[i + 1] in ("$", " ", ":"):
            cur.append(text[i + 1])
            i += 2
            continue
        if c in (" ", "\t"):
            if cur:
                out.append("".join(cur))
                cur = []
            i += 1
            continue
        cur.append(c)
        i += 1
    if cur:
        out.append("".join(cur))
    return out


_NINJA_BUILD_RE = re.compile(r"^build\s+(.*?)(?<!\$):\s*(\S+)(.*)$")
_NINJA_ORDER_SPLIT_RE = re.compile(r"(?<!\$)\s+\|\|\s+")
_NINJA_IMPLICIT_SPLIT_RE = re.compile(r"(?<!\$)\s+\|\s+")


def _parse_ninja_edges(build_ninja_text: str) -> tuple[dict[str, list[str]], dict[str, tuple[list[str], list[str], list[str]]]]:
    """Returns (all_deps, obj_edges) parsed from build.ninja text.
    all_deps maps every build output to all its explicit, implicit and order-only dependencies.
    obj_edges maps each .obj output (normalized with '/') to (explicit, implicit, order_only)."""
    joined = build_ninja_text.replace("$\r\n", "").replace("$\n", "")
    all_deps: dict[str, list[str]] = {}
    obj_edges: dict[str, tuple[list[str], list[str], list[str]]] = {}
    for line in joined.splitlines():
        if not line.startswith("build "):
            continue
        m = _NINJA_BUILD_RE.match(line)
        if not m:
            continue
        outs_raw, _, rest = m.groups()
        outs_parts = _NINJA_IMPLICIT_SPLIT_RE.split(outs_raw, maxsplit=1)
        outs = _split_ninja_paths(outs_parts[0])
        if len(outs_parts) > 1:
            outs += _split_ninja_paths(outs_parts[1])
        order_parts = _NINJA_ORDER_SPLIT_RE.split(rest, maxsplit=1)
        order = _split_ninja_paths(order_parts[1]) if len(order_parts) > 1 else []
        imp_parts = _NINJA_IMPLICIT_SPLIT_RE.split(order_parts[0], maxsplit=1)
        explicit = _split_ninja_paths(imp_parts[0])
        implicit = _split_ninja_paths(imp_parts[1]) if len(imp_parts) > 1 else []
        deps = explicit + implicit + order
        for out in outs:
            all_deps[out] = deps
            if out.endswith(".obj"):
                obj_edges[out.replace("\\", "/")] = (explicit, implicit, order)
    return all_deps, obj_edges


def _ninja_excluded_objects_from_edges(
    all_deps: dict[str, list[str]],
    obj_edges: dict[str, tuple[list[str], list[str], list[str]]],
) -> set[str]:
    memo: dict[str, bool] = {}

    def reaches_binary(node: str, visiting: set[str]) -> bool:
        if node in memo:
            return memo[node]
        if node.lower().endswith((".exe", ".dll", ".lib")) and (node in all_deps or not os.path.isabs(node)):
            memo[node] = True
            return True
        if node in visiting or node not in all_deps:
            return False
        visiting.add(node)
        hit = any(reaches_binary(dep, visiting) for dep in all_deps[node])
        visiting.remove(node)
        memo[node] = hit
        return hit

    excluded: set[str] = set()
    visiting: set[str] = set()
    for obj, (_, implicit, order) in obj_edges.items():
        if any(reaches_binary(dep, visiting) for dep in (*implicit, *order)):
            excluded.add(obj)
    return excluded


def ninja_excluded_objects(build_ninja_text: str) -> set[str]:
    """Objects in build.ninja whose implicit or order-only dependencies transitively reach a binary/library
    (.exe, .dll or .lib), so requesting them in build-objects would trigger linking and duplicate work."""
    all_deps, obj_edges = _parse_ninja_edges(build_ninja_text)
    return _ninja_excluded_objects_from_edges(all_deps, obj_edges)


def _ninja_object_sources_from_edges(
    obj_edges: dict[str, tuple[list[str], list[str], list[str]]],
    root: str = ROOT,
) -> dict[str, str]:
    root_norm = os.path.normcase(os.path.abspath(root)).replace("\\", "/").rstrip("/") + "/"
    mapping: dict[str, str] = {}
    for obj, (explicit, _, _) in obj_edges.items():
        if not explicit:
            continue
        src = explicit[0].replace("\\", "/")
        src_case = os.path.normcase(src).replace("\\", "/")
        if src_case.startswith(root_norm):
            mapping[obj] = src[len(root_norm):]
        elif not os.path.isabs(src):
            mapping[obj] = src.lstrip("./")
    return mapping


def ninja_object_sources(build_ninja_text: str, root: str = ROOT) -> dict[str, str]:
    """Maps each .obj output (normalized with '/') in build.ninja to its repo-relative source path."""
    _, obj_edges = _parse_ninja_edges(build_ninja_text)
    return _ninja_object_sources_from_edges(obj_edges, root)


def _escape_ninja_path(path: str) -> str:
    return path.replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def _parse_ninja_custom_commands(build_ninja_text: str) -> tuple[dict[str, str], dict[str, str]]:
    """Returns (custom_cmds, obj_includes) from build.ninja text.
    custom_cmds maps each CUSTOM_COMMAND output to its COMMAND line.
    obj_includes maps each normalized .obj output to its INCLUDES line."""
    joined = build_ninja_text.replace("$\r\n", "").replace("$\n", "")
    lines = joined.splitlines()
    custom_cmds: dict[str, str] = {}
    obj_includes: dict[str, str] = {}
    n = len(lines)
    i = 0
    while i < n:
        line = lines[i]
        if line.startswith("build "):
            m = _NINJA_BUILD_RE.match(line)
            if m:
                outs_raw, rule, _ = m.groups()
                outs_parts = _NINJA_IMPLICIT_SPLIT_RE.split(outs_raw, maxsplit=1)
                outs = _split_ninja_paths(outs_parts[0])
                if len(outs_parts) > 1:
                    outs += _split_ninja_paths(outs_parts[1])
                j = i + 1
                cmd_val = ""
                inc_val = ""
                while j < n and lines[j].startswith("  "):
                    if lines[j].startswith("  COMMAND = "):
                        cmd_val = lines[j][12:]
                    elif lines[j].startswith("  INCLUDES = "):
                        inc_val = lines[j][13:]
                    j += 1
                if rule == "CUSTOM_COMMAND":
                    for out in outs:
                        custom_cmds[out] = cmd_val
                elif inc_val:
                    for out in outs:
                        if out.endswith(".obj"):
                            obj_includes[out.replace("\\", "/")] = inc_val
                i = j
                continue
        i += 1
    return custom_cmds, obj_includes


def _ninja_shader_gen_plan_from_parsed(
    build_ninja_text: str,
    all_deps: dict[str, list[str]],
    obj_edges: dict[str, tuple[list[str], list[str], list[str]]],
) -> tuple[set[str], set[str]]:
    """Returns (pinned_objs, dxc_reaching_nodes) for build.ninja.
    pinned_objs are normalized .obj paths that directly depend on DXC shader generation (or include a DXC
    generated header directory) and should be pinned to primary (shard 0).
    dxc_reaching_nodes are all build nodes that transitively reach a DXC CUSTOM_COMMAND, so helper shards can
    strip transitive shader-gen order-only dependencies from unrelated downstream targets."""
    custom_cmds, obj_includes = _parse_ninja_custom_commands(build_ninja_text)
    dxc_outs = {out for out, cmd in custom_cmds.items() if "dxc" in cmd.lower()}
    if not dxc_outs:
        return set(), set()

    memo: dict[str, bool] = {}

    def reaches_dxc(node: str, visiting: set[str]) -> bool:
        if node in memo:
            return memo[node]
        if node in dxc_outs:
            memo[node] = True
            return True
        if node in visiting or node not in all_deps:
            return False
        visiting.add(node)
        hit = any(reaches_dxc(dep, visiting) for dep in all_deps[node])
        visiting.remove(node)
        memo[node] = hit
        return hit

    dxc_reaching = {node for node in all_deps if reaches_dxc(node, set())} | dxc_outs
    dxc_gen_dirs = {
        os.path.dirname(out.replace("\\", "/")).lower()
        for out in custom_cmds
        if out in dxc_reaching and os.path.dirname(out.replace("\\", "/"))
    }

    direct_shader_order = {
        node for node, deps in all_deps.items()
        if node.startswith("cmake_object_order_depends_target_")
        and any(not dep.startswith("cmake_object_order_depends_target_") and dep in dxc_reaching for dep in deps)
    }

    pinned: set[str] = set()
    for obj, (_, implicit, order) in obj_edges.items():
        if any(dep in direct_shader_order for dep in (*implicit, *order)):
            pinned.add(obj)
            continue
        if any(not dep.startswith("cmake_object_order_depends_target_") and dep in dxc_reaching
               for dep in (*implicit, *order)):
            pinned.add(obj)
            continue
        inc = obj_includes.get(obj, "").replace("\\", "/").lower()
        if inc and any(f"/{gen_dir}" in inc or inc.endswith(gen_dir) for gen_dir in dxc_gen_dirs):
            pinned.add(obj)
    return pinned, dxc_reaching


def ninja_shader_gen_objects(build_ninja_text: str) -> set[str]:
    """Objects in build.ninja that directly depend on DXC shader generation and should be pinned to primary."""
    all_deps, obj_edges = _parse_ninja_edges(build_ninja_text)
    pinned, _ = _ninja_shader_gen_plan_from_parsed(build_ninja_text, all_deps, obj_edges)
    return pinned


def strip_ninja_shader_deps(build_ninja_text: str, dxc_reaching: set[str]) -> str:
    """Rewrites cmake_object_order_depends_target_* phony edges in build.ninja to omit non-order-depends
    DXC/shader-gen prerequisites, so helper shards (which never compile shader-gen targets) run 0 DXC steps
    while preserving PCH and all other order-only dependencies."""
    if not dxc_reaching:
        return build_ninja_text
    raw_lines = build_ninja_text.splitlines(keepends=True)
    out_lines: list[str] = []
    i, n = 0, len(raw_lines)
    while i < n:
        line = raw_lines[i]
        if not line.startswith("build cmake_object_order_depends_target_"):
            out_lines.append(line)
            i += 1
            continue
        logical = line
        while logical.endswith("$\r\n") or logical.endswith("$\n"):
            logical = logical[:-3] if logical.endswith("$\r\n") else logical[:-2]
            i += 1
            if i < n:
                logical += raw_lines[i]
        i += 1
        stripped = logical.rstrip("\r\n")
        m = _NINJA_BUILD_RE.match(stripped)
        if not m or m.group(2) != "phony":
            out_lines.append(logical)
            continue
        outs_raw, _, rest = m.groups()
        order_parts = _NINJA_ORDER_SPLIT_RE.split(rest, maxsplit=1)
        order = _split_ninja_paths(order_parts[1]) if len(order_parts) > 1 else []
        imp_parts = _NINJA_IMPLICIT_SPLIT_RE.split(order_parts[0], maxsplit=1)
        explicit = _split_ninja_paths(imp_parts[0])
        implicit = _split_ninja_paths(imp_parts[1]) if len(imp_parts) > 1 else []
        keep = lambda deps: [d for d in deps if d.startswith("cmake_object_order_depends_target_") or d not in dxc_reaching]
        new_exp, new_imp, new_ord = keep(explicit), keep(implicit), keep(order)
        if len(new_exp) == len(explicit) and len(new_imp) == len(implicit) and len(new_ord) == len(order):
            out_lines.append(logical)
            continue
        rebuilt = f"build {outs_raw}: phony"
        if new_exp:
            rebuilt += " " + " ".join(_escape_ninja_path(d) for d in new_exp)
        if new_imp:
            rebuilt += " | " + " ".join(_escape_ninja_path(d) for d in new_imp)
        if new_ord:
            rebuilt += " || " + " ".join(_escape_ninja_path(d) for d in new_ord)
        out_lines.append(rebuilt + "\n")
    return "".join(out_lines)


_TU_INCLUDE_RE = re.compile(rb'^\s*#\s*include\s*["<]([^">]+)[">]', re.M)
_TU_SCAN_ROOTS = ("engine", "tools")
_TU_SCAN_SKIP_DIRS = frozenset({"third_party", "testdata", "build", ".git"})
_TU_HDR_EXTS = (".h", ".hpp", ".inl", ".inc")
_TU_CPP_EXTS = (*_TU_HDR_EXTS, ".c", ".cc", ".cpp")


def load_tu_timings(cache_dir: str | None = None) -> dict[str, float]:
    """Loads historical .obj -> ms compile timings from <cache_dir>/tu-timings.json if present."""
    base = cache_dir if cache_dir is not None else (os.environ.get("CCACHE_DIR") or os.environ.get("SCCACHE_DIR") or "")
    if not base:
        return {}
    path = os.path.join(base, "tu-timings.json")
    if not os.path.isfile(path):
        return {}
    try:
        with open(path, encoding="utf-8") as f:
            raw = json.load(f)
    except (OSError, ValueError):
        return {}
    if not isinstance(raw, dict):
        return {}
    out: dict[str, float] = {}
    for k, v in raw.items():
        if isinstance(k, str) and isinstance(v, (int, float)) and v > 0:
            out[k.replace("\\", "/")] = float(v)
    return out


def _source_cost_estimates(root: str, target_sources: set[str]) -> dict[str, float]:
    """Estimates compile cost as `cpp_bytes + 0.08 * trans_hdr_bytes` (r = 0.914) for each repo-relative source
    path in target_sources by computing its transitive local #include closure under engine/ and tools/."""
    if not target_sources:
        return {}
    root_str = os.path.abspath(root).rstrip("/\\")
    prefix_len = len(root_str) + 1
    file_info: dict[str, tuple[str, str, int]] = {}  # rel -> (full_path, rel_dir, size)
    by_include: dict[str, list[str]] = {}
    by_module_src: dict[tuple[str, str], list[str]] = {}

    for top in _TU_SCAN_ROOTS:
        top_dir = os.path.join(root_str, top)
        if not os.path.isdir(top_dir):
            continue
        for dirpath, dirnames, filenames in os.walk(top_dir):
            dirnames[:] = [d for d in dirnames if d not in _TU_SCAN_SKIP_DIRS]
            rel_dir = dirpath[prefix_len:].replace("\\", "/")
            for fn in filenames:
                if not fn.lower().endswith(_TU_CPP_EXTS):
                    continue
                full = os.path.join(dirpath, fn)
                try:
                    size = os.path.getsize(full)
                except OSError:
                    continue
                rel = f"{rel_dir}/{fn}"
                file_info[rel] = (full, rel_dir, size)
                inc_idx = rel.find("/include/")
                if inc_idx != -1:
                    by_include.setdefault(rel[inc_idx + 9:], []).append(rel)
                else:
                    src_idx = rel.find("/src/")
                    if src_idx != -1:
                        by_module_src.setdefault((rel[:src_idx], rel[src_idx + 5:]), []).append(rel)

    norm_targets = {s.replace("\\", "/") for s in target_sources}
    for norm in norm_targets:
        if norm not in file_info:
            full = os.path.join(root_str, norm.replace("/", os.sep))
            if os.path.isfile(full):
                try:
                    file_info[norm] = (full, os.path.dirname(norm), os.path.getsize(full))
                except OSError:
                    pass

    direct_cache: dict[str, list[str]] = {}

    def direct_includes(rel: str) -> list[str]:
        cached = direct_cache.get(rel)
        if cached is not None:
            return cached
        info = file_info.get(rel)
        if info is None:
            direct_cache[rel] = []
            return []
        full, rel_dir, _ = info
        try:
            with open(full, "rb") as fh:
                data = fh.read()
        except OSError:
            direct_cache[rel] = []
            return []
        resolved: list[str] = []
        if b"include" in data:
            for m in _TU_INCLUDE_RE.finditer(data):
                inc = m.group(1).decode("utf-8", "replace").replace("\\", "/")
                matched = False
                if ".." in inc or inc.startswith("./"):
                    cand = os.path.normpath(f"{rel_dir}/{inc}").replace("\\", "/")
                else:
                    cand = f"{rel_dir}/{inc}" if rel_dir else inc
                if cand in file_info:
                    resolved.append(cand)
                    matched = True
                if inc in file_info and inc != cand:
                    resolved.append(inc)
                    matched = True
                targets = by_include.get(inc)
                if targets:
                    resolved.extend(targets)
                    matched = True
                if not matched and rel_dir:
                    parts = rel_dir.split("/")
                    for k in range(len(parts), 1, -1):
                        stargets = by_module_src.get(("/".join(parts[:k]), inc))
                        if stargets:
                            resolved.extend(stargets)
                            break
        direct_cache[rel] = resolved
        return resolved

    estimates: dict[str, float] = {}
    for norm in norm_targets:
        info = file_info.get(norm)
        if info is None:
            continue
        cpp_bytes = info[2]
        seen = {norm}
        stack = list(direct_includes(norm))
        trans_hdr_bytes = 0
        while stack:
            hdr = stack.pop()
            if hdr in seen:
                continue
            seen.add(hdr)
            h_info = file_info.get(hdr)
            if h_info is not None:
                trans_hdr_bytes += h_info[2]
                stack.extend(direct_includes(hdr))
        estimates[norm] = max(1.0, float(cpp_bytes) + 0.08 * float(trans_hdr_bytes))
    return estimates


def estimate_tu_weights(
    root: str,
    obj_sources: dict[str, str],
    objs: list[str],
    tu_timings: dict[str, float] | None = None,
) -> tuple[dict[str, float], int, int]:
    """Computes compile weight per normalized .obj path using historical tu-timings.json (ms) when present
    and `cpp_bytes + 0.08 * trans_hdr_bytes` (scaled to ms when mixed with historical timings) for brand-new TUs.
    Returns (weights, historical_count, estimated_count)."""
    timings = {k.replace("\\", "/"): float(v) for k, v in (tu_timings or {}).items() if v > 0}
    norm_objs = [o.replace("\\", "/") for o in objs]
    missing = [o for o in norm_objs if o not in timings]
    if not missing:
        return ({o: timings[o] for o in norm_objs}, len(norm_objs), 0)

    known = [o for o in norm_objs if o in timings]
    needed_sources = {
        obj_sources[o].replace("\\", "/")
        for o in (norm_objs if known else missing)
        if o in obj_sources
    }
    est = _source_cost_estimates(root, needed_sources)

    scale = 1.0
    if known:
        matched = [
            (timings[o], est[src])
            for o in known
            if (src := obj_sources.get(o, "").replace("\\", "/")) in est
        ]
        known_est_sum = sum(e for _, e in matched)
        if known_est_sum > 0:
            scale = sum(ms for ms, _ in matched) / known_est_sum

    weights: dict[str, float] = {}
    resolved_vals: list[float] = []
    hist_count = 0
    est_count = 0
    for o in norm_objs:
        if o in timings:
            w = timings[o]
            weights[o] = w
            resolved_vals.append(w)
            hist_count += 1
        else:
            src = obj_sources.get(o, "").replace("\\", "/")
            if src in est:
                w = max(1.0, est[src] * scale)
                weights[o] = w
                resolved_vals.append(w)
                est_count += 1

    fallback = 1.0
    if resolved_vals:
        ordered = sorted(resolved_vals)
        fallback = ordered[len(ordered) // 2]
    for o in norm_objs:
        if o not in weights:
            weights[o] = fallback
    return weights, hist_count, est_count


def object_group(
    inputs: list[str],
    role: str = "primary",
    *,
    shard: int | None = None,
    shards: int = 2,
    excluded: set[str] | frozenset[str] | None = None,
    weights: dict[str, float] | None = None,
    pinned_primary: set[str] | frozenset[str] | None = None,
    primary_weight: float = 0.95,
) -> list[str]:
    """Partitions .obj inputs across CI compile runners using Longest Processing Time (LPT) bin-packing.
    When `excluded` is given, excludes those normalized .obj paths; otherwise falls back to excluding
    alamo_render_anim_tests. In legacy 2-shard mode (shard=None, shards=2, no weights/pins), keeps the
    60/40 primary/helper interleave. In sharded mode, pins `pinned_primary` objects to shard 0 (primary)
    and LPT-packs the remaining objects by descending weight with primary capacity `primary_weight` (0.95x)."""
    if shards < 1:
        raise ValueError(f"shards must be >= 1, got {shards}")
    if shard is not None and not (0 <= shard < shards):
        raise ValueError(f"shard {shard} out of range 0..{shards - 1}")
    if primary_weight <= 0:
        raise ValueError(f"primary_weight must be > 0, got {primary_weight}")
    if excluded is None:
        objects = sorted({path for path in inputs if path.endswith(".obj")
                          and "CMakeFiles/alamo_render_anim_tests.dir/" not in path.replace("\\", "/")})
    else:
        excluded_norm = {p.replace("\\", "/") for p in excluded}
        objects = sorted({path for path in inputs if path.endswith(".obj")
                          and path.replace("\\", "/") not in excluded_norm})
    if shards == 1:
        return objects
    if shard is None and shards == 2 and weights is None and not pinned_primary:
        return [path for i, path in enumerate(objects) if (i % 5 >= 3) == (role == "helper")]
    idx = (0 if role == "primary" else 1) if shard is None else shard
    weight_map = {k.replace("\\", "/"): float(v) for k, v in (weights or {}).items() if v > 0}
    pinned_norm = {p.replace("\\", "/") for p in (pinned_primary or ())}
    obj_weights = {path: weight_map.get(path.replace("\\", "/"), 1.0) for path in objects}

    buckets: list[list[str]] = [[] for _ in range(shards)]
    loads = [0.0] * shards
    caps = [float(primary_weight), *([1.0] * (shards - 1))]

    unpinned: list[str] = []
    for path in objects:
        if path.replace("\\", "/") in pinned_norm:
            buckets[0].append(path)
            loads[0] += obj_weights[path]
        else:
            unpinned.append(path)

    buckets[0].sort(key=lambda p: (-obj_weights[p], p))
    unpinned.sort(key=lambda p: (-obj_weights[p], p))
    for path in unpinned:
        best = min(range(shards), key=lambda s: (loads[s] / caps[s], s == 0, s))
        buckets[best].append(path)
        loads[best] += obj_weights[path]
    return buckets[idx]


def parse_build_objects_args(args: list[str]) -> dict:
    if not args or args[0] not in ("primary", "helper"):
        raise SystemExit("dev.cmd build-objects: expected primary or helper")
    role = args[0]
    shard: int | None = None
    shards = 2
    scope = "all"
    base = "HEAD^1"
    it = iter(args[1:])
    for a in it:
        if a == "--shard":
            raw = next(it, "")
            try:
                shard = int(raw)
            except ValueError:
                raise SystemExit(f"dev.cmd build-objects: --shard expects an integer, got {raw!r}") from None
        elif a == "--shards":
            raw = next(it, "")
            try:
                shards = int(raw)
            except ValueError:
                raise SystemExit(f"dev.cmd build-objects: --shards expects an integer, got {raw!r}") from None
        elif a == "--scope":
            scope = next(it, "")
            if scope not in ("all", "affected"):
                raise SystemExit(f"dev.cmd build-objects: --scope must be all or affected, got {scope!r}")
        elif a == "--base":
            base = next(it, "")
            if not base:
                raise SystemExit("dev.cmd build-objects: --base needs a git ref")
        else:
            raise SystemExit(f"dev.cmd build-objects: unknown argument '{a}'")
    if shards < 1:
        raise SystemExit(f"dev.cmd build-objects: --shards must be >= 1, got {shards}")
    if shard is not None and not (0 <= shard < shards):
        raise SystemExit(f"dev.cmd build-objects: --shard {shard} out of range 0..{shards - 1}")
    return {"role": role, "shard": shard, "shards": shards, "scope": scope, "base": base}


def cmd_build_objects(r: Runner, args: list[str]) -> None:
    opts = parse_build_objects_args(args)
    r.env = msvc_env()
    bdir = configure(r, "fast")
    build_ninja_path = os.path.join(bdir, "build.ninja")
    with open(build_ninja_path, encoding="utf-8", errors="replace") as f:
        build_ninja_text = f.read()
    all_deps, obj_edges = _parse_ninja_edges(build_ninja_text)
    excluded = _ninja_excluded_objects_from_edges(all_deps, obj_edges)
    pinned_primary, dxc_reaching = _ninja_shader_gen_plan_from_parsed(build_ninja_text, all_deps, obj_edges)
    obj_sources = _ninja_object_sources_from_edges(obj_edges, ROOT)
    # Only objects reachable from all. A compilation database also includes excluded targets.
    ninja = resolve(["ninja", "-C", bdir], r.env)
    result = run_captured([*ninja, "-t", "inputs", "-E", "all"], env=r.env, cwd=ROOT, text=True)
    if result.returncode:
        raise StepFailed("list objects", result.returncode, result.stderr.splitlines() or ["ninja inputs failed"])
    inputs = result.stdout.splitlines()
    if not any(p.endswith(".obj") for p in inputs):
        raise StepFailed("list objects", 1, ["no objects found"])

    candidates = inputs
    if opts["scope"] == "affected":
        diff = run_captured(["git", "-c", "core.quotepath=off", "diff", "--name-only", "--no-renames",
                             opts["base"], "HEAD"], text=True, cwd=ROOT)
        changed = [line for line in diff.stdout.splitlines() if line] if diff.returncode == 0 else []
        if changed:
            import landing_gate
            eff_scope, affected_sources = landing_gate.affected_translation_units(ROOT, changed)
            if eff_scope == "affected" and affected_sources:
                affected_lower = {p.replace("\\", "/").lower() for p in affected_sources}
                candidates = [p for p in inputs if p.endswith(".obj")
                              and obj_sources.get(p.replace("\\", "/"), "").lower() in affected_lower]
                msg = (f"dev.cmd: affected scope selected {len(candidates)} objects from "
                       f"{len(affected_sources)} translation units")
                print(msg, flush=True)
                r.log.write(msg + "\n")

    active_candidates = sorted({p for p in candidates if p.endswith(".obj") and p.replace("\\", "/") not in excluded})
    weights, hist_count, est_count = estimate_tu_weights(ROOT, obj_sources, active_candidates, load_tu_timings())
    group = object_group(
        candidates,
        opts["role"],
        shard=opts["shard"],
        shards=opts["shards"],
        excluded=excluded,
        weights=weights,
        pinned_primary=pinned_primary,
    )
    eff_shard = (0 if opts["role"] == "primary" else 1) if opts["shard"] is None else opts["shard"]
    label = (f"{opts['role']} shard {eff_shard}/{opts['shards']}"
             if opts["shard"] is not None or opts["shards"] != 2 else opts["role"])
    pinned_in_scope = sum(1 for p in active_candidates if p.replace("\\", "/") in pinned_primary)
    plan_msg = (f"dev.cmd: LPT {label}: {len(group)}/{len(active_candidates)} objects "
                f"(weights: {hist_count} historical, {est_count} estimated; {pinned_in_scope} shader-gen pinned to primary)")
    print(plan_msg, flush=True)
    r.log.write(plan_msg + "\n")
    if not group:
        msg = f"dev.cmd: no objects assigned to {label}; skipping compile"
        print(msg, flush=True)
        r.log.write(msg + "\n")
        return
    # One phony target avoids the Windows command length limit. Helper shards include a stripped ninja graph
    # without transitive DXC order-only edges (all shader-gen targets are pinned to primary) so helpers run 0 DXC steps.
    include_ninja = "build.ninja"
    if opts["role"] == "helper" and dxc_reaching:
        include_ninja = "helper_build.ninja"
        with open(os.path.join(bdir, include_ninja), "w", encoding="utf-8", newline="\n") as f:
            f.write(strip_ninja_shader_deps(build_ninja_text, dxc_reaching))
    targets = " ".join(_escape_ninja_path(p) for p in group)
    with open(os.path.join(bdir, "objects.ninja"), "w", encoding="utf-8") as f:
        f.write(f"include {include_ninja}\nbuild ci_objects: phony {targets}\n")
    r.run(f"compile {len(group)} objects ({label})", [*ninja, "-f", "objects.ninja", "ci_objects"], r.env)


def parse_check_args(args: list[str]) -> tuple[str, str | None, bool, bool, bool, bool, tuple[int, int] | None]:
    preset, target, quick, no_source_lints, skip_configure, reconfigure = DEFAULT_PRESET, None, False, False, False, False
    test_shard: tuple[int, int] | None = None
    it = iter(args)
    for a in it:
        if a == "--preset":
            preset = next(it, "")
        elif a == "--target":
            target = next(it, "")
        elif a == "--quick":
            quick = True
        elif a == "--no-source-lints":
            no_source_lints = True
        elif a == "--skip-configure":
            skip_configure = True
        elif a == "--reconfigure":
            reconfigure = True
        elif a == "--test-shard" or a.startswith("--test-shard="):
            raw = a.split("=", 1)[1] if "=" in a else next(it, "")
            try:
                test_shard = parse_shard_spec(raw)
            except ValueError as e:
                raise SystemExit(f"dev.cmd check: {e}") from None
        else:
            raise SystemExit(f"dev.cmd check: unknown argument '{a}'")
    return preset, target, quick, no_source_lints, skip_configure, reconfigure, test_shard


def write_shard_targets_ninja(bdir: str, targets: list[str]) -> str:
    """Write `<bdir>/shard_targets.ninja` with a single phony target covering `targets`."""
    ninja_targets_list = [_escape_ninja_path(os.path.normpath(t)) for t in targets]
    path = os.path.join(bdir, "shard_targets.ninja")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"include build.ninja\nbuild ci_shard_targets: phony {' '.join(ninja_targets_list)}\n")
    return path


def plan_shard_build_targets(r: Runner, bdir: str, suite_args: list[str]) -> list[str]:
    """Query tools/test_suite.py --plan-targets for the bin/<target>.exe paths needed by this test shard."""
    py = os.path.join(TOOLCHAIN, "venv", "Scripts", "python.exe")
    suite = suite_args[0] if suite_args and not suite_args[0].startswith("-") else "synthetic"
    rest = suite_args[1:] if suite_args and not suite_args[0].startswith("-") else suite_args
    if "--" in rest:
        sep = rest.index("--")
        plan_rest = [*rest[:sep], "--plan-targets", *rest[sep:]]
    else:
        plan_rest = [*rest, "--plan-targets"]
    cmd = [py, "-I", os.path.join(ROOT, "tools", "test_suite.py"), "--build", bdir, "--suite", suite, *plan_rest]
    p = run_captured(resolve(cmd, r.env), env=r.env, cwd=ROOT, text=True)
    if p.returncode != 0:
        lines = (p.stdout + "\n" + p.stderr).splitlines()
        raise StepFailed("plan shard targets", p.returncode, lines or ["test_suite.py --plan-targets failed"])
    return [line.strip() for line in p.stdout.splitlines() if line.strip()]


def build_shard_targets(r: Runner, bdir: str, targets: list[str], label: str) -> None:
    """Link only the executables needed by a helper test shard (shards 1..T-1)."""
    if not targets:
        msg = f"dev.cmd: no binary targets needed for {label}; skipping link"
        print(msg, flush=True)
        r.log.write(msg + "\n")
        return
    write_shard_targets_ninja(bdir, targets)
    ninja = resolve(["ninja", "-C", bdir], r.env)
    r.run(f"build {len(targets)} targets ({label})", [*ninja, "-f", "shard_targets.ninja", "ci_shard_targets"], r.env)


def cmd_check(r: Runner, args: list[str]) -> None:
    preset, target, quick, no_source_lints, skip_configure, reconfigure, test_shard = parse_check_args(args)
    plan = check_plan(preset, target, quick, no_source_lints=no_source_lints, test_shard=test_shard)
    r.env = apply_local_ccache(msvc_env(), preset)
    bdir = build_dir(preset)
    must_configure = plan["fresh"] or reconfigure
    if not must_configure:
        if skip_configure:
            must_configure = not (os.path.isfile(os.path.join(bdir, "build.ninja")) and not other_compiler(bdir))
        else:
            must_configure = needs_configure(bdir, preset, r.env)
    if must_configure:
        bdir = configure(r, preset, fresh=plan["fresh"])
    if test_shard is not None and test_shard[0] > 0 and test_shard[1] > 1:
        assert plan["suite"] is not None
        targets = plan_shard_build_targets(r, bdir, plan["suite"])
        build_shard_targets(r, bdir, targets, f"shard {test_shard[0]}/{test_shard[1]}")
    else:
        build(r, bdir, target, clean=plan["clean"])
    if plan["analyze"]:
        py = os.path.join(TOOLCHAIN, "venv", "Scripts", "python.exe")
        try:
            r.run("analyze findings", [py, "-I", os.path.join(ROOT, "tools", "analyze.py"), "check", "--build", bdir],
                  r.env)
        except StepFailed as e:
            e.remediation = ("fix the new findings (or, for a finding accepted on purpose, add it to "
                             "tests/analyze_baseline.txt)")
            raise
    if plan["suite"] is not None:
        test_suite(r, bdir, plan["suite"])


def check_plan(
    preset: str,
    target: str | None,
    quick: bool,
    *,
    no_source_lints: bool = False,
    test_shard: tuple[int, int] | None = None,
) -> dict:
    """What dev.cmd check does for a preset: fresh configure, clean build, the suite arguments, the analysis."""
    if preset == "analyze":
        if target or quick or no_source_lints or test_shard is not None:
            raise SystemExit("dev.cmd check: --target, --quick, --no-source-lints and --test-shard do not apply to --preset analyze")
        return {"fresh": False, "clean": False, "suite": None, "analyze": True}
    if preset not in ("fast", "debug", "full", "asan", "package"):
        raise SystemExit(f"dev.cmd check: preset '{preset}' has no check yet (fast, debug, full, analyze, asan, package)")
    full = preset == "full"
    if test_shard is not None:
        if full:
            raise SystemExit("dev.cmd check: --test-shard does not apply to --preset full")
        if target:
            raise SystemExit("dev.cmd check: --test-shard cannot be combined with --target")
    suite = ["all"] if full else ["synthetic"]
    if quick:
        suite.append("--fast")
    if test_shard is not None:
        suite += ["--shard", f"{test_shard[0]}/{test_shard[1]}"]
    exclude_labels: list[str] = []
    if preset == "asan":
        exclude_labels.append("no_asan")  # deliberate crashes ASan would intercept
    if no_source_lints and not full:
        exclude_labels.append("source_lint")
    ctest: list[str] = []
    if exclude_labels:
        pattern = f"^{exclude_labels[0]}$" if len(exclude_labels) == 1 else f"^({'|'.join(exclude_labels)})$"
        ctest += ["-LE", pattern]
    if target:
        ctest += ["-R", "^" + re.escape(target)]
    if ctest:
        suite += ["--", *ctest]
    return {"fresh": full, "clean": full, "suite": suite, "analyze": False}


def small_unit_test(test: dict) -> bool:
    """Accept only standalone unit tests and single cases of the consolidated unit runners."""
    name = test["name"]
    exe, *args = test["command"]
    program = os.path.basename(exe)
    if not re.fullmatch(r"alamo_\w+_tests", name) or "game" in name.split("_"):
        return False
    if args:
        if args != ["--case", name] or not re.fullmatch(r"alamo_\w+_unit_tests\.exe", program):
            return False
        if "game" in program.split("_"):
            return False
    elif program != name + ".exe":
        return False
    props = {p["name"]: p["value"] for p in test["properties"]}
    labels = set(props["LABELS"])
    if not {"synthetic"} <= labels <= {"synthetic", "sim", "ai", "render", "saves", "ui", "mods", "audio"}:
        return False
    if props.get("PROCESSORS", 1) != 1 or props.get("TIMEOUT", 0) > 120:
        return False
    return not props.keys() & {
        "RUN_SERIAL", "RESOURCE_LOCK", "RESOURCE_GROUPS", "COST", "FIXTURES_SETUP", "FIXTURES_CLEANUP", "FIXTURES_REQUIRED"}


def small_test_run(bdir: str, args: list[str], env: dict[str, str]) -> bool:
    """Only probe plain name filters. Other CTest options can change the selection or override parallelism."""
    if len(args) != 2 or args[0] not in ("-R", "--tests-regex"):
        return False
    cmd = ["ctest", "--test-dir", bdir, "--show-only=json-v1", *args]
    try:
        result = run_captured(resolve(cmd, env), env=env, cwd=ROOT)
        if result.returncode:
            return False
        tests = json.loads(result.stdout)["tests"]
        return isinstance(tests, list) and 1 <= len(tests) <= 4 and all(map(small_unit_test, tests))
    except (OSError, ValueError, KeyError, TypeError):
        return False


def cmd_test(r: Runner, args: list[str]) -> None:
    preset, rest = take_preset(args)
    bdir = build_dir(preset)
    require_built(bdir)
    r.env = msvc_env()
    env = test_env(r.env, r.run_id)
    _env_setdefault(env, "CTEST_PARALLEL_LEVEL", str(max(4, min(12, os.cpu_count() or 8))))
    tree = os.path.join(ROOT, [bdir, *option_values(rest, "--test-dir")][-1])
    # A relative path is below the tree, as CTest takes it. This run's own file goes to its temporary folder.
    own_junit = os.path.join(env[_find_key(env, "TEMP")], "ctest.xml")
    junit = os.path.join(tree, [own_junit, *option_values(rest, "--output-junit")][-1])
    evidence = Evidence(tree, run_results_dir(bdir, r.run_id), r.note)
    with test_slot(r, bdir, rest) as small:
        parallel = ["-j", "1"] if small else []
        evidence.clear()
        try:
            with evidence.attempt("first", junit):
                r.run("ctest", ["ctest", "--test-dir", bdir, "--output-on-failure", "--no-tests=error",
                                "--output-junit", own_junit, *game_resources(rest), *parallel, *rest],
                      env)
        finally:
            for line in evidence.crash_report():
                r.note(line)


def cmd_suite(r: Runner, args: list[str]) -> None:
    # The suite name may come before or after --preset.
    name: list[str] = []
    if args and not args[0].startswith("-"):
        name, args = [args[0]], args[1:]
    preset, rest = take_preset(args)
    bdir = build_dir(preset)
    require_built(bdir)
    r.env = msvc_env()
    test_suite(r, bdir, name + rest)


def cmd_build_report(r: Runner, args: list[str]) -> None:
    preset, rest = take_preset(args)
    bdir = build_dir(preset)
    r.run("build report", [sys.executable, "-I", os.path.join(ROOT, "tools", "build_report.py"), "report", "--build",
                           bdir, *rest])


def cmd_crashes(r: Runner, args: list[str]) -> None:
    if len(args) > 1 or args and args[0].startswith("-"):
        raise StepFailed("crashes", 2, ["error: usage: dev.cmd crashes [FOLDER]"])
    folder = os.path.abspath(args[0] if args else os.environ.get("ALAMO_CRASHDUMP_DIR")
                             or os.path.join(os.environ["LOCALAPPDATA"], "alamo", "crashes"))  # default_dump_dir()
    if args and not os.path.isdir(folder):
        raise StepFailed("crashes", 1, [f"error: no folder {folder}"])
    try:
        # A link given on purpose is followed, links inside the folder are not.
        crashes = read_crashes(files_below(os.path.realpath(folder) if is_link(folder) else folder))
    except OSError as e:
        raise StepFailed("crashes", 1, [f"error: {e}"]) from None
    lines = crash_lines(crashes)
    r.note(f"crash reports in {folder}: {len(crashes)}, different faults: {len(lines)}")
    for line in lines:
        r.note(line)


PLAY_TARGETS = ("alamo_game", "alamo_mod_check", "alamo_play")


def stage_command_center(bdir: str, root: str = ROOT) -> str:
    """Copies launcher/target/release/command-center.exe into <bdir>\\bin\\command-center.exe."""
    src = os.path.join(root, COMMAND_CENTER_EXE.replace("/", os.sep))
    if not os.path.isfile(src):
        raise StepFailed("stage command-center", 1, [f"error: {src} not found"], "run dev.cmd launcher")
    dest = os.path.join(bdir, "bin", "command-center.exe")
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    try:
        # A running Command Center holds its executable open on Windows. filecmp caches results by size and
        # mtime, which can miss a same-size rebuild written within one timestamp tick.
        filecmp.clear_cache()
        if os.path.isfile(dest) and filecmp.cmp(src, dest, shallow=False):
            return dest
        shutil.copy2(src, dest)
    except PermissionError as e:
        raise StepFailed("stage command-center", 1,
                         [f"error: could not update {dest} ({e}) — is Command Center still running?"],
                         "close Command Center and run the command again") from None
    return dest


def parse_play_args(args: list[str]) -> tuple[str, bool, list[str]]:
    preset, force_build, cc_args = DEFAULT_PRESET, False, []
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--":
            cc_args.extend(args[i + 1:])
            break
        if a == "--preset":
            if i + 1 >= len(args):
                raise SystemExit("dev.cmd play: --preset needs a value")
            preset = args[i + 1]
            i += 2
            continue
        if a == "--build":
            force_build = True
            i += 1
            continue
        cc_args.append(a)
        i += 1
    return preset, force_build, cc_args


def parse_sync_args(args: list[str]) -> tuple[str, bool]:
    preset, do_build = DEFAULT_PRESET, True
    it = iter(args)
    for a in it:
        if a == "--preset":
            preset = next(it, "")
            if not preset:
                raise SystemExit("dev.cmd sync: --preset needs a value")
        elif a == "--no-build":
            do_build = False
        else:
            raise SystemExit(f"dev.cmd sync: unknown argument '{a}'")
    return preset, do_build


def sync_refusal(branch: str, status: str) -> str | None:
    """Why dev.cmd sync must not touch the working tree, or None. Untracked files are no reason: the
    fast-forward leaves them alone, and cmd_sync has git refuse it when one is in the way of an incoming file."""
    if branch != "main":
        return f"checked out on '{branch}', not 'main': switch to main first (git switch main)"
    if any(not line.startswith("??") for line in status.splitlines()):
        return "tracked files have uncommitted changes; commit, stash or discard them before syncing main"
    return None


def launcher_cargo_args(verb: str, args: list[str]) -> list[str]:
    cargo_args = args[:args.index("--")] if "--" in args else args
    has_profile = any(a in ("--release", "--profile") or a.startswith("--profile=") for a in cargo_args)
    profile_args = [] if has_profile else (["--profile", "test-fast"] if verb == "test" else ["--release"])
    return [verb, *profile_args, "--locked", *args]


def cmd_launcher(r: Runner, args: list[str], verb: str, stage: bool = True) -> None:
    r.run(f"cargo {verb}", [os.path.join(ROOT, "launcher", "cargo.cmd"), *launcher_cargo_args(verb, args)])
    if verb == "build" and stage:
        dest = stage_command_center(build_dir(DEFAULT_PRESET))
        line = f"dev.cmd: staged {os.path.relpath(dest, ROOT)}"
        print(line, flush=True)
        r.log.write(line + "\n")


def cmd_play(r: Runner, args: list[str]) -> None:
    preset, force_build, cc_args = parse_play_args(args)
    bdir = build_dir(preset)
    bin_dir = os.path.join(bdir, "bin")
    game_exe = os.path.join(bin_dir, "alamo_game.exe")
    mod_check_exe = os.path.join(bin_dir, "alamo_mod_check.exe")
    src_cc = os.path.join(ROOT, COMMAND_CENTER_EXE.replace("/", os.sep))
    staged_cc = os.path.join(bin_dir, "command-center.exe")

    if (force_build or not os.path.isfile(game_exe) or not os.path.isfile(mod_check_exe)
            or other_compiler(bdir)):
        r.env = apply_local_ccache(msvc_env(), preset)
        if needs_configure(bdir, preset, r.env):
            configure(r, preset)
        build(r, bdir, PLAY_TARGETS)

    if force_build or not os.path.isfile(src_cc):
        cmd_launcher(r, [], "build", stage=False)
        staged_cc = stage_command_center(bdir)
    elif not os.path.isfile(staged_cc) or os.path.getmtime(src_cc) > os.path.getmtime(staged_cc):
        staged_cc = stage_command_center(bdir)

    cmd = [staged_cc, "--game-exe", game_exe, *cc_args]
    flags = getattr(subprocess, "DETACHED_PROCESS", 0) | getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
    subprocess.Popen(cmd, cwd=bin_dir, creationflags=flags)
    line = f"dev.cmd: launched {os.path.relpath(staged_cc, ROOT)} (game: {os.path.relpath(game_exe, ROOT)})"
    print(line, flush=True)
    r.log.write(line + "\n")


def sync_rebuild_needs(bdir: str, last_built: str, after: str, changed: list[str] | None, *, root: str = ROOT) -> tuple[bool, bool]:
    """Returns (need_cpp, need_launcher) for dev.cmd sync given build outputs, last built SHA, and changed files."""
    bin_dir = os.path.join(bdir, "bin")
    need_cpp = any(not os.path.isfile(os.path.join(bin_dir, exe))
                   for exe in ("alamo_game.exe", "alamo_mod_check.exe", "Play.exe"))
    need_launcher = not os.path.isfile(os.path.join(root, COMMAND_CENTER_EXE.replace("/", os.sep)))
    if not last_built:
        return True, True
    if last_built == after:
        return need_cpp, need_launcher
    if changed is None:
        return True, True
    if changed:
        import landing_gate
        try:
            need_cpp = need_cpp or landing_gate.needs_code(changed)
            need_launcher = need_launcher or landing_gate.needs_launcher(changed)
        except landing_gate.GateError:
            return True, True
    return need_cpp, need_launcher


def cmd_sync(r: Runner, args: list[str]) -> None:
    preset, do_build = parse_sync_args(args)
    refusal = sync_refusal(git_out(["rev-parse", "--abbrev-ref", "HEAD"], "sync"),
                           git_out(["status", "--porcelain"], "sync"))
    if refusal:
        raise SystemExit(f"dev.cmd sync: {refusal}")
    r.run("git fetch", ["git", "fetch", "origin", "--prune"])
    before = git_out(["rev-parse", "HEAD"], "sync")
    try:
        r.run("git merge --ff-only", ["git", "merge", "--ff-only", "--no-overwrite-ignore", "origin/main"])
    except StepFailed as e:
        e.remediation = ("move any untracked file git names above out of the way; otherwise local main has diverged "
                         "from origin/main: inspect with 'git log --oneline --left-right main...origin/main'")
        raise
    after = git_out(["rev-parse", "HEAD"], "sync")
    note = (f"dev.cmd: updated main {before[:12]} -> {after[:12]}" if before != after
            else f"dev.cmd: main is already up to date ({after[:12]})")
    print(note, flush=True)
    r.log.write(note + "\n")
    if do_build:
        bdir = build_dir(preset)
        bin_dir = os.path.join(bdir, "bin")
        synced_sha_path = os.path.join(bdir, ".synced_sha")
        last_built = ""
        with contextlib.suppress(OSError):
            with open(synced_sha_path, encoding="utf-8") as f:
                last_built = f.read().strip()
        changed: list[str] | None = []
        if last_built and last_built != after:
            p_diff = run_captured(["git", "diff", "--name-only", "--no-renames", f"{last_built}..{after}"],
                                  text=True, cwd=ROOT)
            changed = [line for line in p_diff.stdout.splitlines() if line] if p_diff.returncode == 0 else None
        need_cpp, need_launcher = sync_rebuild_needs(bdir, last_built, after, changed)
        if not need_cpp and not need_launcher and os.path.isfile(os.path.join(bin_dir, "command-center.exe")):
            stage_command_center(bdir)
            with contextlib.suppress(OSError):
                with open(synced_sha_path, "w", encoding="utf-8") as f:
                    f.write(after + "\n")
            ready = f"dev.cmd: {os.path.relpath(os.path.join(bin_dir, 'command-center.exe'), ROOT)} is already up to date"
            print(ready, flush=True)
            r.log.write(ready + "\n")
            return
        if need_cpp:
            r.env = apply_local_ccache(msvc_env(), preset)
            if needs_configure(bdir, preset, r.env):
                configure(r, preset)
            build(r, bdir, PLAY_TARGETS)
        if need_launcher:
            cmd_launcher(r, [], "build", stage=False)
        staged = stage_command_center(bdir)
        with contextlib.suppress(OSError):
            os.makedirs(bdir, exist_ok=True)
            with open(synced_sha_path, "w", encoding="utf-8") as f:
                f.write(after + "\n")
        ready = f"dev.cmd: {os.path.relpath(staged, ROOT)} is up to date (run dev.cmd play or double-click it)"
        print(ready, flush=True)
        r.log.write(ready + "\n")


def cmd_land(r: Runner, args: list[str]) -> None:
    r.run("land", [sys.executable, "-I", os.path.join(ROOT, "tools", "land.py"), *args])


def cmd_worktree(r: Runner, args: list[str]) -> None:
    r.run("worktree", [sys.executable, "-I", os.path.join(ROOT, "tools", "worktree_pool.py"), *args])


def cargo_metadata(r: Runner) -> dict:
    """`cargo metadata` of launcher/ for Windows x64, offline: the crates the launcher build just fetched."""
    step = "cargo metadata"
    cmd = [os.path.join(ROOT, "launcher", "cargo.cmd"), "metadata", "--format-version", "1", "--locked", "--offline",
           "--filter-platform", "x86_64-pc-windows-msvc"]
    print(f"dev.cmd: {step}", flush=True)
    r.log.write(f"\n=== {step}: {subprocess.list2cmdline(cmd)}\n")
    p = run_captured(cmd, cwd=os.path.join(ROOT, "launcher"))
    err = p.stderr.decode("utf-8", "replace")
    r.log.write(err)
    if p.returncode:
        raise StepFailed(step, p.returncode, err.splitlines())
    return json.loads(p.stdout.decode("utf-8"))


# ------------------------------------------------------------------------------------------------- packaging (#29)

PACKAGE_PRESET = "package"
PACKAGE_TARGETS = ("alamo_game", "alamo_headless", "alamo_play", "alamo_mod_check")
# Command Center, built by cargo (dev.cmd launcher) from launcher/ and shipped beside the game, which it picks up there
# on its first run, and alamo_mod_check.exe, which it runs for the mod list, conflicts and stacks (launcher/src/catalog.rs).
COMMAND_CENTER_EXE = "launcher/target/release/command-center.exe"
# Generated at package time from the crates command-center.exe is built from (command_center_notice).
COMMAND_CENTER_NOTICE = "licenses/command-center-third-party.txt"
# (path in the package, source): "bin:<name>" is the build tree's bin folder; anything else is relative to the
# checkout, and one "*" matches a versioned toolchain folder. #27 decision 3 lists what ships; Play.exe (alamo_play)
# is the double-click entry, since alamo_game alone exits with only a console line when no game folder is given;
# command-center.exe is the launcher with mods, profiles and saves (docs/DECISIONS.md "Command Center ships").
PACKAGE_FILES = (
    ("Play.exe", "bin:Play.exe"),
    ("command-center.exe", COMMAND_CENTER_EXE),
    ("alamo_game.exe", "bin:alamo_game.exe"),
    ("alamo_headless.exe", "bin:alamo_headless.exe"),
    ("alamo_mod_check.exe", "bin:alamo_mod_check.exe"),
    ("dxcompiler.dll", "bin:dxcompiler.dll"),
    ("dxil.dll", "bin:dxil.dll"),
    ("avcodec-62.dll", "bin:avcodec-62.dll"),
    ("avformat-62.dll", "bin:avformat-62.dll"),
    ("avutil-60.dll", "bin:avutil-60.dll"),
    ("amd_fidelityfx_loader_vk.dll", "bin:amd_fidelityfx_loader_vk.dll"),
    ("amd_fidelityfx_upscaler_vk.dll", "bin:amd_fidelityfx_upscaler_vk.dll"),
    ("libxess.dll", "bin:libxess.dll"),
    ("licenses/LICENSE.txt", "LICENSE"),
    ("licenses/lua-COPYRIGHT.txt", "toolchain/lua-*/COPYRIGHT"),
    ("licenses/miniaudio-LICENSE.txt", "toolchain/miniaudio-*/LICENSE"),
    ("licenses/smaa-LICENSE.txt", "engine/render/third_party/smaa/LICENSE.txt"),
    ("licenses/xegtao-LICENSE.txt", "engine/render/third_party/xegtao/LICENSE.txt"),
    ("licenses/ffmpeg-COPYING.LGPLv2.1.txt", "bin:COPYING.LGPLv2.1"),
    ("licenses/amd_fidelityfx_license.md", "bin:amd_fidelityfx_license.md"),
    ("licenses/intel_xess_license.txt", "bin:intel_xess_license.txt"),
    ("licenses/intel_xess_third-party-programs.txt", "bin:intel_xess_third-party-programs.txt"),
    ("licenses/dxc-LICENSE-LLVM.txt", "toolchain/dxc/LICENSE-LLVM.txt"),
    ("licenses/dxc-LICENSE-MIT.txt", "toolchain/dxc/LICENSE-MIT.txt"),
    ("licenses/dxc-LICENSE-MS.txt", "toolchain/dxc/LICENSE-MS.txt"),
)
# The symbols go in their own archive, never the package (docs/DECISIONS.md "Release symbols").
PACKAGE_SYMBOLS = (("alamo_game.pdb", "bin:alamo_game.pdb"), ("alamo_headless.pdb", "bin:alamo_headless.pdb"),
                   ("alamo_mod_check.pdb", "bin:alamo_mod_check.pdb"))
# Never in the package (#27 decision 3): fxc and its DLL, which the release build does not need; and the symbols.
NEVER_PACKAGED = re.compile(r"(^|/)(fxc\.exe|d3dcompiler_47\.dll)$|\.pdb$", re.I)


class PackageError(Exception):
    pass


def resolve_package_files(entries, bin_dir: str, root: str, symbols: bool = False) -> list[tuple[str, str]]:
    """(package path, source file) for every entry; every missing source is named at once. Outside the symbols
    archive, a never-packaged name is refused."""
    out, missing = [], []
    for dest, src in entries:
        if not symbols and NEVER_PACKAGED.search(dest):
            raise PackageError(f"{dest} must never be in the package")
        if src.startswith("bin:"):
            found = [os.path.join(bin_dir, src[4:])]
        else:
            found = sorted(glob.glob(os.path.join(root, src.replace("/", os.sep))))
        if len(found) != 1 or not os.path.isfile(found[0]):
            missing.append(f"{dest} ({src}{': ' + str(len(found)) + ' matches' if len(found) > 1 else ''})")
            continue
        out.append((dest, found[0]))
    if missing:
        raise PackageError("missing from the build: " + ", ".join(missing))
    return out


def file_sha256(path: str) -> tuple[str, int]:
    h, size = hashlib.sha256(), 0
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
            size += len(chunk)
    return h.hexdigest(), size


def package_manifest(commit: str, toolchain: dict, build_identity: dict, deps: dict, files, symbols) -> dict:
    def digests(items):
        return {dest: dict(zip(("sha256", "bytes"), file_sha256(src))) for dest, src in items}

    return {"commit": commit, "toolchain": toolchain, "build": build_identity, "dependencies": deps,
            "files": digests(files), "symbols": digests(symbols)}


def sha256sums(digests: dict[str, str]) -> str:
    """sha256sum's format (`sha256sum -c`, PowerShell Get-FileHash), sorted by path."""
    return "".join(f"{digests[p]}  {p}\n" for p in sorted(digests))


def dependency_versions(toolchain: str) -> dict[str, str]:
    """Versions from the toolchain's versioned folders (name-1.2.3) and the pinned DXC release."""
    out = {}
    for name in os.listdir(toolchain):
        m = re.fullmatch(r"([a-z]+)-(\d[\w.]*)", name)
        if m and os.path.isdir(os.path.join(toolchain, name)):
            if out.get(m.group(1), m.group(2)) != m.group(2):
                raise PackageError(f"toolchain holds two versions of {m.group(1)}: {out[m.group(1)]} and "
                                   f"{m.group(2)}; remove the old folder")
            out[m.group(1)] = m.group(2)
    try:
        with open(os.path.join(toolchain, "3_renderer_deps.cmd"), encoding="utf-8") as f:
            m = re.search(r"DirectXShaderCompiler/releases/download/v([\w.]+)/", f.read())
        if m:
            out["dxc"] = m.group(1)
    except OSError:
        pass
    return dict(sorted(out.items()))


def remove_build_outputs(bin_dir: str) -> list[str]:
    """Deletes the packaged files the build writes to bin, so this build relinks the executables and its post-build
    steps copy the DLLs and notices again: a file left over from an earlier build can never ship."""
    removed = []
    for _, src in (*PACKAGE_FILES, *PACKAGE_SYMBOLS):
        path = os.path.join(bin_dir, src[4:])
        if src.startswith("bin:") and os.path.isfile(path):
            os.remove(path)
            removed.append(src[4:])
    return removed


# A crate's licence files: at its top level the names that start with a licence word; one folder down (fonts/,
# licenses/) the names that hold one, and any .txt beside a font file, which is that font's licence.
LICENCE_WORDS = r"(licen[cs]e|copying|notice|copyright|unlicense|ofl|ufl)"
TOP_LICENCE_FILE = re.compile("^" + LICENCE_WORDS, re.I)
SUB_LICENCE_FILE = re.compile(LICENCE_WORDS, re.I)
NOT_LICENCE_DIRS = {"src", "tests", "benches", "examples", "target"}


def cargo_shipped_packages(metadata: dict) -> list[dict]:
    """The packages `cargo metadata` lists that the root crate reaches through normal or build dependencies (no
    dev-dependencies), without the root itself, sorted by name and version."""
    packages = {p["id"]: p for p in metadata["packages"]}
    nodes = {n["id"]: n for n in metadata["resolve"]["nodes"]}
    root = metadata["resolve"]["root"]
    seen, todo = set(), [root]
    while todo:
        node = todo.pop()
        if node in seen:
            continue
        seen.add(node)
        todo += [d["pkg"] for d in nodes[node]["deps"] if any(k["kind"] != "dev" for k in d["dep_kinds"])]
    seen.discard(root)
    return sorted((packages[i] for i in seen), key=lambda p: (p["name"], p["version"]))


def crate_licence_files(crate_dir: str) -> list[str]:
    """The licence files a crate ships, as paths relative to its folder with '/', sorted."""
    out = []
    for name in os.listdir(crate_dir):
        path = os.path.join(crate_dir, name)
        if os.path.isfile(path) and TOP_LICENCE_FILE.match(name):
            out.append(name)
        elif os.path.isdir(path) and name.lower() not in NOT_LICENCE_DIRS:
            sub = os.listdir(path)
            fonts = any(n.lower().endswith((".ttf", ".otf")) for n in sub)
            out += [f"{name}/{n}" for n in sub if os.path.isfile(os.path.join(path, n)) and
                    (SUB_LICENCE_FILE.search(n) or (fonts and n.lower().endswith(".txt")))]
    return sorted(out, key=str.lower)


def command_center_notice(metadata: dict) -> str:
    """licenses/command-center-third-party.txt: every crate command-center.exe is built from, with its declared licence,
    its repository and the licence files it ships. A text met before is named by the crate that carried it first."""
    lines = ["Command Center (command-center.exe): third-party notices", "",
             "command-center.exe is built from launcher/ with the Rust crates below (launcher/Cargo.lock, Windows x64,",
             "development-only crates left out). Each entry gives the crate, its licence as the crate declares it, its",
             "repository and the licence files the crate ships; a text already printed for an earlier crate is named",
             "instead of repeated.", ""]
    first_with: dict[str, str] = {}
    for p in cargo_shipped_packages(metadata):
        crate = f"{p['name']} {p['version']}"
        lines += ["=" * 100, crate, f"Licence: {p.get('license') or 'not declared'}"]
        if p.get("repository"):
            lines.append(f"Repository: {p['repository']}")
        crate_dir = os.path.dirname(p["manifest_path"])
        files = crate_licence_files(crate_dir)
        if not files:
            lines.append("The published crate holds no licence file; its licence text is in its repository.")
        for rel in files:
            with open(os.path.join(crate_dir, rel.replace("/", os.sep)), encoding="utf-8", errors="replace") as f:
                text = f.read().replace("\r\n", "\n").strip()
            key = hashlib.sha256(text.encode("utf-8")).hexdigest()
            if key in first_with:
                lines += ["", f"--- {rel}: the same text as {first_with[key]} above"]
            else:
                first_with[key] = f"{crate} {rel}"
                lines += ["", f"--- {rel}", text]
        lines.append("")
    return "\n".join(lines)


# ------------------------------------------------------------------------------------------------- package profile (#2131)

PROFILE_PRESET = "profile"
PACKAGE_PROFILE = os.path.join(ROOT, "cmake", "package.profdata")  # cmake/AlamoProfile.cmake reads it
LLVM_PROFDATA = os.path.join(LLVM, "bin", "llvm-profdata.exe")
TR_MOD = "1125571106"  # Thrawn's Revenge on the Steam Workshop
# Recipe in tests/benchmark -> the command that plays it. nebula_battle and water_battle are left out on purpose: they
# show what the profile does to a scene it was not trained on.
TRAINING_SCENES = {
    "space_battle": ["alamo_headless", "--runs", "1", "--warmup", "0", "--quiet", "--bench"],
    "land_battle": ["alamo_headless", "--runs", "1", "--warmup", "0", "--quiet", "--bench"],
    "galactic_late": ["alamo_headless", "--runs", "1", "--warmup", "0", "--quiet", "--bench"],
    "tr_fleet_battle": ["alamo_game", "--hidden", f"STEAMMOD={TR_MOD}", "--bench-scenario"],
}


def parse_training_args(args: list[str]) -> list[str]:
    """The scenes named with --scene, in training order; every scene without one."""
    named = []
    it = iter(args)
    for a in it:
        if a != "--scene":
            raise SystemExit(f"dev.cmd train-profile: unknown argument '{a}'")
        named.append(next(it, ""))
        if named[-1] not in TRAINING_SCENES:
            raise SystemExit(f"dev.cmd train-profile: no training scene '{named[-1]}' ({', '.join(TRAINING_SCENES)})")
    return [s for s in TRAINING_SCENES if s in named or not named]


def missing_training_data(scenes: list[str], env, isdir=os.path.isdir) -> list[str]:
    """What the scenes need and this machine lacks, one line each."""
    out = []
    foc = env.get("ALAMO_FOC_DATA", "")
    for var, what, folder in (("ALAMO_FOC_DATA", "Forces of Corruption", foc),
                              ("ALAMO_EAW_DATA", "the base game", env.get("ALAMO_EAW_DATA", ""))):
        if not folder:
            out.append(f"{var} is not set: the folder of {what} (docs/DEVELOPMENT.md \"Game data\")")
        elif not isdir(os.path.join(folder, "Data")):
            out.append(f"{var}: no Data folder in {folder} ({what})")
    if foc and any(f"STEAMMOD={TR_MOD}" in TRAINING_SCENES[s] for s in scenes):
        steamapps = os.path.normpath(os.path.join(foc, "..", "..", ".."))
        mod = os.path.join(steamapps, "workshop", "content", "32470", TR_MOD)
        if not isdir(mod):
            out.append(f"Thrawn's Revenge: {mod} not found; subscribe to Steam Workshop item {TR_MOD}")
    return out


def cmd_train_profile(r: Runner, args: list[str]) -> None:
    scenes = parse_training_args(args)
    missing = missing_training_data(scenes, os.environ)
    if missing:
        raise SystemExit("dev.cmd train-profile: missing game data:\n  " + "\n  ".join(missing))
    r.env = msvc_env()
    bdir = configure(r, PROFILE_PRESET)
    work = os.path.join(bdir, "training")
    shutil.rmtree(work, ignore_errors=True)
    # Every program of this tree writes its counts when it ends. Only the scenes' own runs are merged, not the build's
    # tools or the runs that make the scenes' saves.
    r.env["LLVM_PROFILE_FILE"] = os.path.join(work, "other-%m.profraw")
    build(r, bdir, "alamo_headless")
    build(r, bdir, "alamo_game")
    with test_slot(r, bdir):
        for scene in scenes:
            program, *options = TRAINING_SCENES[scene]
            r.run(f"make {scene}", [sys.executable, "-I", os.path.join(ROOT, "tools", "goldens", "bench_scenarios.py"),
                                    "materialize", scene, "--build", bdir, "--out", work,
                                    *[o for o in options if o.startswith("STEAMMOD=")]], r.env)
            r.run(f"play {scene}", [os.path.join(bdir, "bin", program + ".exe"), *options,
                                    os.path.join(work, scene + ".abench")],
                  {**r.env, "LLVM_PROFILE_FILE": os.path.join(work, scene + ".profraw")}, cwd=work)
    out = PACKAGE_PROFILE if len(scenes) == len(TRAINING_SCENES) else os.path.join(work, "trial.profdata")
    # --sparse leaves out functions that never ran. With their zero counts they would be moved out of the way as cold
    # code and optimised for size, although they only were not part of the training.
    r.run("merge profile", [LLVM_PROFDATA, "merge", "--sparse", "-o", out,
                            *[os.path.join(work, s + ".profraw") for s in scenes]])
    digest, size = file_sha256(out)
    print(f"dev.cmd: {out}: {len(profile_functions(out))} functions, {size / 1e6:.1f} MB, profile {digest[:16]}")


def profile_functions(path: str) -> set[tuple[str, int]]:
    """(name, hash of its control flow) of every function in a profile."""
    p = run_captured([LLVM_PROFDATA, "show", "--all-functions", path], text=True, encoding="utf-8")
    if p.returncode:
        raise StepFailed("read profile", p.returncode, p.stderr.splitlines())
    return parse_profile_functions(p.stdout)


def parse_profile_functions(text: str) -> set[tuple[str, int]]:
    return {(m[1], int(m[2], 16)) for m in re.finditer(r"^  (\S.*):\n    Hash: (0x[0-9a-f]+)$", text, re.M)}


def matched_functions(profile: set[tuple[str, int]], lists: list[str]) -> int:
    """How many functions of the profile the build has unchanged, from the lists tools/profile_compile.py wrote."""
    found = set()
    for path in lists:
        with open(path, encoding="utf-8") as f:
            source = f.readline().rstrip("\n")
            for line in f:
                name, _, digest = line.rstrip("\n").rpartition(" ")
                # A file-local function carries its source in the profile.
                found |= profile & {(name, int(digest)), (f"{source};{name}", int(digest))}
    return len(found)


def report_profile_match(r: Runner, bdir: str) -> None:
    ninja = resolve(["ninja", "-C", bdir, "-t", "inputs", "-E", *PACKAGE_TARGETS], r.env)
    p = run_captured(ninja, env=r.env, text=True, cwd=ROOT)
    lists = [os.path.join(bdir, line + ".functions") for line in p.stdout.splitlines() if line.endswith(".obj")]
    profile = profile_functions(PACKAGE_PROFILE)
    matched = matched_functions(profile, [path for path in lists if os.path.isfile(path)])
    text = (f"dev.cmd: profile {file_sha256(PACKAGE_PROFILE)[0][:16]}: {matched} of {len(profile)} functions matched "
            f"({100 * matched / max(len(profile), 1):.1f}%; docs/DEVELOPMENT.md \"Package profile\" says when to retrain)")
    print(text)
    r.log.write(text + "\n")


def package_refusal(commit: str, head: str, status: str, out_dir: str, root: str) -> str | None:
    """Why dev.cmd package must not run, or None. #27 decisions 2 and 3: the exact, clean HEAD, staged outside."""
    if commit != head:
        return f"--commit {commit[:12]} is not HEAD ({head[:12]}): check that commit out first"
    if status.strip():
        return "the tree has uncommitted changes; a package is built from a clean commit"
    inside = os.path.normcase(os.path.abspath(out_dir) + os.sep).startswith(os.path.normcase(os.path.abspath(root))
                                                                             + os.sep)
    if inside:
        return f"--out {out_dir} is inside the checkout; a package is staged outside the checkout"
    return None


def git_out(args: list[str], caller: str = "package") -> str:
    p = run_captured(["git", *args], text=True, cwd=ROOT)
    if p.returncode:
        raise SystemExit(f"dev.cmd {caller}: git {' '.join(args)} failed: {p.stderr.strip()}")
    return p.stdout.strip()


def cmd_package(r: Runner, args: list[str]) -> None:
    commit = out = None
    it = iter(args)
    for a in it:
        if a == "--commit":
            commit = next(it, "")
        elif a == "--out":
            out = next(it, "")
        else:
            raise SystemExit(f"dev.cmd package: unknown argument '{a}'")
    if not commit:
        raise SystemExit("dev.cmd package: --commit <sha> is required (the commit checked out, HEAD)")
    commit = git_out(["rev-parse", "--verify", commit + "^{commit}"])
    out = os.path.abspath(out or os.path.join(os.environ.get("LOCALAPPDATA", os.path.dirname(ROOT)), "alamo-dev",
                                              "packages"))
    refusal = package_refusal(commit, git_out(["rev-parse", "HEAD"]), git_out(["status", "--porcelain"]), out, ROOT)
    if refusal:
        raise SystemExit(f"dev.cmd package: {refusal}")
    r.env = msvc_env()
    bdir = configure(r, PACKAGE_PRESET)
    bin_dir = os.path.join(bdir, "bin")
    remove_build_outputs(bin_dir)
    build(r, bdir, PACKAGE_TARGETS)
    with contextlib.suppress(FileNotFoundError):  # cargo relinks a missing exe: nothing left over can ship
        os.remove(os.path.join(ROOT, COMMAND_CENTER_EXE.replace("/", os.sep)))
    cmd_launcher(r, [], "build", stage=False)
    notice = os.path.join(bdir, os.path.basename(COMMAND_CENTER_NOTICE))
    with open(notice, "w", encoding="utf-8", newline="\n") as f:
        f.write(command_center_notice(cargo_metadata(r)))
    try:
        files = resolve_package_files(PACKAGE_FILES, bin_dir, ROOT) + [(COMMAND_CENTER_NOTICE, notice)]
        symbols = resolve_package_files(PACKAGE_SYMBOLS, bin_dir, ROOT, symbols=True)
    except PackageError as e:
        raise StepFailed("stage package", 1, [f"error: {e}"],
                         "a listed file is missing: check the toolchain (dev.cmd doctor) and the build") from None
    name = f"alamo-{commit[:12]}"
    stage = os.path.join(out, name)
    shutil.rmtree(stage, ignore_errors=True)
    for dest, src in files:
        os.makedirs(os.path.dirname(os.path.join(stage, dest)), exist_ok=True)
        shutil.copy2(src, os.path.join(stage, dest))
    try:
        deps = dependency_versions(TOOLCHAIN)
    except PackageError as e:
        raise StepFailed("stage package", 1, [f"error: {e}"]) from None
    toolchain = {k: v for k, v in tool_identity(r.env).items() if k != "source"}  # the commit is the manifest's own
    with open(os.path.join(bdir, "build_identity.json"), encoding="utf-8") as f:
        build_identity = json.load(f)  # cmake/AlamoBuildIdentity.cmake
    manifest = package_manifest(commit, toolchain, build_identity, deps, files, symbols)
    with open(os.path.join(stage, "MANIFEST.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    digests = {dest: d["sha256"] for dest, d in manifest["files"].items()}
    digests["MANIFEST.json"] = file_sha256(os.path.join(stage, "MANIFEST.json"))[0]
    with open(os.path.join(stage, "SHA256SUMS"), "w", encoding="utf-8", newline="\n") as f:
        f.write(sha256sums(digests))
    package_zip, symbols_zip = os.path.join(out, name + ".zip"), os.path.join(out, name + "-pdb.zip")
    with zipfile.ZipFile(package_zip, "w", zipfile.ZIP_DEFLATED) as z:
        for dest in sorted([*digests, "SHA256SUMS"]):
            z.write(os.path.join(stage, dest), f"{name}/{dest}")
    with zipfile.ZipFile(symbols_zip, "w", zipfile.ZIP_DEFLATED) as z:
        for dest, src in symbols:
            z.write(src, f"{name}-pdb/{dest}")
    text = f"dev.cmd: package staged in {stage}\n  package: {package_zip}\n  symbols: {symbols_zip}"
    print(text)
    r.log.write(text + "\n")
    report_profile_match(r, bdir)


COMMANDS = {
    "play": cmd_play,
    "doctor": cmd_doctor,
    "configure": cmd_configure,
    "build": cmd_build,
    "build-objects": cmd_build_objects,
    "check": cmd_check,
    "test": cmd_test,
    "suite": cmd_suite,
    "package": cmd_package,
    "train-profile": cmd_train_profile,
    "build-report": cmd_build_report,
    "crashes": cmd_crashes,
    "launcher": lambda r, a: cmd_launcher(r, a, "build"),
    "launcher-test": lambda r, a: cmd_launcher(r, a, "test"),
    "sync": cmd_sync,
    "land": cmd_land,
    "worktree": cmd_worktree,
}


def main(argv: list[str]) -> int:
    if not argv or argv[0] in ("-h", "--help", "help"):
        print(__doc__)
        return 0 if argv else 2
    command, args = argv[0], argv[1:]
    if command == "selftest":
        return selftest()
    if command not in COMMANDS:
        print(f"dev.cmd: unknown command '{command}' ({', '.join([*COMMANDS, 'selftest'])})")
        return 2
    if command not in ("worktree",):
        ensure_worktree_toolchain()
    r = Runner(command, args)
    try:
        COMMANDS[command](r, args)
    except StepFailed as e:
        return r.finish(e)
    return r.finish(None)


# ------------------------------------------------------------------------------------------------- self-test

class _Tests(unittest.TestCase):
    def test_redirected_ctest_shares_the_target_tree_and_checkout_temp_lock(self):
        default = os.path.join(ROOT, "build")
        debug = os.path.join(default, "debug")
        other = os.path.join(ROOT, "other")
        redirected = test_directories(debug, ["synthetic", "--", "--test-dir", other])
        self.assertTrue(set(test_directories(other, [])) <= set(redirected))
        self.assertEqual(redirected, test_directories(other, [f"--test-dir={debug}"]))
        self.assertEqual(len(redirected), 3)
        self.assertEqual(len(test_directories(default, [])), 1)

    def test_small_lane_only_accepts_fast_synthetic_unit_commands(self):
        def eligible(name="alamo_core_tests", exe="alamo_core_unit_tests.exe", labels=("synthetic", "sim"), args=None):
            return small_unit_test({"name": name, "command": [exe, *(args if args is not None else ["--case", name])],
                                    "properties": [{"name": "LABELS", "value": list(labels)}]})

        self.assertTrue(eligible())
        self.assertTrue(eligible("alamo_formats_tests", "alamo_formats_tests.exe", args=[]))
        for label in ("retail", "vulkan", "validation", "traces", "slow", "bench", "unknown"):
            self.assertFalse(eligible(labels=["synthetic", label]), label)
        self.assertFalse(eligible(labels=[]))
        self.assertFalse(eligible("alamo_game_session_tests", "alamo_game_unit_tests.exe"))
        self.assertFalse(eligible(exe="alamo_game.exe"))
        self.assertFalse(eligible(args=["alamo_game.exe"]))

    def test_small_lane_uses_the_whole_ctest_selection(self):
        import tempfile
        from pathlib import Path

        env = msvc_env()
        with tempfile.TemporaryDirectory() as tmp:
            # CTest omits the command if the executable is missing. Listing never runs it.
            runner = Path(tmp, "alamo_core_unit_tests.exe")
            runner.touch()
            restricted = {
                "serial": "RUN_SERIAL TRUE", "heavy": "PROCESSORS 2", "costly": "COST 10",
                "locked": "RESOURCE_LOCK disk", "render": 'RESOURCE_GROUPS "game:1"', "long": "TIMEOUT 300",
            }
            lines = []
            for case, props in (dict.fromkeys(("one", "two", "three", "four", "five"), "") | restricted).items():
                name = f"alamo_{case}_tests"
                lines.append(f'add_test({name} "{runner.as_posix()}" --case {name})')
                lines.append(f'set_tests_properties({name} PROPERTIES LABELS "synthetic;sim" {props})')
            Path(tmp, "CTestTestfile.cmake").write_text("\n".join(lines), encoding="utf-8")
            self.assertTrue(small_test_run(tmp, ["-R", "one|two|three|four"], env))
            for pattern in ("one|two|three|four|five", "missing", *(f"one|{case}" for case in restricted)):
                with self.subTest(pattern=pattern):
                    self.assertFalse(small_test_run(tmp, ["-R", pattern], env))
            self.assertFalse(small_test_run(tmp, ["-R", "one", "-j", "12"], env))

    def test_command_exit_codes(self):
        for command, expected in (("help", 0), ("unknown-command", 2)):
            result = run_captured([os.environ["COMSPEC"], "/d", "/c", "dev.cmd", command], cwd=ROOT)
            self.assertEqual(result.returncode, expected, result.stderr)

    def test_a_failed_test_keeps_its_engine_files(self):
        from unittest import mock

        script = ("import os, pathlib, sys\n"
                  "folder = pathlib.Path(os.environ['ALAMO_LOG_DIR'])\n"
                  "folder.mkdir(parents=True)\n"
                  "(folder / 'engine-1.log').write_text('run')\n"
                  "(folder / 'app_20261231-210000_1.txt').write_text('reason: abort')\n"
                  "sys.exit(int(sys.argv[1]))\n")
        for given in ([], ["--output-junit", "mine.xml"], ["--output-junit=mine.xml"]):
            with self.subTest(given=given), tempfile.TemporaryDirectory() as tmp:
                # `tree` is the redirected one: the preset's own files and results stay out of it.
                preset, tree, logs = (os.path.join(tmp, name) for name in ("preset", "tree", "logs"))
                os.makedirs(tree)
                live = os.path.join(tree, "test-results", "live").replace("\\", "/")
                other = os.path.join(preset, "test-results", "live", "another_trees_entry")
                os.makedirs(other)
                with open(os.path.join(tree, "process.py"), "w", encoding="utf-8") as f:
                    f.write(script)
                with open(os.path.join(tree, "CTestTestfile.cmake"), "w", encoding="utf-8") as f:
                    for name, code in (("good", 0), ("bad", 1)):
                        f.write(f'add_test({name} "{sys.executable.replace(chr(92), "/")}" "-I" "process.py" "{code}")\n'
                                f'set_tests_properties({name} PROPERTIES ENVIRONMENT "ALAMO_LOG_DIR={live}/{name}")\n')
                this = sys.modules[__name__]
                with mock.patch.multiple(this, LOG_DIR=logs, build_dir=lambda _: preset, require_built=lambda _: None,
                                         test_slot=lambda *_: contextlib.nullcontext(False)), \
                        contextlib.redirect_stdout(io.StringIO()) as out:
                    r = Runner("test", [])
                    try:
                        with self.assertRaises(StepFailed):
                            cmd_test(r, ["--test-dir", tree, *given])
                    finally:
                        r.log.close()
                        shutil.rmtree(os.path.join(ROOT, "build", "tmp", r.run_id), ignore_errors=True)
                kept = os.path.join(run_results_dir(preset, r.run_id), "evidence")
                files = {os.path.relpath(path, kept).replace(os.sep, "/") for path in files_below(kept)}
                crash = "first/app_20261231-210000_1.txt"
                self.assertEqual(files, {"bad/first/engine-1.log", f"bad/{crash}", f"good/{crash}"}, out.getvalue())
                self.assertFalse(os.path.exists(live))
                self.assertTrue(os.path.isdir(other))
                with open(r.log_path, encoding="utf-8") as f:
                    for text in (f.read(), out.getvalue()):
                        self.assertRegex(text, r"(?m)^- 2 x app: abort, build unknown, newest 2026-12-31 21:00:00: .+_1\.txt$")
                        shown = re.search(r"^evidence: bad: (.+)$", text, re.M).group(1)
                        self.assertTrue(os.path.samefile(os.path.join(ROOT, shown), os.path.join(kept, "bad")), shown)
                self.assertEqual(os.path.isfile(os.path.join(tree, "mine.xml")), bool(given))

    def test_crashes_summarises_a_folder_and_only_reads_it(self):
        from unittest import mock

        def write(folder: str, name: str, place: str) -> str:
            os.makedirs(folder, exist_ok=True)
            path = os.path.join(folder, name)
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(f"reason: unhandled exception\naddress: 00007FF6 ({place})\nbuild: 6B37087A-1410000\n")
            return path

        logs = os.path.join(ROOT, "build", "tmp", f"crashes-selftest-{os.getpid()}")  # the log is shown relative to ROOT
        self.addCleanup(shutil.rmtree, logs, True)
        with tempfile.TemporaryDirectory() as tmp:
            crashes, other = os.path.join(tmp, "alamo", "crashes"), os.path.join(tmp, "other")
            paths = [write(crashes, f"app_20261231-2100{i // 5:02}_{i}.txt", f"app.exe+0x{i % 3}") for i in range(300)]
            write(os.path.join(other, "entry", "first"), "app_20261231-210000_1.txt", "b.exe+0x1")
            before = {path: os.stat(path).st_mtime_ns for path in paths}

            def run(args: list[str], folder: str) -> tuple[int, str]:
                with mock.patch.object(sys.modules[__name__], "LOG_DIR", logs), \
                        mock.patch.dict(os.environ, LOCALAPPDATA=tmp, ALAMO_CRASHDUMP_DIR=folder), \
                        contextlib.redirect_stdout(io.StringIO()) as out:
                    return main(["crashes", *args]), out.getvalue()

            code, text = run([], "")
            self.assertEqual(code, 0, text)
            self.assertIn(f"crash reports in {crashes}: 300, different faults: 3", text)
            self.assertIn("- 100 x app.exe+0x2 (unhandled exception), build 6B37087A-1410000, newest 2026-12-31 21:00:59: "
                          + shown_path(paths[299]), text)
            self.assertEqual({entry.path: entry.stat().st_mtime_ns for entry in os.scandir(crashes)}, before)
            for args, folder in (([], other), ([other], "")):
                code, text = run(args, folder)
                self.assertEqual(code, 0, text)
                self.assertIn("- 1 x b.exe+0x1", text)
            missing = os.path.join(tmp, "none")
            self.assertEqual(run([], missing)[0], 0)
            self.assertEqual(run([missing], "")[0], 1)
            self.assertEqual(run(["--all"], "")[0], 2)

    @unittest.skipUnless(os.path.isfile(os.path.join(ROOT, "build", "bin", "alamo_headless.exe")), "alamo_headless is not built")
    def test_reports_of_real_crashes_are_understood(self):
        # Crashes on purpose: a folder of their own keeps them out of this run's own crash report.
        for kind, fault in (("access", r"alamo_headless\.exe\+0x[0-9A-F]+ \(access violation\)"), ("abort", "alamo_headless: abort"),
                            ("hang", r"alamo_headless: hang of the .+ thread")):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as tmp:
                env = {**os.environ, "ALAMO_CRASHDUMP_DIR": tmp, "ALAMO_LOG_DIR": tmp, "ALAMO_CRASH_TEST": kind,
                       "ALAMO_HANG_SECONDS": "1", "ALAMO_HANG_ACTION": "terminate"}
                result = run_captured([os.path.join(ROOT, "build", "bin", "alamo_headless.exe")], env=env, timeout=60)
                self.assertNotEqual(result.returncode, 0)
                lines = crash_lines(read_crashes(files_below(tmp)))
                self.assertEqual(len(lines), 1, lines)
                self.assertRegex(lines[0], rf"^- 1 x {fault}, build [0-9A-F]{{8}}-[0-9A-F]+, newest \S+ \S+: .+\.txt$")

    def test_cancelling_cmd_before_python_dispatch(self):
        # Pause the venv interpreter at the script boundary until its launching cmd has exited.
        code = ("import runpy, sys; print('ready', flush=True); input(); "
                "sys.argv = ['tools/dev.py', 'help']; runpy.run_path(sys.argv[0], run_name='__main__')")
        cmd = [os.environ["COMSPEC"], "/d", "/c", r"toolchain\venv\Scripts\python.exe", "-I", "-c", code]
        outer = [sys._base_executable, "-I", "-c", "import subprocess, sys; subprocess.call(sys.argv[1:])"]
        for launch in (cmd, outer + cmd):
            with self.subTest(outer=launch != cmd), subprocess.Popen(
                    launch, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    creationflags=subprocess.CREATE_NO_WINDOW) as shell:
                self.assertEqual(shell.stdout.readline().strip(), b"ready")
                shell.kill()
                shell.wait(timeout=5)
                output, _ = shell.communicate(b"\n", timeout=10)
                self.assertIn(b"launcher exited during startup", output)

    def test_cancelling_cmd_stops_ctest_and_its_test(self):
        import _winapi
        import tempfile
        from pathlib import Path

        preset = next((p for p, d in load_presets().items() if (Path(d) / "CTestTestfile.cmake").exists()), None)
        if not preset:
            self.skipTest("dev.cmd test needs a configured build")
        with tempfile.TemporaryDirectory(dir=build_dir(preset)) as tmp:
            work = Path(tmp)
            # Use the base interpreter so the fixture's parent is CTest, not the venv redirector.
            python = Path(sys._base_executable).as_posix()
            (work / "CTestTestfile.cmake").write_text(
                f'add_test(cancel_dev_fixture "{python}" "-I" "hold.py")\n', encoding="utf-8")
            (work / "hold.py").write_text(
                "import os, time, pathlib\n"
                "pathlib.Path('pids.tmp').write_text(f'{os.getppid()} {os.getpid()}')\n"
                "os.replace('pids.tmp', 'pids')\n"
                "time.sleep(30)\n", encoding="utf-8")
            env = dict(os.environ, ALAMO_TEST_SLOT_DIR=tmp, ALAMO_TEST_SLOTS="1")
            cmd = [os.environ["COMSPEC"], "/d", "/c", "dev.cmd", "test", "--preset", preset,
                   "--test-dir", tmp, "-R", "cancel_dev_fixture"]
            with subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  creationflags=subprocess.CREATE_NO_WINDOW) as shell, contextlib.ExitStack() as stack:
                stack.callback(shell.kill)
                deadline = time.monotonic() + 30
                while not (work / "pids").exists():
                    if shell.poll() is not None:
                        self.fail(shell.communicate(timeout=5)[0].decode(errors="replace"))
                    if time.monotonic() >= deadline:
                        self.fail("CTest never started the cancellation fixture")
                    time.sleep(0.05)
                handles = []
                runner = test_slots.holder(tmp, 0)["pid"]
                for pid in [runner, *map(int, (work / "pids").read_text().split())]:
                    handle = _winapi.OpenProcess(_winapi.SYNCHRONIZE, False, pid)
                    stack.callback(_winapi.CloseHandle, handle)
                    handles.append(handle)
                shell.kill()
                if _winapi.WaitForMultipleObjects(handles, True, 5000):
                    _winapi.WaitForMultipleObjects(handles, True, 40000)  # let the fixture finish before cleanup
                    self.fail("dev.cmd, CTest or fixture survived cancellation")
                self.assertTrue(test_slots.is_free(tmp, 0))
                shell.communicate(timeout=5)  # the venv redirector has also released stdout

    def test_only_a_large_build_waits_for_a_build_slot(self):
        import tempfile
        from unittest import mock

        events = []

        class _FakeRunner:
            command, argv, env = "build", ["alamo_game"], None

            def run(self, step, cmd, env=None, cwd=ROOT):
                holder = test_slots.holder(test_slots.build_slot_dir(), 0)
                events.append(holder.get("command") == "dev.cmd build alamo_game")

        def acquire(*args, **kwargs):
            events.append("waits")
            other.release()  # the other build ends
            return test_slots.try_acquire(*args)

        with tempfile.TemporaryDirectory() as tmp, \
             mock.patch.dict(os.environ, ALAMO_TEST_SLOT_DIR=tmp, ALAMO_BUILD_SLOTS="1"), \
             mock.patch.object(test_slots, "acquire", acquire), \
             mock.patch.object(sys.modules[__name__], "pending_steps") as steps:
            build(_FakeRunner(), "b", None)
            self.assertEqual(events, [True])
            steps.assert_not_called()  # the dry run costs time, so only a busy machine pays for it
            for pending, clean, waits in ((SMALL_BUILD_STEPS, False, False), (SMALL_BUILD_STEPS + 1, False, True),
                                          (None, False, True), (0, True, True)):
                events.clear()
                steps.return_value = pending
                other = test_slots.try_acquire("another build", test_slots.build_slot_dir(), 1)
                build(_FakeRunner(), "b", None, clean)
                other.release()
                self.assertEqual(events, ["waits", True] if waits else [False], (pending, clean))
                self.assertTrue(test_slots.is_free(test_slots.build_slot_dir(), 0))

    def test_pending_steps_look_past_the_cmake_rerun(self):
        import tempfile

        ninja = shutil.which("ninja", path=os.path.join(TOOLCHAIN, "cmake", "bin"))
        if not ninja:
            self.skipTest("needs the toolchain's Ninja")

        class _FakeRunner:
            env = dict(os.environ, PATH=os.path.dirname(ninja))

        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "build.ninja"), "w", encoding="utf-8") as f:
                f.write("rule r\n  command = cmd /c echo $out\nrule cmake\n  command = cmd /c echo\n  generator = 1\n"
                        "build verify: r\nbuild build.ninja: cmake verify\n"
                        + "".join(f"build {n}.obj: r\n" for n in range(5))
                        + "build one: phony 0.obj\nbuild all: phony " + " ".join(f"{n}.obj" for n in range(5))
                        + "\ndefault all\n")
            self.assertEqual(pending_steps(_FakeRunner(), d, None), 5)
            self.assertEqual(pending_steps(_FakeRunner(), d, "one"), 1)
            self.assertIsNone(pending_steps(_FakeRunner(), d, "missing"))

    def test_object_groups_cover_default_graph_once(self):
        objects = [f"engine/{i}/CMakeFiles/test.dir/common.cpp.obj" for i in range(21)]
        inputs = [*objects, objects[1], "bin/test.exe", "lib/core.lib", "common.cpp"]
        primary = object_group(inputs, "primary")
        helper = object_group(list(reversed(inputs)), "helper")
        self.assertEqual(sorted(primary + helper), sorted(objects))
        self.assertEqual((len(primary), len(helper)), (13, 8))
        self.assertEqual(primary, object_group(list(reversed(inputs)), "primary"))

    def test_object_groups_leave_executable_prerequisites_for_final_build(self):
        inputs = [r"engine\render\anim\CMakeFiles\alamo_render_anim_tests.dir\tests\test_render_anim.cpp.obj",
                  "engine/render/anim/CMakeFiles/alamo_render_anim_tests.dir/tests/another.cpp.obj", "file.cpp.obj"]
        self.assertEqual(object_group(inputs, "primary") + object_group(inputs, "helper"), ["file.cpp.obj"])

    def test_ninja_excluded_objects_and_sources(self):
        ninja = "\n".join([
            r"build cmake_object_order_depends_target_alamo_sim: phony ||",
            r"build cmake_object_order_depends_target_alamo_cpu_check_tests: phony || bin\Play.exe cmake_object_order_depends_target_alamo_sim",
            r"build cmake_object_order_depends_target_transitive: phony || cmake_object_order_depends_target_alamo_cpu_check_tests",
            r"build engine\sim\a.cpp.obj: CXX C$:\repo\engine\sim\a.cpp | pch.pch || cmake_object_order_depends_target_alamo_sim",
            r"build engine\apps\cpu_check\t.cpp.obj: CXX C$:\repo\engine\apps\cpu_check\t.cpp || cmake_object_order_depends_target_alamo_cpu_check_tests",
            r"build engine\other\u.cpp.obj: CXX C$:\repo\engine\other\u.cpp || cmake_object_order_depends_target_transitive",
            r"build engine\direct\d.cpp.obj: CXX C$:\repo\engine\direct\d.cpp | bin\helper.dll",
        ])
        excluded = ninja_excluded_objects(ninja)
        self.assertEqual(excluded, {
            "engine/apps/cpu_check/t.cpp.obj",
            "engine/other/u.cpp.obj",
            "engine/direct/d.cpp.obj",
        })
        sources = ninja_object_sources(ninja, root=r"C:\repo")
        self.assertEqual(sources["engine/sim/a.cpp.obj"], "engine/sim/a.cpp")
        self.assertEqual(sources["engine/apps/cpu_check/t.cpp.obj"], "engine/apps/cpu_check/t.cpp")
        # Excluded objects are filtered out by object_group when passed explicitly.
        inputs = [r"engine\sim\a.cpp.obj", r"engine\apps\cpu_check\t.cpp.obj"]
        self.assertEqual(object_group(inputs, "primary", excluded=excluded)
                         + object_group(inputs, "helper", excluded=excluded),
                         [r"engine\sim\a.cpp.obj"])

    def test_object_groups_multi_shard_partition_and_primary_weight(self):
        objects = [f"engine/{i:03d}/CMakeFiles/t.dir/u.cpp.obj" for i in range(100)]
        for shards in (2, 3, 4, 6, 8, 14, 16):
            parts = [object_group(objects, "primary" if s == 0 else "helper", shard=s, shards=shards)
                     for s in range(shards)]
            combined = [p for part in parts for p in part]
            self.assertEqual(sorted(combined), sorted(objects), shards)
            self.assertEqual(len(combined), len(set(combined)), shards)
            for h in range(1, shards):
                self.assertLessEqual(len(parts[0]), len(parts[h]), (shards, h, [len(p) for p in parts]))
            # Determinism regardless of input order.
            self.assertEqual(
                parts[0],
                object_group(list(reversed(objects)), "primary", shard=0, shards=shards),
                shards,
            )

        # Skewed weights: LPT balances total cost across shards with primary near 0.95x helper cost.
        skewed_weights = {o: float(10000 if i < 6 else 500 + (i % 7) * 200) for i, o in enumerate(objects)}
        parts = [object_group(objects, "primary" if s == 0 else "helper", shard=s, shards=6, weights=skewed_weights)
                 for s in range(6)]
        loads = [sum(skewed_weights[o] for o in part) for part in parts]
        self.assertEqual(sorted(o for p in parts for o in p), sorted(objects))
        self.assertLess(max(loads[1:]) - min(loads[1:]), 2000.0)
        self.assertLessEqual(loads[0], max(loads[1:]))
        self.assertGreater(loads[0] / max(loads[1:]), 0.85)

        self.assertEqual(parse_build_objects_args(["primary"]),
                         {"role": "primary", "shard": None, "shards": 2, "scope": "all", "base": "HEAD^1"})
        self.assertEqual(parse_build_objects_args(["helper", "--shard", "2", "--shards", "14",
                                                   "--scope", "affected", "--base", "origin/main"]),
                         {"role": "helper", "shard": 2, "shards": 14, "scope": "affected", "base": "origin/main"})
        for bad in ([], ["other"], ["primary", "--shards", "0"], ["helper", "--shard", "4", "--shards", "4"],
                    ["primary", "--scope", "bogus"], ["primary", "--unknown"]):
            with self.assertRaises(SystemExit, msg=bad):
                parse_build_objects_args(bad)

    def test_tu_timings_fallback_and_shader_gen_pinning(self):
        import tempfile

        with tempfile.TemporaryDirectory() as d:
            def write(rel: str, text: str) -> None:
                p = os.path.join(d, rel.replace("/", os.sep))
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "w", encoding="utf-8") as f:
                    f.write(text)

            write("engine/a/include/alamo/a/big.hpp", "// " + ("x" * 10000) + "\n")
            write("engine/a/include/alamo/a/mid.hpp", '#include "alamo/a/big.hpp"\n')
            write("engine/a/src/heavy.cpp", '#include "alamo/a/mid.hpp"\n' + ("a" * 200))
            write("engine/a/src/light.cpp", "// tiny\n")
            write("engine/a/src/brand_new.cpp", '#include "alamo/a/mid.hpp"\n' + ("b" * 200))

            obj_sources = {
                "engine/a/heavy.cpp.obj": "engine/a/src/heavy.cpp",
                "engine/a/light.cpp.obj": "engine/a/src/light.cpp",
                "engine/a/brand_new.cpp.obj": "engine/a/src/brand_new.cpp",
            }
            objs = list(obj_sources)

            # Without tu-timings.json, fallback uses cpp_bytes + 0.08 * trans_hdr_bytes.
            w_est, hc, ec = estimate_tu_weights(d, obj_sources, objs, {})
            self.assertEqual((hc, ec), (0, 3))
            self.assertGreater(w_est["engine/a/heavy.cpp.obj"], w_est["engine/a/light.cpp.obj"] * 10)
            self.assertAlmostEqual(w_est["engine/a/heavy.cpp.obj"], w_est["engine/a/brand_new.cpp.obj"], delta=5.0)

            # With partial tu-timings.json, known TUs keep exact ms and brand_new scales into ms.
            cache = os.path.join(d, "ccache")
            os.makedirs(cache)
            with open(os.path.join(cache, "tu-timings.json"), "w", encoding="utf-8") as f:
                json.dump({"engine/a/heavy.cpp.obj": 5000, "engine/a/light.cpp.obj": 100}, f)
            loaded = load_tu_timings(cache)
            w_mix, hc2, ec2 = estimate_tu_weights(d, obj_sources, objs, loaded)
            self.assertEqual((hc2, ec2), (2, 1))
            self.assertEqual(w_mix["engine/a/heavy.cpp.obj"], 5000.0)
            self.assertEqual(w_mix["engine/a/light.cpp.obj"], 100.0)
            self.assertGreater(w_mix["engine/a/brand_new.cpp.obj"], 4000.0)

            # Direct DXC shader-gen targets (and INCLUDES matching generated shader dir) pin to primary,
            # while downstream targets only transitively chaining order-depends stay unpinned and have DXC
            # edges stripped from helper_build.ninja while keeping PCH deps intact.
            ninja = "\n".join([
                r"build engine\materials\generated\alamo_materials_spirv\ff_ps.spv: CUSTOM_COMMAND shaders\ff.hlsl",
                r"  COMMAND = cmd.exe /C toolchain\dxc\bin\x64\dxc.exe -spirv -Fo ff_ps.spv ff.hlsl",
                r"build engine\materials\generated\alamo_materials_spirv\ff_ps.h: CUSTOM_COMMAND engine\materials\generated\alamo_materials_spirv\ff_ps.spv",
                r"  COMMAND = cmake -P spv_to_header.cmake",
                r"build engine\materials\alamo_materials_spirv: phony engine\materials\generated\alamo_materials_spirv\ff_ps.h",
                r"build cmake_object_order_depends_target_alamo_pch: phony ||",
                r"build cmake_object_order_depends_target_alamo_materials: phony || cmake_object_order_depends_target_alamo_pch engine\materials\alamo_materials_spirv engine\materials\generated\alamo_materials_spirv\ff_ps.h",
                r"build cmake_object_order_depends_target_alamo_game_core: phony || cmake_object_order_depends_target_alamo_materials cmake_object_order_depends_target_alamo_pch",
                r"build engine\materials\programs.cpp.obj: CXX engine\materials\src\programs.cpp || cmake_object_order_depends_target_alamo_materials",
                r"  INCLUDES = -Ibuild\engine\materials\generated\alamo_materials_spirv",
                r"build engine\apps\game\host.cpp.obj: CXX engine\apps\game\src\host.cpp || cmake_object_order_depends_target_alamo_game_core",
                r"  INCLUDES = -Ibuild\generated",
                r"build engine\other\consumer.cpp.obj: CXX engine\other\consumer.cpp || cmake_object_order_depends_target_alamo_pch",
                r"  INCLUDES = -Ibuild\engine\materials\generated\alamo_materials_spirv",
            ]) + "\n"
            all_deps, obj_edges = _parse_ninja_edges(ninja)
            pinned, dxc_nodes = _ninja_shader_gen_plan_from_parsed(ninja, all_deps, obj_edges)
            self.assertEqual(pinned, {
                "engine/materials/programs.cpp.obj",
                "engine/other/consumer.cpp.obj",
            })
            self.assertNotIn("engine/apps/game/host.cpp.obj", pinned)
            self.assertEqual(ninja_shader_gen_objects(ninja), pinned)

            all_objs = list(obj_edges)
            primary_grp = object_group(all_objs, "primary", shard=0, shards=4, pinned_primary=pinned)
            helper_grps = [object_group(all_objs, "helper", shard=s, shards=4, pinned_primary=pinned) for s in range(1, 4)]
            self.assertTrue(pinned.issubset(set(primary_grp)))
            for hg in helper_grps:
                self.assertEqual(set(hg) & pinned, set())

            stripped = strip_ninja_shader_deps(ninja, dxc_nodes)
            self.assertIn("build cmake_object_order_depends_target_alamo_materials: phony || cmake_object_order_depends_target_alamo_pch\n", stripped)
            self.assertNotIn("alamo_materials_spirv", [l for l in stripped.splitlines() if l.startswith("build cmake_object_order_depends_target_alamo_materials:")][0])
            self.assertIn("cmake_object_order_depends_target_alamo_pch", stripped)

    def test_first_diagnostic_prefers_compiler_error(self):
        lines = ["[3/9] Building CXX object a.obj", "FAILED: a.obj", "a.cpp(3,5): error: use of undeclared identifier 'x'",
                 "ninja: build stopped: subcommand failed."]
        self.assertIn("undeclared identifier", first_diagnostic(lines))

    def test_first_diagnostic_linker_and_cmake(self):
        self.assertIn("undefined symbol", first_diagnostic(["FAILED: b.exe", "lld-link: error: undefined symbol: f"]))
        self.assertIn("LNK2019", first_diagnostic(["x", "b.obj : error LNK2019: unresolved external symbol f"]))  # cargo
        self.assertTrue(first_diagnostic(["-- ok", "CMake Error at x.cmake:3 (message):"]).startswith("CMake Error"))

    def test_first_diagnostic_test_failure_and_fallback(self):
        self.assertIn("Failed", first_diagnostic(["1/2 Test #1: a ....***Failed  0.1 sec"]))
        self.assertEqual(first_diagnostic(["", "last words", ""]), "last words")
        self.assertEqual(first_diagnostic([]), "(no output)")

    def test_first_diagnostic_suite_summary_not_command_line(self):
        lines = ["+ ctest.EXE --test-dir build --output-on-failure --no-tests=error -L ^synthetic$",
                 "Total: 204 passed, 0 failed, 0 skipped, 3 required entries missing"]
        self.assertTrue(first_diagnostic(lines).startswith("Total: 204 passed"))

    def test_check_plan_per_preset(self):
        self.assertEqual(check_plan("fast", None, False),
                         {"fresh": False, "clean": False, "suite": ["synthetic"], "analyze": False})
        self.assertEqual(check_plan("fast", "alamo_x_tests", True)["suite"],
                         ["synthetic", "--fast", "--", "-R", "^alamo_x_tests"])
        self.assertEqual(check_plan("debug", None, False),
                         {"fresh": False, "clean": False, "suite": ["synthetic"], "analyze": False})
        self.assertEqual(check_plan("full", None, False),
                         {"fresh": True, "clean": True, "suite": ["all"], "analyze": False})
        self.assertEqual(check_plan("package", None, False), check_plan("debug", None, False))
        # analyze: an incremental build, then clang-tidy compared with the baseline; no suite (the binaries are fast's).
        self.assertEqual(check_plan("analyze", None, False),
                         {"fresh": False, "clean": False, "suite": None, "analyze": True})
        # asan: an incremental AddressSanitizer build running the synthetic suite (--quick and --target apply).
        # Tests labelled no_asan (deliberate crashes that ASan intercepts) are left out.
        self.assertEqual(check_plan("asan", None, False),
                         {"fresh": False, "clean": False, "suite": ["synthetic", "--", "-LE", "^no_asan$"],
                          "analyze": False})
        self.assertEqual(check_plan("asan", "alamo_x_tests", True)["suite"],
                         ["synthetic", "--fast", "--", "-LE", "^no_asan$", "-R", "^alamo_x_tests"])
        self.assertEqual(check_plan("fast", None, False, no_source_lints=True)["suite"],
                         ["synthetic", "--", "-LE", "^source_lint$"])
        self.assertEqual(check_plan("asan", None, False, no_source_lints=True)["suite"],
                         ["synthetic", "--", "-LE", "^(no_asan|source_lint)$"])
        self.assertEqual(check_plan("full", None, False, no_source_lints=True)["suite"], ["all"])
        self.assertEqual(parse_check_args(["--preset", "fast", "--no-source-lints"]),
                         ("fast", None, False, True, False, False, None))
        self.assertEqual(parse_check_args(["--preset", "fast", "--no-source-lints", "--skip-configure"]),
                         ("fast", None, False, True, True, False, None))
        self.assertEqual(parse_check_args(["--preset", "fast", "--reconfigure"]),
                         ("fast", None, False, False, False, True, None))
        self.assertEqual(parse_check_args(["--target", "alamo_x_tests", "--quick"]),
                         ("fast", "alamo_x_tests", True, False, False, False, None))
        self.assertEqual(parse_check_args(["--preset", "fast", "--test-shard", "1/3", "--no-source-lints"]),
                         ("fast", None, False, True, False, False, (1, 3)))
        self.assertEqual(parse_check_args(["--test-shard=0/3"]),
                         ("fast", None, False, False, False, False, (0, 3)))
        self.assertEqual(check_plan("fast", None, False, no_source_lints=True, test_shard=(2, 3))["suite"],
                         ["synthetic", "--shard", "2/3", "--", "-LE", "^source_lint$"])
        for bad_args in (["--bogus"], ["--test-shard", "3/3"], ["--test-shard", "abc"], ["--test-shard"]):
            with self.assertRaises(SystemExit, msg=bad_args):
                parse_check_args(bad_args)
        for bad in (("nope", None, False), ("analyze", "alamo_x_tests", False), ("analyze", None, True)):
            with self.assertRaises(SystemExit):
                check_plan(*bad)
        with self.assertRaises(SystemExit):
            check_plan("analyze", None, False, no_source_lints=True)
        for bad_shard in (("analyze", None, False, (0, 3)), ("full", None, False, (0, 3)),
                          ("fast", "alamo_x_tests", False, (0, 3))):
            with self.assertRaises(SystemExit, msg=bad_shard):
                check_plan(bad_shard[0], bad_shard[1], bad_shard[2], test_shard=bad_shard[3])

    def test_check_test_shard_build_dispatch_and_ninja_file(self):
        import tempfile
        from unittest import mock

        class _FakeRunner:
            env = None

        with tempfile.TemporaryDirectory() as d:
            ninja_path = os.path.join(d, "build.ninja")
            with open(ninja_path, "w", encoding="utf-8") as f:
                f.write("# generated\n")

            shard_ninja = write_shard_targets_ninja(d, ["bin/alamo_fuzz_smoke.exe", "bin/alamo_sim_unit_tests.exe"])
            text = open(shard_ninja, encoding="utf-8").read()
            self.assertIn("include build.ninja\n", text)
            self.assertIn("build ci_shard_targets: phony ", text)
            self.assertIn(os.path.normpath("bin/alamo_fuzz_smoke.exe"), text)
            self.assertIn(os.path.normpath("bin/alamo_sim_unit_tests.exe"), text)

            full_builds: list[tuple[str, str | None, bool]] = []
            shard_builds: list[tuple[str, list[str], str]] = []
            suites: list[list[str]] = []

            with mock.patch.object(sys.modules[__name__], "msvc_env", return_value={}), \
                 mock.patch.object(sys.modules[__name__], "build_dir", return_value=d), \
                 mock.patch.object(sys.modules[__name__], "other_compiler", return_value=False), \
                 mock.patch.object(sys.modules[__name__], "build",
                                   side_effect=lambda r, bdir, target, clean=False: full_builds.append((bdir, target, clean))), \
                 mock.patch.object(sys.modules[__name__], "plan_shard_build_targets",
                                   return_value=["bin/alamo_fuzz_smoke.exe"]), \
                 mock.patch.object(sys.modules[__name__], "build_shard_targets",
                                   side_effect=lambda r, bdir, targets, label: shard_builds.append((bdir, targets, label))), \
                 mock.patch.object(sys.modules[__name__], "test_suite",
                                   side_effect=lambda r, bdir, suite: suites.append(suite)):
                # Shard 0 builds `all` (verifying alamo_game.exe / Play.exe / alamo_render.exe link).
                cmd_check(_FakeRunner(), ["--preset", "fast", "--skip-configure", "--no-source-lints", "--test-shard", "0/3"])
                self.assertEqual(len(full_builds), 1)
                self.assertEqual(len(shard_builds), 0)
                self.assertEqual(suites[-1], ["synthetic", "--shard", "0/3", "--", "-LE", "^source_lint$"])
                # Helper shard 1 builds ONLY the extracted shard targets.
                cmd_check(_FakeRunner(), ["--preset", "fast", "--skip-configure", "--no-source-lints", "--test-shard", "1/3"])
                self.assertEqual(len(full_builds), 1)
                self.assertEqual(shard_builds, [(d, ["bin/alamo_fuzz_smoke.exe"], "shard 1/3")])
                self.assertEqual(suites[-1], ["synthetic", "--shard", "1/3", "--", "-LE", "^source_lint$"])

    def test_check_skip_configure(self):
        import tempfile
        from unittest import mock

        class _FakeRunner:
            env = None

        with tempfile.TemporaryDirectory() as d:
            ninja_path = os.path.join(d, "build.ninja")
            cache_path = os.path.join(d, "CMakeCache.txt")

            def run_case(args: list[str], *, has_ninja: bool, wrong_compiler: bool = False,
                         cache_text: str = "CMAKE_CXX_COMPILER_LAUNCHER:STRING=\nALAMO_PCH:BOOL=ON\n",
                         env: dict[str, str] | None = None) -> list[tuple[str, bool]]:
                if has_ninja:
                    with open(ninja_path, "w", encoding="utf-8") as f:
                        f.write("# generated\n")
                elif os.path.exists(ninja_path):
                    os.remove(ninja_path)
                if cache_text is not None:
                    with open(cache_path, "w", encoding="utf-8") as f:
                        f.write(cache_text)
                elif os.path.exists(cache_path):
                    os.remove(cache_path)
                configured: list[tuple[str, bool]] = []
                built: list[tuple[str, str | None, bool]] = []
                tested: list[tuple[str, list[str]]] = []
                with mock.patch.object(sys.modules[__name__], "msvc_env", return_value=dict(env or {})), \
                     mock.patch.object(sys.modules[__name__], "use_local_ccache", return_value=False), \
                     mock.patch.object(sys.modules[__name__], "build_dir", return_value=d), \
                     mock.patch.object(sys.modules[__name__], "other_compiler", return_value=wrong_compiler), \
                     mock.patch.object(sys.modules[__name__], "configure",
                                       side_effect=lambda r, preset, fresh=False: (configured.append((preset, fresh)), d)[1]), \
                     mock.patch.object(sys.modules[__name__], "build",
                                       side_effect=lambda r, bdir, target, clean=False: built.append((bdir, target, clean))), \
                     mock.patch.object(sys.modules[__name__], "test_suite",
                                       side_effect=lambda r, bdir, suite: tested.append((bdir, suite))):
                    cmd_check(_FakeRunner(), args)
                self.assertEqual(len(built), 1)
                self.assertEqual(built[0][0], d)
                self.assertEqual(len(tested), 1)
                self.assertEqual(tested[0][0], d)
                return configured

            # Skips configure when --skip-configure is set, build.ninja exists, not fresh, same compiler.
            self.assertEqual(run_case(["--preset", "fast", "--skip-configure"], has_ninja=True), [])
            # Falls back to configure when build.ninja is missing.
            self.assertEqual(run_case(["--preset", "fast", "--skip-configure"], has_ninja=False), [("fast", False)])
            # Falls back to configure when preset requires fresh configure (full).
            self.assertEqual(run_case(["--preset", "full", "--skip-configure"], has_ninja=True), [("full", True)])
            # Falls back to configure when another compiler built the tree.
            self.assertEqual(run_case(["--preset", "fast", "--skip-configure"], has_ninja=True, wrong_compiler=True),
                             [("fast", False)])
            # Default skips configure when build.ninja + matching CMakeCache.txt exist.
            self.assertEqual(run_case(["--preset", "fast"], has_ninja=True), [])
            # Reconfigures when --reconfigure is passed or CMakeCache.txt launcher disagrees.
            self.assertEqual(run_case(["--preset", "fast", "--reconfigure"], has_ninja=True), [("fast", False)])
            self.assertEqual(run_case(["--preset", "fast"], has_ninja=True,
                                      env={"CMAKE_CXX_COMPILER_LAUNCHER": "ccache"}), [("fast", False)])

    def test_local_ccache_enablement_and_env(self):
        with tempfile.TemporaryDirectory() as d:
            tc = os.path.join(d, "toolchain")
            cc_exe = os.path.join(tc, f"ccache-{CCACHE_VERSION}", "bin", "ccache.exe")
            self.assertFalse(use_local_ccache("fast", {}, tc))
            os.makedirs(os.path.dirname(cc_exe), exist_ok=True)
            with open(cc_exe, "wb") as f:
                f.write(b"x")
            self.assertTrue(use_local_ccache("fast", {}, tc))
            self.assertTrue(use_local_ccache("debug", {}, tc))
            self.assertFalse(use_local_ccache("analyze", {}, tc))
            self.assertFalse(use_local_ccache("package", {}, tc))
            self.assertFalse(use_local_ccache("profile", {}, tc))
            self.assertFalse(use_local_ccache("fast", {"ALAMO_NO_CCACHE": "1"}, tc))
            self.assertFalse(use_local_ccache("fast", {"GITHUB_ACTIONS": "true"}, tc))
            applied = apply_local_ccache({"CCACHE_DIR": "E:\\cache"}, "fast", root="C:\\wt", toolchain_dir=tc)
            self.assertEqual(applied["CMAKE_CXX_COMPILER_LAUNCHER"], "ccache")
            self.assertEqual(applied["CCACHE_BASEDIR"], "C:\\wt")
            self.assertEqual(applied["CCACHE_DIR"], "E:\\cache")
            self.assertEqual(applied["CCACHE_DEPEND"], "1")
            self.assertEqual(applied["CCACHE_NOHASHDIR"], "1")
            self.assertTrue(applied["CCACHE_COMPILERCHECK"].startswith("string:"))
            # Case-insensitive PROGRAMDATA fallback (Windows os.environ uppercases keys).
            upper = apply_local_ccache({"PROGRAMDATA": "C:\\ProgramData", "LOCALAPPDATA": "C:\\Local"},
                                       "fast", root="C:\\wt", toolchain_dir=tc)
            self.assertEqual(_env_get(upper, "CCACHE_DIR"), os.path.join("C:\\ProgramData", "alamo-dev", "ccache"))

    def test_analyze_preset_has_its_own_build_folder(self):
        presets = load_presets()
        self.assertEqual(presets["analyze"], os.path.join(ROOT, "build-analyze"))
        self.assertEqual(presets["asan"], os.path.join(ROOT, "build-asan"))
        self.assertEqual(presets[PROFILE_PRESET], os.path.join(ROOT, "build-profile"))
        self.assertEqual(len(set(presets.values())), len(presets))

    def test_each_run_has_its_own_temp_and_result_folders(self):
        a, b = test_env({"PATH": "x"}, "20261122-010203-111"), test_env({"PATH": "x"}, "20261122-010203-222")
        self.assertEqual(a["TEMP"], os.path.join(ROOT, "build", "tmp", "20261122-010203-111"))
        self.assertEqual(a["TEMP"], a["TMP"])
        self.assertNotEqual(a["TEMP"], b["TEMP"])
        self.assertEqual(run_results_dir("E:\\b", "20261122-010203-111"),
                         os.path.join("E:\\b", "test-results", "runs", "20261122-010203-111"))

    def test_old_run_folders_are_pruned(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            names = [f"20261122-0000{i:02d}-{100 + i}" for i in range(25)] + ["keep-me"]
            for n in names:
                os.makedirs(os.path.join(d, n))
            prune_runs(d, keep=20)
            left = sorted(os.listdir(d))
            self.assertEqual(left, sorted(names[5:]))  # the 5 oldest runs go; a folder not named like a run stays

    def test_take_preset(self):
        self.assertEqual(take_preset(["--preset", "full", "-R", "x"]), ("full", ["-R", "x"]))
        self.assertEqual(take_preset(["--preset=full"]), ("full", []))
        self.assertEqual(take_preset(["-R", "^(a|b)$"]), (DEFAULT_PRESET, ["-R", "^(a|b)$"]))

    def test_presets_file(self):
        presets = load_presets()
        self.assertEqual(presets["fast"], os.path.join(ROOT, "build"))
        self.assertEqual(presets["debug"], os.path.join(ROOT, "build", "debug"))
        self.assertIn("full", presets)
        self.assertNotIn("base", presets)

    def test_resolve_uses_child_path(self):
        env = {"Path": os.path.dirname(sys.executable)}
        exe = os.path.splitext(os.path.basename(sys.executable))[0]
        self.assertEqual(os.path.normcase(resolve([exe, "-V"], env)[0]), os.path.normcase(sys.executable))
        self.assertEqual(resolve(["C:\\x\\y.exe"], env), ["C:\\x\\y.exe"])

    def test_elevation_warning_names_cause_and_both_fixes(self):
        text = elevation_warning(True)
        self.assertIn("warning", text.lower())
        self.assertIn("VK_LAYER_PATH", text)
        self.assertIn("unelevated", text)
        self.assertIn("HKLM\\SOFTWARE\\Khronos\\Vulkan\\ExplicitLayers", text)

    def test_no_elevation_warning_in_a_normal_shell(self):
        self.assertEqual(elevation_warning(False), "")

    def test_unknown_command_and_usage(self):
        self.assertEqual(main(["no-such-command"]), 2)

    # -------------------------------------------------------------------------------- dev.cmd package (#29)

    def _fake_tree(self, d: str, skip: tuple[str, ...] = ()) -> tuple[str, str]:
        """A source root and bin folder holding every file the package lists, except `skip`."""
        root, bdir = os.path.join(d, "src"), os.path.join(d, "bin")
        for dest, src in (*PACKAGE_FILES, *PACKAGE_SYMBOLS):
            if dest in skip:
                continue
            path = os.path.join(bdir, src[4:]) if src.startswith("bin:") else os.path.join(
                root, src.replace("*", "1.0").replace("/", os.sep))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as f:
                f.write(dest)
        return root, bdir

    def test_package_lists_the_runtime_and_licence_notices(self):
        dests = {d for d, _ in PACKAGE_FILES}
        for name in ("Play.exe", "command-center.exe", "alamo_game.exe", "alamo_headless.exe",
                     "alamo_mod_check.exe", "dxcompiler.dll", "dxil.dll", "avcodec-62.dll",
                     "avformat-62.dll", "avutil-60.dll", "amd_fidelityfx_loader_vk.dll",
                     "amd_fidelityfx_upscaler_vk.dll", "libxess.dll"):
            self.assertIn(name, dests)
        notices = " ".join(d for d in dests if d.startswith("licenses/"))
        self.assertIn("licenses/LICENSE.txt", dests)  # the project's own
        for part in ("lua", "miniaudio", "smaa", "xegtao", "ffmpeg", "fidelityfx", "xess", "dxc"):
            self.assertIn(part, notices.lower())
        self.assertEqual({d for d, _ in PACKAGE_SYMBOLS}, {"alamo_game.pdb", "alamo_headless.pdb",
                                                          "alamo_mod_check.pdb"})

    def test_package_never_holds_fxc_d3dcompiler_or_pdbs(self):
        for d, _ in PACKAGE_FILES:
            self.assertIsNone(NEVER_PACKAGED.search(d), d)
        for bad in ("fxc.exe", "D3DCompiler_47.dll", "alamo_game.pdb", "x/command-center.pdb"):
            self.assertIsNotNone(NEVER_PACKAGED.search(bad), bad)
        self.assertIsNone(NEVER_PACKAGED.search("command-center.exe"))
        with self.assertRaises(PackageError):
            resolve_package_files((("fxc.exe", "bin:fxc.exe"),), "E:\\nowhere", "E:\\nowhere")

    def test_package_resolves_every_file_and_names_all_missing(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            root, bdir = self._fake_tree(d)
            files = resolve_package_files(PACKAGE_FILES, bdir, root)
            self.assertEqual([dest for dest, _ in files], [dest for dest, _ in PACKAGE_FILES])
            self.assertTrue(all(os.path.isfile(src) for _, src in files))
        with tempfile.TemporaryDirectory() as d:
            root, bdir = self._fake_tree(d, skip=("libxess.dll", "licenses/lua-COPYRIGHT.txt"))
            with self.assertRaises(PackageError) as e:
                resolve_package_files(PACKAGE_FILES, bdir, root)
            self.assertIn("libxess.dll", str(e.exception))
            self.assertIn("lua-COPYRIGHT.txt", str(e.exception))

    def test_package_command_center_notice_lists_every_shipped_crate_once(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            def crate(name: str, files: dict[str, str]) -> str:
                for rel, text in files.items():
                    path = os.path.join(d, name, rel.replace("/", os.sep))
                    os.makedirs(os.path.dirname(path), exist_ok=True)
                    with open(path, "w", encoding="utf-8", newline="") as f:
                        f.write(text)
                return os.path.join(d, name, "Cargo.toml")

            mit = "MIT License\r\nCopyright (c) Someone\r\n"
            pkgs = [
                {"id": "root", "name": "command-center", "version": "0.1.0", "license": None,
                 "manifest_path": crate("root", {"Cargo.toml": "", "LICENSE": "ours"})},
                {"id": "a", "name": "alpha", "version": "1.0.0", "license": "MIT OR Apache-2.0",
                 "repository": "https://example.invalid/alpha",
                 "manifest_path": crate("a", {"Cargo.toml": "", "LICENSE-MIT": mit, "LICENSE-APACHE": "Apache",
                                              "src/license.rs": "code", "README.md": "readme"})},
                {"id": "b", "name": "beta", "version": "2.0.0", "license": "MIT",
                 "manifest_path": crate("b", {"Cargo.toml": "", "LICENSE": mit})},
                {"id": "f", "name": "fonts", "version": "0.3.0", "license": "OFL-1.1",
                 "manifest_path": crate("f", {"Cargo.toml": "", "fonts/X.ttf": "", "fonts/X.txt": "font licence",
                                              "fonts/OFL.txt": "ofl"})},
                {"id": "n", "name": "nofile", "version": "1.0.0", "license": "Apache-2.0",
                 "manifest_path": crate("n", {"Cargo.toml": ""})},
                {"id": "t", "name": "testonly", "version": "1.0.0", "license": "MIT",
                 "manifest_path": crate("t", {"Cargo.toml": "", "LICENSE": "test only"})},
                {"id": "u", "name": "unused", "version": "1.0.0", "license": "MIT",
                 "manifest_path": crate("u", {"Cargo.toml": "", "LICENSE": "not reached"})},
            ]
            normal, build, dev = [{"kind": None}], [{"kind": "build"}], [{"kind": "dev"}]
            meta = {"packages": pkgs, "resolve": {"root": "root", "nodes": [
                {"id": "root", "deps": [{"pkg": "a", "dep_kinds": normal}, {"pkg": "t", "dep_kinds": dev},
                                        {"pkg": "f", "dep_kinds": build}]},
                {"id": "a", "deps": [{"pkg": "b", "dep_kinds": normal}, {"pkg": "n", "dep_kinds": normal}]},
                {"id": "b", "deps": [{"pkg": "a", "dep_kinds": normal}]},  # a cycle is walked once
                {"id": "f", "deps": []}, {"id": "n", "deps": []}, {"id": "t", "deps": []}, {"id": "u", "deps": []}]}}
            self.assertEqual([p["name"] for p in cargo_shipped_packages(meta)], ["alpha", "beta", "fonts", "nofile"])
            self.assertEqual(crate_licence_files(os.path.dirname(pkgs[1]["manifest_path"])),
                             ["LICENSE-APACHE", "LICENSE-MIT"])
            self.assertEqual(crate_licence_files(os.path.dirname(pkgs[3]["manifest_path"])),
                             ["fonts/OFL.txt", "fonts/X.txt"])
            text = command_center_notice(meta)
            self.assertNotIn("\r", text)
            for want in ("alpha 1.0.0\nLicence: MIT OR Apache-2.0\nRepository: https://example.invalid/alpha",
                         "--- LICENSE-MIT\nMIT License\nCopyright (c) Someone",
                         "--- LICENSE: the same text as alpha 1.0.0 LICENSE-MIT above",
                         "--- fonts/X.txt\nfont licence", "nofile 1.0.0\nLicence: Apache-2.0\nThe published crate "
                         "holds no licence file"):
                self.assertIn(want, text)
            for absent in ("command-center 0.1.0", "testonly", "unused", "ours", "readme", "code"):
                self.assertNotIn(absent, text)

    def test_package_build_outputs_are_removed_before_the_build(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            root, bdir = self._fake_tree(d)
            with open(os.path.join(bdir, "alamo_tools.exe"), "w") as f:
                f.write("not packaged")
            removed = remove_build_outputs(bdir)
            self.assertIn("libxess.dll", removed)
            self.assertIn("alamo_game.pdb", removed)
            self.assertEqual(os.listdir(bdir), ["alamo_tools.exe"])
            self.assertTrue(os.path.isfile(os.path.join(root, "LICENSE")))  # sources outside bin stay

    def test_package_manifest_and_checksums(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            a, b = os.path.join(d, "a.exe"), os.path.join(d, "b.txt")
            with open(a, "wb") as f:
                f.write(b"abc")
            with open(b, "wb") as f:
                f.write(b"")
            m = package_manifest("0123456789abcdef0123456789abcdef01234567", {"msvc": "14.44"},
                                 {"compiler": "MSVC 19.44", "lto": "none"}, {"lua": "5.0.2"},
                                 [("alamo.exe", a), ("licenses/b.txt", b)], [("alamo.pdb", b)])
            self.assertEqual(m["commit"], "0123456789abcdef0123456789abcdef01234567")
            self.assertEqual(m["toolchain"], {"msvc": "14.44"})
            self.assertEqual(m["build"], {"compiler": "MSVC 19.44", "lto": "none"})
            self.assertEqual(m["dependencies"], {"lua": "5.0.2"})
            # Expected digests: SHA-256 of "abc" and of the empty string (FIPS 180-2 examples).
            abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
            empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
            self.assertEqual(m["files"]["alamo.exe"], {"sha256": abc, "bytes": 3})
            self.assertEqual(m["files"]["licenses/b.txt"], {"sha256": empty, "bytes": 0})
            self.assertEqual(m["symbols"]["alamo.pdb"]["sha256"], empty)
            self.assertEqual(hashlib.sha256(b"abc").hexdigest(), abc)
            sums = sha256sums({"alamo.exe": abc, "MANIFEST.json": empty})
            self.assertEqual(sums, f"{empty}  MANIFEST.json\n{abc}  alamo.exe\n")

    def test_a_tree_of_another_compiler_is_configured_afresh(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            self.assertFalse(other_compiler(d))  # a new tree
            os.makedirs(os.path.join(d, "CMakeFiles", "4.4.4"))
            for compiler, other in (("E:/x/msvc/bin/cl.exe", True), ("E:/x/toolchain/llvm-20.1.8/bin/clang-cl.exe", True),
                                    (os.path.join(LLVM, "bin", "clang-cl.exe").replace("\\", "/"), False)):
                with open(os.path.join(d, "CMakeFiles", "4.4.4", "CMakeCXXCompiler.cmake"), "w", encoding="utf-8") as f:
                    f.write(f'set(CMAKE_CXX_COMPILER "{compiler}")\nset(CMAKE_CXX_COMPILER_ARG1 "")\n')
                self.assertEqual(other_compiler(d), other, compiler)

    def test_every_llvm_pin_names_one_version(self):
        for rel, pattern in (("cmake/clang-cl.cmake", r"ALAMO_LLVM_VERSION ([\d.]+)"),
                             ("toolchain/14_llvm.cmd", r"LLVM_VER=([\d.]+)"), ("toolchain/2_setup.cmd", r"llvm-([\d.]+)\\"),
                             ("toolchain/2_setup.cmd", r"echo LLVM ([\d.]+),")):
            with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
                self.assertEqual(set(re.findall(pattern, f.read())), {LLVM_VERSION}, rel)

    def test_every_ccache_pin_names_one_version(self):
        for rel, pattern in ((".github/workflows/landing.yml", r'ALAMO_CCACHE_VERSION:\s*"([\d.]+)"'),
                             ("toolchain/15_ccache.cmd", r"CCACHE_VER=([\d.]+)"),
                             ("toolchain/2_setup.cmd", r"ccache-([\d.]+)\\")):
            with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
                self.assertEqual(set(re.findall(pattern, f.read())), {CCACHE_VERSION}, rel)

    def test_doctor_slim_flag_and_unknown_args(self):
        from unittest import mock

        calls: list[list[str]] = []

        class _FakeRunner:
            env = None

            def run(self, step: str, cmd: list[str], env=None, cwd=ROOT) -> None:
                calls.append(cmd)

        with mock.patch.object(sys.modules[__name__], "is_elevated", return_value=True), \
             mock.patch.object(sys.modules[__name__], "msvc_env", return_value={}), \
             mock.patch.object(sys.modules[__name__], "tool_identity", return_value={}):
            cmd_doctor(_FakeRunner(), ["--engine-only", "--slim"])
            self.assertEqual(calls[-1], [os.path.join(TOOLCHAIN, "2_setup.cmd"), "--check", "--engine-only", "--slim"])
            with self.assertRaises(SystemExit):
                cmd_doctor(_FakeRunner(), ["--bogus"])

    def test_package_dependency_versions_from_the_toolchain(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            for name in ("lua-5.0.2", "miniaudio-0.11.25", "ffmpeg-8.1.3", "fidelityfx-2.4.0", "xess-3.0.2", "dxc",
                         "venv", "msvc"):
                os.makedirs(os.path.join(d, name))
            with open(os.path.join(d, "3_renderer_deps.cmd"), "w", encoding="utf-8") as f:
                f.write("set DXC_URL=https://github.com/microsoft/DirectXShaderCompiler/releases/download/"
                        "v1.8.2407/dxc_2024_07_31.zip\n")
            self.assertEqual(dependency_versions(d), {"dxc": "1.8.2407", "ffmpeg": "8.1.3", "fidelityfx": "2.4.0",
                                                      "lua": "5.0.2", "miniaudio": "0.11.25", "xess": "3.0.2"})
            os.makedirs(os.path.join(d, "lua-5.4.0"))
            with self.assertRaises(PackageError):
                dependency_versions(d)

    def test_package_refuses_another_commit_a_dirty_tree_or_a_folder_inside_the_checkout(self):
        head = "0123456789abcdef0123456789abcdef01234567"
        self.assertIsNone(package_refusal(head, head, "", "E:\\packages", "E:\\repo"))
        self.assertIn("is not HEAD", package_refusal("fedcba9876543210fedcba9876543210fedcba98", head, "", "E:\\p",
                                                     "E:\\repo"))
        self.assertIn("uncommitted", package_refusal(head, head, " M tools/dev.py", "E:\\p", "E:\\repo"))
        self.assertIn("outside the checkout", package_refusal(head, head, "", "E:\\repo\\build\\pkg", "E:\\repo"))
        self.assertIsNone(package_refusal(head, head, "", "E:\\repo-packages", "E:\\repo"))

    def test_stage_command_center_copies_into_build_bin(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, COMMAND_CENTER_EXE.replace("/", os.sep))
            os.makedirs(os.path.dirname(src), exist_ok=True)
            with open(src, "wb") as f:
                f.write(b"cc-binary")
            bdir = os.path.join(d, "build")
            dest = stage_command_center(bdir, root=d)
            self.assertEqual(dest, os.path.join(bdir, "bin", "command-center.exe"))
            with open(dest, "rb") as f:
                self.assertEqual(f.read(), b"cc-binary")
            os.utime(dest, (1000000000, 1000000000))
            self.assertEqual(stage_command_center(bdir, root=d), dest)
            self.assertEqual(os.stat(dest).st_mtime, 1000000000)
            src_times = os.stat(src).st_atime_ns, os.stat(src).st_mtime_ns
            with open(src, "wb") as f:
                f.write(b"cc-change")
            # A same-size rebuild inside one timestamp tick: the copy must still see the new bytes.
            os.utime(src, ns=src_times)
            stage_command_center(bdir, root=d)
            with open(dest, "rb") as f:
                self.assertEqual(f.read(), b"cc-change")

    def test_training_scenes(self):
        self.assertEqual(parse_training_args([]), list(TRAINING_SCENES))
        self.assertEqual(parse_training_args(["--scene", "land_battle", "--scene", "space_battle"]),
                         ["space_battle", "land_battle"])
        for bad in (["--scene"], ["--scene", "nebula_battle"], ["land_battle"]):
            with self.assertRaises(SystemExit):
                parse_training_args(bad)
        for scene, (program, *_) in TRAINING_SCENES.items():
            with open(os.path.join(ROOT, "tests", "benchmark", scene + ".abench"), encoding="utf-8") as f:
                self.assertEqual("host game" in f.read().splitlines(), program == "alamo_game", scene)

    def test_missing_training_data_is_named(self):
        lib = os.path.join("L:", "steamapps")
        env = {"ALAMO_FOC_DATA": os.path.join(lib, "common", "EaW", "corruption"),
               "ALAMO_EAW_DATA": os.path.join(lib, "common", "EaW", "GameData")}
        every = list(TRAINING_SCENES)
        self.assertEqual(missing_training_data(every, env, isdir=lambda d: True), [])
        only_game = missing_training_data(every, env, isdir=lambda d: "workshop" not in d)
        self.assertEqual(len(only_game), 1)
        self.assertIn(os.path.join(lib, "workshop", "content", "32470", TR_MOD), only_game[0])
        self.assertEqual(missing_training_data(["land_battle"], env, isdir=lambda d: "workshop" not in d), [])
        unset = missing_training_data(every, {}, isdir=lambda d: True)
        self.assertEqual([line.split()[0] for line in unset], ["ALAMO_FOC_DATA", "ALAMO_EAW_DATA"])
        self.assertIn("no Data folder", missing_training_data(every, env, isdir=lambda d: False)[0])

    def test_matched_functions_need_the_name_the_source_and_the_hash(self):
        import tempfile
        profile = parse_profile_functions("Counters:\n  ?a@@YAXXZ:\n    Hash: 0x0a\n    Counters: 2\n"
                                          "  ../x.cpp;?b@?A0x1@@YAXXZ:\n    Hash: 0x0b\n    Counters: 1\n"
                                          "  ?gone@@YAXXZ:\n    Hash: 0x0c\n    Counters: 1\nFunctions shown: 3\n")
        self.assertEqual(len(profile), 3)
        with tempfile.TemporaryDirectory() as d:
            def functions(name, *lines):
                with open(os.path.join(d, name), "w", encoding="utf-8", newline="\n") as f:
                    f.write("".join(line + "\n" for line in lines))
                return os.path.join(d, name)

            x = functions("x", "../x.cpp", "?a@@YAXXZ 10", "?b@?A0x1@@YAXXZ 11", "?new@@YAXXZ 12")
            y = functions("y", "../y.cpp", "?a@@YAXXZ 10", "?b@?A0x1@@YAXXZ 11")  # the same name in another file
            edited = functions("z", "../x.cpp", "?a@@YAXXZ 99", "?b@?A0x1@@YAXXZ 11")
            self.assertEqual(matched_functions(profile, [x, y]), 2)
            self.assertEqual(matched_functions(profile, [y]), 1)
            self.assertEqual(matched_functions(profile, [edited]), 1)

    def test_profile_launcher_passes_a_relative_source_and_keeps_the_function_list(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            tree = os.path.join(d, "build-x")
            os.makedirs(tree)
            compiler = os.path.join(d, "compiler.py")  # stands in for clang-cl
            with open(compiler, "w", encoding="utf-8") as f:
                f.write("import sys\nprint('Funcname=?a@@YAXXZ, Hash=10 in building ' + sys.argv[-1], file=sys.stderr)\n"
                        "print('../x.cpp: warning: w', file=sys.stderr)\nsys.exit(3)\n")
            p = run_captured([sys.executable, "-I", os.path.join(ROOT, "tools", "profile_compile.py"), sys.executable,
                              compiler, "/Fox.obj", os.path.join(d, "x.cpp")], cwd=tree, text=True)
            self.assertEqual((p.returncode, p.stderr.strip()), (3, "../x.cpp: warning: w"))
            with open(os.path.join(tree, "x.obj.functions"), encoding="utf-8") as f:
                self.assertEqual(f.read(), "../x.cpp\n?a@@YAXXZ 10\n")

    def test_parse_play_and_sync_args_and_sync_refusal(self):
        self.assertEqual(parse_play_args([]), (DEFAULT_PRESET, False, []))
        self.assertEqual(parse_play_args(["--build", "--preset", "debug", "--profile", "TR", "--launch"]),
                         ("debug", True, ["--profile", "TR", "--launch"]))
        self.assertEqual(parse_play_args(["--", "--build", "--preset", "x"]),
                         (DEFAULT_PRESET, False, ["--build", "--preset", "x"]))
        self.assertEqual(parse_sync_args([]), (DEFAULT_PRESET, True))
        self.assertEqual(parse_sync_args(["--no-build", "--preset", "debug"]), ("debug", False))
        with self.assertRaises(SystemExit):
            parse_sync_args(["--unknown"])
        self.assertIsNone(sync_refusal("main", ""))
        self.assertIn("not 'main'", sync_refusal("feature/x", ""))
        self.assertIn("uncommitted", sync_refusal("main", " M tools/dev.py"))
        self.assertIsNone(sync_refusal("main", '?? notes.txt\n?? "more notes.txt"'))
        self.assertIn("uncommitted", sync_refusal("main", "?? notes.txt\n M tools/dev.py"))

    def test_sync_rebuild_needs_uses_synced_sha_and_landing_gate(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            bdir = os.path.join(d, "build")
            bin_dir = os.path.join(bdir, "bin")
            os.makedirs(bin_dir)
            for exe in ("alamo_game.exe", "alamo_mod_check.exe", "Play.exe"):
                open(os.path.join(bin_dir, exe), "wb").close()
            cc = os.path.join(d, COMMAND_CENTER_EXE.replace("/", os.sep))
            os.makedirs(os.path.dirname(cc), exist_ok=True)
            open(cc, "wb").close()
            # No recorded SHA yet -> rebuild both.
            self.assertEqual(sync_rebuild_needs(bdir, "", "bbb", [], root=d), (True, True))
            # Already built at HEAD -> rebuild neither.
            self.assertEqual(sync_rebuild_needs(bdir, "bbb", "bbb", [], root=d), (False, False))
            # Docs-only change since last_built -> rebuild neither.
            self.assertEqual(sync_rebuild_needs(bdir, "aaa", "bbb", ["docs/DEVELOPMENT.md"], root=d), (False, False))
            # Engine change only -> C++ only, skip launcher.
            self.assertEqual(sync_rebuild_needs(bdir, "aaa", "bbb", ["engine/core/src/log.cpp"], root=d), (True, False))
            # Launcher change only -> launcher only, skip C++.
            self.assertEqual(sync_rebuild_needs(bdir, "aaa", "bbb", ["launcher/src/main.rs"], root=d), (False, True))
            # Failed git diff (changed=None) -> conservative rebuild of both.
            self.assertEqual(sync_rebuild_needs(bdir, "aaa", "bbb", None, root=d), (True, True))

    def test_launcher_cargo_args_uses_no_thinlto_profile_for_tests(self):
        self.assertEqual(launcher_cargo_args("build", []), ["build", "--release", "--locked"])
        self.assertEqual(launcher_cargo_args("test", []), ["test", "--profile", "test-fast", "--locked"])
        self.assertEqual(launcher_cargo_args("test", ["--", "--nocapture"]),
                         ["test", "--profile", "test-fast", "--locked", "--", "--nocapture"])
        self.assertEqual(launcher_cargo_args("test", ["--release"]), ["test", "--locked", "--release"])
        self.assertEqual(launcher_cargo_args("test", ["--profile=release"]), ["test", "--locked", "--profile=release"])


def selftest() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
    return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    job = dev_job.start()
    code = main(sys.argv[1:])
    if code == 0 and sys.argv[1:2] == ["play"]:
        dev_job.keep_launched_session(job)
    sys.exit(code)
