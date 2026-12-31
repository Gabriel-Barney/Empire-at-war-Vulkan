# Save system

What a save holds, which versions load and how a battle loads. Index and how to add a decision: `docs/DECISIONS.md`. A quoted heading without a path is
another decision; the index has its file.

## Save system hardening

Gabriel, 2026-11-30 (#909).

The tier-3 phases of the save system audit may proceed: Phase 1 (checks that name the chunk: a save, load and save
again before any tick compared chunk by chunk; a delayed comparison of a loaded run against one never saved; a ledger
lint that checks the fields of saved inner records, piloted on one record in #925; save fixtures the continue test
lacks) and Phase 2 (load order: one step after every chunk is read, a first pass that fails loudly, no story Lua run
during a load). Phase 3 (one shared write / read / hash codec) is not covered. Whether to split battle setup into a
load skeleton and a new-battle step was decided after Phase 1: no split ("A battle load keeps the rebuild").

- **A run with no save is unchanged.** A pull request under this exception keeps every CRC log of a run that never
  loads a save byte-identical; what it changes after a load it declares on its `Behaviour:` line. Two changes are
  outside this rule (Gabriel, 2026-12-01): #957 changes when `alamo_game` records a save's CRC ("A save records its
  CRC when it is written"), and a member added to the hash under the next bullet is its own declared change.
- **Unhashed saved members (#797) stay out of the per-tick CRC** until the Phase 1 comparisons find one that matters;
  then it is added as its own declared change, one at a time.

Why: save-continue failures keep coming back from three causes the audit named (a battle load that runs a new battle's
setup and overwrites it, derived state synced inside single chunk reads, field lists kept by hand), and save corruption
is fixed regardless of tier. The Phase 0 fixes treated the symptoms; these phases make the next one fail a test naming
the chunk.

## Save versions: only the current one until 1.0

Gabriel, 2026-11-30 (#909).

Until 1.0 every saved system reads only its current version and refuses older ones, as the tactical battle's State part,
movement and combat systems already do. Readers kept for older versions are removed, once the benchmark `.alsv` saves are checked to
load at the current versions (and re-saved if they do not). A version bump says in its pull request which saves stop
loading.

Why: each kept reader is a second load path that has to stay in step with the write and the hash, and before 1.0 no
player depends on an old save. 1.0 is where a compatibility promise starts.

## A save records its CRC when it is written

Gabriel, 2026-11-30 (#909).

A save captures the CRC record at the point the save is written, not when the save dialog opens
(`GameSession::check_save`). Opening the dialog changes nothing a replay of the commands would see.

Gabriel, 2026-12-01: a save is written when the save file has replaced its destination. The log then has one record
at the save tick, however many saves share the tick. Opening or cancelling the dialog, a refused save and a failed
write add none. When a run is replayed for comparison, the replay records the same off-cadence ticks the live log
still holds, so both logs have the same records; the command recording is unchanged and a save is not an input to
the replay. #957 implements this (`GameSession::save_written`, called by `save_game`).

Why: a replay has no dialog, so a record taken when the dialog opens is one a replay of the same commands can never
produce.

## A battle load keeps the rebuild

Gabriel, 2026-12-01 (#955, delegated: the recommended option).

A save taken during a battle keeps loading as it does now: `CampaignBattles::rebuild` runs the battle's full
`TacticalBattle::setup()` between the two load passes, and pass 2 replaces what it made. `setup()` is not split into a
load skeleton and a new-battle step.

- **The comparisons are the guard.** The re-save comparison (#943) and the delayed comparison (#944) keep running in
  `alamo_sim_save_continue` and in the headless `--save-check` (#963). A chunk they find differing is fixed in the
  system that leaks; it is listed as known only while its fix is open.
- **What setup makes, a load can unmake.** A change that lets setup-made state go away mid-battle also clears the
  rebuilt copy when the save has none. The known case is #917: removing a cash point when its structure dies.
- **No new effect outside the saved state.** A step added to `setup()` whose effect lands outside what pass 2 reads
  (Lua, a host callback, anything a later save does not hold) is skipped on a rebuild, as the tactical story scripts
  are since #954. The one such step left, the object-script attach of the objects setup spawns, is covered by the
  `space_object_script` fixture (#947).

Revisit when a comparison finds a leak that a fix in the leaking system cannot close.

Why: across the 14 save-continue fixtures and the 11 retail save-checks the comparisons found no differing chunk, and
any leak they are built for (saved state setup leaves, unsaved state that drives the simulation) fails a test that
names the chunk. A skeleton would move the map load's derived state (cash points, obstacle stamps, the map's
statistics and team swap, the type tables' order) from "made again by setup" to "saved or recomputed". That changes every battle
load and likely the battle save version, for roughly 600 to 1,000 lines in about 12 files, and each moved item is a new
place for the next escape.
