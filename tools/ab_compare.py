"""Pair capture sessions by label and write local A/B reports."""
from collections import Counter
from datetime import datetime
from html import escape
import json
from pathlib import Path
import subprocess
import sys

import ab_refs


def add_parser(actions):
    parser = actions.add_parser("compare", help=__doc__, allow_abbrev=False)
    parser.add_argument("baseline", help="retail or port session directory, or a promoted scenario ID")
    parser.add_argument("port", type=Path, help="port session directory")
    add_diff_options(parser)


def add_diff_options(parser):
    parser.add_argument("--roi", action="append", default=[], metavar="NAME:x,y,w,h",
                        help="add a pixel region to the metrics table (repeatable)")
    parser.add_argument("--probe", action="append", default=[], metavar="NAME:x,y",
                        help="RGB probe in pixels or normalized decimals, e.g. center:0.5,0.5 (repeatable)")
    parser.add_argument("--threshold", type=int, default=10, help="channel delta for changed pixels (default 10)")
    parser.add_argument("--top", type=int, default=3, help="maximum native crops per pair (default 3)")
    parser.add_argument("--fail-mae", type=float, help="fail if any full-frame mean absolute error exceeds this")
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


def _diff_batch(tool, jobs):
    if not jobs:
        return []
    manifest = "\n".join(json.dumps(job) for job in jobs) + "\n"
    lines = _native(tool, "diff-batch", stdin=manifest).splitlines()
    if len(lines) != len(jobs):
        raise RuntimeError("Unexpected diff format. Rebuild with dev.cmd build ab_tool.")
    results = []
    for line in lines:
        result = json.loads(line)
        if result.get("schema") != "alamo.ab_diff" or result.get("version") != 1:
            raise RuntimeError("Unexpected diff format. Rebuild with dev.cmd build ab_tool.")
        results.append(result)
    return results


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


def _pair(html, md, label, first, second, folder, result):
    full = result["full"]
    probes = [f"{p['label']} ({p['x']},{p['y']}) {p['retail']} vs {p['port']} Δ {p['delta']}"
              for p in result["probes"]]
    boxes = [f"{c['width']}×{c['height']} at ({c['x']},{c['y']})" for c in result["crops"]]
    cells = [label, first.name, second.name, f"{full['mae']:.5g}", f"{full['ssim']:.6g}",
             ", ".join(probes), ", ".join(boxes)]
    md.append("| " + " | ".join(map(_md, cells)) + " |")

    html.append(f"<h2>{escape(label)}</h2><p>{escape(first.name)} vs {escape(second.name)}"
                f" · {result['width']}×{result['height']}</p>")
    html.append(_image(folder, result["overview"], "Baseline and port"))
    html.append("<table><tr><th>Zone<th>MAE<th>SSIM<th>RMSE<th>Peak<th>Changed")
    for name, zone in [("Frame", full), *result["rois"].items()]:
        html.append(f"<tr><td>{escape(name)}<td>{zone['mae']:.5g}<td>{zone['ssim']:.6g}"
                    f"<td>{zone['rmse']:.5g}<td>{zone['max_delta']}<td>{zone['pct_above']:.3g}%")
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


def compare(a, tool: Path, reports: Path, comparisons=None) -> int:
    if a.fail_mae is not None and not 0 <= a.fail_mae <= 255:
        raise ValueError("--fail-mae must be between 0 and 255")
    if a.fail_ssim is not None and not -1 <= a.fail_ssim <= 1:
        raise ValueError("--fail-ssim must be between -1 and 1")
    if comparisons is None:
        comparisons = [("", _baseline(a.baseline), a.port)]
    report = reports / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    report.mkdir(parents=True)
    html = [_HEADER, f"<p>Changed pixels have a channel difference above {a.threshold}.</p>"]
    md = ["## A/B comparison", ""]
    failed = False
    planned = []
    batch_jobs = []
    for index, (title, baseline, port) in enumerate(comparisons, 1):
        prefix = f"{index}-" if title else ""
        left_session, right_session = session(baseline), session(port)
        first, second = left_session[1], right_session[1]
        entries = [(key, report / f"{prefix}{pair_index:04d}")
                   for pair_index, key in enumerate((k for k in first if k in second), 1)]
        start = len(batch_jobs)
        for key, folder in entries:
            batch_jobs.append({
                "left": str(first[key]),
                "right": str(second[key]),
                "out": str(folder),
                "threshold": a.threshold,
                "top": a.top,
                "rois": list(a.roi),
                "probes": list(a.probe),
            })
        planned.append((title, prefix, left_session, right_session, entries, slice(start, len(batch_jobs))))
    batch_results = _diff_batch(tool, batch_jobs)
    for title, prefix, left_session, right_session, entries, result_slice in planned:
        if title:
            html.append(f"<h2>{escape(title)}</h2>")
            md.extend(["", f"### {_md(title)}", ""])
        failed |= _section(a, tool, report, prefix, left_session, right_session,
                           zip(entries, batch_results[result_slice]), bool(entries), html, md)
    for name, lines in (("report.html", html), ("report.md", md)):
        path = report / name
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(path)
    return int(failed)


def _section(a, tool, report, prefix, baseline, port, pair_results, has_pairs, html, md):
    left, first = baseline
    right, second = port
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
        settings = _settings(before, after)
        notes.extend(f"{label}: {note}" for note in settings if note not in session_notes)
        if "error" in result:
            notes.append(f"{label}: {result['error']}")
            failed = True
            continue
        previews.append(folder / result["overview"])
        full = result["full"]
        if a.fail_mae is not None and full["mae"] > a.fail_mae:
            notes.append(f"{label}: MAE {full['mae']} > {a.fail_mae}")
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
        md.extend(["", "| Label | Baseline | Port | MAE | SSIM | RGB probes | Top differences |",
                   "|---|---|---|---:|---:|---|---|", *table])
    return failed
