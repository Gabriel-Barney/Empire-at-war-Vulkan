# Alamo Studio delivery roadmap

[Proposal](alamo-studio-proposal.md) · [Implementation guide](alamo-studio-implementation.md) · [Viewport research](research/alamo-studio-viewport.md)

**Candidate sequence, December 2026.** The [issue tracker](https://github.com/Gabriel-Barney/Empire-at-war-Vulkan/issues) remains the authoritative roadmap. The IDs below are local references for discussion. Promote only approved work. Review progress at a working demonstration, then decide whether to fund the next one.

## Release strategy

| Review point | What someone can do | What the review decides |
|---|---|---|
| R0 • Feasibility | Repeat an observed synthetic battle and display a known scene in a docked panel in separate experiments | Is the real session reusable, and can the scene share the renderer safely? |
| R1 • Developer pilot | Open one space case, select an object, hold, step, inspect and restart | Is it worth supporting a second executable? |
| R2 • QA workbench | Reproduce a report in a new process, trace content, compare evidence and run a batch check | Which work benefits most from deeper tooling? |
| R3 • Content preview | Browse assets, validate one isolated edit and rebuild a preview | Is the content workflow reliable enough to expand? |
| R4 • Modding tools | Create and round-trip a narrowly supported map or campaign change | Which formats and distribution commitments can the project sustain? |

The shortest route to value is **A → B → D → E** for a text-based inspection experiment. The visual pilot also needs **C → F → G**. Choose one owner for session correctness and one for rendering review even if the same maintainer fills both roles. Review changes to shared code independently of the first tool that consumes them.

### Planning allowance

These are initial engineering estimates for one experienced contributor with working local game data, build tools and a validation-capable GPU. They include tests and review fixes. They exclude approval waits, unrelated parity fixes and public distribution. They are intentionally ranges, with no measured team velocity behind them.

| Work | Focused engineering days | Largest uncertainty |
|---|---:|---|
| A–C, feasibility | 4–8 | UI integration, renderer assumptions |
| D–G, complete pilot | 10–20 additional | Extracting shared world presentation and maintaining frame lifetime |
| H–K, repeatable QA | 12–25 additional | Save/replay coverage, provenance and capture equivalence |
| L–N, broader diagnostics | 10–22 additional | Mode-specific observations, available instrumentation |
| O–Q, content preview | 15–35 additional | Asset dependency tracking and preserving source files |
| R–T, authoring and distribution | Estimate only after a format round-trip experiment | Format fidelity, support scope and ongoing compatibility |

Budget **14–28 days through the visual pilot**. Re-estimate after C and again after F. If the first experiment consumes eight days without demonstrating both prerequisites, review the evidence before doing more. Do not budget a general editor by extrapolating from the pilot.

## R0 — Retire the two biggest risks

**Entry.** Confirm the focus exception for the intended slices. Confirm the dependency decision before C. Capture the baseline task timings described in the proposal. Keep all experimental outputs under `build/`.

| Slice | Work and dependencies | Evidence required to close |
|---|---|---|
| A • Baseline | Identify one synthetic skirmish and one locally reproducible game-host space case. Record supported host settings, observed tick and known object. | A second run with the same inputs reproduces the baseline. Record a deliberate mismatch as a negative control. |
| B • Observer | After A, run the synthetic case with inspection disabled and enabled. Enumerate combat units and read a selected row between ticks. | Per-tick CRCs and command recordings agree through battle exit. A retained copy remains readable after session destruction. |
| C • Viewport | After UI approval, build a development-only window with one docked panel and a deterministic test scene. Exercise input, texture registration and resize. | No validation findings, correct image after resizing, no camera movement while typing, clean player build without GUI files. |

**Stop conditions.** A CRC difference blocks integration. Reduce it to the first differing tick. A queue or resource lifetime error blocks the visual path. If C is too intrusive, keep B as a case report experiment. A standalone triangle proves presentation plumbing only. It does not prove a battle can be hosted.

## R1 — Ship a pilot to the maintainer

| Slice | Depends on | Deliverable and review test |
|---|---|---|
| D • Session lifecycle | B | Open the chosen case, handle load diagnostics, start held, restart from the same seed, close safely. An invalid save fails without a half-loaded world. |
| E • Transport and observations | D | Run, hold, step once and pin a row. Observe the battle ending during a step. Check the same tick sequence across different redraw rates. |
| F • Shared world presentation | B, C, D | Render the same local space case using the existing game scene path. Compare with a matched game capture. Verify the original game smoke tests after any extraction. |
| G • Complete workflow | E, F | Bind outliner, picking, inspector and diagnostics. Demonstrate a fresh launch through selection, step and restart without editing a configuration file. |

**Pilot acceptance script**

1. Start with default layout and a valid local space case. Read the build, source, seed and active mode from the screen.
2. Find two units of the same type. Select one using the list, then select it using the scene. Record its gameplay ID and the host tick.
3. Hold for 100 redraws. Resize the scene and orbit the camera. Verify the ID, host tick and checksum are unchanged.
4. Pin the row and step once. Verify exactly one new tick. Compare the old and new positions. A stationary unit may legitimately have equal values.
5. Run until the unit disappears or the battle closes. Confirm the old row is historical and the next battle has no inherited selection.
6. Restart the same case. Repeat through the selected tick. Compare the complete CRC prefix and command stream.
7. Remove access to the test input and retry. The resulting diagnostic must name the missing input and offer a way back to case selection.

**Decision.** Continue if the pilot works on a real case, the same checks pass without Studio installed, and the investigation is measurably easier. If most time is still spent constructing a starting state, prioritize H and K before adding more panels.

## R2 — Make bug reports reproducible

| Slice | Depends on | Demonstration |
|---|---|---|
| H • Local case and batch runner | E | Round-trip a case description, validate input fingerprints, run in a new process and report the first mismatch. Reject a modified command recording. |
| I • Content explanation | D | For a selected effective type, show a virtual resource path, winning layer, shadowed copies and relevant load warnings. Demonstrate a synthetic override and one installed mod. |
| J • Capture and comparison | F, H | Fix the camera, resolution and settings. Save clean and annotated frames. Detect a changed setting and suppress an invalid equivalence verdict. |
| K • Scenario reduction | H, I | Derive a new case by changing one supported input, validate through the real session startup, and show how the child differs from its parent. |
| L • Land and galactic coverage | G, H | Repeat inspection on a land skirmish, then track a campaign transition into and out of battle. Define mode-specific rows and invalidation tests before exposing each mode. |
| M • Profiling and render diagnosis | J | Associate CPU and available GPU samples with their originating frame, isolate editor cost and toggle one existing presentation setting. Record a comparable game benchmark separately. |
| N • Script and AI diagnostics | H, L | Attribute an existing event or error to the correct VM, mode and tick. Expose available committed AI outcomes. Check that observing them changes no scheduled work. |

**Review after K.** Have another person or a fresh local process reopen a case using only the report and the required installed data. Verify that a missing mod, unsupported save and real CRC mismatch produce three distinct results. Repeat the three time studies. L–N are optional, independent investments ordered by actual defects. Full breakpoints, Lua evaluation and AI state editing stay outside this release.

### Example evidence record

| Field | Record during the review |
|---|---|
| Question | Which observation would confirm or disprove the suspected problem? |
| Inputs | Commit and dirty status, host kind, content fingerprint, seed, settings, initial state, command digest |
| Observation | Mode, host tick, local battle tick, scoped object ID, camera and image settings |
| Comparison | Expected and observed CRC prefix, first differing tick, playback failures, comparable image pair if applicable |
| Cost | Cold start, active investigation time, restarts, peak memory, frame-time distribution |
| Outcome | Reproduced, diverged, inputs incompatible, unsupported or inconclusive. Include the reason. |

## R3 — Preview content safely

**Entry.** Review write permissions, supported encodings, workspace ownership and recovery requirements. Begin with a read-only browser even if editing is approved.

- **O • Asset browser, after I and F.** Index virtual paths lazily. Preview a model and its materials, then textures and animation clips. Show missing dependencies. Load a second asset while the first is pending and demonstrate that stale results cannot replace the new preview.
- **P • Definition comparison, after O.** Place raw source and typed effective values side by side. Distinguish explicit, defaulted and inherited values only when supported by loader evidence. Validate an invalid document and preserve the last good preview.
- **Q • Isolated edits, after P and write approval.** Support one scalar edit in one documented XML form. Show the exact diff, save to a writable overlay, start a new preview process, undo, redo and recover from an interrupted write. Compare untouched source hashes before and after.

**Decision.** Require successful reload and an explainable diff with no unrelated formatting losses. If an encoding or a feature cannot round-trip, keep that document read-only. A restart-based preview is an acceptable outcome. Consider selective asset refresh only when the invalidation path has tests and restart latency is a demonstrated bottleneck.

## R4 — Decide whether to build an SDK

- **R • Map feasibility.** Inventory current readers and writers. Choose one owned synthetic map and one placement type. Verify semantic equivalence after an unchanged round trip, then move one item and verify only the intended data changes. Refuse unsupported chunks if they cannot be preserved.
- **S • Authoring.** After R, add a placement palette, transforms, validation, undo and playtest for the supported subset. Treat terrain editing, navigation rebuilds, campaign links and story graphs as distinct proposals. Each needs its own round-trip fixture.
- **T • Distribution.** After real users complete S, define supported versions, migration policy, documentation, third-party notices, crash recovery and maintenance ownership. Verify installation on a clean machine with user-supplied game data. Decide explicitly whether Studio ever ships.

## Risk register and response

| Signal | Likely consequence | Response |
|---|---|---|
| A new panel requires a mutable simulation pointer | Debugging changes outcomes | Add a narrow const query with both adapters or omit the field. Block on CRC differences. |
| A second world renderer starts to appear | Visual fixes drift across hosts | Return to F. Extract one shared operation and test both callers. |
| Frequent GPU stalls during resize or font changes | Studio distorts measurements | Attribute queue waits, retire resources by slot and keep benchmarks in the original host. |
| Case loads but reports a different AI or mod configuration | Misleading bug reports | Fail verified comparison and show the exact settings difference. |
| Studio makes clean game builds depend on its toolchain | Increased build cost and release risk | Restore optional targets and keep the dependency outside the game graph. |
| A preview modifies an installed file | Loss of user work | Disable writing, preserve recovery data and require workspace containment tests before resuming. |
| Staff time shifts from parity fixes to editor polish | Opportunity cost exceeds benefit | Stop at the last useful release. Keep an exportable regression case for each solved defect. |

## Delivery discipline

Keep each slice independently demonstrable. Split large slices at the first observable result. Each proposed issue should name its user story, input fixture, expected outcome, excluded work, responsible module, verification commands and rollback. Attach actual local evidence where required. Keep approved status in GitHub Issues. Retain this document as design rationale.

The rollback order is simple for a read-only tool. Disable the optional desktop target, retain the portable case and synthetic checks if useful, and revert any unneeded shared extraction separately. No game save migration or player profile conversion should be needed.
