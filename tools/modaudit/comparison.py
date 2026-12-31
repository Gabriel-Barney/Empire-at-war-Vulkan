"""Cross-family leads and comparable snapshots for single and corpus mod audits."""
from __future__ import annotations

from collections import Counter, defaultdict
import json
import os

from sweep import norm_text


def leads(report, families, docs):
    """Join independent sources by canonical file, data name or qualified tag. A settled lead stays out."""
    signals = defaultdict(dict)
    spelling = {}
    hits = Counter()

    def key(name):
        return name.replace("\\", "/").casefold()

    def add(source, *names, weight=1):
        for name in names:
            if not name:
                continue
            k = key(name)
            spelling.setdefault(k, name)
            signals[k][source] = max(weight, signals[k].get(source, 0))

    for doc in docs:
        for table, field in (("bindings", "name"), ("objects_created", "type"), ("weapon_fires", "weapon"),
                             ("projectiles", "type"), ("story_events", "event"), ("ability_events", "ability"),
                             ("story_rewards", "type")):
            for row in doc.get(table, []):
                if row.get(field):
                    name = row[field]
                    hits[key(name)] += row.get("count", 1)
        for script in doc.get("scripts", []):
            if script.get("lines"):
                hits[key(script["path"])] += 1

    for f in families:
        source = f["family"]
        for x in f["findings"]:
            names = [x.get("file"), x.get("binding"), x.get("type"), x.get("name")]
            if source == "value_census":
                names.append(f'{x["class"]}.{x["tag"]}')
            if source == "reader_sites":
                names.append(x["tag"])
            if source == "sweep":
                names.extend(x["subjects"])
                names.extend(x.get("scripts", []))
            if source in ("call_shapes", "quirk_comments", "value_census", "reader_sites"):
                names.extend(path.rsplit("(", 1)[0] for path in x["subjects"])
            add(source, *names, weight=x["weight"])

    examples = defaultdict(set)
    for v in (report.get("audit") or {}).get("value_census", []):
        if v.get("type"):
            examples[v["class"], v["tag"]].add(v["type"])
    for x in report.get("honour_gaps", []):
        tag = f'{x["class"]}.{x["tag"]}'
        add("honour_gaps", tag, x.get("first_file"), x.get("type"))
        # Tag rows carry no live counter. Use observed instances of their named census examples.
        types = examples[x["class"], x["tag"]]
        hits[key(tag)] += sum(hits[key(t)] for t in types)
    for x in (report.get("bindings") or {}).get("unconsumed", []):
        add("bindings.unconsumed", x["name"], x.get("first_script"))
    for table in ("rewards_missing", "events_partial"):
        for x in (report.get("story") or {}).get(table, []):
            add("story." + table, x["name"], x.get("first_file"))
    for x in ((report.get("ai") or {}).get("token_coverage") or {}).get("missing", []):
        add("ai.token_coverage.missing", x["token"], x.get("first_equation"), x.get("first_file"))

    ranked = []
    for k, sources in signals.items():
        if hits[k] and "run_coverage" not in sources:
            sources["run_coverage"] = 1
        if len(sources) >= 2:
            ranked.append(dict(subject=spelling[k], signals=sorted(sources), hits=hits[k],
                               weight=sum(sources.values()) + hits[k].bit_length()))
    return sorted(ranked, key=lambda x: (-x["weight"], -x["hits"], x["subject"]))


def context(*parts):
    return "/".join(filter(None, parts))


def sweep_scope(docs):
    """Record passing subjects too, so a narrower run cannot claim to have fixed a missing case."""
    scope = defaultdict(set)
    for doc in docs:
        for table, field in (("types", "type"), ("scripts", "type"), ("campaigns", "campaign"), ("events", "event")):
            for row in doc.get(table, []):
                scope[row[field]].add(context(doc.get("kind"), doc.get("map"), table, row.get("context"), row.get("plot")))
    return {name: sorted(runs) for name, runs in scope.items()}


def sweep_state(docs):
    """#2560: per <kind>/<map>/<table>, the groups per battle, the names that ended the process and the results a restart
    affected: {name: [reason, first, after]} (docs/MODS.md "Restarted sweeps"). A document from before `restarts` says so
    only by a crash: the groups after it, or the rest of its campaign's events, met another battle."""
    state = {}
    for doc in docs:
        for table, field in (("types", "type"), ("scripts", "type"), ("events", "event")):
            rows = doc.get(table) or []
            if not rows:
                continue
            restarted = {}
            crashes = [row for row in rows if "crash" in (row.get("failed") or [])]
            if "restarts" in doc:
                for r in doc["restarts"]:
                    restarted.update({name: [r["reason"], r["first"], r["after"]] for name in r["affected"]})
            else:
                campaigns = {row.get("campaign") for row in crashes}
                seen = table == "events"
                for row in rows:
                    if row in crashes:
                        seen = True
                    elif seen and row.get("campaign") in campaigns:
                        restarted[row[field]] = ["unrecorded", "", ""]
            entry = state.setdefault(context(doc.get("kind"), doc.get("map"), table), {"batch": None, "crashed": [], "restarted": {}})
            entry["batch"] = doc.get("batch", entry["batch"])
            entry["crashed"] += [row[field] for row in crashes]
            entry["restarted"].update(restarted)
    return state


def finding_types(audit):
    """The swept names behind each sweep finding that does not name just itself (an error text many types raise)."""
    return {f'{x["kind"]}|{norm_text(x["error"])}': x["subjects"] for f in audit["families"] if f["family"] == "sweep"
            for x in f["findings"] if x.get("error") and x.get("subjects")}


def crashed(audit):
    return {n for entry in (audit.get("sweep_state") or {}).values() for n in entry["crashed"]}


def incomparable(a, b):
    """{context: names} whose result came from another battle state in one audit than in the other. Two restarts at the same
    place gave the same state. An audit without the state (an older one) is taken as continuous."""
    out = {}
    before, after = a.get("sweep_state") or {}, b.get("sweep_state") or {}
    none = {"batch": None, "restarted": {}}
    for ctx in before.keys() | after.keys():
        x, y = before.get(ctx, none), after.get(ctx, none)
        names = {n for n in x["restarted"].keys() | y["restarted"].keys()
                 if x["restarted"].get(n) != y["restarted"].get(n) or x["restarted"][n][0] in ("inputs", "unrecorded")}
        if x["batch"] and y["batch"] and x["batch"] != y["batch"]:
            names |= {n for side in (a, b) for n, runs in (side.get("sweep_scope") or {}).items() if ctx in runs}
        if names:
            out[ctx] = names
    return out


def measurements(docs):
    """Keep passing values too. A later run can drift while remaining inside the bounds."""
    out = {}
    for doc in docs:
        for t in doc.get("types", []):
            scope = "/".join(filter(None, (doc["kind"], doc.get("map"), t.get("context"), t["type"])))

            def record(name, fields):
                for field, value in fields.items():
                    if isinstance(value, dict) and "measured" in value:
                        out[f'{scope}/{name}{field}'] = value["measured"]
                        if "least" in value:
                            out[f'{scope}/{name}{field}/least'] = value["least"]
            record("", t)
            for field in ("value", "cost", "frames"):
                if t.get(field) is not None:
                    out[f"{scope}/{field}"] = t[field]
            for w in t.get("weapons", []):
                record(f'{w["type"]}/{w["weapon"]}/', w)
            for a in t.get("abilities", []):
                record(a["ability"] + "/", a)
                for stat in a.get("stats", []):
                    record(f'{a["ability"]}/{stat["stat"]}/', stat)
    return out


def metrics(audit):
    return {"sweep_scope": audit.get("sweep_scope"), "sweep_state": audit.get("sweep_state"), "sweep_types": finding_types(audit),
            "measured": [f["family"] for f in audit["families"] if f.get("measured")],
            "coverage": next((f.get("figures", {}) for f in audit["families"] if f["family"] == "run_coverage"), {}),
            "measurements": audit.get("measurements", {}), "stale_verdicts": audit["stale_verdicts"]}


def snapshots(doc, subject):
    if "families" in doc:
        data = metrics(doc)
        data["findings"] = {(f["family"], x["kind"], subject(f["family"], x))
                            for f in doc["families"] for x in f["findings"]}
        return {"": data}
    result = {r["key"]: dict(r, findings=set()) for r in doc["setups"] if r["status"] == "ok"}
    for sig in doc["signatures"]:
        for k in sig["setups"]:
            if k in result:
                result[k]["findings"].add((sig["family"], sig["kind"], sig["subject"]))
    return result


def write_diff(previous, current, folder, subject):
    old, new = snapshots(previous, subject), snapshots(current, subject)
    sections = {"new": "New findings", "resolved": "Resolved findings", "coverage": "Coverage deltas",
                "shifts": "Measured shifts", "newly_stale": "Newly stale verdicts",
                "not_comparable": "Not comparable (a restarted sweep or another --sweep-batch)"}
    diff = {name: [] for name in sections}
    diff.update(schema="alamo.mod_audit_diff", version=1, unpaired=sorted(old.keys() ^ new.keys()))
    for k in sorted(old.keys() & new.keys()):
        a, b = old[k], new[k]
        previous_scope, current_scope = a.get("sweep_scope"), b.get("sweep_scope")
        omitted = set()
        if previous_scope is not None and current_scope is not None:
            omitted = {name for name, runs in previous_scope.items()
                       if not set(runs).issubset(current_scope.get(name, []))}
        affected = incomparable(a, b)
        names = set().union(*affected.values())
        unfinished = names | (crashed(a) ^ crashed(b))  # a group that ended the process has no other result
        units = {f'{ctx.rsplit("/", 1)[0]}/{n}' for ctx, ns in affected.items() if ctx.endswith("/types") for n in ns}

        def uncertain(side, family, kind, name):
            """Every result behind the finding is incomparable. Live observations carry no swept type: all of them count.
            A new crash is evidence in any battle."""
            if family != "sweep":
                return bool(unfinished) and family in ("run_coverage", "runtime_telemetry")
            if kind == "crash" and side is b:
                return False
            subjects = (side.get("sweep_types") or {}).get(f"{kind}|{norm_text(name)}") or [name]
            return (names if kind == "crash" else unfinished).issuperset(subjects)
        for label, left, right in (("new", b, a), ("resolved", a, b)):
            for family, kind, name in sorted(left["findings"] - right["findings"]):
                # Grouped script/story signatures name the error rather than one tested subject.
                if label == "resolved" and family == "sweep" and omitted and (name in omitted or name not in previous_scope):
                    continue
                if "measured" not in right or family in right["measured"]:
                    row = dict(setup=k, family=family, kind=kind, subject=name)
                    if uncertain(left, family, kind, name):
                        diff["not_comparable"].append(dict(row, change=label))
                    else:
                        diff[label].append(row)
        for kind in sorted(a.get("coverage", {}).keys() & b.get("coverage", {}).keys()):
            delta = {n: b["coverage"][kind][n] - a["coverage"][kind][n] for n in ("reached", "total")}
            if any(delta.values()):
                diff["coverage"].append(dict(setup=k, kind=kind, **delta, **({"restarted": True} if unfinished else {})))
        for name in sorted(a.get("measurements", {}).keys() & b.get("measurements", {}).keys()):
            before, after = a["measurements"][name], b["measurements"][name]
            if before != after:
                row = dict(setup=k, subject=name, before=before, after=after)
                parts = name.split("/")
                if any("/".join(parts[:n]) in units for n in range(2, len(parts))):
                    diff["not_comparable"].append(dict(row, change="shift"))
                else:
                    diff["shifts"].append(row)
        if "stale_verdicts" in a:
            stale = {(x["family"], x.get("kind"), x["subject"]) for x in a["stale_verdicts"]}
            for x in b.get("stale_verdicts", []):
                if x["family"] in a["measured"] and (x["family"], x.get("kind"), x["subject"]) not in stale:
                    diff["newly_stale"].append(dict(setup=k, family=x["family"], subject=x["subject"]))
    lines = ["# Mod audit changes", ""]
    if diff["unpaired"]:
        lines += ["Setups without two successful audits " + ", ".join(diff["unpaired"]), ""]
    for name, title in sections.items():
        lines += [f"## {title} ({len(diff[name])})", ""]
        for row in diff[name][:40]:
            label = " / ".join(str(row.get(n)) for n in ("setup", "change", "family", "kind", "subject") if row.get(n))
            if name == "coverage":
                label += f' reached {row["reached"]:+d}, total {row["total"]:+d}' + (" (restarted sweep)" if row.get("restarted") else "")
            if "before" in row:
                label += f' {row["before"]} → {row["after"]}'
            lines.append("- " + label)
        lines.append("")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "diff.json"), "w", encoding="utf-8") as f:
        json.dump(diff, f, indent=2, ensure_ascii=False)
        f.write("\n")
    with open(os.path.join(folder, "diff.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
