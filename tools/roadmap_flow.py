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
  roadmap_flow.py sort [--dry-run] [NUMBER...]
                               give each issue with no roadmap:<box> label a box (every open one without NUMBERs):
                               the box of the issue or box name most like it, or, when nothing is, a new box in the
                               chart's last stage, "New task groups"; .github/workflows/roadmap-sort.yml runs it on
                               every new issue
  roadmap_flow.py selftest     run by CTest (no network)

Standard library only; pull, push and a FILE-less check use gh.
"""

from __future__ import annotations

import collections
import json
import math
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


# sort: an issue joins the box of the one issue or box name most like it (TF-IDF cosine over title and body), with
# box names counted BOX_NAME times and issues filed close by in number nudged up, since a plan's tickets are filed
# together into one box. Replayed on 2026-12-18 as if each issue arrived unsorted, it chose the box a person had
# chosen for 69 of the newest 100 issues and 74% of the 200 before them (voting among the nearest 7 instead: 41%);
# about 1% of issues fall below LONELY.
NEW_STAGE = {"id": "new", "title": "New task groups",
             "goal": "Boxes the sorter made for issues that fit no other box. At triage, move each to its stage or "
                     "merge it into another box.", "boxes": []}
BOX_NAME = 2.0  # a box's name and note against one issue
BATCH = 15      # the nudge for an issue n numbers away is exp(-n / BATCH)
LONELY = 0.2    # an issue less similar than this to every sorted issue and box starts a new box
STOP = frozenset("the and for not are was its into when then than but this that with from can all any each new add "
                 "make use fix issue box".split())
WORD = re.compile(r"[a-z][a-z0-9]+")
TIER = re.compile(r"^\s*\[(?:T\d|no tier)\]\s*", re.I)


def words(text: str | None) -> list[str]:
    return [w for w in WORD.findall((text or "").lower()) if len(w) > 2 and w not in STOP]


def box_of(issue: dict, ids: set[str]) -> str | None:
    """The chart box an issue's roadmap:<box> label names, or None."""
    return next((l[len(LABEL_PREFIX):] for l in issue["labels"]
                 if l.startswith(LABEL_PREFIX) and l[len(LABEL_PREFIX):] in ids), None)


def new_box_id(title: str, taken: set[str]) -> str:
    """A box id from the title's first two words (GALMAP for "Galactic map zoom"), unique among taken; words
    start with a letter, so the id does."""
    base = "".join(w[:3] for w in words(TIER.sub("", title))[:2]).upper() or "NEW"
    bid, n = base, 2
    while bid in taken:
        bid, n = f"{base}{n}", n + 1
    return bid


class Sorter:
    """Chooses boxes for issues against a chart and every issue (open and closed). place() may add a box to the
    chart, in the stage NEW_STAGE (made last when missing); later placements in the same run see it."""

    def __init__(self, flow: dict, issues: list[dict]):
        self.flow = flow
        self.ids = set(box_ids(flow))
        docs = {f"#{i['number']}": collections.Counter(self.issue_words(i)) for i in issues}
        self.owner = {f"#{i['number']}": box_of(i, self.ids) for i in issues}
        for s in flow["stages"]:
            for b in s["boxes"]:
                docs["box " + b["id"]] = collections.Counter(self.box_words(b))
                self.owner["box " + b["id"]] = b["id"]
        df = collections.Counter(w for d in docs.values() for w in d)
        self.idf = {w: math.log((1 + len(docs)) / (1 + c)) + 1 for w, c in df.items()}
        self.rare = math.log(1 + len(docs)) + 1
        self.vecs = {k: self.vector(d) for k, d in docs.items()}

    @staticmethod
    def issue_words(issue: dict) -> list[str]:
        return words(issue["title"]) * 3 + words((issue.get("body") or "")[:4000])

    @staticmethod
    def box_words(box: dict) -> list[str]:
        return words(box["label"]) * 3 + words(box.get("note")) * 2

    def vector(self, counts: collections.Counter) -> dict[str, float]:
        v = {w: (1 + math.log(c)) * self.idf.get(w, self.rare) for w, c in counts.items()}
        norm = math.sqrt(sum(x * x for x in v.values())) or 1.0
        return {w: x / norm for w, x in v.items()}

    def similarity(self, q: dict[str, float], key: str, number: int) -> float:
        v = self.vecs[key]
        sim = sum(x * v.get(w, 0.0) for w, x in q.items())
        if key.startswith("box "):
            return sim * BOX_NAME
        return sim * (1 + math.exp(-abs(number - int(key[1:])) / BATCH))

    def place(self, issue: dict) -> tuple[str, bool, list[int]]:
        """(box id, whether the box is new, the three most similar sorted issues' numbers) for an issue."""
        key = f"#{issue['number']}"
        q = self.vecs.get(key) or self.vector(collections.Counter(self.issue_words(issue)))
        near = sorted(((self.similarity(q, k, issue["number"]), k) for k in self.vecs
                       if k != key and self.owner.get(k)), reverse=True)
        neighbours = [int(k[1:]) for _, k in near if k.startswith("#")][:3]
        if near and near[0][0] >= LONELY:
            bid, new = self.owner[near[0][1]], False
        else:
            bid, new = self.add_box(issue), True
        self.vecs[key], self.owner[key] = q, bid
        return bid, new, neighbours

    def add_box(self, issue: dict) -> str:
        stage = next((s for s in self.flow["stages"] if s["id"] == NEW_STAGE["id"]), None)
        if stage is None:
            stage = json.loads(json.dumps(NEW_STAGE))
            self.flow["stages"].append(stage)
        bid = new_box_id(issue["title"], self.ids)
        box = {"id": bid, "label": TIER.sub("", issue["title"]).strip()[:60].rstrip() or bid,
               "note": f"Made by roadmap_flow.py sort for #{issue['number']}, which fit no other box."}
        stage["boxes"].append(box)
        self.ids.add(bid)
        self.vecs["box " + bid], self.owner["box " + bid] = self.vector(collections.Counter(self.box_words(box))), bid
        return bid


def all_issues() -> list[dict]:
    jq = ".[] | select(.pull_request | not) | {number, title, body, state, labels: [.labels[].name]}"
    out = gh("api", "--paginate", f"repos/{REPO}/issues?state=all&per_page=100", "--jq", jq)
    return [json.loads(line) for line in out.splitlines() if line.strip()]


def sort(numbers: list[int], dry_run: bool) -> int:
    issue = chart_issue()
    if not issue:
        raise SystemExit(f"roadmap_flow.py: no open issue carries {CHART_LABEL}; push a chart to make one")
    flow = flow_of(issue["body"])
    issues = all_issues()
    sorter = Sorter(flow, issues)
    wanted = set(numbers)
    todo = [i for i in sorted(issues, key=lambda i: i["number"])
            if (i["number"] in wanted if wanted else i["state"] == "open")
            and CHART_LABEL not in i["labels"] and not box_of(i, sorter.ids)]
    placed = [(i, *sorter.place(i)) for i in todo]
    for i, bid, new, near in placed:
        print(f"#{i['number']} -> {bid}{' (new box)' if new else ''}, nearest {', '.join(f'#{n}' for n in near)}")
    if dry_run or not placed:
        print("dry run: nothing written" if placed else "nothing to sort")
        return 0
    if any(new for _, _, new, _ in placed):
        if report("the sorted chart", flow):
            return 1
        write_chart(flow, issue)
    names = {b["id"]: b["label"] for s in flow["stages"] for b in s["boxes"]}
    for i, bid, new, near in placed:
        gh("issue", "edit", str(i["number"]), "--repo", REPO, "--add-label", LABEL_PREFIX + bid)
        why = ("a new box, as no sorted issue or box is like it" if new
               else "by likeness to its box and to " + ", ".join(f"#{n}" for n in near))
        gh("issue", "comment", str(i["number"]), "--repo", REPO, "--body",
           f"Roadmap: sorted into `{bid}` ({names[bid]}), {why}. If that is wrong, swap the `{LABEL_PREFIX}` label "
           f"(docs/DEVELOPMENT.md \"Roadmap\").")
    return 0


def push(path: str) -> int:
    flow = load(path)
    if report(path, flow):
        return 1
    write_chart(flow, chart_issue())
    return 0


def write_chart(flow: dict, issue: dict | None) -> None:
    """Create the boxes' labels, then write the chart to its issue (creating and pinning one when there is none)."""
    make_labels(flow)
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
    if cmd == "sort" and all(a.isdigit() for a in rest if a != "--dry-run"):
        return sort([int(a) for a in rest if a != "--dry-run"], "--dry-run" in rest)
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

    @staticmethod
    def sorter() -> Sorter:
        flow = {"title": "t", "repo": "o/r", "stages": [{"id": "s0", "title": "S", "boxes": [
            {"id": "CAM", "label": "Tactical camera"}, {"id": "SAVE", "label": "Save games"}]}]}
        issue = lambda n, title, box: {"number": n, "title": title, "body": "", "state": "closed",
                                       "labels": [LABEL_PREFIX + box]}
        return Sorter(flow, [issue(1, "Camera zoom stutters when orbiting", "CAM"),
                             issue(2, "Camera orbit clamps the pitch", "CAM"),
                             issue(3, "Save file loses the fleet roster", "SAVE")])

    def test_an_issue_joins_the_box_of_the_issue_most_like_it(self):
        bid, new, near = self.sorter().place({"number": 9, "title": "[T2] Orbit zoom on the camera", "labels": []})
        self.assertEqual((bid, new, sorted(near[:2])), ("CAM", False, [1, 2]))

    def test_an_issue_like_no_other_starts_a_box_that_the_next_like_it_joins(self):
        sorter = self.sorter()
        bid, new, _ = sorter.place({"number": 9, "title": "[T1] Shader hot reload", "labels": []})
        self.assertEqual((bid, new), ("SHAHOT", True))
        stage = sorter.flow["stages"][-1]
        self.assertEqual((stage["id"], [b["label"] for b in stage["boxes"]]), ("new", ["Shader hot reload"]))
        self.assertEqual(problems(sorter.flow), [])
        self.assertEqual(sorter.place({"number": 10, "title": "Hot reload of a shader", "labels": []})[:2],
                         ("SHAHOT", False))

    def test_a_new_box_id_is_unique_and_made_of_words(self):
        self.assertEqual(new_box_id("Galactic map zoom", {"GALMAP"}), "GALMAP2")
        self.assertEqual(new_box_id("3d audio", set()), "AUD")
        self.assertEqual(new_box_id("[no tier] the", set()), "NEW")

    def test_a_box_label_that_names_no_box_on_the_chart_leaves_an_issue_unsorted(self):
        self.assertIsNone(box_of({"labels": ["roadmap:GONE", "bug"]}, {"CAM"}))
        self.assertEqual(box_of({"labels": ["roadmap:GONE", "roadmap:CAM"]}, {"CAM"}), "CAM")

    def test_a_body_without_a_chart_or_with_broken_json_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no ```json block"):
            flow_of("just words")
        with self.assertRaisesRegex(ValueError, "broken"):
            flow_of("```json\n{\"title\": \n```")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
