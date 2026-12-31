# Code structure and ownership

File splits, seams, state owners and memory safety. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Big-file splits are by position, with named-namespace helpers

Gabriel, 2026-11-13 (roadmap bo3).

A very large `.cpp` is split into `<stem>.cpp` plus `<stem>_partN.cpp` and a shared header, in the same CMake target.
The file's anonymous namespace becomes the named namespace `bo3split` in that header (helpers `inline`), so every part
shares one definition. Test executables keep one `main`, their test names and `add_test` entries; the parts move only
`Class::member` and external function definitions. Behaviour, goldens and CRCs do not change.

Feature files added later beside a class split this way (`tactical_battle_chase.cpp`, `tactical_battle_retreat.cpp`,
`tactical_battle_spin.cpp`) use the same header, and some of its helpers are declared there and defined in one file.
That does not make topic a way to split an existing file (Gabriel, 2026-12-01; #794).

Amended 2026-12-12 (Gabriel, #1680): an existing file may be split by topic under the maintainability roadmap, and
the by-position parts are replaced by topic files as their topics move (#1690, #1698 to #1703). A topic split moves
definitions only: no function body changes in the moving commits, and behaviour, goldens and CRCs do not change. For
a class's state, the topic's members move with its code into a value the class owns ("Maintainability
roadmap"). Why the change: the parts kept every file under a size limit but left one member set
behind them, so a change to one topic still read and rebuilt all of them. The rule for other tickets remained a split by
position until #1705.

Amended 2026-12-14 (#1705, final step of #1680). The size check in `landing` now rejects numbered `_partN`
sources. Split by topic using the same rules for helpers and definition moves above. See
[Size and coupling budgets](../DEVELOPMENT.md#size-and-coupling-budgets) for the fixed limits.

## Testable seams in apps/sim

Gabriel, 2026-11-28 (#794, recorded by #809).

Tier-3 work that gives `apps/sim` testable seams: a battle read view for
presentation, one wiring of the script hooks, one session assembly, one unit-removal function, building a battle in a
test without the whole session, and hangar glue behind its own interface. It covers the tier-3 tickets of phases 2 to 4
of the architecture roadmap (#794): #810, #811, #812, #815, #817, #818, #820, #821, #822, #823; and #825, #826, #827 once
each has the decision #794 asks for. Two conditions bind every pull request under it:

- **`Behaviour: none` only.** The pull request declares `Behaviour: none` and keeps every CRC log byte-identical. A
  change that needs any other `Behaviour:` line is not covered.
- **The behaviour check must pass** (#795, landed 2026-11-29: the synthetic scenarios' checkpoint CRC logs compared
  with the stored references in `landing`), so `Behaviour: none` is verified for those scenarios, not just declared.

Extended on 2026-11-30, on the same two conditions, to #882 and to the same kind of seam outside `apps/sim`: #828
(`engine/ai`), #829 and #888 (`engine/galactic`) (Gabriel, 2026-12-01). Every ticket named here is closed. #827 was
answered during the A4 run (keep `BattleHooks`), ratified by Gabriel, 2026-12-01. #830 and #831 of the same batch were
renderer and launcher work with no tier and are not part of this exception.

Extended on 2026-12-11 to #1515, on the same two conditions (Gabriel, 2026-12-11): the battle settings travel as values
(`BattleConfig::settings`, a `BattleSettings`; the AI lane and amortization on `TacticalAiSetup`) instead of the
process-wide `TacticalBattle::ServiceRunDefaults` and `ai_lane_defaults()`. Saves are unchanged: a load gets the same
settings from its host again.

Extended on 2026-12-12 to #1581, the shared campaign battle start and result write-back. Both conditions above apply.

Extended on 2026-12-12 to #1579, the battle read view's presentation values. Both conditions above apply.

Why: the hot spots the 2026-11-28 audit found (`App`, `sim::TacticalBattle`, the hand-kept save / hash / hook lists) are
where tier-1 fixes keep landing, and today much of that code is reachable only through the game executable or a full
session. Seams that change no behaviour make the tier-1 and tier-2 work cheaper to verify; the behaviour check makes
"no behaviour" a checked fact rather than a claim.

## Maintainability roadmap

Gabriel, 2026-12-12 (#1680, recorded by #1681).

Tier-3 work that moves state to owners and files to topics: a size and
coupling ratchet in `landing`, component state inside `sim::TacticalBattle`, fewer includers of its header, topic files
for the largest sources, and shared test builders. It covers #1682 to #1691 and #1698 to #1705, and the open follow-ups
of the architecture roadmap on the simulation side: #1577, #1672, #1673, #1678. Three conditions bind every
simulation-side pull request under it:

- **`Behaviour: none` only**, with every CRC log byte-identical, as in "Testable seams in apps/sim".
- **The behaviour check must pass.**
- **A local `dev.cmd suite retail` run is recorded on the pull request**, because the behaviour check covers the
  synthetic scenarios only.

Component state keeps the save: a topic's members become one value the class owns, the class's single state walk and
hash functions keep naming the fields in the same order, and the save ledger tracks each field (#1683). No ticket here
changes a save version.

The game host tickets (#1671, #1674 to #1677, #1692 to #1697) move state out of `App` into the library the synthetic
tests link. The conditions above do not bind them.

The simulation-side tickets run in one lane: they pass through the same few files and pull requests land squashed.

Why: on 2026-12-12 `TacticalBattle` had 240 data members behind a 3,857-line header that 36 non-test files include,
`App` had 306, eight source files exceeded 3,000 lines, and nothing in `landing` stopped them growing at about 880
commits a month. The seams of #794 made the hot spots testable; they did not make them smaller. Target numbers are in
#1680.

## Memory safety, leaks and ownership

Recommended options of #2010 (2026-12-19), pending Gabriel's review.

- **Ownership is RAII.** Engine code calls no `delete` or `free` and no raw `new` outside `make_unique` /
  `make_shared` or a private-constructor factory. A type that owns an OS, Vulkan, FFmpeg or miniaudio handle deletes
  its copy operations (or holds the handle through `unique_ptr<Impl>`), and its move leaves the source empty.
  `rhi::Buffer`, `rhi::Image` and `rhi::Allocation` follow it (#2078): move-only, and a non-owning user holds a
  `BufferRef` / `ImageRef`. Their destructor knows nothing of frames in flight, so it is only the safety net: owners
  still release through `Allocator::destroy` or the renderer's deferred release. A `memcpy` into a struct needs it to
  be trivially copyable, and bytes from files, mods and saves are bounds-checked when parsed, so hot loops index only
  validated data.
- **A save's claimed size is bounded before it is allocated.** Recommended option of #2079 (2026-12-24), pending
  Gabriel's review. Saves can come from other players and their checksum is not keyed, so `SaveFile::decode` refuses an
  LZ body larger than its packed bytes can expand to (`lz_max_unpacked_size`: 2^20 + 2 bytes per 20 bits), besides the
  1 GiB cap. No valid save reaches the bound. The format compresses runs so well that about 2.6 KB can still unpack to
  1 GiB; that is accepted.
- **AddressSanitizer stays synthetic in CI.** Hosted CI has no game data, so the nightly `dev.cmd check --preset asan`
  keeps the synthetic suite. Before a high-risk change to a parser, a session lifetime or a thread lands, run
  `dev.cmd suite retail --preset asan` locally and record it on the pull request ("Retail and GPU evidence is a
  recorded local run"). A test that ASan slows past its limit gets its own ASan limit through
  `alamo_asan_test_limits` (#2094).
- **ASan finds no leaks; a leak gate does.** AddressSanitizer has no LeakSanitizer on Windows. Heap leaks are gated by a
  steady-state test: a CRT debug-heap checkpoint delta in the `debug` preset and a live-allocation count in Release,
  after a warm-up cycle (#2074). Vulkan leaks are gated by `rhi::report_shutdown`, the last step of every GPU test and
  smoke run: it reads the validation counters after `vkDestroyDevice` and fails on VMA allocations still live at
  allocator shutdown (#2073). Process-lifetime caches bounded by the game data
  (`assets::AssetCache`, the audio SFX cache) are not leaks.
- **Races are caught by stress tests and asserts, not a race detector.** clang has no ThreadSanitizer for Windows
  ("clang-cl is the only compiler"). Cross-thread code gets seeded stress tests that drive the production classes in the
  synthetic suite, so the nightly ASan build turns a lifetime race into a use-after-free report, plus owner-thread
  asserts in the `GameSession::bind_owner_thread` pattern (#2077).

Why: the #2010 investigation found the code already RAII-owned and its parsers bounds-checked, with no ASan finding in
207 retail tests; the gaps were checks that never fail (Vulkan leak reports arrive after the last check, VMA leaks only
log), no leak detection at all, and stress tests aimed at a queue the game does not use.
