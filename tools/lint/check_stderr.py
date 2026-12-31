"""Keep engine and game diagnostics in the session log (#2197)."""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_simulation_paths import strip_comments_and_strings
import repo_cache

ROOT = Path(__file__).resolve().parents[2]
ENGINE = ROOT / "engine"
EXTS = {".h", ".hpp", ".c", ".cc", ".cpp", ".inl", ".cxx"}
# Paths relative to engine/. A new source in a tool directory still needs a decision.
EXCEPTIONS = {
    "core/src/log.cpp": "the console sink",
    "apps/cpu_check/src/cpu_check.cpp": "runs before it is safe to execute engine code",
    "apps/crash/src/crash_handler.cpp": "fault path cannot take the logger lock",
    "test_support/gate/test_gate.cpp": "CTest command usage",
    "apps/game/tools/session_run_main.cpp": "session runner CLI",
    "apps/game/tools/mod_check_main.cpp": "mod checker CLI",
    "render/app/main.cpp": "viewer CLI",
    "render/app/sim_main.cpp": "simulation viewer CLI",
    "render/galactic/app/galactic_main.cpp": "galactic viewer CLI",
    "render/particles/app/particles_main.cpp": "particle viewer CLI",
    **{f"apps/headless/{name}": "headless CLI usage and results" for name in (
        "main.cpp", "ai_run.cpp", "audit_out.hpp", "battle_run.cpp", "bench_run.cpp",
        "crc_out.hpp", "map_run.cpp", "save_run.cpp", "skirmish_run.cpp", "sweep_run.cpp")},
}
DIRECT = re.compile(r"\b(?:stderr|w?cerr|w?clog|_?w?perror|STD_ERROR_HANDLE)\b|\b_?write\s*\(\s*2\s*,")
_WRITE2_FAST = re.compile(r"write\s*\(\s*2\s*,")


def violations(path, source):
    if path in EXCEPTIONS:
        return
    if ("stderr" not in source and "cerr" not in source and "clog" not in source
            and "perror" not in source and "STD_ERROR_HANDLE" not in source
            and ("write" not in source or not _WRITE2_FAST.search(source))):
        return
    if not DIRECT.search(source):
        return
    cli = False
    for number, line in enumerate(strip_comments_and_strings(source).splitlines(), 1):
        if path == "apps/game/app/game_main.cpp":
            # Export and benchmark command results, plus option validation only.
            if re.match(r"static (?:int|void) (?:export_save_main|bench_new_main|bench_regen_prepare|option_error)\(", line):
                cli = True
            if line.startswith("}"):
                cli = False
        if path == "apps/game/app/game_app.hpp":
            if line.startswith("inline int usage("):
                cli = True
            if line.startswith("}"):
                cli = False
        if path == "apps/game/app/game_display.cpp" and line.strip() == "const HANDLE errh = GetStdHandle(STD_ERROR_HANDLE);":
            continue  # inherits the handle when relaunching, no write
        if not cli and DIRECT.search(line):
            yield number


def selftest():
    game = "apps/game/app/game_main.cpp"
    assert list(violations(game, '// stderr\n"cerr";\nstd::fprintf(\n stderr, "x");')) == [4]
    assert not list(violations("apps/headless/main.cpp", "std::cerr << msg;"))
    assert list(violations(game, "int main() {\n fprintf(stderr, usage);\n}")) == [2]
    assert not list(violations(game, "static void option_error() {\n fprintf(stderr, usage);\n}"))
    for form in ("std::cerr << x;", "fputs(x,stderr);", "perror(x);", "std::clog << x;", "_write(2, x, 1);",
                 "GetStdHandle(STD_ERROR_HANDLE);"):
        assert list(violations("apps/headless/new.cpp", form)) == [1], form


def main():
    if sys.argv[1:] == ["--selftest"]:
        selftest()
        return 0
    failed = False
    for file in sorted(repo_cache.walk_files(ROOT, "engine", ("tests",), EXTS)):
        path = file.relative_to(ENGINE)
        for line in violations(path.as_posix(), repo_cache.read_text(file, encoding="utf-8", errors="strict")):
            print(f"engine/{path.as_posix()}:{line}: use alamo::log for diagnostics")
            failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
