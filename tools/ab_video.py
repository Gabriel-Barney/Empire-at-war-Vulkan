"""Extract labelled video frames relative to an event in a local recording."""

from datetime import datetime, timedelta
import math
import os
from pathlib import Path
import re
import subprocess
import tempfile

from ab_refs import record_snap, write_session
from ab_win32 import Monitor


def add_parser(actions):
    parser = actions.add_parser("extract-video", help=__doc__, allow_abbrev=False)
    parser.add_argument("video", type=Path)
    parser.add_argument("--side", choices=("retail", "port"), required=True)
    parser.add_argument("--mod", action="append", help="installed stack used when recording (repeatable)")
    parser.add_argument("--foc-dir", default=os.getenv("ALAMO_FOC_DATA"))
    parser.add_argument("--anchor", type=float, default=0, help="event time in seconds")
    parser.add_argument("--offsets", required=True, help="comma-separated seconds relative to the anchor")
    parser.add_argument("--labels", required=True, help="one comma-separated label per offset")
    parser.add_argument("--width", type=int, help="downscale to this width, preserving aspect ratio")


def extract_video(a, tool: Path, runs: Path, mods: list[str]):
    labels = [label.strip() for label in a.labels.split(",")]
    times = [a.anchor + float(value) for value in a.offsets.split(",")]
    if len(labels) != len(times) or not all(labels):
        raise ValueError("Provide one nonempty label per offset")
    if any(not math.isfinite(t) or not 0 <= t < 9e11 for t in times):
        raise ValueError("Each anchor + offset must be a valid non-negative video time")
    if not a.video.is_file():
        raise ValueError(f"No such recording: {a.video}")
    if not a.foc_dir or not Path(a.foc_dir).is_dir():
        raise ValueError("Set ALAMO_FOC_DATA or --foc-dir to the installation used to record the video")
    if a.width is not None and not 1 <= a.width <= 65535:
        raise ValueError("Invalid output width")

    runs.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now().strftime(f"%Y%m%d-%H%M%S-%f-{a.side}-video")
    with tempfile.TemporaryDirectory(dir=runs) as temp:
        # Never publish a partial sequence if a seek failed or ran past the end.
        run = Path(temp) / stamp
        shots = run / "shots"
        shots.mkdir(parents=True)
        cmd = [tool, a.video.resolve(), shots, "--indexed"]
        if a.width:
            cmd.extend(["--width", str(a.width)])
        cmd.extend(f"{seconds:.7f}" for seconds in times)
        result = subprocess.run(cmd, stdout=subprocess.PIPE, text=True, encoding="utf-8",
                                creationflags=subprocess.CREATE_NO_WINDOW)
        if result.returncode:
            raise ValueError(f"framegrab failed on {a.video} (exit {result.returncode})")
        size = re.search(r"video (\d+)x(\d+), .* -> frames (\d+)x(\d+)", result.stdout)
        if not size:
            raise ValueError("Missing framegrab dimensions. Rebuild with dev.cmd build framegrab.")
        sw, sh, w, h = map(int, size.groups())
        frames = {int(i): int(t) / 1e7 for i, t in re.findall(r"^frame (\d+) (\d+)$", result.stdout, re.M)}
        for i, label in enumerate(labels):
            path = shots / f"frame-{i}.png"
            if i not in frames or not path.is_file():
                raise ValueError(f"No frame for {label} at {times[i]:.7f} s")
            record_snap(run, path, str(timedelta(seconds=frames[i])), label, (0, 0, w, h),
                        video_seconds=frames[i], requested_seconds=times[i])
        write_session(run, a.side, None, Path(a.foc_dir).resolve(), mods,
                      Monitor(None, "video", 0, 0, w, h, None, False), None, None, None,
                      source_video=str(a.video.resolve()), source_size=[sw, sh], anchor=a.anchor)
        run.rename(runs / stamp)
    print(runs / stamp)
