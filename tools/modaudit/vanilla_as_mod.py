"""#1670 vanilla as a mod: the base game's own data mounted as a mod must give the base game's CRC log.

    python -I tools/modaudit/vanilla_as_mod.py --headless EXE --mod-check EXE --out DIR [--parts synthetic,retail]
                                               [--game FOC_DIR] [--runs space,land,galactic]
                                               [--skirmish-ticks 3000] [--galactic-ticks 9000] [--workers 4]
                                               [--jobs 1] [--export-only | --mods-dir DIR]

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

Parts (when --parts is omitted, honors ALAMO_TEST_SUITE: "synthetic" -> synthetic; "retail" without "synthetic" ->
retail; empty/unset or both -> synthetic,retail):
  synthetic  the synthetic space skirmish (alamo_headless --skirmish-ai synthetic), whose written data folder is exported
  retail     FoC (--game, default ALAMO_FOC_DATA): space skirmish (_MP_SPACE_GEONOSIS), land skirmish (_MP_LAND_UTAPAU),
             Empire against Rebel AI, and the galactic campaign (Heart of the Maw, economy, galactic AI, story, scoring,
             object scripts). Skipped, with a line, without game data.

Split / parallel modes:
  --export-only  export the variant mod folders into <out> (or <out>/<part> when multiple parts are requested) and exit 0
  --mods-dir DIR reuse pre-exported variant mod folders from DIR read-only without deleting or re-exporting them
  --jobs N       run up to N independent alamo_headless invocations concurrently (default 1), collecting and printing
                 results in canonical order once all runs finish

Exit 0 when every comparison is as expected, 1 otherwise, 2 on a usage error. <out>/vanilla_as_mod.json holds the results.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools' / 'meg'))
import megtool  # noqa: E402  (tools/meg/megtool.py, the reference MEG writer)

MEG_NAME = 'Data\\VanillaAsMod.meg'
SYNTHETIC_ROOT_NAME = 'alamo_a1_skirmish_ai'  # the folder alamo_headless --skirmish-ai synthetic writes (skirmish_run.cpp)
MOD_DIR_NAMES = {
    'loose': 'VanillaLoose',
    'unlisted': 'VanillaUnlisted',
    'meg': 'VanillaMeg',
    'planted': 'VanillaPlanted',
}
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


def default_parts_from_env(env=os.environ) -> list[str]:
    """Select default parts from ALAMO_TEST_SUITE when --parts is not passed explicitly."""
    suite = env.get('ALAMO_TEST_SUITE', '').strip()
    if not suite:
        return ['synthetic', 'retail']
    tokens = {t.lower() for t in re.split(r'[+,\s]+', suite) if t}
    if tokens == {'synthetic'}:
        return ['synthetic']
    if 'retail' in tokens and 'synthetic' not in tokens:
        return ['retail']
    return ['synthetic', 'retail']


def windows_temp() -> Path:
    """std::filesystem::temp_directory_path's folder on Windows (GetTempPath: TMP, then TEMP, then USERPROFILE)."""
    for k in ('TMP', 'TEMP', 'USERPROFILE'):
        if os.environ.get(k):
            return Path(os.environ[k])
    return Path(os.environ.get('TMPDIR', '/tmp'))


def isolated_env(temp_dir: Path | None) -> dict[str, str] | None:
    """Build a child process environment with an isolated TEMP/TMP/TMPDIR folder."""
    if temp_dir is None:
        return None
    temp_dir.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    t = str(temp_dir.resolve())
    env['TEMP'] = t
    env['TMP'] = t
    env['TMPDIR'] = t
    return env


def run(cmd: list, log: Path, timeout: float, temp_dir: Path | None = None) -> dict:
    t0 = time.time()
    try:
        r = subprocess.run(
            [str(c) for c in cmd],
            capture_output=True,
            text=True,
            errors='replace',
            timeout=timeout,
            env=isolated_env(temp_dir),
        )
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


def build_mods(mod_check: Path, game: Path, out: Path, synthetic: bool) -> dict[str, Path]:
    """Exports the base data loose and derives the other variants. Returns {variant: mod folder} or raises SystemExit."""
    out.mkdir(parents=True, exist_ok=True)
    loose = fresh(out / MOD_DIR_NAMES['loose'])
    r = run([mod_check, '--game', game, '--export-base', loose], out / 'export.log', 600)
    if r['exit'] != 0:
        raise SystemExit(f'vanilla_as_mod: alamo_mod_check --export-base failed (exit {r["exit"]}): {r["log"]}')
    files = sorted(p for p in loose.rglob('*') if p.is_file())
    unlisted = fresh(out / MOD_DIR_NAMES['unlisted'])
    shutil.copytree(loose, unlisted, ignore=lambda d, names: [
        n for n in names if (Path(d) / n).is_file() and rel_name(Path(d) / n, loose).startswith(LISTED_FOLDERS)])
    meg = fresh(out / MOD_DIR_NAMES['meg'])
    (meg / 'Data').mkdir(parents=True)
    megtool.write_v1(str(meg / MEG_NAME.replace('\\', '/')), [(rel_name(p, loose).replace('/', '\\'), p.read_bytes()) for p in files])
    entries = megafiles_entries(game) + [MEG_NAME]
    (meg / 'Data' / 'MegaFiles.xml').write_text(
        '<?xml version="1.0"?>\n<Mega_Files>\n' + ''.join(f'\t<File>{e}</File>\n' for e in entries) + '</Mega_Files>\n',
        encoding='ascii')
    mods = {'loose': loose, 'unlisted': unlisted, 'meg': meg}
    if synthetic:
        planted = fresh(out / MOD_DIR_NAMES['planted'])
        shutil.copytree(loose, planted)
        rel, old, new = PLANT
        f = planted / rel
        text = f.read_text(encoding='latin-1')
        if text.count(old) != 1:
            raise SystemExit(f'vanilla_as_mod: {old} found {text.count(old)} times in {f} (expected 1)')
        f.write_text(text.replace(old, new), encoding='latin-1')
        mods['planted'] = planted
    return mods


def load_mods(mods_dir: Path, part: str, synthetic: bool) -> dict[str, Path]:
    """Reuse pre-exported mod directories from mods_dir read-only without deleting or re-exporting them."""
    root = mods_dir.resolve()
    candidates = [root / part, root / 'mods', root]
    base = next((c for c in candidates if (c / MOD_DIR_NAMES['loose']).is_dir()), root)
    variants = ('loose', 'unlisted', 'meg', 'planted') if synthetic else ('loose', 'unlisted', 'meg')
    mods: dict[str, Path] = {}
    missing: list[str] = []
    for variant in variants:
        d = base / MOD_DIR_NAMES[variant]
        if not d.is_dir():
            missing.append(str(d))
        mods[variant] = d
    if missing:
        raise SystemExit(f'vanilla_as_mod: missing pre-exported mod directories in {mods_dir}: ' + ', '.join(missing))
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


def export_part(part: str, a, target: Path) -> None:
    """Export variant mod directories for one part into target."""
    mod_check = Path(a.mod_check)
    target.mkdir(parents=True, exist_ok=True)
    if part == 'retail':
        build_mods(mod_check, Path(a.game), target, synthetic=False)
        return
    # Synthetic: generate the synthetic data folder in a private temp directory, then export from it.
    with tempfile.TemporaryDirectory(dir=target) as td:
        seed_tmp = Path(td).resolve()
        headless = Path(a.headless)
        r = run(
            [headless] + RUN_ARGS['synthetic']['space'] + ['--ticks', 1, '--workers', 1, '--quiet', '--crc-out', seed_tmp / 'seed.crc'],
            target / 'synthetic_seed.log',
            a.timeout,
            temp_dir=seed_tmp,
        )
        if r['exit'] != 0:
            raise SystemExit(f'vanilla_as_mod: synthetic seed run failed (exit {r["exit"]}): {r["log"]}')
        build_mods(mod_check, seed_tmp / SYNTHETIC_ROOT_NAME, target, synthetic=True)


def check_part(part: str, a, out: Path) -> list[dict]:
    headless = Path(a.headless)
    mod_check = Path(a.mod_check) if a.mod_check else None
    out.mkdir(parents=True, exist_ok=True)
    runs = [k for k in a.runs if k in RUN_ARGS[part]]
    base_args = ['--game', Path(a.game)] if part == 'retail' else []
    jobs = max(1, a.jobs)
    tmp_root = out / 'tmp'

    def headless_cmd(kind: str, mod: Path | None, crc: Path) -> list:
        ticks = a.galactic_ticks if kind == 'galactic' else a.skirmish_ticks
        return [headless] + base_args + ([f'MODPATH={mod.resolve()}'] if mod else []) + RUN_ARGS[part][kind] + [
            '--ticks', ticks, '--workers', a.workers, '--quiet', '--crc-out', crc]

    def run_variant(variant: str | None, mod: Path | None, kind: str) -> dict:
        stem = f'base_{kind}' if variant is None else f'{variant}_{kind}'
        return run(headless_cmd(kind, mod, out / f'{stem}.crc'), out / f'{stem}.log', a.timeout, temp_dir=tmp_root / stem)

    base: dict[str, dict] = {}
    mod_runs: dict[tuple[str, str], dict] = {}

    if a.mods_dir:
        mods = load_mods(Path(a.mods_dir), part, synthetic=(part == 'synthetic'))
    elif part == 'retail':
        mods = build_mods(mod_check, Path(a.game), out, synthetic=False)
    else:
        # Synthetic: base['space'] populates its private %TEMP%\alamo_a1_skirmish_ai, which build_mods exports.
        for kind in runs:
            base[kind] = run_variant(None, None, kind)
        synthetic_game = tmp_root / f'base_{runs[0]}' / SYNTHETIC_ROOT_NAME if runs else windows_temp() / SYNTHETIC_ROOT_NAME
        mods = build_mods(mod_check, synthetic_game, out, synthetic=True)

    # Independent base and mod variant runs only read game/mod data and write distinct .crc/.log/tmp folders.
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        base_futs = {kind: pool.submit(run_variant, None, None, kind) for kind in runs if kind not in base}
        mod_futs = {
            (variant, kind): pool.submit(run_variant, variant, mod, kind)
            for variant, mod in mods.items()
            for kind in runs
        }
        for kind, fut in base_futs.items():
            base[kind] = fut.result()
        for key, fut in mod_futs.items():
            mod_runs[key] = fut.result()

    # Deterministic printing and comparison in canonical (variant, kind) order after the pool completes.
    for kind in runs:
        print(f'{part:9s} base      {kind:8s} exit {base[kind]["exit"]} ({base[kind]["seconds"]} s)', flush=True)

    entries: dict[tuple[str, str], dict] = {}
    for variant in mods:
        for kind in runs:
            stem = f'{variant}_{kind}'
            r = mod_runs[(variant, kind)]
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
    for variant in mods:
        for kind in runs:
            e = entries[(variant, kind)]
            u = entries[('unlisted', kind)]
            e['status'] = status(variant, e, u['equal'] and not u['failed_run'])
            print(f'{part:9s} {variant:9s} {kind:8s} {e["status"]:9s} {e["message"]}', flush=True)
            results.append(e)
    return results


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--headless', help='alamo_headless.exe (required unless --export-only on retail)')
    ap.add_argument('--mod-check', help='alamo_mod_check.exe (required unless --mods-dir is provided)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--parts', default=None, help='comma-separated subset of synthetic,retail (default: from ALAMO_TEST_SUITE or both)')
    ap.add_argument('--game', default=os.environ.get('ALAMO_FOC_DATA', ''))
    ap.add_argument('--runs', default='space,land,galactic')
    ap.add_argument('--skirmish-ticks', type=int, default=3000)
    ap.add_argument('--galactic-ticks', type=int, default=9000)
    ap.add_argument('--workers', type=int, default=4)
    ap.add_argument('--jobs', type=int, default=1, help='number of concurrent alamo_headless runs (default: 1)')
    ap.add_argument('--export-only', action='store_true', help='export variant mod folders into --out and exit 0')
    ap.add_argument('--mods-dir', help='reuse pre-exported mod directories from DIR read-only')
    ap.add_argument('--timeout', type=float, default=3600)
    a = ap.parse_args(argv)
    a.parts = default_parts_from_env() if a.parts is None else a.parts.split(',')
    a.runs = a.runs.split(',')
    if (not a.parts or not set(a.parts) <= {'synthetic', 'retail'}
            or not a.runs or not set(a.runs) <= {'space', 'land', 'galactic'}
            or a.jobs < 1
            or (a.export_only and a.mods_dir)):
        ap.print_usage()
        return 2
    if not a.mods_dir and not a.mod_check:
        ap.error('--mod-check is required unless --mods-dir is specified')
    if (not a.export_only or 'synthetic' in a.parts) and not a.headless:
        ap.error('--headless is required unless --export-only is used without synthetic')

    out = Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    if a.export_only:
        for part in a.parts:
            if part == 'retail' and not (a.game and (Path(a.game) / 'Data').is_dir()):
                print('vanilla_as_mod retail: ALAMO_FOC_DATA / --game not set: skipped', flush=True)
                continue
            target = out / part if len(a.parts) > 1 else out
            export_part(part, a, target)
            print(f'vanilla_as_mod: exported {part} mods to {target}', flush=True)
        return 0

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
