"""ums4 t03 mod-system lint (Stage 10, docs/MODS.md "One catalog and one resolver", "File resolution order", docs/MODS.md "One mod environment per process"): the
mod environment has one owner per question, so the transition shims stay gone.

    python tools/lint/check_mod_system.py [--root DIR] [--quiet]
    python tools/lint/check_mod_system.py --selftest

Rules:
  mod_dirs   No call of Vfs::mod_dirs() (`.mod_dirs()` / `->mod_dirs()`) outside engine/vfs. Code that asks which mods
             are mounted, or which mod serves a file, reads the layer table (vfs::Layer, Vfs::layers / layer_of) or
             ModEnvironment::mounted(); engine/vfs itself builds those from the search list.
  modinfo    No modinfo.json reader outside the mod catalog (engine/vfs/src/mod_registry.cpp: vfs::ModCatalog,
             describe_mod_folder): no string literal that is a modinfo.json file name or path ("modinfo.json",
             "<dir>/modinfo.json", "-modinfo.json") in engine/ or launcher/src code. Everyone else reads descriptors
             (the catalog, ModEnvironment::mounted()) or alamo_mod_check's JSON. A literal with a space in it (a message
             such as "named in modinfo.json") is text, not a file name.
  shim       None of the removed transition names comes back in engine/ code: list_installed_mods, resolve_stack,
             scan_installed_mods, ModRegistry, ResolvedStack (their replacements: the ModCatalog rows,
             vfs::resolve, scan_mod_catalog, ModCatalog, ModStack).
Scanned: engine/ (C++: .cpp .hpp .h .inl .cc) and launcher/src (.rs). Comments are ignored. Tests may write fixture
files, so test code is not scanned: engine/**/tests, engine/**/testdata, and in Rust every `#[cfg(test)]` item (the
attribute through the end of the item's braces, or its ';'). Exit 1 on a finding, else 0.
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import repo_cache  # noqa: E402

CPP_EXTS = {'.cpp', '.hpp', '.h', '.inl', '.cc'}
SKIP_DIRS = {'tests', 'testdata', 'third_party'}
MOD_DIRS_CALL = re.compile(r'(?:\.|->)\s*mod_dirs\s*\(\s*\)')
STRING = re.compile(r'"((?:\\.|[^"\\])*)"')
CHAR = re.compile(r"'(?:\\.|[^'\\])'")
RUST_QUOTE_CHAR = re.compile(r"b?'\"'")
MODINFO_NAME = re.compile(r'^[^\s"]*modinfo\.json$', re.IGNORECASE)
CATALOG = 'engine/vfs/src/mod_registry.cpp'
SHIM_NAMES = re.compile(r'\b(list_installed_mods|resolve_stack|scan_installed_mods|ModRegistry|ResolvedStack)\b')
_MODINFO_CI = re.compile(r'modinfo\.json', re.IGNORECASE)
_STRIP_RUST_RE = re.compile(
    r"b?'\"'|\"(?:\\[\s\S]|[^\"\\])*(?:\"|\Z)|//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)"
)
_STRIP_CPP_RE = re.compile(
    r'//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|"(?:\\[\s\S]|[^"\\])*(?:"|\Z)|\'(?:\\[\s\S]|[^\'\\\n])*(?:\'|(?=\n|\Z))'
)


def _strip_comment_repl(m):
    s = m.group(0)
    if s[0] == '/':
        return '\n' * s.count('\n') if len(s) >= 2 and s[1] == '*' else ''
    return s


def strip_comments(text, rust):
    """The text with // and /* */ comments blanked (string literals kept, raw strings left alone: none hold either)."""
    if rust:
        return _STRIP_RUST_RE.sub(_strip_comment_repl, text)
    if 'R"' not in text and "'" not in text:
        return _STRIP_CPP_RE.sub(_strip_comment_repl, text)
    out = []
    pos, n = 0, len(text)
    while True:
        m = _STRIP_CPP_RE.search(text, pos)
        if m is None:
            out.append(text[pos:])
            return ''.join(out)
        ms = m.start()
        c = text[ms]
        if c == '"' and ms > 0 and text[ms - 1] == 'R' and (ms == 1 or not (text[ms - 2].isalnum() or text[ms - 2] == '_')):
            out.append(text[pos:ms - 1])
            d = text.find('(', ms + 1)
            delim = text[ms + 1:d] if d >= 0 else ''
            j = text.find(')' + delim + '"', d + 1) if d >= 0 else -1
            j = n if j < 0 else j + len(delim) + 2
            out.append('"' + text[d + 1:j - len(delim) - 2].replace('"', '') + '"' if d >= 0 else text[ms - 1:j])
            pos = j
            continue
        if c == "'" and ms > 0 and text[ms - 1].isdigit():
            out.append(text[pos:ms + 1])
            pos = ms + 1
            continue
        out.append(text[pos:ms])
        s = m.group(0)
        if c == '/':
            if len(s) >= 2 and s[1] == '*':
                out.append('\n' * s.count('\n'))
        else:
            out.append(s)
        pos = m.end()


def _may_have_finding(text):
    if ('mod_dirs' in text or 'list_installed_mods' in text or 'resolve_stack' in text
            or 'scan_installed_mods' in text or 'ModRegistry' in text or 'ResolvedStack' in text):
        return True
    if '.json' in text or '.JSON' in text:
        return True
    if 'json' in text.lower():
        return _MODINFO_CI.search(text) is not None
    return False


def blank_test_items(code):
    """Rust code with every #[cfg(test)] item blanked (lines kept): from the attribute to the end of the item it is on
    (its braced body, or the ';' that ends it first). Strings are not counted as braces' contents: comments are gone
    already and the test items' strings hold no unbalanced braces in this crate."""
    out = code
    start = 0
    while True:
        k = out.find('#[cfg(test)]', start)
        if k < 0:
            return out
        brace, semi = out.find('{', k), out.find(';', k)
        if brace < 0 or (0 <= semi < brace):
            end = (semi + 1) if semi >= 0 else len(out)
        else:
            depth, end = 0, len(out)
            for i in range(brace, len(out)):
                if out[i] == '{':
                    depth += 1
                elif out[i] == '}':
                    depth -= 1
                    if depth == 0:
                        end = i + 1
                        break
        out = out[:k] + re.sub(r'[^\n]', ' ', out[k:end]) + out[end:]
        start = end


def scan_text(rel, text, rust):
    """Findings (rel, line, rule, text) of one file's code."""
    if not _may_have_finding(text):
        return []
    code = strip_comments(text, rust)
    if rust:
        code = blank_test_items(code)
    found = []
    vfs = rel.startswith('engine/vfs/')
    for no, line in enumerate(code.splitlines(), 1):
        if not rust and not vfs and MOD_DIRS_CALL.search(line):
            found.append((rel, no, 'mod_dirs', line.strip()))
        if not rust and SHIM_NAMES.search(STRING.sub('""', line)):
            found.append((rel, no, 'shim', line.strip()))
        if rel != CATALOG:
            # A char literal such as '"' would open a string (Rust: only that one; 'a is a lifetime there).
            line = RUST_QUOTE_CHAR.sub("''", line) if rust else CHAR.sub("''", line)
            for m in STRING.finditer(line):
                if MODINFO_NAME.match(m.group(1)):
                    found.append((rel, no, 'modinfo', line.strip()))
                    break
    return found


def files(root):
    for sub, exts, rust in (('engine', CPP_EXTS, False), ('launcher/src', {'.rs'}, True)):
        for p in sorted(repo_cache.walk_files(root, sub, SKIP_DIRS, exts, case_insensitive_ext=True)):
            yield p, rust


def scan(root):
    found = []
    for p, rust in files(root):
        rel = p.relative_to(root).as_posix()
        found += scan_text(rel, repo_cache.read_text(p, encoding='utf-8', errors='replace'), rust)
    return found


def selftest():
    cases = [
        # (path, rust, text, expected rules)
        ('engine/apps/game/src/a.cpp', False, 'auto d = v.mod_dirs();\n', ['mod_dirs']),
        ('engine/apps/game/src/a.cpp', False, 'if (p->mod_dirs ().empty()) {}\n', ['mod_dirs']),
        ('engine/apps/game/src/a.cpp', False, '// v.mod_dirs() in a comment\n/* p->mod_dirs() */\n', []),
        ('engine/apps/game/src/a.cpp', False, 'r.mod_dirs = x;  // a field, not the call\n', []),
        ('engine/vfs/src/mod_environment.cpp', False, 'for (auto& d : vfs.mod_dirs()) {}\n', []),
        ('engine/apps/game/src/a.cpp', False, 'std::ifstream in(fs::path(dir) / "modinfo.json");\n', ['modinfo']),
        ('engine/apps/game/src/a.cpp', False, 'read(dir + "\\\\ModInfo.json");\n', ['modinfo']),
        ('engine/apps/game/src/a.cpp', False, 'n.ends_with("-modinfo.json");\n', ['modinfo']),
        ('engine/apps/game/src/a.cpp', False, 'msg += ", named in modinfo.json";\n', []),
        ('engine/apps/game/src/a.cpp', False, "char q = '\"'; auto s = \"modinfo.json\";\n", ['modinfo']),
        ('engine/vfs/src/mod_registry.cpp', False, 'read(dir / "modinfo.json", base);\n', []),
        ('launcher/src/bisect.rs', True, 'let t = std::fs::read_to_string(p.join("modinfo.json"));\n', ['modinfo']),
        ('launcher/src/mods.rs', True, '/// Name from `modinfo.json`.\nfn f() {}\n#[cfg(test)]\nmod tests { write(&r.join("modinfo.json")); }\n', []),
        ('launcher/src/x.rs', True, 'let v = v.mod_dirs();\n', []),  # Rust has no Vfs
        ('launcher/src/x.rs', True, '#[cfg(test)]\nfn helper() { let a = { 1 }; }\nfn real(p: &Path) { read(p.join("modinfo.json")); }\n',
         ['modinfo']),  # a test item in the middle hides only itself
        ('launcher/src/x.rs', True, '#[cfg(test)]\nuse std::fs;\nfn real(p: &Path) { read(p.join("modinfo.json")); }\n', ['modinfo']),
        ('launcher/src/x.rs', True, "let q = '\"'; let p = dir.join(\"modinfo.json\"); // x\n", ['modinfo']),
        ('launcher/src/x.rs', True, "let q = b'\"'; // \"modinfo.json\" in a comment\n", []),
        ('engine/apps/game/src/a.cpp', False, 'auto p = dir / R"(modinfo.json)";\n', ['modinfo']),
        ('engine/apps/game/src/a.cpp', False, 'auto j = R"x({"a": "b"})x"; auto p = dir / "modinfo.json";\n', ['modinfo']),
        ('engine/apps/game/src/a.cpp', False, 'auto j = R"({"text": "see // here"})"; int x = 1;\n', []),
        ('engine/apps/game/src/a.cpp', False, 'auto rows = game::list_installed_mods(c);\n', ['shim']),
        ('engine/vfs/src/a.cpp', False, 'using ModRegistry = ModCatalog;\n', ['shim']),
        ('engine/apps/game/src/a.cpp', False, 'auto s = resolve_mod_stack(g, p, l);  // not resolve_stack\n', []),
    ]
    bad = 0
    for rel, rust, text, want in cases:
        got = [f[2] for f in scan_text(rel, text, rust)]
        if got != want:
            bad += 1
            print(f'selftest FAIL {rel}: {text!r} -> {got}, expected {want}')
    print(f'check_mod_system selftest: {len(cases) - bad} / {len(cases)} cases pass')
    return 1 if bad else 0


def main(argv):
    if '--selftest' in argv:
        return selftest()
    root = Path(__file__).resolve().parents[2]
    if '--root' in argv:
        root = Path(argv[argv.index('--root') + 1]).resolve()
    found = scan(root)
    for rel, no, rule, line in found:
        print(f'{rel}:{no}: {rule}: {line}')
    if found:
        print(f'check_mod_system: {len(found)} finding(s): Vfs::mod_dirs() outside engine/vfs, a modinfo.json reader '
              f'outside {CATALOG} or a removed shim name (docs/MODS.md "File resolution order")')
        return 1
    if '--quiet' not in argv:
        print('check_mod_system: 0 findings (no Vfs::mod_dirs() call outside engine/vfs, no modinfo.json reader outside '
              'the mod catalog, no removed shim name)')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
