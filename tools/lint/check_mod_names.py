"""modc t04 lint: no mod or faction name literals in engine/ sim code (docs/MODS.md "The agnostic-loading rule", legacy docs/status/modc-audit.md).

    python tools/lint/check_mod_names.py [--engine DIR] [--names FILE] [--quiet]
    python tools/lint/check_mod_names.py --selftest

Scans the mod_names scope of tools/lint/sim_scope.py: the sim code of tests/simulation_paths.txt plus its `#lint
mod_names` lines (the loaders, the game host, its presentation host and the UI; tests, testdata and tools folders are
never scanned) for string literals that contain a name of
tools/lint/mod_names.txt as a whole token, or that are a Steam workshop item id (9+ digits). Comments are not code and
are never flagged. A file may keep the violations tools/lint/sim_scope_baseline.txt gives it (`mod_names` lines,
#801). Exit 1 on any other violation or a malformed marker; 0 otherwise.

Allowed uses carry a marker in a comment (the reason is required; it cites the docs/re spec and address for a retail
name, or the roadmap task that replaces a kept port rule):
    [name-ok: reason]          on the line of the literal, or in the comment lines directly above the statement
                               (applies to the next line that has code)
    [name-ok-begin: reason]    ... [name-ok-end]   every literal between the two lines
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import repo_cache  # noqa: E402
import sim_scope  # noqa: E402  (the one scope list: tests/simulation_paths.txt)

SKIP_DIRS = {'tests', 'testdata', 'tools', 'bench', 'benches'}
EXTS = {'.cpp', '.hpp', '.h', '.inl', '.cc'}
WORKSHOP_ID = re.compile(r'^[1-9]\d{8,10}$')
MARK = re.compile(r'\[name-ok(-begin)?:\s*([^\]]*)\]')
MARK_END = re.compile(r'\[name-ok-end\]')
_TOKEN_RE = re.compile(
    r'//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|"(?:\\[\s\S]|[^"\\\n])*(?:"|(?=\n|\Z))|\'(?:\\[\s\S]|[^\'\\\n])*(?:\'|(?=\n|\Z))'
)
_NAMES_FILTER_CACHE = {}


def load_names(path):
    out = []
    for line in repo_cache.read_text(path, encoding='utf-8', errors='strict').splitlines():
        line = line.strip()
        if line and not line.startswith('#'):
            out.append(line.upper())
    return out


def _record_gap(gap, line, code_lines, line_has_code):
    if not gap:
        return line, line_has_code
    if '\n' not in gap:
        if not gap.isspace():
            code_lines.add(line)
            return line, True
        return line, line_has_code
    parts = gap.split('\n')
    for idx, part in enumerate(parts):
        if part and not part.isspace():
            code_lines.add(line + idx)
    new_line = line + len(parts) - 1
    last = parts[-1]
    return new_line, bool(last and not last.isspace())


def _is_raw_string_quote(text, ms):
    if ms <= 0 or text[ms - 1] != 'R':
        return False
    r_idx = ms - 1
    if r_idx == 0:
        return True
    prev = text[r_idx - 1]
    if not (prev.isalnum() or prev == '_'):
        return True
    if prev in 'uUL' and (r_idx == 1 or not (text[r_idx - 2].isalnum() or text[r_idx - 2] == '_')):
        return True
    if r_idx >= 2 and text[r_idx - 2:r_idx] == 'u8' and (r_idx == 2 or not (text[r_idx - 3].isalnum() or text[r_idx - 3] == '_')):
        return True
    return False


def tokenize(text, need_meta=True):
    """Literals as (line, content) and comments as (line, text, starts_line) where starts_line = no code before it on
    that line. Also the set of lines that hold code (anything outside comments and whitespace)."""
    literals, comments, code_lines = [], [], set()
    pos, line, line_has_code = 0, 1, False
    n = len(text)
    while True:
        m = _TOKEN_RE.search(text, pos)
        if m is None:
            if need_meta and pos < n:
                _record_gap(text[pos:], line, code_lines, line_has_code)
            return literals, comments, code_lines
        ms = m.start()
        if ms > pos:
            if need_meta:
                line, line_has_code = _record_gap(text[pos:ms], line, code_lines, line_has_code)
            else:
                line += text.count('\n', pos, ms)
        c = text[ms]
        if c == '/':
            s = m.group(0)
            if need_meta:
                comments.append((line, s, not line_has_code))
            if len(s) >= 2 and s[1] == '*':
                nl = s.count('\n')
                if nl:
                    line += nl
                    line_has_code = False
            pos = m.end()
        elif c == '"':
            if _is_raw_string_quote(text, ms):
                k = text.find('(', ms + 1)
                delim = text[ms + 1:k] if k >= 0 else ''
                if k >= 0 and len(delim) <= 16 and not any(ch in '()\\ \t\n' for ch in delim):
                    close = ')' + delim + '"'
                    end = text.find(close, k + 1)
                    j = n if end < 0 else end
                    if need_meta:
                        code_lines.add(line)
                        line_has_code = True
                    literals.append((line, text[k + 1:j]))
                    line += text.count('\n', ms, j)
                    pos = n if end < 0 else j + len(close)
                    continue
            s = m.group(0)
            if need_meta:
                code_lines.add(line)
                line_has_code = True
            content = s[1:-1] if len(s) >= 2 and s.endswith('"') else s[1:]
            literals.append((line, content))
            nl = s.count('\n')
            if nl:
                line += nl
            pos = m.end()
        else:  # "'"
            if ms > 0 and text[ms - 1].isdigit():
                if need_meta:
                    code_lines.add(line)
                    line_has_code = True
                pos = ms + 1
                continue
            s = m.group(0)
            if need_meta:
                code_lines.add(line)
                line_has_code = True
            nl = s.count('\n')
            if nl:
                line += nl
            pos = m.end()


def _names_filter(names):
    key = tuple(names)
    cached = _NAMES_FILTER_CACHE.get(key)
    if cached is not None:
        return cached
    whole = frozenset(n[1:] for n in names if n.startswith('='))
    tokens = [n for n in names if not n.startswith('=')]
    rx = re.compile('|'.join(re.escape(n) for n in tokens)) if tokens else None
    cached = (whole, rx)
    _NAMES_FILTER_CACHE[key] = cached
    return cached


def find_names(content, names):
    up = content.upper()
    whole, rx = _names_filter(names)
    stripped = up.strip()
    has_token = bool(rx and rx.search(up))
    has_whole = stripped in whole
    has_ws = bool(WORKSHOP_ID.match(content.strip()))
    if not has_token and not has_whole and not has_ws:
        return []
    hits = []
    if has_token or has_whole:
        for name in names:
            if name.startswith('='):  # whole literal only
                if stripped == name[1:]:
                    hits.append(name[1:])
                continue
            if not has_token:
                continue
            start = 0
            while True:
                k = up.find(name, start)
                if k < 0:
                    break
                before = up[k - 1] if k > 0 else ''
                after = up[k + len(name)] if k + len(name) < len(up) else ''
                if not before.isalnum() and not after.isalnum():
                    hits.append(name)
                    break
                start = k + 1
    if has_ws:
        hits.append('workshop id')
    return hits


def comment_blocks(comments):
    """Consecutive own-line comments form one block (a marker may wrap over several // lines); a comment after code
    is a block of its own. Yields (first line, last line, joined text, starts_line)."""
    blocks = []
    for line, body, starts_line in comments:
        text = re.sub(r'^\s*(//|/\*)', '', body)
        text = re.sub(r'\*/\s*$', '', text)
        last = line + body.count('\n')
        if blocks and starts_line and blocks[-1][3] and line == blocks[-1][1] + 1:
            first, _, joined, _ = blocks[-1]
            blocks[-1] = (first, last, joined + ' ' + text.strip(), True)
        else:
            blocks.append((line, last, text.strip(), starts_line))
    return blocks


def statement_lines(start, code_lines, src_lines):
    """The code lines of the statement that starts on code line `start`: up to the first line whose code ends with
    ';', '{' or '}' (so a marker above `if (x)` + `for (... "Name" ...) {` covers both lines)."""
    out = []
    for ln in sorted(l for l in code_lines if l >= start):
        out.append(ln)
        code = src_lines[ln - 1].split('//')[0].rstrip() if ln - 1 < len(src_lines) else ''
        if code.endswith((';', '{', '}')) or len(out) >= 8:
            break
    return out


def allowed_lines(comments, code_lines, last_line, src_lines=(), mark=MARK, mark_end=MARK_END, label='name-ok'):
    """Lines whose literals a marker allows, and marker errors. mark / mark_end / label: another lint's marker
    (check_ui_text.py's [port-text: ...])."""
    allowed, errors = set(), []
    region = None  # start line of an open region
    for line, end_line, body, starts_line in comment_blocks(comments):
        for m in mark.finditer(body):
            if not m.group(2).strip():
                errors.append((line, 'marker without a reason'))
            if m.group(1):  # begin
                if region is not None:
                    errors.append((line, f'{label}-begin inside the region opened on line {region}'))
                region = line
            else:
                allowed.update(range(line, end_line + 1))
                if starts_line:  # a comment block of its own: the next statement
                    nxt = next((ln for ln in sorted(code_lines) if ln > end_line), None)
                    if nxt is not None:
                        allowed.update(statement_lines(nxt, code_lines, src_lines))
        line = end_line
        if mark_end.search(body):
            if region is None:
                errors.append((line, f'{label}-end without {label}-begin'))
            else:
                allowed.update(range(region, line + 1))
                region = None
    if region is not None:
        errors.append((region, f'{label}-begin without {label}-end'))
        allowed.update(range(region, last_line + 1))
    return allowed, errors


def check_file(path, rel, names, out):
    text = repo_cache.read_text(path, encoding='utf-8', errors='replace')
    has_marker = '[name-ok' in text
    literals, comments, code_lines = tokenize(text, need_meta=has_marker)
    if has_marker:
        allowed, errors = allowed_lines(comments, code_lines, text.count('\n') + 1, text.split('\n'))
    else:
        allowed, errors = set(), []
    bad = 0
    ok = 0
    for line, msg in errors:
        out.append(f'MARKER {rel}:{line}: {msg}')
        bad += 1
    for line, content in literals:
        hits = find_names(content, names)
        if not hits:
            continue
        if line in allowed:
            ok += 1
            continue
        shown = content if len(content) <= 60 else content[:57] + '...'
        out.append(f'VIOLATION {rel}:{line}: "{shown}" ({", ".join(hits)}) -> data-driven, or a [name-ok: reason] marker')
        bad += 1
    return bad, ok


def scan(engine, names, scope=None):
    """scope None: the mod_names scope of sim_scope (engine is a repository's engine/); else the given module folders of
    engine (the fixture tree)."""
    if scope is None:
        files = sim_scope.files('mod_names', engine.parent)
        out, bad, ok = [], 0, 0
        for p in files:
            b, o = check_file(p, p.relative_to(engine).as_posix(), names, out)
            bad += b
            ok += o
        return files, out, bad, ok
    files = []
    for mod in scope:
        root = engine / mod
        if not root.is_dir():
            continue
        for p in sorted(root.rglob('*')):
            if p.suffix.lower() not in EXTS or not p.is_file():
                continue
            if SKIP_DIRS.intersection(part.lower() for part in p.relative_to(engine).parts[:-1]):
                continue
            files.append(p)
    files = sorted(set(files))
    out, bad, ok = [], 0, 0
    for p in files:
        b, o = check_file(p, p.relative_to(engine).as_posix(), names, out)
        bad += b
        ok += o
    return files, out, bad, ok


def run(engine, names_file, quiet=False):
    names = load_names(names_file)
    files, out, bad, ok = scan(Path(engine), names)

    def file_of(line):
        return 'engine/' + line.split()[1].rsplit(':', 1)[0]
    counts = {}
    for line in out:
        if line.startswith('VIOLATION '):
            counts[file_of(line)] = counts.get(file_of(line), 0) + 1
    over, lower = sim_scope.over_baseline('mod_names', counts)
    kept = 0
    for line in out:
        if line.startswith('VIOLATION ') and file_of(line) not in over:
            kept += 1
            continue
        print(line)
    bad -= kept
    for note in lower:
        print(f'check_mod_names: below the baseline, lower it in tools/lint/sim_scope_baseline.txt: {note}')
    if bad:
        print(f'check_mod_names: {bad} violation(s) in {len(files)} files (legacy docs/status/modc-audit.md)')
        return 1
    if not quiet:
        print(f'check_mod_names: OK ({len(files)} files, {ok} allowed by marker, {len(names)} names'
              + (f'; {kept} baselined, #801' if kept else '') + ')')
    return 0


def selftest(here):
    """The fixture engine/ under tools/lint/fixture_mod_names must give exactly the expected findings."""
    fails = []

    def expect(cond, what):
        if not cond:
            fails.append(what)

    names = load_names(here / 'mod_names.txt')
    # Unit checks of the tokenizer and the token rule.
    lits, comments, _ = tokenize('a = "x\\"Empire"; // "Rebel"\n/* "Hutts" */ b = R"d(Neutral\n)d"; c = 1\'000; d = \'"\';')
    expect([c for _, c in lits] == ['x\\"Empire', 'Neutral\n'], f'tokenizer literals {lits}')
    expect(len(comments) == 2, f'tokenizer comments {comments}')
    expect(find_names('Rebel_Infantry_Squad', names) == ['REBEL'], 'token at an underscore')
    expect(find_names('BasicRebel', names) == [] and find_names('TEXT_FACTION_REBELLION', names) == [], 'no partial tokens')
    expect(find_names('Is_Neutral', names) == [] and find_names(' neutral ', names) == ['NEUTRAL'], 'whole-literal names')
    expect(find_names('0123456789', names) == [], 'digits that are no workshop id')
    expect(find_names('1125571106', names) == ['workshop id'], 'workshop id')
    expect(find_names('Data\\XML\\FactionFiles.xml', names) == [], 'plain literal')
    # The fixture tree.
    files, out, bad, ok = scan(here / 'fixture_mod_names', names, scope=['galactic'])
    got = sorted(o.split(':')[0] + ':' + o.split(':')[1] for o in out)
    want = sorted(['VIOLATION galactic/src/bad.cpp:4', 'VIOLATION galactic/src/bad.cpp:5', 'VIOLATION galactic/src/bad.cpp:7',
                   'VIOLATION galactic/src/bad.cpp:9', 'VIOLATION galactic/src/bad.cpp:12', 'MARKER galactic/src/bad.cpp:14',
                   'MARKER galactic/src/bad.cpp:16', 'VIOLATION galactic/src/bad.cpp:17'])
    expect(got == want, 'fixture findings:\n  got  ' + '\n       '.join(got) + '\n  want ' + '\n       '.join(want))
    expect(ok == 8, f'fixture: {ok} literals allowed by marker, want 8')
    expect(len(files) == 2, f'fixture: {len(files)} files scanned, want 2 (tests/ is skipped)')
    for f in fails:
        print('SELFTEST FAIL', f)
    if fails:
        return 1
    print(f'check_mod_names selftest: OK ({len(out)} expected findings, {ok} allowed)')
    return 0


def main(argv):
    here = Path(__file__).resolve().parent
    engine = here.parent.parent / 'engine'
    names = here / 'mod_names.txt'
    quiet = False
    args = list(argv)
    if '--selftest' in args:
        return selftest(here)
    while args:
        a = args.pop(0)
        if a == '--engine' and args:
            engine = Path(args.pop(0))
        elif a == '--names' and args:
            names = Path(args.pop(0))
        elif a == '--quiet':
            quiet = True
        else:
            print(__doc__)
            return 2
    return run(engine, names, quiet)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
