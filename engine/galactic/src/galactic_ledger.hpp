// the save ledger of GalacticSim. Every data member is listed once:
//   SAVED(member, hashed)    written by write(), restored by read() and walked by hash_state or one of its hash_*
//                            sections;
//   SAVED(member, unhashed)  written and restored, outside the CRC;
//   REBUILT(member, "why")   set again by start() / the host with the same setup before read();
//   DERIVED(member, "why")   recomputed from saved state, scratch, or presentation records;
//   CHECKED(member, "why")   not restored, but write() / read() read it (a fingerprint read() checks, a lookup).
// tools/lint/check_battle_ledger.py (ctest alamo_sim_battle_ledger_lint) checks it against
// campaign.hpp and the bodies of write / read / hash_* / register_crc in engine/galactic/src. The fields of the records
// (PlayerState, PlanetState, FleetState) are listed once, in galactic_records.hpp: one visit per record serves the save
// writer, the reader and hash_state.
// #829: a domain part (galactic_parts.hpp, GalacticSim::Hooks) is one entry; its fields' kinds are the comments on the part
// (records_: names unhashed; victory_: rules / records / side rebuilt; reveal_: sfx unhashed; story_: gates rebuilt).
// Order: the declaration order in campaign.hpp. Read by the lint only (not compiled).
#pragma once

#define ALAMO_GALACTIC_LEDGER(SAVED, REBUILT, DERIVED, CHECKED) \
    CHECKED(rules_, "start(): write() stores the type count, read() refuses another") \
    CHECKED(store_, "the session's object store (restored first): handles are saved as object ids") \
    REBUILT(rng_, "the session's random stream (saved by the session)") \
    DERIVED(query_memo_, "QueryScan scratch: null outside a scope of const queries") \
    DERIVED(auto_spy_types_, "from the rules in start(): which types collect_auto_spy considers (empty: all)") \
    REBUILT(pf_, "the host's ParallelFor") \
    CHECKED(map_, "start(): write() stores the route count, read() refuses another") \
    REBUILT(graph_, "start(): the planet graph of the map") \
    SAVED(players_, hashed) \
    SAVED(relations_, hashed) \
    SAVED(planets_, hashed) \
    SAVED(fleets_, hashed) \
    DERIVED(live_fleets_, "the alive fleets, ascending: create_fleet / kill_fleet / start() / read()") \
    DERIVED(fleet_by_slot_, "from the restored fleet handles (read())") \
    SAVED(slot_choices_, unhashed) \
    DERIVED(starting_join_, "#1022: true only inside start()'s starting-forces loop") \
    DERIVED(planet_by_slot_, "from the restored planet handles (read())") \
    SAVED(neutral_player_, unhashed) \
    SAVED(frame_, hashed) \
    DERIVED(next_build_serial_, "#1390: trace-only enqueue count for BuildEntry::serial, read by the queue trace alone; 0 after read()") \
    SAVED(pause_, hashed) \
    SAVED(linked_battle_pending_, hashed) \
    SAVED(last_cycle_frame_, hashed) \
    SAVED(next_cycle_frame_, hashed) \
    SAVED(cycle_counter_, hashed) \
    DERIVED(scratch_, "path search scratch") \
    DERIVED(derived_, "per-tick derivation output, written before it is read") \
    SAVED(emit_events_, unhashed) \
    DERIVED(destroy_auto_resolve_, "mcx4 Q4: true only inside destroy_object_auto_resolve") \
    DERIVED(last_spawn_, "set before every read (event payloads only)") \
    SAVED(events_, unhashed) \
    SAVED(last_income_, unhashed) \
    SAVED(neutralized_, hashed) \
    DERIVED(neutralize_offer_, "UI records (read() clears them)") \
    REBUILT(hooks_, "#829 the host's listeners and callbacks (conflicts, income, credit, production, spawn, installment, scoring, contested check), registered again") \
    SAVED(records_, hashed) \
    SAVED(victory_, hashed) \
    SAVED(reveal_, hashed) \
    SAVED(story_, unhashed)
