"""Parity video settings and portable retail capture sets for dev.cmd ab."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile


# game_display.hpp: a gamma slider of 50 is the identity multiplier (1.0).
PARITY = dict(ui_scale="100", render_scale="100", gamma="50", upscaler="off",
              aa_mode="off", ambient_occlusion="0", widescreen="1",
              shader_detail="100", shadow_detail="100")


def _options(path: Path) -> dict[str, str]:
    options = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        key, sep, value = line.partition("=")
        if sep and not line.startswith("#"):
            options[key.strip()] = value.strip()
    return options


def video_profile(session_dir: Path, monitor, inherit: bool, ui_scale: int | None) -> Path:
    options = PARITY.copy()
    if inherit:
        saved = Path(os.environ["LOCALAPPDATA"]) / "alamo" / "video_options.txt"
        if saved.exists():
            options = _options(saved)
            for key in ("refresh_hz", "windowed"):
                options.pop(key, None)
    options.update(width=str(monitor.width), height=str(monitor.height), window_mode="borderless")
    if ui_scale is not None:
        options["ui_scale"] = str(ui_scale)
    path = session_dir / "video_options.txt"
    path.write_text("".join(f"{k}={v}\n" for k, v in options.items()), encoding="utf-8")
    return path


# Retail is launched WINDOWED. Prefer those dimensions when available.
_FLAGS = {"WidescreenMonitor": "widescreen", "SoftShadows": "soft_shadows",
          "HeatDistortion": "heat_distortion", "Bloom": "bloom"}
_LEVELS = {"ShadowDetail": ("shadow_detail", 3), "ShaderDetail": ("shader_detail", 3),
           "WaterDetail": ("water_detail", 2)}
_FIELDS = (*_FLAGS, *_LEVELS, "WindowWidth", "WindowHeight", "ScreenWidth", "ScreenHeight", "ScreenAA")


def retail_settings() -> dict[str, int]:
    import winreg

    def read(path, name, default=None):
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path) as key:
                return int(winreg.QueryValueEx(key, name)[0])
        except (OSError, ValueError, TypeError):
            return default

    # Steam FoC stores video values alongside unrelated personal fields. Never enumerate that key.
    profiles = r"Software\Petroglyph\StarWars FOC\Profiles"
    active = read(profiles, "CurrentProfile", 0)
    for path in (fr"{profiles}\Profile{active}\Player",
                 r"Software\LucasArts\Star Wars Empire at War Forces of Corruption\1.0"):
        values = {k: v for k in _FIELDS if (v := read(path, k)) is not None}
        if values:
            return values
    return {}


def mismatches(registry: dict[str, int], video: dict[str, str]) -> list[str]:
    expected = {}
    for axis in ("Width", "Height"):
        key = "Window" + axis if "Window" + axis in registry else "Screen" + axis
        expected[key] = int(video[axis.lower()])
    for field, key in _FLAGS.items():
        expected[field] = int(video.get(key, "1") in ("1", "true", "on"))
    for field, (key, maximum) in _LEVELS.items():
        slider = max(0, min(100, int(video.get(key, "100"))))
        expected[field] = (slider * maximum + 50) // 100
    if video.get("aa_mode") == "off":
        expected["ScreenAA"] = 0
    return [f"{key} retail={registry[key]} port={value}" for key, value in expected.items()
            if key in registry and registry[key] != value]


_CATALOG_CACHE: dict[tuple[Path, frozenset[Path]], list[dict]] = {}


def _mod_catalog(foc: Path, mod_dirs: tuple[Path, ...]) -> list[dict]:
    foc_key = foc.resolve()
    wanted = frozenset(mod_dirs)
    for (cached_foc, cached_dirs), catalog in _CATALOG_CACHE.items():
        if cached_foc == foc_key and wanted <= cached_dirs:
            return catalog
    # Use the engine catalog's descriptor parser and Steam library discovery.
    tool = Path(__file__).resolve().parents[1] / "build/bin/alamo_mod_check.exe"
    args = [tool, "--game", foc, "--list", "--no-hash", "--json", "-"]
    for folder in mod_dirs:
        args.extend(["--mod-dir", folder])
    try:
        result = subprocess.run(args, capture_output=True, check=True, creationflags=subprocess.CREATE_NO_WINDOW)
        catalog = [m for m in json.loads(result.stdout)["mods"] if not m.get("variant")]
    except (OSError, subprocess.CalledProcessError, ValueError):
        print("warning: mod catalog unavailable. Run dev.cmd build alamo_mod_check.", file=sys.stderr)
        return []
    _CATALOG_CACHE[(foc_key, wanted)] = catalog
    return catalog


def mod_stack(foc: Path, mods: list[str]) -> list[dict]:
    if not mods:
        return []
    mod_dirs = tuple(sorted({(foc / arg[8:]).resolve() for arg in mods if arg.startswith("MODPATH=")}))
    catalog = _mod_catalog(foc, mod_dirs)
    stack = []
    for arg in mods:
        if arg.startswith("MODPATH="):
            root = (foc / arg[8:]).resolve()
            item = next((m for m in catalog if Path(m["root"]).resolve() == root), None)
        else:
            item = next((m for m in catalog if m["arg"] == arg), None)
        if item and (Path(item["root"]) / "Data").is_dir():
            fingerprint = _fingerprint(Path(item["root"]) / "Data")
            stack.append(dict(arg=arg, version=item.get("version"), fingerprint=fingerprint))
        else:
            print(f"warning: cannot fingerprint {arg}. Reference promotion disabled.", file=sys.stderr)
            stack.append(dict(arg=arg, version=None, fingerprint=None))
    return stack


def _fingerprint(data: Path) -> str:
    """Local invalidation via archive headers and file inventory, without hashing many GB of assets."""
    digest = hashlib.sha256()

    def scan(folder):
        with os.scandir(folder) as files:
            for item in sorted(files, key=lambda f: f.name):
                digest.update(os.fsencode(item.name) + b"\0")
                if item.is_dir(follow_symlinks=False):
                    if getattr(item.stat(follow_symlinks=False), "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                        continue
                    scan(item.path)
                    digest.update(b"/")
                elif item.is_file():
                    st = item.stat()
                    digest.update(f"{st.st_size}\n".encode())
                    if item.name.lower().endswith(".meg"):
                        with open(item.path, "rb") as archive:
                            digest.update(archive.read(4096))

    scan(data)
    return digest.hexdigest()


def _git(*args):
    return subprocess.check_output(["git", *args], cwd=Path(__file__).resolve().parents[1],
                                   encoding="utf-8", errors="replace", env=os.environ.copy()).strip()


def git_revision() -> tuple[str | None, bool | None]:
    try:
        return _git("rev-parse", "HEAD"), bool(_git("status", "--porcelain"))
    except (OSError, subprocess.CalledProcessError):
        print("warning: git revision unavailable", file=sys.stderr)
        return None, None


def resolve_stack(foc, mods, attached=False):
    stack = mod_stack(foc, mods)
    fingerprint = None
    if not attached and (foc / "Data").is_dir() and all(mod["fingerprint"] for mod in stack):
        base = _fingerprint(foc / "Data")
        fingerprint = hashlib.sha256(json.dumps([base, stack]).encode()).hexdigest()
    return stack, fingerprint


def write_session(session_dir: Path, game: str, exe: Path | None, foc: Path, mods: list[str],
                  monitor, sim_thread: str | None, seed: int | None, profile: Path | None, *,
                  resolved=None, revision=None, **extra) -> dict:
    attached = extra.get("attached", False)
    stack, fingerprint = resolved or resolve_stack(foc, mods, attached)
    registry = {}
    video = None
    if not attached and exe is not None:
        registry = retail_settings()
        if not registry:
            print("warning: retail FoC registry video settings unavailable", file=sys.stderr)
        video = _options(profile) if profile else dict(PARITY, width=str(monitor.width), height=str(monitor.height))
        for diff in mismatches(registry, video):
            print(f"warning: video mismatch: {diff}", file=sys.stderr)
    sha, dirty = git_revision() if revision is None else revision
    if extra.get("source_video"):
        extra.update(extraction_sha=sha, extraction_dirty=dirty)
        sha = dirty = None
    run = dict(version=2, session_id=session_dir.name, game=game, git_sha=sha, dirty=dirty,
               exe=str(exe) if exe else None, exe_mtime_ns=exe.stat().st_mtime_ns if exe else None,
               foc=str(foc), mod_stack=stack,
               mod_key=None if attached else "+".join(mods) or "vanilla", mod_fingerprint=fingerprint,
               sim_thread=sim_thread, seed=seed, monitor=monitor._asdict(), retail_settings=registry,
               video_options=video, **extra)
    (session_dir / "session.json").write_text(json.dumps(run, indent=2) + "\n", encoding="utf-8")
    return run


def record_snap(session_dir: Path, path: Path, timestamp: str, label: str, rect: tuple[int, int, int, int], **extra):
    if path.is_relative_to(session_dir):
        path = path.relative_to(session_dir)
    else:
        path = path.absolute()
    snap = dict(version=2, session_id=session_dir.name, time=timestamp, label=label, path=str(path), rect=rect, **extra)
    with (session_dir / "snaps.jsonl").open("a", encoding="utf-8") as log:
        log.write(json.dumps(snap) + "\n")


def _copy_png(source, folder, name, header):
    if name.anchor or ".." in name.parts or ":" in str(name) or name.suffix.lower() != ".png":
        raise ValueError("Promote only PNG captures inside the session directory")
    image = (source / name).resolve()
    if not image.is_relative_to(source):
        raise ValueError(f"Capture outside session: {name}")
    with image.open("rb") as stream:
        if stream.read(len(header)) != header:
            raise ValueError(f"Invalid PNG capture or dimensions: {name}")
        stream.seek(-12, os.SEEK_END)
        if stream.read() != b"\0\0\0\0IEND\xaeB\x60\x82":
            raise ValueError(f"Incomplete PNG capture: {name}")
    (folder / name).parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(image, folder / name)


def _promote(root: Path, source: Path, scenario_id: str):
    source = source.resolve()
    run = json.loads((source / "session.json").read_text(encoding="utf-8"))
    if not isinstance(run, dict) or run.get("version") != 2:
        raise ValueError("Expected a v2 session manifest")
    if (run.get("game") != "retail" or run.get("attached")
            or not (run.get("owned") or run.get("source_video")) or not run.get("mod_fingerprint")):
        raise ValueError("Promotion requires an owned retail launch with a resolved mod stack")
    monitor = run["monitor"]
    signature = b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR"
    header = signature + struct.pack(">II", monitor["width"], monitor["height"])
    key = dict(mod_key=run["mod_key"], mod_fingerprint=run["mod_fingerprint"],
               resolution=f"{monitor['width']}x{monitor['height']}", scenario_id=scenario_id)
    # Keep arbitrary mod paths and scenario strings out of the filesystem namespace.
    target = root / hashlib.sha256(json.dumps(key).encode()).hexdigest()
    if target.exists():
        raise ValueError(f"Reference already exists: {target}")
    snaps = (source / "snaps.jsonl").read_text(encoding="utf-8")
    if not snaps.strip():
        raise ValueError("Cannot promote an empty capture set")
    root.mkdir(parents=True, exist_ok=True)
    # Publish the set in a single rename so readers never see a partial promotion.
    with tempfile.TemporaryDirectory(dir=root) as staging:
        folder = Path(staging) / "set"
        folder.mkdir()
        for line in snaps.splitlines():
            shot = json.loads(line)
            if not isinstance(shot, dict) or shot.get("version") != 2 or shot.get("session_id") != run["session_id"]:
                raise ValueError("Snap does not match the session")
            name = Path(shot["path"])
            _copy_png(source, folder, name, header)
            if shot.get("preview"):
                _copy_png(source, folder, Path(shot["preview"]), signature)
            metadata = name.with_suffix(".meta.json")
            sidecar = (source / metadata).resolve()
            if sidecar.is_file() and sidecar.is_relative_to(source):
                shutil.copyfile(sidecar, folder / metadata)
        (folder / "session.json").write_text(json.dumps(run, indent=2) + "\n", encoding="utf-8")
        (folder / "snaps.jsonl").write_text(snaps, encoding="utf-8")
        (folder / "ref.json").write_text(json.dumps(key, indent=2) + "\n", encoding="utf-8")
        folder.rename(target)
    print(target)


def reference_root() -> Path:
    override = os.getenv("ALAMO_AB_REF_DIR")
    return Path(override) if override else Path(os.environ["LOCALAPPDATA"]) / "alamo-dev" / "ab-refs"


def refs(action: str, session_dir: Path | None, scenario_id: str | None):
    root = reference_root()
    if action == "promote":
        try:
            _promote(root, session_dir, scenario_id)
        except (KeyError, TypeError, struct.error) as exc:
            raise ValueError(f"Invalid session or snap manifest in {session_dir}: {exc}") from exc
        return
    found = False
    for manifest in sorted(root.glob("*/ref.json")):
        key = json.loads(manifest.read_text(encoding="utf-8"))
        if action == "show" and key["scenario_id"] != scenario_id:
            continue
        print(key["scenario_id"], key["mod_key"], key["mod_fingerprint"], key["resolution"], manifest.parent)
        if action == "show":
            print((manifest.parent / "session.json").read_text(encoding="utf-8").strip())
        found = True
    if action == "show" and not found:
        raise ValueError(f"Reference not found: {scenario_id}")
