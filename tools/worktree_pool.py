#!/usr/bin/env python3
"""A few permanent worktrees that keep their build trees: dev.cmd worktree (docs/DEVELOPMENT.md "Worktree pool").

  dev.cmd worktree take BRANCH [--for TASK]   switch a free pool worktree to BRANCH and print its path. A new branch
                                              starts at origin/main; a branch taken again returns the same worktree
  dev.cmd worktree release [N]                give worktree N back (default: the one the command runs in)
  dev.cmd worktree status                     the pool and which task holds each worktree
  dev.cmd worktree audit                      read-only: every worktree whose pull request has merged and that holds no
                                              unsaved work, with the junctions to unlink before it is deleted
  worktree_pool.py selftest                   this script's own unit tests (CTest alamo_worktree_pool_selftest)

The worktrees are .claude\\worktrees\\pool-1 to pool-6 of the main checkout, made when they are first needed. A worktree
with uncommitted changes, or with commits that are neither pushed nor merged, is never switched or released. When every
worktree is held, take reuses one whose pull request has merged. Standard library only, plus git and gh.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import datetime
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # python -I leaves the script's folder off sys.path

ROOT = Path(__file__).resolve().parent.parent
SIZE = 6
CREATION_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)


class PoolError(Exception):
    pass


def git(where: Path, *args: str) -> str:
    p = subprocess.run(["git", "-c", "core.quotepath=false", "-C", str(where), *args], capture_output=True,
                       encoding="utf-8", errors="replace", stdin=subprocess.DEVNULL, creationflags=CREATION_FLAGS)
    if p.returncode:
        raise PoolError(f"git {args[0]} in {where} failed: {p.stderr.strip() or p.stdout.strip()}")
    return p.stdout.rstrip()


def merged_pr(sha: str) -> int | None:
    """The merged pull request whose head was exactly sha. A squash merge leaves no trace of the head in main."""
    p = subprocess.run(["gh", "api", f"repos/{{owner}}/{{repo}}/commits/{sha}/pulls"], cwd=ROOT, capture_output=True,
                       encoding="utf-8", errors="replace", stdin=subprocess.DEVNULL, creationflags=CREATION_FLAGS)
    if p.returncode:  # also a commit GitHub has never seen
        return None
    return next((pr["number"] for pr in json.loads(p.stdout) if pr["merged_at"] and pr["head"]["sha"] == sha), None)


def is_junction(path: Path) -> bool:
    try:
        return os.lstat(path).st_reparse_tag == 0xA0000003  # IO_REPARSE_TAG_MOUNT_POINT
    except OSError:
        return False


def link_toolchain(main: Path, tree: Path) -> None:
    """Joins what git does not check out: each toolchain folder and extracted\\ by junction, dev.local.cmd by copy."""
    import _winapi
    folders = [Path("toolchain", d.name) for d in (main / "toolchain").iterdir() if d.is_dir()]
    for rel in [*folders, Path("extracted")]:
        if (main / rel).is_dir() and not os.path.lexists(tree / rel):
            _winapi.CreateJunction(str(main / rel), str(tree / rel))
    if (main / "dev.local.cmd").is_file():
        shutil.copy2(main / "dev.local.cmd", tree)


class Pool:
    def __init__(self, main: Path, merged=merged_pr):
        self.main, self.merged = main, merged

    def path(self, n: int) -> Path:
        return self.main / ".claude" / "worktrees" / f"pool-{n}"

    def trees(self) -> list[int]:
        return [n for n in range(1, SIZE + 1) if (self.path(n) / ".git").exists()]

    def record(self, n: int) -> Path:
        """In the worktree's own git folder, so cleaning build\\ keeps it and removing the worktree removes it."""
        return Path(git(self.path(n), "rev-parse", "--absolute-git-dir")) / "pool-holder.json"

    def holder(self, n: int) -> dict | None:
        try:
            return json.loads(self.record(n).read_text(encoding="utf-8"))
        except FileNotFoundError:
            return None

    def unsaved(self, tree: Path) -> str | None:
        """Why switching this worktree could lose work, or None."""
        if git(tree, "status", "--porcelain"):
            return "it has uncommitted changes"
        count = int(git(tree, "rev-list", "--count", "HEAD", "--not", "--remotes"))
        if count and not self.merged(git(tree, "rev-parse", "HEAD")):
            return f"it has {count} commit(s) that are neither pushed nor merged"
        return None

    def cost(self, n: int, target: str) -> tuple[bool, int]:
        """What switching worktree n to target costs: one without a build last, then by the files that differ."""
        tree = self.path(n)
        built = (tree / "build" / ".ninja_log").is_file()
        return not built, len(git(tree, "diff", "--name-only", "HEAD", target).splitlines())

    def choose(self, target: str) -> int:
        trees = self.trees()
        free = [n for n in trees if not self.holder(n) and not self.unsaved(self.path(n))]
        if free:
            return min(free, key=lambda n: self.cost(n, target))
        if len(trees) < SIZE:
            n = next(n for n in range(1, SIZE + 1) if n not in trees)
            git(self.main, "worktree", "add", "--detach", str(self.path(n)), target)
            return n
        for n in trees:
            tree = self.path(n)
            if self.holder(n) and not self.unsaved(tree) and self.merged(git(tree, "rev-parse", "HEAD")):
                return n
        raise PoolError("every pool worktree is in use. Release one that is finished:\n" + "\n".join(self.lines()))

    def take(self, branch: str, task: str) -> Path:
        n = next((n for n in self.trees() if git(self.path(n), "branch", "--show-current") == branch), None)
        if n is None:
            git(self.main, "fetch", "-q", "origin")
            local = git(self.main, "for-each-ref", "--format=%(refname:short)", f"refs/heads/{branch}")
            remote = git(self.main, "for-each-ref", "--format=%(refname:short)", f"refs/remotes/origin/{branch}")
            target = local or remote or "origin/main"
            n = self.choose(target)
            create = [] if local else ["--track" if remote else "--no-track", "-c"]
            git(self.path(n), "switch", "-q", *create, branch, *([] if local else [target]))
        link_toolchain(self.main, self.path(n))
        held = {"branch": branch, "task": task or branch,
                "since": datetime.datetime.now().isoformat(timespec="minutes")}
        self.record(n).write_text(json.dumps(held), encoding="utf-8")
        return self.path(n)

    def release(self, n: int) -> None:
        if n not in self.trees():
            raise PoolError(f"there is no pool worktree {n}")
        if why := self.unsaved(self.path(n)):
            raise PoolError(f"pool-{n} stays held: {why}")
        git(self.path(n), "switch", "-q", "--detach")  # another worktree may now check the branch out
        self.record(n).unlink(missing_ok=True)

    def lines(self) -> list[str]:
        out = []
        for n in self.trees():
            h, tree = self.holder(n), self.path(n)
            who = f"held by {h['task']} (branch {h['branch']}) since {h['since']}" if h else "free"
            why = self.unsaved(tree)
            out.append(f"pool-{n}: {who}, at {git(tree, 'log', '-1', '--format=%h %cs')}" + (f"; {why}" if why else ""))
        return out


def junctions(tree: Path) -> list[Path]:
    """Every junction in the worktree, without entering one."""
    found, todo = [], [tree]
    while todo:
        with os.scandir(todo.pop()) as entries:
            for e in entries:
                if is_junction(Path(e.path)):
                    found.append(Path(e.path))
                elif e.is_dir(follow_symlinks=False):
                    todo.append(Path(e.path))
    return found


def audit(pool: Pool) -> list[str]:
    """The worktrees that can go: the pull request of their exact commit has merged and nothing in them is unsaved."""
    listed = [dict(line.partition(" ")[::2] for line in block.splitlines())
              for block in git(pool.main, "worktree", "list", "--porcelain").split("\n\n") if block]
    paths = [Path(b["worktree"]) for b in listed]
    pooled = [pool.path(n) for n in pool.trees()]
    others = [b for b, t in zip(listed[1:], paths[1:]) if t.is_dir() and t not in pooled]
    with ThreadPoolExecutor(8) as threads:
        prs = list(threads.map(lambda b: pool.merged(b["HEAD"]), others))
    out = []
    for b, pr in zip(others, prs):
        tree = Path(b["worktree"])
        nested = any(tree in t.parents for t in paths)
        if not pr or nested or "locked" in b or git(tree, "status", "--porcelain"):
            continue
        used = max(p.stat().st_mtime for p in (tree / "build" / "logs", tree / ".git") if p.exists())
        links = ", ".join(str(p.relative_to(tree)) for p in junctions(tree)) or "nothing"
        out.append(f"{tree}\n  #{pr} merged, last used {datetime.date.fromtimestamp(used)}; unlink first: {links}")
    return [*out, f"{len(out)} worktree(s) can go; {len(others) - len(out)} kept (not merged at their exact commit, "
                  "uncommitted changes, locked, or another worktree inside)"]


def main(argv: list[str]) -> int:
    if argv == ["selftest"]:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
        return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1
    import test_slots
    p = argparse.ArgumentParser(prog="dev.cmd worktree", description="Permanent worktrees that keep their build trees.")
    commands = p.add_subparsers(dest="command", required=True)
    take = commands.add_parser("take", help="switch a free worktree to a branch and print its path")
    take.add_argument("branch")
    take.add_argument("--for", dest="task", default="", help="what holds it (default: the branch)")
    release = commands.add_parser("release", help="give a worktree back")
    release.add_argument("n", nargs="?", type=int, help="default: the worktree the command runs in")
    commands.add_parser("status", help="list the pool and its holders")
    commands.add_parser("audit", help="list the merged worktrees that can be deleted")
    a = p.parse_args(argv)
    turn = None
    try:
        pool = Pool(Path(git(ROOT, "worktree", "list", "--porcelain").splitlines()[0].partition(" ")[2]))
        if a.command == "audit":
            print("\n".join(audit(pool)), flush=True)
            return 0
        folder = os.path.join(test_slots.slot_dir(), "worktree-pool")
        os.makedirs(folder, exist_ok=True)
        turn = test_slots.acquire(f"dev.cmd worktree {a.command}", folder, 1, what="its turn at the worktree pool",
                                  source="")
        if a.command == "take":
            tree = pool.take(a.branch, a.task)
            print(f"{tree}\nWork there on branch {a.branch}. After the merge, run dev.cmd worktree release there", flush=True)
        elif a.command == "release":
            n = a.n or next((n for n in pool.trees() if pool.path(n).resolve() == ROOT), None)
            if n is None:
                raise PoolError("this checkout is not a pool worktree; name one: dev.cmd worktree release N")
            pool.release(n)
            print(f"pool-{n} is free", flush=True)
        else:
            print("\n".join(pool.lines()) or f"no pool worktree yet; take makes up to {SIZE}", flush=True)
    except PoolError as e:
        print(f"error: {e}", flush=True)
        return 1
    finally:
        if turn:
            turn.release()
    return 0


# ------------------------------------------------------------------------------------------------- self-test

class _Tests(unittest.TestCase):
    """A main checkout with a toolchain and an origin of its own, in a temporary folder."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(folder.cleanup)
        self.addCleanup(self.unlink)  # runs first, so the cleanup above meets no junction
        identity = {f"GIT_{role}_{key}": "t@example.invalid"
                    for role in ("AUTHOR", "COMMITTER") for key in ("NAME", "EMAIL")}
        env = mock.patch.dict(os.environ, identity)
        env.start()
        self.addCleanup(env.stop)
        base = Path(folder.name).resolve()
        self.main, self.landed = base / "main", set()
        git(base, "init", "-q", "--bare", "-b", "main", str(base / "origin"))
        git(base, "init", "-q", "-b", "main", str(self.main))
        (self.main / "toolchain" / "llvm").mkdir(parents=True)
        (self.main / "toolchain" / "llvm" / "clang.exe").write_text("x")
        (self.main / "toolchain" / "2_setup.cmd").write_text("rem tracked, so every worktree has the folder")
        (self.main / "dev.local.cmd").write_text("rem local")
        (self.main / ".gitignore").write_text("/toolchain/llvm\n/dev.local.cmd\n/.claude/\n/build/\n")
        self.commit(self.main, "a.cpp")
        git(self.main, "remote", "add", "origin", str(base / "origin"))
        git(self.main, "push", "-q", "-u", "origin", "main")
        self.pool = Pool(self.main, merged=lambda sha: 7 if sha in self.landed else None)

    def unlink(self):
        for link in junctions(self.main):
            os.rmdir(link)
        self.assertTrue((self.main / "toolchain" / "llvm" / "clang.exe").exists())

    def commit(self, tree: Path, name: str) -> str:
        (tree / name).write_text(name)
        git(tree, "add", "-A")
        git(tree, "commit", "-q", "-m", name)
        return git(tree, "rev-parse", "HEAD")

    def test_take_links_the_toolchain_and_records_the_holder(self):
        tree = self.pool.take("topic", "#12")
        self.assertEqual(tree, self.pool.path(1))
        self.assertTrue(is_junction(tree / "toolchain" / "llvm"))
        self.assertTrue((tree / "toolchain" / "llvm" / "clang.exe").exists())
        self.assertEqual((tree / "dev.local.cmd").read_text(), "rem local")
        self.assertEqual(git(tree, "branch", "--show-current"), "topic")
        self.assertIn("pool-1: held by #12 (branch topic)", self.pool.lines()[0])
        self.assertEqual(self.pool.take("topic", "#12"), tree)  # the same task again
        self.assertEqual(self.pool.take("other", ""), self.pool.path(2))

    def test_a_released_worktree_is_reused_and_keeps_its_build(self):
        first, second = self.pool.take("one", ""), self.pool.take("two", "")
        (second / "build").mkdir()
        (second / "build" / ".ninja_log").write_text("built")
        self.pool.release(1)
        self.pool.release(2)
        self.assertEqual(self.pool.take("three", ""), second)  # the built one first
        self.assertTrue((second / "build" / ".ninja_log").exists())
        self.assertEqual(self.pool.take("one", ""), first)  # an existing branch, free to check out again

    def test_unsaved_work_is_never_switched(self):
        tree = self.pool.take("topic", "")
        (tree / "new.txt").write_text("x")
        with self.assertRaisesRegex(PoolError, "uncommitted"):
            self.pool.release(1)
        sha = self.commit(tree, "new.txt")
        with self.assertRaisesRegex(PoolError, "neither pushed nor merged"):
            self.pool.release(1)
        self.pool.record(1).unlink()  # a lost record does not make the work free to overwrite
        self.assertEqual(self.pool.take("other", ""), self.pool.path(2))
        self.landed.add(sha)  # squash-merged, and its remote branch deleted
        self.pool.release(1)
        self.assertIn("pool-1: free", self.pool.lines()[0])

    @mock.patch(f"{__name__}.SIZE", 3)
    def test_a_full_pool_reuses_only_a_merged_worktree(self):
        for n in range(1, SIZE + 1):
            self.commit(self.pool.take(f"b{n}", ""), f"f{n}.cpp")
        with self.assertRaisesRegex(PoolError, "pool-3: held by b3"):
            self.pool.take("late", "")
        third = self.pool.path(3)
        self.landed.add(git(third, "rev-parse", "HEAD"))
        (third / "note.txt").write_text("x")
        with self.assertRaises(PoolError):
            self.pool.take("late", "")
        (third / "note.txt").unlink()
        self.assertEqual(self.pool.take("late", ""), third)

    def test_audit_lists_only_merged_and_clean_worktrees(self):
        trees = {name: self.main / ".claude" / "worktrees" / name for name in ("merged", "dirty", "open")}
        for name, tree in trees.items():
            git(self.main, "worktree", "add", "-q", "-b", name, str(tree))
            sha = self.commit(tree, name + ".cpp")
            if name != "open":
                self.landed.add(sha)
        (trees["dirty"] / "x.txt").write_text("x")
        link_toolchain(self.main, trees["merged"])
        out = audit(self.pool)
        self.assertEqual(len(out), 2, out)
        self.assertEqual(Path(out[0].splitlines()[0]), trees["merged"])
        self.assertIn("#7 merged", out[0])
        self.assertIn(os.path.join("toolchain", "llvm"), out[0])
        self.assertIn("1 worktree(s) can go; 2 kept", out[1])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
