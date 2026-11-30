"""#811 game host read lint: the game host reads a battle's subsystems only through the battle read view.

    python tools/lint/check_game_host_reads.py [--root DIR]
    python tools/lint/check_game_host_reads.py --selftest

sim::BattleReadView (engine/apps/sim/include/alamo/sim/battle_read_view.hpp) is the one read interface presentation
code uses to look at a battle; sim::LiveBattleReadView adapts a running TacticalBattle. A query the host needs is added
to the view (and to alamo::test::StubBattleView) rather than reached through a TacticalBattle subsystem accessor.

Rule: in engine/apps/game/app/, engine/apps/game/src/ and engine/apps/game/include/, a call of a TacticalBattle
subsystem accessor with no arguments - `.X()` or `->X()` for X one of combat, movement, abilities, special_weapons,
hyperspace, engines, weather, captures, garrison, production, hangars, contents, damage_tracking, service_graph,
tables, fog_rw - is a finding. Accessors whose names the view shares (fleet_groups, hero_clashes, space_fields) and
other objects' fog() (the renderer's) cannot be told apart by name, so they are left to review. Plain TacticalBattle
methods (frame, map, reserves, ...) are not subsystem accessors. Comments and string literals are ignored. Exit 1 on a
finding, else 0.
"""
import re
import sys
from pathlib import Path

ACCESSORS = ("combat", "movement", "abilities", "special_weapons", "hyperspace", "engines", "weather", "captures",
             "garrison", "production", "hangars", "contents", "damage_tracking", "service_graph", "tables", "fog_rw")
CALL = re.compile(r"(?:\.|->)\s*(" + "|".join(ACCESSORS) + r")\s*\(\s*\)")
COMMENT_OR_STRING = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"', re.S)
SCOPE = ("engine/apps/game/app", "engine/apps/game/src", "engine/apps/game/include")


def strip(text):
    # keep the line count: a comment or string becomes spaces (its newlines kept)
    return COMMENT_OR_STRING.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def findings(name, text):
    out = []
    for i, line in enumerate(strip(text).splitlines(), 1):
        for m in CALL.finditer(line):
            out.append(f"{name}:{i}: a battle subsystem read ({m.group(1)}()); "
                       "add the query to sim::BattleReadView and read it there (#811)")
    return out


def check(root):
    bad = []
    for scope in SCOPE:
        for path in sorted((root / scope).rglob("*")):
            if path.suffix in (".cpp", ".hpp", ".h", ".inl") and path.is_file():
                rel = path.relative_to(root).as_posix()
                bad.extend(findings(rel, path.read_text(encoding="utf-8", errors="replace")))
    return bad


def selftest():
    good = "\n".join([
        "const sim::LiveBattleReadView rv(*b);",
        "if (rv.has_combat_unit(id)) {}",
        "// b->combat().has_unit(id)",
        'const char* s = "battle.movement().view(";',
        "weather(weather_name(x), 1.0f, true);",
        "const render::FogRenderer& fog = bview_.fog();",
        "for (const auto& g : rv.fleet_groups()) {}",
        "b->frame(); b->map(); b->reserves(p);",
        "",
    ])
    bad = "\n".join([
        "x();",
        "  if (b->combat().has_unit(id)) {}",
        "const auto& mv = battle.movement();",
        "tb->special_weapons().first_tsw();",
        "if (const auto* cps = b->captures()) {}",
        "battle.weather().active() && battle . abilities ( ).is_active(id, k);",
        "",
    ])
    fails = []
    got = findings("good", good)
    if got:
        fails.append("good flagged: %r" % got)
    got = [f.split(":")[1] for f in findings("bad", bad)]
    if got != ["2", "3", "4", "5", "6", "6"]:
        fails.append("bad lines: %r" % got)
    for f in fails:
        print("check_game_host_reads selftest: " + f)
    print("check_game_host_reads selftest: " + ("ok" if not fails else "FAILED"))
    return 0 if not fails else 1


def main(argv):
    if "--selftest" in argv:
        return selftest()
    root = Path(argv[argv.index("--root") + 1]) if "--root" in argv else Path(__file__).resolve().parents[2]
    bad = check(root)
    for b in bad:
        print(b)
    print(f"game host reads: {len(bad)} finding(s) (tools/lint/check_game_host_reads.py)" if bad else "game host reads: ok")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
