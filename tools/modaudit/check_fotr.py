"""Exercise the FOTR sweep regressions on installed Workshop data."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "goldens"))
from mod_golden import find_mod


def main(exe: str, kind: str) -> int:
    game = os.environ.get("ALAMO_FOC_DATA")
    if not game or not find_mod(game, "1976399102"):
        print("SKIP FOTR sweep needs FoC and Workshop item 1976399102")
        return 77

    expected = {
        "Aurek_Starfighter_Squadron_Half": {"HUNT"},
        "Nantex_Squadron": {"HUNT", "SENSOR_JAMMING"},
        "88th_Flight_Squadron": {"POWER_TO_WEAPONS"},
    }
    args = (["--map", "_MP_SPACE_TRANSITORY_TWISTS", "--sweep-types", ",".join(expected)]
            if kind == "space" else ["--map", "Sandbox_DurgesLance_CIS"])
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "sweep.json"
        subprocess.run([exe, "--sweep", kind, "--game", game, "--workers", "2", "--sweep-out", str(out),
                        *args, "STEAMMOD=1976399102"], check=True)
        doc = json.loads(out.read_bytes())

    if kind == "space":
        types = {t["type"]: t for t in doc["types"]}
        for name, abilities in expected.items():
            unit = types[name]
            observed = {a["ability"] for a in unit["abilities"]
                        if a["used"] and a.get("nebula_blocked") and not a["reject_reason"]}
            assert abilities <= observed, (name, unit["abilities"])
            assert all("ability:" + a not in unit["failed"] for a in abilities), unit["failed"]
    else:
        # Reopening a finished victory battle used to displace the next linked mission.
        hunt = {e["event"] for e in doc["events"] if e["plot"].lower() == r"storyevents\tactical_holo_hunt.xml"}
        assert "Battle_Start" in hunt and len(hunt) >= 63, ("Holo Hunt", len(hunt))
        events = {e["event"]: e for e in doc["events"] if e["plot"].lower() == r"storyevents\tactical_shipyard_struggle.xml"}
        for name in ("Victory_CIS", "Victory_Republic"):
            event = events[name]
            assert event["fired"] and event["triggered"] and event["trigger_via"] == "lua", event
        for name in ("CIS_Goal_06_Failed", "CIS_Goal_07_Failed"):
            event = events[name]
            assert event["fired"] and not event["triggered"] and event["trigger_reason"] == "unmet_prereq", event
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
