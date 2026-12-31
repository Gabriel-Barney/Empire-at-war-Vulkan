"""Client for an owned alamo_game loopback capture session."""
from datetime import datetime
import json
from pathlib import Path
import re
import shutil
import socket
import time

from ab_guards import Burst, ensure_alone
from ab_refs import record_snap


def listening_port(log, timeout, is_live):
    deadline = time.monotonic() + timeout
    with log.open("rb") as stream:
        tail = b""
        while time.monotonic() < deadline and is_live():
            tail += stream.read(65536)
            match = re.search(rb"ab-control: listening on 127\.0\.0\.1:(\d+)\r?\n", tail)
            if match:
                return int(match[1])
            tail = tail[-64:]
            time.sleep(0.05)
    raise RuntimeError(f"No loopback listener. See {log}")


def request(port, path):
    with socket.create_connection(("127.0.0.1", port), timeout=30) as conn:
        conn.sendall(f"snap {path.name}\n".encode("ascii"))
        with conn.makefile("rb") as stream:
            response = stream.readline(4096).decode("utf-8", errors="replace").strip()
    if response != "ok " + path.with_suffix(".meta.json").name:
        raise RuntimeError(f"GPU capture failed: {response or 'connection closed'}")


def snap(a, desktop, session, folder, is_live):
    run = Path(session["dir"])
    shots = run / "shots"
    label = re.sub("[^a-zA-Z0-9_-]+", "-", a.label)[:64]
    burst = Burst(a.dedup)
    for _ in burst.samples(a.count, a.every):
        ensure_alone(desktop.processes(), session["pid"])
        if not is_live():
            raise ValueError("Game exited before GPU capture")
        now = datetime.now().astimezone()
        image = shots / (now.strftime("%Y%m%d-%H%M%S-%f") + f"_{label}_port.png")
        request(session["ab_control_port"], image)
        sidecar = image.with_suffix(".meta.json")
        size = json.loads(sidecar.read_text(encoding="utf-8"))["resolution"]
        if not image.is_file():
            raise RuntimeError(f"GPU capture missing: {image}")
        if a.dedup and not burst.changed(image.read_bytes()):
            image.unlink()
            sidecar.unlink()
        else:
            if folder != shots:
                shutil.copyfile(image, folder / image.name)
                shutil.copyfile(sidecar, folder / sidecar.name)
                image = folder / image.name
            record_snap(run, image, now.isoformat(), a.label, (0, 0, size["width"], size["height"]), backend="vulkan")
            print(image, flush=True)
