"""Retail reference runs of the reference mods' parity scenarios (#703 / #704).

  mod_refs.py list                                  the mod scenarios (tools/parity/scenarios.json entries with a "mod")
  mod_refs.py plan --scenario ID [--runs N] [--kit DIR]
  mod_refs.py run  --scenario ID [--runs N] [--kit DIR] [--dry-run] [--keep-going] [--pause-sec 20]
  mod_refs.py selftest

A mod scenario is a space skirmish of one reference mod (docs/MODS.md "Reference set"). Its retail runs are ordinary Q2
traces from the legacy probe kit (tools/probe_mod/q2_traces/run_trace.ps1 in the legacy repository; --kit or
ALAMO_PROBE_KIT names its tools/probe_mod folder), started with the mod mounted (-Mod custom -ModArg STEAMMOD=<id>).
The kit's menu driver knows only the vanilla menus, so each run is -NoDrive: set the skirmish by hand to the scenario's
title (map, human faction, Medium AI) and press Begin; the trace records -Ticks logic ticks from there.

`run` repeats the kit --runs times and writes build/mod_refs/<stamp>/batch.json and add_refs.cmd. add_refs.cmd adds the
complete runs (kit exit 0) to the scenario with `parity_harness.py add-refs`. After that the harness grades the scenario
(`parity_harness.py run --scenario ID`, the port with the mod mounted) and the corpus runner's parity stage gives G4.

The legacy kit needs Steam running and the game started through its launch helper (run_trace.ps1 -NoLaunch writes
launch_game.cmd): a StarWarsG.exe started directly cannot reach Steam.
Exit codes: 0 done, 2 usage or a missing kit, 10 some run not complete, 40 the kit's cleanup left something.
"""
import argparse
import datetime
import json
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
HARNESS = os.path.join(HERE, "parity_harness.py")
SCENARIOS = os.path.join(HERE, "scenarios.json")
CORPUS = os.path.join(REPO, "tools", "modcorpus", "corpus.json")


def load(path):
    with open(path, encoding="utf-8") as fh:
        return json.load(fh)


def mod_scenarios(scens=None):
    scens = scens or load(SCENARIOS)
    return {sid: s for sid, s in scens["scenarios"].items() if s.get("mod")}


def kit_dir(arg):
    """The legacy tools/probe_mod folder (holds q2_traces/run_trace.ps1), or None."""
    d = arg or os.environ.get("ALAMO_PROBE_KIT")
    return d if d and os.path.isfile(os.path.join(d, "q2_traces", "run_trace.ps1")) else None


def trace_command(kit, scen, dry_run=False):
    """One retail run of the scenario: the legacy kit with the mod mounted, menus set by hand."""
    cmd = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
           os.path.join(kit, "q2_traces", "run_trace.ps1"), "-Scenario", "skirmish",
           "-Mod", "custom", "-ModArg", "STEAMMOD=" + scen["mod"]["workshop"],
           "-Ticks", str(scen["ticks"]), "-NonInteractive", "-NoDrive", "-Label", scen["map"]]
    return cmd + (["-DryRun"] if dry_run else [])


def add_refs_script(sid, stamp, runs, kit_out, python=sys.executable):
    """add_refs.cmd: the complete runs (exit 0) of a batch, added to the scenario."""
    ok = [r["run"] for r in runs if r["exit_code"] == 0 and r["run"]]
    lines = ["@echo off", "rem Adds this batch's complete runs to tools\\parity\\scenarios.json (written by mod_refs.py).",
             "setlocal", 'set "ALAMO_Q2_TRACES=%s"' % kit_out]
    if ok:
        lines += ['"%s" -I "%s" add-refs --scenario %s --note "mod_refs batch %s" %s' % (python, HARNESS, sid, stamp, " ".join(ok)),
                  "if errorlevel 1 exit /b 1"]
    lines.append("exit /b 0")
    return "\r\n".join(lines) + "\r\n"


def run_batch(kit, sid, scen, n, out_root, dry_run=False, keep_going=False, pause=20, launch=None, wait_game_gone=None):
    """Runs the kit n times. launch(cmd) -> exit code (subprocess by default). Returns (exit code, batch dict, batch dir)."""
    launch = launch or (lambda c: subprocess.call(c))
    q2out = os.path.join(kit, "q2_traces", "out")
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    bdir = os.path.join(out_root, stamp)
    batch = {"stamp": stamp, "scenario": sid, "mod": scen["mod"], "runs_wanted": n, "dry_run": dry_run, "runs": []}
    if not dry_run:
        os.makedirs(bdir, exist_ok=True)

    def save():
        if not dry_run:
            with open(os.path.join(bdir, "batch.json"), "w", encoding="utf-8", newline="\n") as fh:
                json.dump(batch, fh, indent=1)
    code = 0
    for i in range(1, n + 1):
        print("[mod_refs] == %s run %d of %d: set the skirmish to: %s" % (sid, i, n, scen["title"]), flush=True)
        before = set(os.listdir(q2out)) if os.path.isdir(q2out) else set()
        rc = launch(trace_command(kit, scen, dry_run))
        after = sorted(x for x in (os.listdir(q2out) if os.path.isdir(q2out) else []) if x not in before and "-skirmish-" in x)
        run = after[-1] if after else ""
        reason = ""
        if run:
            try:
                reason = load(os.path.join(q2out, run, "run_status.json")).get("reason", "")
            except (OSError, ValueError):
                pass
        batch["runs"].append({"run": run, "exit_code": rc, "reason": reason})
        save()
        print("[mod_refs]    run '%s' exit %s %s" % (run, rc, reason), flush=True)
        if rc == 40:
            code = 40
            break
        if rc != 0:
            code = max(code, 10)
            if not keep_going:
                print("[mod_refs] stopping the batch (a run was not complete; --keep-going to go on)")
                break
        if not dry_run and i < n:
            (wait_game_gone or (lambda: None))()
            time.sleep(pause)
    if not dry_run:
        with open(os.path.join(bdir, "add_refs.cmd"), "w", encoding="ascii", newline="") as fh:
            fh.write(add_refs_script(sid, stamp, batch["runs"], q2out))
        print("[mod_refs] batch: %s; add the complete runs with %s" % (bdir, os.path.join(bdir, "add_refs.cmd")))
    return code, batch, bdir


def game_gone(limit=60):
    for _ in range(limit):
        r = subprocess.run(["tasklist", "/FI", "IMAGENAME eq StarWarsG.exe"], capture_output=True, text=True)
        if "StarWarsG.exe" not in r.stdout:
            return
        time.sleep(1)


def cmd_list(a):
    corpus = load(CORPUS)["mods"]
    for sid, s in mod_scenarios().items():
        linked = [k for k, m in corpus.items() if m.get("parity_scenario") == sid]
        print("%s: %s" % (sid, s["title"]))
        print("  Workshop %s; corpus parity_scenario of %s; %d reference run(s)%s" % (
            s["mod"]["workshop"], ", ".join(linked) or "NONE", len(s["references"]),
            "" if s["references"] else " (" + s.get("awaiting", "") + ")"))
    return 0


def pick(a):
    scens = mod_scenarios()
    if a.scenario not in scens:
        print("ERROR: %s is not a mod scenario (have %s)" % (a.scenario, ", ".join(scens)))
        return None
    return scens[a.scenario]


def cmd_plan(a):
    scen = pick(a)
    if scen is None:
        return 2
    kit = kit_dir(a.kit) or "<legacy repo>\\tools\\probe_mod"
    print("%s: %d retail run(s) of %s" % (a.scenario, a.runs, scen["title"]))
    print("each run (Steam running; set the menus by hand, then Begin):")
    print("  " + subprocess.list2cmdline(trace_command(kit, scen)))
    print("then: build\\mod_refs\\<stamp>\\add_refs.cmd (written by `mod_refs.py run`), and")
    print("  python -I tools/parity/parity_harness.py run --scenario %s" % a.scenario)
    return 0


def cmd_run(a):
    scen = pick(a)
    if scen is None:
        return 2
    kit = kit_dir(a.kit)
    if not kit:
        print("ERROR: no probe kit: give --kit <legacy repo>\\tools\\probe_mod or set ALAMO_PROBE_KIT (needs q2_traces\\run_trace.ps1)")
        return 2
    code, _, _ = run_batch(kit, a.scenario, scen, a.runs, os.path.join(REPO, "build", "mod_refs"), a.dry_run, a.keep_going,
                           a.pause_sec, wait_game_gone=game_gone)
    return code


def cmd_selftest(a):
    fails = []

    def check(ok, what):
        if not ok:
            fails.append(what)
            print("FAIL " + what)
    scens = mod_scenarios()
    corpus = load(CORPUS)["mods"]
    check(len(scens) == 4, "one mod scenario per reference mod (%s)" % sorted(scens))
    for sid, s in scens.items():
        w = s["mod"]["workshop"]
        check(corpus.get(s["mod"].get("corpus", w), {}).get("parity_scenario") == sid,
              "corpus.json %s names %s as its parity_scenario" % (w, sid))
        check(s["kind"] == "skirmish" and s.get("map") and s.get("human") and s.get("frames"), "%s is a full skirmish scenario" % sid)
    for k, m in corpus.items():
        if m.get("reference"):
            check(m.get("parity_scenario") in scens, "reference mod %s has a mod parity scenario" % k)
    with tempfile.TemporaryDirectory() as tmp:
        kit = os.path.join(tmp, "probe_mod")
        os.makedirs(os.path.join(kit, "q2_traces", "out"))
        open(os.path.join(kit, "q2_traces", "run_trace.ps1"), "w").close()
        check(kit_dir(kit) == kit and kit_dir(tmp) is None, "kit folder found by its run_trace.ps1")
        scen = scens.get("tr_space") or next(iter(scens.values()))
        cmd = trace_command(kit, scen)
        check(cmd[cmd.index("-ModArg") + 1] == "STEAMMOD=" + scen["mod"]["workshop"] and "-NoDrive" in cmd and
              cmd[cmd.index("-Ticks") + 1] == str(scen["ticks"]), "trace command mounts the mod, -NoDrive, the ticks")
        n = [0]

        def fake(c):  # a kit run: the first completes, the second is partial (exit 10)
            n[0] += 1
            d = os.path.join(kit, "q2_traces", "out", "2026120%d-000000-skirmish-custom" % n[0])
            os.makedirs(d)
            with open(os.path.join(d, "run_status.json"), "w") as fh:
                json.dump({"reason": "complete" if n[0] == 1 else "timeout"}, fh)
            return 0 if n[0] == 1 else 10
        import contextlib
        import io
        with contextlib.redirect_stdout(io.StringIO()):
            code, batch, bdir = run_batch(kit, "tr_space", scen, 3, os.path.join(tmp, "out"), pause=0, launch=fake)
        check(code == 10 and len(batch["runs"]) == 2, "batch stops at the first partial run (exit %s, %d runs)" % (code, len(batch["runs"])))
        check([r["reason"] for r in batch["runs"]] == ["complete", "timeout"], "batch reads each run's reason")
        with open(os.path.join(bdir, "add_refs.cmd"), encoding="ascii") as fh:
            text = fh.read()
        check("add-refs --scenario tr_space" in text and "20261201-000000-skirmish-custom" in text and
              "20261202-000000-skirmish-custom" not in text, "add_refs.cmd adds the complete run only")
        check(add_refs_script("x", "s", [{"run": "r", "exit_code": 10}], "o").count("add-refs") == 0, "no complete run, no add-refs")
    print("selftest %s (%d failures)" % ("OK" if not fails else "FAILED", len(fails)))
    return 1 if fails else 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list").set_defaults(fn=cmd_list)
    for name, fn in (("plan", cmd_plan), ("run", cmd_run)):
        p = sub.add_parser(name)
        p.add_argument("--scenario", required=True)
        p.add_argument("--runs", type=int, default=6)
        p.add_argument("--kit", help="the legacy repository's tools/probe_mod folder (default ALAMO_PROBE_KIT)")
        if name == "run":
            p.add_argument("--dry-run", action="store_true")
            p.add_argument("--keep-going", action="store_true")
            p.add_argument("--pause-sec", type=int, default=20)
        p.set_defaults(fn=fn)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
