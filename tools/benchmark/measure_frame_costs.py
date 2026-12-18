"""Decision A. Run from the repository root against the retained space_reference.py directory."""
import argparse
import csv
import json
import math
import re
import shutil
import sys
from pathlib import Path
from statistics import median

sys.path.insert(0, str(Path(__file__).parent))
import space_reference as ref


def adjusted(f):
    # HUD capture ran inside the candidate's wall sample, outside both removed scopes.
    return f["wall"] - f["wait"] - (f["logic"] + f["capture"] if f["ticked"] else 0)


def interval(values):
    first, last = {10: (2, 9), 20: (5, 16)}[len(values)]
    ordered = sorted(values)
    return [ordered[first - 1], ordered[last - 1]]


def decision(percent, noise):
    lo, hi = interval(percent)
    if lo >= 10 and lo > noise:
        return "pass"
    if hi < 10 or hi <= noise:
        return "miss"
    return "continue" if len(percent) == 10 else "inconclusive"


def stats(values):
    values = sorted(values)
    return dict(median=median(values), p99=values[math.ceil(.99 * len(values)) - 1], maximum=values[-1])


def frames(path, copy):
    with path.open(newline="") as src:
        all_rows = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(src)]
    start = next(r["tick"] for r in all_rows if r["ticked"]) - 1
    for r in all_rows:
        if ((r["logic"] > 0) != bool(r["ticked"]) or (r["hud_copy"] > 0) != (copy and bool(r["ticked"]))
                or r["capture"] > r["post_tick"] or adjusted(r) <= 0):
            raise ValueError(f"invalid exclusive costs in {path} frame {r['frame']}")
    kept = [r for r in all_rows if r["tick"] > start + ref.WARM_TICKS]
    ticks = [r for r in kept if r["ticked"]]
    draws = [r for r in kept if not r["ticked"]]
    result = {"adjusted": stats(adjusted(r) for r in kept), "ticks": len(ticks), "draws": len(draws)}
    for name, rows in (("tick", ticks), ("draw", draws)):
        result[name] = stats(r["wall"] - r["wait"] for r in rows)
        result[name + "_prepare"] = stats(r["prepare"] + r["draw_build"] + r["record"] for r in rows)
    for key in ("hud_copy", "hud_bytes", "capture", "logic"):
        result[key] = stats(r[key] for r in ticks)
    result["total_bytes"] = sum(r["hud_bytes"] for r in ticks)
    return result


def residency(text, loads):
    # The renderer owns a model until retirement, including any pending GPU upload.
    live = {}
    results = {"model": [], "particle": [], "shader": []}
    for entry, event in re.findall(r"stream_model (\S+) (\w+) at_us", text):
        if event == "request" and entry not in live:
            live[entry] = "loading"
        elif event in ("ready", "failed") and live.get(entry) == "loading":
            live[entry] = event
        elif event == "retire" and entry in live:
            results["model"].append(live.pop(entry))
        else:
            raise ValueError(f"stale model transition {entry} {event}")
    if live:
        raise ValueError("unretired models")
    for kind in ("particle", "shader"):
        rows = list(re.finditer(rf"stream_result {kind} (\d+) (ready|failed) owner (\S+)", text))
        retired = {}
        for event in re.finditer(rf"stream_retire {kind} (\S+)", text):
            if event[1] in retired:
                raise ValueError(f"ambiguous {kind} cache lifetime")
            retired[event[1]] = event.start()
        if (sorted(int(m[1]) for m in rows) != list(range(1, loads[kind][0] + 1))
                or any(m.start() >= retired.get(m[3], -1) for m in rows)):
            raise ValueError(f"invalid {kind} completions")
        results[kind] = [m[2] for m in rows]
    for kind, states in results.items():
        if len(states) != loads[kind][0] or "ready" not in states or "loading" in states:
            raise ValueError(f"incomplete {kind} residency")
    return {kind: states.count("ready") for kind, states in results.items()}


def validate_policy(log, policy, workers, reservations, cold):
    text = log.read_text(encoding="utf-8", errors="replace")
    allocation = re.search(r"allocation requested=(-?\d+) background=(auto|0) reserved=(\d+) simulation=(\d+) "
                           r"render=(\d+) background_workers=(\d+) owner priority=1 cpu_sets=(\S+)", text)
    if not allocation or int(allocation[3]) != reservations or "unknown" in allocation[7]:
        raise ValueError(f"{log}: unknown allocation or main priority")
    sim, render, bg = map(int, allocation.group(4, 5, 6))
    actual = re.findall(r"worker (\w+) slot=(\d+) (\w+) priority=(-?\d+) cpu_sets=(\S+)", text)
    expected = set()
    for name, fg, background in ([("simulation", sim, 0), ("render", render, bg)] if policy != "shared" else [("shared", sim, bg)]):
        expected.update((name, str(i + 1), "foreground" if i < fg else "background") for i in range(fg + background))
    if (workers != (sim + render, bg) or len(actual) != sum(workers) or {row[:3] for row in actual} != expected or
            any(row[-1] == "unknown" for row in actual) or
            bool(render) != (policy != "shared" and workers[0] > 0)):
        raise ValueError(f"{log}: worker mismatch")
    streaming = "background" if workers[0] else "inline"
    parallel = "inline" if policy == "serial" else "pool"
    draw = 1 if policy == "serial" else render or sim
    if f"frame_policy: {policy}, draw threads {draw}, particle steps {parallel}, scene pose inline, streaming {streaming}" not in text:
        raise ValueError(f"{log}: incorrect preparation settings")
    loads = {key: list(map(int, counts)) for key, *counts in re.findall(
        r"stream (\w+) queued (\d+) complete (\d+) synchronous (\d+) worker (\d+)", text)}
    if len(loads) != 7:
        raise ValueError(f"{log}: missing stream counters")
    for kind, (queued, done, sync, on_worker) in loads.items():
        if queued != done or (workers[0] and sync) or (not workers[0] and queued):
            raise ValueError(f"{log}: {kind} failed to drain or fell back")
        if workers[0] and kind in ("model", "particle", "shader") and (on_worker != queued or not queued):
            raise ValueError(f"{log}: missing worker execution for {kind}")
        if cold and text.count("stream_complete " + kind + " ") != done:
            raise ValueError(f"{log}: incomplete cold trace")
    return dict(allocation=allocation.groups(), threads=actual, loads=loads, ready=residency(text, loads) if cold else {})


def read(path):
    return json.loads(path.read_bytes())


def compare(reference, out):
    out.mkdir(parents=True)
    protocol = read(reference / "protocol.json")
    game = Path(protocol["game"])
    for name, digest in read(reference / "data.json").items():
        if ref.sha(game.parent / name) != digest:
            raise ValueError("changed data, regenerate reference first")
    pins = read(reference / "pins.json")
    for name in [*pins, "space_cpu-make.crc", "space_light-make.crc"]:
        shutil.copyfile(reference / name, out / name)
    runtime = out / "runtime"
    runtime.mkdir()
    binary = runtime / "alamo_game.exe"
    files = [Path("build/bin/alamo_game.exe"), *Path("build/bin").glob("*.dll")]
    for file in files:
        shutil.copy2(file, runtime / file.name)
    hashes = {f.name: ref.sha(f) for f in files}
    noise = read(reference / "paired.json")["noise_percent"]
    ref.save_json(out / "plan.json", dict(reference=str(reference), pins=pins, noise=noise, runtime=hashes,
                                          order=["BC", "CB"] * 10, looks=[10, 20], warm=ref.WARM_TICKS,
                                          exclusions="none, abort at first invalid run", primary="space_cpu", candidate="serial"))
    runs = {}

    def replay(label, policy, validate=False, light=False, workers=None, reserve=2, cold=False):
        if any(ref.sha(out / name) != h for name, h in pins.items()) or any(ref.sha(runtime / n) != h for n, h in hashes.items()):
            raise ValueError("changed scenario or runtime")
        scene = out / ("space_light.abench" if light else "space_cpu.abench")
        extra = ["--bench-frame-policy", policy, "--bench-reservations", str(reserve)]
        if cold:
            extra.append("--bench-stream-trace")
        args = dict(validate=validate, workers=workers, extra=extra, cache=out / (label + "-cache" if cold else "cache"))
        r = ref.run(out, game, scene, label, binary, **args)
        r.update(validate_policy(out / (label + ".log"), policy, tuple(map(int, r["workers"])), reserve, cold))
        r.update(frames(out / (label + ".json.frames.csv"), policy != "shared" or validate))
        if not light and (r["cpu_median"] <= r["gpu_median"] or r["ticks"] != 300):
            raise ValueError(f"{label}: invalid workload")
        if not validate:
            expected = runs["verify-" + policy]
            for key in ("allocation", "threads", "device", "workers"):
                if r[key] != expected[key] or (key in ("workers", "device") and r[key] != runs["verify-shared"][key]):
                    raise ValueError(f"{label}: {key} changed")
        runs[label] = r
        ref.save_json(out / "runs.json", runs)
        return r

    for policy in ("shared", "serial", "isolated"):
        replay("verify-" + policy, policy, validate=True, cold=True)
    for n in (0, 1):
        replay("workers-" + str(n), "serial", validate=True, light=True, workers=n)
    for reserve in (2, 3):
        replay(f"reserve-{reserve}", "isolated", validate=True, light=True, reserve=reserve)
    # An explicit foreground count disables automatic E-core workers. Match both settings explicitly.
    count = int(runs["reserve-3"]["workers"][0])
    for reserve in (2, 3):
        control = replay(f"reserve-{reserve}-explicit", "isolated", validate=True, light=True, workers=count, reserve=reserve)
        if tuple(map(int, control["workers"])) != (count, 0):
            raise ValueError("unmatched explicit worker budgets")
    for policy in ("shared", "serial", "isolated"):
        replay("warm-" + policy, policy, validate=True)
    for policy in ("serial", "isolated"):
        for i in range(1, 21):
            for side in ("BC" if i % 2 else "CB"):
                replay(f"{policy}-{i}-{side}", "shared" if side == "B" else policy)
            if i not in (5, 10, 20):
                continue
            summary = summarize(runs, policy, i, noise)
            ref.save_json(out / f"{policy}-{i}.json", summary)
            print(policy, i, summary["outcome"], flush=True)
            if summary["outcome"] not in ("quality", "continue"):
                break
        if policy == "serial" and (summary["outcome"] != "miss" or summary["ideal"]["outcome"] != "pass"):
            break


def summarize(runs, policy, count, noise):
    def effect(b, c):
        result = ref.paired(b, c)
        result.update(median_ms=median(result["ms"]), median_percent=median(result["percent"]))
        if count > 5:
            result.update(ms_interval=interval(result["ms"]), percent_interval=interval(result["percent"]),
                          outcome=decision(result["percent"], noise))
        else:
            result["outcome"] = "quality"
        return result

    base, candidate = [[runs[f"{policy}-{i}-{s}"] for i in range(1, count + 1)] for s in "BC"]
    p99 = [r["cpu_p99"] for r in base]
    result = effect(p99, [r["adjusted"]["p99"] for r in candidate])
    result["raw"] = effect(p99, [r["cpu_p99"] for r in candidate])
    # If even the shared baseline without its movable work would fail, serial work alone cannot explain the miss.
    result["ideal"] = effect(p99, [r["adjusted"]["p99"] for r in base])
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    compare(args.reference.resolve(), args.out.resolve())
