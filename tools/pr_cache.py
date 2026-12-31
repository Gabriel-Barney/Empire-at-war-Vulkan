"""CI compiler caches: exchange just the new compiler cache entries between runs, and choose GitHub caches to delete."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
import hashlib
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
MAIN_LIMIT = 1024 * 1024 * 1024  # ccache max_size (1 GiB) of a push to main in landing.yml
HEX = frozenset("0123456789abcdef")
BASE32HEX = frozenset("0123456789abcdefghijklmnopqrstuv")
CCACHE_MAGIC = b"\xcc\xac"
CCACHE_ENTRY_MANIFEST = 1
TU_TIMINGS_NAME = "tu-timings.json"
TU_TIMINGS_HIT_THRESHOLD_MS = 250


def _is_object_name(name: str) -> bool:
    if not (16 <= len(name) <= 128):
        return False
    if set(name) <= HEX:
        return True
    return name[-1] in ("R", "M") and set(name[:-1]) <= BASE32HEX


def _scan_objects(directory: Path) -> dict[Path, tuple[int, int]]:
    """Scan two-level hex subdirectories via os.scandir, returning {rel_path: (st_mtime_ns, st_size)}.
    ccache (<h0>/<h1>/<38-hex> on 4.14+, <h0>/<h1>/<base32hex>[RM] on older 4.x) and sccache
    (<h0>/<h1>/<64-hex>) shard entries under two single-hex-digit directories. Exclude CACHEDIR.TAG,
    stats*, *.lock, tu-timings.json and other metadata files."""
    found: dict[Path, tuple[int, int]] = {}
    try:
        l1_it = os.scandir(directory)
    except OSError:
        return found
    with l1_it:
        for l1 in l1_it:
            if len(l1.name) != 1 or l1.name not in HEX:
                continue
            try:
                if not l1.is_dir(follow_symlinks=False):
                    continue
                l2_it = os.scandir(l1.path)
            except OSError:
                continue
            with l2_it:
                for l2 in l2_it:
                    if len(l2.name) != 1 or l2.name not in HEX:
                        continue
                    try:
                        if not l2.is_dir(follow_symlinks=False):
                            continue
                        obj_it = os.scandir(l2.path)
                    except OSError:
                        continue
                    with obj_it:
                        for entry in obj_it:
                            if not _is_object_name(entry.name):
                                continue
                            try:
                                if not entry.is_file(follow_symlinks=False):
                                    continue
                                st = entry.stat(follow_symlinks=False)
                            except OSError:
                                continue
                            found[Path(l1.name, l2.name, entry.name)] = (st.st_mtime_ns, st.st_size)
    return found


def objects(directory: Path) -> set[Path]:
    return set(_scan_objects(directory))


def is_manifest(path: Path) -> bool:
    """Return True if path is a mutable ccache manifest entry (magic 0xcc 0xac, entry type 1)."""
    try:
        with path.open("rb") as f:
            hdr = f.read(4)
    except OSError:
        return False
    return len(hdr) == 4 and hdr[:2] == CCACHE_MAGIC and hdr[3] == CCACHE_ENTRY_MANIFEST


def _file_digest(path: Path) -> str:
    return hashlib.blake2b(path.read_bytes(), digest_size=16).hexdigest()


def copy_entries(source: Path, dest: Path, entries: set[Path]) -> None:
    for entry in entries:
        target = dest / entry
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / entry, target)


def snapshot(cache: Path, manifest: Path) -> None:
    scanned = _scan_objects(cache)
    payload = {
        "version": 2,
        "objects": {p.as_posix(): [mtime_ns, size] for p, (mtime_ns, size) in sorted(scanned.items())},
    }
    manifest.write_text(json.dumps(payload, separators=(",", ":")), encoding="utf-8")
    print(f"Compiler cache: {len(scanned)} existing objects")


def _load_snapshot(manifest: Path) -> tuple[dict[Path, tuple[int, int] | None], dict[Path, str]]:
    data = json.loads(manifest.read_text(encoding="utf-8"))
    if isinstance(data, list):
        return {Path(p): None for p in data}, {}
    raw_objs = data.get("objects", {})
    if isinstance(raw_objs, dict):
        objs: dict[Path, tuple[int, int] | None] = {
            Path(k): (int(v[0]), int(v[1])) for k, v in raw_objs.items()
        }
    else:
        objs = {Path(p): None for p in raw_objs}
    manifests = {Path(k): str(v) for k, v in data.get("manifests", {}).items()}
    return objs, manifests


def _changed_objects_from_scan(
    cache: Path,
    current: dict[Path, tuple[int, int]],
    base: dict[Path, tuple[int, int] | None] | set[Path],
    base_manifests: dict[Path, str],
) -> set[Path]:
    base_map: dict[Path, tuple[int, int] | None] = base if isinstance(base, dict) else {p: None for p in base}
    changed: set[Path] = set()
    for rel, stat_pair in current.items():
        if rel not in base_map:
            changed.add(rel)
            continue
        prev_stat = base_map[rel]
        if prev_stat is not None and stat_pair == prev_stat:
            continue
        full = cache / rel
        if not is_manifest(full):
            continue
        if rel in base_manifests:
            if _file_digest(full) != base_manifests[rel]:
                changed.add(rel)
        else:
            changed.add(rel)
    return changed


def changed_objects(
    cache: Path,
    base: dict[Path, tuple[int, int] | None] | set[Path],
    base_manifests: dict[Path, str] | None = None,
) -> set[Path]:
    return _changed_objects_from_scan(cache, _scan_objects(cache), base, base_manifests or {})


def merge(cache: Path, delta: Path) -> None:
    present = _scan_objects(cache)
    extra = {
        rel for rel in _scan_objects(delta)
        if rel not in present or is_manifest(delta / rel)
    }
    copy_entries(delta, cache, extra)
    print(f"Compiler cache: {len(extra)} additional or updated objects restored from {delta.name}")


def merge_helpers(cache: Path, helper_root: Path) -> None:
    """Merge helper cache objects from a flat directory and/or per-shard subdirectories."""
    if not helper_root.is_dir():
        print(f"Compiler cache: no helper directory at {helper_root}")
        return
    merged_any = False
    if _scan_objects(helper_root):
        merge(cache, helper_root)
        merged_any = True
    for child in sorted(helper_root.iterdir()):
        if child.is_dir() and not child.is_symlink() and _scan_objects(child):
            merge(cache, child)
            merged_any = True
    if not merged_any:
        print(f"Compiler cache: 0 additional objects restored from {helper_root.name}")


def prepare(cache: Path, delta: Path, manifest: Path) -> None:
    snapshot(cache, manifest)
    merge(cache, delta)
    os.utime(manifest)  # stage_tested counts what the build touches from here on


def stage(cache: Path, delta: Path, manifest: Path, limit: int, allow_empty_base: bool = False) -> bool:
    base, base_manifests = _load_snapshot(manifest)
    current = _scan_objects(cache)
    added = _changed_objects_from_scan(cache, current, base, base_manifests)
    size = sum(current[entry][1] for entry in added)
    print(f"Compiler cache: {len(added)} new or updated objects, {size} bytes")
    if (not base and not allow_empty_base) or not 0 < size <= limit or delta.exists():
        return False
    copy_entries(cache, delta, added)
    return True


def parse_ninja_log_timings(ninja_log: Path) -> dict[str, int]:
    """Parse .ninja_log and return {normalized_obj_path: duration_ms} for .obj outputs (latest record wins)."""
    if not ninja_log.is_file():
        return {}
    lines = ninja_log.read_text(encoding="utf-8", errors="replace").splitlines()
    if not lines or not lines[0].startswith("# ninja log v"):
        return {}
    timings: dict[str, int] = {}
    for line in lines[1:]:
        parts = line.split("\t")
        if len(parts) < 4 or not parts[0].isdigit() or not parts[1].isdigit():
            continue
        out = parts[3].replace("\\", "/")
        if not out.endswith(".obj"):
            continue
        timings[out] = max(1, int(parts[1]) - int(parts[0]))
    return timings


def _load_tu_timings_file(path: Path) -> dict[str, int]:
    if not path.is_file():
        return {}
    try:
        raw = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    if not isinstance(raw, dict):
        return {}
    out: dict[str, int] = {}
    for k, v in raw.items():
        if isinstance(k, str) and isinstance(v, (int, float)) and v > 0:
            out[k.replace("\\", "/")] = max(1, int(round(v)))
    return out


def merge_tu_timings(
    existing: dict[str, int],
    fresh: dict[str, int],
    *,
    prune_missing: bool = False,
) -> dict[str, int]:
    """Merge fresh .ninja_log timings into existing compile timings without letting fast ccache hits
    (< TU_TIMINGS_HIT_THRESHOLD_MS) overwrite true historical compile durations."""
    merged: dict[str, int] = {} if prune_missing else dict(existing)
    for obj, ms in fresh.items():
        prev = existing.get(obj)
        if prev is None or ms >= TU_TIMINGS_HIT_THRESHOLD_MS or prev < TU_TIMINGS_HIT_THRESHOLD_MS:
            merged[obj] = ms
        else:
            merged[obj] = prev
    return merged


def save_tu_timings(cache: Path, ninja_log: Path, *, prune_missing: bool = True) -> int:
    """Update <cache>/tu-timings.json from ninja_log, returning the number of stored entries."""
    fresh = parse_ninja_log_timings(ninja_log)
    if not fresh:
        print(f"TU timings: no .obj entries found in {ninja_log}")
        return 0
    dest = cache / TU_TIMINGS_NAME
    existing = _load_tu_timings_file(dest)
    merged = merge_tu_timings(existing, fresh, prune_missing=prune_missing)
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_text(json.dumps(merged, separators=(",", ":"), sort_keys=True), encoding="utf-8")
    print(f"TU timings: saved {len(merged)} entries to {dest.name} ({dest.stat().st_size} bytes)")
    return len(merged)


def stage_tested(
    cache: Path,
    tested: Path,
    manifest: Path,
    limit: int,
    ninja_log: Path | None = None,
) -> bool:
    """Stage what a push of this same tree needs: the new/updated objects this build used and the names of all it used."""
    base, base_manifests = _load_snapshot(manifest)
    start = manifest.stat().st_mtime_ns
    # ccache and sccache update an object's modification time on every hit.
    current = _scan_objects(cache)
    used = {entry for entry, (mtime_ns, _) in current.items() if mtime_ns >= start}
    delta = used & _changed_objects_from_scan(cache, current, base, base_manifests)
    size = sum(current[entry][1] for entry in delta)
    print(f"Compiler cache: this build used {len(used)} objects, {len(delta)} of them new or updated, {size} bytes")
    if not base or not used or size > limit:
        return False
    copy_entries(cache, tested / "objects", delta)
    tested.mkdir(parents=True, exist_ok=True)
    (tested / "used.json").write_text(json.dumps(sorted(p.as_posix() for p in used)), encoding="utf-8")
    if ninja_log is not None and ninja_log.is_file():
        fresh = parse_ninja_log_timings(ninja_log)
        if fresh:
            existing = _load_tu_timings_file(cache / TU_TIMINGS_NAME)
            merged = merge_tu_timings(existing, fresh, prune_missing=False)
            (tested / TU_TIMINGS_NAME).write_text(
                json.dumps(merged, separators=(",", ":"), sort_keys=True), encoding="utf-8"
            )
    return True


def seed(cache: Path, tested: Path, limit: int) -> None:
    """Bring main's cache to where building the tested tree would leave it, least recently used objects dropped."""
    if not _scan_objects(cache):
        raise SystemExit("no compiler cache to extend")
    merge(cache, tested / "objects")
    tested_timings = tested / TU_TIMINGS_NAME
    if tested_timings.is_file():
        fresh = _load_tu_timings_file(tested_timings)
        if fresh:
            dest = cache / TU_TIMINGS_NAME
            merged = merge_tu_timings(_load_tu_timings_file(dest), fresh, prune_missing=False)
            dest.write_text(json.dumps(merged, separators=(",", ":"), sort_keys=True), encoding="utf-8")
    present = _scan_objects(cache)
    used = set(map(Path, json.loads((tested / "used.json").read_text(encoding="utf-8"))))
    present_used = used & present.keys()
    now_ns = time.time_ns()
    for entry in present_used:
        os.utime(cache / entry)
        present[entry] = (now_ns, present[entry][1])
    print(f"Compiler cache: {len(present_used)} of the {len(used)} objects the tested build used are present")
    size = sum(p.stat().st_size for p in cache.rglob("*") if p.is_file())
    dropped = 0
    for entry in sorted(present, key=lambda e: present[e][0]):
        if size <= limit:
            break
        size -= present[entry][1]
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
    ccache = [c for c in on_main if c["key"].startswith("ccache-engine-")]
    sccache = [c for c in on_main if c["key"].startswith("sccache-engine-")]
    active = ccache if any(c["key"].endswith(f"-{own_save}") for c in ccache) else (
        sccache if any(c["key"].endswith(f"-{own_save}") for c in sccache) else None
    )
    if active is not None:  # Nothing goes before this run's own save is listed.
        newest: dict[str, dict] = {}
        for c in sorted(active, key=lambda c: c["createdAt"]):
            newest[commit(c)] = c
        # Protect the tip of main from slow older pushes, then keep the most recent other commit.
        keep = sorted(newest.values(), key=lambda c: (commit(c) == tip, c["createdAt"]), reverse=True)[:2]
        stale += [c for c in active if c not in keep]
        if active is ccache:
            stale += sccache

    # Runner images change Python gradually, so two toolchains can be in use at once.
    # Keep the slim CI cache (toolchain-engine-ci-*) and full cache (toolchain-engine-*) as separate families
    # so activity on one never evicts the latest entry of the other.
    cutoff = (now - timedelta(days=2)).strftime("%Y-%m-%dT%H:%M:%S")  # GitHub's UTC format, so text order is time order
    slim_toolchains = sorted((c for c in on_main if c["key"].startswith("toolchain-engine-ci-")),
                             key=lambda c: c["lastAccessedAt"])
    full_toolchains = sorted(
        (c for c in on_main if c["key"].startswith("toolchain-engine-") and not c["key"].startswith("toolchain-engine-ci-")),
        key=lambda c: c["lastAccessedAt"],
    )
    stale += [c for c in slim_toolchains[:-1] if c["lastAccessedAt"] < cutoff]
    stale += [c for c in full_toolchains[:-1] if c["lastAccessedAt"] < cutoff]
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


def cache_dir() -> Path:
    value = os.environ.get("CCACHE_DIR") or os.environ.get("SCCACHE_DIR")
    if not value:
        raise SystemExit("CCACHE_DIR (or SCCACHE_DIR) must be set")
    return Path(value)


def restore_git_mtimes(target: Path, repo_root: Path | None = None) -> int:
    """Set each tracked file under `target` to its last-modifying git commit timestamp so Cargo sees stable mtimes
    across CI checkouts. On a merge commit (such as a GitHub PR merge candidate), files changed relative to `HEAD^1`
    keep their checkout mtime so edits on the branch are never backdated behind a newer `main` cache."""
    root = (Path(__file__).resolve().parent.parent if repo_root is None else repo_root).resolve()
    rel_target = target.as_posix().rstrip("/") or "."

    def git(*args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            ["git", "-c", "core.quotepath=off", *args],
            cwd=root,
            capture_output=True,
            encoding="utf-8",
            check=check,
        )

    tracked = {p for p in git("ls-files", "-z", "--", rel_target).stdout.split("\0") if p}
    if not tracked:
        print(f"restore-mtimes: no tracked files under {rel_target}")
        return 0

    keep_fresh: set[str] = set()
    if git("rev-parse", "--verify", "-q", "HEAD^2", check=False).returncode == 0:
        diff_out = git("diff", "--name-only", "--no-renames", "-z", "HEAD^1", "HEAD", "--", rel_target).stdout
        keep_fresh = {p for p in diff_out.split("\0") if p} & tracked

    remaining = tracked - keep_fresh
    restored = 0
    if remaining:
        current_ts: int | None = None
        log_out = git("log", "--format=COMMIT:%ct", "--name-only", "--no-renames", "--", rel_target).stdout
        for line in log_out.splitlines():
            if not line:
                continue
            if line.startswith("COMMIT:"):
                current_ts = int(line[7:])
                continue
            if current_ts is not None and line in remaining:
                full = root / line
                if full.is_file():
                    os.utime(full, (current_ts, current_ts))
                    restored += 1
                remaining.remove(line)
                if not remaining:
                    break

    note = f" ({len(keep_fresh)} merge-changed kept fresh)" if keep_fresh else ""
    print(f"restore-mtimes: restored {restored} file(s) under {rel_target}{note}")
    return restored


def main(command: str, args: list[str] | None = None) -> None:
    args = args or []
    if command == "prune":
        prune()
        return
    if command == "restore-mtimes":
        if len(args) > 1:
            raise SystemExit("restore-mtimes accepts at most one path")
        restore_git_mtimes(Path(args[0]) if args else Path("launcher"))
        return
    cache = cache_dir()
    if command == "has-objects":
        if not _scan_objects(cache):
            raise SystemExit(1)
        return
    if command == "save-tu-timings":
        if len(args) > 1:
            raise SystemExit("save-tu-timings accepts at most one .ninja_log path")
        save_tu_timings(cache, Path(args[0]) if args else Path("build/.ninja_log"))
        return
    if command in ("merge-helper", "merge-helpers") and args:
        if len(args) != 1:
            raise SystemExit(f"{command} accepts at most one directory path")
        target = Path(args[0])
        if command == "merge-helpers":
            merge_helpers(cache, target)
        else:
            merge(cache, target)
        return
    temp = Path(os.environ["RUNNER_TEMP"])
    delta, manifest = temp / "pr-objects", temp / "main-objects.json"
    helper, tested = temp / "helper-objects", temp / "tested-tree"
    if command == "prepare":
        prepare(cache, delta, manifest)
    elif command == "snapshot-helper":
        snapshot(cache, manifest)
    elif command == "merge-helper":
        merge(cache, helper)
    elif command == "merge-helpers":
        merge_helpers(cache, helper)
    elif command in ("stage", "stage-helper", "stage-tested"):
        if command == "stage-tested":
            default_log = Path("build/.ninja_log")
            save = stage_tested(cache, tested, manifest, DELTA_LIMIT, ninja_log=default_log if default_log.is_file() else None)
        elif command == "stage-helper":
            shard = os.environ.get("HELPER_SHARD", "").strip()
            helper_dest = helper / f"shard-{shard}" if shard else helper
            helper_dest.parent.mkdir(parents=True, exist_ok=True)
            save = stage(cache, helper_dest, manifest, DELTA_LIMIT, allow_empty_base=True)
        else:
            save = stage(cache, delta, manifest, DELTA_LIMIT)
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

    def test_stale_caches_separates_slim_and_full_toolchain_families(self):
        now = datetime(2026, 12, 24, tzinfo=timezone.utc)

        def cache(key, ref="refs/heads/main", day=24):
            stamp = f"2026-12-{day:02}T00:00:00.123456Z"
            return {"id": key + ref, "key": key, "ref": ref, "createdAt": stamp, "lastAccessedAt": stamp}
        stale = lambda caches: [c["key"] for c in stale_caches(caches, set(), "c", "c-1", now)]

        # A recent slim CI cache must never cause the sole older full cache to be pruned (or vice versa).
        self.assertEqual(
            stale([cache("toolchain-engine-ci-new", day=24), cache("toolchain-engine-full-only", day=1)]),
            [],
        )
        self.assertEqual(
            stale([cache("toolchain-engine-full-new", day=24), cache("toolchain-engine-ci-only", day=1)]),
            [],
        )
        # Within each family, entries older than 2 days behind a newer entry in the same family are pruned.
        self.assertEqual(
            stale([
                cache("toolchain-engine-ci-new", day=24),
                cache("toolchain-engine-ci-recent", day=23),
                cache("toolchain-engine-ci-old", day=17),
                cache("toolchain-engine-full-new", day=20),
                cache("toolchain-engine-full-old", day=10),
            ]),
            ["toolchain-engine-ci-old", "toolchain-engine-full-old"],
        )

    def test_stale_caches_ccache_and_legacy_sccache_cleanup(self):
        now = datetime(2026, 12, 24, tzinfo=timezone.utc)

        def cache(key, ref="refs/heads/main", day=24):
            stamp = f"2026-12-{day:02}T00:00:00.123456Z"
            return {"id": key + ref, "key": key, "ref": ref, "createdAt": stamp, "lastAccessedAt": stamp}
        cc = lambda sha, attempt=1, day=24: cache(f"ccache-engine-v1-hash-{sha}-{attempt}", day=day)
        sc = lambda sha, attempt=1, day=24: cache(f"sccache-engine-v1-hash-{sha}-{attempt}", day=day)
        stale = lambda caches, tip="c", own_save="c-2": [
            c["key"] for c in stale_caches(caches, set(), tip, own_save, now)]

        # Once a ccache-engine save is visible, keep 2 ccache commits (including tip) and prune all legacy sccache caches.
        mixed = [sc("old1", day=18), sc("old2", day=19), cc("a", day=20), cc("b", day=21), cc("c", 1, 22), cc("c", 2, 23)]
        self.assertEqual(
            stale(mixed),
            [
                "ccache-engine-v1-hash-a-1",
                "ccache-engine-v1-hash-c-1",
                "sccache-engine-v1-hash-old1-1",
                "sccache-engine-v1-hash-old2-1",
            ],
        )
        # Before this run's ccache save is listed, neither ccache nor legacy sccache entries are pruned.
        self.assertEqual(stale(mixed, own_save="c-3"), [])

    def test_objects_accepts_ccache_and_sccache_and_excludes_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ccache_hex = Path("1/e/d3026822e5c1bcd7c6362c53dc22bb4a7a5577")
            ccache_b32_r = Path("2/a/0123456789abcdefghijklmnopqrstuvR")
            ccache_b32_m = Path("3/b/0123456789abcdefghijklmnopqrstuvM")
            sccache_obj = Path("a/b") / ("ab" * 32)
            for rel in (
                ccache_hex,
                ccache_b32_r,
                ccache_b32_m,
                sccache_obj,
                Path("CACHEDIR.TAG"),
                Path("1/e/stats"),
                Path("1/e/stats.lock"),
                Path("1/e/0123456789abcdef.lock"),
                Path("1/e/short"),
                Path("1/e/0123456789abcdefghijklmnopqrstuvX"),
                Path("1/e/0123456789abcdefghijklmnopqrstuwR"),
                Path("1/e/ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ"),
                Path("z/e/d3026822e5c1bcd7c6362c53dc22bb4a7a5577"),
                Path("1/g/d3026822e5c1bcd7c6362c53dc22bb4a7a5577"),
            ):
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_bytes(b"x")
            self.assertEqual(objects(root), {ccache_hex, ccache_b32_r, ccache_b32_m, sccache_obj})

    def test_header_edit_mutates_ccache_manifest_in_place(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pr_cache = root / "pr-cache"
            main_cache = root / "main-cache"
            delta = root / "pr-delta"
            tested = root / "tested"
            manifest_snap = root / "before.json"

            # Entry type 0 = immutable result; entry type 1 = mutable manifest.
            manifest_entry = Path("1/e/d3026822e5c1bcd7c6362c53dc22bb4a7a5577")
            same_size_manifest = Path("1/d/abcdef0123456789abcdef0123456789abcdef")
            same_mtime_manifest = Path("1/c/fedcba9876543210fedcba9876543210fedcba")
            untouched_manifest = Path("1/f/0123456789abcdef0123456789abcdef012345")
            base_result = Path("2/a/11111111111111111111111111111111111111")
            new_result = Path("2/b/22222222222222222222222222222222222222")

            m_v1 = b"\xcc\xac\x01\x01manifest-main-v1"
            m_v2 = b"\xcc\xac\x01\x01manifest-pr-v2-after-header-edit"
            m_same_len_v1 = b"\xcc\xac\x01\x01manifest-len-aaaa"
            m_same_len_v2 = b"\xcc\xac\x01\x01manifest-len-bbbb"
            m_same_ts_v1 = b"\xcc\xac\x01\x01manifest-ts-v1"
            m_same_ts_v2 = b"\xcc\xac\x01\x01manifest-ts-v2-longer"
            m_static = b"\xcc\xac\x01\x01manifest-unchanged"
            r_base_main = b"\xcc\xac\x01\x00result-main"
            r_base_tamper = b"\xcc\xac\x01\x00result-tamper"
            r_new = b"\xcc\xac\x01\x00result-new"

            for cache in (pr_cache, main_cache):
                for rel, data in (
                    (manifest_entry, m_v1),
                    (same_size_manifest, m_same_len_v1),
                    (same_mtime_manifest, m_same_ts_v1),
                    (untouched_manifest, m_static),
                    (base_result, r_base_main),
                ):
                    (cache / rel).parent.mkdir(parents=True, exist_ok=True)
                    (cache / rel).write_bytes(data)

            orig_ts_ns = (pr_cache / same_mtime_manifest).stat().st_mtime_ns
            prepare(pr_cache, root / "no-prev", manifest_snap)

            # Simulate header edit: ccache updates manifest_entry (size+mtime), same_size_manifest (mtime only,
            # identical size), same_mtime_manifest (size only, identical mtime), writes new_result, and touches
            # base_result (cache hit on immutable result). untouched_manifest is untouched.
            later = time.time() + 1
            (pr_cache / manifest_entry).write_bytes(m_v2)
            os.utime(pr_cache / manifest_entry, (later, later))
            (pr_cache / same_size_manifest).write_bytes(m_same_len_v2)
            os.utime(pr_cache / same_size_manifest, (later, later))
            (pr_cache / same_mtime_manifest).write_bytes(m_same_ts_v2)
            os.utime(pr_cache / same_mtime_manifest, ns=(orig_ts_ns, orig_ts_ns))
            (pr_cache / new_result).parent.mkdir(parents=True, exist_ok=True)
            (pr_cache / new_result).write_bytes(r_new)
            os.utime(pr_cache / new_result, (later, later))
            os.utime(pr_cache / base_result, (later, later))

            self.assertTrue(is_manifest(pr_cache / manifest_entry))
            self.assertFalse(is_manifest(pr_cache / new_result))

            # stage() must include all three mutated manifests + new_result, NOT untouched_manifest or base_result.
            self.assertTrue(stage(pr_cache, delta, manifest_snap, limit=1024))
            self.assertEqual(
                objects(delta),
                {manifest_entry, same_size_manifest, same_mtime_manifest, new_result},
            )
            self.assertEqual((delta / manifest_entry).read_bytes(), m_v2)
            self.assertEqual((delta / same_size_manifest).read_bytes(), m_same_len_v2)
            self.assertEqual((delta / same_mtime_manifest).read_bytes(), m_same_ts_v2)

            # stage_tested() copies used new/updated entries while listing all touched entries in used.json.
            self.assertTrue(stage_tested(pr_cache, tested, manifest_snap, limit=1024))
            self.assertEqual(objects(tested / "objects"), {manifest_entry, same_size_manifest, new_result})
            used = set(map(Path, json.loads((tested / "used.json").read_text(encoding="utf-8"))))
            self.assertEqual(used, {manifest_entry, same_size_manifest, base_result, new_result})

            # Add an immutable result collision to delta; merge/merge_helpers/seed must overwrite manifests
            # while never overwriting existing immutable results.
            (delta / base_result).parent.mkdir(parents=True, exist_ok=True)
            (delta / base_result).write_bytes(r_base_tamper)

            helper_dst = root / "helper-dst"
            copy_entries(main_cache, helper_dst, objects(main_cache))
            shard_root = root / "shard-root"
            copy_entries(delta, shard_root / "shard-1", objects(delta))
            merge_helpers(helper_dst, shard_root)
            self.assertEqual((helper_dst / manifest_entry).read_bytes(), m_v2)
            self.assertEqual((helper_dst / same_size_manifest).read_bytes(), m_same_len_v2)
            self.assertEqual((helper_dst / same_mtime_manifest).read_bytes(), m_same_ts_v2)
            self.assertEqual((helper_dst / new_result).read_bytes(), r_new)
            self.assertEqual((helper_dst / base_result).read_bytes(), r_base_main)

            # seed() on main_cache updates the manifests in place and adds new_result.
            (tested / "objects" / base_result).parent.mkdir(parents=True, exist_ok=True)
            (tested / "objects" / base_result).write_bytes(r_base_tamper)
            seed(main_cache, tested, limit=4096)
            self.assertEqual((main_cache / manifest_entry).read_bytes(), m_v2)
            self.assertEqual((main_cache / same_size_manifest).read_bytes(), m_same_len_v2)
            self.assertEqual((main_cache / new_result).read_bytes(), r_new)
            self.assertEqual((main_cache / base_result).read_bytes(), r_base_main)

            # Legacy JSON list and v1 digest snapshot formats still load cleanly.
            legacy_snap = root / "legacy.json"
            legacy_snap.write_text(json.dumps([base_result.as_posix()]), encoding="utf-8")
            objs, manifests = _load_snapshot(legacy_snap)
            self.assertEqual(set(objs), {base_result})
            self.assertEqual(manifests, {})

            v1_snap = root / "v1.json"
            v1_snap.write_text(
                json.dumps({
                    "objects": [untouched_manifest.as_posix()],
                    "manifests": {untouched_manifest.as_posix(): _file_digest(pr_cache / untouched_manifest)},
                }),
                encoding="utf-8",
            )
            v1_objs, v1_manifests = _load_snapshot(v1_snap)
            self.assertNotIn(untouched_manifest, changed_objects(pr_cache, v1_objs, v1_manifests))

    def test_tu_timings_save_merge_and_seed_preservation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "cache"
            cache.mkdir()
            log1 = root / "run1.ninja_log"
            log1.write_text(
                "# ninja log v7\n"
                "0\t4500\t1\tengine\\sim\\a.cpp.obj\th1\n"
                "100\t900\t1\tengine/core/b.cpp.obj\th2\n"
                "0\t120\t1\tengine/core/tiny.cpp.obj\th3\n"
                "0\t2000\t1\tbin/alamo_game.exe\th4\n",
                encoding="utf-8",
            )
            self.assertEqual(save_tu_timings(cache, log1), 3)
            timings = json.loads((cache / TU_TIMINGS_NAME).read_text(encoding="utf-8"))
            self.assertEqual(timings, {
                "engine/core/b.cpp.obj": 800,
                "engine/core/tiny.cpp.obj": 120,
                "engine/sim/a.cpp.obj": 4500,
            })

            # Warm build: a.cpp.obj is a 35ms ccache hit (must preserve 4500ms); b.cpp.obj recompiled in 1400ms;
            # tiny.cpp.obj dropped from build -> pruned; c.cpp.obj is newly added.
            log2 = root / "run2.ninja_log"
            log2.write_text(
                "# ninja log v7\n"
                "0\t35\t2\tengine/sim/a.cpp.obj\th1\n"
                "0\t1400\t2\tengine/core/b.cpp.obj\th2\n"
                "0\t3200\t2\tengine/new/c.cpp.obj\th5\n",
                encoding="utf-8",
            )
            self.assertEqual(save_tu_timings(cache, log2), 3)
            timings2 = json.loads((cache / TU_TIMINGS_NAME).read_text(encoding="utf-8"))
            self.assertEqual(timings2, {
                "engine/core/b.cpp.obj": 1400,
                "engine/new/c.cpp.obj": 3200,
                "engine/sim/a.cpp.obj": 4500,
            })
            # tu-timings.json is never mistaken for a cache object.
            self.assertEqual(objects(cache), set())

            # stage_tested + seed preserves existing tu-timings.json and merges newly compiled TUs even when LRU evicts.
            obj_a = Path("a/b") / ("ab" * 32)
            obj_b = Path("a/b") / ("ab" * 31 + "cd")
            old = time.time() - 10
            for p, data in ((obj_a, b"x" * 10), (obj_b, b"y" * 10)):
                (cache / p).parent.mkdir(parents=True, exist_ok=True)
                (cache / p).write_bytes(data)
                os.utime(cache / p, (old, old))
            snap = root / "snap.json"
            prepare(cache, root / "no-delta", snap)
            later = time.time() + 1
            os.utime(cache / obj_a, (later, later))
            pr_log = root / "pr.ninja_log"
            pr_log.write_text(
                "# ninja log v7\n"
                "0\t40\t3\tengine/sim/a.cpp.obj\th1\n"
                "0\t2750\t3\tengine/pr/d.cpp.obj\th6\n",
                encoding="utf-8",
            )
            tested = root / "tested"
            self.assertTrue(stage_tested(cache, tested, snap, limit=1024, ninja_log=pr_log))
            self.assertTrue((tested / TU_TIMINGS_NAME).is_file())

            # Tight limit evicts unused obj_b, keeps used obj_a AND preserves/merges tu-timings.json.
            seed(cache, tested, limit=(tested / TU_TIMINGS_NAME).stat().st_size + 10)
            self.assertEqual(objects(cache), {obj_a})
            self.assertTrue((cache / TU_TIMINGS_NAME).is_file())
            seeded = json.loads((cache / TU_TIMINGS_NAME).read_text(encoding="utf-8"))
            self.assertEqual(seeded["engine/sim/a.cpp.obj"], 4500)
            self.assertEqual(seeded["engine/pr/d.cpp.obj"], 2750)

    def test_stage_helper_with_shard_env_and_merge_helpers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            helper_cache = root / "helper-cache"
            primary_cache = root / "primary-cache"
            runner_temp = root / "runner-temp"
            gh_output = root / "github-output.txt"
            runner_temp.mkdir()

            manifest_entry = Path("1/e/d3026822e5c1bcd7c6362c53dc22bb4a7a5577")
            new_result = Path("2/f/0123456789abcdef0123456789abcdef012345")
            m_v1 = b"\xcc\xac\x01\x01manifest-base"
            m_v2 = b"\xcc\xac\x01\x01manifest-shard-2"
            r_new = b"\xcc\xac\x01\x00result-shard-2"

            for cache in (helper_cache, primary_cache):
                (cache / manifest_entry).parent.mkdir(parents=True, exist_ok=True)
                (cache / manifest_entry).write_bytes(m_v1)

            env_keys = ("CCACHE_DIR", "SCCACHE_DIR", "RUNNER_TEMP", "GITHUB_OUTPUT", "HELPER_SHARD")
            saved = {k: os.environ.get(k) for k in env_keys}
            try:
                os.environ.pop("SCCACHE_DIR", None)
                os.environ["CCACHE_DIR"] = str(helper_cache)
                os.environ["RUNNER_TEMP"] = str(runner_temp)
                os.environ["GITHUB_OUTPUT"] = str(gh_output)
                os.environ["HELPER_SHARD"] = "2"

                main("snapshot-helper")
                (helper_cache / manifest_entry).write_bytes(m_v2)
                (helper_cache / new_result).parent.mkdir(parents=True, exist_ok=True)
                (helper_cache / new_result).write_bytes(r_new)

                main("stage-helper")
                shard_dir = runner_temp / "helper-objects" / "shard-2"
                self.assertTrue(shard_dir.is_dir())
                self.assertEqual(objects(shard_dir), {manifest_entry, new_result})
                self.assertIn("save=true", gh_output.read_text(encoding="utf-8"))

                # Primary imports helper shards via merge-helpers.
                os.environ["CCACHE_DIR"] = str(primary_cache)
                os.environ.pop("HELPER_SHARD", None)
                main("merge-helpers")
                self.assertEqual(objects(primary_cache), {manifest_entry, new_result})
                self.assertEqual((primary_cache / manifest_entry).read_bytes(), m_v2)
                self.assertEqual((primary_cache / new_result).read_bytes(), r_new)
            finally:
                for k, v in saved.items():
                    if v is None:
                        os.environ.pop(k, None)
                    else:
                        os.environ[k] = v

    def test_stage_allow_empty_base_for_affected_helper(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache, delta, manifest = root / "helper-cache", root / "helper-out", root / "before.json"
            cache.mkdir()
            snapshot(cache, manifest)
            compiled = Path("1/e/d3026822e5c1bcd7c6362c53dc22bb4a7a5577")
            (cache / compiled).parent.mkdir(parents=True)
            (cache / compiled).write_bytes(b"obj")
            # Primary PR stage refuses when base is empty; helper stage opts in with allow_empty_base=True.
            self.assertFalse(stage(cache, delta, manifest, limit=10))
            self.assertFalse(delta.exists())
            self.assertTrue(stage(cache, delta, manifest, limit=10, allow_empty_base=True))
            self.assertEqual(objects(delta), {compiled})

    def test_merge_helpers_multi_shard_and_flat(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "cache"
            helper_root = root / "helper-objects"
            existing = Path("1/e/d3026822e5c1bcd7c6362c53dc22bb4a7a5577")
            from_shard1 = Path("2/f/0123456789abcdef0123456789abcdef012345")
            from_shard2 = Path("a/b") / ("ab" * 32)
            for path, data in (
                (cache / existing, b"existing"),
                (helper_root / "shard-1" / existing, b"overwrite-attempt"),
                (helper_root / "shard-1" / from_shard1, b"s1"),
                (helper_root / "shard-2" / from_shard2, b"s2"),
                (helper_root / "shard-2" / from_shard1, b"s2-dup"),
            ):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)

            merge_helpers(cache, helper_root)
            self.assertEqual(objects(cache), {existing, from_shard1, from_shard2})
            self.assertEqual((cache / existing).read_bytes(), b"existing")
            self.assertEqual((cache / from_shard1).read_bytes(), b"s1")
            self.assertEqual((cache / from_shard2).read_bytes(), b"s2")

            # Also supports flat helper directory layout.
            flat = root / "flat-helper"
            flat_obj = Path("c/d/fedcba9876543210fedcba9876543210fedcba")
            (flat / flat_obj).parent.mkdir(parents=True)
            (flat / flat_obj).write_bytes(b"flat")
            merge_helpers(cache, flat)
            self.assertEqual(objects(cache), {existing, from_shard1, from_shard2, flat_obj})
            self.assertEqual((cache / flat_obj).read_bytes(), b"flat")

    def test_cache_dir_env_and_cli_merge_helpers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cc_dir, sc_dir, shards = root / "cc", root / "sc", root / "shards"
            obj = Path("1/e/d3026822e5c1bcd7c6362c53dc22bb4a7a5577")
            (shards / "shard-a" / obj).parent.mkdir(parents=True)
            (shards / "shard-a" / obj).write_bytes(b"data")
            saved = {k: os.environ.get(k) for k in ("CCACHE_DIR", "SCCACHE_DIR")}
            try:
                os.environ.pop("CCACHE_DIR", None)
                os.environ["SCCACHE_DIR"] = str(sc_dir)
                self.assertEqual(cache_dir(), sc_dir)
                os.environ["CCACHE_DIR"] = str(cc_dir)
                self.assertEqual(cache_dir(), cc_dir)
                (cc_dir / "0" / "0").mkdir(parents=True)
                (cc_dir / "0" / "0" / "stats").write_bytes(b"stats")
                with self.assertRaises(SystemExit) as ctx:
                    main("has-objects")
                self.assertEqual(ctx.exception.code, 1)
                main("merge-helpers", [str(shards)])
                self.assertEqual(objects(cc_dir), {obj})
                main("has-objects")
            finally:
                for k, v in saved.items():
                    if v is None:
                        os.environ.pop(k, None)
                    else:
                        os.environ[k] = v

    def test_restore_git_mtimes_linear_and_pr_merge_commit(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            def git(*args: str, ts: int | None = None) -> None:
                env = dict(os.environ)
                env.update({"GIT_AUTHOR_NAME": "Test", "GIT_AUTHOR_EMAIL": "t@example.invalid",
                            "GIT_COMMITTER_NAME": "Test", "GIT_COMMITTER_EMAIL": "t@example.invalid"})
                if ts is not None:
                    env["GIT_AUTHOR_DATE"] = f"{ts} +0000"
                    env["GIT_COMMITTER_DATE"] = f"{ts} +0000"
                subprocess.run(["git", *args], cwd=repo, env=env, capture_output=True, text=True, check=True)

            git("init", "-b", "main")
            (repo / "launcher" / "src").mkdir(parents=True)
            (repo / "launcher" / "Cargo.toml").write_text("v1\n", encoding="utf-8")
            (repo / "launcher" / "src" / "a.rs").write_text("fn a() {}\n", encoding="utf-8")
            (repo / "launcher" / "src" / "b.rs").write_text("fn b() {}\n", encoding="utf-8")
            git("add", "launcher")
            git("commit", "-m", "initial", ts=1700000100)

            (repo / "launcher" / "src" / "b.rs").write_text("fn b() { /* v2 */ }\n", encoding="utf-8")
            git("add", "launcher/src/b.rs")
            git("commit", "-m", "update b", ts=1700000200)

            # Simulate fresh checkout timestamps (now) on all files.
            fresh = 1790000000
            for rel in ("launcher/Cargo.toml", "launcher/src/a.rs", "launcher/src/b.rs"):
                os.utime(repo / rel, (fresh, fresh))

            self.assertEqual(restore_git_mtimes(Path("launcher"), repo), 3)
            self.assertEqual(int((repo / "launcher" / "Cargo.toml").stat().st_mtime), 1700000100)
            self.assertEqual(int((repo / "launcher" / "src" / "a.rs").stat().st_mtime), 1700000100)
            self.assertEqual(int((repo / "launcher" / "src" / "b.rs").stat().st_mtime), 1700000200)

            # Simulate a PR branch committed BEFORE a newer main commit, merged into main.
            git("checkout", "-b", "pr", "HEAD~1")
            (repo / "launcher" / "src" / "a.rs").write_text("fn a() { /* pr */ }\n", encoding="utf-8")
            git("add", "launcher/src/a.rs")
            git("commit", "-m", "pr edit a", ts=1700000150)

            git("checkout", "main")
            git("merge", "--no-ff", "pr", "-m", "merge pr", ts=1700000500)
            for rel in ("launcher/Cargo.toml", "launcher/src/a.rs", "launcher/src/b.rs"):
                os.utime(repo / rel, (fresh, fresh))

            # Unchanged Cargo.toml and b.rs get their main commit timestamps; PR-edited a.rs stays fresh.
            self.assertEqual(restore_git_mtimes(Path("launcher"), repo), 2)
            self.assertEqual(int((repo / "launcher" / "Cargo.toml").stat().st_mtime), 1700000100)
            self.assertEqual(int((repo / "launcher" / "src" / "b.rs").stat().st_mtime), 1700000200)
            self.assertEqual(int((repo / "launcher" / "src" / "a.rs").stat().st_mtime), fresh)


if __name__ == "__main__":
    if sys.argv[1:] == ["selftest"]:
        unittest.main(argv=sys.argv[:1])
    else:
        main(sys.argv[1], sys.argv[2:])
