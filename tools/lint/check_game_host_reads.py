"""#811 & #1920 (09f) game host read lint:
1. (#811) The game host reads a battle's subsystems only through sim::BattleReadView.
2. (#1920 / 09f) Presentation code under engine/apps/game/app/ must not introduce new live simulation reads
   through session_->host(), indirect session/battle/galaxy helpers, or stored callbacks retaining live session state.
   Legacy sites are tracked per-site in tools/lint/host_reads_allowlist.txt so adding ANY new site is rejected even
   when another legacy site is removed in the same file, and removing sites shrinks the allowlist.

    python tools/lint/check_game_host_reads.py [--root DIR] [--update]
    python tools/lint/check_game_host_reads.py --selftest
"""
from collections import Counter
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import repo_cache

EXTS = (".cpp", ".hpp", ".h", ".inl")

ACCESSORS = ("combat", "movement", "abilities", "special_weapons", "hyperspace", "engines", "weather", "captures",
             "garrison", "production", "hangars", "contents", "damage_tracking", "service_graph", "tables", "fog_rw")
CALL = re.compile(r"(?:\.|->)\s*(" + "|".join(ACCESSORS) + r")\s*\(\s*\)")
COMMENT_OR_STRING = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"', re.S)
SCOPE = ("engine/apps/game/app", "engine/apps/game/src", "engine/apps/game/include")

# #1920 (09f): Presentation scope checked against the shrinking per-site allowlist.
# Owner-side capture & dedicated-owner benchmark drivers are explicitly excluded because they run on the simulation owner.
PRESENTATION_SCOPE = "engine/apps/game/app"
OWNER_ONLY_FILES = {
    "engine/apps/game/app/battle_capture.cpp",
    "engine/apps/game/app/battle_capture.hpp",
    "engine/apps/game/app/dedicated_replay.cpp",
    "engine/apps/game/app/dedicated_session.cpp",
}
ALLOWLIST_PATH = Path(__file__).with_name("host_reads_allowlist.txt")

# Direct host reads, indirect session/world helpers, and stored callbacks retaining live session/world state.
DIRECT_HOST_RE = re.compile(r"\bsession_\s*(?:->|\.\s*get\s*\(\s*\)\s*->)\s*host\s*\(\s*\)")
INDIRECT_HELPER_RE = re.compile(
    r"(?:\bsession_\s*(?:->|\.\s*get\s*\(\s*\)\s*->)\s*(?:battle|galaxy|battles|animation|presentation_events)\s*\(\s*\))"
    r"|(?:\btop_tactical\s*\(\s*\)\s*->\s*primary\s*\(\s*\))"
    r"|(?:\bmodes\s*\(\s*\)\s*\.\s*top(?:_tactical)?\s*\(\s*\))"
    r"|(?:\b(?:const\s+)?(?:sim::)?(?:SimHost|TacticalBattle|ObjectStore)\s*[&*]\s*\w+\s*=\s*[^;]*\bsession_)"
)
STORED_CALLBACK_RE = re.compile(
    r"(?:\bset_(?:fog_test|script_hidden|hidden_fn|pose_fn|callback|host_fn|battle_fn)\s*\([^;\n]*\[[^\]]*\]"
    r"|\b\w+_(?:cb|callback|fn)\s*=\s*\[[^\]]*\])"
    r"[^\n;]*(?:\bsession_|\bGameSession\b|\bTacticalBattle\b|\bSimHost\b|\bObjectStore\b|\bbattle\s*\(\s*\)|\bgalaxy\s*\(\s*\))"
)
FN_DEF_RE = re.compile(r"^(?!\s*(?:return|if|else|while|for|switch|case)\b)[^=;(]*\b((?:[A-Za-z_]\w*::)+[A-Za-z_~]\w*)\s*\(")


def strip(text):
    # keep the line count: a comment or string becomes spaces (its newlines kept)
    return COMMENT_OR_STRING.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def _findings_from_stripped(name, stripped):
    out = []
    for i, line in enumerate(stripped.splitlines(), 1):
        for m in CALL.finditer(line):
            out.append(f"{name}:{i}: a battle subsystem read ({m.group(1)}()); "
                       "add the query to sim::BattleReadView and read it there (#811)")
    return out


def findings(name, text):
    if not CALL.search(text):
        return []
    return _findings_from_stripped(name, strip(text))


def normalize_expr(line):
    # Normalize whitespace and strip variable-specific indentation for stable per-site keys.
    s = " ".join(line.strip().split())
    return s[:120]


def _presentation_sites_from_stripped(rel, stripped):
    out = []
    enclosing = "<file>"
    for i, line in enumerate(stripped.splitlines(), 1):
        fm = FN_DEF_RE.match(line)
        if fm and not line.rstrip().endswith(";"):
            enclosing = fm.group(1)
        if STORED_CALLBACK_RE.search(line):
            out.append((i, (rel, enclosing, "stored_callback", normalize_expr(line))))
        if DIRECT_HOST_RE.search(line):
            out.append((i, (rel, enclosing, "direct_host", normalize_expr(line))))
        if INDIRECT_HELPER_RE.search(line):
            out.append((i, (rel, enclosing, "indirect_helper", normalize_expr(line))))
    return out


def _may_have_presentation_site(text):
    return bool(DIRECT_HOST_RE.search(text) or INDIRECT_HELPER_RE.search(text) or STORED_CALLBACK_RE.search(text))


def presentation_sites(rel, text):
    """Return list of (line_no, site_key_tuple) for live-session reads in a presentation file.
    site_key_tuple = (rel, enclosing_fn, category, normalized_expr).
    """
    if rel in OWNER_ONLY_FILES or not rel.startswith(PRESENTATION_SCOPE + "/"):
        return []
    if not _may_have_presentation_site(text):
        return []
    return _presentation_sites_from_stripped(rel, strip(text))


def collect_presentation_sites(root):
    sites = []
    for path in sorted(repo_cache.walk_files(root, PRESENTATION_SCOPE, (), EXTS)):
        rel = path.relative_to(root).as_posix()
        sites.extend(presentation_sites(rel, repo_cache.read_text(path, encoding="utf-8", errors="replace")))
    return sites


def load_allowlist(path):
    counts = Counter()
    if not path.exists():
        return counts
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = raw.split("\t")
        if len(parts) != 5:
            raise ValueError(f"Malformed allowlist entry: {raw!r}")
        rel, fn, cat, expr, cnt = parts
        counts[(rel, fn, cat, expr)] = int(cnt)
    return counts


def write_allowlist(path, counts):
    lines = [
        "# #1920 (09f): Shrinking per-site allowlist of legacy presentation live-session reads.",
        "# Format: <file>\\t<enclosing_fn>\\t<category>\\t<normalized_expr>\\t<count>",
        "# Adding a new site fails even if another site in the same file is removed.",
    ]
    for (rel, fn, cat, expr), cnt in sorted(counts.items()):
        if cnt > 0:
            lines.append(f"{rel}\t{fn}\t{cat}\t{expr}\t{cnt}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def check_presentation_against_allowlist(sites, allowlist):
    """Compare measured sites against per-site allowlist.
    Returns (errors, stale_entries) where errors are new/increased sites and stale_entries are removed/shrunk sites.
    """
    measured = Counter(key for _, key in sites)
    first_line = {}
    for ln, key in sites:
        first_line.setdefault(key, ln)

    errors = []
    for key, cnt in sorted(measured.items()):
        allowed = allowlist.get(key, 0)
        if cnt > allowed:
            rel, fn, cat, expr = key
            ln = first_line[key]
            errors.append(
                f"{rel}:{ln}: new presentation live-session read [{cat}] in {fn} "
                f"(measured {cnt} > allowed {allowed}): {expr} (#1920)"
            )
    stale = []
    for key, allowed in sorted(allowlist.items()):
        cnt = measured.get(key, 0)
        if cnt < allowed:
            rel, fn, cat, expr = key
            stale.append(f"{rel}: shrunk allowlist site [{cat}] in {fn} ({cnt} < {allowed}): {expr}")
    return errors, stale


def check(root, allowlist_path=ALLOWLIST_PATH):
    bad = []
    check_pres = allowlist_path is not None and allowlist_path.exists()
    sites = []
    for scope in SCOPE:
        is_pres_scope = scope == PRESENTATION_SCOPE
        for path in sorted(repo_cache.walk_files(root, scope, (), EXTS)):
            rel = path.relative_to(root).as_posix()
            text = repo_cache.read_text(path, encoding="utf-8", errors="replace")
            want_findings = bool(CALL.search(text))
            want_pres = (
                check_pres
                and is_pres_scope
                and rel not in OWNER_ONLY_FILES
                and _may_have_presentation_site(text)
            )
            if want_findings or want_pres:
                stripped = strip(text)
                if want_findings:
                    bad.extend(_findings_from_stripped(rel, stripped))
                if want_pres:
                    sites.extend(_presentation_sites_from_stripped(rel, stripped))

    if check_pres:
        allowlist = load_allowlist(allowlist_path)
        pres_bad, stale = check_presentation_against_allowlist(sites, allowlist)
        bad.extend(pres_bad)
        bad.extend(f"{s} (run --update to shrink tools/lint/host_reads_allowlist.txt)" for s in stale)
    return bad


def selftest():
    fails = []
    # 1. Existing #811 subsystem accessor tests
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
    got = findings("good", good)
    if got:
        fails.append("good flagged: %r" % got)
    got = [f.split(":")[1] for f in findings("bad", bad)]
    if got != ["2", "3", "4", "5", "6", "6"]:
        fails.append("bad lines: %r" % got)

    # 2. #1920 positive fixture: published snapshot & copied HUD reads produce zero sites
    clean_pres = "\n".join([
        "void App::draw_clean() {",
        "    const auto pub = bview_.latest_publication();",
        "    const auto hud = published_hud_copy(*pub);",
        "    // session_->host().frame() inside comment is ignored",
        '    const char* msg = "session_->battle() in string literal";',
        "}",
    ])
    if presentation_sites("engine/apps/game/app/clean.cpp", clean_pres):
        fails.append("clean presentation fixture unexpectedly flagged")

    # 3. #1920 owner-only capture file is excluded from presentation lint
    owner_src = "void BattleCapture::run() { auto f = session_->host().frame(); }\n"
    for name in ("battle_capture.cpp", "dedicated_replay.cpp", "dedicated_session.cpp"):
        if presentation_sites("engine/apps/game/app/" + name, owner_src):
            fails.append(f"owner-only {name} should be excluded")
    if not presentation_sites("engine/apps/game/app/bench_threaded.cpp", owner_src):
        fails.append("the main-thread publication drains must not read a live session")

    # 4. #1920 negative fixture: removing one legacy site and adding a DIFFERENT site in the SAME file MUST FAIL
    legacy_v1 = "\n".join([
        "void App::draw_hud() {",
        "    auto f = session_->host().frame();",
        "}",
    ])
    sites_v1 = presentation_sites("engine/apps/game/app/app_hud.cpp", legacy_v1)
    allow_v1 = Counter(key for _, key in sites_v1)
    if sum(allow_v1.values()) != 1:
        fails.append("expected 1 legacy site in v1, got %r" % allow_v1)

    swapped_v2 = "\n".join([
        "void App::draw_hud() {",
        "    auto sel = session_->host().selection(0);",
        "}",
    ])
    sites_v2 = presentation_sites("engine/apps/game/app/app_hud.cpp", swapped_v2)
    errs_v2, stale_v2 = check_presentation_against_allowlist(sites_v2, allow_v1)
    if not errs_v2 or not stale_v2:
        fails.append("swap-in-same-file should report both new-site error and stale entry: %r / %r" % (errs_v2, stale_v2))

    # 5. #1920 negative fixture: indirect helper & alias
    indirect_src = "\n".join([
        "void App::pick_bad() {",
        "    const sim::TacticalBattle* b = session_->battle();",
        "    const auto& st = top_tactical()->primary();",
        "}",
    ])
    ind_sites = presentation_sites("engine/apps/game/app/app_pick.cpp", indirect_src)
    ind_cats = [k[2] for _, k in ind_sites]
    if ind_cats.count("indirect_helper") < 2:
        fails.append("expected indirect_helper detections, got %r" % ind_sites)

    # 6. #1920 negative fixture: stored callback retaining session_ / TacticalBattle
    cb_src = "\n".join([
        "void App::wire_bad() {",
        "    view_.set_fog_test([this](uint64_t id) { return session_->battle() != nullptr; });",
        "    hover_cb = [this]() { return session_->galaxy(); };",
        "}",
    ])
    cb_sites = presentation_sites("engine/apps/game/app/app_wire.cpp", cb_src)
    cb_cats = [k[2] for _, k in cb_sites]
    if cb_cats.count("stored_callback") != 2:
        fails.append("expected 2 stored_callback detections, got %r" % cb_sites)

    # 7. #1920 shrinking allowlist proof: removing legacy site strictly shrinks allowlist
    shrunk_v3 = "void App::draw_hud() { /* migrated to PublishedSnapshot */ }\n"
    sites_v3 = presentation_sites("engine/apps/game/app/app_hud.cpp", shrunk_v3)
    errs_v3, stale_v3 = check_presentation_against_allowlist(sites_v3, allow_v1)
    if errs_v3 or len(stale_v3) != 1:
        fails.append("shrunk fixture expected 0 errors and 1 stale entry: %r / %r" % (errs_v3, stale_v3))

    for f in fails:
        print("check_game_host_reads selftest: " + f)
    print("check_game_host_reads selftest: " + ("ok" if not fails else "FAILED"))
    return 0 if not fails else 1


def main(argv):
    if "--selftest" in argv:
        return selftest()
    root = Path(argv[argv.index("--root") + 1]) if "--root" in argv else Path(__file__).resolve().parents[2]
    allow_path = root / "tools" / "lint" / "host_reads_allowlist.txt"
    if "--update" in argv:
        sites = collect_presentation_sites(root)
        counts = Counter(key for _, key in sites)
        write_allowlist(allow_path, counts)
        print(f"updated {allow_path}: {sum(counts.values())} legacy presentation site(s) across {len(counts)} key(s)")
        return 0
    bad = check(root, allow_path)
    for b in bad:
        print(b)
    if bad:
        print(f"game host reads: {len(bad)} finding(s) (tools/lint/check_game_host_reads.py)")
        return 1
    print("game host reads: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))