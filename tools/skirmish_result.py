"""Read alamo_headless --skirmish-result FILE for outcome and mod sweeps."""

import json
import re
from pathlib import Path


def prepare_result(path):
    """An early exit must never pick up a previous run."""
    Path(path).unlink(missing_ok=True)
    return ["--skirmish-result", str(path)]


def read_result(path):
    try:
        doc = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    if not isinstance(doc, dict) or doc.get("schema") != "alamo.skirmish":
        return None
    if type(doc.get("version")) is not int or doc["version"] != 1:
        return None
    counters = ("ticks", "orders", "rejected", "decisions", "lua_errors", "retail_lua_errors")
    if any(type(doc.get(k)) is not int or doc[k] < 0 for k in counters):
        return None
    crc = doc.get("final_crc")
    if not isinstance(crc, str) or not re.fullmatch(r"[0-9a-fA-F]{16}", crc):
        return None
    if not isinstance(doc.get("fielded"), list):
        return None
    if not isinstance(doc.get("lua_texts"), list) or not all(isinstance(e, str) for e in doc["lua_texts"]):
        return None
    for unit in doc["fielded"]:
        if not isinstance(unit, list) or len(unit) != 3 or not isinstance(unit[0], str) or not all(type(n) is int for n in unit[1:]):
            return None
    if "battle" not in doc or type(doc.get("ended", False)) is not bool:
        return None
    if doc["retail_lua_errors"] > doc["lua_errors"]:
        return None
    battle = doc["battle"]
    if doc.get("ended") and not battle:
        return None
    if battle is not None:
        if not isinstance(battle, dict) or type(battle.get("frames")) is not int or type(battle.get("starbase_lost")) is not bool:
            return None
        if not isinstance(battle.get("victory"), str) or "winner" not in battle or battle["frames"] < 0:
            return None
        if battle["winner"] is None and doc.get("ended"):
            return None
        if battle["winner"] is not None and not isinstance(battle["winner"], str):
            return None
    return doc
