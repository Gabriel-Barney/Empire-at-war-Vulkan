"""Record the real-time space reference. Run from the repository root after dev.cmd build alamo_game."""
import argparse
import csv
import hashlib
import json
import math
import os
import re
import shutil
import subprocess
from pathlib import Path
from statistics import median

HERE = Path(__file__).resolve().parent
WARM_TICKS = 60
ORDER = ("AB", "BA", "AB", "BA", "AB")


def cpu_p99(frames):
    samples = sorted(f["wall"] - f["wait"] for f in frames)
    return samples[math.ceil(0.99 * len(samples)) - 1]


def paired(a, b):
    ms = [x - y for x, y in zip(a, b, strict=True)]
    percent = [100 * d / x for d, x in zip(ms, a)]
    return {"A": a, "B": b, "ms": ms, "percent": percent, "range_ms": [min(ms), max(ms)],
            "range_percent": [min(percent), max(percent)], "median_A": median(a), "median_B": median(b),
            "noise_percent": median(map(abs, percent))}


def crc_rows(path):
    return [line for line in path.read_text().splitlines() if line and line[0].isdigit()]


def check_crc(full, rows, cadence):
    expected = [row for i, row in enumerate(full)
                if i in (0, len(full) - 1) or int(row.split()[0]) % cadence == 0]
    if rows != expected:
        raise ValueError("missing or divergent CRC records")


def sha(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def save_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def summarize(path, report):
    with path.open(newline="") as stream:
        frames = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(stream)]
    start, end = report["start_tick"], report["end_tick"]
    if (end - start <= WARM_TICKS or len(frames) != report["frames"] or report["gpu_frames"] != len(frames)
            or any(b["frame"] != a["frame"] + 1 for a, b in zip(frames, frames[1:]))
            or [f["tick"] for f in frames if f["ticked"]] != list(range(start + 1, end + 1))
            or any(not all(map(math.isfinite, f.values())) or f["gpu"] <= 0
                   or not 0 <= f["wait"] < f["wall"] for f in frames)):
        raise ValueError(f"{path}: incomplete frame, tick or GPU trace")
    measured = [f for f in frames if f["tick"] > start + WARM_TICKS]
    return {"frames": len(measured), "cpu_p99": cpu_p99(measured),
            "cpu_median": median(f["wall"] - f["wait"] for f in measured),
            "gpu_median": median(f["gpu"] for f in measured), "wait_median": median(f["wait"] for f in measured),
            "tick_median": median(f["sim"] - f["post_tick"] for f in measured if f["ticked"])}


def run(out, game, scene, label, binary, *, make=False, validate=False, profile=False, gpu=False, workers=None,
        extra=(), cache=None):
    name = out / (label + ".json")
    log = out / (label + ".log")
    cadence = 1 if validate else 64
    cmd = [binary, "--hidden", "--game", game, "--cache-dir", cache or out / "cache",
           "--bench-regen" if make else "--bench-scenario", scene, "--bench-report", name,
           "--bench-crc-out", out / (label + ".crc"), "--crc-every", str(cadence), "--bench-settle", "60"]
    cmd.extend(extra)
    if workers is not None:
        cmd += ["--workers", str(workers)]
    if profile:
        cmd += ["--profile-out", out / (label + ".profile")]
    if gpu:
        cmd += ["--bench-preset", "bm-ultra", "--width", "7680", "--height", "2100"]
    print(label, flush=True)
    # A worker warning on stderr can otherwise split a buffered stdout record in the middle.
    diagnostics = out / (label + ".stderr")
    with log.open("wb") as stream, diagnostics.open("wb") as errors:
        stream.write((subprocess.list2cmdline(cmd) + "\n").encode())
        stream.flush()
        subprocess.run(cmd, stdout=stream, stderr=errors, check=True, timeout=600,
                       env=dict(os.environ, ALAMO_VK_VALIDATION=str(int(validate))))
    text = log.read_text(encoding="utf-8", errors="replace")
    text += "\n" + diagnostics.read_text(encoding="utf-8", errors="replace")
    validation = "on" if validate else "off"
    settings = re.search(r"live_space: seed 1, AI 1\+2, steering on, parallel combat on, amortization on, lane off, "
                         rf"workers (\d+), background (\d+), crc every {cadence}, profile {int(profile)}", text)
    report = json.loads(name.read_bytes())
    if (not settings or (not validate and settings[1] == "0") or (workers is not None and int(settings[1]) != workers)
            or "EaW install not found" in text or f", validation {validation}" not in text
            or f"validation: {validation}, 0 errors, 0 warnings" not in text
            or report["result"] != "ok" or report["mode"] != "realtime" or report["screen"] != "battle"
            or report["presentation_check"] != "match" or (not make and report["fingerprint"] != "match")
            or report["excluded_frames"] or report["frame_cap"] or report["present_mode"] != "immediate" or report["taa"] != gpu
            or report["camera_keys"] < 2 or report["warmup_frames"] < 60 or report["ticks"] != report["target_ticks"]
            or (report["preset"], report["width"], report["height"]) !=
               (("bm-ultra", 7680, 2100) if gpu else ("bm-low", 1280, 720))):
        raise ValueError(f"{log}: invalid run settings, presentation or fingerprint")
    if Path(str(name) + ".acmd").read_bytes() != scene.with_suffix(".acmd").read_bytes():
        raise ValueError(f"{log}: admitted commands differ")
    full = crc_rows(out / (scene.stem + "-make.crc"))
    if [int(row.split()[0]) for row in full] != list(range(report["start_tick"], report["end_tick"] + 1)):
        raise ValueError(f"{log}: incomplete reference CRC log")
    check_crc(full, crc_rows(scene.with_suffix(".crc")), 64)
    check_crc(full, crc_rows(out / (label + ".crc")), cadence)
    if profile:
        with Path(str(name) + ".ticks.csv").open(newline="") as stream:
            ticks = list(csv.DictReader(stream))
        summary = (out / (label + ".profile")).read_text(encoding="utf-8")
        gpu_frames = re.search(r"gpu pass.*\nframe\s+(\d+)", summary)
        required = {"tac.perc.fill", "tac.ai.capture", "tac.ai.collect", "lua.exec", "tac.s.move_commit",
                    "cmb.d_units", "cmb.f_projectiles", "tac.ai.p1", "tac.ai.p2"}
        if ([int(t["tick"]) for t in ticks] != list(range(report["start_tick"] + 1, report["end_tick"] + 1))
                or not gpu_frames or int(gpu_frames[1]) != report["gpu_frames"]
                or not required.issubset(ticks[0])
                or not all(any(int(t[p]) > 0 for t in ticks[WARM_TICKS:]) for p in ("tac.ai.p1", "tac.ai.p2"))):
            raise ValueError(f"{log}: incomplete diagnostic profile")
    result = summarize(Path(str(name) + ".frames.csv"), report)
    result["workers"] = settings.groups()
    result["device"] = report["device"]
    return result


def calibrate(out, game, binary):
    base = game.parent / "GameData"
    if not (base / "sweaw.exe").is_file():
        raise ValueError("missing base game fallback (GameData/sweaw.exe)")
    out.mkdir(parents=True)
    save_json(out / "data.json", {p.relative_to(game.parent).as_posix(): sha(p)
                                  for root in (game, base) for p in sorted((root / "Data").rglob("*")) if p.is_file()})
    runtime = [binary, *binary.parent.glob("*.dll")]
    hashes = {p.name: sha(p) for p in runtime}
    for copy in "AB":
        (out / copy).mkdir()
        for path in runtime:
            shutil.copy2(path, out / copy / path.name)
        if {p.name: sha(p) for p in (out / copy).iterdir()} != hashes:
            raise ValueError("baseline copies differ")
    save_json(out / "protocol.json", dict(runtime=hashes, order=ORDER, warm_ticks=WARM_TICKS, game=str(game)))
    cpu, light = out / "space_cpu.abench", out / "space_light.abench"
    results = {}
    pins = {}

    def collect(scene, label, copy, **options):
        if any(sha(out / name) != digest for name, digest in pins.items()):
            raise ValueError(f"{label}: scenario changed after generation")
        result = run(out, game, scene, label, out / copy / binary.name, **options)
        if results:
            first = next(iter(results.values()))
            if any(result[key] != first[key] for key in ("workers", "device")):
                raise ValueError(f"{label}: device or worker allocation changed")
        results[label] = result
        save_json(out / "runs.json", results)
        print(result, flush=True)
        return result

    for scene in (cpu, light):
        shutil.copyfile(HERE / scene.name, scene)
        collect(scene, scene.stem + "-make", "A", make=True, validate=True)
        pins.update({p.name: sha(p) for p in out.glob(scene.stem + ".*")})
        for copy in "AB":
            collect(scene, scene.stem + "-verify-" + copy, copy, validate=True)
    save_json(out / "pins.json", pins)
    collect(light, "space_light-verify-gpu", "B", gpu=True, validate=True)
    collect(cpu, "profile", "A", profile=True)
    collect(light, "light", "A")
    control = collect(light, "gpu", "B", gpu=True)
    if control["gpu_median"] <= control["cpu_median"]:
        raise ValueError("GPU control is CPU bound on this machine")
    samples = {"A": [], "B": []}
    for i, order in enumerate(ORDER, 1):
        for copy in order:
            result = collect(cpu, f"pair-{i}-{copy}", copy)
            if result["cpu_median"] <= result["gpu_median"]:
                raise ValueError("primary scene is GPU bound on this machine")
            samples[copy].append(result["cpu_p99"])
    summary = paired(samples["A"], samples["B"])
    save_json(out / "paired.json", summary)
    print(summary)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path, help="fresh directory under build/")
    parser.add_argument("--game", type=Path, required=True, help="FoC corruption folder")
    calibrate_args = parser.parse_args()
    calibrate(calibrate_args.out.resolve(), calibrate_args.game.resolve(), Path("build/bin/alamo_game.exe"))
