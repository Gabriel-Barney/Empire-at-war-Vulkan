// the battle save ledger. Every data member of TacticalBattle is listed here once, as
//   SAVED(member, how, crc) written to a save: `state` by state_io, `part` by write_part (a module system), `chunk`
//                           by a save chunk of its own (fleet groups: write_fleet_groups); crc is `hashed` (a battle
//                           hash function names it: TacticalBattle::hash* / *_hash, or an accessor that
//                           CampaignBattles::hash_* calls) or "unhashed: <reason>" (#797; a "follow-up candidate" is
//                           read by a sim rule, and adding one to the hash is a declared behaviour change of its own);
//   REBUILT(member, "why")  set again from the same inputs when a load rebuilds the battle (the host, setup(), the map
//                           load) before the saved parts are read;
//   DERIVED(member, "why")  recomputed from saved state, a per-type cache, scratch, or the records of one tick.
// Derived state that spans parts (read from more than one chunk) is recomputed in the load finalize step
// (TacticalBattle::finalize_load: #951 the squadron share groups, #952 the pair gates and hero clash pairs), after every
// chunk is read, not in a part read that assumes another part came first.
// A member that is none of these is the bug the seven earlier "forgotten state" fixes repaired (111b08b0, e203c759,
// 32dccdff, 3cc0db7b, dcab66a0, 81a0907b, 5b1b6c24). Checks:
//   - tools/lint/check_battle_ledger.py (ctest alamo_sim_battle_ledger_lint): every member is listed
//     once, every state_io field is SAVED(.., state), every SAVED(.., state) is in state_io and every SAVED(.., part)
//     in write_part; every SAVED entry says hashed or unhashed, and the claim matches the hash functions;
//   - TacticalBattle::check_save_ledger (tactical_battle_save.cpp): state_io, run on a probe archive, walks exactly the
//     SAVED(.., state) members (alamo_sim_save_continue_tests calls it on running battles);
//   - the save-and-continue test (alamo_sim_save_continue_tests): each battle fixture saved, rebuilt and loaded at every
//     64-tick checkpoint gives the checkpoint CRCs and lookup answers of a run that never stopped.
// Registered components (BATTLE_COMPONENTS in check_battle_ledger.py) list their fields instead of the whole
// struct so the runtime probe checks each field range independently. Other records (Landing, AttackBlock,
// result_, stats_, victory_.declaration) and module saves still rely on the save-and-continue fixtures for their internals.
// Order: the declaration order in tactical_battle.hpp. Members declared under an #ifdef have their own list below.
// Included only by tactical_battle_save.cpp.
#pragma once

#define ALAMO_TACTICAL_BATTLE_LEDGER(SAVED, REBUILT, DERIVED) \
    DERIVED(deployment_.land_obstacle_none, "per-type cache (filled from type data on first use)") \
    DERIVED(deployment_.drop_pos, "scratch inside one call or tick") \
    DERIVED(story_state_.despawning, "scratch inside one call (script_despawn)") \
    DERIVED(teams_.team_pos_ids, "scratch inside one call (bt_team_positions)") \
    DERIVED(teams_.team_pos_boxes, "scratch inside one call (bt_team_positions)") \
    DERIVED(teams_.container_by_id, "a lookup over teams_.containers, noted at each push and rebuilt in finalize_load") \
    DERIVED(teams_.containers_noted, "how many containers teams_.container_by_id covers") \
    DERIVED(removal_trace_, "#819: test-only trace sink (null in engine runs, never read by the sim)") \
    SAVED(events_.consumed, state, "unhashed: follow-up candidate (#797): consume_events' positions in this tick's combat event lists") \
    DERIVED(deployment_.deploy_unload, "scratch inside one call or tick") \
    DERIVED(deployment_.drop_face, "scratch inside one call or tick") \
    SAVED(deployment_.landings, state, hashed) \
    SAVED(deployment_.cancelled_reinforcements, state, hashed) \
    DERIVED(records_, "#823: the outbound records (BattleRecords): the records of the last tick for the host, cleared or trimmed at the next tick start, and the presentation records since its last drain") \
    REBUILT(visuals_.emit_presentation, "ref2 t02: host switch, armed again by the host after a load (GameSession)") \
    SAVED(retreat_.side, state, hashed) \
    SAVED(retreat_.deadline, state, hashed) \
    SAVED(retreat_.complete, state, hashed) \
    SAVED(retreat_.flight.state, state, hashed) \
    SAVED(retreat_.flight.counter, state, hashed) \
    SAVED(retreat_.flight.release, state, hashed) \
    SAVED(retreat_.flight.sound, state, hashed) \
    SAVED(retreat_.flight.wait, state, hashed) \
    SAVED(retreat_.flight.dir, state, "unhashed: the jump-out CRC excludes the marker direction") \
    SAVED(retreat_.flight.list, state, hashed) \
    SAVED(retreat_.land, state, hashed) \
    SAVED(spawners_.sources, state, hashed) \
    SAVED(spawners_.debris, state, hashed) \
    SAVED(spawners_.scanned, state, hashed) \
    SAVED(spawners_.indigenous, state, hashed) \
    SAVED(spawners_.homes, state, hashed) \
    SAVED(spawners_.used, state, hashed) \
    DERIVED(queries_.adopt_kind, "per-type cache (filled from type data on first use)") \
    DERIVED(deployment_.deploy_script, "scratch inside one call or tick") \
    REBUILT(story_state_.script_locks, "host callback, registered again on a rebuild (story / AI VMs)") \
    REBUILT(story_state_.script_ctls, "host callback, registered again on a rebuild (story / AI VMs)") \
    DERIVED(story_state_.script_ctl, "per unit, made each tick from story_state_.script_ctls") \
    SAVED(fighters_.records, state, hashed) \
    SAVED(land_formations_.records, state, hashed) \
    DERIVED(fighters_.cache, "per-type cache (filled from type data on first use)") \
    DERIVED(fighters_.known, "per-type cache (filled from type data on first use)") \
    DERIVED(queries_.presence_cache, "per-type cache (filled from type data on first use)") \
    DERIVED(queries_.idle_gate, "scratch inside one call or tick") \
    DERIVED(queries_.presence_query, "query scratch inside one call (imposing_presence)") \
    DERIVED(queries_.explosion_query, "query scratch inside one call (explosion_flinch)") \
    DERIVED(queries_.infantry_category, "lazy lookup of a category bit") \
    SAVED(fleet_state_.queues, state, hashed) \
    SAVED(fleet_state_.queue_group, state, hashed) \
    SAVED(fleet_state_.queue_used, state, hashed) \
    SAVED(fleet_state_.groups, chunk, hashed) \
    REBUILT(fleet_state_.enabled, "set by the host that starts the battle, the same on a rebuild") \
    SAVED(teams_.team_attacks, state, "unhashed: follow-up candidate (#797): team attack orders") \
    SAVED(teams_.attack_blocks, state, hashed) \
    SAVED(fleet_state_.cohesion, state, hashed) \
    REBUILT(catalog_, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(galaxy_, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(rules_, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(req_, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(cfg_, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(space_, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(map_state_.map, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(map_state_.land_box, "#156: land_terrain_box(map_state_.map.terrain), computed with map_state_.map in setup(), the same on a rebuild") \
    REBUILT(tables_state_.data, "made by setup(), the same on a rebuild; read_part adds the script-added types") \
    SAVED(tables_state_.types_used, state, "unhashed: follow-up candidate (#797): the battle's type list (script-added types appended)") \
    SAVED(tables_state_.descs, state, "unhashed: the combat-table row of each tables_state_.types_used entry, a function of tables_state_.types_used and the tables") \
    REBUILT(tables_state_.build, "made by setup() from the battle inputs, the same on a rebuild") \
    REBUILT(engagement_, "ref6 t02: the battle's EngagementQueries; setup() sets its mode pointer") \
    SAVED(movement_, part, hashed) \
    DERIVED(avoidance_.clearance, "per-type cache (filled from type data on first use)") \
    DERIVED(avoidance_.known, "per-type cache (filled from type data on first use)") \
    DERIVED(avoidance_.members, "the SPACE_AVOIDANCE members of this tick") \
    DERIVED(avoidance_.grid, "the grid over avoidance_.members, built with them") \
    DERIVED(avoidance_.types, "per-type cache (filled from type data on first use)") \
    SAVED(combat_, part, hashed) \
    SAVED(abilities_, part, hashed) \
    REBUILT(hooks_, "made by setup() from the battle inputs, the same on a rebuild") \
    REBUILT(anim_, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(tables_state_.dummy_type, "made by setup() from the battle inputs, the same on a rebuild") \
    SAVED(parts_, state, hashed) \
    SAVED(contained_, state, hashed) \
    SAVED(units_, state, hashed) \
    SAVED(teams_.containers, state, hashed) \
    SAVED(visuals_.particles, state, hashed) \
    SAVED(visuals_.hit_particles, state, hashed) \
    SAVED(visuals_.dummies, state, hashed) \
    SAVED(visuals_.death_clones, state, hashed) \
    SAVED(visuals_.spin_wrecks, state, hashed) \
    SAVED(visuals_.structure_turrets, state, hashed) \
    REBUILT(visuals_.clone_models, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(visuals_.background, "#109: set by the host that starts the battle, the same on a rebuild") \
    SAVED(visuals_.effects, state, "unhashed: attached damage effects for the renderer (attached_effects -> sim_snapshot)") \
    DERIVED(story_state_.retreat_off, "synced from the story session (saved) by CampaignBattles::story_sync_switches") \
    DERIVED(story_state_.reinf_off, "synced from the story session (saved) by CampaignBattles::story_sync_switches") \
    SAVED(story_state_.bombard_delay_override, state, "unhashed: follow-up candidate (#797): the BOMBARD_DELAY story reward") \
    REBUILT(callbacks_.order_replaced_listeners, "host callback, registered again on a rebuild") \
    REBUILT(callbacks_.formation_leave, "#539: host callback, set again by the battle AI on a rebuild") \
    REBUILT(callbacks_.next_listener_token, "host callback, registered again on a rebuild") \
    DERIVED(pads_.build_sfx, "scratch inside one call or tick") \
    SAVED(garrison_, part, hashed) \
    SAVED(capture_.points, part, hashed) \
    SAVED(capture_.cash, part, hashed) \
    SAVED(capture_.used, state, hashed) \
    REBUILT(capture_.store, "the battle mode pointer, set again by setup / the first tick") \
    DERIVED(capture_.influence, "per-type cache (filled from type data on first use)") \
    DERIVED(spawners_.type_max_speed, "per-type cache (filled from type data on first use)") \
    SAVED(deployment_.anchor, state, "unhashed: follow-up candidate (#797): the sides' entry anchors") \
    SAVED(deployment_.facing, state, "unhashed: follow-up candidate (#797): the sides' entry facings") \
    SAVED(deployment_.drop_facing, state, "unhashed: follow-up candidate (#797): the sides' entry-facing records (drop_yaw)") \
    SAVED(deployment_.placed, state, hashed) \
    SAVED(frame_, state, hashed) \
    SAVED(story_state_.retreat_allowed_frame, state, "unhashed: follow-up candidate (#797): the frame retreat is allowed from") \
    SAVED(victory_.declared, state, hashed) \
    SAVED(victory_.declaration, state, hashed) \
    SAVED(victory_.countdown, state, hashed) \
    SAVED(victory_.hold, state, hashed) \
    SAVED(victory_.queue, state, hashed) \
    SAVED(victory_.records, state, "unhashed: follow-up candidate (#797): victory monitor records") \
    SAVED(victory_.tracked, state, "unhashed: follow-up candidate (#797): victory monitor tracked objects (last scan)") \
    SAVED(victory_.tsw_seen, state, "unhashed: follow-up candidate (#797): victory monitor: the last synced victory_holds()") \
    SAVED(victory_.declared_frame, state, "unhashed: follow-up candidate (#797): victory monitor: the frame of the declaration") \
    SAVED(victory_.cp_armed, state, hashed) \
    SAVED(victory_.cp_timer, state, hashed) \
    SAVED(victory_.cp_player, state, hashed) \
    DERIVED(victory_.deaths, "the combat deaths of this tick") \
    REBUILT(victory_.mode, "the battle mode pointer, set again by setup / the first tick") \
    SAVED(finished_, state, hashed) \
    SAVED(result_, state, hashed) \
    SAVED(stats_, state, "unhashed: diagnostic counters (BattleStats) for tests and the host; no sim rule branches on them") \
    SAVED(fog_state_.pings, state, "unhashed: follow-up candidate (#797): live fog ping objects") \
    SAVED(fog_state_.system, part, "unhashed: follow-up candidate (#797): the fog of war system") \
    REBUILT(fog_state_.mode, "the battle mode pointer, set again by setup / the first tick") \
    SAVED(fog_state_.enabled, state, "unhashed: follow-up candidate (#797): fog switch") \
    SAVED(fog_state_.global_active, state, "unhashed: follow-up candidate (#797): fog switch (FOW active)") \
    SAVED(fog_state_.global_render, state, "unhashed: the fog render option, presentation only") \
    REBUILT(fog_state_.reveal_beh, "made by setup() from the battle inputs, the same on a rebuild") \
    REBUILT(fog_state_.hide_beh, "made by setup() from the battle inputs, the same on a rebuild") \
    REBUILT(fog_state_.team_beh, "made by setup() from the battle inputs, the same on a rebuild") \
    DERIVED(queries_.force_disable_range, "per-type cache (filled from type data on first use)") \
    SAVED(l1_.weapons, part, hashed) \
    SAVED(l1_.desc_cache, state, "unhashed: a lookup cache (type -> descriptor index), its answers follow from the tables") \
    SAVED(l1_.jumps, part, hashed) \
    SAVED(l1_.engines, part, hashed) \
    SAVED(l1_.fields, part, "unhashed: follow-up candidate (#797): the space field index (nebula / ion storm / asteroid areas)") \
    REBUILT(l1_.constants, "set by the host that starts the battle, the same on a rebuild") \
    SAVED(l1_.in_asteroid, state, hashed) \
    DERIVED(events_.oi_crush, "scratch inside one call or tick") \
    DERIVED(clash_.hits, "scratch inside one call or tick") \
    SAVED(clash_.manager, part, hashed) \
    REBUILT(clash_.data, "set by the host that starts the battle, the same on a rebuild") \
    SAVED(weather_.system, part, hashed) \
    REBUILT(weather_.data, "set by the host that starts the battle, the same on a rebuild") \
    SAVED(weather_.started, state, "unhashed: follow-up candidate (#797): weather started flag") \
    DERIVED(weather_.bound, "read_part: the environment of the loaded battle (cu8g t03)") \
    REBUILT(weather_.index, "read_part: the start environment of the map (cu8g t02 [port])") \
    REBUILT(weather_.saved, "read_part: not remembered across a load (ui2 t08)") \
    SAVED(fog_state_.weather_dirty, state, "unhashed: follow-up candidate (#797): a weather FowDirty event not yet seen by fog_service") \
    SAVED(l1_.trackers, state, "unhashed: follow-up candidate (#797): DAMAGE_TRACKING records") \
    SAVED(l1_.final_blow, state, "unhashed: follow-up candidate (#797): DAMAGE_TRACKING final blows") \
    REBUILT(l1_.factions, "set by the host that starts the battle, the same on a rebuild") \
    SAVED(l1_.bombard, state, hashed) \
    SAVED(l1_.runs, state, hashed) \
    REBUILT(l1_.extra_projectiles, "made by setup() from the battle inputs, the same on a rebuild") \
    REBUILT(l1_.retreat_increments, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(l1_.flight_increments, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(l1_.mode, "the battle mode pointer, set again by setup / the first tick") \
    SAVED(l1_.used, state, hashed) \
    SAVED(l1_.planet_destroyed, state, hashed) \
    SAVED(l1_.tsw_story_winner, state, hashed) \
    SAVED(l1_.tsw_debris, state, hashed) \
    SAVED(pads_.levels, state, "unhashed: follow-up candidate (#797): build pad levels") \
    SAVED(pads_.states, state, hashed) \
    SAVED(pads_.used, state, hashed) \
    REBUILT(pads_.mode, "the battle mode pointer, set again by setup / the first tick") \
    DERIVED(queries_.vr_cache, "per-type cache (filled from type data on first use)") \
    SAVED(map_state_.map_hints, state, "unhashed: follow-up candidate (#797): map AI hints (the battle AI reads them)") \
    SAVED(map_state_.map_marker_names, state, "unhashed: follow-up candidate (#797): map marker names")     SAVED(map_state_.map_poses, state, "unhashed: presentation only (#335): map placement tilts (drawn by render) and 0x2B values") \
    REBUILT(map_state_.map_stats, "made by the map load in setup(), the same on a rebuild") \
    REBUILT(map_state_.slot_memory, "set by the host that starts the battle, the same on a rebuild; relinked in the load finalize step") \
    REBUILT(map_state_.slot_memory_write, "set by the host: on for a new battle, off for a rebuild; read only by setup()") \
    REBUILT(map_state_.have_focus, "made by the map load in setup(); a save-load rebuild clears the focus (#72 t01)") \
    REBUILT(map_state_.focus, "made by the map load in setup(); a save-load rebuild clears the focus (#72 t01)") \
    REBUILT(map_state_.focus_player, "made by the map load in setup(); a save-load rebuild clears the focus (#72 t01)") \
    SAVED(bt_.markers, state, "unhashed: follow-up candidate (#797): owned MARKER objects") \
    REBUILT(bt_.players, "made by setup() from the battle inputs, the same on a rebuild") \
    DERIVED(map_state_.map_unit_ai_stamps, "#414: scratch of the map load (UNIT_AI vf7 Attach stamps), consumed by BattleAi::fill and cleared by read_part(State)") \
    REBUILT(pads_.records, "set by the host that starts the battle, the same on a rebuild; relinked in the load finalize step") \
    REBUILT(pads_.restore, "set by the host: on for a new battle, off for a rebuild; read only by setup()") \
    REBUILT(pads_.start_types, "#916: setup() takes it from the planet's records; a rebuild gets the saved battle's list from the host (battles chunk v6)") \
    DERIVED(map_state_.map_preplaced, "#334 t03: scratch of the map load, consumed and cleared by setup's bt_pad_restore") \
    DERIVED(economy_.income, "per-type cache (filled from type data on first use)") \
    DERIVED(economy_.frame_income, "#725: this frame's income-stream pay per player, zeroed and refilled by sk_income every frame") \
    DERIVED(economy_.bounties, "#574: per-type Bounty_On_Faction cache (filled from type data on first use)") \
    SAVED(bt_.removals, state, "unhashed: follow-up candidate (#797): removal records the battle end reads (unit_losses, object_removed)") \
    SAVED(bt_.landing, state, "unhashed: follow-up candidate (#797): landing points") \
    SAVED(bt_.shields, state, "unhashed: follow-up candidate (#797): stamped shield objects") \
    REBUILT(callbacks_.credits_get, "host callback, registered again on a rebuild") \
    REBUILT(callbacks_.credits_add, "host callback, registered again on a rebuild") \
    REBUILT(callbacks_.credits_add_notify, "host callback, registered again on a rebuild") \
    REBUILT(deployment_.arrival_hold, "host callback, registered again on a rebuild") \
    REBUILT(callbacks_.scoring_death, "host callback, registered again on a rebuild") \
    REBUILT(callbacks_.before_map_load, "host callback, registered again on a rebuild")     REBUILT(callbacks_.upgrade_track, "host callback, registered again on a rebuild (CampaignBattles, #459)") \
    REBUILT(bt_.rng, "set by the host that starts the battle, the same on a rebuild") \
    SAVED(bt_.attrition_ids, state, "unhashed: follow-up candidate (#797): attrition units") \
    SAVED(bt_.attrition_kills, state, hashed) \
    SAVED(bt_.lead, state, hashed) \
    SAVED(bt_.lead_participant, state, "unhashed: follow-up candidate (#797): the lead object participant") \
    SAVED(bt_.raid, state, hashed) \
    SAVED(bt_.sw_killed, state, hashed) \
    SAVED(bt_.used, state, hashed) \
    SAVED(bt_.have_ds, state, "unhashed: follow-up candidate (#797): DEATH_STAR_POSITION marker found") \
    REBUILT(bt_.secondary_type, "#1239: made by the map load in setup(); read only by the story at a fresh battle start") \
    DERIVED(hangar_runtime_.hg_spawn_off, "scratch inside one call or tick") \
    REBUILT(bt_.team_swap, "made by the map load in setup(), the same on a rebuild") \
    SAVED(bt_.ds_pos, state, "unhashed: follow-up candidate (#797): the DEATH_STAR_POSITION point") \
    SAVED(bt_.ramps, state, hashed) \
    DERIVED(events_.oi_anim_plays, "scratch inside one call or tick") \
    SAVED(events_.oi_respawns, state, hashed) \
    SAVED(events_.oi_global_frame, state, "unhashed: a copy of the host's hashed global frame, set again at each tick start") \
    SAVED(deployment_.arrivals, state, "unhashed: follow-up candidate (#797): arrival records") \
    DERIVED(state_io_version_, "set only while read_part reads") \
    REBUILT(hangar_runtime_.hg_holster_types, "made by setup() from the battle inputs, the same on a rebuild") \
    REBUILT(hangar_runtime_.hg_mode, "the battle mode pointer, set again by setup / the first tick") \
    SAVED(contents_, part, hashed) \
    SAVED(production_, part, hashed) \
    SAVED(hg_.order_cost, state, hashed) \
    SAVED(hg_.upgrade_objs, state, hashed) \
    SAVED(hg_.orphans, state, "unhashed: pending removals are omitted from hg_hash") \
    SAVED(hg_.prod_used, state, hashed) \
    SAVED(hg_.tech_bonus, state, hashed) \
    SAVED(hg_.upgrades, state, "unhashed: station upgrade notifications") \
    SAVED(hg_.launches, state, hashed) \
    SAVED(hg_.used, state, hashed) \
    SAVED(hg_.sabers, state, "unhashed: thrower machines are saved outside the hangar hash") \
    REBUILT(production_state_.ai_build_time_mult, "set by BattleAi when it attaches (rebuilt with the battle)") \
    SAVED(production_state_.sk_garrisons, state, hashed) \
    REBUILT(production_state_.ga_upgrades, "set by the host that starts the battle, the same on a rebuild (a rebuild keeps the saved objects)") \
    REBUILT(production_state_.ga_spawn, "set by the host: on for a new battle, off for a rebuild; read only by setup()") \
    REBUILT(production_state_.corruption_upgrades, "#68: set by the host that starts the battle, the same on a rebuild (spawned only with production_state_.ga_spawn)") \
    REBUILT(economy_.absent_upgrades, "#542: set by the host that starts the battle, the same on a rebuild (bounty holders, no objects)") \
    SAVED(hangars_, part, hashed) \
    REBUILT(hangar_runtime_.hangar_desc, "made by setup() from the battle inputs; read_types adds the script-added types' in the saved order") \
    REBUILT(hangar_runtime_.hg_land_bones, "made by setup() from the battle inputs, the same on a rebuild") \
    REBUILT(hg_host_, "#822: the hangar_rules() host adapter, made by the constructor") \
    SAVED(engine_loops_, part, "unhashed: follow-up candidate (#797): engine loop / holster state") \
    DERIVED(services_.tick, "the tick context; read_part resumes it (resume_tick_context)") \
    DERIVED(services_.graph, "built on the first tick") \
    DERIVED(services_.owner, "built on the first tick") \
    REBUILT(services_.mode, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(services_.parallel_min, "set by the host that starts the battle, the same on a rebuild") \
    REBUILT(services_.streams, "set by the host that starts the battle, the same on a rebuild") \
    DERIVED(services_.checker, "made with the graph")

#ifdef ALAMO_SIM_HAVE_ANIM
#define ALAMO_TACTICAL_BATTLE_LEDGER_ANIM(SAVED, REBUILT, DERIVED) DERIVED(own_clone_models_, "made on first use")
#else
#define ALAMO_TACTICAL_BATTLE_LEDGER_ANIM(SAVED, REBUILT, DERIVED)
#endif
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
#define ALAMO_TACTICAL_BATTLE_LEDGER_AI(SAVED, REBUILT, DERIVED) SAVED(damage_tracking_, part, hashed)
#else
#define ALAMO_TACTICAL_BATTLE_LEDGER_AI(SAVED, REBUILT, DERIVED)
#endif
