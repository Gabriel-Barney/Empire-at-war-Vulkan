"""Pair capture sessions by label and write local A/B reports."""
from collections import Counter, namedtuple
from datetime import datetime
from html import escape
import json
from pathlib import Path
import subprocess
import sys
import threading

import ab_refs


def add_parser(actions):
    parser = actions.add_parser("compare", help=__doc__, allow_abbrev=False)
    parser.add_argument("baseline", help="retail or port session directory, or a promoted scenario ID")
    parser.add_argument("port", type=Path, help="port session directory")
    add_diff_options(parser)


def add_diff_options(parser):
    parser.add_argument("--roi", action="append", default=[], metavar="NAME:x,y,w,h",
                        help="add a pixel region to the metrics table (repeatable)")
    parser.add_argument("--ignore-roi", action="append", default=[], metavar="NAME:x,y,w,h",
                        help="exclude a pixel region from full-frame metrics and crops (repeatable)")
    parser.add_argument("--probe", action="append", default=[], metavar="NAME:x,y",
                        help="RGB probe in pixels or normalized decimals, e.g. center:0.5,0.5 (repeatable)")
    parser.add_argument("--threshold", type=int, default=10, help="channel delta for changed pixels (default 10)")
    parser.add_argument("--top", type=int, default=3, help="maximum native crops per pair (default 3)")
    parser.add_argument("--fail-mae", type=float, help="fail if any full-frame mean absolute error exceeds this")
    parser.add_argument("--fail-tile-mae", type=float,
                        help="fail if any 192x192 tile mean absolute error exceeds this")
    parser.add_argument("--fail-thread-mae", type=float,
                        help="fail if any inline-vs-dedicated full-frame mean absolute error exceeds this")
    parser.add_argument("--fail-ssim", type=float, help="fail if any full-frame SSIM falls below this")


def _load(path):
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"Expected a JSON object in {path}")
    for field in ("video_options", "retail_settings"):
        if data.get(field) is not None and not isinstance(data[field], dict):
            raise ValueError(f"Invalid {field} in {path}")
    stack = data.get("mod_stack") or []
    if not isinstance(stack, list) or not all(isinstance(item, dict) for item in stack):
        raise ValueError(f"Invalid mod_stack in {path}")
    return data


def _baseline(value):
    folder = Path(value)
    if (folder / "session.json").is_file():
        return folder
    matches = [path.parent for path in ab_refs.reference_root().glob("*/ref.json")
               if _load(path).get("scenario_id") == value]
    if not matches:
        raise ValueError(f"Session directory or reference not found: {value}")
    if len(matches) > 1:
        raise ValueError(f"Ambiguous reference {value}. Use a directory from dev.cmd ab refs show {value}")
    return matches[0]


def session(folder):
    run = _load(folder / "session.json")
    manifest = folder / "snaps.jsonl"
    shots = {}
    seen = Counter()
    for line, text in enumerate(manifest.read_text(encoding="utf-8").splitlines(), 1):
        shot = json.loads(text)
        if (not isinstance(shot, dict) or not isinstance(shot.get("label"), str)
                or not isinstance(shot.get("path"), str) or shot.get("session_id") != run.get("session_id")):
            raise ValueError(f"Invalid snap in {manifest} line {line}")
        # Burst frames share the same label. Match the nth occurrence on each side.
        label = shot["label"]
        seen[label] += 1
        shots[label, seen[label]] = folder / shot["path"]
    return run, shots


def _label(key):
    label, index = key
    return (label or "(unlabelled)") + (f" #{index}" if index > 1 else "")


def _md(value):
    return escape(value, quote=False).replace("|", "&#124;").replace("\n", " ")


def _revision(run):
    sha = run.get("git_sha") or "unknown commit"
    side = run.get("game", "capture")
    if run.get("sim_thread"):
        side += f" ({run['sim_thread']})"
    return f"{side} {sha}" + (" (dirty)" if run.get("dirty") else "")


def _settings(left, right):
    for key in ("screen", "map", "campaign", "sim_tick", "battle_frame", "paused", "camera", "active_dialogs"):
        if key in left and key in right and left[key] != right[key]:
            yield f"{key}: {left[key]} vs {right[key]}"
    for key in ("environment", "weather", "fog_of_war", "resolution", "ui_scale", "seed", "mods"):
        if left.get(key) != right.get(key):
            yield f"{key}: {left.get(key, '?')} vs {right.get(key, '?')}"
    # Keep absolute MODPATHs and long fingerprints out of copy-ready issue comments.
    if left.get("mod_key") != right.get("mod_key"):
        yield "Different mod selection or load order"
    if left.get("mod_fingerprint") != right.get("mod_fingerprint"):
        yield "Different mod fingerprints"
    if left.get("mod_stack") != right.get("mod_stack"):
        versions = [[mod.get("version") for mod in run.get("mod_stack") or []] for run in (left, right)]
        yield f"Mod stack differs (versions in load order): {versions[0]} vs {versions[1]}"
    first, second = left.get("video_options") or {}, right.get("video_options") or {}
    # A live port sidecar records more settings than a retail registry capture can measure.
    for key in sorted(first.keys() & second.keys()):
        if str(first.get(key)) != str(second.get(key)):
            yield f"video_options.{key}: {first.get(key, '?')} vs {second.get(key, '?')}"
    if left.get("game") == "retail" and left.get("retail_settings") and {"width", "height"} <= second.keys():
        try:
            yield from ab_refs.mismatches(left["retail_settings"], second)
        except (TypeError, ValueError) as exc:
            raise ValueError(f"Invalid video_options for registry comparison: {exc}") from exc


def _metadata(image, run):
    sidecar = image.with_suffix(".meta.json")
    return run | _load(sidecar) if sidecar.exists() else run


def _native(tool, *args, stdin=None):
    result = subprocess.run([tool, *args], input=stdin, capture_output=True, encoding="utf-8",
                            creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or f"ab_tool exited {result.returncode}")
    return result.stdout


def _parse_diff_batch(output, count):
    lines = output.splitlines()
    if len(lines) != count:
        raise RuntimeError("Unexpected diff format. Rebuild with dev.cmd build ab_tool.")
    results = []
    for line in lines:
        result = json.loads(line)
        if result.get("schema") != "alamo.ab_diff" or result.get("version") != 1:
            raise RuntimeError("Unexpected diff format. Rebuild with dev.cmd build ab_tool.")
        results.append(result)
    return results


def _diff_batch(tool, jobs):
    if not jobs:
        return []
    manifest = "\n".join(json.dumps(job) for job in jobs) + "\n"
    return _parse_diff_batch(_native(tool, "diff-batch", stdin=manifest), len(jobs))


_SectionPlan = namedtuple("_SectionPlan", "title prefix left right entries jobs")
SectionDiff = namedtuple("SectionDiff", "plan results")


def validate_options(a):
    for flag, attr in (("--fail-mae", "fail_mae"), ("--fail-tile-mae", "fail_tile_mae"),
                       ("--fail-thread-mae", "fail_thread_mae")):
        value = getattr(a, attr, None)
        if value is not None and not 0 <= value <= 255:
            raise ValueError(f"{flag} must be between 0 and 255")
    if a.fail_ssim is not None and not -1 <= a.fail_ssim <= 1:
        raise ValueError("--fail-ssim must be between -1 and 1")


def allocate_report(reports: Path) -> Path:
    report = reports / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    report.mkdir(parents=True)
    return report


def _plan_section(a, report: Path, index: int, title: str, baseline: Path, port: Path) -> _SectionPlan:
    prefix = f"{index}-" if title else ""
    left_session, right_session = session(baseline), session(port)
    first, second = left_session[1], right_session[1]
    entries = [(key, report / f"{prefix}{pair_index:04d}")
               for pair_index, key in enumerate((k for k in first if k in second), 1)]
    ignore_rois = list(getattr(a, "ignore_roi", None) or ())
    jobs = [{
        "left": str(first[key]),
        "right": str(second[key]),
        "out": str(folder),
        "threshold": a.threshold,
        "top": a.top,
        "rois": list(a.roi),
        "ignore_rois": ignore_rois,
        "probes": list(a.probe),
    } for key, folder in entries]
    return _SectionPlan(title, prefix, left_session, right_session, entries, jobs)


class PendingDiff:
    """Background ab_tool diff-batch for one section so it can overlap with another run."""

    def __init__(self, tool: Path, plan: _SectionPlan):
        self._plan = plan
        self._proc = None
        self._thread = None
        self._stdout = ""
        self._error = None
        if not plan.jobs:
            return
        manifest = "\n".join(json.dumps(job) for job in plan.jobs) + "\n"
        self._proc = subprocess.Popen(
            [tool, "diff-batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            encoding="utf-8",
            creationflags=subprocess.CREATE_NO_WINDOW,
        )
        self._thread = threading.Thread(target=self._run, args=(manifest,), daemon=True)
        self._thread.start()

    def _run(self, manifest: str):
        try:
            self._stdout, stderr = self._proc.communicate(manifest)
            if self._proc.returncode:
                self._error = RuntimeError(stderr.strip() or f"ab_tool exited {self._proc.returncode}")
        except Exception as exc:
            self._error = exc
        finally:
            if self._proc.poll() is None:
                try:
                    self._proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    pass

    def wait(self) -> SectionDiff:
        if self._thread is not None:
            self._thread.join()
        if self._error is not None:
            raise self._error
        results = _parse_diff_batch(self._stdout, len(self._plan.jobs)) if self._plan.jobs else []
        return SectionDiff(self._plan, results)

    def cancel(self):
        if self._proc is None:
            return
        if self._proc.poll() is None:
            try:
                self._proc.terminate()
            except OSError:
                pass
        if self._thread is not None:
            self._thread.join(timeout=5)
        if self._proc.poll() is None:
            try:
                self._proc.kill()
            except OSError:
                pass
            if self._thread is not None:
                self._thread.join(timeout=5)
            try:
                self._proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass


def start_section_diff(a, tool: Path, report: Path, index: int, title: str, baseline: Path, port: Path) -> PendingDiff:
    return PendingDiff(tool, _plan_section(a, report, index, title, baseline, port))


_HEADER = """<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>A/B comparison</title>
<style>
body{background:#11171e;color:#eef1f4;font:16px/1.5 system-ui;max-width:1280px;margin:2rem auto;padding:0 2%}
a,summary{color:#7ce1e6;cursor:pointer} .warn{color:#ffc685} h2{margin-top:2em;border-top:1px solid #51606f}
table{font-variant-numeric:tabular-nums;border-collapse:collapse;margin:1em 0}
th,td{padding:.4em 1em;text-align:right;border-bottom:1px solid #51606f} :first-child:is(td,th){text-align:left}
img{max-width:100%;display:block;margin:.6em 0} p{overflow-wrap:anywhere} summary{padding:.4em 0}
</style><h1>A/B comparison</h1>"""


def _image(folder, filename, caption):
    path = escape(f"{folder}/{filename}")
    return f'<a href="{path}"><img loading="lazy" alt="{escape(caption)}" src="{path}"></a>'


def _format_bias(zone):
    bias = zone.get("bias_rgb")
    if not isinstance(bias, list) or len(bias) != 3:
        return "—"
    return "[" + ", ".join(f"{(0.0 if abs(v) < 5e-3 else v):+.2f}" for v in bias) + "]"


def _settle_warning(side, meta):
    reasons = []
    if meta.get("settled") is False:
        reasons.append("settled=false")
    for key in ("pending_pipelines", "translation_pending", "pending_assets"):
        val = meta.get(key)
        if isinstance(val, (int, float)) and not isinstance(val, bool) and val > 0:
            reasons.append(f"{key}={val}")
    return f"{side} frame unsettled ({', '.join(reasons)})" if reasons else None


def _is_thread_parity(title, left, right):
    if title == "inline vs dedicated":
        return True
    return (left.get("game") == "port" and right.get("game") == "port"
            and bool(left.get("sim_thread")) and bool(right.get("sim_thread"))
            and left.get("sim_thread") != right.get("sim_thread"))


def _localized_cells(zone):
    tile_mae = f"{zone['worst_tile_mae']:.5g}" if "worst_tile_mae" in zone else "—"
    p99 = str(zone["p99_delta"]) if "p99_delta" in zone else "—"
    return tile_mae, p99, _format_bias(zone)


def _pair(html, md, label, first, second, folder, result):
    full = result["full"]
    tile_mae, p99, bias = _localized_cells(full)
    probes = [f"{p['label']} ({p['x']},{p['y']}) {p['retail']} vs {p['port']} Δ {p['delta']}"
              for p in result["probes"]]
    boxes = [f"{c['width']}×{c['height']} at ({c['x']},{c['y']})" for c in result["crops"]]
    cells = [label, first.name, second.name, f"{full['mae']:.5g}", tile_mae, p99, f"{full['ssim']:.6g}",
             bias, ", ".join(probes), ", ".join(boxes)]
    md.append("| " + " | ".join(map(_md, cells)) + " |")

    html.append(f"<h2>{escape(label)}</h2><p>{escape(first.name)} vs {escape(second.name)}"
                f" · {result['width']}×{result['height']}</p>")
    html.append(_image(folder, result["overview"], "Baseline and port"))
    html.append("<table><tr><th>Zone<th>MAE<th>Tile MAE<th>P99 Δ<th>SSIM<th>RMSE<th>Peak<th>Changed<th>Bias RGB")
    for name, zone in [("Frame", full), *result["rois"].items()]:
        z_tile, z_p99, z_bias = _localized_cells(zone)
        html.append(f"<tr><td>{escape(name)}<td>{zone['mae']:.5g}<td>{z_tile}<td>{z_p99}"
                    f"<td>{zone['ssim']:.6g}<td>{zone['rmse']:.5g}<td>{zone['max_delta']}"
                    f"<td>{zone['pct_above']:.3g}%<td>{escape(z_bias)}")
    html.append("</table>")
    for probe in probes:
        html.append(f"<p>{escape(probe)}</p>")
    composite = escape(result["composite"])
    html.append(f'<details><summary>Heatmap and <a href="{folder}/{composite}">composite</a></summary>')
    html.append(_image(folder, result["heatmap"], "Amplified differences"))
    html.append("</details>")
    if boxes:
        html.append("<details open><summary>Native crops · baseline / port / difference</summary>")
        for box, crop in zip(boxes, result["crops"]):
            html.append(f"<p>{box}</p>")
            html.append(_image(folder, crop["file"], box))
        html.append("</details>")


def compare(a, tool: Path, reports: Path, comparisons=None, *, report: Path | None = None) -> int:
    validate_options(a)
    if comparisons is None:
        comparisons = [("", _baseline(a.baseline), a.port)]
    if report is None:
        report = allocate_report(reports)
    html = [_HEADER, f"<p>Changed pixels have a channel difference above {a.threshold}.</p>"]
    md = ["## A/B comparison", ""]
    failed = False
    planned = []
    batch_jobs = []
    for index, item in enumerate(comparisons, 1):
        if isinstance(item, SectionDiff):
            planned.append((item.plan, item.results))
            continue
        title, baseline, port = item
        plan = _plan_section(a, report, index, title, baseline, port)
        start = len(batch_jobs)
        batch_jobs.extend(plan.jobs)
        planned.append((plan, slice(start, len(batch_jobs))))
    batch_results = _diff_batch(tool, batch_jobs)
    for plan, results in planned:
        if plan.title:
            html.append(f"<h2>{escape(plan.title)}</h2>")
            md.extend(["", f"### {_md(plan.title)}", ""])
        section_results = batch_results[results] if isinstance(results, slice) else results
        failed |= _section(a, tool, report, plan.title, plan.prefix, plan.left, plan.right,
                           zip(plan.entries, section_results), bool(plan.entries), html, md)
    for name, lines in (("report.html", html), ("report.md", md)):
        path = report / name
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(path)
    return int(failed)


def _section(a, tool, report, title, prefix, baseline, port, pair_results, has_pairs, html, md):
    left, first = baseline
    right, second = port
    thread_parity = _is_thread_parity(title, left, right)
    fail_tile_mae = getattr(a, "fail_tile_mae", None)
    fail_thread_mae = getattr(a, "fail_thread_mae", None)
    session_notes = list(_settings(left, right))
    notes = []
    for name, shots, other in (("baseline", first, second), ("port", second, first)):
        for key in shots:
            if key not in other:
                notes.append(f"Unmatched {name}: {_label(key)} ({shots[key].name})")
    if not has_pairs:
        notes.append("No matching labels")
    gallery, table, previews = [], [], []
    failed = not has_pairs or (a.action == "verify" and any(key not in first for key in second))
    for (key, folder), result in pair_results:
        label = _label(key)
        before, after = _metadata(first[key], left), _metadata(second[key], right)
        for run, shot in ((left, before), (right, after)):
            if shot.get("git_sha") and run.get("git_sha") and shot["git_sha"] != run["git_sha"]:
                notes.append(f"{label}: captured with {shot['git_sha']}, checkout {run['git_sha']}")
        for side_name, shot in (("baseline", before), ("port", after)):
            warn = _settle_warning(side_name, shot)
            if warn:
                notes.append(f"{label}: {warn}")
        settings = _settings(before, after)
        notes.extend(f"{label}: {note}" for note in settings if note not in session_notes)
        if "error" in result:
            notes.append(f"{label}: {result['error']}")
            failed = True
            continue
        previews.append(folder / result["overview"])
        full = result["full"]
        if thread_parity and fail_thread_mae is not None:
            if full["mae"] > fail_thread_mae:
                notes.append(f"{label}: thread parity MAE {full['mae']} > {fail_thread_mae}")
                failed = True
        else:
            if a.fail_mae is not None and full["mae"] > a.fail_mae:
                notes.append(f"{label}: MAE {full['mae']} > {a.fail_mae}")
                failed = True
            elif thread_parity and full["mae"] > 0:
                notes.append(f"{label}: thread parity MAE {full['mae']:.5g} > 0")
        if fail_tile_mae is not None:
            if "worst_tile_mae" not in full:
                raise RuntimeError("Missing worst_tile_mae in diff output. Rebuild with dev.cmd build ab_tool.")
            if full["worst_tile_mae"] > fail_tile_mae:
                notes.append(f"{label}: worst tile MAE {full['worst_tile_mae']} > {fail_tile_mae}")
                failed = True
        if a.fail_ssim is not None and full["ssim"] < a.fail_ssim:
            notes.append(f"{label}: SSIM {full['ssim']} < {a.fail_ssim}")
            failed = True
        _pair(gallery, table, label, first[key], second[key], folder.name, result)

    if len(previews) > 1:
        for start in range(0, len(previews), 12):
            sheet = prefix + ("sheet.png" if not start else f"sheet-{start // 12 + 1}.png")
            batch = previews[start:start + 12]
            try:
                _native(tool, "sheet", report / sheet, *batch)
            except RuntimeError as exc:
                notes.append(f"{sheet}: {exc}")
                failed = True
                continue
            html.append(f'<a href="{sheet}">Contact sheet {start + 1}–{start + len(batch)}</a> ')

    revision = f"{_revision(left)} vs {_revision(right)}"
    html.append(f"<p>{escape(revision)}</p>")
    md.extend([_md(revision), ""])
    for note in (*session_notes, *notes):
        print(f"warning: {note}", file=sys.stderr)
        html.append(f'<p class="warn">{escape(note)}</p>')
        md.append(f"- {_md(note)}")
    html.extend(gallery)
    if table:
        md.extend(["",
                   "| Label | Baseline | Port | MAE | Tile MAE | P99 Δ | SSIM | Bias RGB | RGB probes | Top differences |",
                   "|---|---|---|---:|---:|---:|---:|---|---|---|", *table])
    return failed
