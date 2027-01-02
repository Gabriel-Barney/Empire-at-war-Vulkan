#!/usr/bin/env python3
"""Mod audit family "sweep" and its driver (docs/MODS.md "Directed sweep"): what a directed sweep of every unit type,
of every scripted object type and of every story event found.

  python -I tools/modaudit/sweep.py --kind space|land [--scripts] [--exe EXE] [--game DIR] [--map NAME]
                                    [--types A,B*,*C,*D*] [--limit N] [--workers N] --out FILE <mod args>
      runs alamo_headless --sweep with --sweep-out FILE and, when the process ends early (a crash while a group was
      fielded, or no progress for --stall seconds: it is killed), again with --sweep-resume: that type is recorded as
      failed "crash" and the sweep goes on after it, with the rest of its battle listed in the document's `restarts`
      (#2560, docs/MODS.md "Restarted sweeps"). --scripts sweeps the scripted object types (--sweep-scripts)
  python -I tools/modaudit/sweep.py --kind story [--map CAMPAIGN] [--limit N] --out FILE <mod args>
      #1869: every story event of the campaigns fired once (alamo_headless --sweep story), resumed the same way after
      an early end: that event is recorded as failed "crash"
  python -I tools/modaudit/sweep.py --kind galactic|perception [--limit N] --out FILE <mod args>
      production probes or perception equations in all three simulation contexts
  python -I tools/modaudit/sweep.py --kind space|land|story|galactic|perception --setup KEY [--corpus-root DIR] [--mod-check EXE] [...]
      the same for one corpus setup (a key of run_corpus.py --list): its stack resolved by alamo_mod_check, its corpus
      map (corpus.json space_map / land_map, else the first skirmish map of the kind the stack mounts, as the corpus
      runner picks) and, without --out, <kind>[.scripts].sweep.json in its newest corpus folder (<corpus-root>/<date>/
      <setup>/, today's when there is none), where run_audit.py --setup reads it; story takes every campaign
  python -I tools/modaudit/sweep.py --selftest [--exe EXE --out DIR]
      the family on canned documents; with the exe, the synthetic sweep end to end through a crash and its resume

The audit (run_audit.py) reads the alamo.sweep documents from --sweep FILE|DIR, or with --setup from the setup's newest
corpus folder (*.sweep.json). Each type with a failed invariant is one finding; its weight is its heaviest invariant's.
Each distinct object-script error of a scripted-object sweep is one finding, with the scripts and types that raised it.
Each distinct error of a story sweep is one finding, with the events that raised it; the events it could not drive are
listed with the reason.
"""
from __future__ import annotations

import argparse
import datetime
import glob
import json
import os
import re
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORPUS = os.path.join(ROOT, "tools", "modcorpus", "corpus.json")
SWEEP_SCHEMA = "alamo.sweep"
# The invariants (sweep_run / battle_sweep.hpp) in report order: (invariant, title, weight of a finding). A type that
# brings the process down or cannot be fielded weighs most; one that never fired a weapon or dealt damage next.
INVARIANTS = (("crash", "process ended", 5), ("exception", "exception", 5), ("created", "not created", 5),
              ("finite", "non-finite position", 5), ("fired", "weapon never fired", 4), ("damage", "no damage dealt", 4),
              ("shot_damage", "shot damage off its data", 4), ("fire_rate", "fire rate off its data", 4),
              ("range", "fires beyond its range", 4), ("speed", "speed off its data", 3),
              ("destroyed", "survived the kill", 4), ("moved", "did not move", 3), ("stuck", "stuck", 3),
              ("lua", "Lua errors", 3), ("ability", "ability not used", 3),
              ("ability_effect", "ability effect off its data", 3), ("ability_duration", "ability duration off its data", 3),
              ("ability_recharge", "ability recharge off its data", 3),
              ("perception", "equation failures", 3), ("build_gate", "unexpected build gates", 4),
              ("build_cost", "incorrect build costs", 4), ("build_time", "incorrect build times", 4),
              ("completion", "incomplete builds", 4), ("population", "incorrect population", 4),
              ("population_queued", "incorrect queued population", 4), ("planet_restriction", "planet restrictions", 4),
              ("limit_current", "current limits", 4), ("limit_lifetime", "lifetime limits", 4),
              ("sellable", "sell eligibility", 4), ("sell", "failed sales", 4), ("move", "fleet movement", 3),
              ("start", "galaxy start failures", 4), ("no_eligible_planet", "types without a suitable planet", 3),
              ("missing_queue", "missing build entries", 4), ("spawn", "missing production objects", 4),
              ("no_galactic_dummy", "queued types without a galactic dummy", 1))
WEIGHT = {k: w for k, _, w in INVARIANTS}
# #2560: why a result did not come from the battle a continuous sweep has (the document's `restarts`).
RESTART_REASONS = {"crash": "the sweep resumed after a group ended the process", "restart": "the sweep resumed in another battle",
                   "inputs": "recorded with another build, content or option", "unrecorded": "the sweep did not record its battle"}
ORDER = {k: i for i, (k, _, _) in enumerate(INVARIANTS)}
# #1858: an object-script error as ObjectScriptHost::error_counts keys it, "<script>: <stage>: <text>". A script that does
# not load or whose Base_Definitions fails runs without its behaviour (weight 4); a thread error or a SCRIPT ERROR message
# (no stage) stops part of it (3); the release's Flush_G / Base_Definitions only matter for a pooled instance's next use (2).
SCRIPT_STAGES = (("load", "load", 4), ("Base_Definitions", "Base_Definitions", 4), ("type # Base_Definitions", "Base_Definitions", 4),
                 ("On_Death", "On_Death", 3), ("Base_Definitions (release)", "release", 2), ("Flush_G", "release", 2))
SCRIPT_STAGE_RE = re.compile(r"(?P<script>[^:]+): (?:(?P<stage>" + "|".join(re.escape(k) for k, _, _ in SCRIPT_STAGES)
                             + r")|thread error: thread # \([^)]*\)): (?P<text>.*)", re.S)
SCRIPT_WEIGHT = dict({name: w for _, name, w in SCRIPT_STAGES}, thread=3, message=3)


def invariant(failed: str) -> str:
    """"fired:TYPE/WEAPON" -> "fired"."""
    return failed.split(":", 1)[0]


MEASURES = {"speed": None, "shot_damage": "shot_damage", "fire_rate": "interval", "range": "range"}
ABILITY_MEASURES = {"ability_duration": "duration", "ability_recharge": "recharge"}


def measured_text(t: dict, failed: str) -> str:
    """#1866 / #1867: a failed measured invariant with its values, "speed (measured 6, data 3)"; else `failed`."""
    k = invariant(failed)
    name = failed.split(":", 1)[1] if ":" in failed else ""
    if k == "fired":
        why = next((w.get("silence_reason") for w in t.get("weapons", []) if f'{w["type"]}/{w["weapon"]}' == name), None)
        return f"{failed} ({why})" if why else failed
    if k in MEASURES:
        m = t.get("speed")
        if MEASURES[k]:
            weapon = next((w for w in t.get("weapons", []) if f'{w["type"]}/{w["weapon"]}' == name), {})
            m = weapon.get(MEASURES[k])
            if k == "fire_rate" and (not m or m["measured"] >= m["expected"] - 1):
                m = weapon.get("sustained_interval") or m
    elif k == "ability":
        why = next((a.get("reject_reason") for a in t.get("abilities", []) if a["ability"] == name), None)
        return f"{failed} ({why})" if why else failed
    elif k in ABILITY_MEASURES or k == "ability_effect":
        ability, _, stat = name.partition("/")
        a = next((a for a in t.get("abilities", []) if a["ability"] == ability), {})
        m = a.get(ABILITY_MEASURES[k]) if k in ABILITY_MEASURES else \
            next((x["change"] for x in a.get("stats", []) if x["stat"] == stat), None)
    else:
        return failed
    return f'{failed} (measured {m["measured"]:g}, data {m["expected"]:g})' if m else failed


def load_documents(paths: list[str]) -> list[dict]:
    """The alamo.sweep documents among `paths` (files, or folders searched for *.sweep.json)."""
    docs = []
    for p in paths:
        files = sorted(glob.glob(os.path.join(p, "**", "*.sweep.json"), recursive=True)) if os.path.isdir(p) else [p]
        for f in files:
            try:
                with open(f, encoding="utf-8") as fh:
                    doc = json.load(fh)
            except (OSError, ValueError):
                continue
            if doc.get("schema") == SWEEP_SCHEMA:
                docs.append(doc)
    return docs


class Sweeps:
    """The sweep documents the family reads, where they came from, and why there are none."""

    def __init__(self, docs: list[dict] | None = None, source: str = "",
                 why: str = "no sweep document (give --sweep, or --setup with *.sweep.json in its newest corpus folder)"):
        self.docs, self.source, self.why = docs or [], source, why

    @classmethod
    def from_paths(cls, paths: list[str]) -> "Sweeps":
        return cls(load_documents(paths), ", ".join(paths), f"no alamo.sweep document in {', '.join(paths)}")

    @classmethod
    def from_corpus(cls, out_root: str, setup_folder: str) -> "Sweeps":
        """The documents in the setup's newest corpus folder (<out_root>/<date>/<setup>/) that has any."""
        dates = sorted((d for d in os.listdir(out_root) if re.fullmatch(r"\d{4}-\d{2}-\d{2}", d)), reverse=True) \
            if os.path.isdir(out_root) else []
        for date in dates:
            folder = os.path.join(out_root, date, setup_folder)
            docs = load_documents([folder]) if os.path.isdir(folder) else []
            if docs:
                return cls(docs, folder)
        return cls(why=f"no *.sweep.json of the setup under {out_root} (sweep.py --out <corpus folder>/space.sweep.json)")


def script_error(key: str) -> tuple[str, str, str]:
    """An object-script error key -> (script, stage, text): stage is load, Base_Definitions, On_Death, release, thread (a thread's
    runtime error) or message (a SCRIPT ERROR line)."""
    m = SCRIPT_STAGE_RE.fullmatch(key)
    if m:
        stage = next((name for k, name, _ in SCRIPT_STAGES if k == m["stage"]), "thread")
        return m["script"], stage, m["text"]
    script, _, text = key.partition(": ")
    return script, "message", text


def script_findings(docs: list[dict]) -> tuple[list[dict], dict, str]:
    """#1858: the scripted-object entries of the documents -> (findings, figures, summary part). One finding per distinct
    error text (any script, any stage, any sweep), naming the scripts and the types that raised it; one per type that
    crashed the process or threw."""
    groups: dict[str, dict] = {}
    findings, types, broken, not_created = [], set(), 0, []
    for doc in docs:
        for t in doc.get("scripts") or []:
            types.add(t["type"])
            failed = t.get("failed") or []
            if "crash" in failed or "exception" in failed:
                k = "crash" if "crash" in failed else "exception"
                broken += 1
                findings.append({"weight": WEIGHT[k], "kind": k, "file": "", "line": 0, "name": t["type"], "sweep": doc.get("kind", ""),
                                 "failed": failed, "error": t.get("error", ""), "text": f'{t["type"]} (script {t.get("script", "")}, {doc.get("kind")}): {k}'
                                 + (f' ({t["error"]})' if t.get("error") else "")})
            if not t.get("created", True):
                not_created.append(t["type"])
            for key in t.get("errors") or []:
                script, stage, text = script_error(key)
                g = groups.setdefault(text, {"scripts": set(), "types": set(), "stages": set(), "sweeps": set()})
                g["scripts"].add(script)
                g["types"].add(t["type"])
                g["stages"].add(stage)
                g["sweeps"].add(doc.get("kind", ""))
    for text, g in groups.items():
        where = re.match(r"(.+?\.lua):(\d+):", text, re.I)
        scripts, names = sorted(g["scripts"], key=str.upper), sorted(g["types"], key=str.upper)
        shown = ", ".join(names[:8]) + (f" and {len(names) - 8} more" if len(names) > 8 else "")
        # In a two-player sweep an optional faction may have no player. Keep the error:
        # a nil player variable is a clue about context, not proof of the cause.
        missing = re.search(r"""['\x60"]\w*player(?:_\w+)?['"] \(a nil value\)""", text, re.I)
        context = "possible missing player: " if missing else ""
        findings.append({"weight": max(SCRIPT_WEIGHT[s] for s in g["stages"]), "kind": "script", "file": where[1] if where else "",
                         "line": int(where[2]) if where else 0, "name": scripts[0], "sweep": ", ".join(sorted(g["sweeps"])),
                         "scripts": scripts, "types": names, "stages": sorted(g["stages"]), "count": len(names), "error": text,
                         "context": "possible_missing_player" if missing else "",
                         "text": f'{context}{text} ({", ".join(sorted(g["stages"]))}; {len(names)} type(s), script(s) {", ".join(scripts)}): {shown}'})
    hit = {n for g in groups.values() for n in g["types"]}
    figures = {"scripted_types": len(types), "script_errors": len(groups), "types_with_errors": len(hit),
               "not_created": len(not_created), "crashed": broken}
    summary = (f"{len(types)} scripted types, {len(groups)} distinct script errors in {len(hit)} types"
               + (f", {broken} crashed or threw" if broken else "") + (f", {len(not_created)} not created" if not_created else ""))
    return findings, figures, summary


# #1869: a story sweep's findings. An event that crashed the process or threw weighs 5, a campaign whose story did not (fully) load
# 4, a plot script's error (a Lua thread, or Story_Event_Trigger) 3, a reward that failed 2: the sweep fires every event
# directly, skipping its trigger, so a template event a script fills in before firing it fails empty. The events it could
# not drive are listed at weight 1: one finding per event that did not fire, and one per plot of the load report's
# inventory that no started campaign's plot sets list (a tactical plot set: a battle loads it).
STORY_LUA_RE = re.compile(r"(?:story: Story_Event_Trigger\([^)]*\)|[^:]+: thread \d+ \([^)]*\)): (?P<text>.*)", re.S)
STORY_WEIGHT = {"crash": 5, "exception": 5, "story_start": 4, "story_lua": 3, "story_reward": 2, "undriven": 1, "undriven_trigger": 1}


def plot_base(plot: str) -> str:
    return re.split(r"[\\/]", plot)[-1].upper()


# The story system's lines that report what a reward did, not a failure (retail's own log lines, story_rewards_apply.cpp).
STORY_INFO = ("Moving fleet from ", "PlayerListClass::Switch_Sides: Switched to player index")


def norm_text(text: str) -> str:
    """Error or comment text with addresses and spacing that vary between occurrences folded."""
    return " ".join(re.sub(r"0x[0-9a-fA-F]+", "0x#", text).split())


def story_error(message: str) -> tuple[str, str] | None:
    """A story sweep message -> (kind, grouping text): story_reward for the story system's own line ("story: ..."),
    story_lua for a plot script's error (its Lua text, whatever event or thread raised it); None for a line that only
    reports what a reward did."""
    if message.startswith("story: ") and not message.startswith("story: Story_Event_Trigger("):
        text = message.removeprefix("story: ")
        return None if text.startswith(STORY_INFO) else ("story_reward", text)
    m = STORY_LUA_RE.fullmatch(message)
    return "story_lua", m["text"] if m else message


def story_findings(report: dict, docs: list[dict]) -> tuple[list[dict], dict, str]:
    events = [(doc, e) for doc in docs for e in doc.get("events") or []]
    campaigns = [c for doc in docs for c in doc.get("campaigns") or []]
    if not events and not campaigns:
        return [], {}, ""
    inventory = ((report.get("audit") or {}).get("run_inventory") or {}).get("story_events", [])
    where = {(e["plot"].upper(), e["event"].upper()): (e.get("file", ""), e.get("line", 0)) for e in inventory}
    findings, groups, starts = [], {}, {}
    swept, fired, triggered, tactical, tactical_fired, effects = set(), 0, 0, 0, 0, {}
    templates: list[str] = []
    undriven_events_by_type: dict[str, list[str]] = {}
    doc_undriven_triggers = sorted({t for doc in docs for t in (doc.get("undriven_triggers") or [])})
    for doc, e in events:
        key = (plot_base(e["plot"]), e["event"].upper())
        swept.add(key)
        is_fired = bool(e.get("fired"))
        fired += is_fired
        triggered += bool(e.get("triggered"))
        if e.get("tactical"):
            tactical += 1
            tactical_fired += is_fired
        effects[e.get("effect", "")] = effects.get(e.get("effect", ""), 0) + 1
        file, line = where.get(key, ("", 0))
        failed = e.get("failed") or []
        if e.get("trigger_reason") == "undriven_trigger_type" and e.get("event_type"):
            undriven_events_by_type.setdefault(e["event_type"], []).append(e["event"])
        for k in ("crash", "exception"):
            if k in failed:
                findings.append({"weight": STORY_WEIGHT[k], "kind": k, "file": file, "line": line, "name": e["event"], "sweep": doc.get("kind", ""),
                                 "text": f'{e["event"]} ({e["plot"]}, campaign {e["campaign"]}): {k}' + (f' ({e["error"]})' if e.get("error") else "")})
        if not is_fired and not failed:
            if e.get("trigger_reason") == "template_event":
                templates.append(e["event"])
            else:
                findings.append({"weight": 1, "kind": "undriven", "file": file, "line": line, "name": e["event"], "sweep": doc.get("kind", ""),
                                 "text": f'{e["event"]} ({e["plot"]}, campaign {e["campaign"]}) did not fire: {e.get("skipped", "")}'})
        for m in e.get("errors") or []:
            if not (error := story_error(m)):
                continue
            kind, text = error
            g = groups.setdefault((kind, norm_text(text)), {"events": [], "campaigns": set(), "first": (file, line)})
            g["events"].append(e["event"])
            g["campaigns"].add(e["campaign"])
    for (kind, text), g in groups.items():
        lua_at = re.match(r"(.+?\.lua):(\d+):", text, re.I)
        file, line = (lua_at[1], int(lua_at[2])) if lua_at else g["first"]
        names = sorted(set(g["events"]), key=str.upper)
        shown = ", ".join(names[:8]) + (f" and {len(names) - 8} more" if len(names) > 8 else "")
        findings.append({"weight": STORY_WEIGHT[kind], "kind": kind, "file": file, "line": line, "name": names[0], "sweep": "story",
                         "error": text, "events": names, "campaigns": sorted(g["campaigns"], key=str.upper), "count": len(names),
                         "text": f"{text} ({len(names)} event(s)): {shown}"})
    for c in campaigns:
        if c.get("error"):
            starts.setdefault(norm_text(c["error"]), []).append(c["campaign"])
    for error, names in starts.items():
        findings.append({"weight": STORY_WEIGHT["story_start"], "kind": "story_start", "file": "", "line": 0, "name": names[0], "sweep": "story",
                         "error": error, "campaigns": names, "count": len(names), "text": f'{error} ({len(names)} campaign(s)): {", ".join(names[:8])}'})
    if templates:
        names = sorted(set(templates), key=str.upper)
        shown = ", ".join(names[:8]) + (f" and {len(names) - 8} more" if len(names) > 8 else "")
        findings.append({"weight": 1, "kind": "undriven", "file": "", "line": 0, "name": "template_events", "sweep": "story",
                         "events": names, "count": len(names),
                         "text": f"{len(names)} template event(s) (empty reward parameters; filled by script): {shown}"})
    undriven_triggers = sorted(set(doc_undriven_triggers) | set(undriven_events_by_type))
    if undriven_triggers:
        parts = []
        for t in undriven_triggers:
            evs = sorted(set(undriven_events_by_type.get(t, [])), key=str.upper)
            parts.append(f"{t} ({len(evs)} event(s): {', '.join(evs[:4])}{'...' if len(evs) > 4 else ''})" if evs else t)
        findings.append({"weight": STORY_WEIGHT["undriven_trigger"], "kind": "undriven_trigger", "file": "", "line": 0,
                         "name": "undriven_triggers", "sweep": "story", "triggers": undriven_triggers,
                         "events_by_trigger": {k: sorted(set(v), key=str.upper) for k, v in sorted(undriven_events_by_type.items())},
                         "count": len(undriven_triggers),
                         "text": f"{len(undriven_triggers)} trigger type(s) the sweep cannot drive: {', '.join(parts)}"})
    unloaded: dict[str, list[dict]] = {}
    for e in inventory:
        if (e["plot"].upper(), e["event"].upper()) not in swept:
            unloaded.setdefault(e["plot"].upper(), []).append(e)
    for plot, evs in unloaded.items():
        findings.append({"weight": 1, "kind": "undriven", "file": evs[0].get("file", ""), "line": 0, "name": plot, "sweep": "story",
                         "count": len(evs), "text": f"{len(evs)} event(s) of {plot}: no plot set of a started campaign lists this plot "
                                                   "(a tactical plot set, loaded in a battle; or a campaign whose story did not load)"})
    total = len(inventory) or len(swept)
    reached = len(swept & set(where)) if inventory else fired
    errors = sum(len(g["events"]) for g in groups.values())
    figures = {"events": len(events), "fired": fired, "triggered": triggered, "tactical": tactical,
               "tactical_fired": tactical_fired, "template_events": len(templates),
               "undriven_triggers": undriven_triggers, "inventory": len(inventory), "reached": reached,
               "campaigns": len(campaigns), "campaigns_failed": sum(len(v) for v in starts.values()),
               "distinct_errors": len(groups), "effects": dict(sorted(effects.items()))}
    summary = (f"story: {fired} events fired" + (f" ({triggered} via triggers)" if triggered else "")
               + (f", {tactical_fired} tactical" if tactical else "")
               + f" in {len(campaigns)} campaign(s)" + (f", {reached} of {total} inventory events reached" if inventory else "")
               + f", {len(groups)} distinct error(s) in {errors} fire(s)"
               + (f", {figures['campaigns_failed']} campaign(s) whose story did not fully load" if starts else "")
               + (f", {len(undriven_triggers)} undriven trigger type(s)" if undriven_triggers else ""))
    return findings, figures, summary


def sweep_family(report: dict, sweeps: Sweeps) -> dict:
    family = {"family": "sweep", "title": "Directed sweep", "measured": bool(sweeps.docs), "findings": []}
    if not sweeps.docs:
        return dict(family, summary=sweeps.why)
    where = {t["name"].upper(): (t.get("file", ""), t.get("line", 0))
             for t in ((report.get("audit") or {}).get("run_inventory") or {}).get("types", [])}
    counts = {k: 0 for k, _, _ in INVARIANTS}
    findings, swept, kinds = [], 0, []
    for doc in sweeps.docs:
        kinds.append(doc.get("kind", "?") + (" scripts" if doc.get("scripts") else ""))
        passing = {}
        for row in doc.get("types", []):
            if row.get("context") and not row.get("failed"):
                passing.setdefault(row["type"], []).append(row["context"])
            if row.get("location_probe", {}).get("error") == "":
                passing.setdefault(row["type"], []).append(row["context"] + " location")
        for t in doc.get("types", []):
            swept += 1
            failed = t.get("failed") or []
            names = sorted({invariant(f) for f in failed}, key=lambda k: ORDER.get(k, len(ORDER)))
            for k in names:
                counts[k] = counts.get(k, 0) + 1
            if not names:
                continue
            file, line = where.get(t["type"].upper(), ("", 0))
            if t.get("context"):
                file, line = t.get("file", file), t.get("line", line)
            diagnostics = [measured_text(t, f) for f in failed]
            if "perception" in names:
                if t.get("error", "").startswith("script "):
                    diagnostics.append("Lua evaluator failed")
                hint = t.get("context_hint")
                if hint == "location":
                    diagnostics.append("token requires a location target")
                    retry = t.get("location_probe")
                    if retry and retry["error"]:
                        diagnostics.append("location failed: " + retry["error"])
                elif hint in ("galactic", "tactical", "land", "space"):
                    diagnostics.append(f"token requires {hint} context")
                modes = passing.get(t["type"])
                diagnostics.append("passes in " + ", ".join(modes) if modes else "no passing mode in this sweep")
            text = "; ".join(diagnostics) + (f' ({t["error"]})' if t.get("error") else "") \
                + (f' Lua: {" | ".join(t["lua_texts"])}' if t.get("lua_texts") else "")
            findings.append({"weight": max(WEIGHT.get(k, 1) for k in names), "kind": names[0], "file": file, "line": line,
                             "name": t["type"], "sweep": doc.get("kind", ""), "context": t.get("context", ""),
                             "failed": failed, "diagnostics": diagnostics, "error": t.get("error", ""),
                             "lua": t.get("lua_texts") or [], "text": f'{t["type"]} ({t.get("context", doc.get("kind"))}): {text}'})
    failed_types = len(findings)
    scripted, script_figures, script_summary = script_findings(sweeps.docs)
    findings += scripted
    story, story_figures, story_summary = story_findings(report, sweeps.docs)
    findings += story
    findings.sort(key=lambda x: (-x["weight"], ORDER.get(x["kind"], len(ORDER)), -x.get("count", 0), x["name"]))
    parts = [f"{n} {title}" for (k, title, _), n in ((i, counts[i[0]]) for i in INVARIANTS) if n]
    unit_summary = f"{swept} types, {failed_types} with failed invariants" + (": " + ", ".join(parts) if parts else "")
    summary = (f"{len(sweeps.docs)} sweep(s) ({', '.join(kinds)}) from {sweeps.source or 'given documents'}: "
               + "; ".join(x for x in (unit_summary if swept or not story_figures else "",
                                       script_summary if script_figures["scripted_types"] else "", story_summary) if x))
    figures = {"types": swept, "failed": failed_types, "invariants": counts}
    if script_figures["scripted_types"]:
        figures["scripts"] = script_figures
    if story_figures:
        figures["story"] = story_figures
    plain = [t["type"] for doc in sweeps.docs for t in doc.get("types", []) if t.get("plain_target") and not t.get("failed")]
    if plain:  # passed only after the plain target: a weapon their own type cannot take, or one that rarely bears
        figures["plain_target"] = plain
        summary += f"; {len(plain)} type(s) passed only against a plain target"
    return dict(family, summary=summary, figures=figures, findings=findings)


# ------------------------------------------------------------------------------------------------------------ the driver

def setup_folder(key: str) -> str:
    """A setup's folder name in the corpus runner's out root (run_corpus.py setup_file)."""
    return re.sub(r"[^A-Za-z0-9_.-]", "_", key)


def corpus_folder(out_root: str, key: str, today: str) -> str:
    """The setup's newest corpus folder (<out_root>/<date>/<setup>/), else today's: where run_audit.py --setup looks."""
    dates = sorted((d for d in os.listdir(out_root) if re.fullmatch(r"\d{4}-\d{2}-\d{2}", d)), reverse=True) \
        if os.path.isdir(out_root) else []
    for date in dates:
        if os.path.isdir(os.path.join(out_root, date, setup_folder(key))):
            return os.path.join(out_root, date, setup_folder(key))
    return os.path.join(out_root, today, setup_folder(key))


def installed_setups(exe: str, game: str, out: str) -> list[dict]:
    """The installed setups with data, as run_corpus.py discovers them: [{key, arg, name}]."""
    listed = os.path.join(out, "mod_list.json")
    if os.path.exists(listed):
        os.remove(listed)
    with open(os.path.join(out, "mod_list.txt"), "w", encoding="utf-8", errors="replace") as log:
        code = subprocess.run([os.path.abspath(exe), "--game", game, "--list-mods", "--json", listed], stdout=log,
                              stderr=subprocess.STDOUT).returncode
    if code != 0 or not os.path.isfile(listed):
        raise RuntimeError(f"alamo_mod_check --list-mods failed (exit {code}); see {os.path.join(out, 'mod_list.txt')}")
    with open(listed, encoding="utf-8") as f:
        mods = json.load(f)["mods"]
    return [{"key": m["key"], "arg": "STEAMMOD=" + m["key"] if m["kind"] == "workshop" else m["arg"], "name": m.get("name") or m["key"]}
            for m in mods if m.get("has_data")]


def setup_argument(key: str, setups: list[dict]) -> str:
    for setup in setups:
        if setup["key"].casefold() == key.casefold():
            return setup["arg"]
    return "STEAMMOD=" + key  # allow unlisted workshop variants


def setup_plan(key: str, kind: str, report: dict, corpus: dict) -> tuple[list[str], str | None]:
    """A setup's mod arguments (its resolved stack) and the map of `kind`: the corpus entry's <kind>_map when the stack
    mounts it, else the corpus runner's pick (the Official tab first, the mod's own maps first)."""
    if os.path.join(ROOT, "tools", "modcorpus") not in sys.path:
        sys.path.insert(0, os.path.join(ROOT, "tools", "modcorpus"))
    import run_corpus  # noqa: E402  (the corpus runner's own map choice and settings merge)
    stack = report.get("stack") or {}
    settings = run_corpus.merged_settings(corpus, key, [m.get("key") for m in stack.get("mods", [])] or [key])
    args = stack.get("args") or report.get("args") or ["STEAMMOD=" + key]
    return args, None if kind not in ("space", "land") else run_corpus.Runner.pick_map(report, kind, settings.get(kind + "_map"))


def check_report(mod_check: str, game: str, key: str) -> dict:
    """The setup's load report (alamo_mod_check --resolve --json with the installed argument, as run_audit.py --setup runs it)."""
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "report.json")
        try:
            arg = setup_argument(key, installed_setups(mod_check, game, tmp))
        except RuntimeError as e:
            raise SystemExit(f"sweep: {e}") from e
        r = subprocess.run([os.path.abspath(mod_check), "--game", game, "--resolve", "--json", path, arg],
                           capture_output=True, text=True, errors="replace")
        if r.returncode not in (0, 1) or not os.path.isfile(path):
            raise SystemExit(f"sweep: alamo_mod_check failed for setup {key} (exit {r.returncode}): {(r.stdout + r.stderr)[-400:]}")
        with open(path, encoding="utf-8", errors="replace") as f:
            return json.load(f)


def run_once(cmd: list[str], progress: str, stall: float) -> tuple[int, str]:
    """One alamo_headless run; killed (exit -1) when its progress file has not changed for `stall` seconds: a group that
    hangs is ended like one that crashes."""
    with tempfile.TemporaryFile("w+", encoding="utf-8", errors="replace") as log_file:
        p = subprocess.Popen(cmd, stdout=log_file, stderr=subprocess.STDOUT, text=True)
        last = time.monotonic()
        seen = None
        while True:
            try:
                p.wait(timeout=1.0)
                break
            except subprocess.TimeoutExpired:
                pass
            stamp = os.path.getmtime(progress) if os.path.exists(progress) else None
            if stamp != seen:
                seen, last = stamp, time.monotonic()
            elif time.monotonic() - last > stall:
                p.kill()
                p.wait()
                return -1, f"no progress for {stall:.0f} s: killed"
        log_file.seek(0)
        return p.returncode, log_file.read()


def coverage_path(out: str, attempt: int) -> str:
    """#1865: the alamo.run_coverage document of one run of the sweep, beside its document (OUT without .json, then
    .coverage.json; a resumed run's .resume<N>.coverage.json), where the run coverage family reads *.coverage.json."""
    base = out[:-5] if out.lower().endswith(".json") else out
    return f"{base}.coverage.json" if attempt == 0 else f"{base}.resume{attempt}.coverage.json"


def sweep(exe: str, kind: str, out: str, extra: list[str], exit_at: str | None = None, log=print, stall: float = 900.0) -> int:
    """alamo_headless --sweep KIND --sweep-out OUT, resumed after each early end (a crash, or no progress for `stall`
    seconds). `exit_at` (tests) ends the first run while that type is fielded. Each run writes its run coverage
    (coverage_path), checkpointed after each completed group. Returns the last run's exit code (0: the document is written)."""
    progress = out + ".progress"
    base = coverage_path(out, 0).removesuffix(".coverage.json")
    resumes = [path for path in glob.glob(glob.escape(base) + ".resume*.coverage.json")
               if re.fullmatch(r"\.resume[0-9]+\.coverage\.json", path[len(base):])]
    for stale in [progress, coverage_path(out, 0), *resumes]:
        if os.path.exists(stale):
            os.remove(stale)
    cmd = [os.path.abspath(exe), "--sweep", kind, "--sweep-out", out, "--quiet"] + extra
    rc, text = run_once(cmd + ["--audit-out", coverage_path(out, 0)] + (["--sweep-exit-at", exit_at] if exit_at else []), progress, stall)
    for attempt in range(10000):  # each early end costs one type: bounded by the types
        if rc in (0, 2) or not os.path.exists(progress):
            break
        log(f"sweep {kind}: the run ended early (exit {rc}); resuming ({attempt + 1})")
        rc, text = run_once(cmd + ["--sweep-resume", "--audit-out", coverage_path(out, attempt + 1)], progress, stall)
    for line in [x for x in text.splitlines() if x.startswith("sweep ") or "error" in x.lower()][-3:]:
        log(line)
    return rc


def selftest(exe: str | None, out: str | None) -> int:
    assert measured_text({"weapons": [{"type": "G", "weapon": "W", "silence_reason": "below_min_range"}]},
                         "fired:G/W") == "fired:G/W (below_min_range)"
    assert measured_text({"abilities": [{"ability": "HUNT", "reject_reason": "invalid target"}]},
                         "ability:HUNT") == "ability:HUNT (invalid target)"
    doc = {"schema": SWEEP_SCHEMA, "kind": "space", "types": [
        {"type": "Good", "failed": [], "error": ""},
        {"type": "Mute", "failed": ["fired:Mute/HP_A", "damage"], "error": ""},
        {"type": "Boom", "failed": ["crash"], "error": "the process ended while the group was fielded"},
        {"type": "Slow", "failed": ["stuck"], "error": ""}]}
    report = {"audit": {"run_inventory": {"types": [{"name": "MUTE", "file": "Data\\XML\\Units.xml", "line": 7}]}}}
    fam = sweep_family(report, Sweeps([doc], "canned"))
    assert fam["measured"] and [x["name"] for x in fam["findings"]] == ["Boom", "Mute", "Slow"], fam
    mute = fam["findings"][1]
    assert (mute["kind"], mute["weight"], mute["file"], mute["line"]) == ("fired", 4, "Data\\XML\\Units.xml", 7), mute
    assert fam["figures"] == {"types": 4, "failed": 3, "invariants": dict(
        {k: 0 for k, _, _ in INVARIANTS}, crash=1, fired=1, damage=1, stuck=1)}, fam["figures"]
    assert "4 types, 3 with failed invariants: 1 process ended, 1 weapon never fired, 1 no damage dealt, 1 stuck" in fam["summary"]
    plain = sweep_family(report, Sweeps([{"schema": SWEEP_SCHEMA, "kind": "space", "types": [
        {"type": "Ghost", "failed": [], "plain_target": "Target"}, {"type": "Good", "failed": [], "plain_target": ""}]}], "canned"))
    assert plain["figures"]["plain_target"] == ["Ghost"] and "1 type(s) passed only against a plain target" in plain["summary"], plain
    none = sweep_family(report, Sweeps())
    assert not none["measured"] and not none["findings"] and "no sweep document" in none["summary"], none
    # #1858: one finding per distinct script error, whatever script, stage or sweep raised it
    missing = {"type": "Hero", "script": "Hero", "created": True, "failed": ["lua"],
               "errors": ["Hero: thread: attempt to index local 'optional_player' (a nil value)"]}
    context = script_findings([{"scripts": [missing]}])[0][0]
    assert context["context"] == "possible_missing_player" and "possible missing player" in context["text"], context
    lower = "Data\\Scripts\\Library\\Loader.lua:153: bad argument ## to `lower' (string expected, got nil)"
    scripted = {"schema": SWEEP_SCHEMA, "kind": "space", "types": [], "scripts": [
        {"type": "Hero_A", "script": "Survivor", "created": True, "errors": [f"Survivor: load: {lower}"], "failed": ["lua"]},
        {"type": "Pirate", "script": "Pirate", "created": True, "errors": [f"Pirate: load: {lower}"], "failed": ["lua"]},
        {"type": "Spawner", "script": "Spawner", "created": True, "failed": ["lua"], "errors": [
            "Spawner: SCRIPT ERROR: LuaSpawnUnitCommandClass -- Invalid parameter for player.",
            "Spawner: thread error: thread # (main): Data\\Scripts\\GameObject\\Spawner.lua:9: attempt to call nil"]},
        {"type": "Quiet", "script": "Quiet", "created": True, "errors": [], "failed": []},
        {"type": "Boom2", "script": "Boom2", "created": False, "errors": [], "failed": ["crash"], "error": "ended"}]}
    land = {"schema": SWEEP_SCHEMA, "kind": "land", "types": [], "scripts": [
        {"type": "Hero_B", "script": "Survivor", "created": True, "failed": ["lua"], "errors": [
            f"Survivor: load: {lower}", "Survivor: Base_Definitions (release): Data\\Scripts\\GameObject\\Survivor.lua:4: x"]}]}
    fam = sweep_family(report, Sweeps([scripted, land], "canned"))
    got = [(x["kind"], x["weight"], x.get("count"), x["file"], x["line"]) for x in fam["findings"]]
    assert got == [("crash", 5, None, "", 0), ("script", 4, 3, "Data\\Scripts\\Library\\Loader.lua", 153),
                   ("script", 3, 1, "", 0), ("script", 3, 1, "Data\\Scripts\\GameObject\\Spawner.lua", 9),
                   ("script", 2, 1, "Data\\Scripts\\GameObject\\Survivor.lua", 4)], got
    loader = fam["findings"][1]
    assert (loader["scripts"], loader["types"], loader["stages"], loader["sweep"]) == (
        ["Pirate", "Survivor"], ["Hero_A", "Hero_B", "Pirate"], ["load"], "land, space"), loader
    assert fam["figures"]["scripts"] == {"scripted_types": 6, "script_errors": 4, "types_with_errors": 4, "not_created": 1,
                                         "crashed": 1}, fam["figures"]
    assert "6 scripted types, 4 distinct script errors in 4 types, 1 crashed or threw, 1 not created" in fam["summary"], fam
    # #1869: the story sweep's events, campaigns and the load report's inventory
    nil = "Data\\Scripts\\Story\\Plot.lua:12: attempt to index a nil value"
    story = {"schema": SWEEP_SCHEMA, "kind": "story", "types": [], "scripts": [], "campaigns": [
        {"campaign": "Main", "error": ""}, {"campaign": "Broken_A", "error": "story not started: story: cannot read X.xml\r\n\tB"},
        {"campaign": "Broken_B", "error": "story not started: story: cannot read X.xml\r\n\tB"}], "events": [
        {"campaign": "Main", "plot": "Conquests\\Plot_A.xml", "event": "Start", "fired": True, "effect": "applied", "errors": [], "failed": []},
        {"campaign": "Main", "plot": "Conquests\\Plot_A.xml", "event": "Talk", "fired": True, "effect": "none", "failed": [],
         "errors": [f"story: Story_Event_Trigger(Talk): {nil}"]},
        {"campaign": "Main", "plot": "Conquests\\Plot_A.xml", "event": "Later", "fired": True, "effect": "none", "failed": [],
         "errors": [f"Plot: thread 0 (main): {nil}", "story: REVEAL_PLANET failed due to unknown planet type ''",
                    "story: Moving fleet from A to B"]},
        {"campaign": "Main", "plot": "Conquests\\Plot_A.xml", "event": "Off", "fired": False, "effect": "applied", "failed": [],
         "errors": [], "skipped": "disabled when its turn came"},
        {"campaign": "Main", "plot": "Conquests\\Plot_A.xml", "event": "Boom", "fired": False, "effect": "", "failed": ["crash"],
         "errors": [], "error": "the process ended while the event fired"}]}
    inv = {"audit": {"run_inventory": {"story_events": [
        {"plot": "PLOT_A.XML", "event": e, "file": "Data\\XML\\Conquests\\Plot_A.xml", "line": i}
        for i, e in enumerate(("Start", "Talk", "Later", "Off", "Boom"), 3)] + [
        {"plot": "TACTICAL.XML", "event": e, "file": "Data\\XML\\Tactical.xml", "line": 2} for e in ("Win", "Lose")]}}}
    fam = sweep_family(inv, Sweeps([story], "canned"))
    assert [x["error"] for x in fam["findings"] if x["kind"].startswith("story_")] == [
        "story not started: story: cannot read X.xml B", nil, "REVEAL_PLANET failed due to unknown planet type ''"]
    got = [(x["kind"], x["weight"], x.get("count"), x["name"]) for x in fam["findings"]]
    assert got == [("crash", 5, None, "Boom"), ("story_start", 4, 2, "Broken_A"), ("story_lua", 3, 2, "Later"),
                   ("story_reward", 2, 1, "Later"), ("undriven", 1, 2, "TACTICAL.XML"), ("undriven", 1, None, "Off")], got
    assert (fam["findings"][2]["file"], fam["findings"][2]["line"]) == ("Data\\Scripts\\Story\\Plot.lua", 12), fam["findings"][2]
    assert (fam["findings"][0]["file"], fam["findings"][0]["line"]) == ("Data\\XML\\Conquests\\Plot_A.xml", 7), fam["findings"][0]
    assert fam["figures"]["story"] == {"events": 5, "fired": 3, "triggered": 0, "tactical": 0, "tactical_fired": 0,
                                       "template_events": 0, "undriven_triggers": [], "inventory": 7, "reached": 5,
                                       "campaigns": 3, "campaigns_failed": 2, "distinct_errors": 2,
                                       "effects": {"": 1, "applied": 2, "none": 2}}, fam["figures"]
    assert fam["summary"].endswith("story: 3 events fired in 3 campaign(s), 5 of 7 inventory events reached, 2 distinct error(s) in 3 fire(s), "
                                   "2 campaign(s) whose story did not fully load"), fam["summary"]
    # #1886: triggered, tactical, template events and undriven trigger types
    story_v4 = {"schema": SWEEP_SCHEMA, "kind": "story", "types": [], "scripts": [],
                "undriven_triggers": ["STORY_CAPTURE_HERO", "STORY_DIFFICULTY_LEVEL"],
                "campaigns": [{"campaign": "Main", "error": ""}], "events": [
        {"campaign": "Main", "plot": "Plot_A.xml", "event": "Trig", "event_type": "STORY_FLAG", "fired": True, "triggered": True,
         "trigger_via": "clock", "trigger_reason": "", "tactical": False, "effect": "applied", "errors": [], "failed": []},
        {"campaign": "Main", "plot": "Tac.xml", "event": "TacWin", "event_type": "STORY_VICTORY", "fired": True, "triggered": True,
         "trigger_via": "trigger:BattleEnded#1", "trigger_reason": "", "tactical": True, "effect": "applied", "errors": [], "failed": []},
        {"campaign": "Main", "plot": "Plot_A.xml", "event": "Tmpl", "event_type": "STORY_AI_NOTIFICATION", "fired": False, "triggered": False,
         "trigger_via": "", "trigger_reason": "template_event", "tactical": False, "effect": "applied", "errors": [], "failed": [],
         "skipped": "template event (empty reward parameters; filled by script)"},
        {"campaign": "Main", "plot": "Plot_A.xml", "event": "Diff", "event_type": "STORY_DIFFICULTY_LEVEL", "fired": True, "triggered": False,
         "trigger_via": "", "trigger_reason": "undriven_trigger_type", "tactical": False, "effect": "applied", "errors": [], "failed": []}]}
    fam_v4 = sweep_family({}, Sweeps([story_v4], "canned"))
    assert fam_v4["figures"]["story"]["triggered"] == 2 and fam_v4["figures"]["story"]["tactical"] == 1, fam_v4["figures"]
    assert fam_v4["figures"]["story"]["template_events"] == 1, fam_v4["figures"]
    assert fam_v4["figures"]["story"]["undriven_triggers"] == ["STORY_CAPTURE_HERO", "STORY_DIFFICULTY_LEVEL"], fam_v4["figures"]
    ut = next(x for x in fam_v4["findings"] if x["kind"] == "undriven_trigger")
    assert "STORY_DIFFICULTY_LEVEL (1 event(s): Diff)" in ut["text"], ut
    if exe:
        assert out, "--selftest with --exe needs --out"
        os.makedirs(out, exist_ok=True)
        path = os.path.join(out, "synthetic.sweep.json")
        if os.path.exists(path):
            os.remove(path)
        other = path[:-5] + ".scripts.coverage.json"
        with open(other, "w", encoding="utf-8") as f:
            f.write("{}")
        rc = sweep(exe, "synthetic", path, ["--workers", "4"], exit_at="SWP_Corvette", log=lambda s: None)
        assert os.path.exists(other), "running one sweep deleted another sweep's coverage"
        assert rc == 0 and os.path.isfile(path), rc
        got = sweep_family({}, Sweeps.from_paths([path]))
        assert [(x["name"], x["kind"]) for x in got["findings"]] == [
            ("SWP_Corvette", "crash"), ("SWP_Dud_Frigate", "fired"), ("SWP_Slow_Frigate", "fire_rate"),
            ("SWP_Misread_Corvette", "speed"),
            ("SWP_Stalled_Frigate", "moved"), ("SWP_Lua_Corvette", "lua"),
            ("SWP_Misread_Turbo_Corvette", "ability_effect")], got
        misread = next(x for x in got["findings"] if x["name"] == "SWP_Misread_Corvette")
        assert "speed (measured " in misread["text"] and ", data 3)" in misread["text"], misread
        turbo = next(x for x in got["findings"] if x["name"] == "SWP_Misread_Turbo_Corvette")
        assert turbo["failed"] == ["ability_effect:TURBO/SPEED", "ability_duration:TURBO"], turbo
        assert "SPEED (measured 1.5, data 0.75)" in turbo["text"] and "TURBO (measured 59, data 30)" in turbo["text"], turbo
        assert got["figures"]["types"] == 22, got
        assert "no_target_in_category" in got["findings"][1]["text"], got
        slow = got["findings"][2]
        assert "fire_rate:SWP_Slow_Frigate/HP_SWP_Slow (measured " in slow["text"] and "data 30)" in slow["text"], slow
        # The completed frigate precedes the forced crash. The resumed process counts only its own groups.
        first = load_coverage(coverage_path(path, 0))
        assert "SWP_Frigate" in {c["type"] for c in first["objects_created"]}, first
        assert "SWP_Dud_Frigate" not in {c["type"] for c in first["objects_created"]}, first
        swept = load_documents([path])[0]
        assert first["build_id"] == swept["build_id"]
        assert first["mods"] == swept["mods"] == []
        station = {a["ability"].upper() for a in load_coverage(coverage_path(path, 1))["ability_events"]
                   if a["type"] == "SWP_Station" and a["event"] == "EffectOn"}
        assert {"BLAST_ABILITY", "COMBAT_BONUS_ABILITY"} <= station, station
        resumed = load_coverage(coverage_path(path, 1))
        assert resumed["schema"] == "alamo.run_coverage" and {"mode": "space", "type": "SWP_Dud_Frigate"} in [
            {k: c[k] for k in ("mode", "type")} for c in resumed["objects_created"]], resumed["objects_created"]
        # #1858: the scripted-object sweep of the synthetic markers. SWP_Scoring_Reader's top level reads a GlobalValue the
        # scoring script set (#1855), so it is no finding.
        scripts = os.path.join(out, "synthetic.scripts.sweep.json")
        rc = sweep(exe, "synthetic", scripts, ["--workers", "4", "--sweep-scripts"], log=lambda s: None)
        assert rc == 0 and os.path.isfile(scripts), rc
        got = sweep_family({}, Sweeps.from_paths([scripts]))
        assert [(x["name"], x["stages"], x["types"]) for x in got["findings"]] == [
            ("SWP_Base_Error", ["Base_Definitions", "release"], ["SWP_Base_Error_A", "SWP_Base_Error_B"]),
            *([("SWP_Four_Errors", ["thread"], ["SWP_Lua_Corvette"])] * 4),
            ("SWP_Lifecycle", ["On_Death"], ["SWP_Scripted"]),
            ("SWP_Resume_Error", ["thread"], ["SWP_Resume_Error"])], got["findings"]
        assert got["figures"]["scripts"]["scripted_types"] == 7, got
        ran = load_coverage(coverage_path(scripts, 0))  # #1865: the scripts the sweep ran are in its run coverage
        assert any(x["path"].endswith("SWP_Clean.lua") for x in ran["scripts"]), ran["scripts"]
        assert any(x["effect"] == "partial" and x["name"] == "GameObjectWrapper.Get_AI_Power_Vs_Unit"
                   for x in ran["binding_gaps"]), ran["binding_gaps"]
        assert any(x["kind"] == "script_error" and x["count"] >= 2 for x in ran["compat_issues"]), ran["compat_issues"]
        assert any("é" in x["subject"] for x in ran["compat_issues"]), "non-UTF-8 Lua error lost"
        # #1864: --sweep-types takes NAME, PREFIX*, *SUFFIX and *INFIX*; a pattern that names no type is an error
        picked = os.path.join(out, "picked.sweep.json")
        rc = sweep(exe, "synthetic", picked, ["--sweep-scripts", "--sweep-types", "*error_b,*SCORING*,SWP_Clean"], log=lambda s: None)
        with open(picked, encoding="utf-8") as f:
            names = [t["type"] for t in json.load(f)["scripts"]]
        assert rc == 0 and names == ["SWP_Scoring_Reader", "SWP_Base_Error_B", "SWP_Clean"], (rc, names)
        os.remove(picked)
        lines: list[str] = []
        rc = sweep(exe, "synthetic", picked, ["--sweep-scripts", "--sweep-types", "SWP_Base*,*Boarding_Shuttle"], log=lines.append)
        assert rc == 2 and not os.path.exists(picked) and any("*Boarding_Shuttle names no scripted space type" in x for x in lines), (rc, lines)
        # #1869 / #1886: the synthetic story, its first run ended while SWP_Story_Credits fires: the resume records that
        # event as a crash and drives the rest through their triggers plus the tactical plot set in a battle
        story_path = os.path.join(out, "story.sweep.json")
        rc = sweep(exe, "story-synthetic", story_path, [], exit_at="SWP_Story_Credits", log=lambda s: None)
        assert rc == 0 and os.path.isfile(story_path), rc
        campaigns = {c["campaign"]: c["error"] for c in load_coverage(story_path)["campaigns"]}
        assert set(campaigns) == {"SWP_Story", "SWP_Missing"}, campaigns
        assert not campaigns["SWP_Story"] and "SWP_Absent.xml" in campaigns["SWP_Missing"], campaigns
        got = sweep_family({}, Sweeps.from_paths([story_path]))
        assert [(x["kind"], x["name"]) for x in got["findings"]] == [
            ("crash", "SWP_Story_Credits"), ("story_start", "SWP_Missing"),
            ("story_lua", "SWP_Story_Lua_Error"), ("story_reward", "SWP_Story_Bad_Planet"),
            ("story_reward", "SWP_Story_Unknown_Reward"), ("undriven_trigger", "undriven_triggers"),
            ("undriven", "template_events"), ("undriven", "SWP_Story_Disabled")], got["findings"]
        st = got["figures"]["story"]
        assert st["events"] == 16 and st["fired"] == 13 and st["triggered"] == 11 and st["tactical"] == 5 and st["tactical_fired"] == 5, st
        assert st["template_events"] == 1 and "STORY_DIFFICULTY_LEVEL" in st["undriven_triggers"], st
        assert "STORY_UNIT_PROXIMITY" in st["undriven_triggers"], st
        assert "attempt to index local `t'" in got["findings"][2]["text"], got
        # #2560: the events after the crash fired in a session without the ones before it
        restart, = load_coverage(story_path)["restarts"]
        assert (restart["reason"], restart["after"]) == ("crash", "SWP_Story_Credits"), restart
        events = {e["event"] for e in load_coverage(story_path)["events"]}
        assert "SWP_Story_Lua_Error" in restart["affected"] and restart["first"] in restart["affected"], restart
        assert "SWP_Story_Credits" not in restart["affected"] and set(restart["affected"]) < events, restart
        fired = {(e["plot"], e["event"]) for e in load_coverage(coverage_path(story_path, 1))["story_events"]}
        assert ("SWP_Story.xml", "SWP_Story_Lua_Error") in fired and ("SWP_Story.xml", "SWP_Story_Credits") not in fired, fired
        assert ("SWP_Tactical.xml", "SWP_Tac_Victory") in fired and ("SWP_Tactical_Land.xml", "SWP_Tac_Land_Undriven") in fired, fired
        for mode in ("galactic", "perception"):
            output = os.path.join(out, mode + ".sweep.json")
            assert sweep(exe, mode + "-synthetic", output, [], log=lambda s: None) == 0
            cases = load_documents([output])[0]["types"]
            if mode == "galactic":
                built = {x["type"]: x for x in cases}
                assert built["SWP_Factory"]["restricted_planet_checked"]
                assert not built["SWP_Factory"]["failed"] and built["SWP_Factory"]["sold"], built
                assert built["SWP_Factory"]["cost"] == 70 and built["SWP_Factory"]["frames"] == 61
                assert built["SWP_Factory"]["current_limit_checked"]
                ship = built["SWP_Probe_Ship"]
                assert ship["completed"] and ship["moved"] and ship["sold"] and not ship["failed"], ship
                assert ship["lifetime_limit_checked"] and ship["current_limit_checked"], ship
                upgrade = built["SWP_Base_Upgrade"]
                assert upgrade["completed"] and not upgrade["failed"], upgrade
                findings = sweep_family({}, Sweeps.from_paths([output]))["findings"]
                signals = {x["name"]: (x["kind"], x["weight"]) for x in findings}
                assert signals["SWP_Lost_Ship"] == ("spawn", 4), signals
                assert signals["SWP_No_Dummy"] == ("no_galactic_dummy", 1), signals
                assert built["SWP_Misread_Factory"]["failed"] == ["build_cost"] and not built["SWP_Misread_Factory"]["sold"], built
            else:
                assert len(cases) == 45, cases
                assert next(x for x in cases if x["type"] == "SWP_Force" and x["context"] == "galactic")["value"] == 0
                for context in ("galactic", "space", "land"):
                    values = {x["type"]: x for x in cases if x["context"] == context}
                    assert values["SWP_Constant"]["value"] == 7 and not values["SWP_Constant"]["failed"]
                    assert values["SWP_Unknown"]["failed"] == ["perception"] and values["SWP_Divide"]["failed"], values
                    assert "SWP_Absent" in values["SWP_Bad_Type"]["error"], values
                    assert values["SWP_Bad_Category"]["failed"], values
                    assert values["SWP_Overflow"]["error"] == "non-finite" and values["SWP_Overflow"]["value"] is None
                    assert not values["SWP_Unknown"].get("context_hint")
                    assert not values["SWP_Constant"].get("context_hint")
                    if context == "galactic":
                        assert values["SWP_Home"]["value"] == 1, values["SWP_Home"]
                        assert values["SWP_Goals"]["value"] == 0, values["SWP_Goals"]
                        assert values["SWP_Defender"]["context_hint"] == "tactical"
                    else:
                        assert values["SWP_Force"]["context_hint"] == "galactic"
                        assert values["SWP_Location"]["context_hint"] == "location"
                        assert values["SWP_Location"]["location_probe"]["error"] == ""
                        assert values["SWP_Location"]["location_probe"]["value"] is not None
                        assert values["SWP_Location"]["error"] == "token Variable_Target.EnemyForce"
                        assert not values["SWP_Defender"]["failed"]
                        assert values["SWP_Region"]["failed"] and not values["SWP_Region"]["location_probe"]["error"]
                        assert values["SWP_Start"]["location_probe"]["error"] == "", values["SWP_Start"]
                        if context == "space":
                            assert values["SWP_Bomb"]["context_hint"] == "land"
                    if context == "space":
                        assert values["SWP_Target"]["value"] == 1, values
            findings = sweep_family({}, Sweeps(load_documents([output])))["findings"]
            assert findings
            if mode == "perception":
                defender = next(x for x in findings if x["name"] == "SWP_Defender")
                assert "token requires tactical context" in defender["text"] and "passes in" in defender["text"]
                location = [x for x in findings if x["name"] == "SWP_Location" and x["context"] != "galactic"]
                assert len(location) == 2 and all("requires a location target" in x["text"] and
                                                  "Variable_Target.EnemyForce" in x["text"] and
                                                  "space location, land location" in x["text"] for x in location)
                unknown = [x for x in findings if x["name"] == "SWP_Unknown"]
                assert {x["context"] for x in unknown} == {"galactic", "space", "land"}
                assert all("SWP_Missing" in x["text"] and x["file"].endswith("Sweep.xml") for x in unknown)
        restart_selftest(exe, os.path.join(out, "restarts"))
    setup_selftest()
    print("sweep selftest: OK")
    return 0


def load_coverage(path: str) -> dict:
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def coverage_total(paths: list[str]) -> dict:
    """What a reader of run coverage documents adds up: counts summed, script lines united."""
    total: dict = {}
    for path in paths:
        for table, rows in load_coverage(path).items():
            if table == "scripts":
                total.update({(table, row["path"], line): 1 for row in rows for line in row["lines"]})
            elif isinstance(rows, list) and table != "mods":
                for row in rows:
                    key = (table, *(str(v) for k, v in row.items() if k != "count"))
                    total[key] = total.get(key, 0) + row["count"]
    return total


def restart_selftest(exe: str, out: str) -> None:
    """#2560: a sweep of five groups per battle, ended at different places and resumed."""
    os.makedirs(out, exist_ok=True)

    def run(name: str, attempt: int, *extra: str, batch: int = 5, workers: int = 4) -> int:
        path = os.path.join(out, name + ".json")
        return subprocess.run([os.path.abspath(exe), "--sweep", "synthetic", "--quiet", "--sweep-out", path, "--audit-out", coverage_path(path, attempt),
                               "--sweep-batch", str(batch), "--workers", str(workers), *extra], stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode

    def document(name: str) -> dict:
        return load_coverage(os.path.join(out, name + ".json"))

    def journal(name: str) -> str:
        return os.path.join(out, name + ".json.progress")

    def rewrite(name: str, keep) -> None:
        """Keeps the journal lines `keep` says."""
        with open(journal(name), encoding="utf-8") as f:
            lines = f.readlines()
        with open(journal(name), "w", encoding="utf-8", newline="") as f:
            f.writelines(line for i, line in enumerate(lines) if keep(line, i == len(lines) - 1))

    def interrupt(name: str, at: str, **options) -> None:
        """Ends the sweep between two groups, `at` the next one."""
        assert run(name, 0, "--sweep-exit-at", at, **options) == 70
        rewrite(name, lambda line, last: not last)

    def restarts(name: str) -> list[tuple]:
        return [(r["reason"], r["first"], r["after"], r["affected"]) for r in document(name)["restarts"]]

    def rows(name: str) -> dict:
        return {t["type"]: t for t in document(name)["types"]}

    for stale in glob.glob(os.path.join(glob.escape(out), "*")):
        os.remove(stale)
    assert run("full", 0) == 0
    full, full_rows = document("full"), rows("full")
    names = list(full_rows)
    assert full["batch"] == 5 and full["restarts"] == [] and len(names) == 22, full
    totals = coverage_total([os.path.join(out, "full.coverage.json")])
    # Ended before the 2nd and 3rd group of a battle, at a battle's start and twice in one battle; another worker count.
    for name, stops in (("second", [6]), ("third", [7]), ("clean", [5]), ("twice", [7, 9])):
        for attempt, i in enumerate(stops):
            assert run(name, attempt, "--sweep-exit-at", names[i], *(["--sweep-resume"] if attempt else [])) == 70
            rewrite(name, lambda line, last: not last)
        assert run(name, len(stops), "--sweep-resume", workers=0) == 0
        assert document(name) == full, f"{name}: the resumed document differs from the continuous one"
        got = coverage_total([coverage_path(os.path.join(out, name + ".json"), n) for n in range(len(stops) + 1)])
        assert got == totals, (name, [(k, got.get(k), totals.get(k)) for k in got.keys() | totals.keys() if got.get(k) != totals.get(k)][:5])
    # A group that ends the process every time is recorded once and not fielded again. The rest of its battle is marked,
    # also when that part is interrupted and restored, and the next battle starts where it always does.
    after_crash = [("crash", names[7], names[6], names[7:10])]
    for name, again in (("crash", None), ("crash_then_stop", names[8])):
        assert run(name, 0, "--sweep-exit-at", names[6]) == 70
        if again:
            assert run(name, 1, "--sweep-resume", "--sweep-exit-at", again) == 70
            rewrite(name, lambda line, last: not last)
        assert run(name, 2, "--sweep-resume", "--sweep-exit-at", names[6]) == 0
        assert restarts(name) == after_crash, restarts(name)
        got = rows(name)
        assert got[names[6]]["failed"] == ["crash"], got[names[6]]
        assert all(got[n] == full_rows[n] for n in names[:6] + names[10:]), name
    assert document("crash") == document("crash_then_stop")
    # A process that ends while it restores a battle: the groups keep their results and the next resume does not try again.
    interrupt("replay", names[7])
    assert run("replay", 1, "--sweep-resume", "--sweep-exit-at", names[5]) == 70
    assert run("replay", 2, "--sweep-resume", "--sweep-exit-at", names[5]) == 0
    assert restarts("replay") == [("restart", names[7], "", names[7:10])], restarts("replay")
    assert all(rows("replay")[n] == full_rows[n] for n in names[:7] + names[10:])
    # A group that gives another result than the recorded one: the battle is not the recorded one, so it starts afresh.
    interrupt("differs", names[7])
    with open(journal("differs"), encoding="utf-8") as f:
        text = f.read()
    with open(journal("differs"), "w", encoding="utf-8", newline="") as f:
        f.write(re.sub(rf'(done\t{names[5]}\t.*"damage": )', r"\g<1>1", text))
    assert run("differs", 1, "--sweep-resume") == 0
    assert restarts("differs") == [("restart", names[7], "", names[7:10])], restarts("differs")
    # Another --sweep-batch: the groups whose battle started elsewhere are marked, the later battles are those of the new one.
    assert run("four", 0, batch=4) == 0
    interrupt("rebatch", names[7])
    assert run("rebatch", 1, "--sweep-resume", batch=4) == 0
    assert restarts("rebatch") == [("restart", names[0], "", [names[4]]), ("restart", names[5], "", names[5:8])], restarts("rebatch")
    assert document("rebatch")["batch"] == 4 and all(rows("rebatch")[n] == rows("four")[n] for n in names[:4] + names[8:])
    # Another type list: names[1] was not there when names[2] was recorded.
    interrupt("types", names[3], batch=5)
    rewrite("types", lambda line, last: line.split("\t")[1].strip() != names[1])
    assert run("types", 1, "--sweep-resume") == 0
    assert restarts("types") == [("restart", names[0], "", [names[2]]), ("restart", names[3], "", names[3:5])], restarts("types")
    assert all(rows("types")[n] == full_rows[n] for n in names[:2] + names[5:])
    # Other inputs, and a journal from before battles were recorded: nothing vouches for the recorded results.
    for name, reason, extra in (("inputs", "inputs", ["--seed", "2"]), ("old", "unrecorded", [])):
        interrupt(name, names[7])
        if name == "old":
            rewrite(name, lambda line, last: line.startswith(("begin\t", "done\t")))
        assert run(name, 1, "--sweep-resume", *extra) == 0
        assert restarts(name) == [(reason, "", "", names[:7]), ("restart", names[7], "", names[7:10])], restarts(name)
    # A story sweep restores nothing: the events after a resume are marked, a second resume keeps the marks, and a journal
    # from before says nothing about its events.
    def story(name: str, attempt: int, *extra: str) -> int:
        return run(name, attempt, "--sweep", "story-synthetic", *extra)

    assert story("story", 0) == 0 and restarts("story") == []
    for name, first in (("story_twice", "restart"), ("story_old", "unrecorded")):
        assert story(name, 0, "--sweep-exit-at", "SWP_Story_Bad_Planet") == 70
        rewrite(name, lambda line, last: not last and (first == "restart" or not line.startswith("done\tinputs\t")))
        with open(journal(name), encoding="utf-8") as f:
            recorded = [line.split("\t")[1].rsplit("|", 1)[1] for line in f if line.startswith("done\tevent|")]
        assert recorded and story(name, 1, "--sweep-resume", "--sweep-exit-at", "SWP_Story_Unknown_Reward") == 70
        assert story(name, 2, "--sweep-resume") == 0
        got = {(r["reason"], r["first"], r["after"]): r["affected"] for r in document(name)["restarts"]}
        assert got.pop(("unrecorded", "", ""), []) == ([] if first == "restart" else sorted(recorded)), (got, recorded)
        assert "SWP_Story_Bad_Planet" in got["restart", "SWP_Story_Bad_Planet", ""], got
        assert [after for reason, _, after in got if reason == "crash"] == ["SWP_Story_Unknown_Reward"], got
        events = {e["event"] for e in document(name)["events"]}
        assert events == {*recorded, "SWP_Story_Unknown_Reward", *(n for names_ in got.values() for n in names_)}, (events, got)
    # The coverage file held open by a reader (Python's open shares no delete, so it cannot be replaced meanwhile): a
    # short hold is waited out. A long one ends the sweep without blaming the group, and the resume completes it.
    if os.name == "nt":
        for name, long in (("held", False), ("held_long", True)):
            path = coverage_path(os.path.join(out, name + ".json"), 0)
            with open(path, "w", encoding="utf-8"):
                pass
            with open(path, encoding="utf-8") as held:
                p = subprocess.Popen([os.path.abspath(exe), "--sweep", "synthetic", "--quiet", "--sweep-out", os.path.join(out, name + ".json"),
                                      "--audit-out", path, "--sweep-batch", "5"], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                      text=True, errors="replace")
                while p.poll() is None and not (os.path.exists(journal(name)) and os.path.getsize(journal(name))):
                    time.sleep(0.05)
                if long:
                    p.wait()
                else:
                    time.sleep(1)
                assert not held.closed
            error = p.communicate()[1]
            if long:
                assert p.returncode == 2 and "cannot write" in error and "another program holds the file open" in error, (p.returncode, error)
                assert run(name, 1, "--sweep-resume") == 0
            assert p.returncode == (2 if long else 0) and document(name) == full, (name, p.returncode, error)


def setup_selftest() -> None:
    """#1864: --setup's map choice, mod arguments and output folder on a canned report and corpus."""
    report = {"stack": {"args": ["STEAMMOD=1", "STEAMMOD=2"], "mods": [{"key": "2"}, {"key": "1"}]}, "content": {"skirmish_maps": [
        {"map": "_MP_SPACE_CUSTOM", "kind": "space", "in_mod": True, "custom": True},
        {"map": "_MP_SPACE_KUAT", "kind": "space", "in_mod": False, "custom": False},
        {"map": "_MP_SPACE_FIERY", "kind": "space", "in_mod": True, "custom": False},
        {"map": "_MP_LAND_BLOOD_GULCH", "kind": "land", "in_mod": True, "custom": False}]}}
    corpus = {"mods": {"1": {"space_map": "_MP_SPACE_KUAT", "land_map": "_MP_LAND_NOT_MOUNTED"}}}
    assert setup_plan("2", "space", report, corpus) == (["STEAMMOD=1", "STEAMMOD=2"], "_MP_SPACE_KUAT")  # the base mod's entry
    assert setup_plan("2", "land", report, corpus)[1] == "_MP_LAND_BLOOD_GULCH"  # a corpus map the stack lacks: the pick
    assert setup_plan("3", "space", {"content": report["content"]}, {})[1] == "_MP_SPACE_FIERY"  # Official tab, mod's own
    assert setup_plan("3", "space", {}, {}) == (["STEAMMOD=3"], None)
    assert setup_plan("2", "story", report, corpus) == (["STEAMMOD=1", "STEAMMOD=2"], None)  # #1869: every campaign
    with tempfile.TemporaryDirectory() as root:
        assert corpus_folder(root, "1:a b", "2026-12-17") == os.path.join(root, "2026-12-17", "1_a_b")
        for date in ("2026-12-01", "2026-12-09", "2026-12-12"):
            os.makedirs(os.path.join(root, date, "1_a_b" if date != "2026-12-12" else "other"))
        assert corpus_folder(root, "1:a b", "2026-12-17") == os.path.join(root, "2026-12-09", "1_a_b")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--kind", choices=("space", "land", "synthetic", "story", "story-synthetic", "perception", "galactic",
                                         "perception-synthetic", "galactic-synthetic"))
    ap.add_argument("--scripts", action="store_true", help="sweep the scripted object types (--sweep-scripts)")
    ap.add_argument("--exe", default=os.path.join(ROOT, "build", "bin", "alamo_headless.exe"))
    ap.add_argument("--game", default=os.environ.get("ALAMO_FOC_DATA", ""))
    ap.add_argument("--map")
    ap.add_argument("--flat-arena", action="store_true", help="field land units on an open map instead of loading terrain")
    ap.add_argument("--factions")
    ap.add_argument("--types", help="NAME,PREFIX*,*SUFFIX,*INFIX*,... (case-insensitive; a pattern that names no type is an error)")
    ap.add_argument("--limit", type=int)
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--stall", type=float, default=900.0, help="seconds without progress before a run is killed")
    ap.add_argument("--out", help="the alamo.sweep document (with --selftest: a folder; with --setup: default the setup's corpus folder)")
    ap.add_argument("--setup", help="a corpus setup key (run_corpus.py --list): its stack, corpus map and corpus folder")
    ap.add_argument("--corpus-root", default=os.path.join(ROOT, "logs", "modcorpus"), help="the corpus runner's out root")
    ap.add_argument("--mod-check", help="alamo_mod_check.exe for --setup (default: beside --exe)")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("mod_args", nargs="*", help="MODPATH=... / STEAMMOD=... arguments")
    a = ap.parse_args()
    if a.selftest:
        return selftest(a.exe if os.path.isfile(a.exe) and a.out else None, a.out)
    if not a.kind or not (a.out or a.setup):
        ap.error("--kind and --out (or --setup) are needed")
    if a.flat_arena and (a.kind not in ("land", "synthetic") or a.map):
        ap.error("--flat-arena needs --kind land or synthetic without --map")
    mod_args = list(a.mod_args)
    if a.setup:
        if a.kind.endswith("synthetic") or mod_args or not a.game:
            ap.error("--setup takes --kind space|land|story|perception|galactic, --game (or ALAMO_FOC_DATA) and no mod arguments")
        with open(CORPUS, encoding="utf-8") as f:
            corpus = json.load(f)
        report = check_report(a.mod_check or os.path.join(os.path.dirname(os.path.abspath(a.exe)), "alamo_mod_check.exe"), a.game, a.setup)
        mod_args, picked = setup_plan(a.setup, a.kind, report, corpus)
        if a.kind in ("space", "land") and not a.flat_arena:
            a.map = a.map or picked
            if not a.map:
                ap.error(f"setup {a.setup} mounts no {a.kind} skirmish map: give --map")
        a.out = a.out or os.path.join(corpus_folder(a.corpus_root, a.setup, datetime.date.today().isoformat()),
                                      f'{a.kind}{".flat" if a.flat_arena else ""}{".scripts" if a.scripts else ""}.sweep.json')
        arena = "flat arena" if a.flat_arena else a.map or a.kind
        print(f"sweep {a.kind}: setup {a.setup} ({' '.join(mod_args)}) on {arena} -> {a.out}")
    extra = ["--workers", str(a.workers)] + (["--game", a.game] if a.game else []) + (["--map", a.map] if a.map else []) \
        + (["--factions", a.factions] if a.factions else []) + (["--sweep-types", a.types] if a.types else []) \
        + (["--sweep-limit", str(a.limit)] if a.limit else []) + (["--sweep-scripts"] if a.scripts else []) \
        + (["--flat-arena"] if a.flat_arena else []) + mod_args
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    return sweep(a.exe, a.kind, a.out, extra, stall=a.stall)


if __name__ == "__main__":
    sys.exit(main())
