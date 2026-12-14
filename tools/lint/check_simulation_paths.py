"""Simulation-paths coverage (#796): every engine source file that feeds the per-tick CRC or applies a command to sim
state is simulation code by tests/simulation_paths.txt, so a pull request that changes it must declare its behaviour
(tools/landing_gate.py; docs/SIMULATION.md "Declared behaviour changes").

    python -I tools/lint/check_simulation_paths.py [--root DIR] [--list]
    python -I tools/lint/check_simulation_paths.py --selftest

A file counts when, outside comments and string literals, it
  - registers a CrcRegistry system: an `.add(` call whose arguments take a `StateHasher&`, an `.add_parity(` call, or a
    `register_*crc*(` / `register_*crcs(` function definition or member call (`.` / `->`) that hands a registry on;
  - installs a SimHost command hook: `set_order_hook(`, `set_port_event_hook(`, `set_tactical_command_hook(` or
    `set_galactic_command_hook(` member call (the hook runs at the command phase and its answers are recorded).
Files under tests/, testdata/, bench/ and tools/ folders are never scanned (the list excludes them too). A file that
counts and is not matched by the list fails, named with its folder: list the folder (or the file) in
tests/simulation_paths.txt. The functions a hook calls (battle order routing, the session's apply functions) cannot be
found this way; the list names them by hand.

The camera never reaches the simulation (#1180): a file the list matches may not include alamo/ui/camera.hpp or name a
camera controller, tuning or mode type outside comments and string literals (TacticalCameraController,
GalacticCameraController, CameraTuning, TacticalCameraMode, TacticalCameraConstants), so a camera-only change (Tactical
360 or Current Controls) can never enter the per-tick CRC. Exit 1 on a finding, 0 otherwise. --list prints every file
that counts. Standard library only.
"""
from __future__ import annotations

import argparse
import io
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import landing_gate  # noqa: E402  (tools/landing_gate.py: the list's matcher, shared with the landing gate)

SKIP_DIRS = {'tests', 'testdata', 'tools', 'bench', 'benches', 'third_party', 'generated'}
EXTS = {'.cpp', '.hpp', '.h', '.inl', '.cc'}

_COMMENT_OR_STRING = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'', re.S)
_ADD_HASHER = re.compile(r'\.add\s*\((?:[^;{}]|\{[^{}]*\})*?\bStateHasher\s*&', re.S)
_ADD_PARITY = re.compile(r'\.add_parity\s*\(')
_REGISTER = re.compile(r'(?:::|\.|->)\s*register_\w*crcs?\s*\(')
_HOOK = re.compile(r'(?:\.|->)\s*set_(?:order|port_event|tactical_command|galactic_command)_hook\s*\(')
_CAMERA_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]alamo/ui/camera\.hpp[>"]', re.M)
_CAMERA_TYPE = re.compile(r'\b(?:TacticalCameraController|GalacticCameraController|CameraTuning|TacticalCameraMode|'
                          r'TacticalCameraConstants)\b')


def strip_comments_and_strings(text: str) -> str:
    """Comments removed, string and char literals emptied (newlines kept, so offsets stay on their lines)."""
    def blank(m: re.Match) -> str:
        s = m.group(0)
        if s.startswith('"'):
            return '""'
        if s.startswith("'"):
            return "''"
        return '\n' * s.count('\n')
    return _COMMENT_OR_STRING.sub(blank, text)


def reasons(text: str) -> list[str]:
    """Why a source file feeds the CRC or applies commands (empty: it does neither)."""
    code = strip_comments_and_strings(text)
    out = []
    if _ADD_HASHER.search(code) or _ADD_PARITY.search(code) or _REGISTER.search(code):
        out.append('registers a CrcRegistry system')
    if _HOOK.search(code):
        out.append('installs a SimHost command hook')
    return out


def camera_reads(text: str) -> bool:
    """Whether a source file includes the camera header or names a camera type (comments and strings aside)."""
    def drop_comment(m: re.Match) -> str:
        s = m.group(0)
        return s if s.startswith(('"', "'")) else '\n' * s.count('\n')
    no_comments = _COMMENT_OR_STRING.sub(drop_comment, text)
    return bool(_CAMERA_INCLUDE.search(no_comments) or _CAMERA_TYPE.search(strip_comments_and_strings(text)))


def engine_sources(root: Path) -> list[str]:
    """Every repository-relative engine source file the scans read (SKIP_DIRS folders left out)."""
    out = []
    for dirpath, dirnames, filenames in os.walk(root / 'engine'):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
        for name in sorted(filenames):
            p = Path(dirpath) / name
            if p.suffix in EXTS:
                out.append(p.relative_to(root).as_posix())
    return out


def camera_readers(root: Path, patterns: list[str]) -> list[str]:
    """Simulation files (by the list) that include the camera header or name a camera type."""
    sim = landing_gate.simulation_paths(engine_sources(root), patterns)
    return [f for f in sim if camera_reads((root / f).read_text(encoding='utf-8-sig', errors='replace'))]


def scan(root: Path) -> dict[str, list[str]]:
    """Repository-relative path -> reasons, for every engine source file that counts."""
    found = {}
    engine = root / 'engine'
    for dirpath, dirnames, filenames in os.walk(engine):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
        for name in sorted(filenames):
            p = Path(dirpath) / name
            if p.suffix not in EXTS:
                continue
            why = reasons(p.read_text(encoding='utf-8-sig', errors='replace'))
            if why:
                found[p.relative_to(root).as_posix()] = why
    return found


def uncovered(found: dict[str, list[str]], patterns: list[str]) -> list[str]:
    covered = set(landing_gate.simulation_paths(list(found), patterns))
    return [f for f in found if f not in covered]


def run(root: Path, list_paths: bool = False, out=sys.stdout) -> int:
    found = scan(root)
    patterns = landing_gate.load_simulation_patterns(str(root / 'tests' / 'simulation_paths.txt'))
    if list_paths:
        for f, why in found.items():
            print(f'{f}: {", ".join(why)}', file=out)
    missing = uncovered(found, patterns)
    cams = camera_readers(root, patterns)
    for f in cams:
        print(f'{f}: simulation code reads the camera (alamo/ui/camera.hpp or a camera type): camera state must never '
              'enter the per-tick CRC (#1180)', file=out)
    for f in missing:
        print(f'{f}: {", ".join(found[f])}, but tests/simulation_paths.txt does not list it or its folder '
              f'{f.rsplit("/", 1)[0]}/', file=out)
    if missing:
        print(f'{len(missing)} file(s) feed the per-tick CRC or apply commands outside the simulation paths: add each '
              'folder (or file) to tests/simulation_paths.txt', file=out)
        return 1
    if cams:
        return 1
    print(f'simulation paths: {len(found)} CRC / command files, all listed; no simulation file reads the camera',
          file=out)
    return 0


class _Tests(unittest.TestCase):
    def test_registrations_and_hooks_count(self):
        self.assertEqual(reasons('void A::register_crc(CrcRegistry& r) const { r.add(n, [this](StateHasher& h) { hash(h); }); }'),
                         ['registers a CrcRegistry system'])
        self.assertEqual(reasons('reg.add("anim",\n  [this, &host](alamo::StateHasher& h) { hash(host, h); });'),
                         ['registers a CrcRegistry system'])
        self.assertTrue(reasons('registry_.add_parity("rng.parity", [this] { return 1u; });'))
        self.assertTrue(reasons('    galactic_ai_->register_crc(host_->crc_registry());'))
        self.assertTrue(reasons('    world.register_crc(host.crc_registry());'))
        self.assertTrue(reasons('void B::register_crcs(CrcRegistry& reg) const {}'))
        self.assertEqual(reasons('host_->set_port_event_hook([this](sim::SimHost&, uint8_t p, const Ev& e) { return f(p, e); });'),
                         ['installs a SimHost command hook'])
        self.assertTrue(reasons('host.set_order_hook(nullptr);'))
        self.assertEqual(reasons('void set_order_hook(OrderHook hook) { order_hook_ = std::move(hook); }'), [])

    def test_readers_comments_and_strings_do_not_count(self):
        for text in ('const CrcRegistry& reg = *a.crc_registry();',
                     'm.planets.add("P" + std::to_string(i));',
                     '// reg.add("economy", [&](alamo::StateHasher& h) { h.u32(n); });',
                     '/* x.register_crc(reg); */',
                     'const char* s = "host.set_order_hook(";',
                     'class CrcRegistry;',
                     'void register_crc(CrcRegistry& registry, const std::string& name = "anim") const;',
                     'StateHasher h; h.u32(seed); sum.add(parity_object_crc(p));'):
            self.assertEqual(reasons(text), [], text)

    def test_camera_reads(self):
        self.assertTrue(camera_reads('#include "alamo/ui/camera.hpp"\n'))
        self.assertTrue(camera_reads('  # include <alamo/ui/camera.hpp>\n'))
        self.assertTrue(camera_reads('float f(const ui::TacticalCameraController& c);'))
        self.assertTrue(camera_reads('if (mode == ui::TacticalCameraMode::Tactical360) x = 1;'))
        for text in ('// TacticalCameraController is presentation only\n',
                     '/* #include "alamo/ui/camera.hpp" */\n',
                     'const char* s = "CameraTuning";\n',
                     '#include "alamo/ui/orders.hpp"\n',
                     'struct BattleCameraTuningX {};\n'):
            self.assertFalse(camera_reads(text), text)

    def test_camera_in_simulation_code_fails(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            self._tree(d, 'engine/galactic/\nengine/anim/\nengine/apps/game/src/game_session.cpp\n!*/tests/*\n')
            (d / 'engine/galactic/src/camera_peek.cpp').write_text('#include "alamo/ui/camera.hpp"\n', encoding='utf-8')
            (d / 'engine/ui/src').mkdir(parents=True)
            (d / 'engine/ui/src/camera.cpp').write_text('#include "alamo/ui/camera.hpp"\n', encoding='utf-8')
            out = io.StringIO()
            self.assertEqual(run(d, out=out), 1)
            self.assertIn('engine/galactic/src/camera_peek.cpp: simulation code reads the camera', out.getvalue())
            self.assertNotIn('engine/ui/src/camera.cpp', out.getvalue())

    def _tree(self, d: Path, listed: str) -> None:
        files = {
            'engine/galactic/src/campaign_crc.cpp': 'void G::register_crc(CrcRegistry& r) const { r.add(p, [this](StateHasher& h) {}); }',
            'engine/anim/src/anim_state.cpp': 'void A::register_crc(CrcRegistry& r) const { r.add(n, [this](StateHasher& h) {}); }',
            'engine/anim/tests/test_anim.cpp': 'w.register_crc(reg);',
            'engine/apps/game/src/game_session.cpp': 'host_->set_port_event_hook([this](auto&, auto p, auto& e) { return R(); });',
            'engine/render/src/sim_snapshot.cpp': 'StateHasher h; h.u32(1);',
        }
        for rel, text in files.items():
            (d / rel).parent.mkdir(parents=True, exist_ok=True)
            (d / rel).write_text(text, encoding='utf-8')
        (d / 'tests').mkdir(exist_ok=True)
        (d / 'tests' / 'simulation_paths.txt').write_text(listed, encoding='utf-8')

    def test_unlisted_folder_fails_and_names_it(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            self._tree(d, '# comment\nengine/galactic/\n!*/tests/*\n')
            out = io.StringIO()
            self.assertEqual(run(d, out=out), 1)
            text = out.getvalue()
            self.assertIn('engine/anim/src/anim_state.cpp: registers a CrcRegistry system', text)
            self.assertIn('folder engine/anim/src/', text)
            self.assertIn('engine/apps/game/src/game_session.cpp: installs a SimHost command hook', text)
            self.assertNotIn('test_anim.cpp', text)
            self.assertNotIn('campaign_crc.cpp', text)
            self.assertNotIn('sim_snapshot.cpp', text)

    def test_listed_folders_and_files_pass(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            self._tree(d, 'engine/galactic/\nengine/anim/\nengine/apps/game/src/game_session.cpp\n!*/tests/*\n')
            out = io.StringIO()
            self.assertEqual(run(d, out=out), 0, out.getvalue())

    def test_checked_in_tree_passes(self):
        out = io.StringIO()
        self.assertEqual(run(Path(__file__).resolve().parents[2], out=out), 0, out.getvalue())


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--root', default=str(Path(__file__).resolve().parents[2]))
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--selftest', action='store_true')
    a = ap.parse_args(argv)
    if a.selftest:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
        return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1
    return run(Path(a.root), a.list)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
