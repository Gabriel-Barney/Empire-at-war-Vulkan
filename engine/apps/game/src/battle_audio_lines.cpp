#include "alamo/game/battle_audio_capture.hpp"  // the announcements and events of a tick

#include <algorithm>
#include <map>

#include "alamo/audio/game_audio_data.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/data/values.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::game {
namespace tcb = tactical::combat;
namespace {
using Host = GameAudioHost;  // the rules: which line an event plays
Vec3 v3(const tactical::Vec3& v) { return {v.x, v.y, v.z}; }
}  // namespace

void BattleAudioCapture::unit_lines(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    const sim::BattleRecords& rec = *rv.tick_records();
    // §1.2 step 11: the 2D station-upgrade announcement for the local player (own / ally / enemy).
    for (; seen_.station_upgrades < rv.station_upgrades().size(); ++seen_.station_upgrades) {
        const int32_t o = rv.station_upgrades()[seen_.station_upgrades].owner;
        const char* ev = o == local_player ? "SFXEvent_Starbase_Upgraded"
                         : (o >= 0 && local_player >= 0 && !rv.is_enemy(local_player, o)) ? "SFXEvent_Starbase_Ally_Upgraded"
                                                                                          : "SFXEvent_Starbase_Enemy_Upgraded";
        tick.faction(ev, &GameAudioStats::station_upgrades);
    }
    // L1_S4_REMAINING §4.1: a unit that actually entered a garrison this tick -> the local faction's
    // SFXEvent_Bunker_Garrisoned [M: played for the local player's own units only].
    for (const sim::BattleRecords::StoryGarrisonEvent& e : rec.story_garrisoned()) {
        const std::string_view line = Host::garrison_line(tick.owner_of(e.unit), local_player);
        tick.faction(line, &GameAudioStats::garrison_lines);
    }
    // mcx4 t13 (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Bunker_Vacated", garrison eject 0x444dd0): once per unit leaving a
    // garrison, when its owner is the local player: the owner's faction line, attached to the unit (3D at its position).
    if (const audio::FactionAudio* lf = faction(local_player))
        for (const sim::BattleRecords::StoryGarrisonEvent& e : rec.story_vacated()) {
            if (tick.owner_of(e.unit) != local_player) continue;
            // ledger: consumes Faction.SFXEvent_Bunker_Vacated
            const std::string_view ev = lf->get("SFXEvent_Bunker_Vacated");
            tick.point_sfx(ev, tick.position_of(e.unit), &GameAudioStats::garrison_lines);
        }
    // Asteroid damage (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Damaged_By_Asteroid", 0x436920): every hit, any owner,
    // the damaged object's type line attached to it (3D at its position).
    for (const objects::ObjectId id : rec.asteroid_hits()) {
        const objects::TypeIndex t = tick.type_of(id);
        if (t == objects::kNone) continue;
        // ledger: consumes GameObjectType.SFXEvent_Damaged_By_Asteroid
        const std::string_view ev = types.get_string(t, "SFXEvent_Damaged_By_Asteroid");
        tick.point_sfx(ev, tick.position_of(id), &GameAudioStats::hits);
    }
    // Land damage stages (MCX4_T13_RE_ANSWERS "GameObjectType.Land_Damage_SFX"): a damaged object whose stage changed this
    // tick plays the stage's Land_Damage_SFX entry attached to it (3D at its position), any owner. The first hit of an
    // object compares with the full-health stage.
    for (const tcb::DamageEvent& d : rv.damage_events()) {
        const objects::TypeIndex t = tick.type_of(d.victim);
        if (t == objects::kNone) continue;
        const std::span<const std::string_view> th = types.get_list(t, "Land_Damage_Thresholds");
        if (th.empty()) continue;
        const float max_h = rv.max_health(d.victim);
        if (!(max_h > 0.0f)) continue;
        const int32_t stage = Host::land_damage_stage(th, std::max(0.0f, rv.health(d.victim)) / max_h);
        auto [it, fresh] = seen_.land_damage_stage.try_emplace(d.victim, Host::land_damage_stage(th, 1.0f));
        if (it->second == stage) continue;
        it->second = stage;
        if (stage < 0) continue;
        // ledger: consumes GameObjectType.Land_Damage_SFX
        const std::span<const std::string_view> sfx = types.get_list(t, "Land_Damage_SFX");
        if (static_cast<size_t>(stage) >= sfx.size()) continue;
        const std::string_view ev = ascii_trim(sfx[static_cast<size_t>(stage)]);
        if (ev.empty() || ascii_iequals(ev, "NULL")) continue;
        tick.point_sfx(ev, tick.position_of(d.victim), &GameAudioStats::land_damage_sfx);
    }
    // #688 (0x636e80 [H]): an infected unit's cough: the type's SFXEvent_Cough_Override (0x2d5320), else the event
    // Unit_Infantry_Coughing by name (0x2d50e0), at the unit (3D), any owner.
    for (const objects::ObjectId id : rv.cough_events()) {
        const objects::TypeIndex t = tick.type_of(id);
        if (t == objects::kNone) continue;
        // ledger: consumes GameObjectType.SFXEvent_Cough_Override
        const std::string_view ev = Host::cough_event(types.get_string(t, "SFXEvent_Cough_Override"));
        tick.point_sfx(ev, tick.position_of(id), &GameAudioStats::coughs);
    }
    // Sightings (MCX4_T13_RE_ANSWERS "GameObjectType.Play_SFXEvent_On_Sighting", HideWhenFogged 0x53ddc0): the first tick
    // a unit of another player is visible to the local player. A Play_SFXEvent_On_Sighting type not yet announced this
    // battle plays the unit-type line; otherwise an enemy's sighting plays SFXEvent_Enemy_Spotted, once per battle.
    // [M] own units are never "sighted"; the +0x33a slot and attacker / defender tests are not modelled.
    if (local_player >= 0)
        for (const objects::ObjectId id : rv.movement_unit_ids()) {
            const objects::ObjectHandle h = store.find(id);
            if (!store.alive(h)) continue;
            const int32_t o = store.owner(h);
            if (o < 0 || o == local_player || seen_.sighted.contains(id) || rv.fog_object_hidden(local_player, id, false)) continue;
            seen_.sighted.insert(id);
            BattleAudioCue& c = tick.cue(BattleAudioCue::Call::Sighted, id);  // #50 t03
            c.type = store.type(h);
            c.on = rv.is_enemy(local_player, o);
        }
    // Tactical pop cap (P4_SIM_SYSTEMS §2.7.3, MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Unit_Cap_Reached family"):
    // once each time the local player's room for one more unit turns false; the local faction's line, 2D.
    // #1039: population_cap has a land value now (the HUD's "used/cap"); [port] the line stays space-only, as before, since
    // its land trigger is not traced (a 0/0 story battle would otherwise play it at the start).
    if (local_player >= 0) {
        const float cap = rv.is_space() ? rv.population_cap(local_player) : -1.0f;
        const bool room = Host::unit_room(rv.population_used(local_player), cap);
        if (seen_.unit_room && !room)
            // ledger: consumes Faction.SFXEvent_Tactical_Pop_Cap_Reached
            tick.faction("SFXEvent_Tactical_Pop_Cap_Reached", &GameAudioStats::pop_cap_lines);
        seen_.unit_room = room;
    }
    // ccpgu t01 (SKIRMISH_SETUP 4.2): the control point domination countdown lines.
    {
        const int32_t timer = rv.control_point_timer(), leader = rv.control_point_leader();
        const std::string_view line =
            Host::control_point_line(seen_.control_point_timer, timer, leader, local_player,
                                              leader >= 0 && local_player >= 0 && rv.is_enemy(local_player, leader));
        seen_.control_point_timer = timer;
        tick.faction(line, &GameAudioStats::control_point_lines);
    }
}

void BattleAudioCapture::strike_lines(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    const sim::BattleRecords& rec = *rv.tick_records();
    // Super weapon approach (MCX4_T13_RE_ANSWERS "Faction.SpeechEvent_Super_Weapon_Moving_Range_60_Seconds family"): while
    // a TSW arms (state 3) its ETA crossing 60 / 30 / 15 / 5 s plays the highest crossed threshold once; reaching its
    // attack distance (state 4 after 3) plays the moved-into-range line once. The local faction's speech, the _Enemy_
    // form when the local player is hostile to the TSW owner. [M] the first service's ETA is the baseline (no line).
    if (const audio::FactionAudio* lf = faction(local_player))
        for (const objects::ObjectId id : rv.movement_unit_ids()) {
            const int32_t s = rv.tsw_state(id);
            if (s < 0) continue;
            const objects::ObjectHandle h = store.find(id);
            if (!store.alive(h)) continue;
            const int32_t o = store.owner(h);
            const bool enemy = o != local_player && o >= 0 && rv.is_enemy(local_player, o);
            Seen::TswApproach& a = seen_.tsw_approach[id];
            std::string_view tag;
            if (s == 3) {
                const Vec3 tp = store.position(h);
                const float eta = rv.tsw_eta_seconds(id, tactical::Vec3{tp.x, tp.y, tp.z});
                if (a.arming) {
                    const int32_t t = Host::tsw_threshold_crossed(a.eta, eta);
                    const uint8_t bit = t == 60 ? 1u : t == 30 ? 2u : t == 15 ? 4u : t == 5 ? 8u : 0u;
                    if (bit != 0 && (a.said & bit) == 0) {
                        a.said = static_cast<uint8_t>(a.said | bit);
                        tag = Host::tsw_speech_tag(t, enemy);
                    }
                }
                a.arming = true;
                a.eta = eta;
            } else if (s == 4 && a.arming && !a.in_range) {
                a.in_range = true;
                tag = Host::tsw_speech_tag(0, enemy);
            }
            if (!tag.empty())
                if (const std::string_view ev = lf->get(tag); !ev.empty()) {
                    tick.speech(ev, &GameAudioStats::strike_lines);
                }
        }
    // Land strikes started (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Bombard_Available family"): a bombing run whose owner is
    // the local player or not hostile to it plays the owner's faction crosstalk attached to the first bomber. A
    // bombardment's SFXEvent_Bombard_Incoming is not played here: retail plays it only from the HUD's bombard click
    // (0x2f6c30 -> 0x5295f0, "GameObjectType.SFXEvent_Bombard_Incoming family"), so the app plays it there (#717).
    if (local_player >= 0)
        for (const sim::BattleRecords::StrikeEvent& e : rec.strike_starts()) {
            if (e.bombard) continue;
            if (e.first_bomber == objects::kNoObjectId) continue;
            if (e.player != local_player && rv.is_enemy(local_player, e.player)) continue;
            const audio::FactionAudio* f = faction(e.player);
            // ledger: consumes Faction.SFXEvent_Bombing_Run_Begin_Crosstalk
            const std::string_view ev = f ? f->get("SFXEvent_Bombing_Run_Begin_Crosstalk") : std::string_view();
            tick.object_sfx(e.first_bomber, ev, tick.position_of(e.first_bomber), &GameAudioStats::strike_lines);
        }
    // Strike availability (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Bombard_Available family"): per manager, every player's
    // available flag is tracked; the first player (index order) whose flag went 0 -> 1 this tick is announced in that
    // player's faction voice, 2D; frame > 0. [port] the flag = bombardment_available / bombing_run_available (gate included).
    if (local_player >= 0 && rv.frame() > 0) {
        const size_t players = player_factions_.size();
        if (seen_.strikes_available.size() < players) seen_.strikes_available.resize(players, 0);
        for (const bool bombard : {true, false}) {
            const uint8_t bit = static_cast<uint8_t>(bombard ? 1u : 2u);
            bool announced = false;
            for (size_t p = 0; p < players; ++p) {
                const int32_t pi = static_cast<int32_t>(p);
                const bool now = bombard ? rv.bombardment_available(pi) : rv.bombing_run_available(pi);
                const bool was = (seen_.strikes_available[p] & bit) != 0;
                seen_.strikes_available[p] = static_cast<uint8_t>(now ? (seen_.strikes_available[p] | bit) : (seen_.strikes_available[p] & ~bit));
                if (!now || was || announced) continue;
                announced = true;
                const audio::FactionAudio* pf = faction(pi);
                const std::string_view ev =
                    pf ? pf->get(Host::strike_available_tag(bombard, pi == local_player, !rv.is_enemy(local_player, pi))) : std::string_view();
                tick.gui(ev, &GameAudioStats::strike_lines);
            }
        }
    }
    // Special weapons (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Special_Weapon_Ready family"): ready 0x492010 (only while
    // SpecialWeaponsAllowed holds for the owner; an own / friendly weapon's type SFXEvent_Special_Weapon_Ready replaces
    // the faction line) and firing 0x491cd0; the local faction's list entry [Special_Weapon_Target_Action_Index]; 2D.
    if (const audio::FactionAudio* lf = faction(local_player))
        for (const tactical::abilities::SpecialWeaponEvent& e : rec.special_weapon_events()) {
            const bool fired = e.kind == tactical::abilities::SwEventKind::Fired;
            if (!fired && e.kind != tactical::abilities::SwEventKind::Ready) continue;
            const int32_t o = tick.owner_of(e.id);
            const objects::TypeIndex t = tick.type_of(e.id);
            if (o < 0 || t == objects::kNone) continue;
            if (!fired && !rv.special_weapons_allowed(o)) continue;
            const bool own = o == local_player || !rv.is_enemy(local_player, o);
            std::string_view ev;
            // ledger: consumes GameObjectType.SFXEvent_Special_Weapon_Ready
            if (!fired && own) ev = types.get_string(t, "SFXEvent_Special_Weapon_Ready");
            if (ev.empty())
                ev = Host::nth_field(lf->fields, Host::special_weapon_tag(fired, own), types.get_int(t, "Special_Weapon_Target_Action_Index"));
            tick.gui(ev, &GameAudioStats::special_weapon_lines);
        }
}

void BattleAudioCapture::ability_lines(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    const sim::BattleRecords& rec = *rv.tick_records();
    // Summoned / contamination / buzz-droid objects (MCX4_T13_RE_ANSWERS "Tractor_Beam_Attack_Ability.SFXEvent_Unit_Summoned"
    // family): the user's ability element line, attached to the new object (2D when the event is Is_2D). Any owner except
    // Buzz_Droids (the local droid owner only). Once per spawn.
    for (const sim::BattleRecords::SummonSpawn& e : rec.summon_spawns()) {
        const Host::SpawnLine sl = Host::spawn_line(e.ability);
        if (sl.element.empty() || (sl.local_only && (local_player < 0 || e.owner != local_player))) continue;
        const objects::ObjectHandle src = store.find(e.source);
        if (!store.alive(src)) continue;  // [port] a user gone before the spawn: no line
        const objects::TypeIndex st = store.type(src);
        const std::string_view ev = Host::special_line(types, st, sl.element, sl.field);
        tick.object_sfx(e.spawned, ev, tick.position_of(e.spawned), &GameAudioStats::ability_lines);
    }
    // Ability toggles (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_GUI_Toggle_Non_Hero_Ability_On family", 0x430270): the
    // issuer's faction list entry for the ability (`ABILITY, SFXEvent` lines), the _Enemy_ variant when the local player
    // is hostile to the issuer; 2D. [M] the auto-deactivation reader 0x42f460 is not modelled.
    if (local_player >= 0)
        for (const sim::BattleRecords::AbilityToggleEvent& e : rec.ability_toggles()) {
            const audio::FactionAudio* f = faction(e.player);
            if (!f) continue;
            const bool hostile = e.player != local_player && rv.is_enemy(local_player, e.player);
            const std::vector<std::string> v =
                f->pair_values(Host::toggle_line_tag(e.on, hostile), tactical::abilities::ability_type_info(e.ability).name);
            if (!v.empty()) tick.gui(v.front(), &GameAudioStats::ability_lines);
        }
    // Start-force re-delivery (MCX4_T13_RE_ANSWERS "Faction.Reinforcements_Selection_SFXEvent family", 0x287e70): the local
    // player's timer expired -> the local faction's line, 2D.
    for (const int32_t p : rec.garrison_redelivered())
        if (p == local_player && local_player >= 0)
            tick.faction("Reinforcements_Ready_SFXEvent", nullptr);  // ledger: consumes Faction.Reinforcements_Ready_SFXEvent
    // Gravity control (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Gravity_Control_Generator_On family", legacy docs/re/TRU1_GRAVITY_FIELD.md
    // §1.2): a generator's power change plays the local faction's line, 2D, whoever owns the generator.
    for (const sim::BattleRecords::GravityPowerEvent& e : rec.gravity_power_changes()) {
        // ledger: consumes Faction.SFXEvent_HUD_Gravity_Control_Generator_On
        // ledger: consumes Faction.SFXEvent_HUD_Gravity_Control_Generator_Off
        tick.faction(e.on ? "SFXEvent_HUD_Gravity_Control_Generator_On" : "SFXEvent_HUD_Gravity_Control_Generator_Off",
                     &GameAudioStats::gravity_lines);
    }
}

void BattleAudioCapture::build_pads(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    const sim::BattleRecords& rec = *rv.tick_records();
    // Build pads (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Object_Building_Started family"): per start / completion /
    // sale, the local builder's / seller's type line (2D), then the owner's faction line for any owner. The start's loop
    // stays attached to the under-construction object until its completion (an under-construction object that dies
    // takes its sounds with it).
    for (const sim::BattleRecords::PadEvent& e : rec.pad_events()) {
        using K = sim::BattleRecords::PadEvent::Kind;
        using Line = Host::PadLine;
        const Line kind = e.kind == K::Started ? Line::Started : e.kind == K::Completed ? Line::Completed : Line::Sold;
        const bool local = local_player >= 0 && e.owner == local_player && (e.kind != K::Started || e.sfx);
        const Host::PadLines l = Host::pad_lines(kind, local);
        if (e.type != objects::kNone && e.type < types.size())
            for (const std::string_view tag : l.type_tags) {
                const std::string_view ev = tag.empty() ? std::string_view() : types.get_string(e.type, tag);
                if (ev.empty()) continue;
                tick.gui(ev, &GameAudioStats::pad_lines);
                break;
            }
        if (e.kind == K::Completed)
            if (const auto it = seen_.pad_loops.find(e.uc); it != seen_.pad_loops.end()) {
                tick.stop_sfx(e.uc, it->second);
                seen_.pad_loops.erase(it);
            }
        const audio::FactionAudio* of = faction(e.owner);
        if (!of) continue;
        const std::string_view ev = of->get(l.faction_tag);
        if (e.kind == K::Sold) tick.point_sfx(ev, e.position, &GameAudioStats::pad_lines);
        else tick.object_sfx(e.object, ev, e.position, &GameAudioStats::pad_lines);
        if (const std::string_view loop = l.loop_tag.empty() ? std::string_view() : of->get(l.loop_tag); !loop.empty()) {
            tick.object_sfx(e.object, loop, e.position, &GameAudioStats::pad_lines);
            seen_.pad_loops[e.object] = std::string(loop);
        }
    }
}

void BattleAudioCapture::clash_speech(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // HERO_CLASH §3.8: a clash end plays the winner's First_ / Second_Hero_Win_Speech (speech queue).
    {
        const auto ends = rv.hero_clash_ends();
        const tactical::combat::HeroClashData* cd = rv.hero_clash_data();
        if (ends.size() < seen_.clash_ends) seen_.clash_ends = 0;  // cleared (load / new battle)
        for (; seen_.clash_ends < ends.size(); ++seen_.clash_ends) {
            const auto& e = ends[seen_.clash_ends];
            const std::string_view line = Host::clash_win_speech(cd, e.entry, e.first_won);
            tick.speech(line, &GameAudioStats::clash_win_speech);
        }
    }
    // #655: a talking clash's conversation lines (TheSpeechConversationManager 0x3225a0 / 0x322400): all speech stops
    // (0x321830(mgr, 1)), then the line is queued. The sim holds the exchange for the line's sample length.
    {
        const auto lines = rv.hero_clash_lines();
        if (lines.size() < seen_.clash_lines) seen_.clash_lines = 0;  // cleared (load / new battle)
        for (; seen_.clash_lines < lines.size(); ++seen_.clash_lines) {
            const std::string_view line = Host::clash_conversation_line(lines[seen_.clash_lines].line);
            if (!line.empty()) tick.cue(BattleAudioCue::Call::ClashSpeech, 0, line, {}, &GameAudioStats::clash_lines);
        }
    }
}

void BattleAudioCapture::damage_lines(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Health warnings (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Health_Low_Warning family"): one line per hit that
    // crosses a threshold. The tick's damage events are replayed in order from the health before the tick (the health now
    // plus every hull loss of the tick). [port] a killing hit plays none [L]; 2D.
    if (!rv.damage_events().empty()) {
        std::map<tcb::ObjectId, float> lost;  // victim -> hull lost this tick (lookup by id; presentation only)
        for (const tcb::DamageEvent& d : rv.damage_events()) lost[d.victim] += std::max(0.0f, d.hull_lost);
        std::map<tcb::ObjectId, float> running;
        for (const tcb::DamageEvent& d : rv.damage_events()) {
            if (d.hull_lost <= 0.0f || d.killed) continue;
            const float max_h = rv.max_health(d.victim);
            if (!(max_h > 0.0f)) continue;
            auto [it, fresh] = running.try_emplace(d.victim, 0.0f);
            if (fresh) it->second = rv.health(d.victim) + lost[d.victim];
            const float before = it->second, after = before - d.hull_lost;
            it->second = after;
            // The attacker: the source object, or for a projectile its shooter (this tick's hit on the victim).
            objects::ObjectId attacker = d.source;
            if (d.source_is_projectile)
                for (const tcb::HitEvent& h : rv.hit_events())
                    if (h.victim == d.victim && h.shooter != tcb::kNoObject) attacker = h.shooter;
            const bool local_victim = local_player >= 0 && tick.owner_of(d.victim) == local_player;
            const bool local_attacker = local_player >= 0 && d.source_owner == local_player;
            const std::string_view tag = Host::health_warning_tag(before / max_h, after / max_h, rules_.health_low, rules_.health_critical,
                                                                           local_victim, local_attacker);
            if (tag.empty()) continue;
            const objects::TypeIndex t = local_victim ? tick.type_of(d.victim) : tick.type_of(attacker);
            // ledger: consumes GameObjectType.SFXEvent_Health_Low_Warning
            // ledger: consumes GameObjectType.SFXEvent_Health_Critical_Warning
            const std::string_view ev = t != objects::kNone ? types.get_string(t, tag) : std::string_view();
            // ledger: consumes GameObjectType.SFXEvent_Enemy_Damaged_Health_Low_Warning
            // ledger: consumes GameObjectType.SFXEvent_Enemy_Damaged_Health_Critical_Warning
            tick.gui(ev, &GameAudioStats::health_warnings);
        }
    }
}

void BattleAudioCapture::result_lines(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Battle won / lost HUD line (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Won_Land_Battle family"): once, on the tick the
    // victory is declared. The flags walk the players in index order and stop at the first enemy of the local player
    // owning a TACTICAL_SUPER_WEAPON object, so the own-killer test has only seen lower players by then [H loop, M effect].
    if (const auto victory = rv.victory(); victory && !seen_.victory) {
        seen_.victory = true;
        // The music change comes first and ignores the silent flag (types 0x0b..0x16 only).
        if (Host::battle_result_gate(victory->type, false)) {
            const auto& info = rv.battle_request()->info;
            const Host::ResultMusic rm = Host::result_music(local_player, victory->player, info.attacker, info.defender);
            if (rm.play && static_cast<size_t>(rm.other) < player_factions_.size())
                tick.cue(BattleAudioCue::Call::ResultMusic, 0, player_factions_[static_cast<size_t>(rm.other)]).on = rm.won;
        }
        if (local_player >= 0 && victory->player >= 0 && Host::battle_result_gate(victory->type, victory->silent)) {
            const bool space = rv.is_space();
            const objects::BehaviorSet set = space ? objects::BehaviorSet::Space : objects::BehaviorSet::Land;
            bool enemy_tsw = false, own_killer = false;
            const int32_t players = static_cast<int32_t>(player_factions_.size());
            for (int32_t p = 0; p < players && !enemy_tsw; ++p) {
                const bool enemy = p != local_player && rv.is_enemy(local_player, p);
                if (!enemy && p != local_player) continue;
                for (const objects::ObjectId id : rv.movement_unit_ids()) {  // [port] the battle units
                    const objects::ObjectHandle h = store.find(id);
                    if (!store.alive(h) || store.owner(h) != p) continue;
                    const objects::TypeIndex t = store.type(h);
                    if (enemy && types.has_behavior(t, set, objects::beh::TacticalSuperWeapon)) {
                        enemy_tsw = true;
                        break;
                    }
                    if (!enemy && !tick.mute(id).hidden && types.get_bool(t, "Is_Super_Weapon_Killer"))
                        own_killer = true;
                }
            }
            const bool local_won = victory->player == local_player;
            const bool hostile = !local_won && rv.is_enemy(local_player, victory->player);
            const std::string_view line = Host::battle_result_line(local_won, hostile, space, enemy_tsw, own_killer, in.corruption_mission);
            // ledger: consumes Faction.SFXEvent_HUD_Won_Land_Battle
            // ledger: consumes Faction.SFXEvent_HUD_Lost_Land_Battle
            tick.faction(line, &GameAudioStats::battle_result_lines);
        }
    }
}

void BattleAudioCapture::control_lines(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    const sim::BattleRecords& rec = *rv.tick_records();
    // Reinforcement point contested (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Reinforcement_Point_Contested"): local
    // faction, 2D, once per capture attempt (progress restarting from 0).
    if (rv.capture_points_enabled()) {
        static const objects::BehaviorTypeId kPoint = objects::behavior_type_id("REINFORCEMENT_POINT");
        for (size_t i = 0; i < rv.capture_point_count(); ++i) {
            const auto pid = rv.capture_point_at(i);
            const float prog = rv.capture_progress(pid);
            float& prev = seen_.point_progress[pid];
            const float was = prev;
            prev = prog;
            const objects::ObjectHandle h = store.find(pid);
            const bool rp = store.alive(h) && kPoint != objects::kNoBehavior && store.has_behavior(h, kPoint);
            // ledger: consumes Faction.SFXEvent_HUD_Reinforcement_Point_Contested
            if (Host::point_contested(rp, rv.capture_owner(pid), local_player, was, prog, rv.capture_pending(pid)))
                tick.faction("SFXEvent_HUD_Reinforcement_Point_Contested", &GameAudioStats::control_lines);
        }
    }
    // Capture point owner changes (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Gain_Friendly_Control family"): the
    // local faction's lists, first entry whose object type is the point's type; 2D. [port] the faction's Is_Neutral is
    // read from its Factions.xml entry.
    if (const audio::FactionAudio* lf = faction(local_player)) {
        const auto neutral = [&](int32_t p) {
            if (p < 0 || p >= static_cast<int32_t>(player_factions_.size())) return true;  // no owner: as neutral
            const audio::FactionAudio* f = faction(p);
            return f && data::parse_bool_or(f->get("Is_Neutral"), false);
        };
        const auto rel_friendly = [&](int32_t p) { return p >= 0 && (p == local_player || !rv.is_enemy(local_player, p)); };
        const auto rel_hostile = [&](int32_t p) { return p >= 0 && p != local_player && rv.is_enemy(local_player, p); };
        for (const sim::BattleRecords::StoryCaptureEvent& e : rec.story_captured()) {
            const objects::TypeIndex t = tick.type_of(e.object);
            if (t == objects::kNone) continue;
            const Host::ControlLines cl = Host::control_lines(rel_friendly(e.old_owner), rel_friendly(e.new_owner), rel_hostile(e.old_owner),
                                                  rel_hostile(e.new_owner), neutral(e.old_owner), neutral(e.new_owner));
            // ledger: consumes Faction.SFXEvent_Tactical_Gain_Friendly_Control
            // ledger: consumes Faction.SFXEvent_Tactical_Lose_Friendly_Control
            for (const std::string_view tag : {cl.friendly, cl.enemy}) {
                // ledger: consumes Faction.SFXEvent_Tactical_Gain_Enemy_Control
                // ledger: consumes Faction.SFXEvent_Tactical_Lose_Enemy_Control
                if (tag.empty()) continue;
                const std::vector<std::string> ev = lf->pair_values(tag, types.raw().types().name[t]);
                if (!ev.empty()) tick.gui(ev.front(), &GameAudioStats::control_lines);
            }
        }
    }
}

void BattleAudioCapture::base_shields(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Base shields (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Base_Shield_Online family"; TRU1_A_RE_ANSWERS Set_State
    // 0x56b540 step 2): a generator's Set_State that changed its on / off state plays the local faction's line, 2D. The
    // previous state is the capture's (the first report is the 0 -> 1 / 0 -> 2 evaluation: silent).
    for (const tcb::CombatSystem::BaseShieldSetState& e : rv.base_shield_set_states()) {
        const auto [prev, first] = seen_.base_shield_on.try_emplace(e.id, e.on);
        const bool changed = first || prev->second != e.on;
        prev->second = e.on;
        // mcx4 t13 ("GameObjectType.SFXEvent_Powered_Active_Loop", 0x56ac00 / 0x56b540): the generator type's loop runs
        // attached while the shield is on (any owner); started on, stopped off.
        if (changed)
            if (const objects::TypeIndex gt = tick.type_of(e.id); gt != objects::kNone) {
                // ledger: consumes GameObjectType.SFXEvent_Powered_Active_Loop
                const std::string_view loop = types.get_string(gt, "SFXEvent_Powered_Active_Loop");
                if (!loop.empty()) {
                    if (e.on) tick.object_sfx(e.id, loop, tick.position_of(e.id));
                    else tick.stop_sfx(e.id, loop);
                }
            }
        if (local_player < 0 || first || !changed) continue;
        const int32_t o = tick.owner_of(e.id);
        if (o < 0) continue;
        tick.faction(Host::base_shield_line(e.on, o == local_player || !rv.is_enemy(local_player, o)), &GameAudioStats::base_shield_lines);
    }
    // Base shield absorb (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_HUD_Base_Shield_Online family", 0x56ba20): a hit the dome
    // absorbed plays the shield owner's faction line, 3D at the hit ([port] the source's position when it still exists,
    // else the generator's). Any owner.
    for (const tcb::DamageEvent& d : rv.damage_events()) {
        if (d.hardpoint != tcb::kHardpointBaseShieldDome || !(d.absorbed > 0.0f)) continue;
        const int32_t o = tick.owner_of(d.victim);
        const audio::FactionAudio* f = faction(o);
        // ledger: consumes Faction.SFXEvent_Base_Shield_Absorb_Damage
        const std::string_view ev = f ? f->get("SFXEvent_Base_Shield_Absorb_Damage") : std::string_view();
        if (ev.empty()) continue;
        const objects::ObjectHandle sh = store.find(d.source);
        const Vec3 at = store.alive(sh) ? store.position(sh) : tick.position_of(d.victim);
        tick.point_sfx(ev, at, &GameAudioStats::base_shield_lines);
    }
}

void BattleAudioCapture::retreat_lines(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Retreat begin (MCX4_T13_RE_ANSWERS "Faction.Land_Retreat_Begin_SFXEvent family"): on the tick a retreat countdown
    // starts; 2D. A local retreater first tries its retreating units' SFXEvent_Retreat_Start ([port] the retreater's
    // battle units in id order stand for the coordinator's list). Cancel lines: below.

    // The first unit's type line of `tag`, "" when no type sets it.
    const auto type_line = [&](std::span<const objects::ObjectId> units, int32_t owner, std::string_view tag) -> std::string_view {
        for (const objects::ObjectId id : units) {
            const objects::ObjectHandle h = store.find(id);
            if (!store.alive(h) || (owner >= 0 && store.owner(h) != owner)) continue;
            if (const std::string_view ev = types.get_string(store.type(h), tag); !ev.empty()) return ev;
        }
        return {};
    };
    const auto faction_line = [&](int32_t player, std::string_view tag) {
        const audio::FactionAudio* f = tag.empty() ? nullptr : faction(player);
        return f ? f->get(tag) : std::string_view();
    };
    if (const int32_t rp = rv.retreating_player(); rp != seen_.retreater) {
        seen_.retreater = rp;
        if (rp >= 0 && local_player >= 0) {
            const bool local = rp == local_player;
            const std::string_view own = local ? type_line(rv.movement_unit_ids(), rp, "SFXEvent_Retreat_Start") : std::string_view();
            const std::string_view line = Host::retreat_begin_tag(local, !local && rv.is_enemy(local_player, rp), rv.is_space());
            tick.gui(own, &GameAudioStats::retreat_lines, faction_line(local_player, line));
        }
    }
    // retreat cancel lines (retreat_cancel_tag); 2D. The type line: the first unit of the retreat list whose
    // type sets SFXEvent_Retreat_Cancel. The space faction line is the retreater's faction's.
    if (local_player < 0) return;
    for (const sim::BattleRecords::RetreatCancel& c : tick.rv.tick_records()->retreat_cancels()) {
        const bool local = c.player == local_player, space = rv.is_space();
        // ledger: consumes GameObjectType.SFXEvent_Retreat_Cancel
        const std::string_view own =
            Host::retreat_cancel_type_first(space, local, c.by_player) ? type_line(c.units, -1, "SFXEvent_Retreat_Cancel") : std::string_view();
        const std::string_view line = Host::retreat_cancel_tag(space, local, c.by_player);
        tick.gui(own, &GameAudioStats::retreat_lines, faction_line(space ? c.player : local_player, line));
    }
}

void BattleAudioCapture::hardpoint_losses(const Tick& tick) {
    const auto& [rv, store, types, in, local_player, out] = tick;
    // Hard point losses (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Hardpoint_Destroyed family", 0x386660).
    for (const tcb::HardpointEvent& e : rv.hardpoint_events()) {
        const objects::TypeIndex pt = tick.type_of(e.owner);
        if (pt == objects::kNone) continue;
        const auto kind = static_cast<uint8_t>(e.kind);
        bool weapons_left = false;
        for (uint8_t k = 5; k <= 10; ++k) weapons_left = weapons_left || rv.live_hardpoints(e.owner, static_cast<tcb::HardpointKind>(k)) > 0;
        const std::string_view tag = Host::hardpoint_lost_tag(kind, local_player >= 0 && tick.owner_of(e.owner) == local_player,
                                                                       e.owner_dying, e.last_of_kind, weapons_left);
        // ledger: consumes GameObjectType.SFXEvent_Hardpoint_All_Weapons_Destroyed
        // ledger: consumes GameObjectType.SFXEvent_Hardpoint_Destroyed
        const std::string_view line = tag.empty() ? std::string_view()
                                      : tag == "SFXEvent_Hardpoint_Destroyed" ? Host::hardpoint_kind_event(types.get_list(pt, tag), kind)
                                                                              : types.get_string(pt, tag);
        tick.gui(line, &GameAudioStats::hardpoint_lines);
        // The explosion: the hard point type's Death_Explosion_SFXEvent, 3D at the hard point, any owner; unset -> the
        // Death_Breakoff_Prop type's Death_SFXEvent_Start_Die. The hard point type = the parent's HardPoints entry at the
        // event's index [M].
        const std::span<const std::string_view> hps = types.get_list(pt, "HardPoints");
        const objects::TypeIndex ht = e.index < hps.size() ? types.resolve_name(hps[e.index]) : objects::kNone;
        // ledger: consumes HardPoint.Death_Explosion_SFXEvent
        std::string_view boom = ht != objects::kNone ? types.get_string(ht, "Death_Explosion_SFXEvent") : std::string_view();
        if (boom.empty() && e.breakoff_type >= 0 && static_cast<size_t>(e.breakoff_type) < types.size())
            boom = sounds(types, static_cast<objects::TypeIndex>(e.breakoff_type)).unit.death_start;
        if (boom.empty()) continue;
        tactical::Vec3 hp_pos{};
        const Vec3 at = rv.hardpoint_world(e.owner, static_cast<int32_t>(e.index), hp_pos) ? v3(hp_pos)
                                                                                           : tick.position_of(e.owner);
        // #50 t08: gate 9 tests the hard point's parent ship (0x386660 / 0x384a30 pass it).
        tick.point_sfx(boom, at, &GameAudioStats::hardpoint_explosions, rv.fog_object_hidden(local_player, e.owner, false));
    }
}

}  // namespace alamo::game
