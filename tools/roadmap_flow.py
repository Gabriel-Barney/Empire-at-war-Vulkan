#!/usr/bin/env python3
"""The roadmap flowchart (docs/DEVELOPMENT.md "Roadmap").

The chart lives in one open GitHub issue labelled roadmap-chart, as a ```json block in its body, so changing it is an
issue edit, not a pull request. The page (docs/roadmap/index.html) reads that issue with all the others on every visit.

The chart holds the stages, top to bottom, and in each stage its boxes; a box's "to" names the boxes it leads to
("solid": needed first, "dashed": feeds into). The work itself is the GitHub issues: an issue belongs to a box
through the label roadmap:<box id>, and a box's progress and "Done" come from its issues, so finishing work needs no
chart edit.

  roadmap_flow.py pull FILE    write the live chart to FILE
  roadmap_flow.py push FILE    check FILE, write it to the chart issue (creating and pinning the issue if there is
                               none), create the roadmap:<box id> label of every box that lacks one and bring
                               each label's description in line with its box's name
  roadmap_flow.py check [FILE] FILE is well formed (ids, edges, fields); without FILE, the live chart
  roadmap_flow.py selftest     run by CTest (no network)

Standard library only; pull, push and a FILE-less check use gh.
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
import unittest

REPO = "Gabriel-Barney/Empire-at-war-Vulkan"
CHART_LABEL = "roadmap-chart"
LABEL_PREFIX = "roadmap:"
BOX_ID = re.compile(r"^[A-Z][A-Z0-9]*$")
STAGE_KEYS = {"id", "title", "goal", "exit", "boxes"}
BOX_KEYS = {"id", "label", "note", "size", "done", "to"}
EDGE_KINDS = {"solid", "dashed"}
# The page finds the chart with the same pattern (index.html, chartOf).
JSON_BLOCK = re.compile(r"```json[ \t]*\r?\n(.*?)\r?\n```", re.S)
INTRO = """The roadmap page's chart (docs/DEVELOPMENT.md "Roadmap"): its stages, boxes and arrows. The page reads this issue live, \
so an edit here shows on the next visit with no pull request.

Edit it with `python -I tools/roadmap_flow.py pull chart.json`, then `push chart.json`, which checks the chart before \
writing it. A hand edit that breaks the JSON leaves the page on the last chart it read. Progress needs no edit: a box \
is done when its `roadmap:<box>` issues are closed. Keep this issue open."""


def problems(flow: dict) -> list[str]:
    """Everything wrong with a chart; empty when it is well formed."""
    out = []
    if not isinstance(flow.get("title"), str) or not re.fullmatch(r"[\w.-]+/[\w.-]+", str(flow.get("repo", ""))):
        out.append("the chart needs a title and a repo (owner/name)")
    stages = flow.get("stages")
    if not isinstance(stages, list) or not stages:
        return out + ["the chart needs a list of stages"]
    boxes, stage_ids = {}, set()
    for s in stages:
        sid = s.get("id")
        if not sid or sid in stage_ids:
            out.append(f"stage {sid!r}: missing or repeated id")
        stage_ids.add(sid)
        if not s.get("title"):
            out.append(f"stage {sid}: no title")
        out += [f"stage {sid}: unknown field {k!r}" for k in sorted(set(s) - STAGE_KEYS)]
        for b in s.get("boxes", []):
            bid = b.get("id", "")
            if not BOX_ID.match(bid):
                out.append(f"box {bid!r} in stage {sid}: an id is upper-case letters and digits")
            elif bid in boxes:
                out.append(f"box {bid}: repeated (also in stage {boxes[bid]})")
            boxes[bid] = sid
            if not b.get("label"):
                out.append(f"box {bid}: no label")
            if b.get("size", "wide") != "wide":
                out.append(f"box {bid}: size is \"wide\" or left out")
            if not isinstance(b.get("done", False), bool):
                out.append(f"box {bid}: done is true or left out")
            out += [f"box {bid}: unknown field {k!r}" for k in sorted(set(b) - BOX_KEYS)]
    for s in stages:
        for b in s.get("boxes", []):
            for target, kind in b.get("to", {}).items():
                if target not in boxes:
                    out.append(f"box {b.get('id')}: leads to {target}, which is not a box")
                if kind not in EDGE_KINDS:
                    out.append(f"box {b.get('id')}: the edge to {target} is {kind!r}, not solid or dashed")
                if target == b.get("id"):
                    out.append(f"box {target}: leads to itself")
    return out


def box_ids(flow: dict) -> list[str]:
    return [b["id"] for s in flow["stages"] for b in s.get("boxes", [])]


def body_of(flow: dict) -> str:
    """The chart issue's body for a chart."""
    return f"{INTRO}\n\n```json\n{json.dumps(flow, indent=2, ensure_ascii=False)}\n```\n"


def flow_of(body: str) -> dict:
    """The chart in a chart issue's body (the first ```json block); ValueError when there is none or it is not JSON."""
    m = JSON_BLOCK.search(body or "")
    if not m:
        raise ValueError("the chart issue has no ```json block")
    try:
        return json.loads(m.group(1))
    except json.JSONDecodeError as e:
        raise ValueError(f"the chart issue's JSON is broken: {e}") from e


def gh(*args: str) -> str:
    p = subprocess.run(["gh", *args], capture_output=True, text=True, encoding="utf-8")
    if p.returncode:
        raise SystemExit(f"roadmap_flow.py: gh {' '.join(args[:3])} failed: {p.stderr.strip()}")
    return p.stdout


def chart_issue() -> dict | None:
    """The open chart issue ({number, body}), or None; more than one is an error."""
    # The REST list, not `gh issue list`: that one searches, and search lags a just-created issue.
    found = [i for i in json.loads(gh("api", f"repos/{REPO}/issues?labels={CHART_LABEL}&state=open&per_page=5"))
             if "pull_request" not in i]
    if len(found) > 1:
        raise SystemExit(f"roadmap_flow.py: {len(found)} open issues carry {CHART_LABEL}; keep one: "
                         + ", ".join(f"#{i['number']}" for i in found))
    return found[0] if found else None


def live_flow() -> dict:
    issue = chart_issue()
    if not issue:
        raise SystemExit(f"roadmap_flow.py: no open issue carries {CHART_LABEL}; push a chart to make one")
    try:
        return flow_of(issue["body"])
    except ValueError as e:
        raise SystemExit(f"roadmap_flow.py: #{issue['number']}: {e}")


def load(path: str) -> dict:
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def report(where: str, flow: dict) -> int:
    found = problems(flow)
    for p in found:
        print(f"{where}: {p}")
    if not found:
        print(f"{where}: {len(box_ids(flow))} boxes, well formed")
    return 1 if found else 0


def label_changes(flow: dict, existing: dict[str, str]) -> list[tuple[str, str, str]]:
    """What make_labels does to the labels (name -> description): ("create" | "edit", name, description) for the chart
    label and each box's label that is missing or whose description no longer names the box. Other labels are left be,
    including those of boxes no longer on the chart, which may still be on closed issues."""
    want = {CHART_LABEL: "The roadmap page's chart (tools/roadmap_flow.py)"}
    for s in flow["stages"]:
        for b in s["boxes"]:
            want[LABEL_PREFIX + b["id"]] = f"Roadmap box: {b['label']}"[:100]
    return [("create" if name not in existing else "edit", name, text)
            for name, text in want.items() if existing.get(name) != text]


def make_labels(flow: dict) -> None:
    existing = {l["name"]: l.get("description") or "" for l in json.loads(
        gh("label", "list", "--repo", REPO, "--limit", "1000", "--json", "name,description"))}
    for action, name, text in label_changes(flow, existing):
        if action == "create":
            gh("label", "create", name, "--repo", REPO, "--color", "5319e7", "--description", text)
            print(f"created {name}")
        else:
            gh("label", "edit", name, "--repo", REPO, "--description", text)
            print(f"{name}: description now \"{text}\"")


def push(path: str) -> int:
    flow = load(path)
    if report(path, flow):
        return 1
    make_labels(flow)
    issue = chart_issue()
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", suffix=".md", delete=False) as f:
        f.write(body_of(flow))
    try:
        if issue:
            gh("issue", "edit", str(issue["number"]), "--repo", REPO, "--body-file", f.name)
            print(f"chart written to #{issue['number']}")
        else:
            url = gh("issue", "create", "--repo", REPO, "--title", "Roadmap chart", "--label", CHART_LABEL,
                     "--label", "chart-exclude", "--body-file", f.name).strip()
            subprocess.run(["gh", "issue", "pin", url, "--repo", REPO], capture_output=True)
            print(f"chart issue created: {url}")
    finally:
        os.unlink(f.name)
    return 0


def main(argv: list[str]) -> int:
    cmd, rest = (argv[0], argv[1:]) if argv else ("", [])
    if cmd == "selftest":
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(_Tests)
        return 0 if unittest.TextTestRunner(verbosity=1).run(suite).wasSuccessful() else 1
    if cmd == "check":
        return report(rest[0], load(rest[0])) if rest else report(f"the {CHART_LABEL} issue", live_flow())
    if cmd == "pull" and len(rest) == 1:
        text = json.dumps(live_flow(), indent=2, ensure_ascii=False) + "\n"
        with open(rest[0], "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print(f"live chart written to {rest[0]}")
        return 0
    if cmd == "push" and len(rest) == 1:
        return push(rest[0])
    print(__doc__)
    return 2


class _Tests(unittest.TestCase):
    def flow(self, **box) -> dict:
        b = {"id": "A1", "label": "A", "to": {"B": "solid"}, **box}
        return {"title": "t", "repo": "o/r", "stages": [{"id": "s0", "title": "S", "boxes": [b, {"id": "B", "label": "b"}]}]}

    def test_a_good_flow_has_no_problems(self):
        self.assertEqual(problems(self.flow()), [])
        self.assertEqual(problems(self.flow(done=True, size="wide", note="n")), [])

    def test_an_edge_to_a_missing_box_is_named(self):
        self.assertEqual(problems(self.flow(to={"C": "solid"})), ["box A1: leads to C, which is not a box"])

    def test_bad_ids_kinds_and_fields_are_named(self):
        self.assertIn("box 'a-1' in stage s0: an id is upper-case letters and digits", problems(self.flow(id="a-1")))
        self.assertIn("box A1: the edge to B is 'dash', not solid or dashed", problems(self.flow(to={"B": "dash"})))
        self.assertIn("box A1: unknown field 'colour'", problems(self.flow(colour="red")))
        self.assertIn("box B: repeated (also in stage s0)", problems(self.flow(id="B", to={})))

    def test_a_chart_round_trips_through_the_issue_body(self):
        flow = self.flow(note="café · done")
        self.assertEqual(flow_of(body_of(flow)), flow)

    def test_a_hand_edited_body_with_crlf_still_reads(self):
        body = body_of(self.flow()).replace("\n", "\r\n")
        self.assertEqual(flow_of(body), self.flow())

    def test_labels_are_created_when_missing_and_renamed_when_the_box_is(self):
        existing = {CHART_LABEL: "The roadmap page's chart (tools/roadmap_flow.py)", "roadmap:A1": "Roadmap box: old name",
                    "roadmap:B": "Roadmap box: b", "roadmap:GONE": "Roadmap box: gone", "bug": "x"}
        self.assertEqual(label_changes(self.flow(), existing), [("edit", "roadmap:A1", "Roadmap box: A")])
        del existing["roadmap:B"], existing[CHART_LABEL]
        self.assertEqual([(a, n) for a, n, _ in label_changes(self.flow(), existing)],
                         [("create", CHART_LABEL), ("edit", "roadmap:A1"), ("create", "roadmap:B")])

    def test_a_long_box_name_is_cut_to_githubs_100_characters(self):
        flow = self.flow(label="x" * 120)
        (_, _, text), = [c for c in label_changes(flow, {}) if c[1] == "roadmap:A1"]
        self.assertEqual(len(text), 100)
        self.assertNotIn(("edit", "roadmap:A1", text), label_changes(flow, {"roadmap:A1": text}))

    def test_a_body_without_a_chart_or_with_broken_json_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no ```json block"):
            flow_of("just words")
        with self.assertRaisesRegex(ValueError, "broken"):
            flow_of("```json\n{\"title\": \n```")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
