"""Doc-reference lint: every cited Markdown document exists in this repository or is a listed legacy document.

    python tools/lint/check_doc_refs.py [--root DIR] [--exclude PATH]... [--quiet]
    python tools/lint/check_doc_refs.py --selftest

Scans every tracked text file under --root, and every untracked, not ignored one inside a folder that holds tracked
files (git ls-files; a plain walk when DIR is not a git work tree), except generated and third-party trees (SKIP_DIRS) and the files in SKIP_FILES. A file or folder
named by --exclude (repeatable, a path relative to the root) is not scanned either. For each citation of a Markdown
document (docs/LEGACY_DOCS.md, "Reference convention"):

  legacy <path>       <path> must be listed in docs/LEGACY_DOCS.md (a permalink into the old checkout).
  docs/<...>.md       and any other path whose first folder is a top-level folder of the repo: the file must exist.
                      A listed legacy document cited without the `legacy` prefix is reported with the fix.
  NAME.md             a bare upper-case name: fine when some document of the repo has that name; reported when only
                      a legacy document has it (cite `legacy <full path>`); other names are not checked.
  docs/MODS.md "H"    for the authoritative documents (AUTHORITATIVE), a quoted heading right after the path must be
                      one of the document's headings, and a numbered section (`§5.1`, `section 3`, `5.1`) is reported:
                      their headings are not numbered, so a number is an old-document citation.
                      Two more shapes are checked the same way (headings only, not numbers):
                        wrapped   the path ends its line (after it only a closing backtick, a comma or spaces) and the
                                  next line, after its indentation and one comment prefix (`#`, `//`, `*`, `--`, `;`,
                                  `>`), starts with the quoted heading(s);
                        before    `"Heading" in docs/MODS.md` (also with the path in backticks): one quoted heading,
                                  the word `in`, then the path, on one line.
  docs/DECISIONS.md   the index of docs/decisions/*.md: a heading of any of those files counts as one of its own. Every
                      `## ` section there needs its line in the index, `- [Title](decisions/<topic>.md#<anchor>)`, and
                      every such line its section. A title is used once across the files.

A line that carries the marker `doc-ref-ok` is not checked (for literal fixtures that look like citations).
Exit 1 on any finding, 0 otherwise.
"""
import os
import re
import subprocess
import sys
import tempfile

BS = chr(92)
LEGACY_INDEX = 'docs/LEGACY_DOCS.md'
DECISIONS = 'docs/DECISIONS.md'
AUTHORITATIVE = ('docs/MODS.md', 'docs/SIMULATION.md', DECISIONS, 'docs/DEVELOPMENT.md', 'docs/CI.md')
DECISION_FILE = re.compile(r'docs/(decisions/[^/]+\.md)')
DECISION_LINE = re.compile(r'- \[.+\]\(decisions/.*\)')
# workflow/skills/upstream is third-party text copied verbatim; .claude/skills and .agents/skills are generated from it
# (tools/skills.py). Their "legacy CONTEXT.md" is upstream's wording, not this repo's legacy convention; the project's
# own additions live in workflow/skills/manifest.json, which is scanned.
SKIP_DIRS = ('build/', 'launcher/target/', 'toolchain/', 'extracted/', 'logs/', '.git/',
             'workflow/skills/upstream/', '.claude/skills/', '.agents/skills/')
# Files whose .md names are literal test data, not citations.
SKIP_FILES = {
    'tools/lint/fixture_mod_names/galactic/src/bad.cpp',  # fixture of check_mod_names.py (a made-up docs/re page)
    'tools/lint/check_doc_refs.py',  # this lint: its doc string and self-test name made-up documents
}
TEXT_EXT = {'.cpp', '.hpp', '.h', '.inl', '.cc', '.c', '.hlsl', '.hlsli', '.glsl', '.rs', '.py', '.cmake', '.txt', '.md',
            '.json', '.cmd', '.bat', '.ps1', '.sh', '.toml', '.yml', '.yaml', '.inc', '.fx', '.fxh', '.ini', '.cfg',
            '.xml', '.html', '.js', '.ts'}
MARKER = 'doc-ref-ok'

REF = re.compile(r'(?<![A-Za-z0-9_./' + BS + BS + r'-])((?:[A-Za-z0-9_.' + BS + BS + r'-]+[/' + BS + BS +
                 r'])*[A-Za-z0-9_-][A-Za-z0-9_.-]*\.md)(?![A-Za-z0-9_])')
BARE_CAPS = re.compile(r'[A-Z0-9][A-Z0-9_]*\.md')
LEGACY_ROW = re.compile(r'\]\(https://github\.com/[^/\s]+/[^/\s]+/blob/[0-9a-f]{40}/([^)\s]+\.md)\)')
QT = r'(?:' + BS + BS + r'"([^"' + BS + BS + r']{1,100})' + BS + BS + r'"|"([^"\n]{1,100})"|\'([^\'\n]{1,100})\')'
HEADINGS_AFTER = re.compile(r'`?,?[ \t]+' + QT + r'((?:,[ \t]+' + QT + r')*)')
HEADING_BEFORE = re.compile(QT + r'[ \t]+in[ \t]+`?$')
WRAP_TAIL = re.compile(r'`?,?[ \t]*$')
CONTINUATION = re.compile(r'[ \t]*(?:#+|//+|\*|--|;+|>)?[ \t]*')
NUMBERED_AFTER = re.compile(r'`?,?[ \t]+(?:§[ \t]?\d|sections?[ \t]+\d|\d+\.\d|\d+(?:[ \t]|,|\)|$))')


def list_files(root):
    """Tracked files, plus untracked (not ignored) files inside the folders that hold tracked files, so a new document
    or a new citation is checked before it is committed while unpacked third-party trees at the root are not."""
    def git(*args):
        return subprocess.check_output(['git', '-C', root, *args], text=True, stderr=subprocess.DEVNULL)
    try:
        if git('rev-parse', '--show-toplevel').strip().replace(BS, '/').rstrip('/').lower() == \
                os.path.abspath(root).replace(BS, '/').rstrip('/').lower():
            tracked = {f for f in git('ls-files', '--cached').split('\n') if f}
            dirs = {f.split('/', 1)[0] for f in tracked if '/' in f}
            others = {f for f in git('ls-files', '--others', '--exclude-standard', '--', *sorted(dirs)).split('\n')
                      if f} if dirs else set()
            return sorted(tracked | others)
    except (OSError, subprocess.CalledProcessError):
        pass
    files = []
    for d, dirs, names in os.walk(root):
        dirs[:] = [x for x in dirs if x != '.git']
        for n in names:
            files.append(os.path.relpath(os.path.join(d, n), root).replace(BS, '/'))
    return sorted(files)


def headings(path, level='#{1,6}'):
    out = set()
    try:
        with open(path, encoding='utf-8') as f:
            for line in f:
                m = re.match(level + r'\s+(.*?)\s*#*\s*$', line)
                if m:
                    out.add(m.group(1))
    except OSError:
        pass
    return out


def check_decisions(root, files):
    """The sections of docs/decisions/*.md as {path: titles}, and a finding for each difference from the index's lines."""
    sections = {f: headings(os.path.join(root, f), '##') for f in files if DECISION_FILE.fullmatch(f)}
    if not sections:
        return sections, []
    findings, want, owner = [], set(), {}
    for f, titles in sections.items():
        for title in sorted(titles):
            if title in owner:
                findings.append(f'{f}: "{title}" is also a section of {owner[title]}: a decision has one title')
                continue
            owner[title] = f
            anchor = re.sub(r'[^\w\- ]', '', title.lower()).replace(' ', '-')
            want.add(f'- [{title}]({DECISION_FILE.fullmatch(f).group(1)}#{anchor})')
    try:
        with open(os.path.join(root, DECISIONS), encoding='utf-8') as fh:
            have = {line.rstrip() for line in fh if DECISION_LINE.match(line)}
    except OSError:
        have = set()
    findings += [f'{DECISIONS}: add the missing line: {x}' for x in sorted(want - have)]
    findings += [f'{DECISIONS}: no such section: {x}' for x in sorted(have - want)]
    return sections, findings


def check(root, excludes=(), quiet=False):
    root = os.path.abspath(root)
    files = list_files(root)
    present = set(files) | {f for f in files if os.path.isfile(os.path.join(root, f))}
    top = {f.split('/', 1)[0] for f in files if '/' in f}
    md_names = {os.path.basename(f) for f in present if f.endswith('.md')}
    legacy = set()
    index = os.path.join(root, LEGACY_INDEX)
    if os.path.isfile(index):
        legacy = set(LEGACY_ROW.findall(open(index, encoding='utf-8').read()))
    legacy_by_name = {}
    for p in legacy:
        legacy_by_name.setdefault(os.path.basename(p), []).append(p)
    decisions, findings = check_decisions(root, files)
    heads = {d: headings(os.path.join(root, d)) for d in AUTHORITATIVE} | decisions
    heads[DECISIONS] = heads[DECISIONS].union(*decisions.values())
    excl = [e.replace(BS, '/').strip('/') for e in excludes]
    scanned = 0
    for f in files:
        if f.startswith(SKIP_DIRS) or f in SKIP_FILES or f == LEGACY_INDEX:
            continue
        if any(f == e or f.startswith(e + '/') for e in excl):
            continue
        if os.path.splitext(f)[1].lower() not in TEXT_EXT and os.path.basename(f) not in ('CMakeLists.txt',):
            continue
        try:
            with open(os.path.join(root, f), encoding='utf-8') as fh:
                text = fh.read()
        except (UnicodeDecodeError, OSError):
            continue
        scanned += 1
        lines = text.split('\n')
        for n, line in enumerate(lines, 1):
            if '.md' not in line or MARKER in line:
                continue
            for m in REF.finditer(line):
                raw = m.group(1)
                path = raw.replace(BS, '/')
                while path.startswith('./'):
                    path = path[2:]
                s, e = m.span(1)
                before = line[max(0, s - 8):s]
                where = f'{f}:{n}'
                if before.endswith('legacy ') or before.endswith('legacy `'):
                    if path not in legacy:
                        findings.append(f'{where}: legacy {path} is not listed in {LEGACY_INDEX}')
                    continue
                if '/' in path:
                    if path.startswith(SKIP_DIRS):
                        continue  # generated output (build/tag-ledger.md): exists only after a build, never in a checkout
                    if path.split('/', 1)[0] not in top:
                        continue  # a path outside this tree (third-party, build output, relative)
                    if path in present:
                        if path in heads:
                            findings += cited_headings(where, path, line, s, e, lines, n, heads[path])
                        continue
                    if path in legacy:
                        findings.append(f'{where}: {path} is a legacy document: cite it as `legacy {path}`')
                    else:
                        findings.append(f'{where}: {path} does not exist and is not listed in {LEGACY_INDEX}')
                    continue
                if not BARE_CAPS.fullmatch(path) or line[max(0, s - 1):s] == '<':
                    continue
                if path in md_names:
                    full = 'docs/' + path
                    if full in heads:
                        findings += cited_headings(where, full, line, s, e, lines, n, heads[full])
                    continue
                if path in legacy_by_name:
                    findings.append(f'{where}: bare {path}: cite `legacy {" or ".join(sorted(legacy_by_name[path]))}`')
    if not quiet:
        for x in findings:
            print(x)
        print(f'check_doc_refs: {len(findings)} finding(s) in {scanned} files ({len(legacy)} legacy documents listed)')
    return findings


def cited_headings(where, doc, line, s, e, lines, n, heads):
    """The heading checks for one citation of an authoritative document at line[s:e] (line n of lines, 1-based):
    headings after the path on the same line, else on the next line when the path ends its line (wrapped), plus a
    heading written before the path (`"H" in doc`)."""
    out = check_headings(where, doc, line[e:], heads)
    if WRAP_TAIL.fullmatch(line[e:]) and n < len(lines) and MARKER not in lines[n]:
        nxt = ' ' + lines[n][CONTINUATION.match(lines[n]).end():]
        w = HEADINGS_AFTER.match(nxt)
        # A quoted heading followed by `in` starts a heading-before citation of its own, not the wrapped tail.
        if w and not re.match(r'[ \t]+in[ \t]', nxt[w.end():]):
            out = check_headings(f'{where}-{n + 1}', doc, nxt, heads, numbers=False)
    b = HEADING_BEFORE.search(line[:s])
    if b:
        h = next(g for g in b.groups()[0:3] if g is not None)
        if h not in heads:
            out.append(f'{where}: {doc} has no heading "{h}"')
    return out


def check_headings(where, doc, after, heads, numbers=True):
    m = HEADINGS_AFTER.match(after)
    if m:
        cited = [next(g for g in m.groups()[0:3] if g is not None)]
        for q in re.finditer(QT, m.group(4) or ''):
            cited.append(next(g for g in q.groups() if g is not None))
        return [f'{where}: {doc} has no heading "{h}"' for h in cited if h not in heads]
    if numbers and NUMBERED_AFTER.match(after):
        return [f'{where}: {doc} is cited with a section number; its headings are not numbered (cite "Heading")']
    return []


def selftest():
    cases = {
        'docs/LEGACY_DOCS.md': '| [docs/re/OLD.md](https://github.com/o/r/blob/' + '0' * 40 + '/docs/re/OLD.md) |\n',
        'docs/MODS.md': '# Mods\n\n## File resolution order\n',
        'docs/re/HERE.md': '# Here\n',
        'docs/DECISIONS.md': ('# Decisions\n\n- [No CRT (sin/cos)](decisions/build.md#no-crt-sincos)\n'
                              '- [Gone](decisions/sim.md#gone)\n'),            # finding: no such section
        'docs/decisions/build.md': '# Build\n\n## No CRT (sin/cos)\n',
        'docs/decisions/sim.md': '# Sim\n\n## No CRT (sin/cos)\n\n## Unlisted\n',  # findings: title used twice, missing line
        'engine/decisions.cpp': ('// docs/DECISIONS.md "No CRT (sin/cos)", docs/decisions/sim.md "Unlisted"\n'
                                 '// docs/DECISIONS.md "Nowhere"\n'            # 2: in no decisions file
                                 '// docs/decisions/build.md "Unlisted"\n'),  # 3: another file's section
        'engine/ok.cpp': ('// legacy docs/re/OLD.md §3, docs/re/HERE.md, HERE.md, docs/MODS.md "File resolution order"\n'
                          '// `docs/MODS.md` "File resolution order", vendor/docs/license.md, build/x.md, <CATALOG.md>\n'
                          '// legacy `docs/re/OLD.md` 2.1; README.md; docs/MODS.md, then docs/re/OLD.md doc-ref-ok\n'
                          '// see (docs/MODS.md\n'
                          '//   "File resolution order") and `docs/MODS.md`,\n'
                          '// 3 more lines; "File resolution order" in `docs/MODS.md` then "x" and MODS.md\n'),
        'tools/ok.py': '# wrapped (docs/MODS.md\n# "File resolution order"), "File resolution order" in MODS.md\n',
        'engine/bad.cpp': ('// docs/re/OLD.md\n'                               # 1: legacy without prefix
                           '// OLD.md\n'                                       # 2: bare legacy name
                           '// legacy docs/re/GONE.md\n'                       # 3: legacy not listed
                           '// docs/NOPE.md\n'                                 # 4: missing
                           '// docs/MODS.md §3.2\n'                            # 5: numbered section
                           '// docs/MODS.md "No such heading"\n'               # 6: unknown heading
                           '// docs/MODS.md "File resolution order", "Nope"\n'  # 7: second heading unknown
                           '// wrapped (docs/MODS.md\n'                       # 8-9: wrapped, heading unknown
                           '//   "Not here")\n'
                           '// "Not here" in docs/MODS.md\n'                  # 10: heading before the path unknown
                           '// "Not here" in `MODS.md`\n'),                   # 11: same, bare name
        'README.md': 'x\n',
    }
    want = {'engine/bad.cpp:1', 'engine/bad.cpp:2', 'engine/bad.cpp:3', 'engine/bad.cpp:4', 'engine/bad.cpp:5',
            'engine/bad.cpp:6', 'engine/bad.cpp:7', 'engine/bad.cpp:8-9', 'engine/bad.cpp:10', 'engine/bad.cpp:11',
            'engine/decisions.cpp:2', 'engine/decisions.cpp:3',
            'docs/decisions/sim.md: "No CRT (sin/cos)" is also a section of docs/decisions/build.md',
            'docs/DECISIONS.md: no such section', 'docs/DECISIONS.md: add the missing line'}
    with tempfile.TemporaryDirectory() as d:
        for rel, text in cases.items():
            p = os.path.join(d, *rel.split('/'))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w', encoding='utf-8') as f:
                f.write(text)
        got = check(d, quiet=True)
    where = {':'.join(x.split(':', 2)[:2]) for x in got}
    ok = where == want and len(got) == len(want)
    if not ok:
        print('check_doc_refs selftest FAIL')
        for x in got:
            print('  got', x)
        print('  want', sorted(want))
        return 1
    print(f'check_doc_refs selftest: {len(want)} findings as expected, clean file clean')
    return 0


def main(argv):
    if '--selftest' in argv:
        return selftest()
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
    excludes, quiet = [], False
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == '--root' and i + 1 < len(argv):
            root = argv[i + 1]
            i += 1
        elif a == '--exclude' and i + 1 < len(argv):
            excludes.append(argv[i + 1])
            i += 1
        elif a == '--quiet':
            quiet = True
        else:
            print(__doc__)
            return 2
        i += 1
    return 1 if check(root, excludes, quiet) else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
