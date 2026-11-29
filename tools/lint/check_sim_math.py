"""Q1 lint: sim code does not call CRT transcendentals (their results can change with an MSVC runtime update or the
CPU; docs/DECISIONS.md "No C-runtime math in sim code"). Use alamo/core/dmath.hpp (alamo::dmath::sin, ...) instead.
sqrt, floor, ceil, trunc, round, fmod and fabs are exact and allowed.

    python -I tools/lint/check_sim_math.py [--root DIR]
    python -I tools/lint/check_sim_math.py --selftest

Scope: the sim_math scope of tools/lint/sim_scope.py (tests/simulation_paths.txt and its `#lint sim_math` lines).
Flags, after line comments are stripped: std::f( / ::f( / the C float and long variants (sinf, powl, ...) / an
unqualified f( after an operator, '(' ',' or 'return'. Qualified engine calls (dmath::sin) pass. Allowed: ALLOW below
(the implementation itself). A file may keep the findings tools/lint/sim_scope_baseline.txt gives it (`sim_math`
lines, #801); one more fails. Exit 1 on a new finding, 0 otherwise.
"""
from __future__ import annotations

import io
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sim_scope  # noqa: E402

ALLOW = {'engine/core/src/dmath.cpp'}
FN = (r'(?:sin|cos|tan|asin|acos|atan|atan2|sinh|cosh|tanh|asinh|acosh|atanh|exp|exp2|expm1|log|log2|log10|log1p|logb|'
      r'pow|hypot|cbrt|erf|erfc|tgamma|lgamma)')
HITS = [re.compile(p) for p in (
    r'std::' + FN + r'[fl]?[ \t]*\(',
    r'(?:^|[^A-Za-z0-9_:])::' + FN + r'[fl]?[ \t]*\(',
    r'(?:^|[^A-Za-z0-9_:.>])' + FN + r'[fl][ \t]*\(',
    r'(?:return[ \t]+|&&[ \t]*|\|\|[ \t]*|[-=(,+*/!?][ \t]*)' + FN + r'[ \t]*\(')]


def findings_in(text: str) -> list[tuple[int, str]]:
    """(line, matched text) of each line that calls a CRT transcendental (one per line, as the CMake lint had)."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        code = re.sub(r'//.*$', '', line)
        for h in HITS:
            m = h.search(code)
            if m:
                out.append((n, m.group(0).strip()))
                break
    return out


def run(root: Path, out=sys.stdout, baseline: Path = sim_scope.BASELINE) -> int:
    counts, lines = {}, []
    files = [p for p in sim_scope.files('sim_math', root) if p.relative_to(root).as_posix() not in ALLOW]
    for p in files:
        rel = p.relative_to(root).as_posix()
        found = findings_in(p.read_text(encoding='utf-8', errors='replace'))
        if found:
            counts[rel] = len(found)
            lines += [(rel, n, hit) for n, hit in found]
    bad, lower = sim_scope.over_baseline('sim_math', counts, baseline)
    for rel, n, hit in lines:
        if rel in bad:
            print(f'VIOLATION {rel}:{n}: {hit}  -> use alamo::dmath', file=out)
    for note in lower:
        print(f'check_sim_math: below the baseline, lower it in tools/lint/sim_scope_baseline.txt: {note}', file=out)
    kept = sum(n for rel, n in counts.items() if rel not in bad)
    if bad:
        print(f'check_sim_math: CRT transcendental calls in {len(bad)} sim file(s) above the baseline', file=out)
        return 1
    print(f'check_sim_math: OK ({len(files)} files; {kept} baselined call(s) in {len(counts)} file(s), #801)', file=out)
    return 0


class _Tests(unittest.TestCase):
    def test_flagged_and_clean_calls(self):
        for s in ('float a = std::atan2(y, x);', 'double b = ::sin(t);', 'float c = sinf(t);', 'x = powl(a, b);',
                  'return cos(t);', 'v = 1.0f + exp(t);', 'f(a, log(t));', 'if (!a || tan(b))'):
            self.assertEqual(len(findings_in(s)), 1, s)
        for s in ('float a = dmath::atan2(y, x);', 'float b = std::sqrt(t);', 'x = std::floor(t);',
                  '// std::sin(t)', 'v = cosine(t);', 'w = obj.sinf(t);', 'q = p->cosf(t);', 'float r = alamo::dmath::pow(a, b);'):
            self.assertEqual(findings_in(s), [], s)

    def _tree(self, d: Path, baseline: str) -> Path:
        for rel, text in {'engine/galactic/src/bad.cpp': 'float a = std::atan2(y, x);\nfloat b = std::sin(t);\n',
                          'engine/galactic/src/ok.cpp': 'float a = dmath::atan2(y, x);\n',
                          'engine/galactic/tests/t.cpp': 'float a = std::sin(t);\n',
                          'engine/core/src/dmath.cpp': 'double s = std::sin(t);\n',
                          'engine/render/src/r.cpp': 'float a = std::sin(t);\n'}.items():
            (d / rel).parent.mkdir(parents=True, exist_ok=True)
            (d / rel).write_text(text, encoding='utf-8')
        (d / 'tests').mkdir()
        (d / 'tests' / 'simulation_paths.txt').write_text('engine/galactic/\n!*/tests/*\n#lint sim_math engine/core/ core\n',
                                                          encoding='utf-8')
        b = d / 'baseline.txt'
        b.write_text(baseline, encoding='utf-8')
        return b

    def test_fixture_tree(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            b = self._tree(d, '')
            out = io.StringIO()
            self.assertEqual(run(d, out, b), 1)
            text = out.getvalue()
            self.assertIn('VIOLATION engine/galactic/src/bad.cpp:1: std::atan2(', text)
            self.assertIn('VIOLATION engine/galactic/src/bad.cpp:2: std::sin(', text)
            for skipped in ('ok.cpp', 't.cpp', 'dmath.cpp', 'r.cpp'):
                self.assertNotIn(skipped, text)
            b.write_text('sim_math engine/galactic/src/bad.cpp 2\n', encoding='utf-8')
            self.assertEqual(run(d, io.StringIO(), b), 0)
            b.write_text('sim_math engine/galactic/src/bad.cpp 1\n', encoding='utf-8')
            self.assertEqual(run(d, io.StringIO(), b), 1)


def main(argv: list[str]) -> int:
    if '--selftest' in argv:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
        return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1
    root = Path(argv[argv.index('--root') + 1]) if '--root' in argv else sim_scope.ROOT
    return run(root)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
