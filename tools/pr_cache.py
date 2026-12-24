"""CI compiler caches: exchange just the new sccache entries between runs, and choose GitHub caches to delete."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

DELTA_LIMIT = 512 * 1024 * 1024
MAIN_LIMIT = 1536 * 1024 * 1024  # SCCACHE_CACHE_SIZE of a push to main in landing.yml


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
    os.utime(manifest)  # stage_tested counts what the build touches from here on


def stage(cache: Path, delta: Path, manifest: Path, limit: int) -> bool:
    base = set(map(Path, json.loads(manifest.read_text(encoding="utf-8"))))
    added = objects(cache) - base
    size = sum((cache / entry).stat().st_size for entry in added)
    print(f"Compiler cache: {len(added)} new objects, {size} bytes")
    if not base or not 0 < size <= limit or delta.exists():
        return False
    copy_entries(cache, delta, added)
    return True


def stage_tested(cache: Path, tested: Path, manifest: Path, limit: int) -> bool:
    """Stage what a push of this same tree needs: the new objects this build used and the names of all it used."""
    base = set(map(Path, json.loads(manifest.read_text(encoding="utf-8"))))
    start = manifest.stat().st_mtime_ns
    # sccache sets an object's modification time on every hit.
    used = {entry for entry in objects(cache) if (cache / entry).stat().st_mtime_ns >= start}
    size = sum((cache / entry).stat().st_size for entry in used - base)
    print(f"Compiler cache: this build used {len(used)} objects, {len(used - base)} of them new, {size} bytes")
    if not base or not used or size > limit:
        return False
    copy_entries(cache, tested / "objects", used - base)
    tested.mkdir(parents=True, exist_ok=True)
    (tested / "used.json").write_text(json.dumps([p.as_posix() for p in used]), encoding="utf-8")
    return True


def seed(cache: Path, tested: Path, limit: int) -> None:
    """Bring main's cache to where building the tested tree would leave it, least recently used objects dropped."""
    if not objects(cache):
        raise SystemExit("no compiler cache to extend")
    merge(cache, tested / "objects")
    present = objects(cache)
    used = set(map(Path, json.loads((tested / "used.json").read_text(encoding="utf-8"))))
    for entry in used & present:
        os.utime(cache / entry)
    print(f"Compiler cache: {len(used & present)} of the {len(used)} objects the tested build used are present")
    size = sum(p.stat().st_size for p in cache.rglob("*") if p.is_file())
    dropped = 0
    for entry in sorted(present, key=lambda e: (cache / e).stat().st_mtime_ns):
        if size <= limit:
            break
        size -= (cache / entry).stat().st_size
        (cache / entry).unlink()
        dropped += 1
    print(f"Compiler cache: {dropped} old objects dropped, {size} bytes kept")


def stale_caches(caches: list[dict], open_prs: set[int], tip: str, own_save: str, now: datetime) -> list[dict]:
    """The GitHub caches nothing will restore again: a closed pull request's, all but two commits' compiler caches on
    main, and main's toolchains for a replaced Python or setup script. own_save is this run's '<commit>-<attempt>'."""
    pull = lambda c: re.fullmatch(r"refs/pull/(\d+)/merge", c["ref"])
    stale = [c for c in caches if (m := pull(c)) and int(m[1]) not in open_prs]
    on_main = [c for c in caches if c["ref"] == "refs/heads/main"]

    commit = lambda c: c["key"].split("-")[-2]
    compiler = [c for c in on_main if c["key"].startswith("sccache-engine-")]
    if any(c["key"].endswith(f"-{own_save}") for c in compiler):  # Nothing goes before this run's own save is listed.
        newest: dict[str, dict] = {}
        for c in sorted(compiler, key=lambda c: c["createdAt"]):
            newest[commit(c)] = c
        # Protect the tip of main from slow older pushes, then keep the most recent other commit.
        keep = sorted(newest.values(), key=lambda c: (commit(c) == tip, c["createdAt"]), reverse=True)[:2]
        stale += [c for c in compiler if c not in keep]

    # Runner images change Python gradually, so two toolchains can be in use at once.
    toolchains = sorted((c for c in on_main if c["key"].startswith("toolchain-engine-")),
                        key=lambda c: c["lastAccessedAt"])
    cutoff = (now - timedelta(days=2)).strftime("%Y-%m-%dT%H:%M:%S")  # GitHub's UTC format, so text order is time order
    stale += [c for c in toolchains[:-1] if c["lastAccessedAt"] < cutoff]
    return stale


def prune() -> None:
    def gh(*args: str) -> str:
        return subprocess.run(["gh", *args], stdout=subprocess.PIPE, encoding="utf-8", check=True).stdout
    caches = json.loads(gh("cache", "list", "--limit", "1000", "--json", "id,key,ref,createdAt,lastAccessedAt"))
    open_prs = {p["number"] for p in json.loads(gh("pr", "list", "--state", "open", "--limit", "1000", "--json",
                                                   "number"))}
    tip = gh("api", f"repos/{os.environ['GH_REPO']}/git/ref/heads/main", "--jq", ".object.sha").strip()
    own_save = f"{os.environ['GITHUB_SHA']}-{os.environ['GITHUB_RUN_ATTEMPT']}"
    for c in stale_caches(caches, open_prs, tip, own_save, datetime.now(timezone.utc)):
        print(f"delete {c['ref']} {c['key']}")
        gh("cache", "delete", str(c["id"]))


def main(command: str) -> None:
    if command == "prune":
        prune()
        return
    cache = Path(os.environ["SCCACHE_DIR"])
    temp = Path(os.environ["RUNNER_TEMP"])
    delta, manifest = temp / "pr-objects", temp / "main-objects.json"
    helper, tested = temp / "helper-objects", temp / "tested-tree"
    if command == "prepare":
        prepare(cache, delta, manifest)
    elif command == "snapshot-helper":
        snapshot(cache, manifest)
    elif command == "merge-helper":
        merge(cache, helper)
    elif command in ("stage", "stage-helper", "stage-tested"):
        if command == "stage-tested":
            save = stage_tested(cache, tested, manifest, DELTA_LIMIT)
        else:
            save = stage(cache, helper if command == "stage-helper" else delta, manifest, DELTA_LIMIT)
        if save:
            with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as out:
                print("save=true", file=out)
    elif command == "seed":
        seed(cache, tested, MAIN_LIMIT)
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

    def test_push_reuses_what_the_tested_build_used(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            names = {n: Path("a/b") / ("ab" * 31 + n) for n in ("00", "01", "02", "03")}
            old, hit, earlier, new = names.values()

            def add(cache, entry, age):
                (cache / entry).parent.mkdir(parents=True, exist_ok=True)
                (cache / entry).write_bytes(b"xx")
                stamp = time.time() - age
                os.utime(cache / entry, (stamp, stamp))

            pr, main_cache, previous = root / "pr", root / "main", root / "pr-objects"
            for cache in (pr, main_cache):
                add(cache, hit, 200)  # The oldest by date, but the tested build used it.
                add(cache, old, 100)
            add(previous, earlier, 50)
            manifest = root / "before.json"
            prepare(pr, previous, manifest)
            os.utime(pr / earlier, (1, 1))  # From an earlier push of the PR and not used by this build.
            for entry in (hit, new):
                add(pr, entry, -1)

            self.assertFalse(stage_tested(pr, root / "big", manifest, limit=1))
            self.assertFalse((root / "big").exists())
            tested = root / "tested"
            self.assertTrue(stage_tested(pr, tested, manifest, limit=2))
            self.assertEqual(objects(tested / "objects"), {new})

            seed(main_cache, tested, limit=4)
            self.assertEqual(objects(main_cache), {hit, new})
            with self.assertRaises(SystemExit):
                seed(root / "missing", tested, limit=4)

    def test_tested_build_without_new_objects_is_still_reusable(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache, entry = root / "cache", Path("a/b") / ("ab" * 32)
            (cache / entry).parent.mkdir(parents=True)
            (cache / entry).write_bytes(b"xx")
            prepare(cache, root / "none", root / "before.json")
            later = time.time() + 1
            os.utime(cache / entry, (later, later))
            self.assertTrue(stage_tested(cache, root / "tested", root / "before.json", limit=1))
            seed(cache, root / "tested", limit=2)
            self.assertEqual(objects(cache), {entry})

    def test_stale_caches(self):
        now = datetime(2026, 12, 24, tzinfo=timezone.utc)

        def cache(key, ref="refs/heads/main", day=24):
            stamp = f"2026-12-{day:02}T00:00:00.123456Z"
            return {"id": key + ref, "key": key, "ref": ref, "createdAt": stamp, "lastAccessedAt": stamp}
        engine = lambda sha, attempt=1, day=24: cache(f"sccache-engine-v1-hash-{sha}-{attempt}", day=day)
        stale = lambda caches, tip="c", own_save="c-2": [
            c["key"] for c in stale_caches(caches, {5}, tip, own_save, now)]

        compiler = [engine("a", day=20), engine("b", day=21), engine("c", 1, 22), engine("c", 2, 23)]
        self.assertEqual(stale(compiler), ["sccache-engine-v1-hash-a-1", "sccache-engine-v1-hash-c-1"])
        # A slow older push keeps the tip of main; nothing is deleted before this run's save is visible.
        self.assertEqual(stale([engine("c", day=20), engine("b", day=21), engine("a", day=22)],
                               own_save="a-1"),
                         ["sccache-engine-v1-hash-b-1"])
        self.assertEqual(stale(compiler, own_save="c-3"), [])

        pulls = [cache("pr-objects-4", "refs/pull/4/merge"), cache("toolchain-engine-x", "refs/pull/4/merge"),
                 cache("pr-objects-5", "refs/pull/5/merge", 1)]
        self.assertEqual(stale(pulls), ["pr-objects-4", "toolchain-engine-x"])
        self.assertEqual(stale([cache("toolchain-engine-new"), cache("toolchain-engine-also-used", day=23),
                                cache("toolchain-engine-old", day=17), cache("launcher-old", day=1)]),
                         ["toolchain-engine-old"])
        self.assertEqual(stale([cache("toolchain-engine-only", day=1)]), [])


if __name__ == "__main__":
    if sys.argv[1:] == ["selftest"]:
        unittest.main(argv=sys.argv[:1])
    else:
        main(sys.argv[1])
