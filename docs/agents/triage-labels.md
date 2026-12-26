# Triage labels

The skills speak in terms of five canonical triage roles. This file maps them to the label strings used in this
repo's GitHub issues. Adapted from the `setup-matt-pocock-skills` seed (`mattpocock/skills`, MIT).

| Role | Label in this repo | Meaning |
| --- | --- | --- |
| `needs-triage` | `needs-triage` | The maintainer needs to evaluate this issue |
| `needs-info` | `needs-info` | Waiting on the reporter for more information |
| `ready-for-agent` | `ready-for-agent` | Fully specified, ready for an agent |
| `ready-for-human` | `ready-for-human` | Needs human implementation or judgment |
| `wontfix` | `wontfix` | Will not be actioned |

Category roles use GitHub's `bug` and `enhancement` labels. Every triaged issue carries exactly one category and one
state label.

Each issue also gets one `roadmap:<box>` label, the box of the roadmap flowchart it belongs to (docs/DEVELOPMENT.md "Roadmap"). An
issue filed without one is sorted into a box, or a new box in the "New task groups" stage, about half a minute after it
opens; its comment names the box. At triage, check that box and swap the label if it is wrong. Until then the issue
shows under "Not on the chart" on the roadmap page. Imported issues also carry `imported`.

`chart-exclude` marks an open issue that is not a unit of work: a status log that never closes (#41), or an index issue
whose own checklist only repeats its child tickets (#689, #690, #794, #909). It keeps its `roadmap:<box>` label; the roadmap
page lists it in the box but leaves it out of the box's status and of every count. Do not put it on a parent that has an
acceptance criterion of its own (#77, #100): that work would vanish from the chart. It changes nothing for triage, so an
index issue is still `ready-for-human`, never `ready-for-agent`.
