"""The simulation lints' one scope (#801): the C++ files of tests/simulation_paths.txt, with each lint's deliberate
differences stated in that file, and the findings each lint is allowed to keep for now (sim_scope_baseline.txt).

    python -I tools/lint/sim_scope.py [--root DIR] --list LINT     print the files LINT scans
    python -I tools/lint/sim_scope.py --selftest

A lint's scope is every file under engine/ with a C++ extension (.cpp .hpp .h .inl .cc) outside tests, testdata, tools,
bench, benches, third_party and generated folders that tests/simulation_paths.txt matches (the matcher of
tools/landing_gate.py), plus the lint's own lines of that file:
    #lint <lint> <pattern> <reason>      also scan what <pattern> matches
    #lint <lint> !<pattern> <reason>     do not scan what <pattern> matches
The landing gate reads `#lint` lines as comments. Lints: LINTS below. A line naming another lint, or without a reason,
is an error.

The baseline (tools/lint/sim_scope_baseline.txt) holds the findings the wider scope surfaced when it was introduced,
as `<lint> <path> <count>`: a lint fails a file whose count is above its baseline (a new file: 0), and says when a file
is now below it. It only goes down; each line is an open question listed on #801, to be fixed by its own change.
Standard library only.
"""
from __future__ import annotations

import argparse
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import landing_gate  # noqa: E402  (the list's matcher)

LINTS = ('sim_math', 'limits', 'mod_names', 'tag_reads', 'frame_casts')
EXTS = {'.cpp', '.hpp', '.h', '.inl', '.cc'}
SKIP_DIRS = {'tests', 'testdata', 'tools', 'bench', 'benches', 'third_party', 'generated'}
ROOT = Path(__file__).resolve().parents[2]
BASELINE = Path(__file__).resolve().parent / 'sim_scope_baseline.txt'


class ScopeError(Exception):
    pass


def list_path(root: Path) -> Path:
    return Path(root) / 'tests' / 'simulation_paths.txt'


def lint_lines(text: str) -> list[tuple[str, str, str]]:
    """The (lint, pattern, reason) of every `#lint` line."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        if not s.startswith('#lint'):
            continue
        parts = s.split(None, 3)
        if len(parts) < 4 or parts[0] != '#lint':
            raise ScopeError(f'simulation_paths.txt:{n}: expected `#lint <lint> <pattern> <reason>`: {s}')
        if parts[1] not in LINTS:
            raise ScopeError(f'simulation_paths.txt:{n}: unknown lint {parts[1]!r} (one of {", ".join(LINTS)})')
        out.append((parts[1], parts[2], parts[3]))
    return out


def patterns(lint: str, root: Path = ROOT) -> list[str]:
    """The list's patterns plus the lint's own: additions before every removal, so a removal always wins."""
    if lint not in LINTS:
        raise ScopeError(f'unknown lint {lint!r}')
    path = list_path(root)
    base = landing_gate.load_simulation_patterns(str(path))
    own = [p for name, p, _ in lint_lines(path.read_text(encoding='utf-8')) if name == lint]
    return base + own


def files(lint: str, root: Path = ROOT) -> list[Path]:
    """The files `lint` scans, sorted."""
    root = Path(root)
    pats = patterns(lint, root)
    found = []
    for dirpath, dirnames, filenames in os.walk(root / 'engine'):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
        for name in sorted(filenames):
            p = Path(dirpath) / name
            if p.suffix in EXTS:
                found.append(p.relative_to(root).as_posix())
    return [root / f for f in sorted(landing_gate.simulation_paths(found, pats))]


def read_baseline(lint: str, path: Path = BASELINE) -> dict[str, int]:
    out = {}
    if path.is_file():
        for line in path.read_text(encoding='utf-8').splitlines():
            s = line.strip()
            if not s or s.startswith('#'):
                continue
            name, rel, n = s.split()
            if name not in LINTS:
                raise ScopeError(f'{path.name}: unknown lint {name!r}')
            if name == lint:
                out[rel] = int(n)
    return out


def over_baseline(lint: str, counts: dict[str, int], path: Path = BASELINE) -> tuple[list[str], list[str]]:
    """(files above their baseline, notes for files below it) for per-file finding counts."""
    base = read_baseline(lint, path)
    bad, lower = [], []
    for rel, n in sorted(counts.items()):
        if n > base.get(rel, 0):
            bad.append(rel)
        elif n < base.get(rel, 0):
            lower.append(f'{rel}: {n} < baseline {base[rel]}')
    lower += [f'{rel}: 0 < baseline {b}' for rel, b in sorted(base.items()) if rel not in counts and b]
    return bad, lower


class _Tests(unittest.TestCase):
    def _tree(self, d: Path, listed: str) -> None:
        for rel in ('engine/galactic/src/a.cpp', 'engine/galactic/tests/t.cpp', 'engine/terrain/src/b.cpp',
                    'engine/core/src/sim_rng.cpp', 'engine/core/src/log.cpp', 'engine/objects/src/o.cpp',
                    'engine/render/src/r.cpp', 'engine/galactic/src/notes.txt', 'engine/lua/tools/gen.cpp',
                    'engine/apps/game/testdata/x.cpp'):
            (d / rel).parent.mkdir(parents=True, exist_ok=True)
            (d / rel).write_text('', encoding='utf-8')
        (d / 'tests').mkdir(exist_ok=True)
        (d / 'tests' / 'simulation_paths.txt').write_text(listed, encoding='utf-8')

    LIST = ('engine/galactic/\nengine/terrain/\nengine/objects/\nengine/lua/\nengine/apps/game/\n'
            'engine/core/src/sim_*.cpp\n!*/tests/*\n!*/tools/*\n'
            '#lint sim_math engine/core/ the whole of core\n'
            '#lint tag_reads !engine/objects/ objects owns the strings\n')

    def rel(self, d, lint):
        return [p.relative_to(d).as_posix() for p in files(lint, d)]

    def test_scope_is_the_list_plus_the_lints_own_lines(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            self._tree(d, self.LIST)
            common = ['engine/core/src/sim_rng.cpp', 'engine/galactic/src/a.cpp', 'engine/objects/src/o.cpp',
                      'engine/terrain/src/b.cpp']
            self.assertEqual(self.rel(d, 'limits'), common)
            self.assertEqual(self.rel(d, 'sim_math'), ['engine/core/src/log.cpp'] + common)
            self.assertEqual(self.rel(d, 'tag_reads'), [f for f in common if 'objects' not in f])

    def test_bad_lint_lines_are_errors(self):
        for line in ('#lint nosuch engine/x/ reason\n', '#lint sim_math engine/x/\n'):
            with tempfile.TemporaryDirectory() as t:
                d = Path(t)
                self._tree(d, 'engine/galactic/\n' + line)
                with self.assertRaises(ScopeError):
                    files('sim_math', d)

    def test_landing_gate_reads_lint_lines_as_comments(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            self._tree(d, self.LIST)
            pats = landing_gate.load_simulation_patterns(str(list_path(d)))
            self.assertFalse(any(p.startswith('#') for p in pats))
            self.assertFalse(landing_gate.simulation_paths(['engine/core/src/log.cpp'], pats))

    def test_baseline_only_goes_down(self):
        with tempfile.TemporaryDirectory() as t:
            b = Path(t) / 'baseline.txt'
            b.write_text('# x\nsim_math engine/a.cpp 2\nlimits engine/a.cpp 9\nsim_math engine/gone.cpp 1\n', encoding='utf-8')
            bad, lower = over_baseline('sim_math', {'engine/a.cpp': 2, 'engine/new.cpp': 1}, b)
            self.assertEqual(bad, ['engine/new.cpp'])
            self.assertEqual(lower, ['engine/gone.cpp: 0 < baseline 1'])
            bad, lower = over_baseline('sim_math', {'engine/a.cpp': 3}, b)
            self.assertEqual(bad, ['engine/a.cpp'])

    def test_checked_in_list_and_baseline_parse(self):
        for lint in LINTS:
            self.assertTrue(files(lint), lint)
            read_baseline(lint)


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--root', default=str(ROOT))
    ap.add_argument('--list', choices=LINTS)
    ap.add_argument('--selftest', action='store_true')
    a = ap.parse_args(argv)
    if a.selftest:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
        return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1
    if not a.list:
        ap.error('--list LINT or --selftest')
    for p in files(a.list, Path(a.root)):
        print(p.relative_to(a.root).as_posix())
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
