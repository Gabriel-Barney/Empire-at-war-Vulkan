"""#1670 vanilla as a mod: the base game's own data mounted as a mod must give the base game's CRC log.

    python -I tools/modaudit/vanilla_as_mod.py --headless EXE --mod-check EXE --out DIR [--parts synthetic,retail]
                                               [--game FOC_DIR] [--runs space,land,galactic]
                                               [--skirmish-ticks 3000] [--galactic-ticks 9000] [--workers 4]

A metamorphic check of the mod layer (docs/MODS.md "Vanilla as a mod"). For each part it runs alamo_headless on the
base data, exports that data with `alamo_mod_check --export-base` (Data\\XML and Data\\Scripts as the mod-less VFS reads
them), mounts it with MODPATH= in each variant and runs the same command again; the CRC logs are compared with
alamo_headless --compare and a difference is reported with the first differing tick and system.
  loose     the exported files, loose (<out>/<part>/VanillaLoose/Data)
  unlisted  loose without LISTED_FOLDERS, the folders the game loads in directory-listing order
  meg       the exported files packed into Data\\VanillaAsMod.meg, listed last in the mod's own Data\\MegaFiles.xml
            (the base MegaFiles.xml's entries first, as a mod MEG ships)
  planted   (synthetic only) loose with PLANT's value changed: must differ, so a mod that never mounted fails
unlisted and meg must match. loose may differ only as LISTING_ORDER explains (retail's listing puts loose mod files
before the base game's MEG records, so the AI files load in another order), and only while unlisted matches the same
run; anything else is a mod-layer bug (file resolution order, duplicate definitions, the mod-only port rules of
docs/MODS.md "Port rules that apply only when a mod layer is loaded").

Parts:
  synthetic  the synthetic space skirmish (alamo_headless --skirmish-ai synthetic), whose written data folder is exported
  retail     FoC (--game, default ALAMO_FOC_DATA): space skirmish (_MP_SPACE_GEONOSIS), land skirmish (_MP_LAND_UTAPAU),
             Empire against Rebel AI, and the galactic campaign (Heart of the Maw, economy, galactic AI, story, scoring,
             object scripts). Skipped, with a line, without game data.
Exit 0 when every comparison is as expected, 1 otherwise, 2 on a usage error. <out>/vanilla_as_mod.json holds the results.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools' / 'meg'))
import megtool  # noqa: E402  (tools/meg/megtool.py, the reference MEG writer)

MEG_NAME = 'Data\\VanillaAsMod.meg'
SYNTHETIC_ROOT_NAME = 'alamo_a1_skirmish_ai'  # the folder alamo_headless --skirmish-ai synthetic writes (skirmish_run.cpp)
RUN_ARGS = {
    'synthetic': {'space': ['--skirmish-ai', 'synthetic']},
    'retail': {
        'space': ['--skirmish-ai', 'skirmish', '--map', '_MP_SPACE_GEONOSIS', '--ai', 'Empire,Rebel', '--fail-on-lua-errors'],
        'land': ['--skirmish-ai', 'skirmish', '--map', '_MP_LAND_UTAPAU', '--ai', 'Empire,Rebel', '--fail-on-lua-errors'],
        'galactic': ['--economy', '--galactic-ai', '--story', '--scoring', '--object-scripts'],
    },
}
# The folders whose files the game loads in Vfs::list order (retail's find order: loose trees in byte order, then MEG
# records in stored order): AI goals, goal functions, players, templates and perceptual equations
# (ai::list_ai_data, kPerceptionEquationGlob) and the tactical plans (list_plan_files).
LISTED_FOLDERS = ('DATA/XML/AI/', 'DATA/SCRIPTS/AI/')
LISTING_ORDER = 'docs/MODS.md "Vanilla as a mod": loose copies of listed files load in another order (retail find order)'
# The synthetic part's sensitivity check: the synthetic frigate's health changed.
PLANT = ('DATA/XML/A1STYPES.XML', '<Tactical_Health>900<', '<Tactical_Health>850<')
DIVERGED_RE = re.compile(r"tick (\d+)(?:: system '([^']+)')?")


def windows_temp() -> Path:
    """std::filesystem::temp_directory_path's folder on Windows (GetTempPath: TMP, then TEMP, then USERPROFILE)."""
    for k in ('TMP', 'TEMP', 'USERPROFILE'):
        if os.environ.get(k):
            return Path(os.environ[k])
    return Path(os.environ.get('TMPDIR', '/tmp'))


def run(cmd: list, log: Path, timeout: float) -> dict:
    t0 = time.time()
    try:
        r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, errors='replace', timeout=timeout)
        code, out = r.returncode, (r.stdout or '') + (r.stderr or '')
    except subprocess.TimeoutExpired:
        code, out = 'timeout', ''
    log.write_text(' '.join(str(c) for c in cmd) + '\n' + out, encoding='utf-8')
    return {'exit': code, 'seconds': round(time.time() - t0, 1), 'log': str(log), 'text': out}


def megafiles_entries(game: Path) -> list[str]:
    """The base Data\\MegaFiles.xml's <File> entries (a mod's own MegaFiles.xml replaces the base one)."""
    p = game / 'Data' / 'MegaFiles.xml'
    if not p.is_file():
        return []
    raw = p.read_bytes()
    text = raw.decode('utf-16') if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else raw.decode('latin-1')
    text = re.sub(r'<!--.*?-->', '', text, flags=re.S)
    return [m.strip() for m in re.findall(r'<File>(.*?)</File>', text, flags=re.I | re.S) if m.strip()]


def fresh(p: Path) -> Path:
    if p.exists():
        shutil.rmtree(p)
    return p


def rel_name(p: Path, root: Path) -> str:
    return p.relative_to(root).as_posix().upper()


def build_mods(mod_check: Path, game: Path, out: Path, synthetic: bool) -> dict:
    """Exports the base data loose and derives the other variants. Returns {variant: mod folder} or raises SystemExit."""
    loose = fresh(out / 'VanillaLoose')
    r = run([mod_check, '--game', game, '--export-base', loose], out / 'export.log', 600)
    if r['exit'] != 0:
        raise SystemExit(f'vanilla_as_mod: alamo_mod_check --export-base failed (exit {r["exit"]}): {r["log"]}')
    files = sorted(p for p in loose.rglob('*') if p.is_file())
    unlisted = fresh(out / 'VanillaUnlisted')
    shutil.copytree(loose, unlisted, ignore=lambda d, names: [
        n for n in names if (Path(d) / n).is_file() and rel_name(Path(d) / n, loose).startswith(LISTED_FOLDERS)])
    meg = fresh(out / 'VanillaMeg')
    (meg / 'Data').mkdir(parents=True)
    megtool.write_v1(str(meg / MEG_NAME.replace('\\', '/')), [(rel_name(p, loose).replace('/', '\\'), p.read_bytes()) for p in files])
    entries = megafiles_entries(game) + [MEG_NAME]
    (meg / 'Data' / 'MegaFiles.xml').write_text(
        '<?xml version="1.0"?>\n<Mega_Files>\n' + ''.join(f'\t<File>{e}</File>\n' for e in entries) + '</Mega_Files>\n',
        encoding='ascii')
    mods = {'loose': loose, 'unlisted': unlisted, 'meg': meg}
    if synthetic:
        planted = fresh(out / 'VanillaPlanted')
        shutil.copytree(loose, planted)
        rel, old, new = PLANT
        f = planted / rel
        text = f.read_text(encoding='latin-1')
        if text.count(old) != 1:
            raise SystemExit(f'vanilla_as_mod: {old} found {text.count(old)} times in {f} (expected 1)')
        f.write_text(text.replace(old, new), encoding='latin-1')
        mods['planted'] = planted
    return mods


def compare(headless: Path, a: Path, b: Path, log: Path) -> dict:
    r = run([headless, '--compare', a, b], log, 300)
    line = next((ln for ln in r['text'].splitlines() if ln.startswith(('MATCH', 'DIVERGED'))), r['text'].strip()[-300:])
    res = {'equal': r['exit'] == 0, 'message': line}
    m = DIVERGED_RE.search(line)
    if r['exit'] != 0 and m:
        res['first_tick'] = int(m.group(1))
        res['first_system'] = m.group(2) or ''
    return res


def status(variant: str, e: dict, unlisted_equal: bool) -> str:
    if e['failed_run']:
        return 'FAILED'
    if variant == 'planted':
        return 'planted' if not e['equal'] else 'MISSED'
    if e['equal']:
        return 'equal'
    if variant == 'loose' and unlisted_equal:
        e['accounted'] = LISTING_ORDER
        return 'accounted'
    return 'DIFFER'


def check_part(part: str, a, out: Path) -> list[dict]:
    headless, mod_check = Path(a.headless), Path(a.mod_check)
    out.mkdir(parents=True, exist_ok=True)
    runs = [k for k in a.runs if k in RUN_ARGS[part]]
    game = Path(a.game) if part == 'retail' else windows_temp() / SYNTHETIC_ROOT_NAME
    base_args = ['--game', game] if part == 'retail' else []

    def headless_cmd(kind: str, mod: Path | None, crc: Path) -> list:
        ticks = a.galactic_ticks if kind == 'galactic' else a.skirmish_ticks
        return [headless] + base_args + ([f'MODPATH={mod.resolve()}'] if mod else []) + RUN_ARGS[part][kind] + [
            '--ticks', ticks, '--workers', a.workers, '--quiet', '--crc-out', crc]

    base = {}
    for kind in runs:
        base[kind] = run(headless_cmd(kind, None, out / f'base_{kind}.crc'), out / f'base_{kind}.log', a.timeout)
        print(f'{part:9s} base      {kind:8s} exit {base[kind]["exit"]} ({base[kind]["seconds"]} s)', flush=True)
    mods = build_mods(mod_check, game, out, part == 'synthetic')
    entries = {}
    for variant, mod in mods.items():
        for kind in runs:
            stem = f'{variant}_{kind}'
            r = run(headless_cmd(kind, mod, out / f'{stem}.crc'), out / f'{stem}.log', a.timeout)
            e = {'part': part, 'variant': variant, 'run': kind, 'base_exit': base[kind]['exit'], 'mod_exit': r['exit'],
                 'seconds': [base[kind]['seconds'], r['seconds']], 'logs': [base[kind]['log'], r['log']],
                 'failed_run': base[kind]['exit'] != 0 or r['exit'] != 0}
            if e['failed_run']:
                e.update(equal=False, message='run failed: ' + ' | '.join(
                    (x['text'].strip().splitlines() or [f'exit {x["exit"]}'])[-1] for x in (base[kind], r) if x['exit'] != 0))
            else:
                e.update(compare(headless, out / f'base_{kind}.crc', out / f'{stem}.crc', out / f'{stem}_compare.log'))
            entries[(variant, kind)] = e
    results = []
    for (variant, kind), e in entries.items():
        u = entries[('unlisted', kind)]
        e['status'] = status(variant, e, u['equal'] and not u['failed_run'])
        print(f'{part:9s} {variant:9s} {kind:8s} {e["status"]:9s} {e["message"]}', flush=True)
        results.append(e)
    return results


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--headless', required=True, help='alamo_headless.exe')
    ap.add_argument('--mod-check', required=True, help='alamo_mod_check.exe')
    ap.add_argument('--out', required=True)
    ap.add_argument('--parts', default='synthetic,retail')
    ap.add_argument('--game', default=os.environ.get('ALAMO_FOC_DATA', ''))
    ap.add_argument('--runs', default='space,land,galactic')
    ap.add_argument('--skirmish-ticks', type=int, default=3000)
    ap.add_argument('--galactic-ticks', type=int, default=9000)
    ap.add_argument('--workers', type=int, default=4)
    ap.add_argument('--timeout', type=float, default=3600)
    a = ap.parse_args(argv)
    a.parts, a.runs = a.parts.split(','), a.runs.split(',')
    if not set(a.parts) <= {'synthetic', 'retail'} or not set(a.runs) <= {'space', 'land', 'galactic'}:
        ap.print_usage()
        return 2
    out = Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    results = []
    for part in a.parts:
        if part == 'retail' and not (a.game and (Path(a.game) / 'Data').is_dir()):
            print('vanilla_as_mod retail: ALAMO_FOC_DATA / --game not set: skipped', flush=True)
            continue
        results += check_part(part, a, out / part)
    (out / 'vanilla_as_mod.json').write_text(json.dumps({'format': 'alamo.vanilla_as_mod', 'version': 1, 'results': results},
                                                        indent=1, default=str), encoding='utf-8')
    bad = [e for e in results if e['status'] in ('DIFFER', 'MISSED', 'FAILED')]
    print(f'vanilla_as_mod: {len(results) - len(bad)} of {len(results)} comparisons as expected'
          + (f', {len(bad)} not: ' + ', '.join(f'{e["part"]}/{e["variant"]}/{e["run"]}' for e in bad) if bad else '')
          + f' ({out / "vanilla_as_mod.json"})')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
