"""Materialize one benchmark recipe using this build's engine, with content-hashed caching."""
from __future__ import annotations

import argparse
from collections.abc import Mapping, Sequence
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

SCHEMA_VERSION = 1
FOC_APP = "32470"
PRODUCT_EXTS = (".alsv", ".acmd", ".crc", ".abench")
RECIPES = Path(__file__).resolve().parents[2] / "tests" / "benchmark"
SCRIPT_PATH = Path(__file__).resolve()


def sha256_file(path: Path) -> str:
    """Return the hex SHA-256 digest of a file, reading in 1 MiB chunks."""
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def no_cache_requested(env: Mapping[str, str]) -> bool:
    """True when ALAMO_BENCH_NO_CACHE asks to bypass the fixture cache."""
    return env.get("ALAMO_BENCH_NO_CACHE", "").strip().lower() in ("1", "true", "yes")


def normalize_data_arg(arg: str) -> str:
    """Normalize known data-path switches while preserving argument semantics."""
    if "=" not in arg:
        return arg
    key, val = arg.split("=", 1)
    upper = key.strip().upper()
    if upper in ("MODPATH", "FALLBACKPATH"):
        norm_val = val.strip().replace("\\", "/").rstrip("/")
        return f"{upper}={norm_val}"
    if upper == "STEAMMOD":
        return f"STEAMMOD={val.strip()}"
    return arg


def _registry_steam_roots() -> list[str]:
    """Read SteamPath / InstallPath from Windows registry (matching docs/MODS.md Steam library discovery)."""
    if os.name != "nt":
        return []
    try:
        import winreg
    except ImportError:
        return []
    roots: list[str] = []
    keys = (
        (winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam", "SteamPath"),
        (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
        (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Valve\Steam", "InstallPath"),
    )
    for hive, subkey, value_name in keys:
        try:
            with winreg.OpenKey(hive, subkey) as k:
                val, _ = winreg.QueryValueEx(k, value_name)
                if isinstance(val, str) and val.strip():
                    roots.append(val.strip())
        except OSError:
            continue
    return roots


def steam_libraries(foc_dir: Path, env: Mapping[str, str]) -> list[Path]:
    """Discover Steam library folders (FoC's steamapps ancestor, ALAMO_STEAM_ROOT, registry, and libraryfolders.vdf)."""
    roots: list[str] = []
    cur = str(foc_dir.resolve())
    while True:
        parent = os.path.dirname(cur)
        if os.path.basename(cur).lower() == "steamapps":
            roots.append(parent)
            break
        if parent == cur:
            break
        cur = parent
    env_roots = [r.strip() for r in env.get("ALAMO_STEAM_ROOT", "").split(";") if r.strip()]
    if env_roots:
        roots.extend(env_roots)
    else:
        roots.extend(_registry_steam_roots())
        if os.name == "nt":
            roots.append(r"C:\Program Files (x86)\Steam")
    libs: list[str] = []
    for root in roots:
        libs.append(root)
        for vdf in (
            os.path.join(root, "steamapps", "libraryfolders.vdf"),
            os.path.join(root, "config", "libraryfolders.vdf"),
        ):
            try:
                text = Path(vdf).read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            for m in re.finditer(r'"(?:path|\d+)"\s+"([^"]+)"', text):
                libs.append(m.group(1).replace("\\\\", "\\"))
    out: list[Path] = []
    seen: set[str] = set()
    for lib in libs:
        key = os.path.normcase(os.path.abspath(lib))
        if key not in seen:
            seen.add(key)
            out.append(Path(lib))
    return out


def resolve_steam_mod(foc_dir: Path, mod_spec: str, env: Mapping[str, str]) -> Path | None:
    """Resolve STEAMMOD=<id>[:<variant>] to its installed Workshop directory, or None if absent."""
    mod_id = mod_spec.split(":", 1)[0].strip()
    if not mod_id:
        return None
    fallback: Path | None = None
    for lib in steam_libraries(foc_dir, env):
        candidate = lib / "steamapps" / "workshop" / "content" / FOC_APP / mod_id
        if (candidate / "Data").is_dir():
            return candidate.resolve()
        if fallback is None and candidate.is_dir():
            fallback = candidate.resolve()
    return fallback


def dir_metadata_fingerprint(root: Path) -> dict[str, object]:
    """Compute a lightweight SHA-256 fingerprint over sorted (rel_path, size, mtime_ns) entries under root."""
    resolved = root.resolve()
    if not resolved.is_dir():
        return {
            "scanned": resolved.as_posix(),
            "exists": False,
            "file_count": 0,
            "total_bytes": 0,
            "metadata_sha256": None,
        }
    entries: list[tuple[str, int, int]] = []
    visited_dirs: set[str] = {os.path.normcase(str(resolved))}
    stack: list[tuple[Path, str]] = [(resolved, "")]
    while stack:
        cur, prefix = stack.pop()
        try:
            with os.scandir(cur) as it:
                for entry in it:
                    rel = f"{prefix}/{entry.name}" if prefix else entry.name
                    try:
                        if entry.is_dir(follow_symlinks=True):
                            real_dir = os.path.normcase(os.path.realpath(entry.path))
                            if real_dir not in visited_dirs:
                                visited_dirs.add(real_dir)
                                stack.append((Path(entry.path), rel))
                        elif entry.is_file(follow_symlinks=True):
                            st = entry.stat(follow_symlinks=True)
                            entries.append((rel, st.st_size, st.st_mtime_ns))
                    except OSError:
                        continue
        except OSError:
            continue
    entries.sort(key=lambda item: (item[0].casefold(), item[0]))
    h = hashlib.sha256()
    total_bytes = 0
    for rel, size, mtime_ns in entries:
        total_bytes += size
        h.update(f"{rel}\0{size}\0{mtime_ns}\n".encode("utf-8"))
    return {
        "scanned": resolved.as_posix(),
        "exists": True,
        "file_count": len(entries),
        "total_bytes": total_bytes,
        "metadata_sha256": h.hexdigest(),
    }


def collect_game_data_fingerprints(
    foc_dir: Path,
    norm_data: Sequence[str],
    env: Mapping[str, str],
) -> list[dict[str, object]]:
    """Collect paths and lightweight metadata fingerprints for FoC, EaW, and referenced mod directories."""
    foc_resolved = foc_dir.resolve()
    records: list[dict[str, object]] = [
        {
            "role": "foc",
            "path": foc_resolved.as_posix(),
            **dir_metadata_fingerprint(foc_resolved / "Data"),
        }
    ]
    eaw_env = env.get("ALAMO_EAW_DATA", "").strip()
    if eaw_env:
        eaw_resolved = Path(eaw_env).resolve()
        records.append(
            {
                "role": "eaw",
                "source": "env",
                "path": eaw_resolved.as_posix(),
                **dir_metadata_fingerprint(eaw_resolved / "Data"),
            }
        )
    else:
        auto_eaw = foc_resolved.parent / "GameData"
        if auto_eaw.is_dir():
            eaw_resolved = auto_eaw.resolve()
            records.append(
                {
                    "role": "eaw",
                    "source": "auto",
                    "path": eaw_resolved.as_posix(),
                    **dir_metadata_fingerprint(eaw_resolved / "Data"),
                }
            )
    for arg in norm_data:
        if arg.startswith(("MODPATH=", "FALLBACKPATH=")):
            role, val = arg.split("=", 1)
            raw_path = Path(val)
            if raw_path.is_absolute():
                resolved = raw_path.resolve()
            else:
                foc_rel = foc_resolved / raw_path
                resolved = foc_rel.resolve() if foc_rel.exists() else raw_path.resolve()
            scan_root = resolved / "Data" if (resolved / "Data").is_dir() else resolved
            records.append(
                {
                    "role": role.lower(),
                    "arg": arg,
                    "path": resolved.as_posix(),
                    **dir_metadata_fingerprint(scan_root),
                }
            )
        elif arg.startswith("STEAMMOD="):
            _, val = arg.split("=", 1)
            resolved = resolve_steam_mod(foc_resolved, val, env)
            if resolved is not None:
                scan_root = resolved / "Data" if (resolved / "Data").is_dir() else resolved
                records.append(
                    {
                        "role": "steammod",
                        "arg": arg,
                        "path": resolved.as_posix(),
                        **dir_metadata_fingerprint(scan_root),
                    }
                )
            else:
                records.append(
                    {
                        "role": "steammod",
                        "arg": arg,
                        "path": None,
                        "scanned": None,
                        "exists": False,
                        "file_count": 0,
                        "total_bytes": 0,
                        "metadata_sha256": None,
                    }
                )
    return records


def compute_cache_key(
    name: str,
    recipe: Path,
    executable: Path,
    rendered: bool,
    data: Sequence[str],
    env: Mapping[str, str],
    script_path: Path = SCRIPT_PATH,
) -> tuple[str, dict[str, object]]:
    """Build the canonical cache-key input object and its SHA-256 hex digest."""
    foc_dir = Path(env["ALAMO_FOC_DATA"]).resolve()
    norm_data = [normalize_data_arg(a) for a in data]
    inputs: dict[str, object] = {
        "schema": SCHEMA_VERSION,
        "script_sha256": sha256_file(script_path),
        "recipe_name": name,
        "recipe_sha256": sha256_file(recipe),
        "rendered": rendered,
        "executable_name": executable.name,
        "executable_sha256": sha256_file(executable),
        "data": norm_data,
        "game_data": collect_game_data_fingerprints(foc_dir, norm_data, env),
    }
    canonical = json.dumps(inputs, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(canonical).hexdigest(), inputs


def stamp_path_for(out: Path, name: str) -> Path:
    return out / f"{name}.stamp.json"


def is_cache_valid(out: Path, name: str, expected_key: str) -> bool:
    """Verify the stamp and every materialized product's existence, size, and SHA-256."""
    stamp_file = stamp_path_for(out, name)
    if not stamp_file.is_file():
        return False
    try:
        stamp = json.loads(stamp_file.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError, UnicodeDecodeError):
        return False
    if not isinstance(stamp, dict):
        return False
    if stamp.get("schema") != SCHEMA_VERSION:
        return False
    if stamp.get("name") != name:
        return False
    if stamp.get("cache_key") != expected_key:
        return False
    products = stamp.get("products")
    if not isinstance(products, dict):
        return False
    expected_names = [f"{name}{ext}" for ext in PRODUCT_EXTS]
    for filename in expected_names:
        meta = products.get(filename)
        if not isinstance(meta, dict):
            return False
        rec_size = meta.get("size")
        rec_sha = meta.get("sha256")
        if type(rec_size) is not int or not isinstance(rec_sha, str):
            return False
        product = out / filename
        if not product.is_file():
            return False
        try:
            if product.stat().st_size != rec_size:
                return False
            if sha256_file(product) != rec_sha:
                return False
        except OSError:
            return False
    return True


def materialize(
    name: str,
    build: Path,
    out: Path,
    data: Sequence[str] = (),
    *,
    force_regen: bool = False,
    recipes_dir: Path = RECIPES,
    env: Mapping[str, str] | None = None,
    runner=subprocess.run,
    script_path: Path = SCRIPT_PATH,
) -> int:
    """Materialize one benchmark scenario into out, reusing a valid cached stamp when possible."""
    active_env = os.environ if env is None else env
    if not active_env.get("ALAMO_FOC_DATA"):
        print("Benchmark fixture skipped because ALAMO_FOC_DATA is unset.")
        return 77

    recipe = recipes_dir / f"{name}.abench"
    rendered = "host game" in recipe.read_text(encoding="utf-8").splitlines()
    executable = build.resolve() / "bin" / ("alamo_game.exe" if rendered else "alamo_headless.exe")
    out_dir = out.resolve()
    cache_key, inputs = compute_cache_key(name, recipe, executable, rendered, data, active_env, script_path=script_path)
    unresolved_mod = any(
        rec.get("role") in ("steammod", "modpath", "fallbackpath") and not rec.get("exists")
        for rec in inputs["game_data"]
    )

    bypass = force_regen or no_cache_requested(active_env) or unresolved_mod
    if not bypass and is_cache_valid(out_dir, name, cache_key):
        print(f"Benchmark fixture cache hit for {name} ({cache_key[:12]}): reusing {out_dir / (name + '.abench')}")
        return 0

    out_dir.mkdir(parents=True, exist_ok=True)
    stamp_file = stamp_path_for(out_dir, name)
    with tempfile.TemporaryDirectory(dir=out_dir) as tmp:
        tmp_dir = Path(tmp).resolve()
        manifest = tmp_dir / recipe.name
        shutil.copyfile(recipe, manifest)
        flags = ["--hidden"] if rendered else []
        runner([executable, *flags, "--bench-regen", manifest, *data], cwd=tmp, check=True)
        products = [manifest.with_suffix(ext) for ext in PRODUCT_EXTS]
        for path in products:
            if not path.is_file():
                raise FileNotFoundError(path)
        products_meta: dict[str, dict[str, object]] = {}
        for path in products:
            products_meta[path.name] = {
                "size": path.stat().st_size,
                "sha256": sha256_file(path),
            }
        # Remove any stale stamp before replacing products so a partial publish never validates against an old stamp.
        try:
            stamp_file.unlink()
        except FileNotFoundError:
            pass
        for path in products:
            os.replace(path, out_dir / path.name)
        if not unresolved_mod:
            stamp_payload = {
                "schema": SCHEMA_VERSION,
                "name": name,
                "cache_key": cache_key,
                "inputs": inputs,
                "products": products_meta,
            }
            tmp_stamp = tmp_dir / stamp_file.name
            tmp_stamp.write_text(json.dumps(stamp_payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")
            os.replace(tmp_stamp, stamp_file)
    return 0


def parse_args(argv: Sequence[str] | None = None, recipes_dir: Path = RECIPES) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="run self-tests on caching and invalidation")
    sub = parser.add_subparsers(dest="command")
    mat = sub.add_parser("materialize", help="materialize one benchmark recipe")
    mat.add_argument("name", choices=sorted(p.stem for p in recipes_dir.glob("*.abench")))
    mat.add_argument("--build", type=Path, required=True)
    mat.add_argument("--out", type=Path, required=True)
    mat.add_argument("--force-regen", action="store_true", help="bypass cache and regenerate fixture")
    mat.add_argument("data", nargs="*", help="the engine's data arguments, such as STEAMMOD=1125571106")
    args = parser.parse_args(argv)
    if not args.selftest and args.command is None:
        parser.error("the following arguments are required: command (or --selftest)")
    return args


def _selftest() -> int:
    class BenchScenariosTests(unittest.TestCase):
        def _make_fixture_env(self, root: Path, *, rendered: bool = False) -> dict[str, object]:
            recipes = root / "recipes"
            recipes.mkdir()
            recipe = recipes / "demo.abench"
            recipe.write_text(
                "ALAMO_BENCH 2\nname demo\n" + ("host game\n" if rendered else "host headless\n"),
                encoding="utf-8",
            )
            build = root / "build"
            bin_dir = build / "bin"
            bin_dir.mkdir(parents=True)
            headless = bin_dir / "alamo_headless.exe"
            game = bin_dir / "alamo_game.exe"
            headless.write_bytes(b"HEADLESS-V1")
            game.write_bytes(b"GAME-V1")
            foc = root / "install" / "corruption"
            (foc / "Data" / "XML").mkdir(parents=True)
            (foc / "Data" / "XML" / "units.xml").write_text("<Units v='1'/>", encoding="utf-8")
            out = root / "out"
            calls: list[list[object]] = []

            def fake_runner(cmd, cwd=None, check=False):
                calls.append(list(cmd))
                manifest = Path(cmd[cmd.index("--bench-regen") + 1])
                manifest.with_suffix(".alsv").write_bytes(f"ALSV-{len(calls)}".encode("ascii"))
                manifest.with_suffix(".acmd").write_bytes(f"ACMD-{len(calls)}".encode("ascii"))
                manifest.with_suffix(".crc").write_text(f"ALAMO_CRC 1\n# run {len(calls)}\n", encoding="utf-8")
                manifest.write_text(manifest.read_text(encoding="utf-8") + f"# materialized {len(calls)}\n", encoding="utf-8")

            return {
                "recipes": recipes,
                "recipe": recipe,
                "build": build,
                "headless": headless,
                "game": game,
                "foc": foc,
                "out": out,
                "calls": calls,
                "runner": fake_runner,
                "env": {"ALAMO_FOC_DATA": str(foc)},
            }

        def test_miss_hit_and_stamp_contents(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td))
                rc = materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"])
                self.assertEqual(rc, 0)
                self.assertEqual(len(fx["calls"]), 1)
                self.assertEqual(Path(fx["calls"][0][0]).name, "alamo_headless.exe")
                self.assertNotIn("--hidden", fx["calls"][0])
                stamp_file = stamp_path_for(fx["out"], "demo")
                self.assertTrue(stamp_file.is_file())
                stamp = json.loads(stamp_file.read_text(encoding="utf-8"))
                self.assertEqual(stamp["schema"], SCHEMA_VERSION)
                self.assertEqual(stamp["name"], "demo")
                self.assertEqual(set(stamp["products"].keys()), {f"demo{ext}" for ext in PRODUCT_EXTS})

                # Repeat call hits cache and skips runner.
                rc2 = materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"])
                self.assertEqual(rc2, 0)
                self.assertEqual(len(fx["calls"]), 1)

        def test_rendered_recipe_selects_game_exe_and_hidden(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td), rendered=True)
                rc = materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"])
                self.assertEqual(rc, 0)
                self.assertEqual(len(fx["calls"]), 1)
                self.assertEqual(Path(fx["calls"][0][0]).name, "alamo_game.exe")
                self.assertIn("--hidden", fx["calls"][0])

        def test_recipe_edit_invalidates(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td))
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                fx["recipe"].write_text(fx["recipe"].read_text(encoding="utf-8") + "ticks 200\n", encoding="utf-8")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 2)

        def test_executable_byte_edit_invalidates(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td))
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                fx["headless"].write_bytes(b"HEADLESS-V2")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 2)

        def test_data_args_and_game_data_changes_invalidate(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                fx = self._make_fixture_env(root)
                mod_dir = root / "mymod"
                (mod_dir / "Data").mkdir(parents=True)
                mod_file = mod_dir / "Data" / "mod.xml"
                mod_file.write_text("<Mod v='1'/>", encoding="utf-8")

                # Set up a fake Steam library + libraryfolders.vdf for STEAMMOD=.
                steam_root = root / "steam_main"
                steam_lib = root / "steam_lib"
                (steam_root / "steamapps").mkdir(parents=True)
                (steam_root / "steamapps" / "libraryfolders.vdf").write_text(
                    f'"libraryfolders"\n{{\n\t"1"\n\t{{\n\t\t"path"\t\t"{str(steam_lib).replace(os.sep, os.sep * 2)}"\n\t}}\n}}\n',
                    encoding="utf-8",
                )
                ws_file = steam_lib / "steamapps" / "workshop" / "content" / FOC_APP / "1125571106" / "Data" / "tr.xml"
                ws_file.parent.mkdir(parents=True)
                ws_file.write_text("<TR v='1'/>", encoding="utf-8")

                # Also add auto-detected <foc>/../GameData.
                eaw_file = fx["foc"].parent / "GameData" / "Data" / "eaw.xml"
                eaw_file.parent.mkdir(parents=True)
                eaw_file.write_text("<EaW v='1'/>", encoding="utf-8")

                env = dict(fx["env"], ALAMO_STEAM_ROOT=str(steam_root))
                data_args = [f"MODPATH={mod_dir}", "STEAMMOD=1125571106"]

                self.assertEqual(materialize("demo", fx["build"], fx["out"], data_args, recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 1)
                # Cache hit with same args.
                self.assertEqual(materialize("demo", fx["build"], fx["out"], data_args, recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 1)

                # Changing FoC Data file invalidates.
                foc_xml = fx["foc"] / "Data" / "XML" / "units.xml"
                foc_xml.write_text("<Units v='2' extra='yes'/>", encoding="utf-8")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], data_args, recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 2)

                # Changing auto-detected GameData/Data file invalidates.
                eaw_file.write_text("<EaW v='2' updated='1'/>", encoding="utf-8")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], data_args, recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 3)

                # Changing MODPATH file invalidates.
                mod_file.write_text("<Mod v='2' changed='true'/>", encoding="utf-8")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], data_args, recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 4)

                # Changing STEAMMOD file invalidates.
                ws_file.write_text("<TR v='2' patched='true'/>", encoding="utf-8")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], data_args, recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 5)

                # Changing data args list invalidates.
                self.assertEqual(materialize("demo", fx["build"], fx["out"], [f"MODPATH={mod_dir}"], recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 6)

        def test_missing_corrupted_product_and_corrupt_stamp_invalidate(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td))
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 1)

                # Missing product invalidates.
                (fx["out"] / "demo.crc").unlink()
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 2)

                # 1-byte-corrupted product (same file size!) invalidates via SHA-256 check.
                alsv = fx["out"] / "demo.alsv"
                raw = bytearray(alsv.read_bytes())
                raw[0] ^= 0x01
                alsv.write_bytes(bytes(raw))
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 3)

                # Corrupt stamp JSON invalidates.
                stamp_path_for(fx["out"], "demo").write_text("{not valid json", encoding="utf-8")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 4)

        def test_force_regen_and_no_cache_env_bypass(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td))
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 1)

                # --force-regen bypasses cache.
                self.assertEqual(
                    materialize("demo", fx["build"], fx["out"], force_regen=True, recipes_dir=fx["recipes"], env=fx["env"], runner=fx["runner"]),
                    0,
                )
                self.assertEqual(len(fx["calls"]), 2)

                # ALAMO_BENCH_NO_CACHE=1 / true / YES bypass cache; 0 does not.
                for val in ("1", "true", "YES"):
                    env = dict(fx["env"], ALAMO_BENCH_NO_CACHE=val)
                    self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=env, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 5)

                env_zero = dict(fx["env"], ALAMO_BENCH_NO_CACHE="0")
                self.assertEqual(materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env=env_zero, runner=fx["runner"]), 0)
                self.assertEqual(len(fx["calls"]), 5)

        def test_unset_foc_data_returns_77(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td))
                rc = materialize("demo", fx["build"], fx["out"], recipes_dir=fx["recipes"], env={}, runner=fx["runner"])
                self.assertEqual(rc, 77)
                self.assertEqual(len(fx["calls"]), 0)

        def test_unresolved_steammod_refuses_caching(self) -> None:
            with tempfile.TemporaryDirectory() as td:
                fx = self._make_fixture_env(Path(td))
                env = dict(fx["env"], ALAMO_STEAM_ROOT=str(Path(td) / "empty_steam"))
                self.assertEqual(
                    materialize(
                        "demo",
                        fx["build"],
                        fx["out"],
                        data=["STEAMMOD=9999999999"],
                        recipes_dir=fx["recipes"],
                        env=env,
                        runner=fx["runner"],
                    ),
                    0,
                )
                self.assertFalse(stamp_path_for(fx["out"], "demo").exists())
                self.assertEqual(
                    materialize(
                        "demo",
                        fx["build"],
                        fx["out"],
                        data=["STEAMMOD=9999999999"],
                        recipes_dir=fx["recipes"],
                        env=env,
                        runner=fx["runner"],
                    ),
                    0,
                )
                self.assertEqual(len(fx["calls"]), 2)

        def test_cli_arg_parsing(self) -> None:
            args = parse_args(["--selftest"])
            self.assertTrue(args.selftest)
            with tempfile.TemporaryDirectory() as td:
                recipes = Path(td)
                (recipes / "space_battle.abench").write_text("ALAMO_BENCH 2\n", encoding="utf-8")
                mat = parse_args(
                    ["materialize", "space_battle", "--build", "b", "--out", "o", "--force-regen", "STEAMMOD=1125571106"],
                    recipes_dir=recipes,
                )
                self.assertEqual(mat.command, "materialize")
                self.assertEqual(mat.name, "space_battle")
                self.assertTrue(mat.force_regen)
                self.assertEqual(mat.data, ["STEAMMOD=1125571106"])

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(BenchScenariosTests)
    return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1


def main(argv: Sequence[str] | None = None) -> int:
    args = parse_args(argv)
    if args.selftest:
        return _selftest()
    return materialize(
        args.name,
        args.build,
        args.out,
        args.data,
        force_regen=args.force_regen,
    )


if __name__ == "__main__":
    raise SystemExit(main())
