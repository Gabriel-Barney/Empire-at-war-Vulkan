"""Replay a capture recipe in the background against a matching retail reference."""
from datetime import datetime
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

import ab_compare
import ab_refs
import ab_win32
from ab_guards import desktop_slot, ensure_alone


def add_parser(actions):
    parser = actions.add_parser("verify", help=__doc__, allow_abbrev=False)
    parser.add_argument("recipe", help="scenario ID or path to an alamo.ab-script JSON file")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--both-threads", action="store_true")
    mode.add_argument("--sim-thread", choices=("inline", "dedicated"), default="inline")
    parser.add_argument("--build", action="store_true")
    parser.add_argument("--port-exe", type=Path)
    parser.add_argument("--foc-dir", default=os.getenv("ALAMO_FOC_DATA"))
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--env", help="environment name or index")
    parser.add_argument("--mod", action="append", help="select a reference by installed stack (repeatable)")
    parser.add_argument("--resolution", help="select a reference by WIDTHxHEIGHT")
    parser.add_argument("--timeout-sec", type=int, default=180, help="maximum per run")
    ab_compare.add_diff_options(parser)


def recipe_file(value, runs):
    path = Path(value)
    if not path.is_file() and re.fullmatch(r"[\w-]+", value):
        for folder in (runs / "recipes", Path(__file__).with_name("ab_recipes")):
            path = folder / (value + ".json")
            if path.is_file():
                break
    if not path.is_file():
        raise ValueError(f"No recipe for {value}. Pass a JSON file or add build/ab/recipes/{value}.json")
    return path.resolve()


def reference(scenario, foc, mods, resolution):
    matches = []
    stacks = {}
    for path in ab_refs.reference_root().glob("*/ref.json"):
        key = json.loads(path.read_text(encoding="utf-8"))
        if key.get("scenario_id") != scenario or (resolution and key["resolution"] != resolution):
            continue
        run, _ = ab_compare.session(path.parent)
        if run.get("game") != "retail":
            continue
        stack = tuple(item["arg"] for item in run["mod_stack"])
        if mods is not None and tuple(mods) != stack:
            continue
        if stack not in stacks:
            stacks[stack] = ab_refs.resolve_stack(foc, stack)
        resolved = stacks[stack]
        if resolved[1] and resolved[1] == key["mod_fingerprint"] == run["mod_fingerprint"]:
            matches.append((path.parent, run["monitor"], list(stack), resolved))
    if not matches:
        raise ValueError(f"No retail reference matches {scenario!r}, resolution and installed mod fingerprint. "
                         "Check dev.cmd ab refs list or capture and promote a fresh reference.")
    if len(matches) != 1:
        raise ValueError(f"Ambiguous reference {scenario!r}. Select --mod and/or --resolution WIDTHxHEIGHT.")
    return matches[0]


def run_game(command, log, timeout):
    with log.open("wb") as output:
        try:
            result = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
                                    timeout=timeout, creationflags=subprocess.CREATE_NO_WINDOW)
        except subprocess.TimeoutExpired as exc:
            raise RuntimeError(f"Port timed out after {timeout}s. See {log}") from exc
    if result.returncode:
        lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
        errors = [line for line in lines[:-15] if "[error]" in line]
        raise RuntimeError(f"Port exited {result.returncode}. See {log}\n" + "\n".join(errors + lines[-15:]))


def capture(a, exe, foc, recipe, run, mode, reference_info, labels, *, revision=None):
    _, display, stack, resolved = reference_info
    w, h = display["width"], display["height"]
    monitor = ab_win32.Monitor(0, "hidden", 0, 0, w, h, 96, False)
    run.mkdir(parents=True)
    profile = ab_refs.video_profile(run, monitor, False, None)
    shots = run / "shots"
    args = ["--game", str(foc), *stack, "--developer", "--hidden", "--no-intro", "--audio", "off",
            "--saves-dir", str(shots / "saves"),
            "--width", str(w), "--height", str(h), "--video-options", str(profile),
            "--sim-thread", mode, "--seed", str(a.seed), "--ab-script", str(recipe), "--png-dir", str(shots)]
    if a.env:
        args.extend(["--env", a.env])
    ab_refs.write_session(run, "port", exe, foc, stack, monitor, mode, a.seed, profile,
                          resolved=resolved, revision=revision, hidden=True, args=args)
    print(f"{mode} log: {run / 'port.log'}", flush=True)
    with desktop_slot(hidden=True):
        ensure_alone(ab_win32.processes())
        run_game([exe, *args], run / "port.log", a.timeout_sec)
    for label in labels:
        path = shots / (label + "_port.png")
        meta = json.loads(path.with_suffix(".meta.json").read_text(encoding="utf-8"))
        if meta.get("sim_thread") != mode or meta.get("resolution") != {"width": w, "height": h}:
            raise ValueError(f"Expected {mode} at {w}x{h}, got {meta.get('sim_thread')} at {meta.get('resolution')} for {path}")
        stamp = datetime.fromtimestamp(path.stat().st_mtime).astimezone().isoformat()
        ab_refs.record_snap(run, path, stamp, label, (0, 0, w, h), backend="vulkan")


def verify(a, tool, runs, mods):
    if not a.foc_dir or not (Path(a.foc_dir) / "Data").is_dir():
        raise ValueError("Set ALAMO_FOC_DATA or pass --foc-dir")
    if a.timeout_sec <= 0 or not 0 <= a.seed < 2**32:
        raise ValueError("Expected positive timeout and unsigned 32-bit seed")
    ab_compare.validate_options(a)
    recipe = recipe_file(a.recipe, runs)
    spec = json.loads(recipe.read_text(encoding="utf-8"))
    if not isinstance(spec, dict) or not isinstance(spec.get("steps"), list):
        raise ValueError(f"Expected a recipe with steps in {recipe}")
    labels = [s.get("label") for s in spec["steps"] if isinstance(s, dict) and s.get("action") == "shot"]
    if not labels or not all(isinstance(v, str) and re.fullmatch("[a-zA-Z0-9_-]{1,100}", v) for v in labels):
        raise ValueError(f"Expected labelled shot steps in {recipe}")
    if a.build and a.port_exe:
        raise ValueError("Choose either --build or --port-exe")
    if a.build:
        import dev

        if dev.main(["build", "alamo_game"]):
            raise RuntimeError("Port build failed")
    if a.port_exe:
        exe = a.port_exe.resolve()
    else:
        from ab import build_dir

        exe = (build_dir("fast") / "bin/alamo_game.exe").resolve()
    if not exe.is_file() or exe.name.lower() != "alamo_game.exe":
        raise ValueError(f"Expected alamo_game.exe at {exe}. Use --build to compile the port.")
    foc = Path(a.foc_dir).resolve()
    ref = reference(spec.get("scenario", recipe.stem), foc, mods, a.resolution)
    revision = ab_refs.git_revision()
    if not a.both_threads:
        run = runs / datetime.now().strftime(f"%Y%m%d-%H%M%S-%f-{a.sim_thread}")
        capture(a, exe, foc, recipe, run, a.sim_thread, ref, labels, revision=revision)
        return ab_compare.compare(a, tool, runs / "reports", [(f"retail vs {a.sim_thread}", ref[0], run)])

    inline_run = runs / datetime.now().strftime("%Y%m%d-%H%M%S-%f-inline")
    capture(a, exe, foc, recipe, inline_run, "inline", ref, labels, revision=revision)
    report = ab_compare.allocate_report(runs / "reports")
    pending = None
    try:
        # Overlap retail-vs-inline CPU diffing with the sequential dedicated game run.
        pending = ab_compare.start_section_diff(a, tool, report, 1, "retail vs inline", ref[0], inline_run)
        dedicated_run = runs / datetime.now().strftime("%Y%m%d-%H%M%S-%f-dedicated")
        capture(a, exe, foc, recipe, dedicated_run, "dedicated", ref, labels, revision=revision)
        inline_diff = pending.wait()
    except BaseException:
        if pending is not None:
            pending.cancel()
        shutil.rmtree(report, ignore_errors=True)
        raise
    comparisons = [
        inline_diff,
        ("retail vs dedicated", ref[0], dedicated_run),
        ("inline vs dedicated", inline_run, dedicated_run),
    ]
    return ab_compare.compare(a, tool, runs / "reports", comparisons, report=report)
