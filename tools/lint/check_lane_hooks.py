"""Check the AI column of the battle hook table against lane bindings (#1672)."""
from collections import Counter
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
SIM = ROOT / "engine/apps/sim"


def code(text):
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)


def check(fields, table, header, source):
    errors = []
    rows = dict(re.findall(
        r'\{\s*"(?:Script\w+Hooks|FogScriptHooks)\.(\w+)"\s*,\s*\w+,\s*\w+,\s*(\w+)', code(table)))
    # Script bindings documented as hook-optional have no battle host.
    optional = {"ai_power_vs", "give_random_sliceable_tech", "type_obsolete"}
    for field in sorted(set(re.findall(r"std::function<[^;]+>\s+(\w+)\s*;", code(fields))) - rows.keys() - optional):
        errors.append(f"{field}: missing script hook table row")

    # Only count wrappers installed from the constructor. A disconnected group
    # still compiles, but would leave the live hooks on the worker.
    methods = dict(re.findall(
        r"(?:BattleAi|LaneHostWrites)::(BattleAi|wrap_lane_hooks|bind_\w+)\([^;]*?\{(.*?)^\}",
        code(source), flags=re.S | re.M))
    source = methods.pop("BattleAi", "")
    while True:
        called = [name for name in methods if re.search(r"\b" + name + r"\s*\(", source)]
        if not called:
            break
        source += "\n" + "\n".join(methods.pop(name) for name in called)
    for switch in ("garrison_spawn_changed", "opportunity_fire_changed"):
        if not re.search(r"bind_switch\([^;]*?&br->" + switch + r"\b", source):
            errors.append(f"{switch}: AI bridge switch has no lane wrapper")
    if not re.search(r"fog_hooks_\.lane_write\s*=", source):
        errors.append("missing fog lane writer")

    # These queries read only map setup, which is immutable for the battle.
    wrapped = {"ground_height", "point_in_field"}
    wrapped.update(re.findall(r"\b(?:k|script_hooks_|fog_hooks_)\.(\w+)\s*=\s*\[", source))
    wrapped.update(re.findall(r"\bbind\s*\(\s*HostOp::\w+\s*,\s*k\.(\w+)", source))
    for name, ai in rows.items():
        if ai != "N" and name not in wrapped:
            errors.append(f"{name}: AI hook has no lane wrapper")

    enum = re.search(r"enum class HostOp[^{]*\{([^}]+)\}", code(header))
    if not enum or not rows:
        return errors + ["missing HostOp enum or script hook table"]
    ops = [item.strip().split("=")[0].strip() for item in enum[1].split(",") if item.strip()]
    if not ops or ops[-1] != "End":
        return errors + ["HostOp must end with End"]
    handlers = Counter(re.findall(r"\b(?:bind|bind_switch|route)\s*\(\s*HostOp::(\w+)", source))
    for op in ops[:-1]:
        if handlers[op] != 1:
            errors.append(f"{op}: expected one apply handler, found {handlers[op]}")
    return errors


def selftest(fields, table, header, source):
    for removed, expected in (
        ("host_writes_.bind_strikes(k);", "bombing_run:"),
        ("bind_lane_effects();", "FogTempReveal:"),
        ("&br->garrison_spawn_changed", "garrison_spawn_changed:"),
        ("fog_hooks_.lane_write =", "missing fog lane writer"),
        ("bind(HostOp::Teleport,", "Teleport:"),
        ("k.energy =", "energy:"),
    ):
        failures = check(fields, table, header, source.replace(removed, ""))
        assert any(message.startswith(expected) for message in failures), removed
    assert check(fields + "std::function<bool()> added;", table, header, source)


if __name__ == "__main__":
    inputs = (
        (ROOT / "engine/lua/include/alamo/lua/script_hooks.hpp").read_text(encoding="utf-8"),
        (SIM / "src/battle_script_hooks.cpp").read_text(encoding="utf-8"),
        (SIM / "include/alamo/sim/lane_host_writes.hpp").read_text(encoding="utf-8"),
        "\n".join(p.read_text(encoding="utf-8") for p in sorted((SIM / "src").glob("battle_ai*.cpp"))))
    if sys.argv[1:] == ["--selftest"]:
        selftest(*inputs)
    else:
        failures = check(*inputs)
        if failures:
            sys.exit("\n".join(failures))
