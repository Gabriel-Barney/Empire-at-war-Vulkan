# Proposal (revision 3): bringing DECISIONS.md up to date

2026-12-01 · Gabriel · written against `origin/main` at `8b1dd56f`

## Recommendation

Land one pull request with the 20 factual corrections in Part A and the documentation and comment fixes in Part D (D3 to D7 and D9). Then answer the eight questions in Part B and land a second pull request with those outcomes and the three new sections in Part C. The nightly `/analyze` repair (D1) and the save CRC change (#957) stay separate code changes.

No audit or review found a reason to change a standing policy. The tier-1 and tier-2 focus, the MSVC-only rule, the scope and the dependency rules all stay, and every existing `##` heading stays word for word because code and tools cite them by title.

I do not recommend another review round on this document. The second round found no wrong fact about the code; it found items filed in the wrong part and wording that said too much. The next useful review is of pull request 1 as a diff.

## What changed since revision 2

Two reviews of revision 2 (Gemini, `decisions-proposal-review-gemini-2026-11-30.md`; Sol, `decisions-proposal-review-sol-2026-11-30.md`) both said "land with changes". I re-checked each point below on `origin/main` before accepting it, except where "Not verified by me" says otherwise.

| Item | Change in this revision | Raised by |
| --- | --- | --- |
| A16 | Moved to Part B as B6. Allowing topical split files changed the rule that the section's heading and #794 both state | Gemini, Sol |
| A8 | Moved to Part B as B7. The text says headless GameScoring runs "only with `--scoring`"; whether the skirmish runner or the text is wrong is your call | Sol |
| A2 | The optional sentence about the #21 parking policy is dropped. It would turn a triage answer into a standing rule | Sol |
| A5 | No longer says "each is a setting"; says where interpolation and Hor+ apply | Gemini, Sol |
| A7 | Uses the labels the page shows (`Ultra Perf.`, ratios in brackets) and says the quality list is greyed out while Upscaler is Off | Gemini, Sol |
| A12 | Separates what the galactic reader accepts today from the approved removal of old readers | Sol |
| A15 | Describes the lint scope by the path list's own exclusions | Sol |
| A21 | New: the mod-picker cost bullet still says `alamo_mod_check` "would have to ship"; it ships | Sol |
| A22 | New: "Save versions" says the tactical battle refuses old versions; only its State part does | Sol |
| B1a | Recommendation changed: keep the byte-identical rule and name its two exceptions. My per-tick wording collided with the #797 bullet below it | Gemini, Sol |
| B1b | Recommendation changed to a fourth option both reviewers proposed: the replay records the same off-cadence ticks | Gemini, Sol |
| B2 | Adds #882, states that three of the tickets are outside `apps/sim` | Gemini |
| B3 | Adds the #827 answer, which an agent gave during the A4 run | Gemini |
| B4 | Recommendation flipped: keep Debug and make it runnable. Both reviewers found checks that only a Debug build runs | Gemini, Sol |
| C1 | States that a built-in program is chosen by effect name even for a mod's file, and which shader pairs are translated | Gemini, Sol |
| C2 | "No engine target links a GPU library" was too broad: `alamo_headless` links DXGI. The date is no longer taken from the VMA approval | Sol |
| C3 | Gains the decider and date line the file requires | Gemini |
| C5 | New candidate entry: the Detail Level lists on the Graphics page | Gemini |
| D1 | `assert(rb)` would not clear the warning, because the `analyze` preset is Release. Uses a guard. "Last recorded pass" | Gemini, Sol |
| D2 | Names the write boundary, the benchmark save writer and the bounded log | Sol |
| D4 | `dmath.hpp` is line 37 of the path list, not 36 | Gemini, Sol |
| D5 | The README numbers are a dated snapshot and stay; only the frame cap row changes | Gemini |
| D9 | New: README line 457. I declined this in revision 2 when Neon gave it as line 455; it is real | Sol |
| Recommendation | "Code cites 27 of them" dropped. The reviewers count 22 and 31 by different rules, and the number adds nothing | Gemini, Sol |

## Basis and method

- **Baseline.** `origin/main` at `8b1dd56f` (unchanged on 2026-12-01), 41 sections. Local `main` and the working branch are behind and lack four sections, so both pull requests branch from `origin/main`.
- **Sources.** Three audits of the file (Claude, Sol, Neon), two reviews of revision 1 (Sol, Neon) and two reviews of revision 2 (Gemini, Sol).
- **Checks.** Each item was read in the file or code named in its Evidence column, on `origin/main`. Tracker and CI facts come from `gh` on 2026-11-30 and 2026-12-01. "Not verified by me" lists what rests on a reviewer's word.
- **Line numbers** are those of `docs/DECISIONS.md` on `origin/main` unless a file is named.

## Part A: factual corrections

These 20 edits make the file match the code and the tracker. None changes a rule. Headings quoted inside `DECISIONS.md` use double quotes, as the file does.

### Compiler and checks

| # | Line | Current text | Proposed text | Evidence |
| --- | --- | --- | --- | --- |
| A1 | 71 | "Open on 2026-11-22: #24, so that leg fails until it is fixed." | Delete the sentence | #24 closed 2026-11-23; ASan leg passed 2026-11-30 (issue #41) |
| A2 | 67 | "the first full run had 319 (241 of them C6262 stack size, mostly in tests)" | "the first full run (2026-11-21) had 319 (241 of them C6262 stack size, mostly in tests); `tests/analyze_baseline.txt` is the current list" | Baseline has 345 rows |
| A20 | 62-63 | "Nightly, and before a high-risk change lands: MSVC `/analyze`, an MSVC AddressSanitizer build, Debug and optimized Release runs, and the determinism checks in `docs/SIMULATION.md`." | "Nightly: MSVC `/analyze` and an MSVC AddressSanitizer build, both Release (`.github/workflows/nightly.yml`). Before a high-risk change lands: those two, Debug and optimized Release runs, and the determinism checks in `docs/SIMULATION.md`." | Nightly matrix is `[analyze, asan]`; every preset inherits `Release`. The local list is unchanged here; see B4 |
| A15 | 86-89 | "Sim code (`tests/simulation_paths.txt`) does not call CRT transcendentals ..." with no statement of lint scope | Add: "The lint scans the C++ files of the simulation paths and of `engine/core`, with the exclusions `tests/simulation_paths.txt` lists (`core/src/dmath.cpp`, the implementation, is one). Older calls it still tolerates are in `tools/lint/sim_scope_baseline.txt`, which only shrinks." | `#lint sim_math engine/core/` at line 64 of the path list |

### Dependencies

| # | Line | Current text | Proposed text | Evidence |
| --- | --- | --- | --- | --- |
| A3a | 95-96 | "Each approved one is pinned by exact version and SHA-256 with a setup step under `toolchain\`" | "... with a setup step under `toolchain\`, or vendored in the tree where its row says so" | SMAA is vendored in `engine/render/third_party/smaa/` |
| A3b | 99 | "miniaudio for audio (`toolchain\8_miniaudio.cmd`)" | "miniaudio 0.11.25 for audio (`toolchain\8_miniaudio.cmd`)" | `toolchain/miniaudio-0.11.25` |
| A3c | new bullet | (none) | "**Renderer:** Vulkan-Headers 1.3.296.0, Vulkan Memory Allocator 3.3.0 (MIT, approved 2026-10-26) and DXC 1.8.2407 (`dxc.exe` at build time; `dxcompiler.dll` and `dxil.dll` loaded at run time, approved 2026-10-26), pinned in `toolchain\3_renderer_deps.cmd`. The validation layers (`toolchain\4_validation_layers.cmd`) are a development tool and never ship." | `toolchain/3_renderer_deps.cmd`; approval dates in `engine/CMakeLists.txt` |

A3a to A3c count as one correction (A3).

### Graphics and display

| # | Line | Current text | Proposed text | Evidence |
| --- | --- | --- | --- | --- |
| A4 | 252 | "or 30 to 240 fps" | "or a custom 20 to 500 fps" | `kFrameCapCustomMin = 20, kFrameCapCustomMax = 500`, `gui_menus.hpp:107` |
| A5 | 246 | "Each is a Video or Advanced video option the player can turn off." | "Most are settings on the Display or Graphics page. Two have no setting: refresh-rate interpolation is always on in live play and real-time benchmarks, and galactic Hor+ always applies above 4:3." | `App::render_alpha()` (`app_screens.cpp:74-83`); `camera.cpp:824-827` |
| A6 | 250-251 | "V-sync off = Immediate. Mailbox falls back to FIFO where the device lacks it, and the Video dialog shows the mode in use." | "V-sync off asks for Immediate and falls back to Mailbox, then FIFO. Mailbox falls back to FIFO where the device lacks it, and the Display dialog shows the mode in use." | `swapchain.cpp:190-192` |
| A7a | new bullets | (none) | "**Render Scale:** 50, 60, 67, 75, 85 or 100 % of the window's pixels for the 3D scene; HUD and dialogs stay native (profile key `render_scale`)." and "**Upscaler lists:** Upscaler (Off, AMD FSR, Intel XeSS; key `upscaler`) and Upscaler Quality (Native AA, Quality, Balanced, Performance, Ultra Perf., each with its ratio; key `upscale_quality`), apart from Anti-aliasing. While Upscaler is Off, Upscaler Quality is greyed out; while an upscaler is on, Anti-aliasing and Render Scale are." | `gui_menus.hpp:189-198`; `gui_menus.cpp:387-408` |
| A7b | 297-298 | "Five list rows (Native AA, Quality 1.7x, Balanced 2x, Performance 2.3x, Ultra Performance 3x) sit next to the FSR rows" | "XeSS is one choice in the Upscaler list; its five quality levels show as Native AA (1x), Quality (1.7x), Balanced (2x), Performance (2.3x) and Ultra Perf. (3x)" | `kUpscaleQualityChoices`, `kUpscaleRatioLabels` |

A7a and A7b count as one correction (A7).

### Focus, performance and architecture

| # | Line | Current text | Proposed text | Evidence |
| --- | --- | --- | --- | --- |
| A9 | 237-239 | Exception list ends "... 'FSR upscaling' and 'XeSS upscaling' do." | Add to the list: "and the parallel simulation redesign in "Performance goal" (steps P0-P7 only)" | Line 403 calls it "an exception to the current focus since 2026-11-14" |
| A10a | 400 | "(budget 33 ms per tick at 30 ticks/s)" | "(budget: tick p99 below 16.7 ms and no tick above 33.3 ms, `docs/SIMULATION.md`)" | `docs/SIMULATION.md:209` |
| A10b | 403 | "(`docs/SIMULATION.md` "Parallel simulation design"; steps P0-P7, ..." | "(`docs/SIMULATION.md` "Parallel simulation design"; steps P0-P7 of `legacy docs/SIM_PARALLEL_DESIGN.md`, ..." | `SIMULATION.md` never names P0-P7; the legacy file is in `docs/LEGACY_DOCS.md` |
| A11 | 595-596 | "**Only after the behaviour check has landed** (#795: ...), so `Behaviour: none` is verified, not just declared." | "**The behaviour check must pass** (#795, landed 2026-11-29: the synthetic scenarios' checkpoint CRC logs compared with the stored references in `landing`), so `Behaviour: none` is verified for those scenarios, not just declared." | Commit `3f8c1b47` |

A10a and A10b count as one correction (A10).

### Features and history

| # | Line | Current text | Proposed text | Evidence |
| --- | --- | --- | --- | --- |
| A12 | 163 | "saved (`galactic.state` v7; v6 saves load with no names) but not hashed" | "saved since `galactic.state` v7 but not hashed. The reader still accepts older versions today; they go when "Save versions: only the current one until 1.0" is carried out." | `GalacticSim::read` accepts twelve version constants, `galactic_save.cpp:232-234` |
| A13 | 226 | "(its F9 and F4 hotkeys and the `hud_style` profile key)" | "(its F9 hotkey and the `hud_style` profile key), the alert jump key (F4)" | Commit `de5f783e` |
| A14 | 463 | "Terms go in `GLOSSARY.md`, created with the workflow skills." | "Terms go in `GLOSSARY.md`, created when the first term is settled." | `AGENTS.md` "Domain docs"; the file does not exist |
| A17 | 522-523 | "(The 2026-11-16 entry's one-off permission for Claude to drive `alamo_game` was for two runs on that day only and is not carried over.)" | Delete the parenthetical | History, not a rule |
| A18 | 190 | "only once a group or a reinforcement pick (#645) exists" | "only once a group or a reinforcement pick (#645) has been made in the battle" | `fleet_groups.hpp:130` |
| A19 | 202 | "a group's tab in the bar shows Merge when the selection spans two or more groups" | "the oldest selected group's tab shows Merge when the selection spans two or more groups" | `fleet_tab_state`, `tactical_hud.cpp:401-418` |
| A21 | 375-376 | "`alamo_mod_check` would have to ship next to `alamo_game` and be found at run time, and the game would need process-spawn and timeout plumbing." | "`alamo_mod_check` now ships next to `alamo_game` ("Command Center ships"), but the game would still have to find it at run time and would need process-spawn and timeout plumbing." | README packaging list names `alamo_mod_check.exe` |
| A22 | 632-633 | "as the tactical battle, movement and combat systems already do" | "as the tactical battle's State part, movement and combat systems already do" | `TacticalBattle::read_part` requires `kBattleStateVersion` exactly for State and accepts 1 to `kBattlePartVersion` for the other parts, `tactical_battle_save.cpp:334` |

A21 removes one of the three costs the mod-picker decision weighed. The decision does not rest on it (memory and responsiveness are argued separately), so I treat it as a correction. Say so if you would rather re-decide.

## Part B: eight questions for you

Each needs a rule chosen before the text can be fixed. The first option is the one I recommend.

### B1. What must a save-hardening change keep identical, and when does a save add a CRC record?

**The conflict.** "Save system hardening" (lines 618-619) says a pull request keeps "every CRC log of a run that never loads a save byte-identical". Issue #957 is filed under that exception and removes the record taken when the save dialog opens. That changes the log of a run that opens the dialog and never loads.

**Facts the rule has to respect.**

- `GameSession::check_save()` takes the record today (`game_session.cpp:1381`); the save menu, the battle-begin autosave check and the script save path all call it.
- A save can fail after the session has built it: `save_game` calls `session.save(...)` and then `write_save_file(...)`, which replaces the destination file.
- The benchmark save writer calls `session.save()` and `write_save_file()` itself and does not go through `save_game` (`benchmark_save.cpp:171`).
- An off-cadence record goes on the log's `keep` list (`SimHost::capture_crc_now`). `App::crc_check()` already does this for the final tick on both the live run and the replay, and then requires both logs to have the same number of records.
- The live log is bounded: once it holds twice the ring size, the oldest records are dropped, whatever kind they are (`SimHost::record_crc`).
- The #797 bullet directly below the rule already allows a pull request that adds a saved member to the hash, which changes every log.

**B1a. The rule.**

1. **Keep the byte-identical rule and name its two exceptions (Recommended).** It changes the standing rule least, and both exceptions already exist in the file.
2. Replace it with "the hash of every tick is identical". Looser about what is logged, and it needs its own carve-out for #797.
3. Keep the rule as written and move #957 out of the exception.

Proposed wording for option 1, replacing the first bullet:

> **A run with no save is unchanged.** A pull request under this exception keeps every CRC log of a run that never loads a save byte-identical; what it changes after a load it declares on its `Behaviour:` line. Two changes are outside this rule: #957 changes when `alamo_game` records a save's CRC ("A save records its CRC when it is written"), and a member added to the hash under the next bullet is its own declared change.

And added to "A save records its CRC when it is written":

> A save is written when the save file has replaced its destination. The log then has one record at the save tick, however many saves share the tick. Opening or cancelling the dialog, a refused save and a failed write add none. (#957 implements this; until it lands the record is still taken in `GameSession::check_save`.)

Whether the benchmark save writer follows the same rule is for #957 to settle (D2); I would limit the decision's text to saves written through `save_game` unless #957 finds the benchmark depends on the record.

**B1b. How a save record meets replay comparison.**

1. **The replay records the same off-cadence ticks the live log kept (Recommended).** Both reviewers proposed it. The save tick is itself compared, the command recording does not change, and a save does not become an input to the replay. It extends what `crc_check()` already does for the final tick.
2. Compare only the regular checkpoints (revision 2's recommendation). A divergence at the save tick that is gone by the next checkpoint would pass.
3. Record the save tick in the command recording. Same evidence as option 1, but it changes the recording format.
4. Leave comparison as it is; a run with an off-cadence save cannot pass `crc_check`.

Proposed sentence for option 1, in the same section:

> When a run is replayed for comparison, the replay records the same off-cadence ticks the live log still holds, so both logs have the same records. The command recording is unchanged and a save is not an input to the replay.

This does not catch a save that writes wrong bytes while leaving the running simulation untouched; the Phase 1 save, load and save-again checks are what catch that. How the replay learns the ticks, and how the bounded log is handled, belong to #957 and not to the decision.

### B2. What does the testable-seams exception cover now?

The section lists tickets by number, and work has gone past the list. Four tickets landed on 2026-11-30 under the exception without being named: #882 (hangar glue part 2, in `apps/sim`), #828 (`engine/ai` tests), #829 and #888 (`engine/galactic`). The section's first sentence says the exception is for `apps/sim`. #830 was renderer work and #831 launcher work in the same batch. #889 to #893 are closed as not planned. #879 (a galaxy read interface for `TacticalBattle`) is open.

1. **Name the four tickets, say that three are outside `apps/sim`, and close the list (Recommended).** It records what happened and keeps each future batch your call.
2. Extend it to the whole of phase 5 (#828 to #831). Simpler, but two of those are not simulation work.
3. Restate it as a standing rule for any `Behaviour: none` seam work. This opens tier-3 refactoring without a per-batch decision.

Proposed addition for option 1:

> Extended on 2026-11-30, on the same two conditions, to #882 and to the same kind of seam outside `apps/sim`: #828 (`engine/ai`), #829 and #888 (`engine/galactic`). Every ticket named here is closed. #830 and #831 of the same batch were renderer and launcher work with no tier and are not part of this exception. Further seam work, #879 included, needs a new line here naming its tickets.

### B3. Who stands behind the five agent-made entries?

"Galactic ability rows" (line 329, #455) and three bullets of "Front-end and skirmish choices" (New Campaign by data, #452; Screenshot files, #466; Credits logos, #458) name "lane-3 run" as the decider. The #136 record scopes that delegation "for this run only". Separately, the testable-seams section covers #827 "once each has the decision #794 asks for", and #827's answer (keep `BattleHooks`) ends "Answered by an AI agent during the A4 run, taking the recommended option." The file's introduction says a decision changes only on your word.

1. **Ratify each with a newly dated line after reading it (Recommended).** It does not depend on proving that a past delegation covered each entry.
2. Cite the run's standing rule on each, as "Mod picker load report stays in-process" does.
3. Mark them provisional until reviewed.

Proposed line for option 1, on each of the four entries: "Decided by the lane-3 run (2026-11-24 or 25, issue number), ratified by Gabriel, DATE." For #827, one sentence in the testable-seams section: "#827 was answered during the A4 run (keep `BattleHooks`), ratified by Gabriel, DATE."

### B4. Is a Debug run part of the local high-risk check?

A20 corrects what the nightly runs. What remains is the local list: "Debug and optimized Release runs" before a high-risk change. No Debug preset exists, so `dev.cmd` cannot run one today. Both reviewers found checks that only a Debug build runs: the tactical service read and write checker is on by default only without `NDEBUG`, and the AI lane boundary and the "lane synchronised before a save" checks are plain `assert()`.

1. **Keep Debug and make it runnable: a `debug` preset that `dev.cmd check --preset debug` runs (Recommended).** The rule protects real checks, so the fix is to make it possible to follow. It costs a third build tree and a slower run for each high-risk change.
2. Drop Debug from the list and require `--svc-check` on high-risk parallel-simulation changes. Cheaper, but the asserts are then never run.
3. Keep the text as it is.

For option 1 the text stays; the work is a ticket. Until the preset exists, add: "(no `debug` preset yet: issue N)".

### B5. Is the Codex rationale still true?

The section's reason is "Codex is not installed on the development machine" (line 454). A `.codex` folder exists in your profile, and Sol reviewed this proposal from Codex. The section already says what to do when Codex comes into use.

1. **Remove the rationale now; run the one user-invoked and one model-invoked skill check, then record the result (Recommended).** The section asks for exactly that.
2. Only replace the rationale with "Codex is used occasionally; the workflow is acceptance-tested in Claude Code only".

### B6. Do topical files change the big-file split rule?

The section (line 495) is headed "Big-file splits are by position" and prescribes `<stem>_partN.cpp` with `inline` helpers. On `main`, `tactical_battle_chase.cpp`, `_retreat.cpp`, `_spin.cpp` and others share the `bo3split` header, and `tactical_battle_internal.hpp:47-52` declares helpers that one file defines. #794 lists "re-split big files by concept" under "What not to do".

1. **Keep the rule positional and describe the topical files as what they are (Recommended).** They were added as feature files beside a class that was already split; they are not a second way to split.
2. Allow topical splits in general. This reverses the heading and #794's line, and the heading cannot be renamed.
3. Leave the text alone.

Proposed addition for option 1:

> Feature files added later beside a class split this way (`tactical_battle_chase.cpp`, `tactical_battle_retreat.cpp`, `tactical_battle_spin.cpp`) use the same header, and some of its helpers are declared there and defined in one file. That does not make topic a way to split an existing file (#794).

### B7. Does a skirmish headless run need `--scoring`?

The text (lines 387-388, 2026-11-04) says "`alamo_headless` runs the GameScoring script only with `--scoring`". The galactic and story runners follow it. The skirmish runner loads the script whenever object scripts are on and the data names one (`skirmish_run.cpp:878-883`); its comment says the script "sets the mod's GlobalValues".

1. **Record the skirmish runner as a dated exception (Recommended).** The code comment shows it was deliberate, and changing the code would move the skirmish CRC references.
2. Make the skirmish runner require `--scoring` too. The text then holds as written; it is a behaviour change to skirmish headless runs.

Proposed sentence for option 1:

> Exception (Gabriel, DATE): a `--skirmish-ai` run loads the GameScoring script when the data names one and object scripts are on, so `--no-object-scripts` turns both off.

## Part C: decisions to record

These choices are hard to reverse, surprising without context, and relied on by the code. The date and the "why" on each are yours to give; where I show a date it is the nearest approval I found.

### C1. Retail shader bytecode is translated at run time

> Gabriel, 2026-10-26 (runtime DXC approval). The port has no closed list of effects: every effect is looked up by name through the VFS, mod folders first. A fixed-function pass uses a built-in program. So does a programmable pass whose effect name is in the built-in table (`engine/materials/src/programs.cpp`, the most used base-game effects), even when a mod supplies that effect file. Built-in programs are compiled at build time by `dxc.exe`. Any other pass with a supported vertex and pixel shader pair (shader model 1 to 3; a model-3 stage needs both stages at model 3) is translated: `shaderxlat` to HLSL, then runtime DXC to SPIR-V, on background jobs where the job system has workers, and cached on disk. `dxcompiler.dll` and `dxil.dll` are loaded at run time and copied beside the exe; nothing links against them. Why: the game and its mods ship effects as compiled bytecode, so hand-written shaders alone cover only a fixed part of the base game. Effect selection, fallbacks and unsupported cases are in `docs/MODS.md`.

Evidence: `effect_loader.cpp:157-176` calls `find_program` by effect name first and falls through to `NeedsTranslation`; `programs.cpp:128` holds the table.

### C2. Vulkan is loaded at run time

> Gabriel, DATE. No target links the Vulkan loader. The Vulkan headers are built with `VK_NO_PROTOTYPES`, the renderer resolves its entry points when it starts, and VMA is given its functions at run time. (`alamo_headless` links DXGI, only to report the GPU name and driver in benchmark results.) Why: headless runs, tools and tests that draw nothing do not need a graphics backend to start.

Evidence: `engine/CMakeLists.txt:34-57`; `engine/apps/CMakeLists.txt:644`. The 2026-10-26 comment in the build file dates the VMA approval, not this choice, so the date is open.

### C3. Objects have a gameplay id and an internal handle

> Gabriel, DATE. `ObjectId` is the original's gameplay-visible id: Lua, saves and ordering use it. The primary stores of all modes share one counter per game, a secondary store has its own, ids are never reused and `0x3FFFFF` is never handed out. `ObjectHandle` (generation and slot) is the port's internal reference and detects a reference to a reused slot. `destroy()` marks an object dead at once and unlinks it in the flush at the end of the update. Why: scripts and saves need retail's creation-order ids, while the engine needs references that fail safely after a removal. A refactor of saves, Lua or the object store keeps all three.

Evidence: header comment of `engine/objects/include/alamo/objects/object_store.hpp`. The last sentence is a constraint on future refactors, so it needs your approval, not only your date.

### C5. Candidate: detail lists on the Graphics page

Gemini reports that the port replaced retail's 0 to 100 detail sliders with named-level lists (Low to Ultra; three levels for Water and Texture; Off and On for Shadow) and added a Detail Level preset, all marked `[port: Gabriel]`, and that "Graphics and display" does not mention them. If you want it recorded, it is one new bullet there with your date. I have not read that code.

### Withdrawn: C4, "The port is public domain"

Unchanged from revision 2: the draft's last sentence created a dependency rule that exists nowhere today.

## Part D: fixes outside DECISIONS.md

| # | Where | Problem | Fix | Lands in |
| --- | --- | --- | --- | --- |
| D1 | Nightly `analyze` preset | Last recorded pass 2026-11-22 (issue #41); at `2f2b0b88` 12 findings outside the baseline and 4 baseline entries fixed | See the analysis below | Its own pull request |
| D2 | `game_session.cpp:1381`, issue #957 | CRC record taken when the save dialog opens | Add to #957, per B1: the record only after `write_save_file` succeeds; a test with a real file-write or rename failure; a test for an off-cadence save followed by a replay comparison; a decision on the benchmark save writer; a check that save records do not push regular checkpoints out of the bounded log unnoticed | #957, after B1 |
| D3 | `tools/lint/check_tag_ledger.py` | Lines 14 and 113 cite `docs/DECISIONS.md "Out-of-scope tag-ledger rows"`; the heading is in `docs/MODS.md`. Line 1 cites `docs/MOD_COMPAT_DESIGN.md` without the `legacy` prefix. The reference lint skips the whole file | Cite `docs/MODS.md`, keeping path and full heading on one line at line 113; fix the legacy citation; take the file out of `SKIP_FILES`; put `doc-ref-ok` on its seven made-up fixture lines; run the lint and its self-test | Pull request 1 |
| D4 | `docs/SIMULATION.md:39`; `dmath.hpp:23` | Both name `alamo_sim_math_lint`; the header also cites the deleted `check_sim_math.cmake` | `alamo_core_sim_math_lint`, `tools/lint/check_sim_math.py`. `dmath.hpp` is line 37 of `tests/simulation_paths.txt`, so the pull request carries `Behaviour: none` | Pull request 1 |
| D5 | `README.md` line 102 | "a frame-rate cap from 30 to 240 fps" | "from 20 to 500 fps". The counts on lines 51-52 are a snapshot dated 2026-11-29 and stay | Pull request 1 |
| D6 | `engine/materials/tools/fx_compile.hpp` lines 16 and 20 | Both comments say test builds ship `fxc.exe` | "a copy someone puts in `fxc\` beside the exe"; keep the `SDK_VERSION.txt` detail | Pull request 1 |
| D7 | `tools/parity/autoresolve_refs.json:315` | Cites `docs/DECISIONS.md` for parity tier 2; the tiers are defined in `docs/SIMULATION.md` | Cite `docs/SIMULATION.md "Parity tiers"` | Pull request 1 |
| D8 | `tools/lint/check_doc_refs.py` | Does not check a citation wrapped over two lines, or a heading written before its path | File a follow-up issue | New issue |
| D9 | `README.md` line 457 | "`alamo_game.exe` started on its own needs `--game <corruption dir>` or `ALAMO_FOC_DATA`, and otherwise exits with only a console line" | "`alamo_game.exe` started on its own looks for the game itself (`game_path.txt`, Steam, the registry, then the fixed drives) and exits with a console line only if it finds none" | `App::init`, `game_main.cpp:72-78` (#342) |

### D1 analysis

The failed run (46500239525, at `2f2b0b88`) reports "353 findings, 12 not in the baseline, 4 fixed". `origin/main` is 24 commits later, so the pull request re-runs `dev.cmd check --preset analyze` at its own base before editing the baseline.

- **One product finding.** C6011, possible null dereference of `rb`, at `engine/apps/game/app/app_input.cpp:597` in `App::route_commands`. Both reviewers traced it and agree it cannot happen: `rs.refusal` starts at 0 and is set only inside `if (rb)`, and `route_retreat` returns `Refuse` only when `refusal != 0`. The analyser cannot see that across the call. Fix it with a guard on the branch (`route == game::RetreatRoute::Refuse && rb`). An `assert` would not help: the `analyze` preset is a Release build, so the assert compiles away.
- **Three findings on one test line.** C6235, C6240 and C6326 at `engine/apps/sim/tests/test_battles_story.cpp:922`, all about a constant expression. Rewrite the expression or baseline the three.
- **Eight C6262 stack findings in tests.** In `test_game_audio_host.cpp` (two), `test_game_session.cpp`, `test_battle_unit_removal.cpp`, `test_battles_ai_part1.cpp` (two), `test_lua_objects.cpp` and `test_lua_presentation.cpp`. The #21 answer parked this kind: add them to the baseline.
- **Four fixed entries to remove** from the baseline: C6262 in `ai_run.cpp`, `battle_run.cpp`, `skirmish_run.cpp` and `test_battles.cpp`.

## Review disposition (round 2)

| Reviewer point | Decision | Reason |
| --- | --- | --- |
| Both: A16 changes a rule | Accepted, now B6 | Heading and #794 say "by position" |
| Sol: A8 is a policy matter | Accepted, now B7 | The text says "only with `--scoring`" |
| Gemini: B2 misses #882 and the module scope; #827 was agent-answered | Accepted | #882 closed 2026-11-30; #827's footer confirmed |
| Gemini: B1a collides with the #797 bullet | Accepted | Same section, next bullet |
| Sol: B1 write boundary, benchmark writer, bounded log | Accepted | Confirmed in `benchmark_save.cpp` and `sim_host.cpp` |
| Both: a fourth option for B1b | Accepted as the recommendation | Extends the existing final-tick capture |
| Gemini: put the replay mechanism in the decision | Declined | The decision states the contract; #957 owns the mechanism |
| Both: `assert(rb)` does not clear D1 | Accepted | `analyze` inherits Release |
| Sol: keep Debug in B4 / Gemini: dropping it is acceptable | Sol's side | Both found Debug-only checks |
| Sol: C1 and C2 overstate | Accepted | DXGI link confirmed; shader-pair limits per both reviewers |
| Sol: A12 and "Save versions" describe work in progress | Accepted (A12, A22) | Readers confirmed |
| Sol: mod-picker cost bullet; README line 457 | Accepted (A21, D9) | Both confirmed; I was wrong to decline the README point in revision 2 |
| Gemini: record the Detail Level lists | Offered as C5 | An unrecorded choice, not a wrong statement |
| Sol: borderless refresh rate and anisotropy wording | Left out | Small qualifications; see "Not verified by me" |
| Gemini: `HeroClashSystem` writes v1 and v2 | Left out | It is a current write, not an old reader; no text depends on it |
| Sol: the optional #21 sentence makes triage a rule | Accepted | Dropped from A2 |
| Both: the "27 headings" count | Accepted | Dropped |

## Left out, and not verified

**Left out on purpose**

- **Regrouping the sections or adding a table of contents.** Safe if headings stay verbatim, but there is no rule behind it.
- **A `Why:` for the 21 sections that lack one.** Only you know the reasons. Add each when its section is next edited; "Modern HUD removed" is the one worth doing soon.
- **Redefining the `[port]` and `[port: Gabriel]` tags.** About 2,900 tags use them; that is its own decision.
- **Trimming feature detail in "Fleet groups" and "Camera and controls".** Code cites both often.
- **CI cache rules in "Build speed" (#856, #858, #859, #861).** Operating detail that belongs in README.

**Not verified by me**

- The Debug-only checks behind B4 (service checker default, the asserts in `battle_ai.cpp` and `galactic_ai.cpp`). Both reviewers report them with the same lines.
- The shader-pair limits in C1 (mixed fixed-function and shader passes, mixed model-3 stages) and that translation runs inline without job workers. Both reviewers report them.
- The Graphics page code behind C5 (Gemini).
- Sol's two extra "Graphics and display" points: borderless fullscreen can apply the picked refresh rate, and Anisotropy Off leaves each material's own level. The sampler code agrees with the second; neither is in this proposal.
- That un-skipping `check_tag_ledger.py` leaves exactly seven fixture lines to mark (both reviewers ran the lint in memory).
- The `ai_run.cpp` and `map_run.cpp` half of B7, the 282-of-345 split of the baseline, and the D8 blind spots (all confirmed by two or more reviewers).

## How to land it

1. **Pull request 1: corrections.** Part A, and D3 to D7 and D9. Branch from `origin/main`. The description carries `Behaviour: none` because D4 edits `dmath.hpp`. Run `dev.cmd check`; the reference lint must stay at 0 findings with `check_tag_ledger.py` no longer skipped.
2. **Your answers to B1a, B1b and B2 to B7.** Eight option numbers are enough. If you take every recommendation, each answer is "1".
3. **Pull request 2: decisions.** The Part B outcomes and C1 to C3 (and C5 if you want it), each new section with your name, date and reason as the file's introduction requires.
4. **D1 as its own pull request.** The guard, the test-line cleanup, and the baseline update from a fresh run.
5. **#957 after B1,** with the additions in D2.
6. **Two new issues:** D8 (lint blind spots) and, if B4 option 1, the `debug` preset.
