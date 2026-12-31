#!/usr/bin/env python3
"""Land one pull request: dev.cmd land (docs/DEVELOPMENT.md "Automatic landing").

  land.py [PR] [--no-build | --build] [--fix-main]
                      wait for the pull request's landing run, squash-merge the checked head, fast-forward main,
                      and optionally rebuild build\\bin\\ after releasing the landing turn. PR defaults to the current
                      branch's pull request.
                      --no-build  sync without rebuilding build\\bin\\ (also default when ALAMO_LAND_NO_BUILD=1)
                      --build     rebuild build\\bin\\ after syncing (overrides ALAMO_LAND_NO_BUILD=1)
                      --fix-main  merge although main's last landing run failed: this pull request repairs it
  land.py selftest    this script's own unit tests (CTest alamo_land_selftest)

A branch that is behind main lands as it is. The one exception: main gained a change to a code file this pull request
also changes after its landing run started, so the two were never tested together. Then nothing is merged and the
message says how to update the branch (docs/DECISIONS.md "A branch is updated only when its files overlap"). One land
at a time merges and syncs on this machine; the others wait for their turn, but not while they wait for CI.
Standard library only, plus git and gh.
"""

from __future__ import annotations

import argparse
import contextlib
from datetime import datetime
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # python -I leaves the script's folder off sys.path
from landing_gate import landing_passed  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
CREATION_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)
POLL_S = 10
MERGEABLE_POLL_S = 5  # GitHub resolves mergeable=UNKNOWN within seconds once queried
NO_RUN_S = 5 * 60  # GitHub normally registers a run within seconds of a push
WAIT_S = 3 * 60 * 60  # the engine job's own limit
# GitHub builds the tree a run tests a moment before the run exists, so a merge in between is missing from it.
CLOCK_MARGIN_S = 60
COMMAND_S = 120  # a stalled connection must not hold everyone's turn
# Text and lists, where git merges separate lines and reports a conflict for the rest. Many pull requests add a line to
# CMakeLists.txt or tests/required_synthetic.txt; main's full run checks the combination.
MERGED_AS_TEXT = (".md", ".txt")
UPDATE = ("Update the branch once: git merge origin/main, dev.cmd check, the affected local suites, git push and refresh "
          "the pull request's evidence, then dev.cmd land again")
PR_FIELDS = "number,state,isDraft,baseRefName,headRefName,headRefOid,mergeable,reviewDecision,mergeCommit,url"
RUNS = "actions/workflows/landing.yml/runs"


class LandError(Exception):
    pass


def _run(program: list[str], args: tuple[str, ...]) -> str:
    label = " ".join([program[0], *args[:2]])
    try:
        p = subprocess.run([*program, *args], cwd=ROOT, capture_output=True, encoding="utf-8", errors="replace",
                           stdin=subprocess.DEVNULL, timeout=COMMAND_S, creationflags=CREATION_FLAGS)
    except subprocess.TimeoutExpired:
        raise LandError(f"{label} did not answer in {COMMAND_S} s") from None
    if p.returncode:
        raise LandError(f"{label} failed: {p.stderr.strip() or p.stdout.strip()}")
    return p.stdout.strip()


def git(*args: str) -> str:
    return _run(["git", "-c", "core.quotepath=false"], args)


def gh(*args: str) -> str:
    return _run(["gh"], args)


def gh_read(*args: str) -> str:
    """A gh call without side effects, repeated when it fails: one network timeout must not end a long wait."""
    for delay in (5, 20):
        try:
            return gh(*args)
        except LandError:
            time.sleep(delay)
    return gh(*args)


def api(path: str) -> dict:
    return json.loads(gh_read("api", f"repos/{{owner}}/{{repo}}/{path}"))


def view(pr: str) -> dict:
    return json.loads(gh_read("pr", "view", *([pr] if pr else []), "--json", PR_FIELDS))


def refusal(pr: dict) -> str | None:
    """Why this pull request cannot land whatever its checks say, or None."""
    if pr["state"] != "OPEN":
        return f"it is {pr['state'].lower()}"
    if pr["isDraft"]:
        return f"it is a draft; run gh pr ready {pr['number']} once its evidence is in place"
    if pr["baseRefName"] != "main":
        return f"it targets {pr['baseRefName']}, not main"
    if pr["reviewDecision"] not in ("", None, "APPROVED"):
        return f"its review decision is {pr['reviewDecision']}"
    if pr["mergeable"] == "CONFLICTING":
        return "it conflicts with main. " + UPDATE
    return None


def wait_for_landing(pr: dict, *, view=view, api=api, sleep=time.sleep, clock=time.monotonic) -> dict:
    """The landing run that passed on the pull request's head. Raises LandError when it cannot land."""
    head, start, said = pr["headRefOid"], clock(), None
    while True:
        if pr["headRefOid"] != head:
            raise LandError(f"its head moved from {head[:12]} to {pr['headRefOid'][:12]} during the wait; "
                            "check the new head and land again")
        if why := refusal(pr):
            raise LandError(why)
        runs = api(f"{RUNS}?head_sha={head}&event=pull_request&per_page=1")["workflow_runs"]
        if runs and runs[0]["status"] == "completed":
            if not landing_passed(runs[0]["id"], api):
                raise LandError(f"landing did not pass on {head[:12]}: {runs[0]['html_url']}")
            if pr["mergeable"] == "MERGEABLE":
                return runs[0]
        waited = clock() - start
        if not runs and waited > NO_RUN_S:
            raise LandError(f"no landing run for {head[:12]}; push again or reopen the pull request to start one")
        if waited > WAIT_S:
            raise LandError(f"{head[:12]} was not ready to merge after {WAIT_S // 3600} hours, still waiting for {said}")
        if not runs:
            state = "a landing run to start"
        elif runs[0]["status"] == "completed":
            state = "GitHub to work out whether the pull request conflicts"
        else:
            state = f"landing run {runs[0]['html_url']}"
        if state != said:
            print(f"waiting for {state}", flush=True)
            said = state
        delay = MERGEABLE_POLL_S if (runs and runs[0]["status"] == "completed") else POLL_S
        sleep(delay)
        pr = view(str(pr["number"]))


def main_failure(api=api) -> str | None:
    """The newest finished landing run on main when it failed, or None."""
    runs = api(f"{RUNS}?branch=main&event=push&status=completed&per_page=1")["workflow_runs"]
    return runs[0]["html_url"] if runs and not landing_passed(runs[0]["id"], api) else None


def unpushed(pr: dict, git=git) -> int:
    """How many commits the local branch of the pull request's name has that the pull request lacks. All worktrees
    share the branch, so this also finds a fix committed in another one."""
    if not git("for-each-ref", f"refs/heads/{pr['headRefName']}"):
        return 0
    return int(git("rev-list", "--count", f"{pr['headRefOid']}..refs/heads/{pr['headRefName']}"))


def landed_since(head: str, created_at: str, git=git) -> list[str]:
    """Commits of origin/main that neither the branch nor its landing run (created then) contains."""
    created = datetime.fromisoformat(created_at.replace("Z", "+00:00")).timestamp()
    log = git("log", "--first-parent", "--format=%H %ct", f"{head}..origin/main")
    return [sha for sha, when in (line.split() for line in log.splitlines()) if int(when) > created - CLOCK_MARGIN_S]


def overlapping_files(head: str, landed: list[str], git=git) -> list[str]:
    """Files, other than MERGED_AS_TEXT, that both the pull request and a commit in landed change."""
    if not landed:
        return []
    ours = set(git("diff", "--name-only", "--no-renames", f"origin/main...{head}").splitlines())
    theirs = set(git("show", "--format=", "--name-only", "--no-renames", *landed).splitlines()) - {""}
    return sorted(f for f in ours & theirs if not f.endswith(MERGED_AS_TEXT))


def merge(pr: dict, *, gh=gh, view=view) -> str:
    """Squash-merges the checked head and returns the commit on main."""
    number, error = str(pr["number"]), None
    try:
        gh("pr", "merge", number, "--squash", "--match-head-commit", pr["headRefOid"])
    except LandError as e:
        error = e  # the answer can be lost after GitHub merged, so ask for the state before failing
    try:
        after = view(number)
    except LandError as e:
        raise LandError(f"the merge was sent but its result is unknown ({e}). Look at {pr['url']}; if it merged, run "
                        "dev.cmd sync in the checkout of main") from None
    if after["state"] != "MERGED":
        raise error or LandError(f"gh pr merge reported success but the pull request is {after['state'].lower()}")
    return (after["mergeCommit"] or {}).get("oid", "an unreported commit")


def record(pr: dict, sha: str, path: str) -> None:
    """Notes a merge made through this command, so merges that skipped it can be counted. The pull request has merged by
    now, so a record that cannot be written must not stop the sync."""
    entry = {"at": datetime.now().astimezone().isoformat(timespec="seconds"), "pr": pr["number"], "sha": sha}
    try:
        with open(path, "a", encoding="utf-8") as f:
            f.write(json.dumps(entry) + "\n")
    except OSError as e:
        print(f"the merge was not recorded: {e}", flush=True)


def main_checkout(git=git) -> str | None:
    path = None
    for line in git("worktree", "list", "--porcelain").splitlines():
        if line.startswith("worktree "):
            path = line.removeprefix("worktree ")
        elif line == "branch refs/heads/main":
            return path
    return None


def run_shown(cmd: list[str], cwd: str) -> int:
    # With CREATE_NO_WINDOW a child gets no output handles unless they are passed explicitly.
    return subprocess.run(cmd, cwd=cwd, stdin=subprocess.DEVNULL, stdout=sys.stdout, stderr=subprocess.STDOUT,
                          creationflags=CREATION_FLAGS).returncode


def sync(build: bool) -> None:
    checkout = main_checkout()
    if checkout is None:
        print("no checkout has main checked out, so nothing was synced", flush=True)
        return
    command = [str(Path(checkout) / "dev.cmd"), "sync", *([] if build else ["--no-build"])]
    print(f"syncing {checkout}", flush=True)
    if run_shown([os.environ["COMSPEC"], "/d", "/c", *command], checkout):
        raise LandError(f"the pull request is merged, but dev.cmd sync failed in {checkout}; run it there again")


def fetch(pr: dict) -> None:
    git("fetch", "-q", "origin", "main", f"refs/pull/{pr['number']}/head")
    if count := unpushed(pr):
        raise LandError(f"the local branch {pr['headRefName']} has {count} commit(s) the pull request lacks: push first")


def should_build_on_land(args: argparse.Namespace, env: dict[str, str] | None = None) -> bool:
    """Whether dev.cmd land should rebuild build\\bin\\ after fast-forwarding main."""
    if getattr(args, "no_build", False):
        return False
    if getattr(args, "build", False):
        return True
    source = os.environ if env is None else env
    return source.get("ALAMO_LAND_NO_BUILD", "").strip().lower() not in ("1", "true", "yes")


def land(a: argparse.Namespace) -> None:
    import test_slots  # Windows only, and the self-test also runs on Linux

    pr = view(a.pr)
    print(f"landing {pr['url']} at {pr['headRefOid'][:12]}", flush=True)
    fetch(pr)
    run = wait_for_landing(pr)
    turns = os.path.join(test_slots.slot_dir(), "landing")
    os.makedirs(turns, exist_ok=True)
    turn = test_slots.acquire(f"dev.cmd land {pr['number']}", turns, 1, what="its turn to land", source="")
    try:
        merge_and_sync(a, pr, run, os.path.join(turns, "landed.jsonl"))
    finally:
        turn.release()
    # Rebuild outside the global landing turn so other ready PRs can merge immediately while main compiles.
    if should_build_on_land(a):
        sync(True)


def merge_and_sync(a: argparse.Namespace, pr: dict, run: dict, landed_log: str) -> None:
    if not a.fix_main and (failed := main_failure()):
        raise LandError(f"main's last landing run did not pass: {failed}. Rerun it if the runner was at fault, or land "
                        "the repair with --fix-main")
    fetch(pr)
    landed = landed_since(pr["headRefOid"], run["created_at"])
    if files := overlapping_files(pr["headRefOid"], landed):
        raise LandError(f"main also changed {', '.join(files)} after this pull request's landing run. {UPDATE}")
    sha = merge(pr)
    print(f"merged as {sha}", flush=True)
    record(pr, sha, landed_log)
    if landed:
        print(f"main moved by {len(landed)} commit(s) since that run, so main checks this tree in full. Confirm it "
              f"before the task ends: gh run list --workflow landing.yml --event push --commit {sha}", flush=True)
    sync(False)


def main(argv: list[str]) -> int:
    if argv == ["selftest"]:
        return selftest()
    p = argparse.ArgumentParser(prog="dev.cmd land", description="Land one pull request.")
    p.add_argument("pr", nargs="?", default="", help="number or URL (default: the current branch's)")
    build_group = p.add_mutually_exclusive_group()
    build_group.add_argument("--no-build", action="store_true",
                             help="sync main without rebuilding build\\bin\\ (default when ALAMO_LAND_NO_BUILD=1)")
    build_group.add_argument("--build", action="store_true",
                             help="rebuild build\\bin\\ after syncing (overrides ALAMO_LAND_NO_BUILD=1)")
    p.add_argument("--fix-main", action="store_true", help="merge although main's last landing run failed")
    try:
        land(p.parse_args(argv))
    except LandError as e:
        print(f"error: {e}", flush=True)
        return 1
    return 0


# ------------------------------------------------------------------------------------------------- self-test

def _pr(**changes) -> dict:
    return {"number": 7, "state": "OPEN", "isDraft": False, "baseRefName": "main", "headRefName": "topic",
            "headRefOid": "a" * 40, "mergeable": "MERGEABLE", "reviewDecision": "", "mergeCommit": None,
            "url": "u", **changes}


class _Tests(unittest.TestCase):
    def test_refusal(self):
        self.assertIsNone(refusal(_pr()))
        for changes, reason in (({"state": "MERGED"}, "merged"), ({"isDraft": True}, "draft"),
                                ({"baseRefName": "topic-1"}, "targets topic-1"),
                                ({"reviewDecision": "CHANGES_REQUESTED"}, "CHANGES_REQUESTED"),
                                ({"mergeable": "CONFLICTING"}, "git merge origin/main")):
            self.assertIn(reason, refusal(_pr(**changes)))

    def wait(self, polls, landing="success"):
        """polls: (run status or None, pull request changes) for each poll; the last one repeats."""
        now, idx = [0], [0]
        at = lambda: polls[min(idx[0], len(polls) - 1)]

        def api(path):
            if "/jobs" in path:
                return {"jobs": [{"name": "landing", "conclusion": landing}]}
            status = at()[0]
            return {"workflow_runs": [{"id": 5, "status": status, "html_url": "run"}] if status else []}

        def sleep(seconds):
            now[0] += seconds
            idx[0] += 1

        with contextlib.redirect_stdout(io.StringIO()):
            return wait_for_landing(_pr(**polls[0][1]), view=lambda n: _pr(**at()[1]), api=api, sleep=sleep,
                                    clock=lambda: now[0])

    def test_wait_for_landing(self):
        self.assertEqual(self.wait([(None, {}), ("in_progress", {}), ("completed", {})])["id"], 5)
        # GitHub works out whether a pull request conflicts only after it is asked.
        self.assertEqual(self.wait([("completed", {"mergeable": "UNKNOWN"}), ("completed", {})])["id"], 5)
        for polls, landing, reason in (([("completed", {})], "failure", "did not pass"),
                                       ([(None, {})], "success", "no landing run"),
                                       ([("in_progress", {})], "success", "waiting for landing run"),
                                       ([("completed", {"mergeable": "UNKNOWN"})], "success", "whether the pull"),
                                       ([("queued", {}), ("queued", {"headRefOid": "b" * 40})], "success", "head moved"),
                                       ([("queued", {}), ("queued", {"mergeable": "CONFLICTING"})], "success",
                                        "conflicts")):
            with self.assertRaisesRegex(LandError, reason):
                self.wait(polls, landing)

    def test_main_failure(self):
        def api(conclusion, runs=({"id": 5, "html_url": "run"},)):
            return lambda path: ({"jobs": [{"name": "landing", "conclusion": conclusion}]} if "/jobs" in path
                                 else {"workflow_runs": list(runs)})
        self.assertIsNone(main_failure(api("success")))
        self.assertIsNone(main_failure(api("failure", runs=())))
        self.assertEqual(main_failure(api("failure")), "run")

    def test_only_untested_overlap_in_code_stops_a_merge(self):
        import tempfile
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
            def repo(*args, when=0):
                env = {**os.environ, "GIT_COMMITTER_DATE": f"@{when} +0000", "GIT_AUTHOR_DATE": f"@{when} +0000",
                       "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1"}
                return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", *args], cwd=folder, env=env,
                                      check=True, capture_output=True, encoding="utf-8",
                                      creationflags=CREATION_FLAGS).stdout.strip()

            def commit(when, *files):
                for name in files:
                    path = Path(folder, name)
                    path.parent.mkdir(exist_ok=True)
                    path.write_text(f"{when}\n")
                repo("add", ".")
                repo("commit", "-qm", str(when), when=when)
                return repo("rev-parse", "HEAD")

            repo("init", "-q", "-b", "main")
            commit(1000, "engine/a.cpp", "engine/b.cpp", "README.md")
            repo("switch", "-qc", "topic")
            head = commit(1100, "engine/a.cpp", "engine/CMakeLists.txt", "README.md")
            repo("switch", "-q", "main")
            tested = commit(2000, "engine/a.cpp")  # the landing run at 3000 already merged this one
            shared = commit(4000, "engine/b.cpp", "engine/CMakeLists.txt", "README.md")
            repo("update-ref", "refs/remotes/origin/main", "main")
            run_at = "1970-01-01T00:50:00Z"
            self.assertEqual(landed_since(head, run_at, repo), [shared])
            self.assertEqual(overlapping_files(head, [shared], repo), [])
            self.assertEqual(overlapping_files(head, [], repo), [])
            self.assertEqual(overlapping_files(head, [shared, tested], repo), ["engine/a.cpp"])

            self.assertEqual(unpushed(_pr(headRefOid=head), repo), 0)
            self.assertEqual(unpushed(_pr(headRefName="gone"), repo), 0)
            repo("switch", "-q", "topic")
            repo("merge", "-q", "-s", "ours", "-m", "update", "main", when=5000)
            self.assertEqual(landed_since(repo("rev-parse", "HEAD"), run_at, repo), [])
            self.assertEqual(unpushed(_pr(headRefOid=head), repo), 3)

    def test_merge_believes_github_over_the_command(self):
        merged = _pr(state="MERGED", mergeCommit={"oid": "d" * 40})
        calls = []

        def lost(*args):
            calls.append(args)
            raise LandError("timeout")
        self.assertEqual(merge(_pr(), gh=lost, view=lambda n: merged), "d" * 40)
        self.assertEqual(calls, [("pr", "merge", "7", "--squash", "--match-head-commit", "a" * 40)])
        with self.assertRaisesRegex(LandError, "timeout"):
            merge(_pr(), gh=lost, view=lambda n: _pr())
        with self.assertRaisesRegex(LandError, "is open"):
            merge(_pr(), gh=lambda *a: "", view=lambda n: _pr())
        with self.assertRaisesRegex(LandError, "result is unknown"):
            merge(_pr(), gh=lambda *a: "", view=lost)

    def test_record(self):
        import tempfile
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
            path = os.path.join(folder, "landed.jsonl")
            record(_pr(), "d" * 40, path)
            record(_pr(number=8), "e" * 40, path)
            entries = [json.loads(line) for line in Path(path).read_text(encoding="utf-8").splitlines()]
            self.assertEqual([(e["pr"], e["sha"]) for e in entries], [(7, "d" * 40), (8, "e" * 40)])
            with contextlib.redirect_stdout(io.StringIO()) as out:
                record(_pr(), "d" * 40, folder)
            self.assertIn("not recorded", out.getvalue())

    def test_sync_output_is_shown(self):
        script = ("import sys; sys.path.insert(0, sys.argv[1]); import land; "
                  "sys.exit(land.run_shown([sys.executable, '-c', 'print(6 * 7); raise SystemExit(3)'], '.'))")
        p = subprocess.run([sys.executable, "-I", "-c", script, str(ROOT / "tools")], capture_output=True,
                           encoding="utf-8", creationflags=CREATION_FLAGS)
        self.assertEqual((p.stdout.strip(), p.returncode), ("42", 3), p.stderr)

    def test_main_checkout(self):
        listing = "worktree E:/a\nHEAD 1\nbranch refs/heads/topic\n\nworktree E:/b c\nHEAD 2\nbranch refs/heads/main\n"
        self.assertEqual(main_checkout(lambda *a: listing), "E:/b c")
        self.assertIsNone(main_checkout(lambda *a: "worktree E:/a\nHEAD 1\ndetached\n"))

    def test_should_build_on_land_respects_flags_and_env(self):
        ns = lambda **kw: argparse.Namespace(**{"no_build": False, "build": False, **kw})
        self.assertTrue(should_build_on_land(ns(), {}))
        self.assertFalse(should_build_on_land(ns(no_build=True), {}))
        self.assertFalse(should_build_on_land(ns(), {"ALAMO_LAND_NO_BUILD": "1"}))
        self.assertTrue(should_build_on_land(ns(build=True), {"ALAMO_LAND_NO_BUILD": "1"}))


def selftest() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
    return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
