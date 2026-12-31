// alamo_headless --sweep space|land|synthetic|story|galactic|perception (#1668, docs/MODS.md "Directed sweep"): every unit type the data defines for
// one battle kind, fielded group by group in held-open map battles (alamo/sim/battle_sweep.hpp). No tactical AI and no
// stand-in orders: the sweep gives every order.
//   space: ships, squadrons, starbases and orbital structures. Land: units and ground structures. Companies and
//          squadrons are one group. --game DIR (or ALAMO_FOC_DATA) with MODPATH= / STEAMMOD= arguments; --map NAME (default
//          _MP_SPACE_KUAT / _MP_LAND_UTAPAU); the first two playable factions, or --factions A,B.
//          --flat-arena on land or synthetic replaces the map with an open land field.
//   synthetic: space data written to a temporary folder, with planted types: a weapon that never fires, a ship too slow
//          to move, a dummy as slow whose class skips the movement checks, a ship shots pass through, an invulnerable one,
//          a type no battle fields and a squadron.
// --sweep-scripts (#1858): instead of the unit groups, one object of each type with a Lua_Script that fits the battle
// kind (battle_script_sweep.hpp; space and land share the types that are neither). After 30 idle frames, exercise
// combat, damage, a kill and any On_Death handler. The session's object-script host records each type's errors.
// story (#1869): every event of the plot sets of the data's campaigns fired once (StorySession::sweep_fire) in a session
//          of its campaign with the AI players and the scoring script, each fire followed by 8 frames; a campaign whose
//          plots files an earlier one swept is not started, an event an earlier campaign swept is not fired again;
//          --map CAMPAIGN for one. story-synthetic: one synthetic plot with planted Lua and reward errors.
// galactic: attempt production in a fresh galaxy for each candidate. perception: evaluate each equation on the
// galaxy and in live space and land sessions. Append -synthetic to use the fixtures. Both write one complete
// document at the end. --sweep-limit bounds candidates or equations per context. Neither resumes a partial run.
// Options: --workers N, --seed S, --sweep-types NAME,PREFIX*,*SUFFIX,*INFIX*,... (case-insensitive; a
// pattern that names no type of the sweep is an error), --sweep-limit N, --sweep-group N,
// --sweep-batch N (a fresh battle every N groups, default 25: a battle that has fielded thousands of units slows down),
// --sweep-out FILE (the alamo.sweep document), --sweep-resume, --sweep-exit-at NAME, --quiet, --audit-out FILE (#1865:
// the alamo.run_coverage document of what this process ran, audit_out.hpp; a resumed run's covers only its own groups).
// With --sweep-out, FILE.progress records each group before it is fielded and its result after. --sweep-resume reads it:
// the finished types are kept, a type that was begun and never finished is recorded as failed "crash", and the sweep goes
// on after it. A battle left half way is restored by fielding its recorded groups again; results no continuous sweep would
// give are listed in the document's `restarts` (#2560, sweep_progress.hpp). --sweep-exit-at NAME ends the process at once
// while NAME is fielded, as a crash would (the test of that).
// The document holds no timing or worker count: every worker count writes the same bytes.
#pragma once

// argv[1] is "--sweep". Exit 0 when the sweep finished (failed invariants are findings, not errors), 2 on a setup error.
int sweep_main(int argc, char** argv);
