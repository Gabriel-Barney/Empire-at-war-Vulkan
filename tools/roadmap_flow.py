#!/usr/bin/env python3
"""The roadmap flowchart (docs/DEVELOPMENT.md "Roadmap").

The chart lives in one open GitHub issue labelled roadmap-chart, as a ```json block in its body, so changing it is an
issue edit, not a pull request. The page (docs/roadmap/index.html) reads a compact snapshot published from GitHub
issues and applies a live delta on each visit.

The chart holds the stages, top to bottom, and in each stage its boxes; a box's "to" names the boxes it leads to
("solid": needed first, "dashed": feeds into). The work itself is the GitHub issues: an issue belongs to a box
through the label roadmap:<box id>, and a box's progress and "Done" come from its issues, so finishing work needs no
chart edit.

  roadmap_flow.py pull FILE    write the live chart to FILE
  roadmap_flow.py push FILE    check FILE, write it to the chart issue (creating and pinning the issue if there is
                               none), create the roadmap:<box id> label of every box that lacks one and bring
                               each label's description in line with its box's name
  roadmap_flow.py check [FILE] FILE is well formed (ids, edges, fields); without FILE, the live chart
  roadmap_flow.py sort [--dry-run]
                               give every open issue without a box the box of the earlier issues most like it, or a
                               new box in the stage "New task groups" when none is, and the label box-auto;
                               .github/workflows/sort-issues.yml runs it for each new issue
  roadmap_flow.py snapshot FILE
                               write a compact snapshot of the live chart and all issues (no PRs, no issue bodies)
                               to FILE for fast page loads; .github/workflows/roadmap-snapshot.yml publishes it
  roadmap_flow.py selftest     run by CTest (no network)

Standard library only; pull, push, sort, snapshot and a FILE-less check use gh.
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
EXCLUDE_LABEL = "chart-exclude"
AUTO_LABEL = "box-auto"  # sort chose the box and nobody has confirmed it
AUTO_TEXT = "The roadmap box was chosen by similarity, not confirmed (tools/roadmap_flow.py sort)"
BOX_ID = re.compile(r"^[A-Z][A-Z0-9]*$")
STAGE_KEYS = {"id", "title", "goal", "exit", "boxes"}
BOX_KEYS = {"id", "label", "note", "size", "done", "to"}
EDGE_KINDS = {"solid", "dashed"}
# The page finds the chart and checklist items with the same patterns (index.html, chartOf / tasksOf).
JSON_BLOCK = re.compile(r"```json[ \t]*\r?\n(.*?)\r?\n```", re.S)
TASK_OPEN = re.compile(r"^[ \t]*[-*] \[ \]", re.M)
TASK_DONE = re.compile(r"^[ \t]*[-*] \[[xX]\]", re.M)
SNAPSHOT_VERSION = 1
SNAPSHOT_QUERY = """
query($owner: String!, $name: String!, $cursor: String) {
  repository(owner: $owner, name: $name) {
    issues(first: 100, after: $cursor, orderBy: {field: CREATED_AT, direction: DESC}) {
      pageInfo { hasNextPage endCursor }
      nodes {
        number
        title
        state
        stateReason
        updatedAt
        body
        labels(first: 100) { nodes { name } }
      }
    }
  }
}
"""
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
    want = {CHART_LABEL: "The roadmap page's chart (tools/roadmap_flow.py)", AUTO_LABEL: AUTO_TEXT}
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
    write_chart(flow)
    return 0


def write_chart(flow: dict) -> None:
    """Bring the labels in line with the chart, then write it to its issue (creating and pinning one when there is none)."""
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
                     "--label", EXCLUDE_LABEL, "--body-file", f.name).strip()
            subprocess.run(["gh", "issue", "pin", url, "--repo", REPO], capture_output=True)
            print(f"chart issue created: {url}")
    finally:
        os.unlink(f.name)


# Sorting: an issue gets the box of the earlier issues that read most like it. Replayed on 2026-12-30, each issue compared
# only with those before it, this chose the box a person or agent had chosen for 77% of the newest 150 issues and 69% of
# the 300 before them; 2% were LONELY.
NEIGHBOURS = 3         # how many similar issues vote
BATCH = 8              # an issue filed n numbers earlier counts 1 + exp(-n / BATCH) times: a plan's tickets come together
REFERENCE_SHARE = 0.5  # the vote of the issues it names (#123), as a share of the similar issues' votes together
TITLE_WEIGHT = 5       # a word in the title counts as this many in the body
LONELY = 0.12          # an issue less similar than this to every other, and naming none, starts a new box
NEW_STAGE = {"id": "new", "title": "New task groups",
             "goal": "Boxes that sort made for issues like no other. At triage, move each to its stage or merge it into "
                     "another box."}
TIER = re.compile(r"^\s*\[(?:T\d|no tier)\]\s*", re.I)
WORD = re.compile(r"[a-z][a-z0-9]{2,}")
REFERENCE = re.compile(r"(?<![\w/])#(\d+)\b")


def words_of(text: str) -> list[str]:
    """Lower-case words, with CamelCase and snake_case names taken apart."""
    return WORD.findall(re.sub(r"([a-z])([A-Z])", r"\1 \2", text).lower().replace("_", " "))


def vectors(issues: list[dict]) -> dict[int, dict[str, float]]:
    """Each issue's words as a unit TF-IDF vector, by issue number."""
    counts = {}
    for i in issues:
        c = collections.Counter(words_of(i["body"] or ""))
        for w in words_of(i["title"]):
            c[w] += TITLE_WEIGHT
        counts[i["number"]] = c
    seen_in = collections.Counter(w for c in counts.values() for w in c)
    out = {}
    for n, c in counts.items():
        v = {w: (1 + math.log(k)) * math.log(len(issues) / seen_in[w]) for w, k in c.items()}
        size = math.sqrt(sum(x * x for x in v.values())) or 1.0
        out[n] = {w: x / size for w, x in v.items()}
    return out


def add_box(flow: dict, issue: dict) -> str:
    """Add a box named after the issue to the chart's stage for new boxes; its id."""
    stage = next((s for s in flow["stages"] if s["id"] == NEW_STAGE["id"]), None)
    if stage is None:
        stage = {**NEW_STAGE, "boxes": []}
        flow["stages"].append(stage)
    title = TIER.sub("", issue["title"]).strip()
    base = "".join(w[:4] for w in words_of(title)[:2]).upper() or "NEW"
    taken, bid, n = set(box_ids(flow)), base, 2
    while bid in taken:
        bid, n = f"{base}{n}", n + 1
    stage["boxes"].append({"id": bid, "label": title[:60].rstrip() or bid, "note": f"made for #{issue['number']}"})
    return bid


def sort_boxes(flow: dict, issues: list[dict]) -> list[tuple[int, str | None]]:
    """(number, box) for each open issue that needs a box. A new box is added to the chart. Only the repository owner's
    issues start one, as anyone can file an issue; the box is None for a lonely issue of someone else."""
    # A box that sort chose does not vote, so a wrong choice does not spread. In a box that sort made there may be no other.
    new_boxes = {b["id"] for s in flow["stages"] if s["id"] == NEW_STAGE["id"] for b in s["boxes"]}
    on_chart, boxes, unsorted = set(box_ids(flow)), {}, []
    for i in issues:
        names = {l["name"] for l in i["labels"]}
        own = sorted(n[len(LABEL_PREFIX):] for n in names if n.startswith(LABEL_PREFIX))
        if not own and i["state"] == "OPEN" and not names & {CHART_LABEL, EXCLUDE_LABEL}:
            unsorted.append(i)
        elif own and own[0] in on_chart and (AUTO_LABEL not in names or own[0] in new_boxes):
            boxes[i["number"]] = own[0]
    vec = vectors(issues) if unsorted else {}
    out = []
    for i in sorted(unsorted, key=lambda i: i["number"]):
        n, mine = i["number"], vec[i["number"]]
        alike = {m: sum(x * vec[m][w] for w, x in mine.items() if w in vec[m]) for m in boxes}
        named = {int(m) for m in REFERENCE.findall(f"{i['title']} {i['body'] or ''}")} & set(boxes)
        if not named and max(alike.values(), default=0) < LONELY:
            box = add_box(flow, i) if i["author"]["login"] == REPO.split("/")[0] else None
            if box:
                boxes[n] = box
            out.append((n, box))
            continue
        # Old issues count less: the work moves on to other boxes.
        ranked = sorted(((x * min(1.0, m / n) * (1 + math.exp(-abs(n - m) / BATCH)), m) for m, x in alike.items()),
                        reverse=True)
        votes = collections.Counter()
        for score, m in ranked[:NEIGHBOURS]:
            votes[boxes[m]] += score * score
        share = REFERENCE_SHARE * (sum(votes.values()) or 1.0)
        for m in sorted(named):
            votes[boxes[m]] += share / len(named)
        out.append((n, votes.most_common(1)[0][0]))
    return out


def sort_issues(dry_run: bool) -> int:
    issues = json.loads(gh("issue", "list", "--repo", REPO, "--state", "all", "--limit", "100000",
                           "--json", "number,title,body,labels,state,author"))
    flow = live_flow()
    before = set(box_ids(flow))
    chosen = sort_boxes(flow, issues)
    made = set(box_ids(flow)) - before
    if made and not dry_run:
        if report("the chart with its new boxes", flow):
            return 1
        write_chart(flow)
    for n, box in chosen:
        if box and not dry_run:
            gh("api", f"repos/{REPO}/issues/{n}/labels", "-f", f"labels[]={LABEL_PREFIX}{box}",
               "-f", f"labels[]={AUTO_LABEL}")
        print(f"#{n}: {box or 'like no other issue; label it by hand'}{' (new box)' if box in made else ''}")
    if not chosen:
        print("every open issue has a box")
    return 0


def tasks_of(body: str) -> tuple[int, int]:
    """Count open (`- [ ]`) and done (`- [x]`) checklist items in an issue body."""
    text = body or ""
    return len(TASK_OPEN.findall(text)), len(TASK_DONE.findall(text))


def _gql_labels(issue: dict) -> list[str]:
    return [n["name"] for n in (issue.get("labels") or {}).get("nodes") or []]


def compact_issue(issue: dict) -> dict:
    """Compact one GraphQL issue node for snapshot.json (no body, no html_url)."""
    closed = issue.get("state") != "OPEN"
    open_tasks, done_tasks = tasks_of(issue.get("body") or "")
    labels = _gql_labels(issue)
    out: dict = {
        "n": int(issue["number"]),
        "t": str(issue["title"]),
        "u": str(issue.get("updatedAt") or ""),
    }
    if closed:
        out["c"] = 1
        if issue.get("stateReason") == "NOT_PLANNED":
            out["np"] = 1
    if labels:
        out["l"] = labels
    if open_tasks:
        out["to"] = open_tasks
    if done_tasks:
        out["td"] = done_tasks
    return out


def build_snapshot(issues: list[dict], repo: str = REPO) -> dict:
    """Build the compact roadmap snapshot from GraphQL issue nodes."""
    chart_issues = [i for i in issues if i.get("state") == "OPEN" and CHART_LABEL in _gql_labels(i)]
    if not chart_issues:
        raise ValueError(f"no open issue carries {CHART_LABEL}")
    if len(chart_issues) > 1:
        nums = ", ".join(f"#{i['number']}" for i in chart_issues)
        raise ValueError(f"{len(chart_issues)} open issues carry {CHART_LABEL}; keep one: {nums}")
    chart = chart_issues[0]
    flow = flow_of(chart.get("body") or "")
    found = problems(flow)
    if found:
        raise ValueError(f"chart #{chart['number']} is not well formed: {'; '.join(found)}")
    newest = str(chart.get("updatedAt") or "")
    compact = []
    for i in issues:
        if i is chart:
            continue
        item = compact_issue(i)
        if item["u"] > newest:
            newest = item["u"]
        compact.append(item)
    compact.sort(key=lambda item: item["n"], reverse=True)
    return {
        "v": SNAPSHOT_VERSION,
        "repo": repo,
        "newest": newest,
        "chartIssue": int(chart["number"]),
        "flow": flow,
        "issues": compact,
    }


def fetch_all_issues_graphql(repo: str = REPO) -> list[dict]:
    """Fetch every issue (excluding pull requests) via GitHub GraphQL."""
    owner, name = repo.split("/", 1)
    out: list[dict] = []
    cursor: str | None = None
    while True:
        args = ["api", "graphql", "-f", f"query={SNAPSHOT_QUERY}", "-f", f"owner={owner}", "-f", f"name={name}"]
        if cursor:
            args += ["-f", f"cursor={cursor}"]
        resp = json.loads(gh(*args))
        if resp.get("errors"):
            raise SystemExit(f"roadmap_flow.py: GraphQL error: {resp['errors']}")
        conn = resp["data"]["repository"]["issues"]
        out.extend(n for n in conn["nodes"] if n is not None)
        page = conn["pageInfo"]
        if not page.get("hasNextPage"):
            break
        cursor = page.get("endCursor")
    return out


def write_snapshot(path: str) -> int:
    issues = fetch_all_issues_graphql(REPO)
    try:
        snap = build_snapshot(issues, REPO)
    except ValueError as e:
        raise SystemExit(f"roadmap_flow.py: snapshot refused: {e}")
    text = json.dumps(snap, ensure_ascii=False, separators=(",", ":")) + "\n"
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"snapshot written to {path} ({len(snap['issues'])} issues, {len(text.encode('utf-8'))} bytes)")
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
    if cmd == "sort" and rest in ([], ["--dry-run"]):
        return sort_issues(dry_run=bool(rest))
    if cmd == "snapshot" and len(rest) == 1:
        return write_snapshot(rest[0])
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
        existing = {CHART_LABEL: "The roadmap page's chart (tools/roadmap_flow.py)", AUTO_LABEL: AUTO_TEXT,
                    "roadmap:A1": "Roadmap box: old name",
                    "roadmap:B": "Roadmap box: b", "roadmap:GONE": "Roadmap box: gone", "bug": "x"}
        self.assertEqual(label_changes(self.flow(), existing), [("edit", "roadmap:A1", "Roadmap box: A")])
        del existing["roadmap:B"], existing[CHART_LABEL], existing[AUTO_LABEL]
        self.assertEqual([(a, n) for a, n, _ in label_changes(self.flow(), existing)],
                         [("create", CHART_LABEL), ("create", AUTO_LABEL), ("edit", "roadmap:A1"), ("create", "roadmap:B")])

    def test_a_long_box_name_is_cut_to_githubs_100_characters(self):
        flow = self.flow(label="x" * 120)
        (_, _, text), = [c for c in label_changes(flow, {}) if c[1] == "roadmap:A1"]
        self.assertEqual(len(text), 100)
        self.assertNotIn(("edit", "roadmap:A1", text), label_changes(flow, {"roadmap:A1": text}))

    def issue(self, number, title, *labels, body="", state="OPEN", author=REPO.split("/")[0]) -> dict:
        return {"number": number, "title": title, "body": body, "state": state, "labels": [{"name": l} for l in labels],
                "author": {"login": author}}

    def test_an_issue_without_a_box_gets_the_box_of_the_issues_like_it(self):
        old = [self.issue(1, "Save chunk differs after a load", "roadmap:A1", state="CLOSED"),
               self.issue(2, "Particle colours are too dark", "roadmap:B")]
        self.assertEqual(sort_boxes(self.flow(), old + [self.issue(3, "The scoring save chunk is lost on load")]), [(3, "A1")])
        self.assertEqual(sort_boxes(self.flow(), old + [self.issue(3, "ParticleRenderer colours are dark")]), [(3, "B")])

    def test_a_named_issue_votes_for_its_box(self):
        old = [self.issue(1, "Save chunk differs", "roadmap:A1"), self.issue(2, "Particle colours", "roadmap:B")]
        self.assertEqual(sort_boxes(self.flow(), old + [self.issue(3, "Leftovers", body="Follow-up from #2.")]), [(3, "B")])
        self.assertNotEqual(sort_boxes(self.flow(), old + [self.issue(3, "Leftovers", body="colour #2e2e2e, a/b#2")]),
                            [(3, "B")])

    def test_only_open_issues_that_are_work_are_sorted(self):
        issues = [self.issue(1, "Save chunk", "roadmap:A1"), self.issue(2, "Save chunk", state="CLOSED"),
                  self.issue(3, "Save chunk", EXCLUDE_LABEL), self.issue(4, "Save chunk", CHART_LABEL)]
        self.assertEqual(sort_boxes(self.flow(), issues), [])

    def test_boxes_chosen_by_sort_or_gone_from_the_chart_do_not_vote(self):
        issues = [self.issue(1, "Save chunk differs", "roadmap:A1", AUTO_LABEL), self.issue(2, "Save chunk", "roadmap:GONE"),
                  self.issue(3, "Particle colours", "roadmap:B"), self.issue(4, "Save chunk differs")]
        self.assertEqual(sort_boxes(self.flow(), issues), [(4, "SAVECHUN")])

    def test_an_issue_like_no_other_starts_a_box_that_the_next_like_it_joins(self):
        flow, old = self.flow(), [self.issue(1, "Save chunk differs", "roadmap:A1")]
        first = self.issue(2, "[T1] Shader hot reload")
        self.assertEqual(sort_boxes(flow, old + [first, self.issue(3, "Hot reload of a shader")]),
                         [(2, "SHADHOT"), (3, "SHADHOT")])
        self.assertEqual([(s["id"], [b["label"] for b in s["boxes"]]) for s in flow["stages"][1:]],
                         [("new", ["Shader hot reload"])])
        self.assertEqual(problems(flow), [])
        # The next run reads the same from the labels.
        first["labels"] = [{"name": "roadmap:SHADHOT"}, {"name": AUTO_LABEL}]
        self.assertEqual(sort_boxes(flow, old + [first, self.issue(4, "Hot shader reload")]), [(4, "SHADHOT")])

    def test_a_strangers_issue_starts_no_box(self):
        flow = self.flow()
        self.assertEqual(sort_boxes(flow, [self.issue(1, "Buy watches", author="stranger")]), [(1, None)])
        self.assertEqual(flow, self.flow())

    def test_a_body_without_a_chart_or_with_broken_json_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no ```json block"):
            flow_of("just words")
        with self.assertRaisesRegex(ValueError, "broken"):
            flow_of("```json\n{\"title\": \n```")

    def test_tasks_of_counts_open_and_done_checklist_items(self):
        body = "Intro\n- [ ] one\n  * [x] two\n\t- [X] three\n- [ ] four\nnot a box [x]\n"
        self.assertEqual(tasks_of(body), (2, 2))
        self.assertEqual(tasks_of(""), (0, 0))

    def test_build_snapshot_compacts_graphql_issues_and_excludes_chart(self):
        flow = self.flow()
        chart = {
            "number": 10, "title": "Roadmap chart", "state": "OPEN", "stateReason": None,
            "updatedAt": "2026-12-30T10:00:00Z", "body": body_of(flow),
            "labels": {"nodes": [{"name": CHART_LABEL}, {"name": EXCLUDE_LABEL}]},
        }
        open_iss = {
            "number": 12, "title": "[T1] Open work", "state": "OPEN", "stateReason": None,
            "updatedAt": "2026-12-31T08:00:00Z", "body": "- [ ] a\n- [x] b\n",
            "labels": {"nodes": [{"name": "roadmap:A1"}]},
        }
        dropped = {
            "number": 11, "title": "[T2] Dropped work", "state": "CLOSED", "stateReason": "NOT_PLANNED",
            "updatedAt": "2026-12-29T08:00:00Z", "body": "no tasks",
            "labels": {"nodes": []},
        }
        snap = build_snapshot([dropped, chart, open_iss], repo="o/r")
        self.assertEqual(snap["v"], SNAPSHOT_VERSION)
        self.assertEqual(snap["repo"], "o/r")
        self.assertEqual(snap["newest"], "2026-12-31T08:00:00Z")
        self.assertEqual(snap["chartIssue"], 10)
        self.assertEqual(snap["flow"], flow)
        self.assertEqual(snap["issues"], [
            {"n": 12, "t": "[T1] Open work", "u": "2026-12-31T08:00:00Z", "l": ["roadmap:A1"], "to": 1, "td": 1},
            {"n": 11, "t": "[T2] Dropped work", "u": "2026-12-29T08:00:00Z", "c": 1, "np": 1},
        ])

    def test_build_snapshot_refuses_missing_or_invalid_chart(self):
        with self.assertRaisesRegex(ValueError, "no open issue"):
            build_snapshot([{"number": 1, "title": "Work", "state": "OPEN", "labels": {"nodes": [{"name": "roadmap:A1"}]}}])
        bad_chart = {
            "number": 10, "title": "Roadmap chart", "state": "OPEN",
            "updatedAt": "2026-12-30T10:00:00Z", "body": "```json\n{\"title\": \"t\", \"repo\": \"o/r\", \"stages\": []}\n```",
            "labels": {"nodes": [{"name": CHART_LABEL}]},
        }
        with self.assertRaisesRegex(ValueError, "not well formed"):
            build_snapshot([bad_chart])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
