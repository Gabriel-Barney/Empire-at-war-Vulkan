"""Report the fixed three-mod baseline for #2509. See docs/MODS.md, Shared audit tracking."""
from __future__ import annotations

import argparse
from collections import Counter
import csv
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import comparison

MODS = {"TR": "1125571106", "FotR": "1976399102", "AoL": "1463042552"}
IDENTITY = ("id", "family", "kind", "subject")
# Pin only the original ID-to-signature mapping. Reordering and review edits are safe.
BASELINE = "f6a736d6a17e4545a2cf2eb6ba02e9f71e93433b8e0f58cf94a43c67448980e6"
VERDICTS = {"verified", "matches_retail", "mod_side", "expected"}


def validate(row):
    ref = row.get("id", "?")
    if None in row or None in row.values() or not row["issue"].isdigit() or int(row["issue"]) < 1:
        raise ValueError(f"{ref}: malformed row or missing GitHub issue")
    status = row["status"]
    if status not in VERDICTS | {"open", "confirmed", "merged"}:
        raise ValueError(f"{ref}: unknown status {status!r}")
    if status != "open" and not row["evidence"].strip():
        raise ValueError(f"{ref}: missing evidence")
    if status in {"merged", "verified"} and not re.search(r"(?:\bPR #|/pull/)[1-9]\d*\b", row["evidence"]):
        raise ValueError(f"{ref}: include the fix PR number or URL in evidence")
    if status == "verified" and (not row["run"].strip() or any(row[m] != "pass" for m in MODS)):
        raise ValueError(f"{ref}: verified fixes need a post-merge run and three passes")
    if status in VERDICTS and not all(row[m].strip() for m in MODS):
        raise ValueError(f"{ref}: record the result for every mod")


def load_register():
    with Path(__file__).with_name("shared.csv").open(encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f)
        if reader.fieldnames != [*IDENTITY, "issue", "related", "status", "evidence", "run", *MODS]:
            raise ValueError("unexpected shared.csv header")
        rows = list(reader)
    for row in rows:
        validate(row)
    keys = sorted([row[k] for k in IDENTITY] for row in rows)
    if hashlib.sha256(json.dumps(keys).encode()).hexdigest() != BASELINE:
        raise ValueError("the 1,052 original IDs and signatures must be preserved")
    return rows


def observations(rows, doc):
    """Absence from a potentially narrower run can never prove resolution."""
    if doc.get("schema") != "alamo.mod_audit_corpus" or doc.get("version") != 1:
        raise ValueError("expected a version 1 mod audit corpus")
    runs = comparison.snapshots(doc, None)
    for row in rows:
        sig = (row["family"], row["kind"], row["subject"])
        results = []
        for key in MODS.values():
            run = runs.get(key)
            if run and sig in run["findings"]:
                results.append("present")
            elif run and row["family"] in run.get("measured", []):
                results.append("unseen")
            else:
                results.append("unmeasured")
        flag = "recheck" if row["status"] == "verified" and "present" in results else ""
        yield row["id"], *results, flag


def dashboard(rows, states):
    counts = Counter(row["status"] for row in rows)
    closed = sum(counts[v] for v in VERDICTS)
    lines = [f"**{closed:,} / {len(rows):,} accounted for** · {len(rows) - closed:,} remaining",
             "", f"{counts['open']} open · {counts['confirmed']} confirmed · {counts['merged']} awaiting verification · "
             f"{counts['verified']} verified fixes · {counts['matches_retail']} match retail · "
             f"{counts['mod_side']} mod-side · {counts['expected']} expected", "",
             "| Issue | GitHub | Rows | Accounted for | Remaining |", "|---|---|---:|---:|---:|"]
    for issue in sorted({int(row["issue"]) for row in rows}):
        group = [r for r in rows if int(r["issue"]) == issue]
        done = sum(r["status"] in VERDICTS for r in group)
        state = states.get(issue, "—")
        if state == "CLOSED" and done < len(group):
            state += " (review outstanding rows)"
        lines.append(f"| #{issue} | {state} | {len(group)} | {done} | {len(group) - done} |")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--github", action="store_true", help="show current issue states via gh")
    mode.add_argument("--corpus", type=Path, help="instead print per-mod observations as CSV from corpus.json")
    args = parser.parse_args()
    rows = load_register()
    if args.corpus:
        doc = json.loads(args.corpus.read_bytes())
        writer = csv.writer(sys.stdout, lineterminator="\n")
        writer.writerow(["id", *MODS, "flag"])
        writer.writerows(observations(rows, doc))
        return
    states = {}
    if args.github:
        for number in sorted({int(row["issue"]) for row in rows}):
            states[number] = subprocess.check_output(
                ["gh", "issue", "view", str(number), "--repo", "Gabriel-Barney/Empire-at-war-Vulkan",
                 "--json", "state", "--jq", ".state"], text=True).strip()
    print(dashboard(rows, states))


def selftest():
    load_register()
    row = dict(id="sample", family="call_shapes", kind="extra_result", subject="A", issue="42",
               status="verified", evidence="PR #123", run="after #123", TR="pass", FotR="pass", AoL="pass")
    sig = {k: row[k] for k in ("family", "kind", "subject")}
    doc = {"schema": "alamo.mod_audit_corpus", "version": 1,
           "setups": [{"key": "1125571106", "status": "ok", "measured": ["call_shapes"]},
                      {"key": "1976399102", "status": "ok", "measured": ["call_shapes"]},
                      {"key": "1463042552", "status": "failed"}],
           "signatures": [dict(sig, setups=["1125571106"])]}
    result = list(observations([row], doc))
    assert result == [(row["id"], "present", "unseen", "unmeasured", "recheck")], result
    validate(row)
    for bad in (dict(row, TR="fail"), dict(row, run=""), dict(row, evidence="issue closed"),
                dict(row, status="merged", evidence="#42 closed"), dict(row, status="done")):
        try:
            validate(bad)
        except ValueError:
            continue
        raise AssertionError(bad)
    report = dashboard([dict(row, status="merged")], {42: "CLOSED"})
    assert "1 remaining" in report and "review outstanding" in report, report


if __name__ == "__main__":
    try:
        main()
    except (KeyError, OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"track_shared: {error}")
