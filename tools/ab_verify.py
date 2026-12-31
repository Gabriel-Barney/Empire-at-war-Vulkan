"""Replay one or more capture recipes in the background against matching retail references."""
from collections import Counter, namedtuple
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


_Ref = namedtuple("_Ref", "dir monitor stack resolved mod_key")
_Scenario = namedtuple("_Scenario", "scenario display recipe spec labels ref")


def add_parser(actions):
    parser = actions.add_parser("verify", help=__doc__, allow_abbrev=False)
    parser.add_argument("recipes", nargs="*", help="scenario IDs or paths to alamo.ab-script JSON files")
    parser.add_argument("--all", action="store_true",
                        help="verify all promoted retail references with a matching recipe")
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
    parser.add_argument("--timeout-sec", type=int, default=180, help="maximum seconds per scenario")
    ab_compare.add_diff_options(parser)


def _recipe_candidates(scenario_id, runs):
    if not re.fullmatch(r"[\w-]+", scenario_id):
        return
    for folder in (runs / "recipes", Path(__file__).with_name("ab_recipes")):
        candidate = folder / (scenario_id + ".json")
        if candidate.is_file():
            yield candidate.resolve()


def recipe_file(value, runs):
    path = Path(value)
    if path.is_file():
        return path.resolve()
    found = next(_recipe_candidates(value, runs), None)
    if found is None:
        raise ValueError(f"No recipe for {value}. Pass a JSON file or add build/ab/recipes/{value}.json")
    return found


def _load_recipe(recipe):
    spec = json.loads(recipe.read_text(encoding="utf-8"))
    if not isinstance(spec, dict) or not isinstance(spec.get("steps"), list):
        raise ValueError(f"Expected a recipe with steps in {recipe}")
    labels = [s.get("label") for s in spec["steps"] if isinstance(s, dict) and s.get("action") == "shot"]
    if not labels or not all(isinstance(v, str) and re.fullmatch("[a-zA-Z0-9_-]{1,100}", v) for v in labels):
        raise ValueError(f"Expected labelled shot steps in {recipe}")
    return spec, labels


def _matching_references(foc, mods, resolution, *, scenario=None, stacks=None):
    matches = []
    if stacks is None:
        stacks = {}
    for path in sorted(ab_refs.reference_root().glob("*/ref.json")):
        key = json.loads(path.read_text(encoding="utf-8"))
        scenario_id = key.get("scenario_id")
        if not isinstance(scenario_id, str) or not scenario_id:
            continue
        if scenario is not None and scenario_id != scenario:
            continue
        if resolution and key.get("resolution") != resolution:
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
            mod_key = key.get("mod_key") or "+".join(stack) or "vanilla"
            matches.append((scenario_id, _Ref(path.parent, run["monitor"], list(stack), resolved, mod_key)))
    return matches


def reference(scenario, foc, mods, resolution, *, stacks=None):
    matches = [ref for _, ref in _matching_references(foc, mods, resolution, scenario=scenario, stacks=stacks)]
    if not matches:
        raise ValueError(f"No retail reference matches {scenario!r}, resolution and installed mod fingerprint. "
                         "Check dev.cmd ab refs list or capture and promote a fresh reference.")
    if len(matches) != 1:
        raise ValueError(f"Ambiguous reference {scenario!r}. Select --mod and/or --resolution WIDTHxHEIGHT.")
    return matches[0]


def _assign_display_names(entries):
    counts = Counter(scenario for scenario, _, _, _ in entries)
    seen = Counter()
    scenarios = []
    for scenario, recipe, (spec, labels), ref in entries:
        if counts[scenario] > 1:
            display = f"{scenario} ({ref.mod_key}, {ref.monitor['width']}x{ref.monitor['height']})"
        else:
            display = scenario
        seen[display] += 1
        if seen[display] > 1:
            display = f"{display} #{seen[display]}"
        scenarios.append(_Scenario(scenario, display, recipe, spec, labels, ref))
    return scenarios


def _resolve_scenarios(a, runs, foc, mods):
    stacks = {}
    entries = []
    if a.all:
        discovered = _matching_references(foc, mods, a.resolution, stacks=stacks)
        discovered.sort(key=lambda item: (
            item[0], tuple(item[1].stack), item[1].monitor["width"], item[1].monitor["height"]
        ))
        for scenario_id, ref in discovered:
            for recipe in _recipe_candidates(scenario_id, runs):
                spec, labels = _load_recipe(recipe)
                if spec.get("scenario", recipe.stem) == scenario_id:
                    entries.append((scenario_id, recipe, (spec, labels), ref))
                    break
        if not entries:
            raise ValueError("No promoted retail references with matching recipes found. "
                             "Check dev.cmd ab refs list or add recipes under build/ab/recipes/.")
        return _assign_display_names(entries)

    for value in a.recipes:
        recipe = recipe_file(value, runs)
        spec, labels = _load_recipe(recipe)
        scenario = spec.get("scenario", recipe.stem)
        ref = reference(scenario, foc, mods, a.resolution, stacks=stacks)
        entries.append((scenario, recipe, (spec, labels), ref))
    return _assign_display_names(entries)


def _slug(text):
    return re.sub(r"[^a-zA-Z0-9_-]+", "_", text).strip("_") or "scenario"


def _composite_label(group_index, scenario, shot_index, label):
    prefix = f"s{group_index}_{shot_index}_"
    candidate = f"{prefix}{_slug(scenario)}__{label}"
    if len(candidate) <= 100:
        return candidate
    return prefix + label[:100 - len(prefix)]


def _build_composite(group):
    steps = []
    step_map = []
    label_maps = []
    for group_index, (_, sc) in enumerate(group):
        if group_index > 0:
            steps.append({"action": "return_to_menu"})
            step_map.append((sc.display, None, "return_to_menu"))
        sc_labels = []
        for orig_index, step in enumerate(sc.spec["steps"]):
            copied = dict(step)
            if copied.get("action") == "shot":
                orig_label = copied["label"]
                comp_label = _composite_label(group_index, sc.scenario, len(sc_labels), orig_label)
                copied["label"] = comp_label
                sc_labels.append((orig_label, comp_label))
            steps.append(copied)
            step_map.append((sc.display, orig_index, copied.get("action", "?")))
        label_maps.append(sc_labels)
    doc = {"schema": "alamo.ab-script", "version": 1, "scenario": "suite", "steps": steps}
    return doc, step_map, label_maps


def _step_context(lines, step_map):
    if not step_map:
        return None
    for line in reversed(lines):
        match = re.search(r"--ab-script\b.*?\bstep (\d+)\b", line)
        if match:
            index = int(match.group(1))
            if 0 <= index < len(step_map):
                scenario, orig_index, action = step_map[index]
                if orig_index is None:
                    return f"Composite step {index} ({action}) during transition before scenario {scenario!r}."
                return f"Composite step {index} maps to scenario {scenario!r} step {orig_index} ({action})."
    return None


def _in_progress_context(expected_shots):
    for scenario, orig_label, path in expected_shots or ():
        if not path.is_file():
            return f"In progress: scenario {scenario!r} (waiting for shot {orig_label!r})."
    return None


def _format_failure(message, log, step_map, expected_shots):
    lines = log.read_text(encoding="utf-8", errors="replace").splitlines() if log.is_file() else []
    context = _step_context(lines, step_map) or _in_progress_context(expected_shots)
    return f"{message}\n{context}" if context else message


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


def _allocate_run(runs, suffix):
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    candidate = runs / f"{stamp}-{suffix}"
    counter = 1
    while True:
        try:
            candidate.mkdir(parents=True, exist_ok=False)
            return candidate
        except FileExistsError:
            counter += 1
            candidate = runs / f"{stamp}-{counter}-{suffix}"


def _verify_shot(shots, comp_label, mode, width, height):
    path = shots / (comp_label + "_port.png")
    meta = json.loads(path.with_suffix(".meta.json").read_text(encoding="utf-8"))
    if meta.get("sim_thread") != mode or meta.get("resolution") != {"width": width, "height": height}:
        raise ValueError(f"Expected {mode} at {width}x{height}, got {meta.get('sim_thread')} at "
                         f"{meta.get('resolution')} for {path}")
    stamp = datetime.fromtimestamp(path.stat().st_mtime).astimezone().isoformat()
    return path, stamp


def capture(a, exe, foc, recipe, run, mode, ref, labels, *, revision=None,
            timeout=None, step_map=None, expected_shots=None):
    w, h = ref.monitor["width"], ref.monitor["height"]
    monitor = ab_win32.Monitor(0, "hidden", 0, 0, w, h, 96, False)
    run.mkdir(parents=True, exist_ok=True)
    profile = ab_refs.video_profile(run, monitor, False, None)
    shots = run / "shots"
    args = ["--game", str(foc), *ref.stack, "--developer", "--hidden", "--no-intro", "--audio", "off",
            "--saves-dir", str(shots / "saves"),
            "--width", str(w), "--height", str(h), "--video-options", str(profile),
            "--sim-thread", mode, "--seed", str(a.seed), "--ab-script", str(recipe), "--png-dir", str(shots)]
    if a.env:
        args.extend(["--env", a.env])
    manifest = ab_refs.write_session(run, "port", exe, foc, ref.stack, monitor, mode, a.seed, profile,
                                     resolved=ref.resolved, revision=revision, hidden=True, args=args)
    log = run / "port.log"
    print(f"{mode} log: {log}", flush=True)
    with desktop_slot(hidden=True):
        ensure_alone(ab_win32.processes())
        try:
            run_game([exe, *args], log, a.timeout_sec if timeout is None else timeout)
        except RuntimeError as exc:
            if step_map:
                raise RuntimeError(_format_failure(str(exc), log, step_map, expected_shots)) from exc
            raise
    recorded = {}
    for label in labels:
        path, stamp = _verify_shot(shots, label, mode, w, h)
        ab_refs.record_snap(run, path, stamp, label, (0, 0, w, h), backend="vulkan")
        recorded[label] = (path, stamp)
    return manifest, recorded


def _group_scenarios(scenarios):
    groups = {}
    for index, sc in enumerate(scenarios):
        key = (tuple(sc.ref.stack), sc.ref.monitor["width"], sc.ref.monitor["height"])
        groups.setdefault(key, []).append((index, sc))
    return list(groups.values())


def _run_groups(a, exe, foc, runs, groups, mode, *, revision=None):
    session_dirs = {}
    for group in groups:
        run = _allocate_run(runs, mode)
        if len(group) == 1:
            index, sc = group[0]
            capture(a, exe, foc, sc.recipe, run, mode, sc.ref, sc.labels, revision=revision)
            session_dirs[index] = run
            continue
        doc, step_map, label_maps = _build_composite(group)
        recipe = run / "composite_recipe.json"
        recipe.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
        shots = run / "shots"
        all_labels = [comp for pairs in label_maps for _, comp in pairs]
        expected_shots = [(sc.display, orig, shots / (comp + "_port.png"))
                          for (_, sc), pairs in zip(group, label_maps) for orig, comp in pairs]
        ref = group[0][1].ref
        w, h = ref.monitor["width"], ref.monitor["height"]
        manifest, recorded = capture(
            a, exe, foc, recipe, run, mode, ref, all_labels,
            revision=revision, timeout=a.timeout_sec * len(group),
            step_map=step_map, expected_shots=expected_shots,
        )
        for group_index, ((index, sc), pairs) in enumerate(zip(group, label_maps)):
            sc_dir = run / "scenarios" / f"{group_index:02d}-{_slug(sc.scenario)}"
            sc_dir.mkdir(parents=True)
            sc_manifest = dict(manifest, session_id=sc_dir.name, scenario=sc.scenario, parent_session=run.name)
            (sc_dir / "session.json").write_text(json.dumps(sc_manifest, indent=2) + "\n", encoding="utf-8")
            for orig_label, comp_label in pairs:
                path, stamp = recorded[comp_label]
                ab_refs.record_snap(sc_dir, path, stamp, orig_label, (0, 0, w, h), backend="vulkan")
            session_dirs[index] = sc_dir
    return session_dirs


def verify(a, tool, runs, mods):
    if not a.foc_dir or not (Path(a.foc_dir) / "Data").is_dir():
        raise ValueError("Set ALAMO_FOC_DATA or pass --foc-dir")
    if a.timeout_sec <= 0 or not 0 <= a.seed < 2**32:
        raise ValueError("Expected positive timeout and unsigned 32-bit seed")
    if a.all and a.recipes:
        raise ValueError("Pass either recipe names/paths or --all, not both")
    if not a.all and not a.recipes:
        raise ValueError("Pass at least one recipe name/path or --all")
    if a.build and a.port_exe:
        raise ValueError("Choose either --build or --port-exe")
    ab_compare.validate_options(a)
    foc = Path(a.foc_dir).resolve()
    scenarios = _resolve_scenarios(a, runs, foc, mods)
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

    revision = ab_refs.git_revision()
    groups = _group_scenarios(scenarios)
    single = len(scenarios) == 1
    if not a.both_threads:
        run_dirs = _run_groups(a, exe, foc, runs, groups, a.sim_thread, revision=revision)
        comparisons = [
            (f"retail vs {a.sim_thread}" if single else f"{sc.display}: retail vs {a.sim_thread}",
             sc.ref.dir, run_dirs[index])
            for index, sc in enumerate(scenarios)
        ]
        return ab_compare.compare(a, tool, runs / "reports", comparisons)

    inline_dirs = _run_groups(a, exe, foc, runs, groups, "inline", revision=revision)
    report = ab_compare.allocate_report(runs / "reports")
    pending = []
    try:
        # Overlap retail-vs-inline CPU diffing with the sequential dedicated game run(s).
        for index, sc in enumerate(scenarios):
            title = "retail vs inline" if single else f"{sc.display}: retail vs inline"
            pending.append(ab_compare.start_section_diff(
                a, tool, report, 3 * index + 1, title, sc.ref.dir, inline_dirs[index]))
        dedicated_dirs = _run_groups(a, exe, foc, runs, groups, "dedicated", revision=revision)
        inline_diffs = [diff.wait() for diff in pending]
    except BaseException:
        for diff in pending:
            diff.cancel()
        shutil.rmtree(report, ignore_errors=True)
        raise
    comparisons = []
    for index, sc in enumerate(scenarios):
        prefix = "" if single else f"{sc.display}: "
        comparisons.extend([
            inline_diffs[index],
            (f"{prefix}retail vs dedicated", sc.ref.dir, dedicated_dirs[index]),
            (f"{prefix}inline vs dedicated", inline_dirs[index], dedicated_dirs[index]),
        ])
    return ab_compare.compare(a, tool, runs / "reports", comparisons, report=report)
