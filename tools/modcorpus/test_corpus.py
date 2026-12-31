#!/usr/bin/env python3
"""ctest driver of the corpus runner (alamo_modcorpus_tests). No game data needed.

1. grade.py --selftest (the G0-G4 rules and the drop comparison on hand-made results), and how the parity stage reads a
   parity_harness.py run (G4, #705).
2. A check-stage sweep of the conformance mods `stacks` (engine/apps/game/testdata/conformance/stacks): the grades and
   stacks its README promises (cycle and base-EaW mods G0 with their reason, declared and hinted submods stacked).
3. A check-stage sweep of the synthetic fixture (testdata/mod_fixture, with its fake Steam library): every mod G1,
   FixtureSub stacked on FixtureMod.
4. The regression check: a copy of the fixture swept once, then FixtureMod deliberately broken (its campaign list names
   only a campaign without Locations, so no campaign can start: a load-report error) and swept again. The second sweep
   must exit 1 and print the grade drop with the mod and the first new blocker; --write-md must fill the marked block.
5. The baseline and the cache: a rerun reuses every result and fails again (the baseline keeps the accepted grades) until
   --accept-drops records the drop; a workshop item without a Data folder is graded G0 "nothing to mount".
6. Run coverage (#1667): a check,runs sweep of the fixture passes --audit-out to its runs (the fixture's one campaign
   run stops early, but writes its document) and keeps the documents in the setup's folder; a cache hit copies them into
   the new day's folder, and is a miss once the cache's copy is gone; the audit's run coverage family finds them, and
   reports a check-only sweep as "not measured".

  python -I tools/modcorpus/test_corpus.py --bin <tree>/bin --work <scratch folder>
"""
from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools", "modaudit"))
import grade  # noqa: E402
import run_corpus  # noqa: E402
import run_coverage  # noqa: E402

TESTDATA = os.path.join(ROOT, "engine", "apps", "game", "testdata")

STACKS_WANT = {
    # resolver messages name mods by catalog key (Mods\<folder>).
    "CycleA": ("G0", "stack: dependency cycle: Mods\\CycleA -> Mods\\CycleB -> Mods\\CycleA", ["CycleA", "CycleB"]),
    "CycleB": ("G0", "stack: dependency cycle: Mods\\CycleB -> Mods\\CycleA -> Mods\\CycleB", ["CycleB", "CycleA"]),
    "EawOnly": ("G0", "stack: Mods\\EawOnly: base-EaW mod: retail runs it with sweaw.exe", ["EawOnly"]),
    "EawGuess": ("G1", None, ["EawGuess"]),
    "OtherTc": ("G1", None, ["OtherTc"]),
    "StackHinted": ("G1", None, ["StackHinted", "StackParent"]),
    "StackParent": ("G1", None, ["StackParent"]),
    "StackSub": ("G1", None, ["StackSub", "StackParent"]),
    "StackTop": ("G1", None, ["StackTop", "StackHinted", "StackParent"]),
}
FIXTURE_WANT = {"900000001": ["900000001"], "FixtureChecks": ["FixtureChecks"], "FixtureMod": ["FixtureMod"],
                "FixtureSub": ["FixtureSub", "FixtureMod"]}

fails = 0


def check(name: str, ok: bool, detail: str = "") -> None:
    global fails
    print(("ok   " if ok else "FAIL ") + name + (f": {detail}" if detail and not ok else ""))
    if not ok:
        fails += 1


def sweep(args: list[str]) -> tuple[int, str]:
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        rc = run_corpus.main(args)
    return rc, buf.getvalue()


def load(path: str) -> dict:
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def test_coverage(bin_dir: str, work: str, fixture: str, nosteam: str) -> None:
    out = os.path.join(work, "coverage")
    args = ["--bin", bin_dir, "--stages", "check,runs", "--corpus", os.path.join(work, "none.json"), "--galactic-ticks", "30",
            "--game", os.path.join(fixture, "corruption"), "--steam-root", nosteam, "--out-root", out, "--only", "FixtureMod"]
    doc = "galactic.coverage.json"

    def setup_folder(date: str) -> str:
        return os.path.join(out, date, "FixtureMod")

    rc, text = sweep(args + ["--date", "2000-01-01"])
    got = sorted(f for f in os.listdir(setup_folder("2000-01-01")) if f.endswith(".coverage.json")) if rc == 0 else []
    check("coverage: the runs write their documents", rc == 0 and got == [doc], text[-2000:] + str(got))
    cov = run_coverage.Coverage.from_corpus(out, "FixtureMod")
    check("coverage: the audit finds the newest sweep's", len(cov.docs) == 1 and cov.source == setup_folder("2000-01-01"),
          f"{cov.source} {cov.why}")
    rc, text = sweep(args + ["--date", "2000-01-02"])
    check("coverage: a cache hit copies the documents", rc == 0 and "FixtureMod: cached (" in text
          and os.path.isfile(os.path.join(setup_folder("2000-01-02"), doc)), text[-2000:])
    caches = [f for f in os.listdir(os.path.join(out, "cache")) if f.endswith("_coverage")]
    for c in caches:
        os.remove(os.path.join(out, "cache", c, doc))
    rc, text = sweep(args + ["--date", "2000-01-03"])
    check("coverage: a cache without the documents is a miss", len(caches) == 1 and rc == 0 and "FixtureMod: cached (" not in text
          and os.path.isfile(os.path.join(setup_folder("2000-01-03"), doc)), text[-2000:] + str(caches))
    # a sweep without the runs stage: the setup's newest folder has no document, so coverage is not measured (never zero)
    rc, text = sweep([a if a != "check,runs" else "check" for a in args] + ["--date", "2000-01-04"])
    report = load(os.path.join(setup_folder("2000-01-04"), "report.json")) if rc == 0 else {}
    family = run_coverage.coverage_family(report, run_coverage.Coverage.from_corpus(out, "FixtureMod"))
    check("coverage: a check-only sweep is not measured", rc == 0 and not family["measured"]
          and "without the runs stage" in family["summary"], text[-2000:] + str(family))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--work", required=True)
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    nosteam = os.path.join(work, "no_steam")  # ALAMO_STEAM_ROOT: no Steam client, so only the fixture's libraries count
    os.makedirs(nosteam)
    common = ["--bin", a.bin, "--stages", "check", "--corpus", os.path.join(work, "none.json")]

    check("grade selftest", grade.selftest() == 0)

    # 1b. the parity stage (G4, #705): how a parity_harness.py run is read, and the scenario setting
    pr = run_corpus.Runner.parity_result
    total = "Q4 parity harness: tr_space (x)\n\nsummary: timing FAIL 2, PASS 9\ntotal: FAIL 3, N/A 1, PASS 20\n"
    got = pr("tr_space", {"exit": 1, "seconds": 5.0, "timed_out": False, "text": total})
    check("parity: out of tolerance", (got["status"], got["error"]) == ("failed", "3 metric(s) FAIL"), str(got))
    check("parity: pass", pr("tr_space", {"exit": 0, "seconds": 5.0, "timed_out": False, "text": "total: PASS 20\n"})["status"] == "ok")
    got = pr("tr_space", {"exit": 77, "seconds": 0.1, "timed_out": False, "text": "SKIP tr_space: no reference runs under X\n"})
    check("parity: no retail references", (got["status"], got["error"]) == ("skipped", "SKIP tr_space: no reference runs under X"), str(got))
    check("parity: harness error", pr("x", {"exit": 2, "seconds": 0.1, "timed_out": False, "text": "ERROR: no scenario x\n"})["status"] == "error")
    check("parity: timeout", pr("x", {"exit": None, "seconds": 9.0, "timed_out": True, "text": ""})["status"] == "timeout")
    rn = run_corpus.Runner(run_corpus.parse_args(["--stages", "check,runs,smokes,parity", "--bin", a.bin]), {})
    check("parity: no scenario is n/a", rn.parity([], {}, work) == {"status": "n/a"})
    check("parity: stage parsed", rn.a.stages == ["check", "runs", "smokes", "parity"], str(rn.a.stages))
    timed_out = run_corpus.STEP_TIMEOUT_RE.search("x\n[error] script: step 'open the menu' timed out (battle); dialogs:\n")
    check("smoke: a timed-out step is recognised", bool(timed_out) and timed_out.group(1) == "open the menu")
    check("parity: default stages", run_corpus.parse_args([]).stages == ["check", "runs", "smokes"])
    g = grade.grade({"stages": rn.a.stages, "report": {"errors": 0, "loaded": True, "grade": {"g3_static": True, "blocking": []}},
                     "runs": {k: {"status": "ok", "exit": 0, "orders": 1, "decisions": 1} for k in grade.RUNS},
                     "smokes": {k: {"status": "ok"} for k in grade.SMOKES}, "parity": pr("tr_space", {"exit": 0, "seconds": 1.0,
                                                                                                    "timed_out": False, "text": ""})})
    check("parity: G4", g["grade"] == "G4", str(g))

    # 2. conformance stacks
    out = os.path.join(work, "stacks")
    rc, text = sweep(common + ["--game", os.path.join(TESTDATA, "conformance", "stacks", "corruption"), "--steam-root", nosteam,
                               "--out-root", out, "--date", "2000-01-01"])
    check("stacks sweep exit 0", rc == 0, text[-2000:])
    mods = load(os.path.join(out, "2000-01-01", "matrix.json"))["mods"] if rc == 0 else {}
    check("stacks setups", sorted(mods) == sorted(STACKS_WANT), str(sorted(mods)))
    for key, (g, first, stack) in STACKS_WANT.items():
        e = mods.get(key, {})
        got = (e.get("grade", {}).get("grade"), (e.get("grade", {}).get("blocking") or [None])[0], e.get("stack"))
        check(f"stacks {key}", got == (g, first, stack), str(got))

    # 3. fixture
    fixture = os.path.join(TESTDATA, "mod_fixture")
    out = os.path.join(work, "fixture")
    rc, text = sweep(common + ["--game", os.path.join(fixture, "corruption"), "--steam-root", os.path.join(fixture, "steamlib"),
                               "--out-root", out, "--date", "2000-01-01"])
    check("fixture sweep exit 0", rc == 0, text[-2000:])
    mods = load(os.path.join(out, "2000-01-01", "matrix.json"))["mods"] if rc == 0 else {}
    for key, stack in FIXTURE_WANT.items():
        e = mods.get(key, {})
        check(f"fixture {key}", (e.get("grade", {}).get("grade"), e.get("stack")) == ("G1", stack), str(e.get("grade")))

    # 4. a deliberately broken mod drops a grade, the runner exits 1 and names it
    game = os.path.join(work, "broken", "corruption")
    shutil.copytree(os.path.join(fixture, "corruption"), game)
    out = os.path.join(work, "broken_sweeps")
    args = common + ["--game", game, "--steam-root", os.path.join(fixture, "steamlib"), "--out-root", out]
    rc, text = sweep(args + ["--date", "2000-01-01"])
    check("broken: first sweep exit 0", rc == 0 and "no earlier sweep" in text, text[-2000:])
    xml = os.path.join(game, "Mods", "FixtureMod", "Data", "XML")
    with open(os.path.join(xml, "CampaignFiles.xml"), "w", encoding="utf-8", newline="\n") as f:
        f.write("<CampaignFiles>\n  <File>ModCampaigns.xml</File>\n</CampaignFiles>\n")
    with open(os.path.join(xml, "ModCampaigns.xml"), "w", encoding="utf-8", newline="\n") as f:
        f.write('<Campaigns>\n  <Campaign Name="Mod_GC"><Locations></Locations></Campaign>\n</Campaigns>\n')
    md = os.path.join(work, "MODS.md")
    with open(md, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"# t\n\nbefore\n{run_corpus.MD_BEGIN}\nold table\n{run_corpus.MD_END}\nafter\n")
    rc, text = sweep(args + ["--date", "2000-01-02", "--write-md", "--md", md])
    want = "GRADE DROP FixtureMod (FixtureMod): G1 -> G0, first new blocker: campaigns: no campaign has planets"
    check("broken: second sweep exit 1", rc == 1, f"exit {rc}")
    check("broken: drop names the mod and blocker", want in text, text[-2000:])
    with open(md, encoding="utf-8") as f:
        mdtext = f.read()
    check("broken: --write-md", "old table" not in mdtext and "| FixtureMod (`FixtureMod`) | FixtureMod | G0 |" in mdtext
          and mdtext.startswith("# t\n\nbefore\n") and mdtext.endswith(run_corpus.MD_END + "\nafter\n"), mdtext)

    # 5. the baseline kept the accepted grades: a rerun fails again (from the cache) until the drop is accepted
    rc, text = sweep(args + ["--date", "2000-01-02"])
    check("baseline: the drop fails again", rc == 1 and "GRADE DROP FixtureMod" in text, text[-2000:])
    check("cache: every setup cached", text.count(": cached (") == len(FIXTURE_WANT), text[-2000:])
    rc, text = sweep(args + ["--date", "2000-01-02", "--accept-drops"])
    check("baseline: --accept-drops records it", rc == 1 and "(drops accepted)" in text, text[-2000:])
    rc, text = sweep(args + ["--date", "2000-01-03"])
    check("baseline: after acceptance exit 0", rc == 0, text[-2000:])
    # a workshop item without Data (the fake library's 900000002) is listed with G0
    nodata = os.path.join(work, "nodata_lib")
    shutil.copytree(os.path.join(fixture, "steamlib"), nodata)
    os.makedirs(os.path.join(nodata, "steamapps", "workshop", "content", "32470", "900000002"))
    rc, text = sweep(common + ["--game", os.path.join(fixture, "corruption"), "--steam-root", nodata, "--out-root",
                               os.path.join(work, "nodata"), "--date", "2000-01-01"])
    mods = load(os.path.join(work, "nodata", "2000-01-01", "matrix.json"))["mods"] if rc == 0 else {}
    e = mods.get("900000002", {}).get("grade", {})
    check("no Data: graded G0", (e.get("grade"), e.get("blocking")) == ("G0", ["no Data folder: nothing to mount"]), str(e))

    test_coverage(a.bin, work, fixture, nosteam)

    print(f"modcorpus tests: {'FAILED, ' + str(fails) + ' check(s)' if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
