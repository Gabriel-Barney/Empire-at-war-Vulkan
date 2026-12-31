"""Save ledger lint (TacticalBattle; every saved module in TABLE below).

Every saved class in TABLE has a ledger header that lists each of its data members once. Two rule sets:

Generic classes (MovementSystem, CombatSystem, AbilitySystem, GalacticSim, ConflictManager, StorySession, StoryModel,
CampaignBattles, CampaignMissions, BattleAi, GalacticSimTokenResolver and both AI worlds and players): the ledger macro takes four kinds,
  SAVED(member, hashed)      written by a save function, restored by a read function and walked by a hash function;
  SAVED(member, unhashed)    written and restored, not in the CRC (the reason goes in the comment of the line);
  REBUILT(member, "why")     set again from the same inputs when a load rebuilds the owner (setup, host, map load);
  DERIVED(member, "why")     recomputed from saved state: a cache, scratch, the records of one tick, a host callback;
  CHECKED(member, "why")     not restored, but the save / read functions read it (a fingerprint the read checks, the
                             object store or rules they look ids up in).
The check fails when a member is missing, listed twice or stale; when a save function names a REBUILT or DERIVED member
(mark it SAVED or CHECKED); when a SAVED member is not named by a save function or by a read function; when a
SAVED(.., hashed) member is not named by a hash function, or a SAVED(.., unhashed) one is (fix the ledger). A function
is named in TABLE by `Class::name` (a regex such as `hash_\\w+` matches several); the check reads every definition of it
in the entry's source files and in the class header, and the member names those bodies mention (`\\bname\\b`). A member
written by a helper (a free function handed `*this`'s fields) is named in the function that hands it over.

In the AI worlds the public owner walks two different objects. Count only accesses through the world and
player receivers in each function, so a local or a staged field with the same name cannot stand in for a live
member. As elsewhere these are name checks, not a proof of data flow or byte order. The tactical world's relink
inputs must still be named in relink() and the derived inputs in read(). Use --list with TacticalAiWorld::Impl, GalacticAiWorld::Impl,
tactical::PlayerAi or ai::PlayerAi.

TacticalBattle (the first ledger) keeps its own rules, described here:
Every data member of TacticalBattle (engine/apps/sim/include/alamo/sim/tactical_battle.hpp) is declared once in the
ledger engine/apps/sim/src/tactical_battle_ledger.hpp as SAVED (written by state_io or a module save part), REBUILT (set
again by the rebuilt battle's setup from the same inputs) or DERIVED (recomputed from saved state: caches, per-tick
scratch, host-fed gates). A SAVED entry also says whether the per-tick CRC covers it (#797): SAVED(member, how, hashed)
or SAVED(member, how, "unhashed: <reason>"). Hashed means named by a battle hash function: TacticalBattle::hash*,
TacticalBattle::*_hash, or an inline TacticalBattle accessor that a CampaignBattles::hash_* body calls on battle_
(battle_->movement().hash_units(h) hashes movement_). This check fails when
  - a member is missing from the ledger, or listed twice, or the ledger names something that is not a member;
  - state_io (tactical_battle_save.cpp) touches a member the ledger does not mark SAVED, or a SAVED entry of kind
    "state" is not touched by state_io;
  - a SAVED entry of kind "part" (a module system written by write_part) is not named in write_part;
  - a SAVED entry has no `hashed` / "unhashed: <reason>" (a new saved member must say), a `hashed` one is in no battle
    hash function, or an "unhashed" one is in one (fix the ledger, not the hash: adding a member to the hash moves every
    CRC log and is a declared behaviour change of its own).
The battle itself checks the state_io side at run time too (TacticalBattle::check_save_ledger, a probe archive: every
field state_io walks lies inside a SAVED member and every SAVED "state" member is walked), from the save-and-continue
test (alamo_sim_save_continue_tests).

Scope: non-static data members and fields of registered BATTLE_COMPONENTS. Other records (PlanetState, Unit,
...) need manual save and hash updates or a shared visit function. The record exception is the
record pilot of #925, RECORDS below (SpawnRequest): every field of the record is named by the loop over it in the owner's
save function and assigned by the loop in its read function, or listed there as unsaved with a reason (the write and the
read walk, not the hash). The parser reads
declarations, not C++: --selftest holds the forms it must find, the generic rules on a synthetic class, and plants a
member in every class of TABLE (the real files) expecting exactly one new "missing" error.
Usage: check_battle_ledger.py [--selftest] [--list [Class]] [--only Class]
  --list      print the members the parser found with their ledger kind (and, for generic classes, which save / read /
              hash functions name them)
Exit: 0 in step, 1 differences, 2 a file is missing. Runs as the ctest entry alamo_sim_battle_ledger_lint (synthetic
suite: dev.cmd suite synthetic).
"""
import os
import re
import sys
import tempfile
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import repo_cache  # noqa: E402

ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
HEADER = os.path.join(ROOT, "engine", "apps", "sim", "include", "alamo", "sim", "tactical_battle.hpp")
LEDGER = os.path.join(ROOT, "engine", "apps", "sim", "src", "tactical_battle_ledger.hpp")
SAVE = os.path.join(ROOT, "engine", "apps", "sim", "src", "tactical_battle_save.cpp")
SIM_SRC = os.path.join(ROOT, "engine", "apps", "sim", "src")
BATTLE_HASH_FNS = [r"hash\w*", r"\w+_hash"]

# Statements that declare no instance data. `static` data members are shared by every battle, not battle state.
SKIP_STARTS = ("using ", "friend ", "static ", "static_assert", "template", "typedef ", "#", "explicit ", "virtual ",
               "constexpr ", "inline ", "operator", "~")


_STRIP_COMMENTS_RE = re.compile(
    r'//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|"(?:\\[\s\S]|[^"\\])*(?:"|\Z)|\'(?:\\[\s\S]|[^\'\\])*(?:\'|\Z)'
)
_BRACE_RE = re.compile(r"[{}]")
_PAREN_RE = re.compile(r"[()]")
_STMT_TOK_RE = re.compile(r"[{};]")


def _strip_comments_repl(m):
    s = m.group(0)
    c = s[0]
    if c == "/":
        return "\n" * s.count("\n") if len(s) >= 2 and s[1] == "*" else ""
    return '""' if c == '"' else "''"


def strip_comments(text):
    """Comments and string / char literals out (literals become empty), line breaks kept."""
    if 'R"' not in text and "'" not in text:
        return _STRIP_COMMENTS_RE.sub(_strip_comments_repl, text)
    out = []
    pos, n = 0, len(text)
    while True:
        m = _STRIP_COMMENTS_RE.search(text, pos)
        if m is None:
            out.append(text[pos:])
            return "".join(out)
        ms = m.start()
        c = text[ms]
        if c == "'" and ms > 0 and text[ms - 1].isdigit():
            out.append(text[pos:ms + 1])  # a digit separator (1'000), not a char literal
            pos = ms + 1
            continue
        if c == '"' and ms > 0 and text[ms - 1] == "R":  # raw string R"(...)"
            k = text.find("(", ms + 1)
            delim = text[ms + 1:k] if k >= 0 else ""
            end = text.find(")" + delim + '"', k + 1) if k >= 0 else -1
            out.append(text[pos:ms])
            out.append('""')
            pos = n if end < 0 else end + len(delim) + 2
            continue
        out.append(text[pos:ms])
        s = m.group(0)
        if c == "/":
            if len(s) >= 2 and s[1] == "*":
                out.append("\n" * s.count("\n"))
        else:
            out.append('""' if c == '"' else "''")
        pos = m.end()


def _read_stripped(path, stripped_cache=None):
    p_str = os.fspath(path)
    if stripped_cache is not None and p_str in stripped_cache:
        return stripped_cache[p_str]
    s = strip_comments(repo_cache.read_text(path, encoding="utf-8", errors="strict"))
    if stripped_cache is not None:
        stripped_cache[p_str] = s
    return s


def class_body(text, name):
    """The text between the braces of `class <name> [final] [: bases] {` (comments already stripped)."""
    m = re.search(r"\b(?:class|struct)\s+" + re.escape(name) + r"\s*(?:final\s*)?(?::[^;{]*)?\{", text)
    if not m:
        return None
    depth = 1
    for bm in _BRACE_RE.finditer(text, m.end()):
        depth += 1 if bm.group(0) == "{" else -1
        if depth == 0:
            return text[m.end():bm.start()]
    return text[m.end():]


def top_statements(body):
    """Statements at depth 0 of a class body: a nested brace block is kept inside its statement, a function body or a
    nested type's body ends the statement (`void f() { ... }` has no `;`)."""
    stmts = []
    start, depth, pos = 0, 0, 0
    while True:
        m = _STMT_TOK_RE.search(body, pos)
        if m is None:
            break
        i = m.start()
        c = m.group(0)
        if c == "{":
            depth += 1
            pos = i + 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                s = body[start:i + 1].strip()
                head = s[:s.find("{")]
                rest = body[i + 1:].lstrip()
                is_type = re.match(r"^(struct|class|enum|union)\b", head.strip())
                if is_type and not rest.startswith(";"):
                    pos = i + 1  # `struct {...} x_;`: the declarator follows the body, the statement ends at its `;`
                    continue
                if ")" in head or is_type:
                    if rest.startswith(";"):
                        i = body.index(";", i)
                    stmts.append(s)
                    start = i + 1
                    pos = i + 1
                    continue
            pos = i + 1
        else:  # ';'
            if depth == 0:
                stmts.append(body[start:i].strip())
                start = i + 1
            pos = i + 1
    return [" ".join(s.split()) for s in stmts if s.strip()]


def split_top(s, sep=","):
    if sep not in s:
        return [s]
    parts, depth, cur = [], 0, []
    for c in s:
        if c in "<([{":
            depth += 1
        elif c in ">)]}":
            depth -= 1
        if c == sep and depth == 0:
            parts.append("".join(cur))
            cur = []
        else:
            cur.append(c)
    parts.append("".join(cur))
    return parts


TYPE_SYNTAX = ("decltype", "alignas", "noexcept", "sizeof", "alignof")


def cut_init(p):
    """A declarator without a bit-field width or initializer: the text before the first top-level `=` (not `==`, `<=`, ...) or `{`."""
    if "=" not in p and "{" not in p and ":" not in p:
        return p
    depth = 0
    for k, c in enumerate(p):
        if c in "<([":
            depth += 1
        elif c in ">)]":
            depth -= 1
        elif depth == 0 and c == "{":
            return p[:k]
        elif depth == 0 and c == ":" and p[k - 1] != ":" and p[k + 1:k + 2] != ":":
            return p[:k]  # bit-field width
        elif depth == 0 and c == "=" and (k == 0 or p[k - 1] not in "=<>!") and p[k + 1:k + 2] != "=":
            return p[:k]
    return p


def is_function(lhs):
    """True for a function declaration: the first top-level `(` (outside template arguments) follows a name that is not
    type syntax (decltype, alignas, ...). `int (*fp_)(int)` (a `(` after no name) is a pointer member."""
    if "(" not in lhs:
        return False
    depth, k = 0, 0
    while k < len(lhs):
        c = lhs[k]
        if c == "<":
            depth += 1
        elif c == ">":
            depth -= 1
        elif c == "(" and depth == 0:
            m = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*$", lhs[:k])
            if m and m.group(1) in TYPE_SYNTAX:
                level, k = 1, k + 1  # skip the group
                while k < len(lhs) and level:
                    level += {"(": 1, ")": -1}.get(lhs[k], 0)
                    k += 1
                continue
            if lhs[k + 1:].lstrip()[:1] in ("*", "&"):
                return False  # `int (*fp_)(int)`: a pointer declarator, not a parameter list
            return bool(m)
        k += 1
    return False


def declarator_name(p):
    m = re.search(r"\(\s*[\*&]+\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*[\(\[]", p)  # (*fp_)(args) / (&r_)[n]
    if m:
        return m.group(1)
    p = re.sub(r"(\[[^\]]*\]\s*)+$", "", p).strip()  # array extents
    m = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*$", p)
    return m.group(1) if m and m.group(1) != "operator" else None


def class_header(path):
    """Read the same documented member declarations as the compiler, including inline chunk writers."""
    header = Path(path)

    def topic(match):
        return repo_cache.read_text(header.parent / match.group(1), encoding="utf-8", errors="strict")

    return re.sub(r'^#include "(?:alamo/[\w/]+/)?(\w+/\w+\.inl)"$', topic,
                  repo_cache.read_text(header, encoding="utf-8", errors="strict"), flags=re.MULTILINE)


def data_members(header_text, cls="TacticalBattle", declarations=None, *, stripped=False):
    text = header_text if stripped else strip_comments(header_text)
    text = re.sub(r"(?m)^[ \t]*#.*$", "", text)  # #ifdef blocks: both sides are members
    body = class_body(text, cls)
    if body is None:
        return None
    return body_members(body, declarations)


def body_members(body, declarations=None):
    names = []
    for raw in top_statements(body):
        s = raw
        while True:  # access labels (several in a row)
            t = re.sub(r"^(public|private|protected)\s*:\s*", "", s)
            if t == s:
                break
            s = t
        s = re.sub(r"^mutable\s+", "", s)
        if not s or s.startswith(SKIP_STARTS):
            continue
        tm = re.match(r"^(struct|class|union|enum(?:\s+class|\s+struct)?)\b", s)
        if tm:
            if "{" in s:  # a nested type; with a declarator after its body (`struct {...} x_;`) also a member
                s = s[s.rfind("}") + 1:].strip()
                if not s:
                    continue
                s = "T " + s
            else:  # an elaborated type (`struct lua_State* L_;`) or a forward declaration (`struct X;`)
                s = s[tm.end():].strip()
        if s.endswith("}") and is_function(s[:s.find("{")]):
            continue  # inline function definition
        parts = [cut_init(p).strip() for p in split_top(s)]
        if is_function(parts[0]):
            continue
        for k, p in enumerate(parts):
            name = declarator_name(p)
            if not name:
                continue
            if k == 0 and not re.search(r"[\s\*&>)]", p):
                continue  # a lone word (a forward declaration, a macro use)
            if declarations is not None:
                declarations[name] = p
            names.append(name)
    return names


# Registered values are expanded from their declarations, independently of what the ledger happens to list.
BATTLE_COMPONENTS = {
    "map_state_": ("BattleMapState", "battle_map_state.hpp"),
    "deployment_": ("BattleDeployment", "battle_deployment.hpp"),
    "callbacks_": ("BattleCallbacks", "battle_callbacks.hpp"),
    "story_state_": ("BattleStoryState", "battle_story_state.hpp"),
    "queries_": ("BattleQueries", "battle_queries.hpp"),
    "teams_": ("BattleTeams", "battle_teams.hpp"),
    "visuals_": ("BattleVisuals", "battle_visuals_state.hpp"),
    "events_": ("BattleEvents", "battle_events.hpp"),
    "production_state_": ("BattleProduction", "battle_production_state.hpp"),
    "tables_state_": ("BattleTypeTables", "battle_tables_state.hpp"),
    "hangar_runtime_": ("BattleHangarRuntime", "battle_hangar_runtime.hpp"),
    "fighters_": ("BattleFighters", "battle_fighters.hpp"),
    "land_formations_": ("BattleLandFormations", "battle_land_formations.hpp"),
    "bt_": ("BattleHostState", "battle_host.hpp"),
    "fleet_state_": ("BattleFleet", "battle_fleet.hpp"),
    "pads_": ("BattlePads", "battle_pads.hpp"),
    "weather_": ("BattleWeather", "battle_weather.hpp"),
    "l1_": ("BattleL1", "battle_l1.hpp"),
    "economy_": ("BattleEconomy", "battle_economy.hpp"),
    "services_": ("BattleServices", "battle_services.hpp"),
    "avoidance_": ("BattleAvoidance", "battle_avoidance.hpp"),
    "clash_": ("BattleHeroClash", "battle_clash.hpp"),
    "capture_": ("BattleCapture", "battle_capture.hpp"),
    "spawners_": ("BattleSpawners", "battle_spawners.hpp"),
    "fog_state_": ("BattleFogState", "battle_fog.hpp"),
    "victory_": ("BattleVictoryState", "battle_victory.hpp"),
    "hg_": ("BattleHangarState", "battle_hangar_works.hpp"),
    "retreat_": ("RetreatCountdown", "retreat.hpp"),
    "retreat_.flight": ("RetreatFlight", "retreat.hpp"),
}
MEMBER_PATH = r"[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*"


def battle_fields(header, components=None, *, header_stripped=None):
    declarations = {}
    members = data_members(header if header_stripped is None else header_stripped,
                           declarations=declarations, stripped=header_stripped is not None)
    if members is None:
        return None
    if components is None:
        components = {path: (cls, repo_cache.read_text(Path(HEADER).with_name(file), encoding="utf-8", errors="strict"))
                      for path, (cls, file) in BATTLE_COMPONENTS.items() if path.partition(".")[0] in members}

    def expand(prefix, fields, owner):
        for field in fields:
            path = prefix + field
            if path not in components:
                yield path
                continue
            cls, text = components[path]
            child = {}
            nested = data_members(text, cls, child)
            if nested is None or not re.search(r"\b" + re.escape(cls) + r"\s+" + re.escape(field) + r"\b", owner[field]):
                raise ValueError(f"ledger: expected {path} to be a {cls} with a visible declaration")
            yield from expand(path + ".", nested, child)

    return list(expand("", members, declarations))


def member_paths(body, prefix=""):
    """Yield every prefix so a read of x_.a.b names x_.a if a is itself a saved record."""
    compact = re.sub(r"\s*\.\s*", ".", body)
    # Overlap matches so a hash read through a receiver (b.hg_.used) still names hg_.used.
    for match in re.finditer(r"\b" + prefix + "(?=(" + MEMBER_PATH + "))", compact):
        path = match.group(1)
        while path:
            yield path
            path = path.rpartition(".")[0]


def ledger_entries(text):
    entries = []
    body = strip_comments(text)
    for m in re.finditer(r"\b(SAVED|REBUILT|DERIVED)\(\s*(" + MEMBER_PATH + r")\s*(?:,\s*([A-Za-z_]+))?", body):
        if m.group(2) in ("m", "member", "name"):
            continue  # the macro's own parameter list
        entries.append((m.group(1), m.group(2), m.group(3) or ""))
    return entries


def state_io_body(save_text, *, stripped=False):
    t = save_text if stripped else strip_comments(save_text)
    m = re.search(r"void\s+TacticalBattle::state_io\s*\(", t)
    if not m:
        return None
    return brace_block(t, t.index("{", m.end()))


def write_part_body(save_text, *, stripped=False):
    t = save_text if stripped else strip_comments(save_text)
    m = re.search(r"void\s+TacticalBattle::write_part\s*\(", t)
    if not m:
        return None
    return brace_block(t, t.index("{", m.end()))


_CHUNK_WRITER_RE = re.compile(r"\bvoid\s+write_\w+\s*\([^)]*\)\s*const\s*\{([^{}]*)\}")


def without_line_comments(text):
    """`//` comments out, string literals kept (the ledger's reasons are strings)."""
    out = []
    for line in text.splitlines():
        in_str, k = False, 0
        while k < len(line):
            c = line[k]
            if c == '"' and (k == 0 or line[k - 1] != "\\"):
                in_str = not in_str
            elif not in_str and line.startswith("//", k):
                line = line[:k]
                break
            k += 1
        out.append(line)
    return "\n".join(out)


SAVED_CRC_RE = re.compile(r'\bSAVED\(\s*(' + MEMBER_PATH + r')\s*,\s*([A-Za-z_]+)\s*(?:,\s*(hashed|unhashed|"(?:[^"\\]|\\.)*"))?\s*\)')


def ledger_crc(text):
    """{member: the third SAVED argument as written ('' when absent)} of every SAVED entry."""
    out = {}
    for m in SAVED_CRC_RE.finditer(without_line_comments(text)):
        if m.group(1) in ("m", "member", "name"):
            continue  # the macro's own parameter list
        out[m.group(1)] = m.group(3) or ""
    return out


def battle_hash_use(header_text, battle_texts, campaign_text, members, *, header_stripped=None):
    """{member: [hash function names]} for the TacticalBattle members the battle's CRC systems name: the bodies of
    TacticalBattle::hash* / *_hash (out of class in battle_texts, inline in the class) and of the inline accessors a
    CampaignBattles::hash_* body calls on battle_."""
    hs = strip_comments(header_text) if header_stripped is None else header_stripped
    body = class_body(re.sub(r"(?m)^[ \t]*#.*$", "", hs), "TacticalBattle")
    bodies = function_bodies(battle_texts, "TacticalBattle", BATTLE_HASH_FNS, body)
    accessors = set()
    for _, b in function_bodies([campaign_text], "CampaignBattles", [r"hash_\w+"]):
        accessors |= set(re.findall(r"\bbattle_\s*->\s*([A-Za-z_]\w*)\s*\(", b))
    accessors = sorted(a for a in accessors if not any(re.fullmatch(p, a) for p in BATTLE_HASH_FNS))
    if accessors:
        bodies += function_bodies([], "TacticalBattle", [re.escape(a) for a in accessors], body)
    return named(bodies, set(members), member_paths)


def battle_hash_sources(roots=None, stripped_cache=None):
    """Find definitions by owning class, including functions moved to a topic file."""
    battle, campaign = [], []
    if roots is None:
        roots = (Path(SIM_SRC), Path(HEADER).parent)
    for root in roots:
        for path in sorted(repo_cache.walk_files(root, "", (), (".cpp", ".hpp"))):
            text = repo_cache.read_text(path, encoding="utf-8", errors="strict")
            has_battle = "TacticalBattle::" in text
            has_campaign = "CampaignBattles::" in text
            if not has_battle and not has_campaign:
                continue
            p_str = os.fspath(path)
            if stripped_cache is not None and p_str in stripped_cache:
                stripped = stripped_cache[p_str]
            else:
                stripped = strip_comments(text)
                if stripped_cache is not None:
                    stripped_cache[p_str] = stripped
            if has_battle:
                battle.append(stripped)
            if has_campaign:
                campaign.append(stripped)
    return battle, "\n".join(campaign)


def check_crc(entries, crc, use):
    """The hashed / unhashed claims of the SAVED entries against the hash functions' use."""
    errors = []
    for kind, name, how in entries:
        if kind != "SAVED":
            continue
        claim = crc.get(name, "")
        hashed_by = sorted(set(use.get(name, [])))
        if claim == "hashed":
            if not hashed_by:
                errors.append(f"ledger: SAVED({name}, {how}, hashed) is named by no battle hash function "
                              f"(TacticalBattle::hash* / *_hash, or a CampaignBattles::hash_* accessor): mark it "
                              f"\"unhashed: <reason>\"")
        elif claim.startswith('"unhashed:') and claim[len('"unhashed:'):-1].strip():
            if hashed_by:
                errors.append(f"ledger: SAVED({name}, {how}, unhashed) is named by {', '.join(hashed_by)} (mark it hashed)")
        else:
            errors.append(f"ledger: SAVED({name}, {how}) needs `hashed` or \"unhashed: <reason>\" as its third "
                          f"argument (is it in the per-tick CRC?)")
    return errors


def check(header_text, ledger_text, save_text, hash_sources=None, components=None):
    """hash_sources: (battle texts, campaign_battles text) for the hashed / unhashed claims; None reads the real files."""
    errors = []
    header_stripped = strip_comments(header_text)
    try:
        members = battle_fields(header_text, components, header_stripped=header_stripped)
    except ValueError as error:
        return [str(error)]
    if members is None:
        return ["tactical_battle.hpp: class TacticalBattle not found"]
    entries = ledger_entries(ledger_text)
    seen = {}
    for kind, name, how in entries:
        if name in seen:
            errors.append(f"ledger: {name} is listed twice ({seen[name]} and {kind})")
        seen[name] = kind
        if kind == "SAVED" and how not in ("state", "part", "chunk"):
            errors.append(f"ledger: SAVED({name}, ...) needs `state` (state_io), `part` (write_part) or `chunk`")
    mset = set(members)
    dup = sorted({n for n in members if members.count(n) > 1})
    for n in dup:
        errors.append(f"tactical_battle.hpp: member {n} declared twice (parser)")
    for n in members:
        if n not in seen:
            errors.append(f"ledger: TacticalBattle::{n} is missing; add it as SAVED, REBUILT or DERIVED "
                          f"(engine/apps/sim/src/tactical_battle_ledger.hpp)")
    for name in seen:
        if name not in mset:
            errors.append(f"ledger: {name} is not a TacticalBattle data member (renamed or removed?)")
    save_stripped = strip_comments(save_text)
    sio = state_io_body(save_stripped, stripped=True)
    wp = write_part_body(save_stripped, stripped=True)
    if sio is None or wp is None:
        errors.append("tactical_battle_save.cpp: state_io or write_part not found")
        return errors
    touched = set(member_paths(sio, r"b\."))
    for name in sorted(touched):
        if name not in mset:
            continue  # a member function call (b.foo()) is not state
        kind = seen.get(name)
        if kind != "SAVED":
            errors.append(f"state_io: writes {name}, which the ledger marks {kind or 'nothing'} (mark it SAVED, state)")
    chunk_bodies = None
    for kind, name, how in entries:
        if kind != "SAVED":
            continue
        if how == "state" and name not in touched:
            errors.append(f"state_io: SAVED({name}, state) is not written by state_io")
        if how == "part" and not re.search(r"\b" + re.escape(name) + r"\b", wp):
            errors.append(f"write_part: SAVED({name}, part) is not written by write_part")
        if how == "chunk":
            if chunk_bodies is None:
                chunk_bodies = [m.group(1) for m in _CHUNK_WRITER_RE.finditer(header_stripped)]
            if not any(re.search(r"\b" + re.escape(name) + r"\b", b) for b in chunk_bodies):
                errors.append(f"SAVED({name}, chunk): no inline TacticalBattle::write_*() const in tactical_battle.hpp writes it")
    battle_texts, campaign_text = hash_sources if hash_sources is not None else battle_hash_sources()
    errors += check_crc(entries, ledger_crc(ledger_text),
                        battle_hash_use(header_text, battle_texts + [header_stripped], campaign_text, members,
                                        header_stripped=header_stripped))
    return errors


# ---------------------------------------------------------------------------------------------- generic classes

def identifiers(body):
    return re.findall(r"\b[A-Za-z_][A-Za-z0-9_]*\b", body)


class Entry:
    """One saved class: its header, its ledger header, the source files that define its functions, and the regexes of
    its save, read and hash function names (`Class::<name>`)."""

    def __init__(self, cls, header, ledger, sources, save, read, hash_fns):
        self.cls, self.header, self.ledger = cls, header, ledger
        self.sources, self.save, self.read, self.hash = sources, save, read, hash_fns
        self.label = self.owner = cls
        self.relink = ()

    def accesses(self, key, body):
        return identifiers(body)


class AiEntry(Entry):
    """One AI world's Impl or PlayerAi. The latter has the same spelling in two namespaces."""

    def __init__(self, owner, header, ledger, sources, player=None, relink=()):
        cls = "PlayerAi" if player else owner + "::Impl"
        super().__init__(cls, header, ledger, sources, ["write"], ["read"], ["hash"])
        self.owner = owner
        self.relink = relink
        if player:
            self.label = player + "::PlayerAi"
            self.receivers = {"save": r"p\.|a->", "read": r"pa\.|cur->", "hash": r"a->"}
        else:
            self.receivers = {"save": r"m\.", "read": r"m\.", "hash": r"w\.", "relink": r"m\."}

    def accesses(self, key, body):
        if key == "hash":
            # Galactic's lost queues must be empty at CRC time. The assertion contributes no bytes.
            body = re.sub(r"\bassert\s*\([^;]*\);", "", body)
        if key == "read":
            # The reader seeds staged state from the live player before decoding it. Only the
            # later copy back into the player can count as restoring that state.
            body = re.sub(r"\bsp\.\w+\s*=\s*pa\.\w+\s*;", "", body)
        return re.findall(r"\b(?:" + self.receivers[key] + r")(\w+)", body)


ENG = "engine/"
TACTICAL_SRC = ENG + "ai/tactical/src/"
GALACTIC_SRC = ENG + "ai/src/"
TACTICAL_WALKS = [TACTICAL_SRC + "tactical_ai_save.cpp"]
GALACTIC_WALKS = [GALACTIC_SRC + "galactic_ai.cpp", GALACTIC_SRC + "galactic_ai_save.cpp"]
TABLE = [
    AiEntry("TacticalAiWorld", TACTICAL_SRC + "tactical_ai_impl.hpp", TACTICAL_SRC + "tactical_ai_ledger.hpp", TACTICAL_WALKS,
            relink=("host", "w", "relink_types", "saved_type_count", "saved_types_digest", "saved_types_remapped")),
    AiEntry("TacticalAiWorld", TACTICAL_SRC + "tactical_ai_impl.hpp", TACTICAL_SRC + "player_ai_ledger.hpp", TACTICAL_WALKS,
            player="tactical"),
    AiEntry("GalacticAiWorld", GALACTIC_SRC + "galactic_ai_impl.hpp", GALACTIC_SRC + "galactic_ai_ledger.hpp",
            GALACTIC_WALKS),
    AiEntry("GalacticAiWorld", GALACTIC_SRC + "galactic_ai_impl.hpp", GALACTIC_SRC + "player_ai_ledger.hpp",
            GALACTIC_WALKS, player="ai"),
    Entry("MovementSystem", ENG + "tactical/movement/include/alamo/tactical/movement/movement_system.hpp",
          ENG + "tactical/movement/src/movement_ledger.hpp", [ENG + "tactical/movement/src"],
          save=["write"], read=["read"], hash_fns=[r"hash_\w+", "register_crc"]),
    Entry("CombatSystem", ENG + "tactical/combat/include/alamo/tactical/combat/combat_system.hpp",
          ENG + "tactical/combat/src/combat_ledger.hpp", [ENG + "tactical/combat/src"],
          save=["write"], read=["read"], hash_fns=[r"hash_\w+", r"register_\w*crc"]),
    Entry("AbilitySystem", ENG + "tactical/abilities/include/alamo/tactical/abilities/ability_system.hpp",
          ENG + "tactical/abilities/src/ability_ledger.hpp", [ENG + "tactical/abilities/src"],
          save=["write"], read=["read"], hash_fns=[r"hash\w*", "register_crc"]),
    Entry("GalacticSim", ENG + "galactic/include/alamo/galactic/campaign.hpp",
          ENG + "galactic/src/galactic_ledger.hpp", [ENG + "galactic/src"],
          save=["write"], read=["read"], hash_fns=[r"hash_\w+", "register_crc"]),
    Entry("ConflictManager", ENG + "galactic/include/alamo/galactic/conflicts.hpp",
          ENG + "galactic/src/conflicts_ledger.hpp", [ENG + "galactic/src"],
          save=["write"], read=["read"], hash_fns=[r"hash\w*", "register_crc"]),
    Entry("StorySession", ENG + "apps/sim/include/alamo/sim/story_session.hpp",
          ENG + "apps/sim/src/story_session_ledger.hpp", [ENG + "apps/sim/src"],
          save=[r"write\w*"], read=[r"read\w*"], hash_fns=[r"hash\w*", "register_crc"]),
    Entry("StoryModel", ENG + "lua/include/alamo/lua/story_model.hpp",
          ENG + "lua/src/story_model_ledger.hpp", [ENG + "lua/src/story_state.cpp"],
          save=["write"], read=["read"], hash_fns=[r"hash\w*", "register_crc"]),
    Entry("CampaignBattles", ENG + "apps/sim/include/alamo/sim/campaign_battles.hpp",
          ENG + "apps/sim/src/campaign_battles_ledger.hpp", [ENG + "apps/sim/src"],
          save=[r"write_\w+", r"register_\w+_chunks"], read=[r"read_\w+", r"register_\w+_chunks"],
          hash_fns=[r"hash_\w+", "register_crcs"]),
    Entry("CampaignMissions", ENG + "apps/sim/include/alamo/sim/campaign_missions.hpp",
          ENG + "apps/sim/src/campaign_missions_ledger.hpp", [ENG + "apps/sim/src/campaign_missions.cpp"],
          save=[r"write_\w+"], read=[r"read_\w+"], hash_fns=["hash"]),
    Entry("BattleAi", ENG + "apps/sim/include/alamo/sim/battle_ai.hpp",
          ENG + "apps/sim/src/battle_ai_ledger.hpp",
          [ENG + "apps/sim/src/battle_ai.cpp", ENG + "apps/sim/src/battle_ai_lane.cpp",
           ENG + "apps/sim/src/battle_ai_save.cpp", ENG + "apps/sim/src/battle_ai_perception.cpp",
           ENG + "apps/sim/src/battle_ai_answers.cpp", ENG + "apps/sim/src/battle_ai_orders.cpp",
           ENG + "apps/sim/src/battle_ai_batch.cpp", ENG + "apps/sim/src/battle_ai_impl.hpp"],
          save=["write", "visit_saved"], read=["read"], hash_fns=["hash", "visit_saved"]),
    Entry("GalacticSimTokenResolver", ENG + "ai/include/alamo/ai/galactic_ai_tokens.hpp",
          GALACTIC_SRC + "galactic_ai_tokens_ledger.hpp", [GALACTIC_SRC],
          save=["write", "visit_saved"], read=["read"], hash_fns=["hash", "visit_saved"]),
]


def source_texts(entry, stripped_cache=None):
    """Comment-stripped text of every .cpp / .hpp under the entry's source folders (or the named files), and the
    header's."""
    paths = []
    for s in entry.sources:
        p = os.path.join(ROOT, s)
        if os.path.isdir(p):
            paths += [os.path.join(p, f) for f in sorted(os.listdir(p)) if f.endswith((".cpp", ".hpp", ".inl"))]
        else:
            paths.append(p)
    paths.append(os.path.join(ROOT, entry.header))
    owner_prefix = entry.owner + "::"
    out = []
    for p in paths:
        if stripped_cache is not None and p in stripped_cache:
            s = stripped_cache[p]
            if owner_prefix in s:
                out.append(s)
            continue
        raw = repo_cache.read_text(p, encoding="utf-8", errors="strict")
        if owner_prefix not in raw:
            continue
        s = strip_comments(raw)
        if stripped_cache is not None:
            stripped_cache[p] = s
        out.append(s)
    return out


def matching_paren(t, k):
    """The index after the `)` that closes the `(` before t[k]."""
    depth = 1
    for m in _PAREN_RE.finditer(t, k):
        depth += 1 if m.group(0) == "(" else -1
        if depth == 0:
            return m.end()
    return len(t)


def brace_block(t, i):
    """t[i] is `{`: the block up to its matching `}`."""
    depth = 1
    for m in _BRACE_RE.finditer(t, i + 1):
        depth += 1 if m.group(0) == "{" else -1
        if depth == 0:
            return t[i:m.end()]
    return t[i:]


QUALS = re.compile(r"\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?(?:final\s*)?(?:->\s*[^{;]+)?\{")


def function_bodies(texts, cls, name_res, class_text=None):
    """Every definition of `cls::<name>(...) {...}` with <name> matching one of name_res, out of class in `texts` and
    inline in the class body `class_text`: a list of (name, body)."""
    names = "(?:" + "|".join(name_res) + ")"
    out = []
    cls_prefix = cls + "::"
    qualified = re.compile(re.escape(cls) + r"::(" + names + r")\s*\(")
    inline = re.compile(r"(?<![\w.>:])(" + names + r")\s*\(")
    targets = [(t, qualified, True) for t in texts if cls_prefix in t]
    if class_text:
        targets.append((class_text, inline, False))
    for t, pat, check_word_start in targets:
        for m in pat.finditer(t):
            if check_word_start and m.start() > 0 and (t[m.start() - 1].isalnum() or t[m.start() - 1] == "_"):
                continue
            if not re.fullmatch(names, m.group(1)):
                continue
            k = matching_paren(t, m.end())
            q = QUALS.match(t, k)
            if not q:
                continue
            out.append((m.group(1), brace_block(t, q.end() - 1)))
    return out


def generic_entries(ledger_text):
    entries = []
    for m in re.finditer(r"\b(SAVED|REBUILT|DERIVED|CHECKED)\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?:,\s*([A-Za-z_]+))?",
                         strip_comments(ledger_text)):
        if m.group(2) in ("m", "member", "name"):
            continue  # a macro's own parameter list
        entries.append((m.group(1), m.group(2), m.group(3) or ""))
    return entries


def drop_save_only(body):
    """The body without the argument lists of save_only*(...) calls (written, not hashed)."""
    out, i = [], 0
    for m in re.finditer(r"\bsave_only\w*\s*\(", body):
        if m.start() < i:
            continue
        out.append(body[i:m.end()])
        i = matching_paren(body, m.end()) - 1
    out.append(body[i:])
    return "".join(out)


def named(bodies, mset, accesses=identifiers):
    """Members of mset each body mentions: {member: [function names]}."""
    out = {}
    for fn, body in bodies:
        for w in set(accesses(body)) & mset:
            out.setdefault(w, []).append(fn)
    return out


def generic_usage(entry, header_text, texts):
    stripped = re.sub(r"(?m)^[ \t]*#.*$", "", strip_comments(header_text))
    body_all = class_body(stripped, entry.cls)
    if body_all is None:
        return None, None, None
    members = body_members(body_all)
    body = body_all if entry.owner == entry.cls else None
    mset = set(members)
    use, found = {}, {}
    walks = {"save": entry.save, "read": entry.read, "hash": entry.hash}
    if entry.relink:
        walks["relink"] = ["relink"]
    for key, fns in walks.items():
        bodies = function_bodies(texts, entry.owner, fns, body)
        found[key] = bool(bodies)
        if key == "hash":  # a field list shared with the save: save_only(...) arguments are not hashed
            bodies = [(fn, drop_save_only(b)) for fn, b in bodies]
        use[key] = named(bodies, mset, lambda b: entry.accesses(key, b))
    return members, use, found


def check_generic(entry, header_text, ledger_text, texts):
    """The generic rules (module docstring) for one class; a list of error strings."""
    c = entry.label
    members, use, found = generic_usage(entry, header_text, texts)
    if members is None:
        return [f"{entry.header}: class {c} not found"]
    errors = []
    for key, fns in (("save", entry.save), ("read", entry.read), ("hash", entry.hash)):
        if not found[key]:
            errors.append(f"{c}: no {key} function ({', '.join(fns)}) found in {', '.join([entry.header, *entry.sources])}")
    for member in entry.relink:
        if member not in members or member not in use["relink"]:
            errors.append(f"{c}: {member} must be a member named by {entry.owner}::relink")
    entries = generic_entries(ledger_text)
    seen = {}
    for kind, name, how in entries:
        if name in seen:
            errors.append(f"{c} ledger: {name} is listed twice ({seen[name][0]} and {kind})")
        seen[name] = (kind, how)
        if kind == "SAVED" and how not in ("hashed", "unhashed"):
            errors.append(f"{c} ledger: SAVED({name}, ...) needs `hashed` or `unhashed`")
    mset = set(members)
    for n in sorted({n for n in members if members.count(n) > 1}):
        errors.append(f"{c}: member {n} declared twice (parser)")
    for n in members:
        if n not in seen:
            errors.append(f"{c} ledger: {c}::{n} is missing; add it as SAVED, REBUILT, DERIVED or CHECKED ({entry.ledger})")
    for name in seen:
        if name not in mset:
            errors.append(f"{c} ledger: {name} is not a {c} data member (renamed or removed?)")
    for name, (kind, how) in seen.items():
        if name not in mset:
            continue
        saved_by, read_by, hashed_by = use["save"].get(name), use["read"].get(name), use["hash"].get(name)
        if name in entry.relink and kind == "DERIVED" and not read_by:
            errors.append(f"{c}: {name} is needed by relink but not named by read")
        if kind == "SAVED":
            if not saved_by:
                errors.append(f"{c}: SAVED({name}) is not named by a save function ({', '.join(entry.save)})")
            if not read_by:
                errors.append(f"{c}: SAVED({name}) is not named by a read function ({', '.join(entry.read)}): "
                              f"written but not restored")
            if how == "hashed" and not hashed_by:
                errors.append(f"{c}: SAVED({name}, hashed) is not named by a hash function ({', '.join(entry.hash)})")
            if how == "unhashed" and hashed_by:
                errors.append(f"{c}: SAVED({name}, unhashed) is named by {', '.join(sorted(set(hashed_by)))} "
                              f"(mark it hashed)")
        elif kind in ("REBUILT", "DERIVED") and saved_by:
            errors.append(f"{c}: {', '.join(sorted(set(saved_by)))} names {name}, which the ledger marks {kind} "
                          f"(mark it SAVED, or CHECKED when the save only reads it)")
    return errors


# ---------------------------------------------------------------------------------------------- inner records (#925)

class Record:
    """One record a saved member holds (a pilot, #925): every field of struct `name` (in `header`) must be named by the
    loop over that record in the owner's save function (`for (const Name& s : ...)` in Owner::save) and assigned by the
    loop in its read function (`s.field = ...` in Owner::read), or be listed in `unsaved` as {field: "reason"}."""

    def __init__(self, name, header, owner, sources, save, read, unsaved=None):
        self.name, self.header, self.owner, self.sources = name, header, owner, sources
        self.save, self.read, self.unsaved = save, read, unsaved or {}


RECORDS = [
    Record("SpawnRequest", ENG + "tactical/abilities/include/alamo/tactical/abilities/ability_host.hpp",
           "AbilitySystem", [ENG + "tactical/abilities/src/ability_save.cpp"], save="write", read="read"),
]


def record_loops(bodies, name):
    """(variable, loop body) of every `for (const? Name& v : ...)` in the function bodies."""
    out = []
    loop = re.compile(r"\bfor\s*\(\s*(?:const\s+)?" + re.escape(name) + r"\s*&\s*([A-Za-z_]\w*)\s*:[^)]*\)\s*")
    for _, b in bodies:
        for m in loop.finditer(b):
            if b[m.end():m.end() + 1] == "{":
                out.append((m.group(1), brace_block(b, m.end())))
            else:  # a single statement
                out.append((m.group(1), b[m.end():b.find(";", m.end()) + 1]))
    return out


def check_record(rec, header_text, texts):
    """The field rules (Record) for one record; a list of error strings."""
    fields = data_members(header_text, rec.name)
    if fields is None:
        return [f"{rec.header}: struct {rec.name} not found"]
    errors = []
    for f in sorted(set(rec.unsaved) - set(fields)):
        errors.append(f"{rec.name}: unsaved field {f} is not a {rec.name} field (renamed or removed?)")
    for key, fn in (("save", rec.save), ("read", rec.read)):
        loops = record_loops(function_bodies(texts, rec.owner, [fn]), rec.name)
        if not loops:
            errors.append(f"{rec.name}: no `for ({rec.name}& x : ...)` loop in {rec.owner}::{fn} "
                          f"({', '.join(rec.sources)})")
            continue
        for f in fields:
            if f in rec.unsaved:
                continue
            if key == "save":  # named (`w.u8(s.f)`, `put_vec3(w, s.f)`)
                hit = any(re.search(r"\b" + re.escape(v) + r"\s*\.\s*" + re.escape(f) + r"\b", b) for v, b in loops)
            else:  # restored: assigned (`s.f = ...`, not `==`) or handed to a getter (`get_x(r, s.f)`)
                hit = any(re.search(r"\b" + re.escape(v) + r"\s*\.\s*" + re.escape(f) + r"\s*=(?!=)", b) or
                          re.search(r"\bget\w*\s*\([^;]*\b" + re.escape(v) + r"\s*\.\s*" + re.escape(f) + r"\b", b)
                          for v, b in loops)
            if not hit:
                what = "written" if key == "save" else "restored"
                errors.append(f"{rec.name}::{f} is not {what} by {rec.owner}::{fn} ({', '.join(rec.sources)}): "
                              f"add its save line, or list it as unsaved with a reason (RECORDS in "
                              f"tools/lint/check_battle_ledger.py)")
    return errors


def record_texts(rec, stripped_cache=None):
    return [_read_stripped(os.path.join(ROOT, s), stripped_cache) for s in rec.sources]


def run_record(rec, header_override=None, source_override=None, stripped_cache=None):
    for p in [rec.header] + rec.sources:
        if not os.path.isfile(os.path.join(ROOT, p)):
            return [f"{p} is missing"], 2
    header = header_override if header_override is not None else read_text(rec.header)
    texts = [strip_comments(source_override)] if source_override is not None else record_texts(rec, stripped_cache)
    return check_record(rec, header, texts), 0


def selftest_records():
    """The SpawnRequest pilot (#925) on the real files: the cancelled write line, read line, or both removed name
    SpawnRequest::cancelled; a planted field with no save line fails."""
    rec = RECORDS[0]
    base, code = run_record(rec)
    assert code == 0 and base == [], base
    src = read_text(rec.sources[0])
    write_line, read_line = "w.u8(s.cancelled);", "s.cancelled = cancelled != 0;"
    assert src.count(write_line) == 1 and src.count(read_line) == 1, "the cancelled save lines moved: update this test"
    for label, s, want in (("write", src.replace(write_line, ""), ["written"]),
                           ("read", src.replace(read_line, ""), ["restored"]),
                           ("both", src.replace(write_line, "").replace(read_line, ""), ["written", "restored"])):
        got, _ = run_record(rec, source_override=s)
        assert len(got) == len(want) and all(g.startswith("SpawnRequest::cancelled is not " + w)
                                             for g, w in zip(got, want)), (label, got)
    got, _ = run_record(rec, header_override=plant(read_text(rec.header), rec.name))
    assert len(got) == 2 and all(g.startswith("SpawnRequest::planted_member_ is not") for g in got), got
    marked = Record(rec.name, rec.header, rec.owner, rec.sources, rec.save, rec.read, {"planted_member_": "test"})
    got, _ = run_record(marked, header_override=plant(read_text(rec.header), rec.name))
    assert got == [], got
    stale = Record(rec.name, rec.header, rec.owner, rec.sources, rec.save, rec.read, {"gone": "test"})
    got, _ = run_record(stale)
    assert len(got) == 1 and "unsaved field gone" in got[0], got
    print(f"check_battle_ledger selftest (record fields: {', '.join(r.name for r in RECORDS)}): ok")


def plant(header_text, cls):
    """The header with one more data member in class `cls` (right after its opening brace)."""
    m = re.search(r"\b(?:class|struct)\s+" + re.escape(cls) + r"\s*(?:final\s*)?(?::[^;{]*)?\{", header_text)
    return header_text[:m.end()] + "\n    int planted_member_ = 0;\n" + header_text[m.end():]


def read_text(rel):
    return repo_cache.read_text(os.path.join(ROOT, rel), encoding="utf-8", errors="strict")


def run_entry(entry, header_override=None, texts=None, stripped_cache=None):
    for p in (entry.header, entry.ledger):
        if not os.path.isfile(os.path.join(ROOT, p)):
            return [f"{p} is missing"], 2
    header = header_override if header_override is not None else class_header(Path(ROOT) / entry.header)
    if texts is None:
        texts = source_texts(entry, stripped_cache)
    return check_generic(entry, header, read_text(entry.ledger), texts), 0


def selftest_generic():
    header = """
class Thing final : public Base {
public:
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);
    void hash(StateHasher& h) const { h.u32(count_); hash_more(h); }
private:
    void hash_more(StateHasher& h) const;
    const Store* store_ = nullptr;
    int count_ = 0;
    std::vector<int> names_;
    int cache_ = 0;
    int setup_ = 0;
};
"""
    src = """
void Thing::write(ByteWriter& w) const { w.u32(store_->size()); w.i32(count_); put(w, names_); }
bool Thing::read(ByteReader& r) { if (r.u32() != store_->size()) return false; count_ = r.i32(); get(r, names_); cache_ = 0; return true; }
void Thing::hash_more(StateHasher& h) const { (void)h; }
"""
    ledger = """
#define THING_LEDGER(SAVED, REBUILT, DERIVED, CHECKED) \\
    CHECKED(store_, "the store the ids are looked up in") \\
    SAVED(count_, hashed) \\
    SAVED(names_, unhashed) \\
    DERIVED(cache_, "a cache") \\
    REBUILT(setup_, "setup")
"""
    e = Entry("Thing", "h", "l", [], ["write"], ["read"], [r"hash\w*"])

    def run(hd=header, s=src, ld=ledger):
        return check_generic(e, hd, ld, [strip_comments(s), strip_comments(hd)])

    assert run() == [], run()
    r = run(hd=plant(header, "Thing"))
    assert len(r) == 1 and "planted_member_ is missing" in r[0], r
    r = run(s=src.replace("get(r, names_);", ""))  # written but not restored
    assert len(r) == 1 and "SAVED(names_) is not named by a read" in r[0], r
    r = run(s=src.replace("put(w, names_);", "put(w, names_); w.i32(cache_);"))  # writes a derived member
    assert len(r) == 1 and "names cache_" in r[0] and "DERIVED" in r[0], r
    r = run(hd=header.replace("h.u32(count_);", ""))  # a hashed member no hash function names
    assert len(r) == 1 and "SAVED(count_, hashed)" in r[0], r
    r = run(s=src.replace("(void)h;", "h.u32(names_.size());"))  # an unhashed member the hash names
    assert len(r) == 1 and "SAVED(names_, unhashed)" in r[0] and "hash_more" in r[0], r
    r = run(ld=ledger.replace("    REBUILT(setup_, \"setup\")\n", "    REBUILT(setup_, \"setup\") \\\n    SAVED(gone_, hashed)\n"))
    assert len(r) == 1 and "gone_ is not a Thing data member" in r[0], r
    # a field list shared by the save and the CRC: save_only(...) arguments are saved, not hashed
    assert drop_save_only("a(x_); a.save_only(y_, f(z_)); a.save_only_seq(v_, g); a(w_);") == \
        "a(x_); a.save_only(); a.save_only_seq(); a(w_);", drop_save_only("a(x_); a.save_only(y_, f(z_)); a(w_);")
    print("check_battle_ledger selftest (generic rules): ok")


def selftest_ai():
    world = AiEntry("World", "h", "l", [], relink=("store",))
    player = AiEntry("World", "h", "l", [], player="test")
    header = "struct World::Impl { int ids; int store; }; struct PlayerAi { int ids; };"
    src = """
void World::write() { save(m.ids); save(p.ids); }
void World::hash() { assert(w.ids.empty()); hash(a->ids); }
void World::read() { m.store = store; m.ids = ids; sp.ids = pa.ids; read(sp.ids); pa.ids = sp.ids; }
void World::relink() { attach(m.store); }
"""

    def run(entry, source):
        ledger = "SAVED(ids, unhashed) DERIVED(store)" if entry is world else "SAVED(ids, hashed)"
        return check_generic(entry, header, ledger, [source])

    assert not run(world, src) and not run(player, src)
    for entry, removed, expected in ((world, "save(m.ids);", "save function"),
                                     (player, "pa.ids = sp.ids;", "read function"),
                                     (player, "hash(a->ids);", "hash function"),
                                     (world, "m.store = store;", "read"),
                                     (world, "attach(m.store);", "relink")):
        errors = run(entry, src.replace(removed, ""))
        assert len(errors) == 1 and expected in errors[0], (removed, errors)


def selftest_planted():
    """A member planted in each TABLE class (the real files) gives exactly one new error: it is missing."""
    stripped_cache = {}
    for entry in TABLE:
        texts = source_texts(entry, stripped_cache)
        base, code = run_entry(entry, texts=texts)
        if code:
            raise AssertionError(base)
        header = class_header(Path(ROOT) / entry.header)
        # Topics declare methods and types. Keep storage and construction order in the class header.
        assert data_members(header, entry.cls) == data_members(read_text(entry.header), entry.cls), entry.cls
        got, _ = run_entry(entry, plant(header, entry.cls), texts=texts)
        new = [x for x in got if x not in base]
        assert len(new) == 1 and "planted_member_ is missing" in new[0], (entry.cls, new)
    hb = class_header(HEADER)
    # Keep construction order visible in one place. A topic may declare methods and types, never storage.
    hb_members = data_members(hb)
    assert hb_members == data_members(repo_cache.read_text(HEADER, encoding="utf-8", errors="strict"))
    lb = repo_cache.read_text(LEDGER, encoding="utf-8", errors="strict")
    sb = repo_cache.read_text(SAVE, encoding="utf-8", errors="strict")
    hs = battle_hash_sources(stripped_cache=stripped_cache)
    comps = {path: (cls, repo_cache.read_text(Path(HEADER).with_name(file), encoding="utf-8", errors="strict"))
             for path, (cls, file) in BATTLE_COMPONENTS.items() if path.partition(".")[0] in hb_members}
    base = check(hb, lb, sb, hash_sources=hs, components=comps)
    new = [x for x in check(plant(hb, "TacticalBattle"), lb, sb, hash_sources=hs, components=comps) if x not in base]
    assert len(new) == 1 and "planted_member_ is missing" in new[0], ("TacticalBattle", new)
    print(f"check_battle_ledger selftest (planted member in {len(TABLE) + 1} classes): ok")


def selftest():
    selftest_battle()
    selftest_generic()
    selftest_ai()
    selftest_planted()
    selftest_records()
    return 0


def selftest_components():
    header = "class TacticalBattle { Hangar hg_; };"
    state = "struct Hangar { bool used; int pending; int cache; int setup; };"
    ledger = """
    SAVED(hg_.used, state, hashed)
    SAVED(hg_.pending, state, "unhashed: pending event")
    DERIVED(hg_.cache, "scratch")
    REBUILT(hg_.setup, "map")
    """
    save = """
    void TacticalBattle::state_io(Ar& a, Self& b) { a(b.hg_.used, b.hg_.pending); }
    void TacticalBattle::write_part(SavePart p, ByteWriter& w) const {}
    """
    crc = "void TacticalBattle::hangar_hash(StateHasher& h) const { h.boolean(hg_.used); h.u32(other_.pending); }"

    def run(decl=state, rows=ledger, walk=save, hashing=crc):
        return check(header, rows, walk, ([hashing], ""), {"hg_": ("Hangar", decl)})

    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        (root / "hangar.cpp").write_text(crc, encoding="utf-8")
        sources = battle_hash_sources([root])
        assert check(header, ledger, save, sources, {"hg_": ("Hangar", state)}) == []
    assert run() == [], run()
    wrong_owner = "struct Other { Hangar hg_; }; class TacticalBattle { NewHangar hg_; };"
    mismatch = check(wrong_owner, ledger, save, ([crc], ""), {"hg_": ("Hangar", state)})
    assert len(mismatch) == 1 and "expected hg_" in mismatch[0], mismatch
    nested = {"hg_": ("Hangar", state.replace("bool used;", "Inner inner;")),
              "hg_.inner": ("Inner", "struct Inner { bool used; };")}
    def deeper(s):
        return s.replace("hg_.used", "hg_.inner.used")
    assert check(header, deeper(ledger), deeper(save), ([deeper(crc)], ""), nested) == []
    assert any("hg_.inner.used is missing" in e for e in check(header, ledger, deeper(save), ([deeper(crc)], ""), nested))
    assert any("hg_.extra is missing" in e for e in run(decl=state.replace("bool used;", "bool used; int extra;")))
    assert any("hg_.used is listed twice" in e for e in run(rows=ledger + "SAVED(hg_.used, state, hashed)"))
    assert any("hg_.gone" in e for e in run(rows=ledger + 'DERIVED(hg_.gone, "gone")'))
    assert any("hg_.cache" in e for e in run(walk=save.replace("b.hg_.pending", "b.hg_.cache")))
    assert any("hg_.setup" in e for e in run(walk=save.replace("b.hg_.pending", "b.hg_.setup")))
    assert any("hg_.pending, state) is not written" in e for e in run(walk=save.replace(", b.hg_.pending", "")))
    assert any("hg_.pending, state, unhashed" in e for e in run(hashing=crc.replace("other_", "hg_")))
    alias = crc.replace("h.u32(other_.pending)", "const auto& b = *this; h.u32(b.hg_.pending)")
    assert any("hg_.pending, state, unhashed" in e for e in run(hashing=alias))
    assert any("hg_.used, state, hashed" in e for e in run(hashing=crc.replace("hg_.used", "other_.used")))


def selftest_battle():
    selftest_components()
    check_real = globals()["check"]
    header = """
class TacticalBattle {
public:
    struct Inner { int not_a_member_ = 0; };
    void f(int x);
    int g() const { return a_; }
    static constexpr int kN = 3;
    std::function<void(int)> cb_;
    void write_groups(ByteWriter& w) const { groups_.write(w); }
private:
    Groups groups_;
    template <class Ar, class Self>
    static void state_io(Ar& a, Self& b);
    int a_ = 0, b_ = 1;
    std::vector<std::pair<int, std::string>> hints_;
    float arr_[4] = {};
    std::unique_ptr<X> sys_;
#ifdef HAVE_X
    mutable std::unique_ptr<X> own_;
#endif
    TacticalBattle& operator=(const TacticalBattle&) = delete;
    int c_{3};
};
"""
    ledger = """
#define ALAMO_TACTICAL_BATTLE_LEDGER(SAVED, REBUILT, DERIVED) \\
    SAVED(groups_, chunk, "unhashed: written by its own chunk") \
    SAVED(a_, state, hashed) \\
    SAVED(b_, state, hashed) \\
    SAVED(arr_, state, "unhashed: a // cache") \\
    SAVED(sys_, part, hashed) \\
    REBUILT(hints_, "map load") \\
    DERIVED(cb_, "host") \\
    DERIVED(own_, "cache") \
    DERIVED(c_, "cache")
"""
    save = """
void TacticalBattle::state_io(Ar& a, Self& b) { a(b.a_, b.b_); a(b.arr_[0]); (void)b.g(); }
void TacticalBattle::write_part(SavePart p, ByteWriter& w) const { put_system(w, sys_.get()); }
void TacticalBattle::hash(StateHasher& h) const { h.i32(a_); s4_hash(h); }
void TacticalBattle::s4_hash(StateHasher& h) const { h.i32(b_); }
"""
    campaign = """
void CampaignBattles::hash_sys(StateHasher& h) const { if (battle_) battle_->sys().hash(h); }
void CampaignBattles::write_state(ByteWriter& w) const { battle_->groups().write(w); }
"""
    header = header.replace("    void write_groups(", "    X& sys() { return *sys_; }\n    Groups& groups() { return groups_; }\n    void write_groups(")

    def check(h, ld, sv):  # the real check, with this test's hash sources
        return check_real(h, ld, sv, ([strip_comments(sv)], strip_comments(campaign)))
    got = data_members(header)
    want = ["cb_", "groups_", "a_", "b_", "hints_", "arr_", "sys_", "own_", "c_"]
    assert got == want, got
    assert check(header, ledger, save) == [], check(header, ledger, save)
    # the hashed / unhashed claims (#797): an unmarked SAVED entry, a hashed one no hash names, an unhashed one a hash names
    e = check(header, ledger.replace("SAVED(b_, state, hashed)", "SAVED(b_, state)"), save)
    assert len(e) == 1 and "SAVED(b_, state) needs `hashed`" in e[0], e
    e = check(header, ledger, save.replace("h.i32(b_);", ""))
    assert len(e) == 1 and "SAVED(b_, state, hashed) is named by no battle hash function" in e[0], e
    e = check(header, ledger, save.replace("h.i32(b_);", "h.i32(b_); h.u32(arr_[0]);"))
    assert len(e) == 1 and "SAVED(arr_, state, unhashed) is named by s4_hash" in e[0], e
    e = check(header, ledger.replace('"unhashed: a // cache"', '"unhashed: "'), save)
    assert len(e) == 1 and "SAVED(arr_, state) needs" in e[0], e
    e = check(header, ledger.replace('"unhashed: a // cache"', '"cache"'), save)
    assert len(e) == 1 and "SAVED(arr_, state) needs" in e[0], e
    e = check(header, ledger.replace("SAVED(sys_, part, hashed)", 'SAVED(sys_, part, "unhashed: x")'), save)
    assert len(e) == 1 and "SAVED(sys_, part, unhashed) is named by sys" in e[0], e  # through the accessor
    # a member missing from the ledger
    e = check(header.replace("int c_{3};", "int c_{3};\n    bool d_ = false;"), ledger, save)
    assert len(e) == 1 and "d_ is missing" in e[0], e
    # state_io writes a member the ledger marks REBUILT
    e = check(header, ledger, save.replace("a(b.arr_[0]);", "a(b.arr_[0], b.hints_);"))
    assert len(e) == 1 and "hints_" in e[0] and "REBUILT" in e[0], e
    # a SAVED state member that state_io does not write
    e = check(header, ledger, save.replace("a(b.a_, b.b_);", "a(b.a_);"))
    assert len(e) == 1 and "SAVED(b_, state)" in e[0], e
    # a SAVED part member write_part does not name, a stale entry, a duplicate
    e = check(header, ledger + "    SAVED(gone_, state, \"\")\n    DERIVED(a_, \"x\")\n",
              save.replace("sys_.get()", "nullptr"))
    assert any("SAVED(sys_, part)" in x for x in e) and any("gone_ is not" in x for x in e) and \
        any("a_ is listed twice" in x for x in e), e
    # declaration forms (review of ref2 t01): every member found, nothing else
    edge = """
class TacticalBattle {
    decltype(x) d_;
    alignas(16) float b_[4];
    std::move_only_function<void()> cb_;
    std::unique_ptr<F, decltype(&free)> p_;
    int x_=f(3);
    int (*fp_)(int) = nullptr;
    struct lua_State* L_;
    class X* q_;
    struct { int a; } in_;
    enum M { A, B } m_ = A;
    struct Fwd;
    struct Def { int z_; };
    static int shared_;
    int n_ = 1'000;
    void f(int a);
    int g() const { return 1; }
    bool eq_ = (1 == 2), le_ = 1 <= 2;
    TacticalBattle& operator=(const TacticalBattle&) = delete;
    ~TacticalBattle();
    void h(int* a) const;
};
"""
    got = data_members(edge)
    want = ["d_", "b_", "cb_", "p_", "x_", "fp_", "L_", "q_", "in_", "m_", "n_", "eq_", "le_"]
    assert got == want, got
    print("check_battle_ledger selftest: ok")
    return 0


def main(argv):
    if "--selftest" in argv:
        return selftest()
    only = argv[argv.index("--only") + 1] if "--only" in argv else None
    if "--list" in argv:
        k = argv.index("--list")
        only = argv[k + 1] if k + 1 < len(argv) and not argv[k + 1].startswith("--") else only
    status = 0
    total = 0
    stripped_cache = {}
    if only in (None, "TacticalBattle"):
        for p in (HEADER, LEDGER, SAVE):
            if not os.path.isfile(p):
                print(f"battle ledger: {os.path.relpath(p, ROOT)} is missing")
                return 2
        header = class_header(HEADER)
        ledger = repo_cache.read_text(LEDGER, encoding="utf-8", errors="strict")
        save = repo_cache.read_text(SAVE, encoding="utf-8", errors="strict")
        if "--list" in argv:
            kinds = {n: (k, h) for k, n, h in ledger_entries(ledger)}
            for n in battle_fields(header) or []:
                k, h = kinds.get(n, ("?", ""))
                print(f"TacticalBattle {k:8} {h:6} {n}")
        else:
            errors = check(header, ledger, save, hash_sources=battle_hash_sources(stripped_cache=stripped_cache))
            for e in errors:
                print(f"battle ledger: {e}")
            total += len(errors)
    for entry in TABLE:
        if only not in (None, entry.cls, entry.label, entry.owner):
            continue
        if "--list" in argv:
            members, use, _ = generic_usage(entry, read_text(entry.header), source_texts(entry, stripped_cache))
            kinds = {n: (k, h) for k, n, h in generic_entries(read_text(entry.ledger))}                 if os.path.isfile(os.path.join(ROOT, entry.ledger)) else {}
            for n in members or []:
                k, h = kinds.get(n, ("?", ""))
                flags = "".join(c if use[key].get(n) else "-" for key, c in (("save", "S"), ("read", "R"), ("hash", "H")))
                print(f"{entry.label} {k:8} {h:9} {flags} {n}")
            continue
        errors, code = run_entry(entry, stripped_cache=stripped_cache)
        if code:
            print(f"save ledger: {errors[0]}")
            status = 2
            continue
        for e in errors:
            print(f"save ledger: {e}")
        total += len(errors)
    for rec in RECORDS:
        if "--list" in argv or only not in (None, rec.name, rec.owner):
            continue
        errors, code = run_record(rec, stripped_cache=stripped_cache)
        if code:
            print(f"save ledger: {errors[0]}")
            status = 2
            continue
        for e in errors:
            print(f"save ledger: {e}")
        total += len(errors)
    if total:
        print(f"save ledger: {total} problem(s); the rules are in tools/lint/check_battle_ledger.py")
        return 1
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
