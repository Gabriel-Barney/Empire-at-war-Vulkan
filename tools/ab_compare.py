"""Pair capture sessions by label and write local A/B reports."""
from collections import Counter, namedtuple
from datetime import datetime
from html import escape
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import threading
from urllib.parse import quote

import ab_refs

_REPORT_SCHEMA = "alamo.ab_report"
_REPORT_VERSION = 1
_DELTA_EPS = 1e-9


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
    parser.add_argument("--compare-report", type=Path,
                        help="previous report.json to compute per-shot regression deltas against")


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


_SectionPlan = namedtuple("_SectionPlan", "title prefix baseline_dir port_dir left right entries jobs")
SectionDiff = namedtuple("SectionDiff", "plan results")
_PrevReport = namedtuple("_PrevReport", "path by_section_label by_unique_label")
_ShotCard = namedtuple("_ShotCard", "label anchor status first second folder result warnings delta")


def _is_num(value) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def _load_previous_report(path: Path) -> _PrevReport:
    resolved = Path(path).resolve()
    try:
        data = json.loads(resolved.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"Invalid --compare-report {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise ValueError(f"Invalid --compare-report {path}: expected a JSON object")
    if data.get("schema") != _REPORT_SCHEMA or type(data.get("version")) is not int or data.get("version") != _REPORT_VERSION:
        raise ValueError(f"Invalid --compare-report {path}: expected schema {_REPORT_SCHEMA!r} version {_REPORT_VERSION}")
    sections = data.get("sections")
    if not isinstance(sections, list):
        raise ValueError(f"Invalid --compare-report {path}: missing sections list")

    by_section_label = {}
    by_label_all = {}
    for sec in sections:
        if not isinstance(sec, dict) or not isinstance(sec.get("title"), str) or not isinstance(sec.get("shots"), list):
            raise ValueError(f"Invalid --compare-report {path}: malformed section entry")
        sec_title = sec["title"]
        for shot in sec["shots"]:
            if not isinstance(shot, dict) or not isinstance(shot.get("label"), str):
                raise ValueError(f"Invalid --compare-report {path}: malformed shot entry")
            full = shot.get("full")
            valid_full = full if (isinstance(full, dict) and _is_num(full.get("mae")) and _is_num(full.get("ssim"))) else None
            entry = (sec_title, valid_full)
            by_section_label.setdefault((sec_title, shot["label"]), entry)
            by_label_all.setdefault(shot["label"], []).append(entry)

    by_unique_label = {
        label: items[0]
        for label, items in by_label_all.items()
        if len(items) == 1 and items[0][1] is not None
    }
    return _PrevReport(resolved, by_section_label, by_unique_label)


def _match_previous_shot(prev: _PrevReport | None, section_title: str, label: str):
    if prev is None:
        return None
    if (section_title, label) in prev.by_section_label:
        entry = prev.by_section_label[(section_title, label)]
        return entry if entry[1] is not None else None
    return prev.by_unique_label.get(label)


def _compute_delta(full, prev_match):
    if prev_match is None:
        return None
    prev_section, prev_full = prev_match
    mae_delta = full["mae"] - prev_full["mae"]
    ssim_delta = full["ssim"] - prev_full["ssim"]
    cur_tile = full.get("worst_tile_mae")
    prev_tile = prev_full.get("worst_tile_mae")
    tile_delta = (cur_tile - prev_tile) if (_is_num(cur_tile) and _is_num(prev_tile)) else None
    regressed = (
        mae_delta > _DELTA_EPS
        or ssim_delta < -_DELTA_EPS
        or (tile_delta is not None and tile_delta > _DELTA_EPS)
    )
    improved = (
        mae_delta < -_DELTA_EPS
        or ssim_delta > _DELTA_EPS
        or (tile_delta is not None and tile_delta < -_DELTA_EPS)
    )
    status = "regressed" if regressed else ("improved" if improved else "unchanged")
    return {
        "status": status,
        "prev_section": prev_section,
        "prev_mae": prev_full["mae"],
        "mae_delta": mae_delta,
        "prev_ssim": prev_full["ssim"],
        "ssim_delta": ssim_delta,
        "prev_worst_tile_mae": prev_tile if _is_num(prev_tile) else None,
        "worst_tile_mae_delta": tile_delta,
    }


def _format_delta(value, fmt=".5g"):
    if value is None:
        return "—"
    if abs(value) <= _DELTA_EPS:
        return "0"
    return f"{value:+{fmt}}"


def validate_options(a) -> _PrevReport | None:
    for flag, attr in (("--fail-mae", "fail_mae"), ("--fail-tile-mae", "fail_tile_mae"),
                       ("--fail-thread-mae", "fail_thread_mae")):
        value = getattr(a, attr, None)
        if value is not None and not 0 <= value <= 255:
            raise ValueError(f"{flag} must be between 0 and 255")
    if a.fail_ssim is not None and not -1 <= a.fail_ssim <= 1:
        raise ValueError("--fail-ssim must be between -1 and 1")
    compare_report = getattr(a, "compare_report", None)
    return _load_previous_report(compare_report) if compare_report is not None else None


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
    return _SectionPlan(title, prefix, Path(baseline), Path(port), left_session, right_session, entries, jobs)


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
body{background:#11171e;color:#eef1f4;font:15px/1.5 system-ui,sans-serif;max-width:1360px;margin:2rem auto;padding:0 2%}
a,summary{color:#7ce1e6;cursor:pointer} .warn{color:#ffc685} h2{margin-top:2em;border-top:1px solid #51606f;padding-top:.5em}
h3{margin-top:1.5em}
table{font-variant-numeric:tabular-nums;border-collapse:collapse;margin:1em 0;width:100%;max-width:100%}
th,td{padding:.4em .8em;text-align:right;border-bottom:1px solid #303b47;white-space:nowrap}
:first-child:is(td,th){text-align:left}
img{max-width:100%;display:block;margin:.6em 0} p{overflow-wrap:anywhere} summary{padding:.4em 0}
.summary-wrap{overflow-x:auto;margin:1em 0}
.summary-matrix th:nth-child(2),.summary-matrix td:nth-child(2){text-align:left}
.badge{display:inline-block;padding:.1em .5em;border-radius:4px;font-size:.82em;font-weight:700;letter-spacing:.03em}
.badge-pass{background:#173d28;color:#7ee787;border:1px solid #2ea043}
.badge-warn{background:#422c0c;color:#ffc685;border:1px solid #d29922}
.badge-fail{background:#491b1d;color:#ff7b72;border:1px solid #f85149}
.delta-improved{color:#7ee787} .delta-regressed{color:#ff7b72;font-weight:600}
.delta-unchanged{color:#9ba7b4} .delta-new{color:#79c0ff}
.shot-card{margin:1.5em 0;padding:1em 1.2em;background:#161e27;border:1px solid #303b47;border-radius:6px}
.shot-head{display:flex;flex-wrap:wrap;align-items:baseline;gap:.6em;margin:0 0 .4em}
.shot-head h3{margin:0} .shot-meta{color:#9ba7b4;margin:.2em 0 .6em;font-size:.92em}
.shot-warnings{margin:.4em 0 .8em;padding-left:1.2em}
.ab-viewer{margin:.8em 0;outline:none} .ab-viewer:focus-within,.ab-viewer.ab-active{box-shadow:0 0 0 1px #3b556b;border-radius:4px;padding:.4em}
.ab-toolbar{display:flex;flex-wrap:wrap;align-items:center;gap:.4em;margin-bottom:.5em}
.ab-toolbar button{background:#1f2a37;color:#eef1f4;border:1px solid #51606f;border-radius:4px;padding:.25em .6em;cursor:pointer;font:inherit;font-size:.88em}
.ab-toolbar button:hover{border-color:#7ce1e6}
.ab-toolbar button.active,.ab-toolbar button[aria-pressed="true"]{background:#1c4756;border-color:#7ce1e6;color:#fff}
.ab-slider-wrap{display:inline-flex;align-items:center;gap:.4em;font-size:.88em;margin:0 .4em}
.ab-slider{width:150px;accent-color:#7ce1e6}
.ab-layer-indicator{margin-left:auto;font-size:.85em;color:#9ba7b4}
.ab-stage{position:relative;overflow:hidden;background:#0a0e13;border:1px solid #303b47}
.ab-stack{position:relative;display:inline-block;line-height:0;max-width:100%;user-select:none}
.ab-stack img{margin:0}
.ab-layer-a{display:block;max-width:100%;height:auto}
.ab-layer-b,.ab-layer-d{position:absolute;inset:0;width:100%;height:100%;object-fit:fill;pointer-events:none}
.ab-divider{position:absolute;top:0;bottom:0;left:var(--wipe,50%);width:2px;background:#7ce1e6;box-shadow:0 0 4px #000;pointer-events:none;transform:translateX(-1px)}
.ab-viewer[data-mode="wipe"] .ab-layer-b{opacity:1;clip-path:inset(0 0 0 var(--wipe,50%))}
.ab-viewer[data-mode="wipe"] .ab-layer-d{opacity:0}
.ab-viewer[data-mode="wipe"] .ab-divider{opacity:1}
.ab-viewer[data-mode="a"] .ab-layer-b,.ab-viewer[data-mode="a"] .ab-layer-d,.ab-viewer[data-mode="a"] .ab-divider{opacity:0}
.ab-viewer[data-mode="b"] .ab-layer-b{opacity:1;clip-path:inset(0)}
.ab-viewer[data-mode="b"] .ab-layer-d,.ab-viewer[data-mode="b"] .ab-divider{opacity:0}
.ab-viewer[data-mode="diff"] .ab-layer-b,.ab-viewer[data-mode="diff"] .ab-divider{opacity:0}
.ab-viewer[data-mode="diff"] .ab-layer-d{opacity:1}
.ab-viewer[data-zoom="native"] .ab-stage{overflow:auto;max-height:80vh}
.ab-viewer[data-zoom="native"] .ab-stack{width:var(--ab-w);height:var(--ab-h);max-width:none}
.ab-viewer[data-zoom="native"] .ab-layer{max-width:none;width:var(--ab-w);height:var(--ab-h);image-rendering:pixelated}
.ab-missing-note{display:none;color:#ffc685;font-size:.88em;margin:.3em 0}
.ab-viewer.ab-missing .ab-missing-note{display:block}
</style><h1>A/B comparison</h1>"""

_SCRIPT = """<script>
(function(){
  const viewers = Array.from(document.querySelectorAll('.ab-viewer'));
  if (!viewers.length) return;
  let active = viewers[0];
  function setActive(v){
    if (active && active !== v) active.classList.remove('ab-active');
    active = v;
    v.classList.add('ab-active');
  }
  function updateIndicator(v){
    const ind = v.querySelector('.ab-layer-indicator');
    if (!ind) return;
    const m = v.dataset.mode || 'wipe';
    const pct = v.querySelector('.ab-slider')?.value ?? '50';
    const labels = {wipe: 'Wipe ' + pct + '% (A | B)', a: 'Baseline (A)', b: 'Port (B)', diff: 'Diff (D)'};
    ind.textContent = labels[m] || m;
  }
  function setMode(v, mode){
    v.dataset.mode = mode;
    v.querySelectorAll('button[data-mode]').forEach(btn => {
      const on = btn.dataset.mode === mode;
      btn.classList.toggle('active', on);
      btn.setAttribute('aria-pressed', on ? 'true' : 'false');
    });
    updateIndicator(v);
  }
  function setWipe(v, raw){
    const pct = Math.max(0, Math.min(100, Math.round(Number(raw) || 0)));
    v.style.setProperty('--wipe', pct + '%');
    const slider = v.querySelector('.ab-slider');
    if (slider && slider.value !== String(pct)) slider.value = String(pct);
    const out = v.querySelector('.ab-pct');
    if (out) out.textContent = pct + '%';
    updateIndicator(v);
  }
  function toggleFlicker(v){
    setMode(v, v.dataset.mode === 'a' ? 'b' : 'a');
  }
  function toggleZoom(v){
    const native = v.dataset.zoom !== 'native';
    v.dataset.zoom = native ? 'native' : 'fit';
    const btn = v.querySelector('button[data-action="zoom"]');
    if (btn){
      btn.textContent = native ? 'Zoom: 1:1' : 'Zoom: Fit';
      btn.setAttribute('aria-pressed', native ? 'true' : 'false');
    }
  }
  viewers.forEach(v => {
    setMode(v, v.dataset.mode || 'wipe');
    setWipe(v, v.querySelector('.ab-slider')?.value ?? 50);
    v.addEventListener('focusin', () => setActive(v));
    v.addEventListener('pointerdown', () => setActive(v));
    v.querySelectorAll('button[data-mode]').forEach(btn => {
      btn.addEventListener('click', () => { setActive(v); setMode(v, btn.dataset.mode); btn.blur(); });
    });
    const flicker = v.querySelector('button[data-action="flicker"]');
    if (flicker) flicker.addEventListener('click', () => { setActive(v); toggleFlicker(v); flicker.blur(); });
    const zoom = v.querySelector('button[data-action="zoom"]');
    if (zoom) zoom.addEventListener('click', () => { setActive(v); toggleZoom(v); zoom.blur(); });
    const slider = v.querySelector('.ab-slider');
    if (slider) slider.addEventListener('input', () => {
      setActive(v);
      if (v.dataset.mode !== 'wipe') setMode(v, 'wipe');
      setWipe(v, slider.value);
    });
    const stack = v.querySelector('.ab-stack');
    if (stack){
      let dragging = false;
      const move = e => {
        const r = stack.getBoundingClientRect();
        if (r.width > 0) setWipe(v, ((e.clientX - r.left) / r.width) * 100);
      };
      stack.addEventListener('pointerdown', e => {
        if (v.dataset.mode !== 'wipe') return;
        dragging = true;
        stack.setPointerCapture?.(e.pointerId);
        move(e);
      });
      stack.addEventListener('pointermove', e => { if (dragging) move(e); });
      const stop = () => { dragging = false; };
      stack.addEventListener('pointerup', stop);
      stack.addEventListener('pointercancel', stop);
    }
    v.querySelectorAll('.ab-layer-a,.ab-layer-b').forEach(img => {
      img.addEventListener('error', () => {
        v.classList.add('ab-missing');
        const fallback = v.closest('.shot-card')?.querySelector('details.ab-static-overview');
        if (fallback) fallback.open = true;
      });
    });
  });
  setActive(viewers[0]);
  document.addEventListener('keydown', e => {
    if (!active || e.ctrlKey || e.altKey || e.metaKey) return;
    const tag = e.target?.tagName;
    if (tag === 'TEXTAREA' || tag === 'SELECT' || e.target?.isContentEditable) return;
    if (tag === 'INPUT' && e.target.type !== 'range') return;
    if (e.code === 'Space' || e.key === ' '){
      if (e.target?.closest?.('a,summary,button')) return;
      e.preventDefault();
      toggleFlicker(active);
      return;
    }
    const k = e.key.toLowerCase();
    if (k === 'w') setMode(active, 'wipe');
    else if (k === 'a') setMode(active, 'a');
    else if (k === 'b') setMode(active, 'b');
    else if (k === 'd') setMode(active, 'diff');
    else if (k === 'z') toggleZoom(active);
  });
})();
</script>"""


def _image(folder, filename, caption):
    path = escape(f"{folder}/{filename}", quote=True)
    return f'<a href="{path}"><img loading="lazy" alt="{escape(caption, quote=True)}" src="{path}"></a>'


def _asset_url(report_dir: Path, target: Path) -> str:
    resolved_report = report_dir.resolve()
    resolved_target = target.resolve()
    try:
        rel = resolved_target.relative_to(resolved_report).as_posix()
        return quote(rel, safe="/")
    except ValueError:
        pass
    # Prefer a relative URL when target shares the same build/ab parent tree, otherwise fall back to file:// URI.
    ancestor = resolved_report.parent.parent if len(resolved_report.parents) >= 2 else resolved_report.parent
    try:
        resolved_target.relative_to(ancestor)
        rel = os.path.relpath(resolved_target, resolved_report).replace("\\", "/")
        return quote(rel, safe="/.")
    except ValueError:
        return resolved_target.as_uri()


def _badge_html(status: str) -> str:
    return f'<span class="badge badge-{status}">{status.upper()}</span>'


def _delta_cell_html(delta, key: str, has_compare: bool) -> str:
    if not has_compare:
        return ""
    if delta is None:
        return '<td class="delta-new">new'
    cls = f"delta-{delta['status']}"
    return f'<td class="{cls}">{escape(_format_delta(delta.get(key)))}'


def _delta_banner_html(delta, has_compare: bool) -> str:
    if not has_compare:
        return ""
    if delta is None:
        return '<p class="delta-new">Delta vs previous: NEW (no matching shot in previous report)</p>'
    cls = f"delta-{delta['status']}"
    parts = [
        f"MAE {_format_delta(delta['mae_delta'])} (prev {delta['prev_mae']:.5g})",
        f"SSIM {_format_delta(delta['ssim_delta'], '.6g')} (prev {delta['prev_ssim']:.6g})",
    ]
    if delta["worst_tile_mae_delta"] is not None:
        parts.insert(1, f"Tile MAE {_format_delta(delta['worst_tile_mae_delta'])} (prev {delta['prev_worst_tile_mae']:.5g})")
    return f'<p class="{cls}">Delta vs previous: {escape(delta["status"].upper())} · {escape(", ".join(parts))}</p>'


def _comparator_html(label: str, baseline_url: str, port_url: str, heatmap_url: str, width: int, height: int) -> str:
    b_src = escape(baseline_url, quote=True)
    p_src = escape(port_url, quote=True)
    d_src = escape(heatmap_url, quote=True)
    alt_a = escape(f"Baseline: {label}", quote=True)
    alt_b = escape(f"Port: {label}", quote=True)
    alt_d = escape(f"Diff heatmap: {label}", quote=True)
    return (
        f'<div class="ab-viewer" tabindex="0" data-mode="wipe" data-zoom="fit" style="--wipe:50%">'
        '<div class="ab-toolbar" role="toolbar" aria-label="Image comparison controls">'
        '<button type="button" data-mode="wipe" class="active" aria-pressed="true">Wipe (W)</button>'
        '<button type="button" data-mode="a" aria-pressed="false">Baseline (A)</button>'
        '<button type="button" data-mode="b" aria-pressed="false">Port (B)</button>'
        '<button type="button" data-mode="diff" aria-pressed="false">Diff (D)</button>'
        '<button type="button" data-action="flicker">Flicker (Space)</button>'
        '<label class="ab-slider-wrap">Wipe '
        '<input class="ab-slider" type="range" min="0" max="100" value="50" aria-label="Wipe split percentage">'
        '<span class="ab-pct">50%</span></label>'
        '<button type="button" data-action="zoom" aria-pressed="false">Zoom: Fit</button>'
        '<span class="ab-layer-indicator">Wipe 50% (A | B)</span>'
        '</div>'
        '<p class="ab-missing-note">Source capture image unavailable at original path; see Static overview below.</p>'
        f'<div class="ab-stage"><div class="ab-stack" style="--ab-w:{width}px;--ab-h:{height}px">'
        f'<img class="ab-layer ab-layer-a" loading="lazy" alt="{alt_a}" src="{b_src}" width="{width}" height="{height}">'
        f'<img class="ab-layer ab-layer-b" loading="lazy" alt="{alt_b}" src="{p_src}" width="{width}" height="{height}">'
        f'<img class="ab-layer ab-layer-d" loading="lazy" alt="{alt_d}" src="{d_src}" width="{width}" height="{height}">'
        '<div class="ab-divider" aria-hidden="true"></div>'
        '</div></div></div>'
    )


def _summary_matrix_html(rows, has_compare: bool) -> str:
    if not rows:
        return ""
    extra_cols = "<th>Δ MAE<th>Δ Tile MAE" if has_compare else ""
    lines = [
        '<div class="summary-wrap"><table class="summary-matrix">',
        f'<tr><th>Section<th>Shot<th>Status<th>MAE<th>SSIM<th>Worst Tile MAE<th>P99 Δ<th>Bias RGB{extra_cols}',
    ]
    for row in rows:
        sec_text = escape(row["section"] or "—")
        anchor = escape(row["anchor"], quote=True)
        shot_link = f'<a href="#{anchor}">{escape(row["label"])}</a>'
        badge = _badge_html(row["status"])
        full = row["full"]
        if full is None:
            mae_s = ssim_s = tile_s = p99_s = bias_s = "—"
            d_mae = "<td>—" if has_compare else ""
            d_tile = "<td>—" if has_compare else ""
        else:
            tile_s, p99_s, bias_s = _localized_cells(full)
            mae_s = f"{full['mae']:.5g}"
            ssim_s = f"{full['ssim']:.6g}"
            d_mae = _delta_cell_html(row["delta"], "mae_delta", has_compare)
            d_tile = _delta_cell_html(row["delta"], "worst_tile_mae_delta", has_compare)
        lines.append(
            f"<tr><td>{sec_text}<td>{shot_link}<td>{badge}<td>{mae_s}<td>{ssim_s}"
            f"<td>{tile_s}<td>{p99_s}<td>{escape(bias_s)}{d_mae}{d_tile}"
        )
    lines.append("</table></div>")
    return "\n".join(lines)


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
        if _is_num(val) and val > 0:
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


def _shot_record(label, key, first, second, status, warnings, result=None, delta=None):
    return {
        "label": label,
        "key": [key[0], key[1]],
        "baseline_file": str(first),
        "port_file": str(second),
        "status": status,
        "width": result["width"] if result is not None else None,
        "height": result["height"] if result is not None else None,
        "full": result["full"] if result is not None else None,
        "rois": result["rois"] if result is not None else {},
        "probes": result["probes"] if result is not None else [],
        "crops": result["crops"] if result is not None else [],
        "warnings": warnings,
        "delta": delta,
    }


def _pair(html, md, report_dir, card: _ShotCard, has_compare: bool):
    result = card.result
    full = result["full"]
    tile_mae, p99, bias = _localized_cells(full)
    probes = [f"{p['label']} ({p['x']},{p['y']}) {p['retail']} vs {p['port']} Δ {p['delta']}"
              for p in result["probes"]]
    boxes = [f"{c['width']}×{c['height']} at ({c['x']},{c['y']})" for c in result["crops"]]
    cells = [card.label, card.first.name, card.second.name, f"{full['mae']:.5g}", tile_mae, p99, f"{full['ssim']:.6g}",
             bias, ", ".join(probes), ", ".join(boxes)]
    if has_compare:
        if card.delta is None:
            cells.extend(["new", "new"])
        else:
            cells.extend([
                f"{_format_delta(card.delta['mae_delta'])} ({card.delta['status']})",
                _format_delta(card.delta["worst_tile_mae_delta"]),
            ])
    md.append("| " + " | ".join(map(_md, cells)) + " |")

    html.append(f'<section class="shot-card" id="{escape(card.anchor, quote=True)}">')
    html.append(f'<div class="shot-head"><h3>{escape(card.label)}</h3>{_badge_html(card.status)}</div>')
    html.append(f'<p class="shot-meta">{escape(card.first.name)} vs {escape(card.second.name)}'
                f" · {result['width']}×{result['height']}</p>")
    if card.warnings:
        html.append('<ul class="shot-warnings">'
                    + "".join(f'<li class="warn">{escape(w)}</li>' for w in card.warnings)
                    + "</ul>")
    delta_banner = _delta_banner_html(card.delta, has_compare)
    if delta_banner:
        html.append(delta_banner)
    html.append(_comparator_html(
        card.label,
        _asset_url(report_dir, card.first),
        _asset_url(report_dir, card.second),
        f"{card.folder}/{result['heatmap']}",
        result["width"],
        result["height"],
    ))
    html.append('<details class="ab-static-overview"><summary>Static overview (side-by-side)</summary>')
    html.append(_image(card.folder, result["overview"], "Baseline and port"))
    html.append("</details>")
    html.append("<table><tr><th>Zone<th>MAE<th>Tile MAE<th>P99 Δ<th>SSIM<th>RMSE<th>Peak<th>Changed<th>Bias RGB")
    for name, zone in [("Frame", full), *result["rois"].items()]:
        z_tile, z_p99, z_bias = _localized_cells(zone)
        html.append(f"<tr><td>{escape(name)}<td>{zone['mae']:.5g}<td>{z_tile}<td>{z_p99}"
                    f"<td>{zone['ssim']:.6g}<td>{zone['rmse']:.5g}<td>{zone['max_delta']}"
                    f"<td>{zone['pct_above']:.3g}%<td>{escape(z_bias)}")
    html.append("</table>")
    for probe in probes:
        html.append(f"<p>{escape(probe)}</p>")
    composite = escape(result["composite"], quote=True)
    html.append(f'<details><summary>Heatmap and <a href="{escape(card.folder, quote=True)}/{composite}">composite</a></summary>')
    html.append(_image(card.folder, result["heatmap"], "Amplified differences"))
    html.append("</details>")
    if boxes:
        html.append("<details open><summary>Native crops · baseline / port / difference</summary>")
        for box, crop in zip(boxes, result["crops"]):
            html.append(f"<p>{box}</p>")
            html.append(_image(card.folder, crop["file"], box))
        html.append("</details>")
    html.append("</section>")


def _delta_summary_text(report_sections, target_label: str) -> str:
    counts = Counter()
    for sec in report_sections:
        for shot in sec["shots"]:
            if shot["full"] is None:
                continue
            counts["new" if shot["delta"] is None else shot["delta"]["status"]] += 1
    parts = [
        f"{counts['regressed']} regressed",
        f"{counts['improved']} improved",
        f"{counts['unchanged']} unchanged",
    ]
    if counts["new"]:
        parts.append(f"{counts['new']} new")
    return f"Delta vs {target_label}: " + ", ".join(parts)


def compare(a, tool: Path, reports: Path, comparisons=None, *, report: Path | None = None) -> int:
    prev_report = validate_options(a)
    has_compare = prev_report is not None
    if comparisons is None:
        comparisons = [("", _baseline(a.baseline), a.port)]
    if report is None:
        report = allocate_report(reports)
    sections_html = []
    md = ["## A/B comparison", ""]
    summary_rows = []
    report_sections = []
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
            sections_html.append(f"<h2>{escape(plan.title)}</h2>")
            md.extend(["", f"### {_md(plan.title)}", ""])
        section_results = batch_results[results] if isinstance(results, slice) else results
        sec_failed, sec_json = _section(
            a, tool, report, plan, zip(plan.entries, section_results),
            bool(plan.entries), sections_html, md, summary_rows, prev_report,
        )
        failed |= sec_failed
        report_sections.append(sec_json)

    delta_line = _delta_summary_text(report_sections, str(prev_report.path)) if has_compare else None
    if has_compare:
        prev_label = prev_report.path.parent.name or prev_report.path.name
        md.insert(2, _md(_delta_summary_text(report_sections, prev_label)))
        md.insert(3, "")

    header_bits = [f"<p>Changed pixels have a channel difference above {a.threshold}."
                   " Shortcuts: <code>Space</code> flicker A/B, <code>W</code> wipe, <code>A</code> baseline,"
                   " <code>B</code> port, <code>D</code> diff, <code>Z</code> 1:1 zoom.</p>"]
    if delta_line:
        header_bits.append(f"<p>{escape(delta_line)}</p>")
    matrix_html = _summary_matrix_html(summary_rows, has_compare)
    html = [_HEADER, *header_bits, *([matrix_html] if matrix_html else []), *sections_html, _SCRIPT]

    report_doc = {
        "schema": _REPORT_SCHEMA,
        "version": _REPORT_VERSION,
        "generated_at": datetime.now().astimezone().isoformat(),
        "failed": bool(failed),
        "thresholds": {
            "threshold": a.threshold,
            "fail_mae": a.fail_mae,
            "fail_ssim": a.fail_ssim,
            "fail_tile_mae": getattr(a, "fail_tile_mae", None),
            "fail_thread_mae": getattr(a, "fail_thread_mae", None),
            "ignore_roi": list(getattr(a, "ignore_roi", None) or ()),
        },
        "compared_against": str(prev_report.path) if has_compare else None,
        "sections": report_sections,
    }

    for name, content in (
        ("report.html", "\n".join(html) + "\n"),
        ("report.md", "\n".join(md) + "\n"),
        ("report.json", json.dumps(report_doc, indent=2) + "\n"),
    ):
        path = report / name
        path.write_text(content, encoding="utf-8")
        print(path)
    if delta_line:
        print(delta_line)
    return int(failed)


def _section(a, tool, report, plan, pair_results, has_pairs, html, md, summary_rows, prev_report):
    title, prefix = plan.title, plan.prefix
    left, first = plan.left
    right, second = plan.right
    has_compare = prev_report is not None
    thread_parity = _is_thread_parity(title, left, right)
    fail_tile_mae = getattr(a, "fail_tile_mae", None)
    fail_thread_mae = getattr(a, "fail_thread_mae", None)
    session_notes = list(_settings(left, right))
    section_notes = []
    for name, shots, other in (("baseline", first, second), ("port", second, first)):
        for key in shots:
            if key not in other:
                section_notes.append(f"Unmatched {name}: {_label(key)} ({shots[key].name})")
    if not has_pairs:
        section_notes.append("No matching labels")
    all_shot_notes = []
    gallery, table, previews, json_shots = [], [], [], []
    failed = not has_pairs or (a.action == "verify" and any(key not in first for key in second))
    for (key, folder), result in pair_results:
        label = _label(key)
        anchor = f"shot-{folder.name}"
        shot_warnings = []
        shot_failed = False
        before, after = _metadata(first[key], left), _metadata(second[key], right)
        for run, shot in ((left, before), (right, after)):
            if shot.get("git_sha") and run.get("git_sha") and shot["git_sha"] != run["git_sha"]:
                shot_warnings.append(f"captured with {shot['git_sha']}, checkout {run['git_sha']}")
        for side_name, shot in (("baseline", before), ("port", after)):
            warn = _settle_warning(side_name, shot)
            if warn:
                shot_warnings.append(warn)
        settings = _settings(before, after)
        shot_warnings.extend(note for note in settings if note not in session_notes)
        if "error" in result:
            shot_warnings.append(result["error"])
            failed = True
            all_shot_notes.extend(f"{label}: {w}" for w in shot_warnings)
            gallery.append(
                f'<section class="shot-card" id="{escape(anchor, quote=True)}">'
                f'<div class="shot-head"><h3>{escape(label)}</h3>{_badge_html("fail")}</div>'
                '<ul class="shot-warnings">'
                + "".join(f'<li class="warn">{escape(w)}</li>' for w in shot_warnings)
                + "</ul></section>"
            )
            summary_rows.append(dict(section=title, label=label, anchor=anchor, status="fail", full=None, delta=None))
            json_shots.append(_shot_record(label, key, first[key], second[key], "fail", shot_warnings))
            continue
        previews.append(folder / result["overview"])
        full = result["full"]
        if thread_parity and fail_thread_mae is not None:
            if full["mae"] > fail_thread_mae:
                shot_warnings.append(f"thread parity MAE {full['mae']} > {fail_thread_mae}")
                shot_failed = True
        else:
            if a.fail_mae is not None and full["mae"] > a.fail_mae:
                shot_warnings.append(f"MAE {full['mae']} > {a.fail_mae}")
                shot_failed = True
            elif thread_parity and full["mae"] > 0:
                shot_warnings.append(f"thread parity MAE {full['mae']:.5g} > 0")
        if fail_tile_mae is not None:
            if "worst_tile_mae" not in full:
                raise RuntimeError("Missing worst_tile_mae in diff output. Rebuild with dev.cmd build ab_tool.")
            if full["worst_tile_mae"] > fail_tile_mae:
                shot_warnings.append(f"worst tile MAE {full['worst_tile_mae']} > {fail_tile_mae}")
                shot_failed = True
        if a.fail_ssim is not None and full["ssim"] < a.fail_ssim:
            shot_warnings.append(f"SSIM {full['ssim']} < {a.fail_ssim}")
            shot_failed = True
        if shot_failed:
            failed = True
        status = "fail" if shot_failed else ("warn" if shot_warnings else "pass")
        all_shot_notes.extend(f"{label}: {w}" for w in shot_warnings)
        delta = _compute_delta(full, _match_previous_shot(prev_report, title, label))
        summary_rows.append(dict(section=title, label=label, anchor=anchor, status=status, full=full, delta=delta))
        json_shots.append(_shot_record(label, key, first[key], second[key], status, shot_warnings, result, delta))
        card = _ShotCard(label, anchor, status, first[key], second[key], folder.name, result, shot_warnings, delta)
        _pair(gallery, table, report, card, has_compare)

    if len(previews) > 1:
        for start in range(0, len(previews), 12):
            sheet = prefix + ("sheet.png" if not start else f"sheet-{start // 12 + 1}.png")
            batch = previews[start:start + 12]
            try:
                _native(tool, "sheet", report / sheet, *batch)
            except RuntimeError as exc:
                section_notes.append(f"{sheet}: {exc}")
                failed = True
                continue
            html.append(f'<a href="{sheet}">Contact sheet {start + 1}–{start + len(batch)}</a> ')

    revision = f"{_revision(left)} vs {_revision(right)}"
    html.append(f"<p>{escape(revision)}</p>")
    md.extend([_md(revision), ""])
    section_warnings = [*session_notes, *section_notes]
    for note in section_warnings:
        html.append(f'<p class="warn">{escape(note)}</p>')
    for note in (*section_warnings, *all_shot_notes):
        print(f"warning: {note}", file=sys.stderr)
        md.append(f"- {_md(note)}")
    html.extend(gallery)
    if table:
        cols = "Label | Baseline | Port | MAE | Tile MAE | P99 Δ | SSIM | Bias RGB | RGB probes | Top differences"
        align = "---|---|---|---:|---:|---:|---:|---|---|---"
        if has_compare:
            cols += " | Δ MAE | Δ Tile MAE"
            align += "|---|---"
        md.extend(["", f"| {cols} |", f"|{align}|", *table])
    sec_json = {
        "title": title,
        "revision": revision,
        "baseline_dir": str(plan.baseline_dir),
        "port_dir": str(plan.port_dir),
        "failed": bool(failed),
        "warnings": section_warnings,
        "shots": json_shots,
    }
    return failed, sec_json
