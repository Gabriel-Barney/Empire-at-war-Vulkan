"""Exchange just the new sccache entries between PR builds or parallel compilers."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest


def objects(directory: Path) -> set[Path]:
    # sccache disk keys use the first two hex digits as directories. Exclude metadata and preprocessor state.
    return {p.relative_to(directory) for p in directory.glob("?/?/*")
            if re.fullmatch(r"[0-9a-f]{16,128}", p.name) and p.is_file() and not p.is_symlink()
            and p.parent.name == p.name[1] and p.parent.parent.name == p.name[0]}


def copy_entries(source: Path, dest: Path, entries: set[Path]) -> None:
    for entry in entries:
        target = dest / entry
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / entry, target)


def snapshot(cache: Path, manifest: Path) -> None:
    base = objects(cache)
    manifest.write_text(json.dumps([p.as_posix() for p in base]), encoding="utf-8")
    print(f"Compiler cache: {len(base)} existing objects")


def merge(cache: Path, delta: Path) -> None:
    base = objects(cache)
    extra = objects(delta) - base
    copy_entries(delta, cache, extra)
    print(f"Compiler cache: {len(extra)} additional objects restored from {delta.name}")


def prepare(cache: Path, delta: Path, manifest: Path) -> None:
    snapshot(cache, manifest)
    merge(cache, delta)


def stage(cache: Path, delta: Path, manifest: Path, limit: int) -> bool:
    base = set(map(Path, json.loads(manifest.read_text(encoding="utf-8"))))
    added = objects(cache) - base
    size = sum((cache / entry).stat().st_size for entry in added)
    print(f"Compiler cache: {len(added)} new objects, {size} bytes")
    if not base or not 0 < size <= limit or delta.exists():
        return False
    copy_entries(cache, delta, added)
    return True


def main(command: str) -> None:
    cache = Path(os.environ["SCCACHE_DIR"])
    temp = Path(os.environ["RUNNER_TEMP"])
    delta, manifest = temp / "pr-objects", temp / "main-objects.json"
    helper = temp / "helper-objects"
    if command == "prepare":
        prepare(cache, delta, manifest)
    elif command == "snapshot-helper":
        snapshot(cache, manifest)
    elif command == "merge-helper":
        merge(cache, helper)
    elif command in ("stage", "stage-helper"):
        if command == "stage-helper":
            delta = helper
        if stage(cache, delta, manifest, limit=512 * 1024 * 1024):
            with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as out:
                print("save=true", file=out)
    else:
        raise SystemExit(f"unknown cache command: {command}")


class CacheTests(unittest.TestCase):
    def test_no_publication_when_empty_or_over_budget(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache, delta, manifest = root / "main", root / "pr", root / "before.json"
            (cache / "1/2").mkdir(parents=True)
            (cache / "1/2" / ("12" * 32)).write_bytes(b"base")
            prepare(cache, delta, manifest)
            self.assertFalse(stage(cache, delta, manifest, limit=3))
            for suffix in ("a", "b"):
                (cache / "1/2" / ("12" + suffix * 62)).write_bytes(b"xx")
            self.assertFalse(stage(cache, delta, manifest, limit=3))
            self.assertFalse(delta.exists())

    def test_repeat_push_reuses_only_new_objects(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache, delta, manifest = root / "main", root / "pr", root / "before.json"
            base = Path("a/b") / ("ab" * 32)
            added = Path("a/b") / ("ab" * 31 + "cd")
            (cache / base).parent.mkdir(parents=True)
            (cache / base).write_bytes(b"base")
            prepare(cache, delta, manifest)
            (cache / added).write_bytes(b"new")
            (cache / "metadata").write_bytes(b"private")
            self.assertTrue(stage(cache, delta, manifest, limit=3))
            self.assertEqual([p.relative_to(delta) for p in delta.rglob("*") if p.is_file()], [added])
            fresh = root / "next"
            # A later main build may already have an object saved by the PR. Keep main's copy.
            (fresh / base).parent.mkdir(parents=True)
            (fresh / base).write_bytes(b"main")
            (delta / base).write_bytes(b"pr")
            prepare(fresh, delta, manifest)
            self.assertEqual((fresh / added).read_bytes(), b"new")
            self.assertEqual((fresh / base).read_bytes(), b"main")
            self.assertEqual((cache / base).read_bytes(), b"base")

            # On a split build, send only fresh helper output and keep the primary's original inventory.
            helper, primary = root / "helper", root / "primary"
            primary_manifest = root / "primary.json"
            copy_entries(cache, primary, {base})
            prepare(primary, delta, primary_manifest)
            snapshot(fresh, manifest)
            compiled = Path("a/b") / ("ab" * 31 + "ef")
            (fresh / compiled).write_bytes(b"obj")
            self.assertTrue(stage(fresh, helper, manifest, limit=3))
            self.assertEqual(objects(helper), {compiled})
            merge(primary, helper)
            self.assertEqual(objects(primary), {base, added, compiled})
            self.assertTrue(stage(primary, root / "combined", primary_manifest, limit=6))
            self.assertEqual(objects(root / "combined"), {added, compiled})


if __name__ == "__main__":
    if sys.argv[1:] == ["selftest"]:
        unittest.main(argv=sys.argv[:1])
    else:
        main(sys.argv[1])
