"""Retail + Vulkan CTest. Verify fresh frames and game state in both simulation modes."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def check(game, recipe, mode, folder):
    player_save = folder / "alamo" / "Saves" / "[AutoSave].alsv"
    player_save.parent.mkdir(parents=True)
    player_save.write_bytes(b"keep")
    command = [game, "--hidden", "--no-intro", "--developer", "--audio", "off", "--seed", "42",
               "--width", "1280", "--height", "720", "--sim-thread", mode,
               "--ab-script", recipe, "--png-dir", folder]
    result = subprocess.run(command, env=dict(os.environ, ALAMO_VK_VALIDATION="1", LOCALAPPDATA=str(folder)),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240)
    print(result.stdout.decode("utf-8", errors="replace"))
    result.check_returncode()
    if player_save.read_bytes() != b"keep" or not (folder / "saves" / "[AutoSave].alsv").is_file():
        raise ValueError("The battle autosave must stay inside the capture directory")
    if b"validation: on, 0 errors" not in result.stdout:
        raise ValueError("Missing clean Vulkan validation report")
    for step in json.loads(recipe.read_text(encoding="utf-8"))["steps"]:
        if step["action"] != "shot":
            continue
        path = folder / (step["label"] + "_port.png")
        with path.open("rb") as stream:
            if stream.read(24) != b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR" + struct.pack(">II", 1280, 720):
                raise ValueError(f"Invalid PNG header or dimensions for {path}")
        meta = json.loads(path.with_suffix(".meta.json").read_text(encoding="utf-8"))
        expected = dict(schema="alamo.ab_shot", version=1, sim_thread=mode, seed=42,
                        resolution=dict(width=1280, height=720))
        if any(meta.get(key) != value for key, value in expected.items()):
            raise ValueError(f"Invalid frame metadata for {path}: {meta}")
        if step["label"] == "battle":
            if (not meta["map"] or meta["environment"]["index"] != 0 or not meta["camera"]
                    or meta["sim_tick"] < 5 or not meta["draw_stats"]["draws"]):
                raise ValueError(f"Unexpected battle state for {path}: {meta}")


if __name__ == "__main__":
    for thread in ("inline", "dedicated"):
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as tmp:
            check(Path(sys.argv[1]), Path(__file__).with_name("ab_recipes") / "kuat.json", thread, Path(tmp))
